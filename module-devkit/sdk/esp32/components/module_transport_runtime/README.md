# module_transport_runtime — 通用 ESP 模块传输运行时

共享传输组件，供 `modules/*/esp` 模块固件复用。它只承载模块与 Pi 之间的公共传输
生命周期，不包含传感器、页面、业务 JSON 或产品专有命令。

设计说明见 [通用模块传输运行时设计](../../../docs/design/generic-module-runtime.md)。

## 职责

- LinkIt device 控制面：DET 释放、`linkit_device_install`、轮询任务、`0x03`
  配置帧周期发送与桥板单接收槽保护的 80 ms 间隔。
- `module-transport-v1` 上报：模式/包通道、实例名、`pin_sha256`、`boot_id`、
  BLE 字段（`ble_name`/`ble_address`/`ble_key_ready`）与实时 `lan_address`/`lan_port`。
- 每台设备 TLS 身份：按模块指定的 NVS 命名空间/键名加载，首次生成 P-256 自签
  `CN=<module_id>` 证书并注入 `module_data_tls`。
- `module_data_service` 生命周期：LAN 业务服务、BLE GATT、双模、BLE-only 启动与
  未配对时的临时 LAN 配对入口；失败按恢复周期重试。
- WiFi 编排：标准 STA（`module_data_wifi_*`）或模块自定义适配器；LAN 就绪/掉线
  转换时重播 mDNS、启动/撤销只读热点包 HTTP（`hotspot_lan`），并驱动重连。
- 内嵌签名包读取器：`module_transport_package_read()` 可直接作为
  `module_data_package_read_cb_t`，context 指向 `module_transport_package_assets_t`。

## 公开头文件

| 头文件 | 内容 |
| :--- | :--- |
| `include/module_transport_runtime.h` | 运行时配置、WiFi 适配接口、init/start 与状态查询 |
| `include/module_transport_report.h` | 与 ESP 无关的模式枚举、`module-transport-v1` 构建器与包读取器（可主机单测） |
| `include/module_transport_identity.h` | 每设备 TLS 身份的 NVS 加载/生成 |

## 接入顺序

```c
#include "module_transport_runtime.h"

static const module_transport_linkit_config_t s_linkit = {
    .det_gpio = POGO_PIN_DET,
    .config_cmd_id = 0x03,
    .config_interval_ms = 1000,
};
static const module_transport_package_assets_t s_assets = {
    .json_start = _binary_embedded_package_json_start,
    .json_end = _binary_embedded_package_json_end,
    .archive_start = _binary_embedded_package_tar_zst_start,
    .archive_end = _binary_embedded_package_tar_zst_end,
};

void app_main(void)
{
    /* 先初始化 NVS、业务存储与自己的 token/WiFi 配置。 */
    const module_transport_runtime_config_t config = {
        .mode = module_transport_mode_from_kconfig(),
        .package_transport = module_transport_package_from_kconfig(),
        .data_service_enabled = true,
        .report_boot_id_in_lan = false, /* 依历史固件上报行为选择 */
        .module_id = 0x50,
        .module_instance = CONFIG_APP_PI_DATA_INSTANCE,
        .token = CONFIG_APP_PI_DATA_TOKEN,
        .data_port = CONFIG_APP_PI_DATA_PORT,
        .package_http_port = (uint16_t)(CONFIG_APP_PI_DATA_PORT + 1),
        .ble_name = CONFIG_APP_PI_DATA_BLE_NAME,
        .identity_nvs_namespace = "s3module_id",
        .identity_cert_key = "cert",
        .identity_key_key = "key",
        .package_reader = module_transport_package_read,
        .package_reader_context = (void *)&s_assets,
        .command_callback = on_data_command,
        .command_context = NULL,
        .linkit = &s_linkit,
        .wifi_sta_config = &s_wifi_config, /* 或 .wifi = &s_custom_wifi_ops */
        .recovery_interval_ms = 5000,
    };
    ESP_ERROR_CHECK(module_transport_runtime_init(&config));
    ESP_ERROR_CHECK(module_transport_runtime_start());
    /* 启动模块自己的传感器/串口/采样任务；数据收发仍用 module_data_service_*。 */
}
```

- `init` 在第一次 `module_data_service_*start()` 与 TLS accept 之前调用。若提供
  自定义 `wifi->init`，它在身份生成之前执行（射频提供随机源、并选择 AP/STA 模式）。
- `start` 负责 DET 释放、LinkIt 安装、数据面服务与恢复任务创建。业务任务可在此
  之后创建。
- 配置里的字符串指针须比运行时生命周期更长（模块静态变量/Kconfig 常量）；运行时
  会复制结构体、实例名、token、BLE 名与回调上下文上的短字符串。

## 主机单测

```sh
bash esp/shared/module_transport_runtime/tests/run_host_tests.sh
```

覆盖纯逻辑：四种模式/包通道映射、`module-transport-v1` 字段组合与非法输入、
内嵌包读取边界。`module_transport_runtime.c` / `module_transport_identity.c`
依赖 ESP-IDF，通过四模式固件编译验证，不在主机单测范围内。

组件源码由 `tools/sync_module_devkit.py` 同步到 `module-devkit/sdk`；不要手改 SDK
副本。
