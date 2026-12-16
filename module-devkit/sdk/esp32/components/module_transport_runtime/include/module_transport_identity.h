#pragma once

/* 模块数据面的每台设备 TLS 身份。
 *
 * pbr-v2 §0.8.1：Pi 的 LAN 会话要求证书固定（pin_sha256），握手后还要校验
 * 证书 CN == module_id。所有模块共用同一个私钥等于拆一台就拿到全体身份，
 * 因此首次启动在 NVS 生成 P-256 密钥对并自签 CN=<module_id> 证书，私钥不出
 * 设备；指纹经 module-transport-v1 的 pin_sha256 上报做首次登记。
 *
 * 运行时负责加载/生成身份、把证书和私钥注入 module_data_tls，并在
 * module-transport-v1 里上报指纹。模块只需通过运行时配置指定自己的 NVS
 * 命名空间与键名（保持既有设备身份不被重新生成）。
 */

#include "esp_err.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MODULE_TRANSPORT_IDENTITY_CERT_MAX 2048
#define MODULE_TRANSPORT_IDENTITY_KEY_MAX  1024
#define MODULE_TRANSPORT_IDENTITY_PIN_HEX  64

typedef struct {
    uint8_t module_id;
    /* 模块自己的 NVS 命名空间与证书/私钥键名；必须保持既有固件的命名。 */
    const char *nvs_namespace;
    const char *cert_key;
    const char *key_key;
} module_transport_identity_config_t;

typedef struct {
    char cert_pem[MODULE_TRANSPORT_IDENTITY_CERT_MAX];
    char key_pem[MODULE_TRANSPORT_IDENTITY_KEY_MAX];
    char pin_sha256[MODULE_TRANSPORT_IDENTITY_PIN_HEX + 1];
} module_transport_identity_t;

/* 从 NVS 加载身份；证书或私钥任一缺失时生成一对新的 P-256 身份并写回 NVS。
 * 返回的 pin_sha256 是证书 DER 的 SHA-256（64 位小写 hex）。不打印私钥。 */
esp_err_t module_transport_identity_load_or_create(
    const module_transport_identity_config_t *config,
    module_transport_identity_t *identity);

#ifdef __cplusplus
}
#endif
