#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

// 啸天的标准 LAN 数据面（module-transport-v1 / fixed_hotspot_lan）。
//
// 与共享组件 module_data_service 的线协议保持一致：
//   · TLS1.2+ 服务端，证书/私钥由调用方传入（CN 必须是 module_id 的十进制）；
//   · 帧：4 字节大端长度（含 4 字节 CRC32）+ JSON + CRC32；
//   · Pi 发 session_open(token, transport_choice) → 模块回 session_ready；
//   · 业务上行：event=data，payload 是 base64 的状态 JSON；
//   · 业务下行：event=data，payload 是 base64 的命令 JSON，回调返回响应 JSON。
//
// 过渡期 HTTPS 服务保持不动；只有 module_config 不再自报 business_adapter 时
// Pi 才会走这条数据面。

typedef cJSON *(*data_lan_command_cb_t)(const cJSON *request, void *context);

typedef struct {
    uint8_t module_id;
    const char *module_instance;
    const char *token;
    const char *cert_pem;
    const char *key_pem;
    const char *pin_sha256;
    uint16_t port;
} data_lan_config_t;

void data_lan_set_command(data_lan_command_cb_t callback, void *context);

// 启动监听线程。TLS 身份必须在第一次 accept 前通过 module_data_tls_set_identity
// 设置好（data_lan_start 内部会调用）。返回 false 表示套接字/任务创建失败。
bool data_lan_start(const data_lan_config_t *config);

// 已与 Pi 建立业务会话（session_ready 之后）才返回 true。
bool data_lan_ready(void);

// 主动上报一条状态 JSON（内部封装成 event=data + base64 payload）。
// 未建立会话时直接返回 false，不排队。
bool data_lan_publish(const char *json);

#ifdef __cplusplus
}
#endif
