# @MODULE_NAME@

> 模块：@MODULE_NAME@ ｜ id `@MODULE_ID@` ｜ 由 `module-devkit.py init` / `quickstart` 生成的通用模块工程。

本工程自带可离线运行的完整开发骨架：主机插件（`pi_module_api.h` v3）、通用 QML 页面、数据
Schema、业务测试、基于 `module_transport_runtime` 的四模式 ESP32-S3 固件、本地 mock 与签名打包。
开发机没有 Pi 实机时也能走完“初始化 → 写代码 → 校验 → 测试 → 构建宿主 `.so` → 开发密钥签名 →
本地验签 → mock LAN/TLS 联调 → 固件构建”；**这只证明协议/构建/打包链路，不等于真机验收**。

## 一键流程（无需 Pi）

在本工程目录下执行（`<devkit>` 指 `module-devkit/` 目录）：

```sh
python3 <devkit>/module_devkit.py quickstart . --non-interactive --transport LAN
```

`quickstart` 会自动探测本机 Qt 6.5.3（或读 `--qt-prefix` / `ORPI_HOST_QT`），在
`.devkit/` 生成本地开发密钥、开发用 token 和开发用 sdkconfig（均已 gitignore，绝不入库），
然后依次执行：

| 步骤 | 命令（可单独运行） | 产物 |
| --- | --- | --- |
| 1 | `init`（已由 quickstart 执行） | 工程骨架与占位嵌入包 |
| 2 | `validate` + `schema check` | manifest/data_schema 校验 |
| 3 | `test` | 离屏构建 + ctest（ABI/manifest/业务逻辑） |
| 4 | `build` | `build/host/libmodule.so` |
| 5 | `package-sign` | `dist/package/{package.json,package.tar.zst}` |
| 6 | `verify` | 本地离线验签（签名/摘要/解包/ELF 架构） |
| 7 | `mock` | 回环 LAN/TLS + `session_open`/`package_get`/`data` 闭环 |
| 8 | `firmware` | 所选模式的 ESP32-S3 固件（需 ESP-IDF 已安装，可自动探测） |

只想跑某几步时给 `quickstart` 加 `--stop-after <步骤>`，或直接调用对应子命令。交互式运行可省略
参数，`quickstart` 会逐项询问。之后修改代码时，重跑：
`build` → `package-sign` → `verify` → `mock` → 固件构建。

**开发包不能直接装到生产 Pi。** 开发密钥只在本机 `.devkit/keys/` 中，签名出的开发包只有用这把
开发私钥对应的公钥（不是在 Pi 信任链里的生产公钥）才能验签通过。生产交付须用生产私钥重新
签名；本项目不保存任何真实私钥、token 或 WiFi 密码。

## 目录

| 路径 | 内容 |
| --- | --- |
| `module.cpp` | 主机插件：ABI 入口、数据解析、action（`pi_module_api.h` v3） |
| `manifest.json` | 包身份、宿主契约与 `data_schema` |
| `qml/ModulePage.qml` | 通用页面：标题 / 主视觉 / 指标 / 趋势 / 建议滑页 |
| `qml/components/` | `MetricTile` / `TrendChart` / `StateBadge` |
| `tests/module_test.cpp` | 假 host 业务逻辑测试（ABI、data_schema 字段） |
| `firmware/` | ESP32-S3 固件：`module_transport_runtime` 四模式 + 演示采样 |
| `.devkit/` | 本机生成的开发密钥/token/sdkconfig（gitignore，不入库） |
| `AGENTS.md` | 给 AI 协作者的流程与边界说明 |

## 固件传输模式（四选一）

固件使用 `module_transport_runtime`，通过 Kconfig 选择与 `module-transport-v1` 一致的模式：

| 模式 | `transport_mode` | 包通道 | 说明 |
| --- | --- | --- | --- |
| `LAN` | `fixed_hotspot_lan` | `data` | 仅 LAN/TLS；镜像不含 NimBLE |
| `BLE` | `fixed_ble` | 默认 `hotspot_lan`（可改 `data`） | 仅 BLE；未配对时临时 LAN 配对入口 |
| `DUAL_BLE_FIRST` | `dual_ble_first` | `data` | LAN+BLE，宿主优先 BLE，链路故障才回退 |
| `DUAL_LAN_FIRST` | `dual_lan_first` | `data` | LAN+BLE，宿主优先 LAN，链路故障才回退 |

单独构建某个模式固件：

```sh
python3 <devkit>/module_devkit.py firmware . LAN
# 或直接：
PI_MODULE_SDKCONFIG=<私有或开发 sdkconfig> \
PI_MODULE_PACKAGE_DIR=<含 embedded_package.* 的目录> \
<devkit>/firmware-build.sh . DUAL_LAN_FIRST build/firmware-dual_lan_first
```

`firmware-build.sh` 会按模式写入 `CONFIG_APP_PI_TRANSPORT_*`、`CONFIG_APP_PI_PACKAGE_*` 与
`CONFIG_BT_ENABLED`/`CONFIG_BT_NIMBLE_ENABLED`，并将签名包复制进 `firmware/` 供内嵌。
`quickstart` 默认构建当前 `--arch` 的主机包；开发机没有 aarch64 Qt SDK 时默认 `native`
（x86_64）只用于离线链路验证，**生产 Pi 固件必须用 `--arch aarch64` 构建并嵌入 ARM64 包**。

## 数据链路要点

- 模块上行：固件 `module_data_service_publish(...)` → 宿主 `data` 事件 → 页面
  `sessionModel.data` 镜像；**宿主不会自动落库**。页面必须调用 `appData.append(record, fields)`
  才写入 `module_records`，模板 `ModulePage.qml` 自带 30 s 自动采样。
- 页面查询：`appData.query(record, {limit:1})` 取最近一行，用 `received_at` 判断在线。
- 建议：`appAdvice` 是异步通道；打开建议视图只展示已有内容/加载历史，只有显式点击「提建议/
  生成建议」按钮才发请求。不要改回“打开即请求”。
- Schema：`appData.append` 的记录名与字段必须已声明在 `manifest.json.data_schema`，否则宿主静默
  丢弃。`schema check` 的静态分析对动态变量名会给出 WARN；`--ci/--strict` 会把无法静态验证的
  位置判失败，模板中 `sampleRecord` 就是这种位置。

## 宿主注入项

- `hostTheme`：`background` / `surface` / `foreground` / `accent` / `scale`。
- `appData`：`ready` / `schemaReady` / `moduleId` / `lastError` / `query` / `series` / `append`；
  `moduleData` 是兼容别名，新代码写 `appData`。
- `appAdvice`：`setModuleId` + `request({record, windowMs})`，异步回 `adviceReady` / `adviceFailed`。
- `appNetwork` / `appFiles`：只有 manifest 声明 `network_api: broker` / `file_api: home-read`
  时才可用。
- `sessionModel` / `userContext`：会话与当前用户。

## 下一步（进入真机前）

1. 在 `manifest.json` 填入真实 `name`、`capabilities`、`actions`、`data_schema`。
2. 在 `firmware/main/main.c` 替换演示采样为真实传感器/业务命令。
3. 按需改 `qml/ModulePage.qml` 顶部「模块配置」与展示。
4. 按 `module-devkit/docs/PHYSICAL-PI-TEST.md` 在真实 Pi + 模块上验收 LAN/TLS、BLE 配对/加密链路
   与四种模式回退；BLE/双模的 BlueZ/GATT 链路不能由本地 mock 代替。
