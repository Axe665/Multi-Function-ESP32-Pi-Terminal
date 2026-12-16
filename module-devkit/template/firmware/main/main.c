// 通用模块固件模板：业务数据面、控制面、四种传输模式统一由
// esp/shared/module_transport_runtime 承载（经 SDK 复制到 module_transport_runtime）。
// 不依赖已过时的旧控制面组件。
//
// 本文件只保留模块自己的业务：
//   1) 每秒发布一条 sample.demo 演示读数；
//   2) 处理宿主下发的 data 命令（模板里 ping 触发一次立即上报）。
//
// 传输模式、LinkIt 控制面、module-transport-v1 上报、TLS 身份、WiFi 重连、
// BLE/双模启动与热点包 HTTP 都由运行时负责。Kconfig 的
// APP_PI_TRANSPORT_* / APP_PI_PACKAGE_* 由 firmware-build.sh 按 LAN / BLE /
// DUAL_BLE_FIRST / DUAL_LAN_FIRST 写入。
#include "module_transport_runtime.h"
#include "module_data_service.h"
#include "linkit_pins.h"
#include "cJSON.h"
#include "mbedtls/base64.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include <stdio.h>
#include <string.h>

#define MODULE_ID @MODULE_ID@
#define POGO_CMD_MODULE_CONFIG 0x03U
#define POGO_MODULE_CONFIG_INTERVAL_MS 1000U

static const char *TAG = "module_template";

extern const uint8_t _binary_embedded_package_json_start[];
extern const uint8_t _binary_embedded_package_json_end[];
extern const uint8_t _binary_embedded_package_tar_zst_start[];
extern const uint8_t _binary_embedded_package_tar_zst_end[];

static const module_transport_package_assets_t s_package_assets = {
    .json_start = _binary_embedded_package_json_start,
    .json_end = _binary_embedded_package_json_end,
    .archive_start = _binary_embedded_package_tar_zst_start,
    .archive_end = _binary_embedded_package_tar_zst_end,
};

static const module_data_wifi_config_t s_wifi_config = {
    .ssid = CONFIG_APP_PI_DATA_SSID,
    .password = CONFIG_APP_PI_DATA_PASSWORD,
    .max_retry = 10,
    .static_ip = CONFIG_APP_PI_DATA_STATIC_IP,
    .netmask = CONFIG_APP_PI_DATA_NETMASK,
    .gateway = CONFIG_APP_PI_DATA_GATEWAY,
};

static const module_transport_linkit_config_t s_linkit_config = {
    .det_gpio = POGO_PIN_DET,
    .config_cmd_id = POGO_CMD_MODULE_CONFIG,
    .config_interval_ms = POGO_MODULE_CONFIG_INTERVAL_MS,
};

static uint32_t s_publish_counter;

// 模板的演示读数：字段与 manifest.json 的 sample.demo 逐项对应。
// 换成真实传感器时保留记录名和字段名，或同步修改 manifest 的 data_schema。
static void publish_demo_sample(void)
{
    char payload[192];
    const unsigned counter = (unsigned)s_publish_counter++;
    const int length = snprintf(payload, sizeof(payload),
        "{\"value_a\":%.2f,\"value_b\":%.2f,\"value_c\":%.2f,\"online\":true}",
        24.0 + (counter % 10) * 0.1,
        60.0 + (counter % 5) * 0.2,
        700.0 + (counter % 20));
    if (length <= 0 || (size_t)length >= sizeof(payload)) return;
    const esp_err_t err = module_data_service_publish((const uint8_t *)payload,
                                                      (size_t)length);
    if (err != ESP_OK) ESP_LOGW(TAG, "publish failed: %s", esp_err_to_name(err));
}

static bool on_command(const char *event, const char *json, void *context)
{
    (void)context;
    if (!event) return false;
    if (strcmp(event, "start") == 0 || strcmp(event, "stop") == 0 ||
        strcmp(event, "configure") == 0) return true;
    if (strcmp(event, "data") != 0) return false;
    if (!json) return true;

    // 宿主下行命令是 {payload: base64(<模块命令 JSON>)}；解出后按 command 分发。
    cJSON *outer = cJSON_Parse(json);
    const cJSON *encoded = outer ? cJSON_GetObjectItemCaseSensitive(outer, "payload") : NULL;
    if (cJSON_IsString(encoded)) {
        uint8_t decoded[256];
        size_t decoded_length = 0;
        if (mbedtls_base64_decode(decoded, sizeof(decoded), &decoded_length,
                                  (const unsigned char *)encoded->valuestring,
                                  strlen(encoded->valuestring)) == 0) {
            cJSON *command = cJSON_ParseWithLength((const char *)decoded, decoded_length);
            const cJSON *name = command ? cJSON_GetObjectItemCaseSensitive(command, "command") : NULL;
            if (cJSON_IsString(name)) {
                ESP_LOGI(TAG, "host command: %s", name->valuestring);
                if (strcmp(name->valuestring, "ping") == 0) publish_demo_sample();
            }
            cJSON_Delete(command);
        }
    }
    cJSON_Delete(outer);
    return true;
}

static void publish_task(void *arg)
{
    (void)arg;
    while (true) {
        publish_demo_sample();
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static esp_err_t init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    return err;
}

void app_main(void)
{
    ESP_ERROR_CHECK(init_nvs());

    // 身份位置保持固定，重启复用同一张 TLS 证书；首次启动在 NVS 生成 P-256 自签身份。
    const module_transport_runtime_config_t config = {
        .mode = module_transport_mode_from_kconfig(),
        .package_transport = module_transport_package_from_kconfig(),
        .data_service_enabled = true,
        .report_boot_id_in_lan = false,
        .module_id = MODULE_ID,
        .module_instance = CONFIG_APP_PI_DATA_INSTANCE,
        .token = CONFIG_APP_PI_DATA_TOKEN,
        .data_port = (uint16_t)CONFIG_APP_PI_DATA_PORT,
        .package_http_port = (uint16_t)(CONFIG_APP_PI_DATA_PORT + 1),
        .ble_name = CONFIG_APP_PI_DATA_BLE_NAME,
        .identity_nvs_namespace = "devkit_template_id",
        .identity_cert_key = "cert",
        .identity_key_key = "key",
        .package_reader = module_transport_package_read,
        .package_reader_context = (void *)&s_package_assets,
        .command_callback = on_command,
        .command_context = NULL,
        .linkit = &s_linkit_config,
        .wifi_sta_config = &s_wifi_config,
        .package_http_peer = CONFIG_APP_PI_DATA_GATEWAY,
        .recovery_interval_ms = 5000,
    };

    // 必须在第一次数据面 start / TLS accept 之前注入身份与回调。
    ESP_ERROR_CHECK(module_transport_runtime_init(&config));
    ESP_ERROR_CHECK(module_transport_runtime_start());

    if (xTaskCreate(publish_task, "demo_publish", 3072, NULL, 5, NULL) != pdPASS)
        ESP_LOGE(TAG, "failed to create demo publish task");

    ESP_LOGI(TAG, "module template ready: module_id=0x%02X mode=%s pin=%s",
             MODULE_ID, module_transport_mode_name(config.mode),
             module_transport_runtime_pin_sha256());
}
