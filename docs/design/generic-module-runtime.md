# 通用 ESP 模块传输运行时

> 文档入口：[项目文档总索引](../README.md) · [BLE / LAN 传输路线](module-ble-transport.md) · [模块包与安装模型](../module-package-model.md) · [桥板 UID 匿名化](nfc-uid-anonymization.md) · [模块开发 SDK](../../module-devkit/README.md)

本文说明 `esp/shared/module_transport_runtime` 的职责边界、公开接口与模块接入方式。
它服务的基线是四种传输模式（[模块 BLE / LAN 传输路线](module-ble-transport.md)）以及
`module-transport-v1` 配置帧；宿主 C ABI 仍为 `pi_module_api.h` v3，宿主业务协议、
桥板协议与模块业务 JSON 均不因本组件改变。

## 1. 为什么抽取

在抽取前，`modules/smart-planter/esp/main/main.c` 与
`modules/xiaotian/esp/main/{node_main.c,pogo_service.c}` 各自复制了同一套公共逻辑：

- LinkIt device 的 DET 释放、`linkit_device_install`、轮询任务与 `0x03` 配置帧周期发送；
- `module-transport-v1` 的字段拼装与实时重建（BLE 字段、LAN 地址、指纹、`boot_id`）；
- 每台设备 TLS 身份（P-256 自签、NVS 持久化、`pin_sha256` 计算与 TLS 注入）；
- `module_data_service` 的 LAN / BLE / 双模 / BLE-only 启动顺序与失败重试；
- BLE-only 未配对时的临时 LAN 配对入口；
- 内嵌签名包读取器；
- WiFi 就绪后的 mDNS 重播、BLE-only 热点包 HTTP（`hotspot_lan`）启动/撤销与重连恢复。

这些逻辑与具体业务无关，任何一个新模块都要重复一遍，且容易在某个变体里漏掉恢复
路径。通用运行时把它们收敛到一个组件，模块只保留业务回调、业务数据收发、产品命令
以及自己的 WiFi 配网策略。

## 2. 边界与非目标

运行时**负责**：

- 上述公共传输生命周期与状态上报；
- 通过 `module_data_service_*` 启动/停止数据面能力，模块仍直接调用
  `module_data_service_publish()`、`module_data_service_request_disconnect()` 等业务 API；
- 通过可注入的 WiFi 适配接口驱动连接、重试、mDNS 重播与热点包 HTTP 的生命周期；
- 按模块提供的 NVS 命名空间/键名维持既有设备身份。

运行时**不负责**：

- 业务 JSON 消息格式、动作语义、传感器/页面逻辑、产品专有命令
  （例如花盆的 `request_disconnect`、啸天的串口 RPC 与红外状态机）；
- WiFi 配网协议与 AP/STA 策略（例如啸天的 setup AP 与 NVS 凭据）——这些留在模块，
  以 `module_transport_wifi_ops_t` 接入；
- 宿主侧策略、访问门控、桥板解析或任何宿主接口；
- 读取/提交私有 `sdkconfig` 或凭据。模块的 token、WiFi 密码等仍由模块私有配置或
  模块自己的 NVS 提供。

## 3. 组件结构

目录：`esp/shared/module_transport_runtime/`。源码同步到
`module-devkit/sdk/esp32/components/module_transport_runtime`（由
`tools/sync_module_devkit.py` 管理）。

| 文件 | 说明 |
| :--- | :--- |
| `include/module_transport_report.h` | 不依赖 ESP-IDF 的纯逻辑 API：模式/包通道枚举与映射、`module-transport-v1` 构建器、内嵌包读取器 |
| `module_transport_mode.c` | 四种模式的名称与能力查询（是否含 LAN/BLE、是否 BLE-only），包通道名称 |
| `module_transport_report.c` | 按规范拼装 `module-transport-v1` JSON；校验字段格式与 768 字节配置帧上限 |
| `module_transport_package.c` | 将 `EMBED_FILES` 生成的两个符号包装为 `module_data_package_read_cb_t` |
| `include/module_transport_identity.h` | 每设备 TLS 身份配置与结果 |
| `module_transport_identity.c` | 从模块指定 NVS 位置加载，缺失时生成 P-256 自签 `CN=<module_id>` 证书并计算 `pin_sha256` |
| `include/module_transport_runtime.h` | 运行时主 API、WiFi 适配接口、LinkIt 参数与状态查询 |
| `module_transport_runtime.c` | LinkIt 安装/轮询任务、配置帧发送、身份注入、数据面与 WiFi/热点包 HTTP 编排、恢复任务、Kconfig 映射与编译期模式校验 |
| `tests/` | 纯逻辑主机单测与覆盖率脚本 |

组件不包含任何产品名字或产品分支；兼容性选项（如 LAN-only 是否上报 `boot_id`）是
协议层开关，不是按模块名分支。

## 4. 生命周期与接口

### 4.1 初始化

```c
esp_err_t module_transport_runtime_init(const module_transport_runtime_config_t *config);
esp_err_t module_transport_runtime_start(void);
```

`module_transport_runtime_init()` 必须在 NVS 可用之后、第一次
`module_data_service_*start()` 与 TLS accept 之前调用。顺序：

1. 校验配置并复制运行时需要的结构和短字符串；
2. 若配置了自定义 `wifi->init`，先调用（例如模块需要打开射频或选择 AP/STA；
   啸天为保持既有随机源顺序，仍在 `app_main` 中于运行时初始化前调用 `init_wifi()`）；
3. 确保 `esp_netif_init()` 与默认事件循环存在（可重入，`ESP_ERR_INVALID_STATE` 视为已存在）；
4. 在模块指定的 NVS 命名空间/键名加载或生成 TLS 身份，调用
   `module_data_tls_set_identity()`；
5. 需要 BLE 字段或在 `report_boot_id_in_lan` 模式下，生成本次启动的 `boot_id`
   （16 字节随机数的 32 位小写 hex）；BLE/双模读取 `ESP_MAC_BT` 作为 `ble_address`。

`module_transport_runtime_start()` 执行：

1. 释放 DET（输入保持 1200 ms 再拉低并设为输出）并安装 LinkIt device；
2. 创建 LinkIt 轮询任务，按当前状态重建并发送 `0x03` 配置帧；
3. 若 `data_service_enabled`，注册包读取器并尝试一次数据面启动，再创建恢复任务。

数据面启动按模式分支：

| 模式 | 启动动作 |
| :--- | :--- |
| `fixed_hotspot_lan` | `module_data_service_start()`（LAN TLS + mDNS） |
| `fixed_ble` | `module_data_service_start_ble_only()`；未配对时在 `data_port` 上 `start_pairing()` |
| `dual_ble_first` / `dual_lan_first` | `module_data_service_start()` 成功后再 `module_data_service_start_ble()` |

失败不导致重启，日志记录后由恢复任务周期重试；LinkIt/传感器等其余功能继续运行。
BLE-only 配对入口重复尝试直到模块 NVS 已有 32 字节密钥；密钥已存在或写入后不再打开。

### 4.2 配置帧

LinkIt 任务在 `LINKIT_STATE_WIRED` 时每 `config_interval_ms`（默认 1000 ms）调用
`module_transport_report_build()`，按**当时**状态重建 JSON；每次发送后保留 80 ms
间隔，避免覆盖桥板单接收槽中的配置帧。字段：

- 固定：`schema=module-transport-v1`、`transport_mode`、`package_transport`、
  `module_instance`、`pin_sha256`；
- BLE/双模：`boot_id`、`ble_name`、`ble_address`（读取失败时省略，由宿主拒绝该配置）、
  `ble_key_ready`（实时查询 NVS 密钥状态）；
- 任意模式在 LAN 可用时：`lan_address`、`lan_port` 成对上报（来自 WiFi 适配器的
  `lan_ready` 或标准 STA 的 `module_data_wifi_get_ip`）。

`report_boot_id_in_lan` 仅控制 LAN-only 是否上报 `boot_id`：规格允许 LAN-only 省略
（花盆保持不上报），部分历史固件会上报（啸天保持上报）。

### 4.3 状态查询

```c
const char *module_transport_runtime_boot_id(void);
const char *module_transport_runtime_pin_sha256(void);
bool module_transport_runtime_ble_key_ready(void);
bool module_transport_runtime_lan_ready(char *buffer, size_t capacity);
void module_transport_runtime_link_status(module_transport_link_status_t *out);
```

模块的串口诊断/业务状态可使用这些只读查询；链路状态为 `ready/wired/rx_frames`，
由 `module_transport_runtime_link_status()` 原子读取。啸天的 `pogo_service.c` 已变为
该查询的薄封装，不再持有 LinkIt 任务或配置帧生成器。

### 4.4 运行时配置要点

`module_transport_runtime_config_t` 字段分组：

- 模式与包通道：`mode`、`package_transport`、`data_service_enabled`、
  `report_boot_id_in_lan`；
- 模块身份与数据面：`module_id`、`module_instance`、`token`、`data_port`、
  `package_http_port`、`ble_name`，以及身份 NVS 位置；
- 回调：`command_callback`/`command_context`（数据面业务命令）、
  `package_reader`/`package_reader_context`、`linkit`、WiFi 适配与 `on_lan_ready`；
- 恢复周期 `recovery_interval_ms` 与可选 mDNS `module_type`/`display_name`。

`module_transport_mode_from_kconfig()` 与 `module_transport_package_from_kconfig()`
把仓库标准的 `APP_PI_TRANSPORT_*` / `APP_PI_PACKAGE_*` Kconfig choice 映射为枚举；
运行时在编译期检查：

- BLE/双模模式要求 `CONFIG_BT_ENABLED=y`；
- LAN-only 模式要求 `CONFIG_BT_ENABLED=n`，避免镜像混入 NimBLE。

未使用标准 Kconfig 的模块可以显式传入模式/包通道枚举，不依赖这些符号。

## 5. WiFi 适配接口

WiFi 的硬件初始化、AP/STA 选择、NVS 凭据与配网入口属于产品策略，留在模块；
运行时通过 `module_transport_wifi_ops_t` 编排“何时连接、何时算 LAN 可用、何时重试、
热点包 HTTP 对端是谁”：

| 回调 | 说明 |
| :--- | :--- |
| `init` | 可选；init 阶段、身份生成前调用一次 |
| `start` | 可选；恢复任务首次尝试连接；为空表示 `init` 已开始连接或由适配器自行驱动 |
| `lan_ready` | 返回可用于 LAN 数据面的 STA 地址；setup AP 地址必须返回 false |
| `retry` | 可选；LAN 未就绪时按恢复周期调用 |
| `package_peer` | 可选；热点包 HTTP 允许对端 IPv4；不可用时回退到配置的 `package_http_peer` |

标准 STA 模块可直接提供 `wifi_sta_config`，由运行时内置适配器调用
`module_data_wifi_start()` / `module_data_wifi_get_ip()`，无需实现 ops。

恢复任务每个周期：

1. 补启动尚未成功的数据面服务（LAN、BLE GATT、BLE-only 配对入口）；
2. 首次需要时启动 WiFi；
3. 轮询 LAN 状态：
   - 由不可用转为可用：LAN 模式调用 `module_data_service_refresh_mdns()`，回调
     `on_lan_ready(ip, context)`，热点包通道按需启动只读 HTTP；
   - 持续可用且热点包通道尚未启动：重试启动包 HTTP；
   - 由可用转为不可用：停止热点包 HTTP，并调用 `retry` 重新连接；
4. 等待下一次恢复周期。

这保证 LAN 掉线后热点包 HTTP 被撤销、重连拿到地址后 mDNS 与热点包 HTTP 恢复，
同时保持 BLE-only 在未配对时配对入口与包 HTTP 的可用性。

## 6. 花盆与啸天迁移

| 项目 | `smart-planter` | `xiaotian` |
| :--- | :--- | :--- |
| 传输运行时位置 | `esp/shared/module_transport_runtime`（加入 `EXTRA_COMPONENT_DIRS`） | 同左（`EXTRA_COMPONENT_DIRS` 指向 `esp/shared`） |
| 模块 ID | `0x50` | `0x51` |
| 身份 NVS | namespace `s3module_id`，键 `cert` / `key` | namespace `xiaotian2`，键 `cert81` / `key81` |
| LAN-only `boot_id` | 不上报 | 保持上报 |
| WiFi 接入 | `wifi_sta_config`（Kconfig SSID/密码/静态地址，`module_data_wifi`） | 自定义 ops：`lan_ready`/`retry`/`package_peer`；`init_wifi` 保持先于 token/身份生成调用，setup AP/STA 与 NVS 凭据不变 |
| 包通道 | `data`；BLE 时包端点仍为 `data_port+1` | `data` 或 `hotspot_lan`（Kconfig） |
| 业务回调 | `request_disconnect` 等产品命令保留在 `pi_command_callback` | 串口 RPC、记录状态机、`on_data_command` 保留在 `node_main.c` |
| LinkIt 链路状态 | 由运行时日志与配置帧处理 | `pogo_service.c` 仅封装 `module_transport_runtime_link_status()` |
| 包读取器 | `module_transport_package_read` + 私有签名包目录 | 同左；`PI_MODULE_PACKAGE_DIR` 传入时优先于工程根目录内嵌包 |

花盆的传感器采样、供电保护、LCD 与按键任务不变；啸天的 `node_state`、串口任务与
每秒状态发布不变。两者业务 JSON 字段与动作语义均未改动。

## 7. 构建、同步与验证

- 构建脚本：`build_scripts/build_module_variant.sh MODULE MODE BUILD_DIR` 与
  `module-devkit/firmware-build.sh` 仍按 Kconfig 写入四模式与 BT 配置，无需新增参数；
  私有配置与签名包目录通过 `PI_MODULE_SDKCONFIG`、`PI_MODULE_PACKAGE_DIR` 传入。
- SDK 同步：
  ```sh
  python3 tools/sync_module_devkit.py --write
  python3 tools/sync_module_devkit.py --check
  ```
  同步脚本已把 `esp/shared/module_transport_runtime` 映射到
  `module-devkit/sdk/esp32/components/module_transport_runtime`。
- 主机单测：

  ```sh
  bash esp/shared/module_transport_runtime/tests/run_host_tests.sh
  ```

  覆盖模式映射、配置帧构建/非法输入与包读取器。
- 固件编译：两模块的 LAN、BLE、DUAL_BLE_FIRST、DUAL_LAN_FIRST 四种模式；
  只做编译验证，不烧录、不连接硬件。真机链路、BLE 配对、LAN 配对入口、热点包
  HTTP 与双模回退仍需现场验收。
- 相关离线测试：`esp/shared/module_data_service/tests/run_host_tests.sh`（BLE 分包/
  认证协议）与 `modules/xiaotian/esp/tests/state_test.c`（状态机）。
