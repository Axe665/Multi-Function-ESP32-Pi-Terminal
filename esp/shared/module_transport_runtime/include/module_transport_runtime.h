#pragma once

/* 通用 ESP 模块传输运行时。
 *
 * 统一承载模块与 Pi 之间的公共传输生命周期：
 *   - LinkIt device 控制面安装、DET 释放、0x03 配置帧周期发送；
 *   - module-transport-v1 状态上报（模式/包通道/身份/BLE/WiFi 地址）；
 *   - module_data_service 的 LAN/BLE/双模启动、BLE-only 配对入口与密钥状态；
 *   - WiFi 连接编排、mDNS 重播、热点插件包 HTTP 的启动/撤销与恢复重试；
 *   - 每台设备 TLS 身份的加载/生成与注入。
 * 模块只保留业务逻辑、业务数据 publish、产品专有命令和 WiFi 配网策略。
 * 设计与接入方式见 docs/design/generic-module-runtime.md。
 *
 * 生命周期：
 *   module_transport_runtime_init()  在 NVS 可用后调用；若提供 wifi->init，
 *                                    会在此阶段初始化射频；随后生成/加载 TLS
 *                                    身份、boot_id 与 BLE 地址。
 *   module_transport_runtime_start() 安装 LinkIt、启动数据面与 WiFi 编排。
 *                                   必须在第一次 module_data_service_*start()
 *                                   与 TLS accept 之前完成 init。
 * 调用方传入的字符串指针必须比运行时生命周期更长（模块静态/Kconfig 常量）。
 */

#include "esp_err.h"
#include "module_data_service.h"
#include "module_transport_report.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* LinkIt DET 引脚；-1 表示模块自行处理 DET。 */
    int det_gpio;
    /* 0x03 配置帧命令号；0 使用平台默认 0x03。 */
    uint8_t config_cmd_id;
    /* 配置帧发送间隔；0 使用默认 1000 ms。 */
    uint32_t config_interval_ms;
} module_transport_linkit_config_t;

/* WiFi 适配接口。
 *
 * 运行时拥有“什么时候连、何时算 LAN 可用、何时重试、热点包 HTTP 对端”
 * 的编排；WiFi 硬件初始化/配网策略仍归模块，以适配不同的配网流程。
 * 标准 STA 模块可以不实现 ops，直接提供 wifi_sta_config，由运行时的
 * module_data_wifi 适配器处理。
 *
 * init：可选，在运行时初始化阶段、生成 TLS 身份之前调用一次（例如打开射频、
 *       选择 AP/STA 模式并开始连接）。
 * start：可选，数据面服务就绪后调用；返回 ESP_OK 表示已开始连接。若为 NULL，
 *       视为 init 已启动连接（或由适配器自行驱动）。
 * lan_ready：返回当前是否有可用于 LAN 数据面的 STA 地址，并写入点分十进制 IP。
 *            BLE-only 的 setup AP 地址不得返回 true。
 * retry：可选，LAN 未就绪时按恢复周期调用，触发重新连接。
 * package_peer：可选，热点包 HTTP 允许的对端 IPv4；返回 false 时回退到
 *               package_http_peer 配置。
 */
typedef struct {
    esp_err_t (*init)(void *context);
    esp_err_t (*start)(void *context);
    bool (*lan_ready)(void *context, char *buffer, size_t capacity);
    void (*retry)(void *context);
    bool (*package_peer)(void *context, char *buffer, size_t capacity);
} module_transport_wifi_ops_t;

typedef struct {
    module_transport_mode_t mode;
    module_transport_package_t package_transport;
    /* 是否启动 module_data_service 与 WiFi；脱离数据面的纯控制面模块可关。 */
    bool data_service_enabled;
    /* 兼容旧固件：LAN-only 是否也上报 boot_id（宿主允许，BLE 模式始终上报）。 */
    bool report_boot_id_in_lan;

    uint8_t module_id;              /* LinkIt 与 TLS 证书 CN 使用 */
    const char *module_instance;    /* module-transport-v1 与数据面会话使用 */
    const char *token;              /* 数据面 session token（由模块私有配置提供） */
    uint16_t data_port;             /* LAN 业务端口、BLE-only 配对入口端口 */
    uint16_t package_http_port;     /* package_transport=hotspot_lan 时的只读包端口 */
    const char *ble_name;           /* BLE GAP 名；BLE/双模必填 */

    /* 每台设备 TLS 身份的 NVS 位置（必须与既有固件保持一致）。 */
    const char *identity_nvs_namespace;
    const char *identity_cert_key;
    const char *identity_key_key;

    /* 内嵌签名包读取器（可用 module_transport_package_read + assets 作 context）。 */
    module_data_package_read_cb_t package_reader;
    void *package_reader_context;

    /* 数据面业务命令回调（BLE/LAN 都会走这里）。 */
    module_data_command_cb_t command_callback;
    void *command_context;

    /* LinkIt 控制面参数；非空。 */
    const module_transport_linkit_config_t *linkit;

    /* 自定义 WiFi 适配；与 wifi_sta_config 二选一。 */
    const module_transport_wifi_ops_t *wifi;
    /* 标准 STA 配置；运行时用 module_data_wifi_start/get_ip 管理连接。 */
    const module_data_wifi_config_t *wifi_sta_config;
    /* ops->package_peer 不可用时的热点包 HTTP 允许对端 IPv4（可为空）。 */
    const char *package_http_peer;
    /* LAN 首次可用（每次断开后重新可用）时通知模块，例如打印 WIFI_READY。 */
    void (*on_lan_ready)(const char *ip, void *context);
    void *callback_context;

    /* 数据面/WiFi 恢复轮询周期；0 使用默认 5000 ms。 */
    uint32_t recovery_interval_ms;

    /* 可选：mDNS 广播使用的模块型号与显示名。 */
    const char *module_type;
    const char *display_name;
} module_transport_runtime_config_t;

typedef struct {
    bool ready;       /* LinkIt 轮询任务已启动 */
    bool wired;       /* 当前 LinkIt 状态为 WIRED */
    uint32_t rx_frames;
} module_transport_link_status_t;

/* 由仓库标准 APP_PI_TRANSPORT_* / APP_PI_PACKAGE_* Kconfig choice 生成。
 * 仅使用标准 Kconfig 的工程可直接调用；其他工程显式传入枚举值。 */
module_transport_mode_t module_transport_mode_from_kconfig(void);
module_transport_package_t module_transport_package_from_kconfig(void);

esp_err_t module_transport_runtime_init(const module_transport_runtime_config_t *config);
esp_err_t module_transport_runtime_start(void);

/* 本次启动随机生成的 32 位小写 hex boot_id；未生成时返回空字符串。 */
const char *module_transport_runtime_boot_id(void);
/* 本机 TLS 证书指纹（64 位小写 hex）。 */
const char *module_transport_runtime_pin_sha256(void);
/* NVS 中是否已有 BLE 会话密钥（BLE/双模才有意义）。 */
bool module_transport_runtime_ble_key_ready(void);
/* 当前 LAN 是否就绪及其 IPv4 地址。 */
bool module_transport_runtime_lan_ready(char *buffer, size_t capacity);
void module_transport_runtime_link_status(module_transport_link_status_t *out);

#ifdef __cplusplus
}
#endif
