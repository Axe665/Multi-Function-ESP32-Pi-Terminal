#include "rfid_event.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

// reader_id 会被直接拼进 JSON。与宿主 label 约束一致：1~64 个
// [A-Za-z0-9_-]，避免引号/反斜杠/控制字符造成 JSON 注入。
static bool valid_reader_id(const char *s)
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

static bool valid_uid_index_hex(const char *s)
{
    if (!s || strlen(s) != 64) return false;
    for (size_t i = 0; i < 64; ++i) {
        const char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

bool rfid_card_event_json(const char *reader_id, const char *uid_index_hex,
                          int64_t uptime_ms, char *out, size_t capacity)
{
    if (!out || capacity == 0 || !valid_reader_id(reader_id) ||
        !valid_uid_index_hex(uid_index_hex) || uptime_ms < 0) return false;
    const int written = snprintf(out, capacity,
        "{\"event\":\"rfid_card\",\"reader_id\":\"%s\",\"uid_index\":\"%s\","
        "\"uptime_ms\":%" PRId64 "}",
        reader_id, uid_index_hex, uptime_ms);
    return written > 0 && (size_t)written < capacity;
}

bool rfid_status_event_json(const char *reader_id, const rfid_status_t *status,
                            char *out, size_t capacity)
{
    if (!out || capacity == 0 || !status || !valid_reader_id(reader_id)) return false;
    const int written = snprintf(out, capacity,
        "{\"event\":\"rfid_status\",\"reader_id\":\"%s\",\"enabled\":%s,"
        "\"online\":%s,\"version\":%u,\"reports\":%" PRIu32 ","
        "\"read_errors\":%" PRIu32 ",\"tx_failures\":%" PRIu32 ","
        "\"last_error\":%d,\"key_ready\":%s}",
        reader_id, status->enabled ? "true" : "false",
        status->online ? "true" : "false", (unsigned)status->version,
        status->reports, status->read_errors, status->tx_failures,
        (int)status->last_error, status->key_ready ? "true" : "false");
    return written > 0 && (size_t)written < capacity;
}
