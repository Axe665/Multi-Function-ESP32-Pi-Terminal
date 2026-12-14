// Xiaotian 红外护栏模块固件（module_id 81 / 0x51）。
//
// 形态：module-devkit 标准模块（LinkIt 控制面 + module_data_service LAN TLS 数据面）。
// 业务基线：projects/xiaotian-pogo/firmware（2026-11-18 v2.1.0）——GPIO4 红外采样、
// 20 ms 去抖状态机、记录租约、USB 串口 JSON console 都原样保留。
//
// 与 v2.1.0 的差异只有「通道」：
//   - 自建 HTTPS 8443 /v1/rpc          →  module_data_service LAN TLS 4580
//   - module_config 带 business_adapter/https_port  →  标准四字段 + pin_sha256
//   - 证书 CN=<device_id>              →  CN=81（宿主 HotspotLanTransport 校验 CN==module_id）
//   - 每台设备的 TLS 身份只在模块内部使用，pin_sha256 通过控制面上报
//   - 插件包由本固件内嵌，宿主用 package_get/package_chunk 拉取（不再预装）
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#include "cJSON.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "linkit.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"
#include "mbedtls/x509_crt.h"
#include "module_control_service.h"
#include "module_data_service.h"
#include "module_data_tls.h"
#include "nvs_flash.h"
#include "node_state.h"

#define MODULE_ID 81
#define VERSION "3.0.0"
#define IR_GPIO CONFIG_XT_IR_GPIO
#define PUBLISH_PERIOD_MS 2000
#define IDENTITY_NVS "xiaotian81"

static const char *TAG = "xiaotian";

static xt_state_t s_state;
static SemaphoreHandle_t s_lock;
static char s_device_id[32];
static char s_boot_id[33];
static char s_pin_sha256[65];
static char s_cert_pem[2048];
static char s_key_pem[1024];
static bool s_data_started;

// 内嵌签名包（文件名决定符号名，不能改）。
extern const uint8_t _binary_embedded_package_json_start[];
extern const uint8_t _binary_embedded_package_json_end[];
extern const uint8_t _binary_embedded_package_tar_zst_start[];
extern const uint8_t _binary_embedded_package_tar_zst_end[];

static size_t package_reader(const char *file, uint32_t offset, uint8_t *buffer,
                             size_t capacity, uint32_t *total, void *context)
{
    (void)context;
    const uint8_t *start = NULL, *end = NULL;
    if (strcmp(file, "package.json") == 0) {
        start = _binary_embedded_package_json_start;
        end = _binary_embedded_package_json_end;
    } else if (strcmp(file, "package.tar.zst") == 0) {
        start = _binary_embedded_package_tar_zst_start;
        end = _binary_embedded_package_tar_zst_end;
    } else {
        return 0;
    }
    const size_t size = (size_t)(end - start);
    if (!size || offset >= size || !buffer || !capacity || !total) return 0;
    *total = (uint32_t)size;
    if (capacity > size - offset) capacity = size - offset;
    memcpy(buffer, start + offset, capacity);
    return capacity;
}

static int s3_random(void *ctx, unsigned char *out, size_t n)
{
    (void)ctx;
    esp_fill_random(out, n);
    return 0;
}

static void hex_bytes(const uint8_t *in, size_t n, char *out)
{
    for (size_t i = 0; i < n; ++i) sprintf(out + 2 * i, "%02x", in[i]);
    out[2 * n] = 0;
}

static bool nvs_load(nvs_handle_t handle, const char *name, char *out, size_t size)
{
    return nvs_get_str(handle, name, out, &size) == ESP_OK && size > 1;
}

// 每台模块首次启动生成 P-256 自签身份，CN 必须是十进制 module_id（宿主校验 CN==81）。
// 私钥只留在本机 NVS，不随固件分发。
static void init_identity(void)
{
    nvs_handle_t handle;
    ESP_ERROR_CHECK(nvs_open(IDENTITY_NVS, NVS_READWRITE, &handle));
    if (!nvs_load(handle, "cert", s_cert_pem, sizeof(s_cert_pem)) ||
        !nvs_load(handle, "key", s_key_pem, sizeof(s_key_pem))) {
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
        snprintf(name, sizeof(name), "CN=%u", (unsigned)MODULE_ID);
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
        ESP_LOGI(TAG, "generated per-device TLS identity CN=%u", (unsigned)MODULE_ID);
    }
    ESP_ERROR_CHECK(nvs_commit(handle));
    nvs_close(handle);

    mbedtls_x509_crt parsed;
    mbedtls_x509_crt_init(&parsed);
    ESP_ERROR_CHECK(mbedtls_x509_crt_parse(&parsed, (unsigned char *)s_cert_pem,
                                            strlen(s_cert_pem) + 1));
    uint8_t digest[32];
    ESP_ERROR_CHECK(mbedtls_sha256(parsed.raw.p, parsed.raw.len, digest, 0));
    hex_bytes(digest, sizeof(digest), s_pin_sha256);
    mbedtls_x509_crt_free(&parsed);
    ESP_LOGI(TAG, "identity ready pin=%s", s_pin_sha256);
}

static cJSON *error_json(const char *why)
{
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", false);
    cJSON_AddStringToObject(j, "error", why);
    return j;
}

static const char *str_of(const cJSON *j, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(j, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static bool identifier(const char *s)
{
    if (!s || !s[0] || strlen(s) > 64) return false;
    for (; *s; ++s)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') ||
              (*s >= '0' && *s <= '9') || *s == '-' || *s == '_')) return false;
    return true;
}

static bool number_of(const cJSON *j, const char *key, uint32_t *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(j, key);
    if (!cJSON_IsNumber(v) || !isfinite(v->valuedouble) || v->valuedouble < 0 ||
        v->valuedouble > UINT32_MAX || floor(v->valuedouble) != v->valuedouble) return false;
    *out = (uint32_t)v->valuedouble;
    return true;
}

// 调用方必须持有 s_lock。
static cJSON *status_json(void)
{
    xt_tick(&s_state, esp_timer_get_time() / 1000);
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", true);
    cJSON_AddStringToObject(j, "schema", "xiaotian.node.v3");
    cJSON_AddStringToObject(j, "app", "xiaotian_ir_fence");
    cJSON_AddStringToObject(j, "version", VERSION);
    cJSON_AddStringToObject(j, "device_id", s_device_id);
    cJSON_AddStringToObject(j, "boot_id", s_boot_id);
    cJSON_AddNumberToObject(j, "uptime_ms", (double)(esp_timer_get_time() / 1000));
    cJSON_AddNumberToObject(j, "revision", s_state.revision);
    cJSON_AddBoolToObject(j, "enabled", s_state.enabled);
    cJSON_AddStringToObject(j, "mode", s_state.enabled ? "monitoring" : "standby");
    cJSON_AddNumberToObject(j, "gpio", IR_GPIO);
    cJSON_AddNumberToObject(j, "stable", s_state.stable);
    cJSON_AddStringToObject(j, "state",
        !s_state.enabled ? "unknown"
                         : s_state.stable < 0 ? "initializing"
                                              : s_state.stable ? "clear" : "blocked");
    cJSON_AddNumberToObject(j, "changes", s_state.changes);
    cJSON_AddNumberToObject(j, "seq", s_state.seq);
    cJSON_AddBoolToObject(j, "recording", s_state.session[0] != 0);
    cJSON_AddNumberToObject(j, "record_epoch", s_state.record_epoch);
    cJSON_AddNumberToObject(j, "lease_remaining_ms",
        s_state.session[0] ? (double)(s_state.lease_until_ms - esp_timer_get_time() / 1000) : 0.0);
    const bool wired = linkit_get_state() == LINKIT_STATE_WIRED;
    cJSON *pogo = cJSON_AddObjectToObject(j, "pogo");
    cJSON_AddNumberToObject(pogo, "module_id", MODULE_ID);
    cJSON_AddBoolToObject(pogo, "wired", wired);
    cJSON_AddStringToObject(pogo, "state", wired ? "wired" : "waiting");
    // module_control_service 自己消费 LinkIt 帧，应用侧不再统计 rx_frames；
    // 保留字段是为了不破坏既有页面/脚本的读取路径。
    cJSON_AddNumberToObject(pogo, "rx_frames", 0);
    cJSON_AddStringToObject(j, "business_transport", "fixed_hotspot_lan");
    cJSON_AddNumberToObject(j, "port", CONFIG_APP_PI_DATA_PORT);
    cJSON_AddBoolToObject(j, "data_started", s_data_started);
    return j;
}

static bool revision_matches(const cJSON *j)
{
    uint32_t rev;
    const char *boot = str_of(j, "boot_id");
    return boot && !strcmp(boot, s_boot_id) && number_of(j, "if_revision", &rev) &&
           rev == s_state.revision;
}

// 调用方必须持有 s_lock。
static cJSON *rpc_locked(const cJSON *j, bool local)
{
    const char *op = str_of(j, "op");
    if (!op) return error_json("missing_op");

    if (!strcmp(op, "set_wifi")) {
        // v2.1.0 允许经 USB 现场改 Wi-Fi；标准模块形态下 Wi-Fi 由构建期
        // Kconfig（PI_MODULE_NET 固定热点）决定，不再接受运行时改 Wi-Fi。
        (void)local;
        return error_json("wifi_managed_by_build_config");
    }
    if (!strcmp(op, "provision")) {
        if (!local) return error_json("usb_only");
        cJSON *r = cJSON_CreateObject();
        cJSON_AddBoolToObject(r, "ok", true);
        cJSON_AddStringToObject(r, "device_id", s_device_id);
        cJSON_AddStringToObject(r, "pin_sha256", s_pin_sha256);
        cJSON_AddStringToObject(r, "token", CONFIG_APP_PI_DATA_TOKEN);
        cJSON_AddNumberToObject(r, "port", CONFIG_APP_PI_DATA_PORT);
        return r;
    }

    xt_tick(&s_state, esp_timer_get_time() / 1000);
    cJSON *r = NULL;
    if (!strcmp(op, "status")) {
        r = status_json();
    } else if (!strcmp(op, "enable") || !strcmp(op, "disable")) {
        if (!revision_matches(j)) {
            r = error_json("stale_revision_or_boot");
        } else {
            if (!strcmp(op, "enable")) xt_enable(&s_state, esp_timer_get_time());
            else xt_disable(&s_state);
            r = status_json();
        }
    } else if (!strcmp(op, "record_start") || !strcmp(op, "record_keepalive") ||
               !strcmp(op, "record_stop") || !strcmp(op, "events")) {
        const char *owner = str_of(j, "owner");
        const char *session = str_of(j, "session");
        const char *boot = str_of(j, "boot_id");
        if (!identifier(owner) || !identifier(session)) {
            r = error_json("invalid_owner_or_session");
        } else if (!boot || strcmp(boot, s_boot_id)) {
            r = error_json("stale_boot");
        } else if (!strcmp(op, "record_start")) {
            if (!xt_record_start(&s_state, owner, session, esp_timer_get_time() / 1000))
                r = error_json("disabled_or_other_session_active");
            else
                r = status_json();
        } else if (!strcmp(owner, s_state.owner) && !strcmp(session, s_state.session) &&
                   s_state.session[0]) {
            if (!strcmp(op, "record_stop")) {
                xt_record_stop(&s_state);
                r = status_json();
            } else if (!strcmp(op, "record_keepalive")) {
                xt_record_keepalive(&s_state, owner, session, esp_timer_get_time() / 1000);
                r = status_json();
            } else {
                uint32_t after;
                if (!number_of(j, "after_seq", &after)) {
                    r = error_json("invalid_after_seq");
                } else {
                    r = status_json();
                    cJSON *events = cJSON_AddArrayToObject(r, "events");
                    const xt_event_t *oldest = xt_event_at(&s_state, 0);
                    cJSON_AddBoolToObject(r, "gap",
                        oldest && after && after < oldest->seq - 1);
                    cJSON_AddNumberToObject(r, "buffer_capacity", XT_EVENT_CAPACITY);
                    for (unsigned i = 0; i < s_state.count; ++i) {
                        const xt_event_t *e = xt_event_at(&s_state, i);
                        if (!e || e->seq <= after) continue;
                        cJSON *v = cJSON_CreateObject();
                        cJSON_AddStringToObject(v, "event", e->event);
                        cJSON_AddNumberToObject(v, "seq", e->seq);
                        cJSON_AddNumberToObject(v, "stable", e->stable);
                        cJSON_AddNumberToObject(v, "changes", e->changes);
                        cJSON_AddNumberToObject(v, "uptime_ms", (double)e->uptime_ms);
                        cJSON_AddNumberToObject(v, "record_epoch", e->record_epoch);
                        cJSON_AddItemToArray(events, v);
                    }
                }
            }
        } else {
            r = error_json("session_expired_or_mismatch");
        }
    } else {
        r = error_json("unknown_op");
    }
    return r;
}

static void publish_status(void)
{
    if (!s_data_started) return;
    char payload[384];
    xSemaphoreTake(s_lock, portMAX_DELAY);
    xt_tick(&s_state, esp_timer_get_time() / 1000);
    const bool wired = linkit_get_state() == LINKIT_STATE_WIRED;
    const char *state = !s_state.enabled ? "unknown"
                                       : s_state.stable < 0 ? "initializing"
                                                            : s_state.stable ? "clear" : "blocked";
    const int len = snprintf(payload, sizeof(payload),
        "{\"enabled\":%s,\"mode\":\"%s\",\"changes\":%" PRIu32 ",\"device_state\":\"%s\","
        "\"wired\":%s,\"battery_percent\":-1,\"stable\":%d,\"gpio\":%d,"
        "\"recording\":%s,\"uptime_ms\":%" PRId64 ",\"version\":\"" VERSION "\","
        "\"device_id\":\"%s\"}",
        s_state.enabled ? "true" : "false",
        s_state.enabled ? "monitoring" : "standby",
        s_state.changes, state, wired ? "true" : "false", s_state.stable, IR_GPIO,
        s_state.session[0] ? "true" : "false",
        esp_timer_get_time() / 1000, s_device_id);
    xSemaphoreGive(s_lock);
    if (len > 0 && (size_t)len < sizeof(payload))
        (void)module_data_service_publish((const uint8_t *)payload, (size_t)len);
}

static bool on_command(const char *event, const char *json, void *context)
{
    (void)context;
    (void)event;
    if (!json) return true;
    cJSON *j = cJSON_ParseWithLengthOpts(json, strlen(json) + 1, NULL, true);
    if (!cJSON_IsObject(j)) {
        cJSON_Delete(j);
        return true;
    }
    // 兼容两种下行：标准 {"command":"enable"} 与 v2.1.0 的 {"op":"enable",...}。
    cJSON *cmd = cJSON_GetObjectItemCaseSensitive(j, "command");
    if (cJSON_IsString(cmd) && !str_of(j, "op"))
        cJSON_AddStringToObject(j, "op", cmd->valuestring);
    if (!str_of(j, "boot_id")) cJSON_AddStringToObject(j, "boot_id", s_boot_id);
    if (!str_of(j, "if_revision")) cJSON_AddNumberToObject(j, "if_revision", s_state.revision);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON *r = rpc_locked(j, false);
    xSemaphoreGive(s_lock);
    char *text = cJSON_PrintUnformatted(r);
    if (text) {
        ESP_LOGI(TAG, "command %s -> %s", str_of(j, "op"), text);
        free(text);
    }
    cJSON_Delete(r);
    cJSON_Delete(j);
    publish_status();
    return true;
}

static void print_json(cJSON *j)
{
    char *text = cJSON_PrintUnformatted(j);
    if (text) {
        puts(text);
        fflush(stdout);
        free(text);
    }
    cJSON_Delete(j);
}

// USB 串口 JSON console（v2.1.0 行为）：一行一个请求，回复一行 JSON。
static void console_task(void *arg)
{
    (void)arg;
    if (!CONFIG_XT_ENABLE_USB_CONSOLE) {
        vTaskDelete(NULL);
        return;
    }
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 2048, 0, 0, NULL, 0));
    char line[1024];
    size_t used = 0;
    bool overflow = false;
    for (;;) {
        uint8_t ch;
        if (uart_read_bytes(UART_NUM_0, &ch, 1, pdMS_TO_TICKS(100)) != 1) continue;
        if (ch == '\n') {
            line[used] = 0;
            if (overflow) {
                print_json(error_json("serial_line_too_long"));
            } else if (used) {
                cJSON *j = cJSON_ParseWithLengthOpts(line, used + 1, NULL, true);
                cJSON *r;
                if (cJSON_IsObject(j)) {
                    xSemaphoreTake(s_lock, portMAX_DELAY);
                    r = rpc_locked(j, true);
                    xSemaphoreGive(s_lock);
                } else {
                    r = error_json("invalid_json");
                }
                const char *id = str_of(j, "request_id");
                if (id && strlen(id) <= 64) cJSON_AddStringToObject(r, "request_id", id);
                cJSON_Delete(j);
                print_json(r);
            }
            used = 0;
            overflow = false;
        } else if (ch != '\r') {
            if (used < sizeof(line) - 1) line[used++] = (char)ch;
            else overflow = true;
        }
    }
}

static void sampling_task(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        xt_tick(&s_state, esp_timer_get_time() / 1000);
        if (s_state.enabled)
            xt_sample(&s_state, gpio_get_level(IR_GPIO), esp_timer_get_time());
        xSemaphoreGive(s_lock);
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

static void publish_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(PUBLISH_PERIOD_MS));
        publish_status();
    }
}

void app_main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    s_lock = xSemaphoreCreateMutex();
    assert(s_lock);
    xt_init(&s_state);

    // 数据面要 bind/listen，必须先建好 lwip/netif；Wi-Fi 本身稍后再起。
    // module_data_wifi_start() 内部也会调用，esp_netif_init 幂等。
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_STA));
    snprintf(s_device_id, sizeof(s_device_id), "xiaotian-%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    uint8_t boot[16];
    esp_fill_random(boot, sizeof(boot));
    hex_bytes(boot, sizeof(boot), s_boot_id);

    const gpio_config_t ir = {
        .pin_bit_mask = 1ULL << IR_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&ir));

    init_identity();
    module_data_tls_set_identity(s_cert_pem, s_key_pem, s_pin_sha256);
    module_data_service_set_package_reader(package_reader, NULL);

    // 控制面：LinkIt device 角色 + 周期 module_config（含 pin_sha256）。
    const module_control_service_config_t control = {
        .module_id = MODULE_ID,
#if CONFIG_APP_PI_TRANSPORT_BLE
        .transport_mode = "fixed_ble",
#else
        .transport_mode = "fixed_hotspot_lan",
#endif
#if CONFIG_APP_PI_PACKAGE_DATA
        .package_transport = "data",
#else
        .package_transport = "hotspot_lan",
#endif
        // 必须与 LinkIt 握手里的 module_type 逐字节一致（linkit SDK 默认 "GENERIC"），
        // 否则 mDNS 广播的 uid 与桥板 attach 携带的 uid 对不上。
        .module_type = "GENERIC",
        .pin_sha256 = s_pin_sha256,
        .module_instance = s_device_id,
    };
    err = module_control_service_start(&control);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "control service start failed: %s", esp_err_to_name(err));
    }

    const module_data_config_t data = {
        .module_id = MODULE_ID,
        .module_instance = s_device_id,
        .token = CONFIG_APP_PI_DATA_TOKEN,
        .port = CONFIG_APP_PI_DATA_PORT,
        .module_type = "GENERIC",
        .display_name = "XIAOTIAN IR FENCE",
    };
    err = module_data_service_start(&data, on_command, NULL);
    if (err != ESP_OK) {
        // token 为空或端口占用时数据面起不来；固件继续跑，控制面仍可 attach，
        // 现场用串口 provision 查 pin/token。
        ESP_LOGE(TAG, "data service start failed: %s（检查 CONFIG_APP_PI_DATA_TOKEN）",
                 esp_err_to_name(err));
    } else {
        s_data_started = true;
        ESP_LOGI(TAG, "data service listening on %u", (unsigned)CONFIG_APP_PI_DATA_PORT);
    }

    xTaskCreate(sampling_task, "ir_sample", 3072, NULL, 4, NULL);
    xTaskCreate(publish_task, "ir_publish", 3072, NULL, 3, NULL);
    xTaskCreate(console_task, "usb_console", 8192, NULL, 3, NULL);

#if CONFIG_APP_PI_TRANSPORT_BLE
    err = module_data_service_start_ble(CONFIG_APP_PI_DATA_BLE_NAME);
    if (err != ESP_OK) ESP_LOGE(TAG, "BLE transport start failed: %s", esp_err_to_name(err));
#else
    const module_data_wifi_config_t wifi = {
        .ssid = CONFIG_APP_PI_DATA_SSID,
        .password = CONFIG_APP_PI_DATA_PASSWORD,
        .max_retry = 10,
        .static_ip = CONFIG_APP_PI_DATA_STATIC_IP,
        .netmask = CONFIG_APP_PI_DATA_NETMASK,
        .gateway = CONFIG_APP_PI_DATA_GATEWAY,
    };
    err = module_data_wifi_start(&wifi);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi start failed: %s（确认模块与 Pi 热点同名）",
                 esp_err_to_name(err));
    } else {
        // Wi-Fi 重连拿到 IP 之后必须刷新 mDNS，否则 _orpi-module._tcp 不再出现。
        module_data_service_refresh_mdns();
    }
#endif

    {
        char ready[160];
        snprintf(ready, sizeof(ready),
                 "{\"event\":\"NODE_READY\",\"version\":\"" VERSION "\","
                 "\"enabled\":false,\"port\":%d}",
                 CONFIG_APP_PI_DATA_PORT);
        puts(ready);
        fflush(stdout);
    }
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        xSemaphoreTake(s_lock, portMAX_DELAY);
        cJSON *j = status_json();
        cJSON_AddStringToObject(j, "event", "STATUS");
        xSemaphoreGive(s_lock);
        print_json(j);
    }
}
