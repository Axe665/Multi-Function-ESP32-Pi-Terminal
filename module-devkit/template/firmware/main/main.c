// 旧模板骨架：控制面仍使用已过时的 module_control_service。
// 新模块参考 modules/smart-planter 与 modules/xiaotian，不要照抄本文件的通信实现。
#include "module_data_service.h"
#include "module_control_service.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "esp_netif.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define MODULE_ID @MODULE_ID@
static const char *TAG = "module";

extern const uint8_t _binary_embedded_package_json_start[];
extern const uint8_t _binary_embedded_package_json_end[];
extern const uint8_t _binary_embedded_package_tar_zst_start[];
extern const uint8_t _binary_embedded_package_tar_zst_end[];

static size_t package_reader(const char *file, uint32_t offset, uint8_t *buffer,
                             size_t capacity, uint32_t *total, void *context) {
    (void)context;
    const uint8_t *start = NULL, *end = NULL;
    if (strcmp(file, "package.json") == 0) {
        start = _binary_embedded_package_json_start; end = _binary_embedded_package_json_end;
    } else if (strcmp(file, "package.tar.zst") == 0) {
        start = _binary_embedded_package_tar_zst_start; end = _binary_embedded_package_tar_zst_end;
    } else return 0;
    size_t size = (size_t)(end - start);
    if (!size || offset >= size || !buffer || !capacity || !total) return 0;
    *total = (uint32_t)size;
    if (capacity > size - offset) capacity = size - offset;
    memcpy(buffer, start + offset, capacity);
    return capacity;
}

static bool on_command(const char *event, const char *json, void *context) {
    (void)context;
    ESP_LOGI(TAG, "command event=%s payload=%s", event ? event : "", json ? json : "");
    // Replace this callback with the module's hardware command dispatcher.
    if (event && strcmp(event, "data") == 0)
        module_data_service_publish((const uint8_t *)"{\"status\":\"ok\"}", 15);
    return true;
}

// 最小数据源：每秒发布一条模拟读数，字段对齐 manifest 的 sample.demo。
// shortcut: 这里没有传感器驱动；换真实采样时保留字段名和发布节奏。
static void publish_task(void *arg) {
    (void)arg;
    uint32_t counter = 0;
    char payload[192];
    while (true) {
        const int len = snprintf(payload, sizeof payload,
            "{\"value_a\":%.1f,\"value_b\":%.1f,\"value_c\":%.1f,"
            "\"online\":true,\"received_at\":%" PRId64 "}",
            24.0 + (counter % 10) * 0.1, 60.0 + (counter % 5) * 0.2,
            700.0 + (counter % 20), (int64_t)(esp_timer_get_time() / 1000));
        if (len > 0) module_data_service_publish((const uint8_t *)payload, (size_t)len);
        counter++;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void app_main(void) {
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    module_data_config_t config = {
        .module_id = MODULE_ID,
        .module_instance = CONFIG_MODULE_INSTANCE,
        .token = CONFIG_MODULE_TOKEN,
        .port = CONFIG_MODULE_PORT,
        .module_type = "DEMO",
        .display_name = "Demo Module",
    };
    module_data_service_set_package_reader(package_reader, NULL);
    const module_control_service_config_t control = {
        .module_id = MODULE_ID,
#if CONFIG_MODULE_TRANSPORT_BLE
        .transport_mode = "fixed_ble",
#else
        .transport_mode = "fixed_hotspot_lan",
#endif
        .package_transport = "data", .module_type = "module",
        /* LAN 会话的信任锚：SHA256(本机 TLS 证书 DER) 的 64 位 hex。
         *
         * 本模板没有自带 TLS 身份（用的是共享组件里的默认身份 module 80），与新
         * module_id 不匹配，所以这里留 NULL —— 宿主会报「LAN 缺少已登记的证书
         * 指纹（pin_sha256）」，LAN 会话起不来。要跑通 LAN，照
         * modules/smart-planter/esp/main/main.c 的 init_identity() 在
         * NVS 里生成自己的 P-256 自签证书、算 pin，然后：
         *   1) 把 pin 填到这里；
         *   2) 在 module_data_service_start() 之前调 module_data_tls_set_identity()。
         * BLE 模式不需要这一项。 */
        .pin_sha256 = NULL,
        .module_instance = CONFIG_MODULE_INSTANCE,
    };
    ESP_ERROR_CHECK(module_control_service_start(&control));
    ESP_ERROR_CHECK(module_data_service_start(&config, on_command, NULL));
#if CONFIG_MODULE_TRANSPORT_BLE
    ESP_ERROR_CHECK(module_data_service_start_ble(CONFIG_MODULE_BLE_NAME));
#else
    const module_data_wifi_config_t wifi = {
        .ssid = CONFIG_PI_HOTSPOT_SSID, .password = CONFIG_PI_HOTSPOT_PASSWORD,
        .max_retry = 10, .static_ip = CONFIG_PI_MODULE_STATIC_IP,
        .netmask = CONFIG_PI_MODULE_NETMASK, .gateway = CONFIG_PI_HOTSPOT_GATEWAY,
    };
    ESP_ERROR_CHECK(module_data_wifi_start(&wifi));
#endif
    xTaskCreate(publish_task, "publish", 3072, NULL, 5, NULL);
    ESP_LOGI(TAG, "module data service started");
}
