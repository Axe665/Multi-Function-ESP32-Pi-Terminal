#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// 模块数据面的 TLS 服务端。
//
// pbr-v2 §0.8.1：Pi 端要求 LAN 会话必须证书固定（pin_sha256），空指纹
// 宁可不连也不降级明文。模块侧因此必须提供 TLS，而不再是裸 TCP。
//
// 身份来自 module_tls_identity.h（开发期为编进固件的固定自签证书）；
// 指纹由固件通过 module_config 的 pin_sha256 上报给 Pi 侧登记。
typedef struct module_data_tls module_data_tls_t;

// 覆盖默认身份（默认是 module 80 的预置证书）。必须在第一次 accept 之前调用。
// pin 传 NULL 表示沿用默认指纹；证书/私钥传 NULL 表示不覆盖。
void module_data_tls_set_identity(const char *cert_pem, const char *key_pem, const char *pin_sha256);

// 在已 accept 的 TCP 连接上完成 TLS 服务端握手。
// 失败返回 NULL；无论成败，fd 的所有权仍在调用方。
module_data_tls_t *module_data_tls_accept(int fd);

// 读取至多 length 字节。返回 >0 实际字节数，0 对端关闭，<0 错误。
int module_data_tls_read(module_data_tls_t *tls, uint8_t *buffer, size_t length);

// 写满 length 字节。成功返回 length，<0 错误。
int module_data_tls_write(module_data_tls_t *tls, const uint8_t *buffer, size_t length);

// 发送 close_notify 并释放上下文（不关闭 fd）。
void module_data_tls_close(module_data_tls_t *tls);

#ifdef __cplusplus
}
#endif
