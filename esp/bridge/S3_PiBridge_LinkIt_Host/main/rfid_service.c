#include "rfid_service.h"

#include <string.h>
#include "sdkconfig.h"
#include "bridge_pins.h"
#include "rfid_tracker.h"
#include "rfid_uid_index.h"
#include "rfid_event.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"

static portMUX_TYPE s_status_lock = portMUX_INITIALIZER_UNLOCKED;
static rfid_status_t s_status;

/* UID 索引密钥只放 RAM。宿主在 PBR1 认证握手完成后经加密控制命令下发；
 * 不在 NVS/Flash 存任何副本。清除时用 zeroize 覆盖。 */
static portMUX_TYPE s_key_lock = portMUX_INITIALIZER_UNLOCKED;
static uint8_t s_key[32];
static bool s_have_key;
static uint32_t s_key_generation;

static void set_status(rfid_status_t status)
{
    portENTER_CRITICAL(&s_status_lock);
    s_status = status;
    portEXIT_CRITICAL(&s_status_lock);
}

rfid_status_t rfid_service_status(void)
{
    portENTER_CRITICAL(&s_status_lock);
    rfid_status_t result = s_status;
    portEXIT_CRITICAL(&s_status_lock);
    portENTER_CRITICAL(&s_key_lock);
    result.key_ready = s_have_key;
    portEXIT_CRITICAL(&s_key_lock);
    return result;
}

static uint32_t key_generation(void)
{
    portENTER_CRITICAL(&s_key_lock);
    const uint32_t generation = s_key_generation;
    portEXIT_CRITICAL(&s_key_lock);
    return generation;
}

static bool copy_key(uint8_t out[32])
{
    bool have;
    portENTER_CRITICAL(&s_key_lock);
    have = s_have_key;
    if (have) memcpy(out, s_key, sizeof(s_key));
    portEXIT_CRITICAL(&s_key_lock);
    return have;
}

bool rfid_service_key_ready(void)
{
    portENTER_CRITICAL(&s_key_lock);
    const bool ready = s_have_key;
    portEXIT_CRITICAL(&s_key_lock);
    return ready;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool rfid_service_set_key_hex(const char *hex)
{
    if (!hex || strlen(hex) != 64) return false;
    uint8_t key[32];
    for (size_t i = 0; i < sizeof(key); ++i) {
        const int hi = hex_nibble(hex[i * 2]);
        const int lo = hex_nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) {
            mbedtls_platform_zeroize(key, sizeof(key));
            return false;
        }
        key[i] = (uint8_t)((hi << 4) | lo);
    }
    portENTER_CRITICAL(&s_key_lock);
    // 宿主每 20 s 重发同一把密钥用于刷新会话活跃度；只有密钥真的变化时才换代，
    // 否则会误触发卡片去重重置，让一直放在读头上的卡每 20 s 重复上报。
    const bool changed = !s_have_key || memcmp(s_key, key, sizeof(s_key)) != 0;
    if (changed) {
        memcpy(s_key, key, sizeof(s_key));
        s_have_key = true;
        if (++s_key_generation == 0) s_key_generation = 1;
    }
    portEXIT_CRITICAL(&s_key_lock);
    mbedtls_platform_zeroize(key, sizeof(key));
    return true;
}

void rfid_service_clear_key(void)
{
    portENTER_CRITICAL(&s_key_lock);
    mbedtls_platform_zeroize(s_key, sizeof(s_key));
    const bool was_ready = s_have_key;
    s_have_key = false;
    if (was_ready && ++s_key_generation == 0) s_key_generation = 1;
    portEXIT_CRITICAL(&s_key_lock);
}

static bool reader_id_valid(const char *s)
{
    if (!s) return false;
    const size_t n = strlen(s);
    if (n == 0 || n > 64) return false;
    for (size_t i = 0; i < n; ++i) {
        const char c = s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
    }
    return true;
}

static const char *configured_reader_id(void)
{
    static const char kFallback[] = "rc522";
    const char *id = CONFIG_BRIDGE_RFID_READER_ID;
    return reader_id_valid(id) ? id : kFallback;
}

bool rfid_service_status_event(char *out, size_t capacity)
{
    const rfid_status_t status = rfid_service_status();
    return rfid_status_event_json(configured_reader_id(), &status, out, capacity);
}

#if CONFIG_BRIDGE_RFID_ENABLED
static rfid_send_fn s_send;
static bool s_started;

/* 返回 1=事件已交给发送方，0=桥板没有密钥（不是错误，不产生事件），
 * -1=派生或发送失败。 */
static int report_card(const rc522_uid_t *uid)
{
    uint8_t key[32];
    if (!copy_key(key)) return 0;

    uint8_t index[32];
    const bool derived = rfid_uid_index(key, uid->bytes, uid->length, index);
    mbedtls_platform_zeroize(key, sizeof(key));
    if (!derived) return -1;

    char index_hex[65];
    const bool encoded = rfid_uid_index_hex(index, index_hex);
    mbedtls_platform_zeroize(index, sizeof(index));
    if (!encoded) return -1;

    char json[256];
    const bool built = rfid_card_event_json(configured_reader_id(), index_hex,
                                            esp_timer_get_time() / 1000,
                                            json, sizeof(json));
    mbedtls_platform_zeroize(index_hex, sizeof(index_hex));
    if (!built) return -1;
    // 原始 UID 只在上面的派生调用里短暂存在；事件里只有 64 位索引。
    return s_send(1, json) ? 1 : -1;
}

static void reader_task(void *arg)
{
    (void)arg;
    rfid_status_t status = {.enabled = true};
    rc522_t reader;
    status.last_error = rc522_open(&reader, CONFIG_BRIDGE_RFID_SS_GPIO,
        CONFIG_BRIDGE_RFID_SCK_GPIO, CONFIG_BRIDGE_RFID_MOSI_GPIO,
        CONFIG_BRIDGE_RFID_MISO_GPIO, CONFIG_BRIDGE_RFID_RST_GPIO);
    set_status(status);
    if (status.last_error != ESP_OK) { vTaskDelete(NULL); return; }

    rfid_tracker_t tracker;
    rfid_tracker_init(&tracker);
    uint32_t tracker_key_generation = key_generation();
    bool configured = false;
    int64_t retry_at_ms = 0;
    for (;;) {
        // 密钥下发/清除/轮换会换代：清掉卡存在性去重，保证同一张卡在新密钥下
        // 也能按新索引重新上报，旧密钥下的去重状态不会压住事件。
        const uint32_t current_generation = key_generation();
        if (current_generation != tracker_key_generation) {
            tracker_key_generation = current_generation;
            rfid_tracker_init(&tracker);
        }
        int64_t now_ms = esp_timer_get_time() / 1000;
        if (!configured) {
            if (now_ms >= retry_at_ms) {
                status.last_error = rc522_reset(&reader);
                configured = status.last_error == ESP_OK;
                status.online = configured;
                status.version = reader.version;
                retry_at_ms = esp_timer_get_time() / 1000 + 2000;
                set_status(status);
            }
        } else {
            rc522_uid_t uid;
            bool present;
            esp_err_t err = rc522_poll(&reader, &uid, &present);
            now_ms = esp_timer_get_time() / 1000;
            if (err == ESP_OK) {
                status.last_error = ESP_OK;
                rfid_tracker_present(&tracker);
                if (rfid_tracker_should_report(&tracker, &uid)) {
                    const int report = report_card(&uid);
                    if (report > 0) {
                        rfid_tracker_reported(&tracker, &uid);
                        ++status.reports;
                    } else if (report < 0) {
                        ++status.tx_failures;
                    }
                    // report == 0：还没有密钥，不更新去重，等密钥就绪后再报。
                }
            } else if (err == ESP_ERR_NOT_FOUND && !present) {
                status.last_error = ESP_OK; /* Healthy reader, no card. */
                rfid_tracker_absent(&tracker, now_ms, CONFIG_BRIDGE_RFID_REMOVAL_MS);
            } else {
                ++status.read_errors;
                status.last_error = err;
                /* Errors and reader loss cannot establish physical card removal. */
                rfid_tracker_present(&tracker);
                if (!present || (err != ESP_ERR_INVALID_RESPONSE && err != ESP_ERR_INVALID_CRC &&
                                 err != ESP_ERR_NOT_FOUND)) {
                    configured = false;
                    status.online = false;
                    retry_at_ms = now_ms + 2000;
                }
            }
            set_status(status);
        }
        vTaskDelay(pdMS_TO_TICKS(CONFIG_BRIDGE_RFID_POLL_MS));
    }
}
#endif

esp_err_t rfid_service_start(rfid_send_fn send)
{
#if CONFIG_BRIDGE_RFID_ENABLED
    if (!send) return ESP_ERR_INVALID_ARG;
    if (s_started) return ESP_ERR_INVALID_STATE;
    if (!reader_id_valid(CONFIG_BRIDGE_RFID_READER_ID)) return ESP_ERR_INVALID_ARG;
    s_send = send;
    set_status((rfid_status_t){.enabled = true});
    if (xTaskCreate(reader_task, "rc522_reader", 6144, NULL, 3, NULL) != pdPASS) {
        set_status((rfid_status_t){.enabled = true, .last_error = ESP_ERR_NO_MEM});
        return ESP_ERR_NO_MEM;
    }
    s_started = true;
#else
    (void)send;
    set_status((rfid_status_t){0});
#endif
    return ESP_OK;
}
