#pragma once

/* 通用模块传输运行时的纯数据部分（不依赖 ESP-IDF，可在主机上单测）。
 *
 * 约定：
 * - transport_mode / package_transport 的字符串与
 *   docs/design/module-ble-transport.md 的 module-transport-v1 契约一致。
 * - module-transport-v1 帧由 build 函数按当前状态重建，不保存跨启动快照。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MODULE_TRANSPORT_MODE_FIXED_HOTSPOT_LAN = 0,
    MODULE_TRANSPORT_MODE_FIXED_BLE,
    MODULE_TRANSPORT_MODE_DUAL_BLE_FIRST,
    MODULE_TRANSPORT_MODE_DUAL_LAN_FIRST,
} module_transport_mode_t;

typedef enum {
    MODULE_TRANSPORT_PACKAGE_DATA = 0,
    MODULE_TRANSPORT_PACKAGE_HOTSPOT_LAN,
} module_transport_package_t;

const char *module_transport_mode_name(module_transport_mode_t mode);
bool module_transport_mode_has_lan(module_transport_mode_t mode);
bool module_transport_mode_has_ble(module_transport_mode_t mode);
/* fixed_ble：只启动 BLE GATT，未配对时另开一次性 LAN 配对入口。 */
bool module_transport_mode_is_ble_only(module_transport_mode_t mode);
const char *module_transport_package_name(module_transport_package_t package);

/* module-transport-v1 上报字段。字符串生命周期由调用方保证；build 会完整
 * 序列化到调用方 buffer，不长期引用这些指针。
 *
 * include_boot_id：BLE/双模必须为 true；LAN-only 由模块按历史兼容性决定
 * （部分旧固件在 LAN-only 也上报 boot_id，宿主允许）。
 * include_ble：仅 BLE/双模为 true；true 时上报 ble_name、可选 ble_address
 * 与 ble_key_ready。ble_address 为空时省略该字段（与旧固件读取 MAC 失败时
 * 的行为一致，宿主会拒绝缺少地址的 BLE 配置）。
 * lan_address 为空时 lan_address/lan_port 成对省略。 */
typedef struct {
    const char *transport_mode;
    const char *package_transport;
    const char *module_instance;
    const char *pin_sha256;
    bool include_boot_id;
    const char *boot_id;
    bool include_ble;
    const char *ble_name;
    const char *ble_address;
    bool ble_key_ready;
    const char *lan_address;
    uint16_t lan_port;
} module_transport_report_t;

/* 生成未格式化的 module-transport-v1 JSON 并写入 buffer（含结尾 NUL）。
 * 返回 JSON 字节数（不含 NUL）；参数无效或长度（含 NUL）超过 capacity 时
 * 返回 0 且 buffer 清空。 */
size_t module_transport_report_build(const module_transport_report_t *report,
                                     char *buffer, size_t capacity);

/* 内嵌签名包的两个文件（符号由 EMBED_FILES 生成），由运行时统一按
 * package_get/package_chunk 的读取回调格式提供。 */
typedef struct {
    const uint8_t *json_start;
    const uint8_t *json_end;
    const uint8_t *archive_start;
    const uint8_t *archive_end;
} module_transport_package_assets_t;

/* 可作为 module_data_set_package_reader 的 reader 传入，context 指向
 * module_transport_package_assets_t。只暴露 package.json 与 package.tar.zst。 */
size_t module_transport_package_read(const char *file, uint32_t offset,
                                     uint8_t *buffer, size_t capacity,
                                     uint32_t *total, void *context);

#ifdef __cplusplus
}
#endif
