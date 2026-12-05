#pragma once

#include "esp_err.h"
#include <stdint.h>

typedef struct {
    uint8_t module_id;
    const char *transport_mode;   // fixed_ble or fixed_hotspot_lan
    const char *package_transport; // data or hotspot_lan
    const char *module_type;
    /* 可选：LAN 会话的信任锚与实例名。
     *
     * pin_sha256 是 SHA256(模块 TLS 证书 DER) 的 64 位小写 hex；宿主用它做首次
     * 信任登记（TOFU）。**LAN 模式下不给这一项，宿主会直接报「LAN 缺少已登记的
     * 证书指纹」，会话永远起不来** —— 这不是可选的优化项。
     * BLE 模式可以留 NULL。
     *
     * module_instance 会原样透传给宿主；与 module_data_service 的
     * module_instance 必须逐字相同，否则固件侧会把 session_open 丢掉。
     * 留 NULL 时沿用历史行为（桥板回退 CONFIG_PBRIDGE_INSTANCE）。 */
    const char *pin_sha256;
    const char *module_instance;
} module_control_service_config_t;

// Installs the LinkIt device role, configures module DET, and starts the
// handshake/config/heartbeat task. The task owns no application payloads.
esp_err_t module_control_service_start(const module_control_service_config_t *config);
void module_control_service_stop(void);
