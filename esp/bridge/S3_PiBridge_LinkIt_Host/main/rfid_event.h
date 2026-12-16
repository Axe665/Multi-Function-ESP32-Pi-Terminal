#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rfid_service.h"

// 构造桥板级 RFID 事件（不含 schema/bridge_id/event_id/ttl 等 PBR 公共字段，
// 这些由 main.c 的 pbr_send_frame() 在已认证会话内统一注入）。
//
// 刷卡事件只带 uid_index（64 位小写 hex），绝不带原始 UID 或 uid_len。
// 状态事件只带读卡器遥测，同样不含原始 UID。
bool rfid_card_event_json(const char *reader_id, const char *uid_index_hex,
                          int64_t uptime_ms, char *out, size_t capacity);

bool rfid_status_event_json(const char *reader_id, const rfid_status_t *status,
                            char *out, size_t capacity);
