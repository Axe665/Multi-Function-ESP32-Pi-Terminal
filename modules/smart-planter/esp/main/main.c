#include "esp_check.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "linkit_pins.h"
#include "module_data_service.h"
#include "module_transport_runtime.h"
#include "pi_sensor_device.h"
#include "lcd_st7789.h"
#include "ui_env.h"
#include "power_guard.h"
#include "cJSON.h"
#include "mbedtls/base64.h"

#define POGO_MODULE_ID 0x50U /* module type reported in the LNK1 handshake */
#define POGO_CMD_MODULE_CONFIG 0x03U
#define POGO_MODULE_CONFIG_INTERVAL_MS 1000U

static const char *TAG = "POGO_DEVICE";

/* 四种传输模式与 module-transport-v1 上报已统一到共享传输运行时
 * （esp/shared/module_transport_runtime）。本文件只保留花盆业务：
 * 传感器采样、供电状态、业务命令 request_disconnect 与本地按键断开。 */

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

/* 内嵌签名包由 module-devkit/tools/package_tool.py 签名生成后放到工程根目录；
 * 运行时通过统一的 package_get/package_chunk 读取器提供给宿主。 */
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

static bool pi_command_callback(const char *event, const char *json, void *context)
{
    (void)context;
    ESP_LOGI(TAG, "Orange Pi command event=%s payload=%s", event ? event : "", json ? json : "");
    if (event && strcmp(event, "data") == 0 && json) {
        cJSON *outer = cJSON_Parse(json);
        const cJSON *encoded = outer ? cJSON_GetObjectItemCaseSensitive(outer, "payload") : NULL;
        ESP_LOGI(TAG, "terminal data command envelope parsed=%d payload_string=%d",
                 outer != NULL, cJSON_IsString(encoded));
        if (cJSON_IsString(encoded)) {
            uint8_t decoded[256]; size_t decoded_length = 0;
            const int decode_result = mbedtls_base64_decode(decoded, sizeof(decoded), &decoded_length,
                                      (const unsigned char *)encoded->valuestring,
                                      strlen(encoded->valuestring));
            ESP_LOGI(TAG, "terminal data command base64 result=%d decoded_bytes=%u",
                     decode_result, (unsigned)decoded_length);
            if (decode_result == 0) {
                cJSON *command = cJSON_ParseWithLength((const char *)decoded, decoded_length);
                const cJSON *name = command ? cJSON_GetObjectItemCaseSensitive(command, "command") : NULL;
                ESP_LOGI(TAG, "terminal data command JSON parsed=%d name=%s",
                         command != NULL, cJSON_IsString(name) ? name->valuestring : "<missing>");
                if (cJSON_IsString(name) && strcmp(name->valuestring, "request_disconnect") == 0) {
                    ESP_LOGI(TAG, "terminal request_disconnect command recognized");
                    const esp_err_t result = module_data_service_request_disconnect("maintenance", false);
                    ESP_LOGI(TAG, "terminal requested module disconnect: %s", esp_err_to_name(result));
                    cJSON_Delete(command); cJSON_Delete(outer);
                    return result == ESP_OK;
                }
                cJSON_Delete(command);
            }
        }
        cJSON_Delete(outer);
    }
    return event && (!strcmp(event, "start") || !strcmp(event, "stop") || !strcmp(event, "configure") || !strcmp(event, "data"));
}

static void pi_data_task(void *arg)
{
    (void)arg;
    uint32_t count = 0;
    while (true) {
        pi_sensor_sample_t sample = {0};
        pi_sensor_device_latest(&sample);
        char temperature[24] = "null", humidity[24] = "null";
        char pressure[24] = "null", light[24] = "null";
        char battery_v[24] = "null", battery_pct[24] = "null";
        if (sample.temperature_valid) snprintf(temperature, sizeof(temperature), "%.2f", sample.temperature_c);
        if (sample.humidity_valid) snprintf(humidity, sizeof(humidity), "%.2f", sample.humidity_rh);
        if (sample.pressure_valid) snprintf(pressure, sizeof(pressure), "%.2f", sample.pressure_hpa);
        if (sample.light_valid) snprintf(light, sizeof(light), "%.1f", sample.light_lux);
        if (sample.battery_valid) {
            snprintf(battery_v, sizeof(battery_v), "%.2f", sample.battery_volts);
            snprintf(battery_pct, sizeof(battery_pct), "%d", sample.battery_percent);
        }
        char payload[768];
        const int length = snprintf(payload, sizeof(payload),
                                    "{\"source\":\"s3_sensor_module\",\"heartbeat\":%lu,\"linkit\":\"wired-compatible\","
                                    "\"temperature_C\":%s,\"humidity_RH\":%s,\"pressure_hPa\":%s,\"light_lux\":%s,"
                                     "\"battery_V\":%s,\"battery_pct\":%s,"
                                     "\"power_source\":\"%s\",\"external_power\":%s,\"charging\":null,"
                                     "\"power_protection\":\"%s\"}",
                                    (unsigned long)count++, temperature, humidity, pressure, light,
                                     battery_v, battery_pct, power_guard_source(), power_guard_external_json(), power_guard_status());
        if (length <= 0 || (size_t)length >= sizeof(payload)) { vTaskDelay(pdMS_TO_TICKS(2000)); continue; }
        ESP_LOGI(TAG, "sensor payload: %s", payload);
        const esp_err_t err = module_data_service_publish((const uint8_t *)payload, (size_t)length);
        if (err == ESP_OK) ESP_LOGI(TAG, "Orange Pi test data published");
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}

static void disconnect_button_task(void *arg)
{
    (void)arg;
    const gpio_config_t button = {
        .pin_bit_mask = 1ULL << BOOT_BTN_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&button) != ESP_OK) { vTaskDelete(NULL); return; }
    unsigned held_ticks = 0;
    bool issued = false;
    ESP_LOGI(TAG, "module disconnect button GPIO%d ready: hold 1 second", BOOT_BTN_PIN);
    for (;;) {
        if (gpio_get_level(BOOT_BTN_PIN) == 0) {
            if (held_ticks < 50) ++held_ticks;
            if (held_ticks >= 50 && !issued) {
                issued = true;
                const esp_err_t result = module_data_service_request_disconnect("user_button", false);
                ESP_LOGI(TAG, "local module button disconnect result=%s", esp_err_to_name(result));
            }
        } else { held_ticks = 0; issued = false; }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static esp_err_t init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "erase NVS failed");
        err = nvs_flash_init();
    }
    return err;
}

void app_main(void)
{
    ESP_ERROR_CHECK(init_nvs());

    /* 配置帧里的身份、boot_id、BLE 字段与 LAN 地址由运行时统一维护；模块只
     * 提供自己的 NVS 身份位置、业务实例名与 WiFi/命令回调。 */
    const module_transport_runtime_config_t runtime_config = {
        .mode = module_transport_mode_from_kconfig(),
        .package_transport = module_transport_package_from_kconfig(),
#if CONFIG_APP_PI_DATA_ENABLE
        .data_service_enabled = true,
#else
        .data_service_enabled = false,
#endif
        /* 历史兼容：花盆 LAN-only 固件不上报 boot_id；宿主允许省略。 */
        .report_boot_id_in_lan = false,
        .module_id = POGO_MODULE_ID,
        .module_instance = CONFIG_APP_PI_DATA_INSTANCE,
        .token = CONFIG_APP_PI_DATA_TOKEN,
        .data_port = (uint16_t)CONFIG_APP_PI_DATA_PORT,
        .package_http_port = (uint16_t)(CONFIG_APP_PI_DATA_PORT + 1),
        .ble_name = CONFIG_APP_PI_DATA_BLE_NAME,
        .identity_nvs_namespace = "s3module_id",
        .identity_cert_key = "cert",
        .identity_key_key = "key",
        .package_reader = module_transport_package_read,
        .package_reader_context = (void *)&s_package_assets,
        .command_callback = pi_command_callback,
        .command_context = NULL,
        .linkit = &s_linkit_config,
        .wifi_sta_config = &s_wifi_config,
        .package_http_peer = CONFIG_APP_PI_DATA_GATEWAY,
        .recovery_interval_ms = 5000,
    };
    /* 数据面身份必须在第一次 module_data_service_start() 之前就绪：
     * module_data_tls 在首次 accept 时就锁定了配置，start 之后再注入无效。 */
    ESP_ERROR_CHECK(module_transport_runtime_init(&runtime_config));

    const esp_err_t sensor_err = pi_sensor_device_start();
    if (sensor_err != ESP_OK) ESP_LOGW(TAG, "sensor startup failed: %s; continuing communications", esp_err_to_name(sensor_err));
    power_guard_start();

    if (lcd_st7789_init() == ESP_OK && lcd_st7789_start() == ESP_OK) {
        ui_env_start();
        ESP_LOGI(TAG, "LCD UI started");
    } else {
        ESP_LOGW(TAG, "LCD init failed; continuing without display");
    }

    /* 运行时负责 DET 释放、LinkIt 安装、LAN/BLE/双模服务、BLE-only 配对入口、
     * WiFi 重连与热点包 HTTP 的启动/恢复。 */
    ESP_ERROR_CHECK(module_transport_runtime_start());

#if CONFIG_APP_PI_DATA_ENABLE
    BaseType_t ok = xTaskCreate(pi_data_task, "pi_data_test", 4096, NULL, 4, NULL);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "failed to create Orange Pi data task");
        return;
    }
    ok = xTaskCreate(disconnect_button_task, "disconnect_button", 8192, NULL, 4, NULL);
    if (ok != pdPASS) ESP_LOGE(TAG, "failed to create module disconnect button task");
#endif

    ESP_LOGI(TAG, "pogo device ready: TX=GPIO%d RX=GPIO%d DET=GPIO%d (module_id=0x%02X)",
             POGO_PIN_TX, POGO_PIN_RX, POGO_PIN_DET, POGO_MODULE_ID);
}
