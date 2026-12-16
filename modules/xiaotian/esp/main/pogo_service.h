#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#define XT_POGO_MODULE_ID 0x51u
typedef struct { bool ready, wired; uint32_t rx_frames; } xt_pogo_status_t;
/* 应用侧每次发送 LinkIt 配置帧（0x03）时重建 module-transport-v1：LAN 地址、
 * BLE 会话密钥状态等会随运行状态变化，不能只在启动时拼一次。
 * 返回写入 buffer 的 JSON 字节数；返回 0 表示本次无法生成，配置帧跳过。 */
typedef size_t (*xt_pogo_transport_builder_t)(char *buffer, size_t capacity);
esp_err_t xt_pogo_start(xt_pogo_transport_builder_t builder);
xt_pogo_status_t xt_pogo_snapshot(void);
