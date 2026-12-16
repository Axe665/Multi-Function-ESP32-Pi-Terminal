#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef bool (*rfid_send_fn)(uint8_t kind, const char *json);

typedef struct {
    bool enabled;
    bool online;
    uint8_t version;
    uint32_t reports;
    uint32_t read_errors;
    uint32_t tx_failures;
    esp_err_t last_error;
    // 桥板 RAM 中是否持有宿主下发的 uid_index.key。key_ready=false 时
    // 即使读卡器在线也不产生 rfid_card 事件（失败关闭）。
    bool key_ready;
} rfid_status_t;

// send 由宿主注入；会话未认证时由注入方拒绝发送（本模块不直接依赖 PBR 层）。
esp_err_t rfid_service_start(rfid_send_fn send);
rfid_status_t rfid_service_status(void);

// UID 索引密钥：宿主在 PBR 认证握手完成后经加密控制命令下发，只存 RAM。
// 不写 NVS/Flash。会话结束（新握手 / 显式清除 / 认证丢失）时必须清零。
bool rfid_service_set_key_hex(const char *hex);
void rfid_service_clear_key(void);
bool rfid_service_key_ready(void);

// 构造 rfid_status 事件 JSON（不含 PBR 公共字段），供主循环在已认证会话内上报。
bool rfid_service_status_event(char *out, size_t capacity);
