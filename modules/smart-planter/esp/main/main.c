#include "esp_check.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "linkit.h"
#include "linkit_pins.h"
#include "module_data_service.h"
#include "module_data_tls.h"
#include "module_tls_identity.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/ecp.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"
#include "mbedtls/x509_crt.h"
#include "pi_sensor_device.h"
#include "lcd_st7789.h"
#include "ui_env.h"
#include "power_guard.h"
#include "cJSON.h"
#include "mbedtls/base64.h"

#define LINKIT_TASK_STACK_BYTES 8192U
#define LINKIT_TASK_PRIORITY    8U

#define POGO_MODULE_ID        0x50U /* module type reported in the LNK1 handshake */
#define POGO_CMD_KEEPALIVE    0x7EU
#define POGO_HEARTBEAT_MS     1000U
#define POGO_CMD_MODULE_CONFIG 0x03U
#define POGO_MODULE_CONFIG_INTERVAL_MS 1000U

static const char *TAG = "POGO_DEVICE";

/* 四种传输模式（docs/design/module-ble-transport.md §1/§6）。Kconfig 的
 * choice 只选中一个 APP_PI_TRANSPORT_*；下面换算成编进镜像的能力：
 * fixed_hotspot_lan 不编译也不启动任何 BLE 代码，fixed_ble 只启动 BLE，
 * 双模同时启动 LAN 业务服务与 BLE GATT。 */
#if CONFIG_APP_PI_TRANSPORT_DUAL_BLE_FIRST
#define MODULE_TRANSPORT_MODE "dual_ble_first"
#elif CONFIG_APP_PI_TRANSPORT_DUAL_LAN_FIRST
#define MODULE_TRANSPORT_MODE "dual_lan_first"
#elif CONFIG_APP_PI_TRANSPORT_FIXED_BLE
#define MODULE_TRANSPORT_MODE "fixed_ble"
#else
#define MODULE_TRANSPORT_MODE "fixed_hotspot_lan"
#endif

#if CONFIG_APP_PI_TRANSPORT_FIXED_BLE || CONFIG_APP_PI_TRANSPORT_DUAL_BLE_FIRST || \
    CONFIG_APP_PI_TRANSPORT_DUAL_LAN_FIRST
#define APP_PI_TRANSPORT_HAS_BLE 1
#else
#define APP_PI_TRANSPORT_HAS_BLE 0
#endif
#if CONFIG_APP_PI_TRANSPORT_FIXED_HOTSPOT_LAN || CONFIG_APP_PI_TRANSPORT_DUAL_BLE_FIRST || \
    CONFIG_APP_PI_TRANSPORT_DUAL_LAN_FIRST
#define APP_PI_TRANSPORT_HAS_LAN 1
#else
#define APP_PI_TRANSPORT_HAS_LAN 0
#endif

#if CONFIG_APP_PI_PACKAGE_HOTSPOT_HTTP
#define MODULE_PACKAGE_TRANSPORT "hotspot_lan"
#else
#define MODULE_PACKAGE_TRANSPORT "data"
#endif

#if APP_PI_TRANSPORT_HAS_BLE && !CONFIG_BT_ENABLED
#error "BLE transport modes require CONFIG_BT_ENABLED=y; use module-devkit/firmware-build.sh BLE/DUAL_*"
#endif

/* module-transport-v1 帧在每次 LinkIt 配置帧发送前按当前状态重建：
 * pin_sha256 来自本机 NVS 身份（每台不同），boot_id 每次启动重新生成，
 * ble_key_ready 与 lan_address 会随配对完成、WiFi 拿到地址而变化。 */
static char s_module_transport_config[1024];
static char s_pin_sha256[65];
#if APP_PI_TRANSPORT_HAS_BLE
static char s_boot_id[33];
static uint8_t s_ble_mac[6];
static bool s_ble_mac_ready;
#endif

/* 每次启动生成新的 32 位小写 hex boot_id（16 字节随机数），BLE 挑战-响应
 * 依赖它；纯 LAN 固件不生成也不上报。同时读取 BLE 公共地址（ESP_MAC_BT）。 */
static void init_transport_runtime(void)
{
#if APP_PI_TRANSPORT_HAS_BLE
    uint8_t random[16];
    esp_fill_random(random, sizeof(random));
    for (size_t i = 0; i < sizeof(random); ++i)
        snprintf(s_boot_id + 2 * i, 3, "%02x", random[i]);
    s_boot_id[32] = '\0';
    s_ble_mac_ready = esp_read_mac(s_ble_mac, ESP_MAC_BT) == ESP_OK;
    if (!s_ble_mac_ready)
        ESP_LOGW(TAG, "read BLE MAC failed; ble_address will be omitted");
#endif
}

static size_t build_transport_config(void)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return 0;
    bool ok = cJSON_AddStringToObject(root, "schema", "module-transport-v1") &&
              cJSON_AddStringToObject(root, "transport_mode", MODULE_TRANSPORT_MODE) &&
              cJSON_AddStringToObject(root, "package_transport", MODULE_PACKAGE_TRANSPORT) &&
              cJSON_AddStringToObject(root, "module_instance", CONFIG_APP_PI_DATA_INSTANCE) &&
              cJSON_AddStringToObject(root, "pin_sha256", s_pin_sha256);
#if APP_PI_TRANSPORT_HAS_BLE
    if (ok) {
        ok = cJSON_AddStringToObject(root, "boot_id", s_boot_id) &&
             cJSON_AddStringToObject(root, "ble_name", CONFIG_APP_PI_DATA_BLE_NAME) &&
             cJSON_AddBoolToObject(root, "ble_key_ready", module_data_service_ble_key_ready());
        if (ok && s_ble_mac_ready) {
            char ble_address[18];
            snprintf(ble_address, sizeof(ble_address), "%02x:%02x:%02x:%02x:%02x:%02x",
                     s_ble_mac[0], s_ble_mac[1], s_ble_mac[2],
                     s_ble_mac[3], s_ble_mac[4], s_ble_mac[5]);
            ok = cJSON_AddStringToObject(root, "ble_address", ble_address);
        }
    }
#endif
    char lan_address[16];
    if (ok && module_data_wifi_get_ip(lan_address, sizeof(lan_address))) {
        ok = cJSON_AddStringToObject(root, "lan_address", lan_address) &&
             cJSON_AddNumberToObject(root, "lan_port", CONFIG_APP_PI_DATA_PORT);
    }
    char *printed = ok ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    size_t length = 0;
    if (printed) {
        const size_t printed_length = strlen(printed);
        if (printed_length > 0 && printed_length < sizeof(s_module_transport_config)) {
            memcpy(s_module_transport_config, printed, printed_length + 1);
            length = printed_length;
        }
        cJSON_free(printed);
    }
    return length;
}
static bool s_transport_config_logged;
static bool s_transport_config_attempt_logged;
static bool s_transport_config_overflow_logged;

/* Generated signed host plugin package is embedded in the ESP application
 * image and served through the documented BLE package_get/package_chunk API. */
extern const uint8_t _binary_embedded_package_json_start[];
extern const uint8_t _binary_embedded_package_json_end[];
extern const uint8_t _binary_embedded_package_tar_zst_start[];
extern const uint8_t _binary_embedded_package_tar_zst_end[];

static size_t embedded_package_read(const char *file, uint32_t offset,
                                    uint8_t *buffer, size_t capacity,
                                    uint32_t *total, void *context)
{
    (void)context;
    if (!file || !buffer || !total || !capacity) return 0;
    const uint8_t *begin = NULL;
    const uint8_t *end = NULL;
    if (strcmp(file, "package.json") == 0) {
        begin = _binary_embedded_package_json_start;
        end = _binary_embedded_package_json_end;
    } else if (strcmp(file, "package.tar.zst") == 0) {
        begin = _binary_embedded_package_tar_zst_start;
        end = _binary_embedded_package_tar_zst_end;
    } else {
        return 0;
    }
    const size_t length = (size_t)(end - begin);
    if (!length || length > UINT32_MAX) return 0;
    *total = (uint32_t)length;
    if (offset >= length || !buffer || !capacity) return 0;
    size_t count = length - offset;
    if (count > capacity) count = capacity;
    memcpy(buffer, begin + offset, count);
    return count;
}

#if CONFIG_APP_PI_DATA_ENABLE
static const module_data_wifi_config_t s_wifi_config = {
    .ssid = CONFIG_APP_PI_DATA_SSID,
    .password = CONFIG_APP_PI_DATA_PASSWORD,
    .max_retry = 10,
    .static_ip = CONFIG_APP_PI_DATA_STATIC_IP,
    .netmask = CONFIG_APP_PI_DATA_NETMASK,
    .gateway = CONFIG_APP_PI_DATA_GATEWAY,
};
static module_data_config_t s_pi_data_config;
/* 当前固件实际启动的传输服务：
 * - LAN 业务服务（TLS + mDNS）：fixed_hotspot_lan 与双模；
 * - BLE GATT：fixed_ble（start_ble_only 一次启动核心）与双模（start + start_ble）。
 * fixed_hotspot_lan 不编译也不启动任何 BLE 代码。 */
#if APP_PI_TRANSPORT_HAS_LAN
static bool s_lan_data_service_started;
#endif
static bool s_wifi_started;
static bool s_package_http_started;
#if APP_PI_TRANSPORT_HAS_BLE
static bool s_ble_core_started;
#if !APP_PI_TRANSPORT_HAS_LAN
/* BLE-only：已请求打开一次性 LAN 配对入口（配对后不再重开）。 */
static bool s_pairing_requested;
#endif
#endif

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

#if APP_PI_TRANSPORT_HAS_BLE && APP_PI_TRANSPORT_HAS_LAN
/* 双模：LAN 业务服务就绪后补启动 BLE GATT。 */
static void start_ble_gatt_service(void)
{
    if (s_ble_core_started) return;
    const esp_err_t ble_err = module_data_service_start_ble(CONFIG_APP_PI_DATA_BLE_NAME);
    if (ble_err == ESP_OK) {
        s_ble_core_started = true;
        ESP_LOGI(TAG, "BLE GATT service ready name=%s", CONFIG_APP_PI_DATA_BLE_NAME);
    } else {
        ESP_LOGW(TAG, "BLE data service unavailable: %s; LinkIt/sensors remain active, retry scheduled",
                 esp_err_to_name(ble_err));
    }
}
#endif

#if APP_PI_TRANSPORT_HAS_BLE && !APP_PI_TRANSPORT_HAS_LAN
/* BLE-only：启动 BLE GATT 核心，并在未配对时打开一次性 LAN 配对入口。
 * 配对成功后 module_data_service_ble_key_ready() 变为 true，这里不会再打开
 * 入口；重新配对需清空模块 NVS 密钥（恢复出厂）后重启。 */
static void start_ble_only_service(void)
{
    if (!s_ble_core_started) {
        const esp_err_t ble_err = module_data_service_start_ble_only(
            &s_pi_data_config, pi_command_callback, NULL, CONFIG_APP_PI_DATA_BLE_NAME);
        if (ble_err == ESP_OK) {
            s_ble_core_started = true;
            ESP_LOGI(TAG, "BLE-only service ready name=%s", CONFIG_APP_PI_DATA_BLE_NAME);
        } else {
            ESP_LOGW(TAG, "BLE-only data service unavailable: %s; LinkIt/sensors remain active, retry scheduled",
                     esp_err_to_name(ble_err));
            return;
        }
    }
    if (s_pairing_requested) return;
    if (module_data_service_ble_key_ready()) {
        s_pairing_requested = true;
        ESP_LOGI(TAG, "BLE session key already provisioned; LAN pairing entry stays closed");
        return;
    }
    const esp_err_t pair_err = module_data_service_start_pairing();
    if (pair_err == ESP_OK) {
        s_pairing_requested = true;
        ESP_LOGI(TAG, "BLE not paired: temporary LAN pairing entry open on port %u",
                 (unsigned)CONFIG_APP_PI_DATA_PORT);
    } else if (pair_err == ESP_ERR_INVALID_STATE && module_data_service_ble_key_ready()) {
        /* 检查与启动之间密钥已写入：视为已配对，不再重开入口。 */
        s_pairing_requested = true;
    } else {
        ESP_LOGW(TAG, "BLE pairing LAN entry unavailable: %s; retry scheduled",
                 esp_err_to_name(pair_err));
    }
}
#endif

static bool transport_service_ready(void)
{
#if APP_PI_TRANSPORT_HAS_LAN && APP_PI_TRANSPORT_HAS_BLE
    return s_lan_data_service_started && s_ble_core_started;
#elif APP_PI_TRANSPORT_HAS_LAN
    return s_lan_data_service_started;
#else
    return s_ble_core_started;
#endif
}

static void wifi_recovery_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5000));
#if APP_PI_TRANSPORT_HAS_LAN
        if (!s_lan_data_service_started) {
            ESP_LOGI(TAG, "retry module data service initialization");
            const esp_err_t service_err = module_data_service_start(&s_pi_data_config, pi_command_callback, NULL);
            if (service_err == ESP_OK) s_lan_data_service_started = true;
            else
                ESP_LOGW(TAG, "module data service retry failed: %s; sensor and LinkIt remain active",
                         esp_err_to_name(service_err));
        }
#if APP_PI_TRANSPORT_HAS_BLE
        if (s_lan_data_service_started) start_ble_gatt_service();
#endif
#elif APP_PI_TRANSPORT_HAS_BLE
        start_ble_only_service();
#endif

        // Do not attempt to create a socket or station until lwIP/netif is
        // initialized. If the MDS service itself did not start, keep sensors
        // and LinkIt alive and retry it first.
#if APP_PI_TRANSPORT_HAS_LAN
        if (!s_lan_data_service_started) continue;
#else
        if (!s_ble_core_started) continue;
#endif

        if (!s_wifi_started) {
            ESP_LOGI(TAG, "retry WiFi station connection to configured hotspot");
            const esp_err_t wifi_err = module_data_wifi_start(&s_wifi_config);
            if (wifi_err == ESP_OK) {
                s_wifi_started = true;
#if CONFIG_APP_PI_PACKAGE_HOTSPOT_HTTP
                const esp_err_t http_err = module_data_service_start_package_http(
                    (uint16_t)(CONFIG_APP_PI_DATA_PORT + 1), CONFIG_APP_PI_DATA_GATEWAY);
                if (http_err == ESP_OK) {
                    s_package_http_started = true;
                    ESP_LOGI(TAG, "hotspot package HTTP endpoint ready on port %u",
                             (unsigned)(CONFIG_APP_PI_DATA_PORT + 1));
                } else {
                    ESP_LOGW(TAG, "HTTP package endpoint retry failed: %s; BLE/LinkIt remain active",
                             esp_err_to_name(http_err));
                    module_data_wifi_stop();
                    s_wifi_started = false;
                }
#else
                // 没有单独的热点 HTTP 服务：LAN 业务数据与插件包共用已认证 TCP，
                // BLE 业务数据则由 GATT 承载，插件包走 data 通道。
                s_package_http_started = true;
#if APP_PI_TRANSPORT_HAS_LAN
                ESP_LOGI(TAG, "Pi LAN ready: authenticated TCP carries data and package");
#else
                ESP_LOGI(TAG, "WiFi ready: LAN pairing entry reachable; BLE carries business data");
#endif
#endif
            } else {
                ESP_LOGW(TAG, "WiFi station retry failed: %s; BLE/LinkIt/sensors remain active",
                         esp_err_to_name(wifi_err));
            }
        }

#if APP_PI_TRANSPORT_HAS_BLE && !APP_PI_TRANSPORT_HAS_LAN
        const bool pairing_ready = s_pairing_requested || module_data_service_ble_key_ready();
#else
        const bool pairing_ready = true;
#endif
        if (transport_service_ready() && s_package_http_started && pairing_ready)
            vTaskDelete(NULL);
    }
}
#endif

static const linkit_ext_desc_t s_device_desc = {
    .ext_version    = 1,
    .module_id      = POGO_MODULE_ID,
    .frame_proto_min = 0x0201,
    .frame_proto_max = 0x0201,
    .mtu_uart       = LINKIT_FRAME_MAX_PAYLOAD,
    .mtu_espnow     = 0,
    .uart_high_baud = 2000000,
    .pin_mux_caps   = LINKIT_MUX_UART_DEFAULT,
    .feature_caps   = LINKIT_FC_FRAME_V21 | LINKIT_FC_STREAM,
};

static esp_err_t init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "erase NVS failed");
        err = nvs_flash_init();
    }
    return err;
}

/* ---------------------------------------------------------------- 数据面身份
 *
 * pbr-v2 §0.8.1：Pi 的 LAN 会话要求证书固定（pin_sha256），握手后还校验证书
 * CN == module_id。共享组件默认带的是仓库里为 module 80 预置的那份自签证书——
 * 所有 S3 模块共用同一把私钥，拆一台就等于拿到全体身份。
 *
 * 这里改成每台首次启动时在 NVS 生成 P-256 密钥对并自签 CN=module_id 证书，
 * 私钥不出设备；指纹经 module_config 的 pin_sha256 上报给 Pi 做首次登记。
 * 与 examples/smart-planter、modules/xiaotian/esp 同一套做法。
 *
 * 注意：mbedtls 在 app_main 里生成证书需要更大的主任务栈
 * （CONFIG_ESP_MAIN_TASK_STACK_SIZE，IDF 默认只有 3584，本项目设 8192；
 * 若日志出现 "A stack overflow in task main" 就先加这一项）。
 */
static char s_cert_pem[2048];
static char s_key_pem[1024];

static int s3_random(void *ctx, unsigned char *out, size_t len)
{
    (void)ctx;
    esp_fill_random(out, len);
    return 0;
}

static bool nvs_load_str(nvs_handle_t handle, const char *name, char *out, size_t size)
{
    return nvs_get_str(handle, name, out, &size) == ESP_OK && size > 1;
}

static void init_identity(void)
{
    nvs_handle_t handle;
    ESP_ERROR_CHECK(nvs_open("s3module_id", NVS_READWRITE, &handle));
    if (!nvs_load_str(handle, "cert", s_cert_pem, sizeof(s_cert_pem))
        || !nvs_load_str(handle, "key", s_key_pem, sizeof(s_key_pem))) {
        mbedtls_pk_context key;
        mbedtls_pk_init(&key);
        mbedtls_x509write_cert cert;
        mbedtls_x509write_crt_init(&cert);
        unsigned char serial[16];
        ESP_ERROR_CHECK(mbedtls_pk_setup(&key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)));
        ESP_ERROR_CHECK(mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(key),
                                            s3_random, NULL));
        ESP_ERROR_CHECK(mbedtls_pk_write_key_pem(&key, (unsigned char *)s_key_pem,
                                                  sizeof(s_key_pem)));
        mbedtls_x509write_crt_set_version(&cert, MBEDTLS_X509_CRT_VERSION_3);
        mbedtls_x509write_crt_set_md_alg(&cert, MBEDTLS_MD_SHA256);
        mbedtls_x509write_crt_set_subject_key(&cert, &key);
        mbedtls_x509write_crt_set_issuer_key(&cert, &key);
        esp_fill_random(serial, sizeof(serial));
        serial[0] = (serial[0] & 0x7f) | 1;
        ESP_ERROR_CHECK(mbedtls_x509write_crt_set_serial_raw(&cert, serial, sizeof(serial)));
        char name[32];
        snprintf(name, sizeof(name), "CN=%u", (unsigned)POGO_MODULE_ID);
        ESP_ERROR_CHECK(mbedtls_x509write_crt_set_subject_name(&cert, name));
        ESP_ERROR_CHECK(mbedtls_x509write_crt_set_issuer_name(&cert, name));
        ESP_ERROR_CHECK(mbedtls_x509write_crt_set_validity(&cert, "20260101000000",
                                                           "20560101000000"));
        ESP_ERROR_CHECK(mbedtls_x509write_crt_set_basic_constraints(&cert, 0, -1));
        ESP_ERROR_CHECK(mbedtls_x509write_crt_set_key_usage(&cert,
                             MBEDTLS_X509_KU_DIGITAL_SIGNATURE));
        ESP_ERROR_CHECK(mbedtls_x509write_crt_pem(&cert, (unsigned char *)s_cert_pem,
                                                   sizeof(s_cert_pem), s3_random, NULL));
        ESP_ERROR_CHECK(nvs_set_str(handle, "cert", s_cert_pem));
        ESP_ERROR_CHECK(nvs_set_str(handle, "key", s_key_pem));
        mbedtls_x509write_crt_free(&cert);
        mbedtls_pk_free(&key);
        ESP_LOGI(TAG, "generated per-device TLS identity CN=%u", (unsigned)POGO_MODULE_ID);
    }
    ESP_ERROR_CHECK(nvs_commit(handle));
    nvs_close(handle);
    mbedtls_x509_crt parsed;
    mbedtls_x509_crt_init(&parsed);
    ESP_ERROR_CHECK(mbedtls_x509_crt_parse(&parsed, (unsigned char *)s_cert_pem,
                                            strlen(s_cert_pem) + 1));
    uint8_t digest[32];
    ESP_ERROR_CHECK(mbedtls_sha256(parsed.raw.p, parsed.raw.len, digest, 0));
    for (size_t i = 0; i < sizeof(digest); ++i) sprintf(s_pin_sha256 + 2 * i, "%02x", digest[i]);
    s_pin_sha256[64] = 0;
    mbedtls_x509_crt_free(&parsed);
    ESP_LOGI(TAG, "data-plane identity ready pin=%s", s_pin_sha256);
}

/* Module side drives DET low so the host's pulled-up DET reads "attached". */
static esp_err_t init_device_det(void)
{
    /* 先作为输入释放 DET，释放时间必须长于桥板 400ms 的移除去抖；
     * 旧代码只拉高 250ms，桥板看不到 detach 边沿。 */
    const gpio_config_t input = {
        .pin_bit_mask  = 1ULL << POGO_PIN_DET,
        .mode          = GPIO_MODE_INPUT,
        .pull_up_en    = GPIO_PULLUP_DISABLE,
        .pull_down_en  = GPIO_PULLDOWN_DISABLE,
        .intr_type     = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&input), TAG, "configure DET input failed");
    vTaskDelay(pdMS_TO_TICKS(1200));
    ESP_RETURN_ON_ERROR(gpio_set_level(POGO_PIN_DET, 0), TAG, "drive DET low failed");
    return gpio_set_direction(POGO_PIN_DET, GPIO_MODE_OUTPUT);
}

static const char *flow_state_label(linkit_flow_state_t s)
{
    switch (s) {
    case LINKIT_FLOW_S0_DISCONNECTED:        return "S0_DISCONNECTED";
    case LINKIT_FLOW_S1_ATTACH_DETECT:       return "S1_ATTACH_DETECT";
    case LINKIT_FLOW_S2_LOW_SPEED_HANDSHAKE: return "S2_HANDSHAKING";
    case LINKIT_FLOW_S3_HIGH_SPEED_SWITCH:   return "S3_HIGH_SPEED";
    case LINKIT_FLOW_S4_DUAL_MODE_RUNTIME:   return "S4_WIRED";
    case LINKIT_FLOW_S5_LINK_RECOVERY:       return "S5_RECOVERY";
    default:                                 return "UNKNOWN";
    }
}

static void linkit_task(void *arg)
{
    (void)arg;
    linkit_flow_state_t last_wired = (linkit_flow_state_t)-1;
    bool logged_wired = false;
    TickType_t last_log_tick = 0;
    TickType_t last_config_tick = 0;
    bool config_send_failure_logged = false;
    bool config_task_logged = false;
    linkit_rx_frame_t rx;

    ESP_LOGI(TAG, "LinkIt device pump started, waiting for WHO?...");

    while (true) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(linkit_poll(0));

        while (linkit_read_frame(&rx, 0) == ESP_OK) {
            ESP_LOGI(TAG, "rx frame module=0x%02X msg=%u flags=0x%02X cmd=0x%02X len=%u",
                     rx.frame.module_id, rx.frame.msg_type, rx.frame.flags,
                     rx.frame.cmd_id, rx.frame.payload_len);
            ESP_LOGI(TAG, "LinkIt device state=%d", (int)linkit_get_state());
        }

        TickType_t config_now = xTaskGetTickCount();
        if (!config_task_logged) {
            ESP_LOGI(TAG, "module config task active tick=%lu last=%lu state=%d",
                     (unsigned long)config_now, (unsigned long)last_config_tick,
                     (int)linkit_get_state());
            config_task_logged = true;
        }
        if (linkit_get_state() != LINKIT_STATE_WIRED) {
            /* 只在 WIRED 后发配置帧，并且配置帧后留 80ms 间隔；旧代码每 1 秒
             * 无条件发配置，并在 WIRED 时紧邻再发自带的 0x7E 心跳，后到帧会
             * 覆盖桥板单接收槽里的配置帧，attach 永远发不出来。 */
            last_config_tick = 0;
        } else if (!last_config_tick || (config_now - last_config_tick) >= pdMS_TO_TICKS(POGO_MODULE_CONFIG_INTERVAL_MS)) {
            last_config_tick = config_now;
            /* 每次配置帧都按当前状态重建：配对完成会改变 ble_key_ready，
             * WiFi 拿到地址后才会出现 lan_address/lan_port。 */
            const size_t config_length = build_transport_config();
            if (config_length == 0U || config_length > LINKIT_FRAME_MAX_PAYLOAD) {
                if (!s_transport_config_overflow_logged) {
                    ESP_LOGE(TAG, "module-transport-v1 frame build failed or exceeds %u bytes; Pi will not register this module",
                             (unsigned)LINKIT_FRAME_MAX_PAYLOAD);
                    s_transport_config_overflow_logged = true;
                }
            } else {
                linkit_frame_t config_frame = {
                    .module_id = POGO_MODULE_ID,
                    .msg_type = LINKIT_MSG_STREAM,
                    .flags = LINKIT_FLAG_NONE,
                    .cmd_id = POGO_CMD_MODULE_CONFIG,
                    .seq = 0,
                    .payload = (const uint8_t *)s_module_transport_config,
                    .payload_len = (uint16_t)config_length,
                };
                const esp_err_t config_send_err = linkit_write_frame(&config_frame, 0);
                if (!s_transport_config_attempt_logged) {
                    ESP_LOGI(TAG, "module config attempt linkit_state=%d mode=%s package=%s result=%s",
                             (int)linkit_get_state(), MODULE_TRANSPORT_MODE, MODULE_PACKAGE_TRANSPORT,
                             esp_err_to_name(config_send_err));
                    s_transport_config_attempt_logged = true;
                }
                if (config_send_err == ESP_OK && !s_transport_config_logged) {
                    ESP_LOGI(TAG, "module transport config sent mode=%s package=%s result=ESP_OK",
                             MODULE_TRANSPORT_MODE, MODULE_PACKAGE_TRANSPORT);
                    s_transport_config_logged = true;
                    config_send_failure_logged = false;
                } else if (config_send_err != ESP_OK && config_send_err != ESP_ERR_LINKIT_NOT_LINKED &&
                           !config_send_failure_logged) {
                    ESP_LOGW(TAG, "module transport config send failed result=%s", esp_err_to_name(config_send_err));
                    config_send_failure_logged = true;
                }
            }
            /* SDK device 侧自带 keepalive，这里不再额外发 0x7E。 */
            vTaskDelay(pdMS_TO_TICKS(80));
        }

        vTaskDelay(pdMS_TO_TICKS(10));

        TickType_t now_tick = xTaskGetTickCount();
        if ((now_tick - last_log_tick) < pdMS_TO_TICKS(2000)) {
            continue;
        }
        last_log_tick = now_tick;

        linkit_link_status_t st = {0};
        if (linkit_get_link_status(&st) != ESP_OK) {
            ESP_LOGW(TAG, "[LINK] status unavailable");
            continue;
        }

        if (st.wired_state == LINKIT_FLOW_S4_DUAL_MODE_RUNTIME) {
            if (!logged_wired) {
                ESP_LOGI(TAG, "==== HANDSHAKE OK -> WIRED ====");
                logged_wired = true;
            }
            ESP_LOGI(TAG, "[LINK] %s peer=%02X:%02X:%02X:%02X:%02X:%02X type=%s mtu=%u",
                     flow_state_label(st.wired_state),
                     st.peer_mac[0], st.peer_mac[1], st.peer_mac[2],
                     st.peer_mac[3], st.peer_mac[4], st.peer_mac[5],
                     st.module_type, st.active_mtu);
        } else if (st.wired_state != last_wired) {
            ESP_LOGW(TAG, "[LINK] %s -> %s  waiting for handshake",
                     flow_state_label(last_wired), flow_state_label(st.wired_state));
            logged_wired = false;
            last_config_tick = 0;
        }
        last_wired = st.wired_state;
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(init_nvs());
    // 数据面身份必须在第一次 module_data_service_start() 之前就绪：
    // module_data_tls 在首次 accept 时就锁定了配置，start 之后再注入无效。
    init_identity();
    init_transport_runtime();
#if APP_PI_TRANSPORT_HAS_BLE
    ESP_LOGI(TAG, "transport mode=%s package=%s boot_id=%s ble_name=%s",
             MODULE_TRANSPORT_MODE, MODULE_PACKAGE_TRANSPORT, s_boot_id,
             CONFIG_APP_PI_DATA_BLE_NAME);
#else
    ESP_LOGI(TAG, "transport mode=%s package=%s", MODULE_TRANSPORT_MODE, MODULE_PACKAGE_TRANSPORT);
#endif
    module_data_tls_set_identity(s_cert_pem, s_key_pem, s_pin_sha256);
    ESP_ERROR_CHECK(init_device_det());
    const esp_err_t sensor_err = pi_sensor_device_start();
    if (sensor_err != ESP_OK) ESP_LOGW(TAG, "sensor startup failed: %s; continuing communications", esp_err_to_name(sensor_err));
    power_guard_start();

    if (lcd_st7789_init() == ESP_OK && lcd_st7789_start() == ESP_OK) {
        ui_env_start();
        ESP_LOGI(TAG, "LCD UI started");
    } else {
        ESP_LOGW(TAG, "LCD init failed; continuing without display");
    }

#if CONFIG_APP_PI_DATA_ENABLE
    esp_err_t netif_err = esp_netif_init();
    if (netif_err != ESP_OK && netif_err != ESP_ERR_INVALID_STATE)
        ESP_LOGW(TAG, "ESP-NETIF init failed: %s; Pi networking will retry while sensors/LinkIt remain active",
                 esp_err_to_name(netif_err));
    esp_err_t event_loop_err = esp_event_loop_create_default();
    if (event_loop_err != ESP_OK && event_loop_err != ESP_ERR_INVALID_STATE)
        ESP_LOGW(TAG, "default event loop init failed: %s", esp_err_to_name(event_loop_err));

    s_pi_data_config = (module_data_config_t){
        .module_id = POGO_MODULE_ID,
        .module_instance = CONFIG_APP_PI_DATA_INSTANCE,
        .token = CONFIG_APP_PI_DATA_TOKEN,
        .port = CONFIG_APP_PI_DATA_PORT,
#if APP_PI_TRANSPORT_HAS_BLE
        .boot_id = s_boot_id,
#endif
    };
    module_data_service_set_package_reader(embedded_package_read, NULL);
#if APP_PI_TRANSPORT_HAS_LAN
    /* LAN-only 与双模：先启动 LAN 业务服务（TLS + mDNS）；双模随后补 BLE GATT。 */
    const esp_err_t service_err = module_data_service_start(&s_pi_data_config, pi_command_callback, NULL);
    if (service_err == ESP_OK) {
        s_lan_data_service_started = true;
#if APP_PI_TRANSPORT_HAS_BLE
        start_ble_gatt_service();
#endif
    } else {
        ESP_LOGW(TAG, "module data service start failed: %s; LinkIt/sensors remain active, retry scheduled",
                 esp_err_to_name(service_err));
    }
#elif APP_PI_TRANSPORT_HAS_BLE
    /* BLE-only：只启动 BLE GATT（不监听 LAN 业务端口、不广播 mDNS），未配对时
     * 打开临时 LAN 配对入口。 */
    start_ble_only_service();
#endif
#endif

    linkit_device_config_t config = LINKIT_DEVICE_CONFIG_DEFAULT();
    config.device_ext_desc = &s_device_desc;
    ESP_ERROR_CHECK(linkit_device_install(&config));

    BaseType_t ok = xTaskCreate(linkit_task, "linkit_service",
                                LINKIT_TASK_STACK_BYTES, NULL,
                                LINKIT_TASK_PRIORITY, NULL);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "failed to create LinkIt service task");
        return;
    }

#if CONFIG_APP_PI_DATA_ENABLE
    ok = xTaskCreate(pi_data_task, "pi_data_test", 4096, NULL, 4, NULL);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "failed to create Orange Pi data task");
        return;
    }
    ok = xTaskCreate(disconnect_button_task, "disconnect_button", 8192, NULL, 4, NULL);
    if (ok != pdPASS) ESP_LOGE(TAG, "failed to create module disconnect button task");
    if (!transport_service_ready() || !s_wifi_started || !s_package_http_started) {
        ok = xTaskCreate(wifi_recovery_task, "data_service_recovery", 4096, NULL, 3, NULL);
        if (ok != pdPASS) ESP_LOGE(TAG, "failed to create data service recovery task; sensors/LinkIt remain active");
    }
#endif

    ESP_LOGI(TAG, "pogo device ready: TX=GPIO%d RX=GPIO%d DET=GPIO%d (module_id=0x%02X)",
             POGO_PIN_TX, POGO_PIN_RX, POGO_PIN_DET, POGO_MODULE_ID);
}
