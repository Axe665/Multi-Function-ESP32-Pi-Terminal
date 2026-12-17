# 啸天红外护栏固件（module_id 81 / 0x51）

> 来源：GitHub PR [#75](https://github.com/Axe665/Multi-Function-ESP32-Pi-Terminal/pull/75)
> head `SomaRia-Meta:feat/xiaotian-next` @ `fa18569ff9563b0b4a7bf51ea694b163d8625d16`
> （2026-12-05，已关闭未合并）。本目录已按当前模块契约改造，不再保留历史上游的独立面板/本地工具链路，
> 上游随附的 USB 工具与桥板身份路由候选也不在本仓库交付范围；设备直连方案已废弃并从宿主生产实现移除。
> 契约见 [模块 BLE / LAN 传输路线与 BLE 数据面加密](../../../docs/design/module-ble-transport.md)。
>
> 当前内嵌包版本：**2.1.3**（`xiaotian.ir_fence`）。2.1.2 的构建记录见 [verification/RESULTS.md](verification/RESULTS.md)（历史）；文档入口见 [项目文档总索引](../../../docs/README.md)。

## 形态

标准 pogo 模块：LinkIt 控制面握手 + 标准 `module-transport-v1` + 认证的 LAN/BLE 数据面 +
固件内嵌签名插件包。旧的独立主机链路及其证书已从固件与文档中删除；宿主生产实现不支持设备直连，
只通过标准会话与 `package_get/package_chunk` 安装内嵌包。

| 面 | 实现 |
|---|---|
| 控制面 | LinkIt device 角色，`module_id=0x51`；每次配置帧（0x03）按当前状态重建 `module-transport-v1` |
| 业务数据面 | `esp/shared/module_data_service`（LAN TLS + mDNS，或 BLE GATT，或双模同时启动） |
| 插件包 | 内嵌 `embedded_package.{json,tar.zst}`；LAN/双模走 `data`，BLE-only 走 `hotspot_lan`（只读 HTTP 4581） |
| 串口 | USB 串口 JSON 行命令用于诊断、配对/配网与记录；不是宿主业务通道 |

### 四种传输模式（Kconfig `APP_PI_TRANSPORT_MODE`）

| Kconfig | `transport_mode` | 启动的服务 | `package_transport` | `CONFIG_BT_ENABLED` |
|---|---|---|---|---|
| `APP_PI_TRANSPORT_FIXED_HOTSPOT_LAN`（默认） | `fixed_hotspot_lan` | LAN 业务服务（TLS + mDNS） | `data` | 必须为 `n` |
| `APP_PI_TRANSPORT_FIXED_BLE` | `fixed_ble` | BLE GATT；未配对时临时开 LAN 配对入口 | `hotspot_lan` | 必须为 `y` |
| `APP_PI_TRANSPORT_DUAL_BLE_FIRST` | `dual_ble_first` | LAN 业务服务 + BLE GATT | `data` | 必须为 `y` |
| `APP_PI_TRANSPORT_DUAL_LAN_FIRST` | `dual_lan_first` | LAN 业务服务 + BLE GATT | `data` | 必须为 `y` |

- LAN-only 构建不编译 NimBLE 源码，`main` 也不依赖 `bt`；`CONFIG_BT_ENABLED=y` 的 LAN 模式会在编译期报错。
- BLE-only 未配对时在 `lan_port` 上打开临时 LAN 配对入口，写入 32 字节会话密钥后共享服务自动关闭监听；
  BLE/双模的配对密钥只经 LAN TLS 下发，`ble_pair` 不在 BLE lane 上处理。
- BLE-only 热点包 HTTP 在 Wi-Fi 取得地址后启动，只服务 `/package.json` 与 `/package.tar.zst`，
  允许的客户端是当前 STA 网关（Pi 热点）或 `APP_PI_DATA_GATEWAY` 覆盖值。

## 监测启停

- pogo 触点从拔开变为吸附（插回底座）时固件自动调用 `xt_enable` 开始监测；上电时已经
  插在底座上也视为一次插入。用户/宿主手动 `disable` 后保持停用，直到下一次拔出再插入，
  不会每秒自动改回。
- `enable` / `disable` 仍走标准业务会话，需 `boot_id` + `if_revision` 乐观并发校验；
  状态里的 `enabled`、`mode=monitoring`、`revision` 随 `status` 上报。

## 文件

| 路径 | 作用 |
|---|---|
| `main/node_main.c` | 业务主逻辑：Wi-Fi 配网策略/事件、token、串口 console、状态机采样、每秒状态发布；传输生命周期交给共享 `module_transport_runtime` |
| `main/pogo_service.c/h` | 仅封装共享运行时提供的 LinkIt 链路快照（`ready`/`wired`/`rx_frames`）；不再自行安装或轮询 LinkIt |
| `main/Kconfig.projbuild` | 四模式、BLE 名、LAN 端口、热点包 HTTP 端口与允许对端覆盖 |
| `main/node_state.c/h` | 红外状态机：20 ms 去抖、变更计数、记录租约、64 条环形事件 |
| `main/main.c` | 遗留探针（GPIO4 心跳），**不在 SRCS 里**，不参与构建 |
| `components/` | 自带 `linkit_sdk`（含 0x51 ↔ XIAOTIAN 映射）、`board_pins`、`diagnostics` |
| `embedded_package.json` / `.tar.zst` | 内嵌签名包：`xiaotian.ir_fence`，8 文件（`.so` + manifest + QML），宿主验签后安装 |
| `verification/` | 构建验证记录（2.1.2 记录为历史）；硬件实测以现场记录为准 |
| [UPSTREAM-HANDOVER.md](UPSTREAM-HANDOVER.md) | 从上游交接中保留的硬件接线、pogo 身份、运行语义与现场验收要点 |
| `tests/state_test.c` | 状态机单测 |
| `esp/shared/module_transport_runtime/` | 共享通用传输运行时：LinkIt/配置帧、TLS 身份、LAN/BLE/双模启动、BLE 配对入口、WiFi 恢复与热点包 HTTP |

## 数据面身份与上报字段

- 首次启动在 NVS（namespace `xiaotian2`，键 `cert81`/`key81`）生成 P-256 自签证书，**CN=81**
  （宿主校验 `CN == module_id`），私钥不出设备。指纹 `SHA256(证书 DER)` 作为 `pin_sha256` 上报。
- 身份加载/生成、`module_data_tls_set_identity()` 注入与 `pin_sha256` 上报由共享
  `module_transport_runtime` 在 `init` 阶段统一完成（必须在第一次 accept 之前）。
- `token` 首次启动随机生成并保存在 NVS；`module_instance` 为 `xiaotian-<Wi-Fi STA MAC>`。
- `boot_id` 每次启动随机生成 32 位小写十六进制，由运行时在 `init` 阶段生成，先于 LinkIt
  安装与 `0x03` 配置帧。
- 每次 LinkIt 配置帧由运行时按当前状态重建 `module-transport-v1`，字段包括：
  `schema`、`transport_mode`、`package_transport`、`module_instance`、`pin_sha256`、`boot_id`；
  BLE/双模额外上报 `ble_name`、`ble_address`（`ESP_MAC_BT`，小写冒号）与 `ble_key_ready`（NVS 中是否已有会话密钥）；
  STA 加入 Pi 热点并拿到地址后上报 `lan_address` 与 `lan_port`（`APP_PI_DATA_PORT`，默认 4580），未拿到地址时省略这两个字段。
  setup AP 模式下模块自建的 `192.168.4.1` 宿主并不可达，因此不上报 `lan_address`/`lan_port`。
- 旧独立主机身份（NVS 旧 `cert`/`key`）在启动时擦除，仅保留标准 LAN 身份 `cert81`/`key81`。

## 构建

本工程是模块仓库项目，不是 `module-devkit` 模板；推荐用仓库的四模式脚本，从仓库根执行：

```bash
source ~/esp/esp-idf-5.5/export.sh
export PI_MODULE_SDKCONFIG=/path/to/private-base.sdkconfig   # 文件须存在，见下
export PI_MODULE_PACKAGE_DIR="$PWD/modules/xiaotian/esp"     # 私有签名包目录；未指定时回退工程根目录内嵌包
bash build_scripts/build_module_variant.sh xiaotian LAN            <构建目录>
bash build_scripts/build_module_variant.sh xiaotian BLE            <构建目录>
bash build_scripts/build_module_variant.sh xiaotian DUAL_BLE_FIRST <构建目录>
bash build_scripts/build_module_variant.sh xiaotian DUAL_LAN_FIRST <构建目录>
```

- 脚本为每种模式生成独立 sdkconfig：写入四个 `CONFIG_APP_PI_TRANSPORT_*`、`CONFIG_APP_PI_PACKAGE_*`
  以及 `CONFIG_BT_ENABLED`/`CONFIG_BT_NIMBLE_ENABLED`；`LAN` 模式显式关闭 BT。
- 公共传输逻辑（LinkIt 与配置帧、身份、四模式服务启动、BLE-only 配对入口、WiFi 恢复、
  热点包 HTTP）在共享 `esp/shared/module_transport_runtime`；本工程通过 `EXTRA_COMPONENT_DIRS`
  自动发现。设计见 [通用模块传输运行时](../../../docs/design/generic-module-runtime.md)。
- 啸天的 token 与 Wi-Fi 凭据都在设备 NVS 中生成/配置，不来自 sdkconfig。因此 `PI_MODULE_SDKCONFIG`
  只需一个存在的 sdkconfig 文件作为起点（例如仅含 `CONFIG_IDF_TARGET="esp32s3"` 的临时文件），
  其余配置由 `sdkconfig.defaults` 填充；**不要把真实 token 或 Wi-Fi 密码写进仓库**。
- 产物在构建目录下：`xiaotian_io4_probe.bin`、`bootloader/bootloader.bin`、`partition_table/partition-table.bin`。
- 组件来源：`CMakeLists.txt` 的 `EXTRA_COMPONENT_DIRS` 指向仓库根 `esp/shared`；自带 `components/` 由 IDF 自动发现；
  `main/idf_component.yml` 声明 `espressif/mdns ^1.8`。
- `PI_MODULE_PACKAGE_DIR` 传给 CMake 时内嵌该目录下的 `embedded_package.json` / `.tar.zst`；
  未传入时回退工程根目录跟踪的内嵌包。
- 若手工执行 `idf.py`：默认 Kconfig 与 `sdkconfig.defaults` 就是 LAN-only（不启用 BT），可在干净 sdkconfig 下直接构建；
  BLE/双模需要切换到对应 `CONFIG_APP_PI_TRANSPORT_*` 并打开 `CONFIG_BT_ENABLED`、`CONFIG_BT_NIMBLE_ENABLED`，
  同时保留 `CONFIG_BT_NIMBLE_NVS_PERSIST=y`。LAN-only 与 BT 启用并存、或 BLE/双模与 BT 关闭并存都会在编译期报错。

## 烧录

分区表不变（`nvs 0x9000`、`phy_init 0xf000`、`factory 0x10000`，app 区 3 MB）：

```bash
esptool.py --chip esp32s3 -p /dev/ttyACM0 -b 460800 \
  write_flash 0x0 <构建目录>/bootloader/bootloader.bin \
              0x8000 <构建目录>/partition_table/partition-table.bin \
              0x10000 <构建目录>/xiaotian_io4_probe.bin
```

**只写 0x10000** 即可升级，不动 NVS 就不会丢 token、证书、Wi-Fi 配置与 BLE 会话密钥。

## 串口命令（USB）

USB 串口保留用于诊断与本地配置，输出单行 JSON。业务动作与数据仍走标准 LAN/BLE 会话：

| 命令 `op` | 说明 |
|---|---|
| `status` | 状态：`version`、`device_id`、`boot_id`、`enabled`、`ble_restarts`（仅 BLE 构建）、`stable`、`pogo`、`ip` 等 |
| `enable` / `disable` | 需 `boot_id` + `if_revision` 乐观并发校验 |
| `record_start` / `record_keepalive` / `record_stop` / `events` | 记录租约与事件拉取，需 `owner`、`session`、`boot_id` |
| `provision`（仅 USB） | 返回 `device_id`、`token`、`pin_sha256`、`lan_port`，拿到地址时附 `lan_address`；setup AP 时附 `setup_ssid`/`setup_password` |
| `set_wifi`（仅 USB） | 保存 WPA2 SSID/密码到 NVS 后重启；未配置时固件启动 setup AP |

启动/联网日志示例：`NODE_READY` 带 `version`、`transport_mode`、`package_transport`；`WIFI_READY` 带 `ip`。

## 真机验证

当前轮次的构建验证见 [verification/RESULTS.md](verification/RESULTS.md)。本次代码改造只完成四种模式的编译验证，
pogo 实板握手、真实 Wi-Fi 网关下的 LAN/BLE 业务会话、配对入口与热点包 HTTP、桥板/宿主联调由维护者在现场统一做硬件实测；
不要把“编译通过”或串口 `ready=true` 当成真实链路已验收。

仍未改动/注意：`embedded_package.*` 使用平台发布私钥签名；若 Pi 侧 `public_key` 已更换，需要重签后再安装。
