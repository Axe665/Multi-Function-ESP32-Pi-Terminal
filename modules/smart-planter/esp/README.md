# 智能盆栽 · 环境看板 模块固件

> 模块：智能盆栽 · 环境看板 ｜ id 80 ｜ 形态：完整双端（ESP + 主机 + QML）

本工程是智能盆栽固件的正式维护入口；业务代码早期从 `module-devkit/examples/smart-planter/firmware/` 合并而来，该示例目录已随 2026-12 仓库整理移除。

## 数据面身份（2026-12-05 起，现由共享运行时承载）

以前这里用编译期 `MODULE_TLS_PIN_SHA256` + `module_tls_identity.h` 里的**预置证书**
（CN=80，`pi_terminal/.desktop/tls/80/`），结果是所有 S3 模块共用同一把私钥——
拆一台就等于拿到全体身份。

现在改为每设备独立身份：

- 首次启动在 NVS（namespace `s3module_id`，键 `cert` / `key`）生成 P-256 密钥对，
  自签 `CN=<十进制 module_id>` 证书，私钥不出设备；
- 指纹 `SHA256(证书 DER)` 在 `module-transport-v1` 帧里随 `pin_sha256` 上报，
  Pi 侧做首次信任登记（TOFU）；
- `module_data_tls_set_identity()` 必须在第一次 `module_data_service_start()` 之前调用
  ——`module_data_tls` 在首次 accept 时就锁定配置，start 之后再注入无效。

`CONFIG_ESP_MAIN_TASK_STACK_SIZE` 相应从 8192 提到 **16384**：mbedtls 在 `app_main`
里生成证书需要更大的主任务栈，栈不够会以 `A stack overflow in task main` 重启，
而错误现场离原因很远。

**当时验证状态（2026-12-05）：只做过 `idf.py build`，没有烧到实机跑过。** 真机验收时重点看
两条日志：`generated per-device TLS identity CN=80` 和 `data-plane identity ready pin=…`，
然后确认 Pi 侧能进 `ready`。当前四模式编译状态见下方「构建验证（2026-12-16）」；真机验收仍未完成。

## 传输模式（2026-12 新增；当前仅编译验证）

固件按 [传输路线与 BLE 数据面加密](../../../docs/design/module-ble-transport.md) 支持四种
`transport_mode`，由 `main/Kconfig.projbuild` 的 `APP_PI_TRANSPORT_MODE` 四选一；
`module-devkit/firmware-build.sh` 的 MODE 会写入对应配置。

公共传输生命周期（LinkIt 安装与 `0x03` 配置帧、`module-transport-v1` 上报、每设备 TLS
身份、LAN/BLE/双模与 BLE-only 配对入口、WiFi/热点包 HTTP 与恢复重试）由共享组件
`esp/shared/module_transport_runtime` 承载，见
[通用模块传输运行时](../../../docs/design/generic-module-runtime.md)。本模块只保留传感器采样、
供电保护、LCD/按键和业务命令回调（`request_disconnect`）；身份仍使用 NVS 命名空间
`s3module_id` 的 `cert`/`key`，LAN-only 保持不上报 `boot_id`。

| MODE / Kconfig | `transport_mode` | 启动的服务 | 插件包通道 | `CONFIG_BT_ENABLED` |
| :--- | :--- | :--- | :--- | :--- |
| `LAN` / `APP_PI_TRANSPORT_FIXED_HOTSPOT_LAN`（默认） | `fixed_hotspot_lan` | 仅 LAN 业务服务（TLS + mDNS） | `data` | n |
| `BLE` / `APP_PI_TRANSPORT_FIXED_BLE` | `fixed_ble` | 仅 BLE GATT | `hotspot_lan`（`APP_PI_PACKAGE_HOTSPOT_HTTP`） | y |
| `DUAL_BLE_FIRST` / `APP_PI_TRANSPORT_DUAL_BLE_FIRST` | `dual_ble_first` | LAN 业务服务 + BLE GATT | `data` | y |
| `DUAL_LAN_FIRST` / `APP_PI_TRANSPORT_DUAL_LAN_FIRST` | `dual_lan_first` | LAN 业务服务 + BLE GATT | `data` | y |

- `fixed_hotspot_lan`：只启动 LAN 业务服务，不编译、不启动任何 BLE/NimBLE 代码；
  构建脚本写 `CONFIG_BT_ENABLED=n`，`esp/shared/module_data_service/CMakeLists.txt` 在
  BT 关闭时不编译 `module_data_ble*.c`。
- `fixed_ble`：只用 `module_data_service_start_ble_only()` 启动 BLE GATT，不监听 LAN 业务
  端口、不广播 mDNS。未配对（NVS 无 32 字节会话密钥）时调用
  `module_data_service_start_pairing()`，在 `APP_PI_DATA_PORT` 上临时开 LAN 配对入口；
  配对成功后入口自动关闭，本次启动不再重开。WiFi 仅用于该配对入口和可选的 hotspot HTTP
  包通道（端口 `APP_PI_DATA_PORT + 1`，`APP_PI_DATA_GATEWAY` 作为允许的对端地址）。
  重新配对需清空模块 NVS 密钥（恢复出厂）后重启。
- `dual_ble_first` / `dual_lan_first`：`module_data_service_start()` 启动 LAN 业务服务后再
  `module_data_service_start_ble()` 启动 BLE GATT；宿主按模式优先 lane、链路故障时回退，
  每次切换重新认证；插件包走 `data`。配对/换密钥复用已认证的 LAN 业务会话（共享组件处理）。

`module-transport-v1` 帧在**每次 LinkIt 配置帧发送前**由共享运行时的
`module_transport_report_build()` 按当前状态重建，不再启动时拼一次：基础字段 `schema`、`transport_mode`、`package_transport`、
`module_instance`、`pin_sha256`；BLE 模式（`fixed_ble` 与两个双模）追加
`boot_id`（每次启动 16 字节随机数生成的 32 位小写 hex）、`ble_name`、`ble_address`
（`ESP_MAC_BT`，小写冒号）、`ble_key_ready`；WiFi 拿到地址后追加 `lan_address` 与
`lan_port`（未就绪时省略，BLE-only 的 LAN 配对入口依赖它）。`fixed_hotspot_lan` 不上报
BLE 字段与 `boot_id`。三个 BLE 模式的 `CONFIG_BT_NIMBLE_NVS_PERSIST` 由构建脚本强制为 y，
保证链路层 bonding 持久化。

### 构建验证（2026-12-16，仅编译）

LAN、BLE、DUAL_BLE_FIRST、DUAL_LAN_FIRST 四个变体均已通过
`module-devkit/firmware-build.sh` 构建（ESP-IDF 5.5，ESP32-S3）。**未烧录、未上机、未与
宿主联调**；BLE 配对、LAN 配对入口、双模回退等运行期行为仍待硬件验收。

### 应用分区

`partitions.csv` 的 factory 分区已由 `0x177000` 扩到 `0x300000`：BLE/双模固件带 NimBLE 后
约 1.53 MB，`fixed_ble + hotspot_lan` 因链接临时 HTTP 包服务约 1.57 MB，旧分区放不下。
从旧分区设备升级时，烧录必须同时写入 `0x8000` 的 `partition-table.bin`，不能只写应用镜像。

## 构建（四种模式）

```sh
. ~/esp/esp-idf-5.5/export.sh
export PI_MODULE_SDKCONFIG=/secure/sdkconfig.private   # 私有配置，不入库
export PI_MODULE_PACKAGE_DIR=/path/to/embedded          # module_devkit.py prepare-firmware 的输出
./module-devkit/firmware-build.sh modules/smart-planter LAN            /path/to/fw-lan
./module-devkit/firmware-build.sh modules/smart-planter BLE            /path/to/fw-ble
./module-devkit/firmware-build.sh modules/smart-planter DUAL_BLE_FIRST /path/to/fw-dual-ble
./module-devkit/firmware-build.sh modules/smart-planter DUAL_LAN_FIRST /path/to/fw-dual-lan
```

脚本从 `modules/smart-planter` 自动定位 `esp/` 工程（独立 SDK 模板的 `firmware/` 布局仍支持），
把私有 sdkconfig 复制成 `<build>/sdkconfig.private`，再按 MODE 写入
`CONFIG_APP_PI_TRANSPORT_*`、`CONFIG_APP_PI_PACKAGE_*`、`CONFIG_BT_ENABLED`、
`CONFIG_BT_NIMBLE_ENABLED`、`CONFIG_BT_NIMBLE_NVS_PERSIST` 等键；私有 sdkconfig 里不要手写
这些模式键（会被覆盖）。脚本还会把 `PI_MODULE_PACKAGE_DIR` 下的 `embedded_package.json` /
`embedded_package.tar.zst` 复制到固件工程根目录，并向 `idf.py` 传递绝对路径的
`PI_MODULE_PACKAGE_DIR`。构建产物（不烧录）在 `<build>/s3_pogo_device.bin`、
`<build>/s3_pogo_device.elf`、`s3_pogo_device.map`、`bootloader/bootloader.bin`、
`partition_table/partition-table.bin`。

不经脚本手动构建时，仍需显式传入签名包目录，例如：

```sh
idf.py -C modules/smart-planter/esp -B /path/to/build \
  -DSDKCONFIG=/path/to/sdkconfig.private \
  -DPI_MODULE_PACKAGE_DIR=/path/to/embedded build
```

`sdkconfig.defaults` 默认是 LAN-only（BT 关闭、包通道 `data`）。改用 `fixed_ble` 或双模时，
必须自行启用 `CONFIG_BT_ENABLED=y` 与 `CONFIG_BT_NIMBLE_ENABLED=y` 并选择对应
transport/package；BLE 模式在 BT 关闭时会在编译期报错。

私有配置必须包含既有 `APP_PI_DATA_*` 字段（SSID、密码、instance、token、端口、热点静态地址、
BLE 名等）且与 Pi 一致；不要把新生成的默认配置当作已 provision 的配置。由台账生成的
`build/`、`sdkconfig*`、`dependencies.lock`、`managed_components/`、`embedded_package.*`
均不入库。

## 文件

- `main/main.c`：传感器数据、电量及供电状态组包、业务命令回调、本地按键断开；
  传输模式、配置帧、身份、数据面与包读取器由共享 `module_transport_runtime` 承载。
- `esp/shared/module_transport_runtime/`：通用传输运行时（本模块在 `esp/CMakeLists.txt`
  的 `EXTRA_COMPONENT_DIRS` 显式加入）。
- `main/Kconfig.projbuild`：`APP_PI_TRANSPORT_*` 四模式、包通道与私有配置项。
- `components/lcd_st7789/`：当前标准板 LCD 驱动。
- `components/ui_env/`：240×240纯黑简体中文LCD，Noto SC/Roboto灰阶字体，未知供电不再标成 USB；包含字体来源、许可和像素测试。
- `components/power_guard/`：可靠来源及新鲜数据下的持续低压保护。
- `../shared/pi_sensor_device/`：传感器和电量计。
- `../shared/lvgl/`：LVGL运行库。

主机插件与 QML 位于上一级模块目录的 `src/`、`qml/`（`modules/smart-planter/`），不混入 ESP 固件代码；配包工具仍使用独立 SDK，签名包经 `PI_MODULE_PACKAGE_DIR` 输入本工程。

构建与安全边界见 [模块 README](../README.md)；顶层说明的分区尺寸已同步为 `0x300000`。中文 LCD 布局、RGB565 传输约定及回归入口见 [LCD 设计说明](components/ui_env/LCD-DESIGN.md)，字体许可与再生成说明见 [字体说明](components/ui_env/fonts/README.md)。

中文LCD已在此前任务中更新模块应用；本次仅归并和整理，不覆盖已有sdkconfig、不烧录、不重启Pi。SDK示例的对应副本通过仓库同步工具导出，不作为另一个独立维护分支。
