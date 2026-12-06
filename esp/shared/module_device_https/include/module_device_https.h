#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// 设备直连数据面：模块自己起一个 HTTPS 服务，Pi 侧作为客户端拉数据。
//
// 为什么需要这个组件：SDK 里原有的 module_data_service 是**裸 TCP**（没有
// TLS、也没有 BLE 侧的 0xB1 挑战应答），而 Pi 端的业务面强制
// TLS 1.2+ / SHA-256 证书指纹钉扎 / token 认证。用裸 TCP 编出来的模块在
// 当前 Pi 上会停在 session_ready 之前（module-devkit/README.md 的「能力边界」
// 已经写明这一点）。本组件把「自签证书 + 指纹上报 + token + HTTPS RPC」做成
// 现成的，模块只写业务回调。
//
// 与 Pi 侧的对接约定：
//   1. 模块在 PBR attach 的 module_config 里自报
//        {"business_adapter":"device_https_v1", "https_port":8443}
//      Pi 据此判定为设备直连模块（不建 BLE/LAN 业务通道）；
//   2. 配对时 Pi 调 RPC "provision"，拿到 {device_id, token, pin_sha256, port}
//      并写进配对文件；
//   3. 之后 Pi 用 HTTPS POST /v1/rpc + Authorization: Bearer <token> 拉数据，
//      证书指纹必须与 pin_sha256 一致，否则 Pi 侧在发出请求前就断开。
typedef struct {
    uint8_t module_id;
    // 设备实例名，会参与证书 CN 与 status.device_id；不可为空。
    const char *module_instance;
    // 应用名与版本，仅用于 status，便于 Pi 侧识别固件。
    const char *app_name;
    const char *version;
    // 监听端口，0 表示默认 8443。
    uint16_t port;
    // 网络就绪后才启动；调用前请确保 station 已拿到地址。
    // 业务状态回调：返回一个 cJSON 对象，组件会把它合并进 status 响应。
    // 调用发生在 HTTP 任务里，实现必须自己加锁。
    void *(*status_json)(void *context);
    // 业务命令回调：op 是请求里的 "op"，request 为整个请求对象。
    // 返回一个新 cJSON 对象作为响应体；返回 NULL 时组件回 {"ok":false,"error":"unknown_op"}。
    // 组件已处理的 op（status / provision / ping）不会走到这里。
    void *(*command_json)(void *context, const char *op, const void *request);
    void *context;
} module_device_https_config_t;

// 启动 HTTPS 服务（幂等：重复调用直接返回 ESP_OK）。
// 首次启动会生成并持久化 ECDSA P-256 自签证书与 32 字节 token（NVS）。
esp_err_t module_device_https_start(const module_device_https_config_t *config);

// 停止服务并释放资源（模块 detach / 关热点时调用）。
void module_device_https_stop(void);

// 证书 SHA-256(DER) 的 64 位小写 hex；未启动时返回空串。
// Pi 侧 pin_sha256 必须与此一致。
const char *module_device_https_fingerprint(void);

// 访问 token（32 字节随机数的 hex，64 字符）；未启动时返回空串。
const char *module_device_https_token(void);

// 服务是否已启动。
bool module_device_https_running(void);

// 允许 Pi 在 provision 之后调用 set_wifi（模块自己连 WiFi 的场景）。
// 默认关闭：打开后 "set_wifi" 会走 wifi 回调。
typedef esp_err_t (*module_device_https_wifi_fn)(void *context, const char *ssid,
                                                const char *password);
void module_device_https_set_wifi_handler(module_device_https_wifi_fn fn, void *context);

#ifdef __cplusplus
}
#endif
