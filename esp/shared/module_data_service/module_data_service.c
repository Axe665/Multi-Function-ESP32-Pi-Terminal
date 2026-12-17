#include "module_data_service.h"

#include "sdkconfig.h"

#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "mbedtls/base64.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#if CONFIG_BT_ENABLED
#include "module_data_ble_auth.h"
#include "module_data_ble_gatt.h"
#endif
#include "module_data_mdns.h"
#include "module_data_tls.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_JSON 1048572U
#define MAX_FRAME (MAX_JSON + 8U)
#define RX_TIMEOUT_SEC 10
#define BLE_KEY_BYTES 32U
#define BLE_NVS_NAMESPACE "orpi_ble"
#define BLE_NVS_KEY "session_key"

void module_data_service_stop_package_http(void);

static const char *TAG = "PI_MODULE_DATA";
static module_data_config_t s_cfg;
static char s_instance[65], s_token[257];
// module_type / display_name 是调用方传进来的指针，调用方可能用栈上临时字符串。
// 广播会在 Wi-Fi 重连时异步重启（module_data_service_refresh_mdns），所以配置
// 必须持有自己的副本，不能长期引用指针。
static char s_mdns_type[33], s_mdns_name[65];
static module_data_command_cb_t s_command;
static void *s_context;
static module_data_package_read_cb_t s_package_reader;
static void *s_package_context;
static TaskHandle_t s_task;
static SemaphoreHandle_t s_lock;
static EventGroupHandle_t s_done;
static int s_server = -1;
static int s_client = -1;
// 已建立的 LAN 会话必须走 TLS：业务读写一律经 s_tls，s_client 只用于 shutdown。
static module_data_tls_t *s_tls;
static uint32_t s_tx = 1;
static uint32_t s_rx = 0;
static bool s_ready;
static bool s_disconnect_pending;
static volatile bool s_stop_requested;
static module_data_wire_send_cb_t s_ble_sender;
static void *s_ble_context;
/* 当前业务会话所在的 lane：true=BLE，false=LAN。仅由 session_open 置位，
 * 不再表示"BLE GATT 已启动"（双模固件两者同时存在）。 */
static bool s_ble_active;
// 每次启动的 BLE 认证 boot_id（32 hex），来自 module_data_config_t.boot_id。
static char s_boot_id[33];
static bool s_ble_configured;
// BLE 会话密钥缓存；NVS 是唯一持久化来源。
static uint8_t s_ble_key[BLE_KEY_BYTES];
static bool s_ble_key_loaded;
// service_task 正在以"仅配对"模式运行。
static bool s_pairing_only;
static bool s_pairing_done;
static bool s_lan_started;
static bool s_mdns_allowed;
static char s_package_transfer[80];
static char s_package_file[24];

bool module_data_service_package_reader_ready(void)
{
    if (!s_lock) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool ready = s_package_reader != NULL;
    xSemaphoreGive(s_lock);
    return ready;
}

size_t module_data_service_read_package(const char *file, uint32_t offset,
                                        uint8_t *buffer, size_t capacity,
                                        uint32_t *total)
{
    if (!s_lock) return 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    module_data_package_read_cb_t reader = s_package_reader;
    void *context = s_package_context;
    xSemaphoreGive(s_lock);
    return reader ? reader(file, offset, buffer, capacity, total, context) : 0;
}

#if CONFIG_BT_ENABLED
static void ble_receive(const uint8_t *payload, size_t length, void *context)
{
    (void)context;
    ESP_LOGI(TAG, "BLE reassembled payload bytes=%u", (unsigned)length);
    module_data_service_receive_ble(payload, length);
}

// BLE 链路断开时，若当前业务会话就在 BLE lane 上，则立即作废该会话。
// 否则周期业务数据（例如啸天每秒 status）会在下次重连、宿主尚未完成
// 挑战-响应时抢先发出，被宿主的 fail-closed 判为 security failure
// "business data before authentication"，表现就是卡在“正在连接”。
static void ble_link_down(void *context)
{
    (void)context;
    if (!s_lock) return;
    bool had_ble_session = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_ble_active) {
        had_ble_session = true;
        s_ready = false;
        s_ble_active = false;
        s_rx = 0;
        s_tx = 1;
        s_disconnect_pending = false;
    }
    xSemaphoreGive(s_lock);
    if (had_ble_session) ESP_LOGI(TAG, "BLE link down: BLE data session reset");
}
#endif

static bool ble_key_load(void)
{
    if (s_ble_key_loaded) return true;
    nvs_handle_t handle;
    if (nvs_open(BLE_NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) return false;
    size_t length = sizeof(s_ble_key);
    const esp_err_t err = nvs_get_blob(handle, BLE_NVS_KEY, s_ble_key, &length);
    nvs_close(handle);
    if (err != ESP_OK || length != sizeof(s_ble_key)) {
        memset(s_ble_key, 0, sizeof(s_ble_key));
        return false;
    }
    s_ble_key_loaded = true;
    return true;
}

bool module_data_service_ble_key_ready(void)
{
    return ble_key_load();
}

esp_err_t module_data_service_ble_set_key(const uint8_t key[32])
{
    if (!key) return ESP_ERR_INVALID_ARG;
    nvs_handle_t handle;
    esp_err_t err = nvs_open(BLE_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(handle, BLE_NVS_KEY, key, BLE_KEY_BYTES);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err == ESP_OK) {
        memcpy(s_ble_key, key, BLE_KEY_BYTES);
        s_ble_key_loaded = true;
    }
    return err;
}

/* BLE 应用层认证（F-REVIEW-2 §D2）：主机发 0xB1 ‖ 32 字节 challenge，
 * 模块回 0xB1 ‖ HMAC-SHA256(session_key, challenge ‖ module_id 十进制 ASCII
 * ‖ boot_id ASCII)。该挑战只证明"模块持有密钥"；机密性由 BLE 链路层加密
 * 提供（GATT 写要求加密链路），因此这里不额外做应用层加密。 */
static void handle_ble_challenge(const uint8_t *challenge)
{
#if CONFIG_BT_ENABLED
    if (!s_boot_id[0]) {
        ESP_LOGW(TAG, "BLE challenge rejected: boot_id missing");
        return;
    }
    if (!ble_key_load()) {
        ESP_LOGW(TAG, "BLE challenge rejected: session key not provisioned");
        return;
    }
    uint8_t reply[MODULE_DATA_BLE_AUTH_FRAME_BYTES];
    const bool computed = module_data_ble_auth_response(s_ble_key, challenge,
                                                        s_cfg.module_id, s_boot_id, reply);
    if (!computed) {
        ESP_LOGE(TAG, "BLE challenge response computation failed");
        return;
    }
    const bool sent = s_ble_sender && s_ble_sender(reply, sizeof(reply), s_ble_context);
    ESP_LOGI(TAG, "BLE challenge response sent=%d", sent);
#else
    (void)challenge;
#endif
}

static uint32_t crc32(const uint8_t *data, size_t length)
{
    uint32_t crc = 0xffffffffU;
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320U & (-(int32_t)(crc & 1U)));
    }
    return ~crc;
}

static bool send_all(int fd, const uint8_t *data, size_t length)
{
    (void)fd;
    // 没有 TLS 上下文时不允许发送：宁可这条 JSON 发不出去，也不能退回明文。
    if (!s_tls) return false;
    return module_data_tls_write(s_tls, data, length) == (int)length;
}

static bool send_json_locked(const char *event, cJSON *body)
{
    if (!s_ready || !body || !s_tx) return false;
    cJSON_AddStringToObject(body, "event", event);
    cJSON_AddNumberToObject(body, "version", 1);
    cJSON_AddNumberToObject(body, "module_id", s_cfg.module_id);
    cJSON_AddStringToObject(body, "module_instance", s_instance);
    cJSON_AddNumberToObject(body, "seq", (double)s_tx++);
    char *text = cJSON_PrintUnformatted(body);
    if (!text) return false;
    const size_t length = strlen(text);
    bool ok = length <= MAX_JSON;
    if (ok && s_ble_active && s_ble_sender) ok = s_ble_sender((const uint8_t *)text, length, s_ble_context);
    if (s_ble_active) { cJSON_free(text); return ok; }
    uint8_t header[4];
    if (ok) {
        const uint32_t wire_length = (uint32_t)length + 4U;
        header[0] = (uint8_t)(wire_length >> 24); header[1] = (uint8_t)(wire_length >> 16);
        header[2] = (uint8_t)(wire_length >> 8); header[3] = (uint8_t)wire_length;
        uint8_t crc[4]; const uint32_t sum = crc32((const uint8_t *)text, length);
        crc[0] = (uint8_t)sum; crc[1] = (uint8_t)(sum >> 8); crc[2] = (uint8_t)(sum >> 16); crc[3] = (uint8_t)(sum >> 24);
        ok = send_all(s_client, header, sizeof(header)) && send_all(s_client, (const uint8_t *)text, length) && send_all(s_client, crc, sizeof(crc));
    }
    cJSON_free(text); return ok;
}

static bool sequence_ok(cJSON *object, uint32_t *out, bool new_session)
{
    const cJSON *seq = cJSON_GetObjectItemCaseSensitive(object, "seq");
    if (!cJSON_IsNumber(seq) || seq->valuedouble < 1 || seq->valuedouble > 4294967295.0 || seq->valuedouble != (uint32_t)seq->valuedouble) return false;
    const uint32_t value = (uint32_t)seq->valuedouble;
    if (!new_session && s_rx && (value - s_rx == 0 || value - s_rx >= 0x80000000U)) return false;
    *out = value; return true;
}

static bool read_full(int fd, uint8_t *buffer, size_t length)
{
    (void)fd;
    if (!s_tls) return false;
    while (length) {
        const int n = module_data_tls_read(s_tls, buffer, length);
        if (n <= 0) return false;
        buffer += n; length -= (size_t)n;
    }
    return true;
}

static void handle_json(char *text, bool ble)
{
    cJSON *object = cJSON_ParseWithLength(text, strlen(text));
    if (!object) { ESP_LOGW(TAG, "reject malformed JSON data event"); return; }
    uint32_t seq = 0;
    const cJSON *event = cJSON_GetObjectItemCaseSensitive(object, "event");
    const cJSON *version = cJSON_GetObjectItemCaseSensitive(object, "version");
    const cJSON *module = cJSON_GetObjectItemCaseSensitive(object, "module_id");
    const cJSON *instance = cJSON_GetObjectItemCaseSensitive(object, "module_instance");
    const bool is_session_open = cJSON_IsString(event) && strcmp(event->valuestring, "session_open") == 0;
    if (!cJSON_IsString(event) || !cJSON_IsNumber(version) || version->valuedouble != 1 || !cJSON_IsNumber(module) || module->valuedouble != s_cfg.module_id ||
        !cJSON_IsString(instance) || strcmp(instance->valuestring, s_instance) != 0) {
        ESP_LOGW(TAG, "reject %s due to protocol identity/sequence", cJSON_IsString(event) ? event->valuestring : "unknown event");
        cJSON_Delete(object); return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool was_ready = s_ready;
    const bool valid_sequence = sequence_ok(object, &seq, is_session_open);
    const bool wrong_transport = !is_session_open && (!s_ready || s_ble_active != ble);
    if (!valid_sequence || wrong_transport) {
        xSemaphoreGive(s_lock); cJSON_Delete(object); return;
    }
    if (!is_session_open) s_rx = seq;
    xSemaphoreGive(s_lock);
    if (strcmp(event->valuestring, "session_open") == 0) {
        const cJSON *token = cJSON_GetObjectItemCaseSensitive(object, "token");
        // Reject unauthenticated opens without modifying an existing session.
        if (!cJSON_IsString(token) || strcmp(token->valuestring, s_token) != 0) { cJSON_Delete(object); return; }
        // BLE 业务会话必须已经完成会话密钥配对：没有密钥时模块无法通过
        // 应用层挑战-响应，直接拒绝打开 BLE 会话（失败关闭，不降级）。
        if (ble && !module_data_service_ble_key_ready()) {
            ESP_LOGW(TAG, "BLE session_open rejected: session key not provisioned");
            cJSON_Delete(object);
            return;
        }
        const cJSON *choice = cJSON_GetObjectItemCaseSensitive(object, "transport_choice");
        if (choice && (!cJSON_IsString(choice) || strcmp(choice->valuestring, ble ? "ble" : "hotspot_lan") != 0)) {
            cJSON_Delete(object); return;
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_ready = true; s_ble_active = ble; s_rx = seq; s_tx = 1;
        s_disconnect_pending = false;
        s_package_transfer[0] = '\0'; s_package_file[0] = '\0';
        ESP_LOGI(TAG, "session_open transport=%s seq=%lu token_match=%d",
                 s_ble_active ? "BLE" : "LAN", (unsigned long)seq, s_ready);
        if (s_ready) {
            cJSON *reply = cJSON_CreateObject(); cJSON_AddStringToObject(reply, "token", s_token);
            cJSON_AddStringToObject(reply, "selected_transport", ble ? "ble" : "hotspot_lan");
            const bool sent = send_json_locked("session_ready", reply); xSemaphoreGive(s_lock);
            ESP_LOGI(TAG, "session_ready response transport=%s sent=%d", s_ble_active ? "BLE" : "LAN", sent);
            cJSON_Delete(reply);
        }
    } else if (was_ready) {
        if (strcmp(event->valuestring, "ping") == 0) {
            cJSON *reply = cJSON_CreateObject(); xSemaphoreTake(s_lock, portMAX_DELAY); send_json_locked("pong", reply); xSemaphoreGive(s_lock); cJSON_Delete(reply);
        }
        else if (strcmp(event->valuestring, "disconnect_ack") == 0) {
            const cJSON *accepted = cJSON_GetObjectItemCaseSensitive(object, "accepted");
            if (!s_disconnect_pending) { cJSON_Delete(object); return; }
            if (cJSON_IsBool(accepted) && cJSON_IsTrue(accepted)) {
                cJSON *reply = cJSON_CreateObject();
                xSemaphoreTake(s_lock, portMAX_DELAY);
                const bool sent = send_json_locked("session_close", reply);
                s_ready = false;
                s_disconnect_pending = false;
                xSemaphoreGive(s_lock);
                ESP_LOGI(TAG, "module disconnect accepted; session_close sent=%d", sent);
                cJSON_Delete(reply);
            } else {
                xSemaphoreTake(s_lock, portMAX_DELAY); s_disconnect_pending = false; xSemaphoreGive(s_lock);
                ESP_LOGI(TAG, "module disconnect request rejected by host");
            }
        }
        else if (strcmp(event->valuestring, "package_get") == 0 && s_package_reader) {
            const cJSON *transfer = cJSON_GetObjectItemCaseSensitive(object, "transfer_id");
            const cJSON *file = cJSON_GetObjectItemCaseSensitive(object, "file");
            const cJSON *offset = cJSON_GetObjectItemCaseSensitive(object, "offset");
            const cJSON *requested = cJSON_GetObjectItemCaseSensitive(object, "length");
            uint8_t bytes[512]; uint32_t total = 0;
            const bool valid_file = cJSON_IsString(file) && (!strcmp(file->valuestring, "package.json") || !strcmp(file->valuestring, "package.tar.zst"));
            const bool valid_numbers = cJSON_IsNumber(offset) && cJSON_IsNumber(requested) &&
                offset->valuedouble >= 0 && offset->valuedouble <= UINT32_MAX && offset->valuedouble == (uint32_t)offset->valuedouble &&
                requested->valuedouble > 0 && requested->valuedouble <= sizeof(bytes) && requested->valuedouble == (size_t)requested->valuedouble;
            const bool new_transfer = cJSON_IsString(transfer) && valid_file && valid_numbers && offset->valuedouble == 0;
            const bool same_transfer = cJSON_IsString(transfer) && valid_file && valid_numbers && !strcmp(transfer->valuestring, s_package_transfer) && !strcmp(file->valuestring, s_package_file);
            if (cJSON_IsString(transfer) && valid_file && valid_numbers && (new_transfer || same_transfer)) {
                if (new_transfer) { strlcpy(s_package_transfer, transfer->valuestring, sizeof(s_package_transfer)); strlcpy(s_package_file, file->valuestring, sizeof(s_package_file)); }
                const size_t package_capacity = s_ble_active && requested->valuedouble > 128 ? 128 : (size_t)requested->valuedouble;
                const size_t count = s_package_reader(file->valuestring, (uint32_t)offset->valuedouble, bytes,
                                                        package_capacity, &total, s_package_context);
                if (count > 0 && count <= sizeof(bytes) && count <= package_capacity && total > 0 &&
                    (uint32_t)offset->valuedouble <= total && count <= total - (uint32_t)offset->valuedouble) {
                    ESP_LOGI(TAG, "package_get transport=%s file=%s offset=%lu bytes=%u total=%lu",
                             s_ble_active ? "BLE" : "LAN", file->valuestring,
                             (unsigned long)offset->valuedouble, (unsigned)count, (unsigned long)total);
                    size_t encoded_length = 0; char encoded[sizeof(bytes) * 2];
                    if (mbedtls_base64_encode((unsigned char *)encoded, sizeof(encoded), &encoded_length, bytes, count) == 0) {
                        encoded[encoded_length] = '\0'; cJSON *reply = cJSON_CreateObject();
                        cJSON_AddStringToObject(reply, "transfer_id", transfer->valuestring);
                        cJSON_AddStringToObject(reply, "file", file->valuestring);
                        cJSON_AddNumberToObject(reply, "offset", (double)offset->valuedouble);
                        cJSON_AddNumberToObject(reply, "total", (double)total);
                        cJSON_AddStringToObject(reply, "payload", encoded);
                        xSemaphoreTake(s_lock, portMAX_DELAY);
                        const bool sent = send_json_locked("package_chunk", reply);
                        xSemaphoreGive(s_lock);
                        ESP_LOGI(TAG, "package_chunk transport=%s file=%s offset=%lu bytes=%u sent=%d",
                                 s_ble_active ? "BLE" : "LAN", file->valuestring,
                                 (unsigned long)offset->valuedouble, (unsigned)count, sent);
                        cJSON_Delete(reply);
                    }
                }
            }
        }
        else if (strcmp(event->valuestring, "session_close") == 0) {
            cJSON *reply = cJSON_CreateObject();
            xSemaphoreTake(s_lock, portMAX_DELAY); send_json_locked("session_close", reply); s_ready = false; xSemaphoreGive(s_lock);
            cJSON_Delete(reply);
        } else if (strcmp(event->valuestring, "stop") == 0) {
            if (s_command) s_command(event->valuestring, text, s_context);
            cJSON *reply = cJSON_CreateObject();
            xSemaphoreTake(s_lock, portMAX_DELAY); send_json_locked("session_close", reply); s_ready = false; xSemaphoreGive(s_lock);
            cJSON_Delete(reply);
        } else if (strcmp(event->valuestring, "ble_pair") == 0) {
            /* 双模/LAN 固件在已认证的 LAN 会话内下发 BLE 会话密钥（或重新
             * 配对替换旧密钥）。BLE lane 上不处理配对命令。密钥不进日志。 */
            bool paired = false;
            if (!ble) {
                const cJSON *key = cJSON_GetObjectItemCaseSensitive(object, "key");
                if (cJSON_IsString(key)) {
                    uint8_t decoded[BLE_KEY_BYTES];
                    size_t decoded_length = 0;
                    const size_t encoded_length = strlen(key->valuestring);
                    if (encoded_length > 0 && encoded_length <= 64 &&
                        mbedtls_base64_decode(decoded, sizeof(decoded), &decoded_length,
                                              (const unsigned char *)key->valuestring,
                                              encoded_length) == 0 &&
                        decoded_length == BLE_KEY_BYTES &&
                        module_data_service_ble_set_key(decoded) == ESP_OK) {
                        paired = true;
                    }
                    memset(decoded, 0, sizeof(decoded));
                }
            }
            cJSON *reply = cJSON_CreateObject();
            cJSON_AddBoolToObject(reply, "ok", paired);
            cJSON_AddBoolToObject(reply, "key_ready", paired);
            if (!paired) cJSON_AddStringToObject(reply, "error", "invalid_key");
            xSemaphoreTake(s_lock, portMAX_DELAY);
            const bool sent = send_json_locked("ble_pair_ack", reply);
            xSemaphoreGive(s_lock);
            ESP_LOGI(TAG, "ble_pair over LAN paired=%d sent=%d", paired, sent);
            cJSON_Delete(reply);
        } else if (s_command) s_command(event->valuestring, text, s_context);
    }
    cJSON_Delete(object);
}

void module_data_service_receive(const uint8_t *payload, size_t length)
{
    if (!payload || !length || length > MAX_JSON || !s_lock || s_stop_requested || memchr(payload, '\0', length)) return;
    char *text = calloc(1, length + 1); if (!text) return;
    memcpy(text, payload, length); handle_json(text, false); free(text);
}

void module_data_service_receive_ble(const uint8_t *payload, size_t length)
{
    if (!payload || !length || length > MAX_JSON || !s_lock || s_stop_requested) return;
    if (payload[0] == 0xB1) {
        if (length == 33) handle_ble_challenge(payload + 1);
        else ESP_LOGW(TAG, "BLE auth frame rejected length=%u", (unsigned)length);
        return;
    }
    if (memchr(payload, '\0', length)) return;
    char *text = calloc(1, length + 1); if (!text) return;
    memcpy(text, payload, length); handle_json(text, true); free(text);
}

/* 仅在 BLE-only 固件未配对时使用的 LAN 配对入口：只接受 ble_pair，且必须
 * 携带与模块配置一致的 token。响应与 LAN 业务帧同样采用
 * 4 字节大端长度 + JSON + 4 字节小端 CRC32。成功后由 service_task 关闭
 * 监听；密钥内容不写日志。 */
static void handle_pairing_json(const char *payload, size_t length)
{
    cJSON *object = cJSON_ParseWithLength(payload, length);
    cJSON *reply = cJSON_CreateObject();
    bool paired = false;
    bool valid_request = false;
    if (object && reply) {
        const cJSON *event = cJSON_GetObjectItemCaseSensitive(object, "event");
        const cJSON *version = cJSON_GetObjectItemCaseSensitive(object, "version");
        const cJSON *module = cJSON_GetObjectItemCaseSensitive(object, "module_id");
        const cJSON *instance = cJSON_GetObjectItemCaseSensitive(object, "module_instance");
        const cJSON *token = cJSON_GetObjectItemCaseSensitive(object, "token");
        const cJSON *key = cJSON_GetObjectItemCaseSensitive(object, "key");
        if (cJSON_IsString(event) && strcmp(event->valuestring, "ble_pair") == 0 &&
            cJSON_IsNumber(version) && version->valuedouble == 1 &&
            cJSON_IsNumber(module) && module->valuedouble == s_cfg.module_id &&
            cJSON_IsString(instance) && strcmp(instance->valuestring, s_instance) == 0 &&
            cJSON_IsString(token) && strlen(token->valuestring) == strlen(s_token) &&
            cJSON_IsString(key)) {
            valid_request = true;
            unsigned diff = 0;
            const size_t token_length = strlen(s_token);
            for (size_t i = 0; i < token_length; ++i)
                diff |= (unsigned char)token->valuestring[i] ^ (unsigned char)s_token[i];
            if (diff == 0) {
                uint8_t decoded[BLE_KEY_BYTES];
                size_t decoded_length = 0;
                const size_t encoded_length = strlen(key->valuestring);
                if (encoded_length > 0 && encoded_length <= 64 &&
                    mbedtls_base64_decode(decoded, sizeof(decoded), &decoded_length,
                                          (const unsigned char *)key->valuestring,
                                          encoded_length) == 0 &&
                    decoded_length == BLE_KEY_BYTES &&
                    module_data_service_ble_set_key(decoded) == ESP_OK) {
                    paired = true;
                }
                memset(decoded, 0, sizeof(decoded));
            }
        }
    }
    if (reply) {
        cJSON_AddStringToObject(reply, "event", "ble_pair_ack");
        cJSON_AddNumberToObject(reply, "version", 1);
        cJSON_AddNumberToObject(reply, "module_id", s_cfg.module_id);
        cJSON_AddStringToObject(reply, "module_instance", s_instance);
        if (object) {
            const cJSON *seq = cJSON_GetObjectItemCaseSensitive(object, "seq");
            if (cJSON_IsNumber(seq) && seq->valuedouble >= 1 &&
                seq->valuedouble <= 4294967295.0 &&
                seq->valuedouble == (double)(uint32_t)seq->valuedouble)
                cJSON_AddNumberToObject(reply, "seq", (double)(uint32_t)seq->valuedouble);
        }
        cJSON_AddBoolToObject(reply, "ok", paired);
        cJSON_AddBoolToObject(reply, "key_ready", paired);
        if (!paired) cJSON_AddStringToObject(reply, "error", "pairing_rejected");
        char *text = cJSON_PrintUnformatted(reply);
        if (text && s_tls) {
            const size_t text_length = strlen(text);
            if (text_length <= MAX_JSON) {
                const uint32_t wire_length = (uint32_t)text_length + 4U;
                const uint8_t header[4] = {(uint8_t)(wire_length >> 24), (uint8_t)(wire_length >> 16),
                                           (uint8_t)(wire_length >> 8), (uint8_t)wire_length};
                const uint32_t sum = crc32((const uint8_t *)text, text_length);
                const uint8_t crc[4] = {(uint8_t)sum, (uint8_t)(sum >> 8),
                                        (uint8_t)(sum >> 16), (uint8_t)(sum >> 24)};
                (void)(module_data_tls_write(s_tls, header, sizeof(header)) == (int)sizeof(header) &&
                       module_data_tls_write(s_tls, (const uint8_t *)text, text_length) == (int)text_length &&
                       module_data_tls_write(s_tls, crc, sizeof(crc)) == (int)sizeof(crc));
            }
        }
        cJSON_free(text);
    }
    if (paired) s_pairing_done = true;
    ESP_LOGI(TAG, "BLE pairing entry request valid=%d paired=%d", valid_request, paired);
    cJSON_Delete(reply);
    cJSON_Delete(object);
}

static void service_task(void *arg)
{
    (void)arg;
    const bool pairing_only = s_pairing_only;
    const int server = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    s_server = server;
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(s_cfg.port), .sin_addr.s_addr = htonl(INADDR_ANY)};
    int yes = 1; setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    if (server < 0 || bind(server, (struct sockaddr *)&address, sizeof(address)) != 0 || listen(server, 1) != 0) {
        ESP_LOGE(TAG, "TCP service setup failed");
        if (server >= 0) close(server);
        s_server = -1; s_task = NULL;
        // 端口冲突/资源不足也必须复位状态：否则 BLE-only 的配对入口会被误判为
        // "已启动"，后续 start_pairing() 永远返回 ESP_ERR_INVALID_STATE。
        if (pairing_only) { s_pairing_only = false; s_lan_started = false; }
        if (s_done) xEventGroupSetBits(s_done, BIT0);
        vTaskDelete(NULL); return;
    }
    struct timeval timeout = {.tv_sec = RX_TIMEOUT_SEC, .tv_usec = 0};
    while (s_task && !s_stop_requested) {
        int client = accept(server, NULL, NULL); if (client < 0) continue;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        // 握手放在锁外：ECDHE + 证书可能阻塞几百毫秒，占着锁会卡住发布路径。
        module_data_tls_t *tls = module_data_tls_accept(client);
        if (!tls) {
            // 握手失败直接断开，绝不退回明文：Pi 端靠证书指纹认身份。
            shutdown(client, SHUT_RDWR); close(client); continue;
        }
        xSemaphoreTake(s_lock, portMAX_DELAY); s_client = client; s_tls = tls; xSemaphoreGive(s_lock);
        while (s_task && !s_stop_requested) {
            uint8_t header[4]; if (!read_full(client, header, sizeof(header))) break;
            const uint32_t length = ((uint32_t)header[0] << 24) | ((uint32_t)header[1] << 16) | ((uint32_t)header[2] << 8) | header[3];
            if (length < 4 || length > MAX_JSON + 4) break;
            char *payload = calloc(1, length - 3); uint8_t crc[4];
            if (!payload || !read_full(client, (uint8_t *)payload, length - 4) || !read_full(client, crc, sizeof(crc))) { free(payload); break; }
            const uint32_t expected = (uint32_t)crc[0] | ((uint32_t)crc[1] << 8) | ((uint32_t)crc[2] << 16) | ((uint32_t)crc[3] << 24);
            if (crc32((uint8_t *)payload, length - 4) == expected) {
                if (pairing_only) handle_pairing_json(payload, length - 4);
                else module_data_service_receive((uint8_t *)payload, length - 4);
            }
            const bool pairing_finished = pairing_only && s_pairing_done;
            free(payload);
            if (pairing_finished) break;
        }
        shutdown(client, SHUT_RDWR); close(client);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_tls) { module_data_tls_close(s_tls); s_tls = NULL; }
        s_client = -1;
        if (!s_ble_active) { s_ready = false; s_disconnect_pending = false; }
        xSemaphoreGive(s_lock);
        if (pairing_only && s_pairing_done) break;
    }
    close(server); s_server = -1;
    if (pairing_only) { s_pairing_only = false; s_lan_started = false; }
    s_task = NULL; if (s_done) xEventGroupSetBits(s_done, BIT0); vTaskDelete(NULL);
}

static void release_core(void)
{
    if (s_lock) { vSemaphoreDelete(s_lock); s_lock = NULL; }
    if (s_done) { vEventGroupDelete(s_done); s_done = NULL; }
}

static esp_err_t configure_service(const module_data_config_t *config,
                                   module_data_command_cb_t callback, void *context)
{
    if (!config || !config->module_id || !config->module_instance || !config->module_instance[0] ||
        !config->token || !config->token[0] || !config->port || s_task || s_lock) {
        ESP_LOGE(TAG, "configure rejected config=%d module_id=%u instance=%d token=%d port=%u task=%d lock=%d",
                 config != NULL, config ? (unsigned)config->module_id : 0U,
                 config && config->module_instance && config->module_instance[0],
                 config && config->token && config->token[0],
                 config ? (unsigned)config->port : 0U, s_task != NULL, s_lock != NULL);
        return ESP_ERR_INVALID_ARG;
    }
    if (strlen(config->module_instance) > 64 || strlen(config->token) > 256) return ESP_ERR_INVALID_SIZE;
    s_cfg = *config;
    strlcpy(s_instance, config->module_instance, sizeof(s_instance));
    strlcpy(s_token, config->token, sizeof(s_token));
    s_boot_id[0] = '\0';
    if (config->boot_id != NULL) {
        if (strlen(config->boot_id) != 32) return ESP_ERR_INVALID_ARG;
        strlcpy(s_boot_id, config->boot_id, sizeof(s_boot_id));
    }
    s_cfg.boot_id = s_boot_id;
    s_mdns_type[0] = '\0'; s_mdns_name[0] = '\0';
    if (config->module_type) strlcpy(s_mdns_type, config->module_type, sizeof(s_mdns_type));
    if (config->display_name) strlcpy(s_mdns_name, config->display_name, sizeof(s_mdns_name));
    s_cfg.module_type = s_mdns_type[0] ? s_mdns_type : NULL;
    s_cfg.display_name = s_mdns_name[0] ? s_mdns_name : NULL;
    s_command = callback; s_context = context; s_stop_requested = false;
    s_ready = false; s_disconnect_pending = false; s_rx = 0; s_tx = 1; s_ble_active = false;
    s_pairing_only = false; s_pairing_done = false; s_lan_started = false;
    s_mdns_allowed = false; s_ble_configured = false;
    s_lock = xSemaphoreCreateMutex(); s_done = xEventGroupCreate();
    if (!s_lock || !s_done) { release_core(); return ESP_ERR_NO_MEM; }
    return ESP_OK;
}

esp_err_t module_data_service_start(const module_data_config_t *config, module_data_command_cb_t callback, void *context)
{
    const esp_err_t config_err = configure_service(config, callback, context);
    if (config_err != ESP_OK) return config_err;
    s_lan_started = true; s_mdns_allowed = true;
    if (xTaskCreate(service_task, "pi_module_tcp", 8192, NULL, 5, &s_task) != pdPASS) {
        s_lan_started = false; s_mdns_allowed = false;
        release_core();
        return ESP_ERR_NO_MEM;
    }
    /* 设计 §3.2：LAN 数据面就绪后广播 _orpi-module._tcp。
     * 广播失败不影响数据面（主机还有 BLE 与手动连接），所以只告警不返回错误。 */
    const char *mdns_name = (config->display_name != NULL && config->display_name[0] != '\0')
                                ? config->display_name
                                : config->module_instance;
    const esp_err_t mdns_err = module_data_mdns_start(config->module_id, config->port,
                                                     config->module_type, mdns_name);
    if (mdns_err != ESP_OK && mdns_err != ESP_ERR_INVALID_STATE)
        ESP_LOGW(TAG, "module mDNS broadcast unavailable: %s", esp_err_to_name(mdns_err));
    return ESP_OK;
}

void module_data_service_refresh_mdns(void)
{
    if (!s_mdns_allowed || !s_lock || s_task == NULL) return;
    const char *mdns_name = (s_cfg.display_name != NULL && s_cfg.display_name[0] != '\0')
                                ? s_cfg.display_name
                                : s_instance;
    const esp_err_t err = module_data_mdns_start(s_cfg.module_id, s_cfg.port,
                                                 s_cfg.module_type, mdns_name);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE)
        ESP_LOGW(TAG, "module mDNS re-broadcast failed: %s", esp_err_to_name(err));
}

void module_data_service_stop(void)
{
    if (!s_lock) return;
    /* 断开即撤销广播：残留的 _orpi-module 记录会让主机以为还能连。 */
    module_data_mdns_stop();
    s_stop_requested = true;
    module_data_service_stop_package_http();
#if CONFIG_BT_ENABLED
    module_data_ble_gatt_stop();
#endif
    s_ble_sender = NULL; s_ble_context = NULL; s_ble_active = false; s_ble_configured = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_tls) { module_data_tls_close(s_tls); s_tls = NULL; }
    if (s_client >= 0) shutdown(s_client, SHUT_RDWR);
    if (s_server >= 0) shutdown(s_server, SHUT_RDWR);
    xSemaphoreGive(s_lock);
    if (s_lan_started) {
        const EventBits_t stopped = s_done ? xEventGroupWaitBits(s_done, BIT0, pdTRUE, pdTRUE, pdMS_TO_TICKS(12000)) : 0;
        if (!(stopped & BIT0)) return;
    }
    if (s_lock) { vSemaphoreDelete(s_lock); s_lock = NULL; }
    if (s_done) { vEventGroupDelete(s_done); s_done = NULL; }
    s_lan_started = false; s_mdns_allowed = false; s_pairing_only = false; s_pairing_done = false;
}

esp_err_t module_data_service_start_ble(const char *device_name)
{
#if CONFIG_BT_ENABLED
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if (!device_name || !device_name[0]) return ESP_ERR_INVALID_ARG;
    // BLE 应用层认证签名依赖 boot_id；没有它就等于模块无法通过挑战-响应，
    // 启动直接失败而不是空应答。
    if (!s_boot_id[0]) {
        ESP_LOGE(TAG, "BLE start rejected: boot_id missing from module_data_config_t");
        return ESP_ERR_INVALID_STATE;
    }
    if (s_ble_configured) return ESP_ERR_INVALID_STATE;
    module_data_ble_gatt_set_disconnect_callback(ble_link_down, NULL);
    const esp_err_t err = module_data_ble_gatt_start(device_name, ble_receive, NULL);
    if (err == ESP_OK) {
        s_ble_configured = true;
        module_data_service_set_ble_sender(module_data_ble_gatt_send_callback, NULL);
    }
    return err;
#else
    (void)device_name;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t module_data_service_start_ble_only(const module_data_config_t *config,
                                             module_data_command_cb_t callback,
                                             void *context,
                                             const char *device_name)
{
#if CONFIG_BT_ENABLED
    const esp_err_t config_err = configure_service(config, callback, context);
    if (config_err != ESP_OK) return config_err;
    if (!s_boot_id[0]) {
        ESP_LOGE(TAG, "BLE-only start rejected: boot_id missing");
        release_core();
        return ESP_ERR_INVALID_ARG;
    }
    const esp_err_t ble_err = module_data_service_start_ble(device_name);
    if (ble_err != ESP_OK) release_core();
    return ble_err;
#else
    (void)config; (void)callback; (void)context; (void)device_name;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t module_data_service_start_pairing(void)
{
#if CONFIG_BT_ENABLED
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if (s_pairing_only || s_lan_started) return ESP_ERR_INVALID_STATE;
    if (module_data_service_ble_key_ready()) return ESP_ERR_INVALID_STATE;
    s_pairing_only = true; s_pairing_done = false; s_stop_requested = false;
    s_lan_started = true;
    if (xTaskCreate(service_task, "pi_module_pair", 8192, NULL, 5, &s_task) != pdPASS) {
        s_lan_started = false; s_pairing_only = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

void module_data_service_set_package_reader(module_data_package_read_cb_t reader, void *context)
{
    if (!s_lock) { s_package_reader = reader; s_package_context = context; return; }
    xSemaphoreTake(s_lock, portMAX_DELAY); s_package_reader = reader; s_package_context = context; xSemaphoreGive(s_lock);
}

void module_data_service_set_ble_sender(module_data_wire_send_cb_t sender, void *context)
{
    if (!s_lock) { s_ble_sender = sender; s_ble_context = context; return; }
    xSemaphoreTake(s_lock, portMAX_DELAY); s_ble_sender = sender; s_ble_context = context; xSemaphoreGive(s_lock);
}

esp_err_t module_data_service_publish(const uint8_t *payload, size_t length)
{
    if ((!payload && length) || length > 65532U || !s_lock || s_stop_requested) return ESP_ERR_INVALID_SIZE;
    xSemaphoreTake(s_lock, portMAX_DELAY); if (!s_ready) { xSemaphoreGive(s_lock); return ESP_ERR_INVALID_STATE; }
    size_t encoded_length = 0; const size_t capacity = ((length + 2) / 3) * 4 + 1; char *encoded = malloc(capacity);
    if (!encoded || mbedtls_base64_encode((unsigned char *)encoded, capacity, &encoded_length, payload, length) != 0) { free(encoded); xSemaphoreGive(s_lock); return ESP_ERR_NO_MEM; }
    cJSON *body = cJSON_CreateObject();
    if (!body || !cJSON_AddStringToObject(body, "payload", encoded)) {
        free(encoded); cJSON_Delete(body); xSemaphoreGive(s_lock); return ESP_ERR_NO_MEM;
    }
    free(encoded);
    const bool ok = send_json_locked("data", body); cJSON_Delete(body); xSemaphoreGive(s_lock); return ok ? ESP_OK : ESP_FAIL;
}

esp_err_t module_data_service_request_disconnect(const char *reason, bool auto_reconnect)
{
    static const char *const allowed[] = {"user_button", "low_battery", "fault", "enter_sleep", "reboot", "maintenance"};
    if (!reason || !s_lock) { ESP_LOGW(TAG, "disconnect request invalid argument/service state"); return ESP_ERR_INVALID_ARG; }
    bool valid = false;
    for (size_t i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i)
        if (strcmp(reason, allowed[i]) == 0) { valid = true; break; }
    if (!valid) return ESP_ERR_INVALID_ARG;
    cJSON *body = cJSON_CreateObject();
    if (!body) return ESP_ERR_NO_MEM;
    cJSON_AddStringToObject(body, "reason", reason);
    cJSON_AddBoolToObject(body, "stop_required", true);
    cJSON_AddBoolToObject(body, "auto_reconnect", auto_reconnect);
    ESP_LOGI(TAG, "queueing module disconnect request");
    xSemaphoreTake(s_lock, portMAX_DELAY);
    ESP_LOGI(TAG, "module disconnect request acquired service lock");
    if (!s_ready || s_disconnect_pending) {
        ESP_LOGW(TAG, "disconnect request rejected locally ready=%d pending=%d", s_ready, s_disconnect_pending);
        xSemaphoreGive(s_lock); cJSON_Delete(body); return ESP_ERR_INVALID_STATE;
    }
    s_disconnect_pending = true;
    const bool sent = send_json_locked("module_disconnect_request", body);
    if (!sent) s_disconnect_pending = false;
    xSemaphoreGive(s_lock);
    cJSON_Delete(body);
    ESP_LOGI(TAG, "module_disconnect_request reason=%s auto_reconnect=%d sent=%d", reason, auto_reconnect, sent);
    return sent ? ESP_OK : ESP_ERR_INVALID_STATE;
}
