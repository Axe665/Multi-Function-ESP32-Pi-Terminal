# 模块开发者工具包

> 路径说明：本仓库里的开发工具目录是 `module-devkit/`。独立 SDK 分发时整个目录独立可用，
> 将下文 `module-devkit/` 前缀去掉、在 SDK 根目录执行即可。
>
> 文档导航：[项目文档总索引](../docs/README.md) · [AI 模块开发引导](docs/AI-CODING-GUIDE.md) ·
> [通用 ESP 模块传输运行时](../docs/design/generic-module-runtime.md) · [模块 BLE / LAN 传输路线](../docs/design/module-ble-transport.md) ·
> [模块包与安装模型](../docs/module-package-model.md) · [桥板 RC522 UID 匿名化](../docs/design/nfc-uid-anonymization.md)

面向固定 ESP32-S3 / LinkIt / Pi 终端平台的独立 SDK。复制本目录即可开发，不需要主仓库源码。
主机 `.so` 在 Pi 上运行，ESP 负责传感器、控制面、数据面及插件包提供。

## 能力边界（先读）

本 SDK 现在支持**开发机没有 Pi 实机也能按 CLI 跑完离线开发流程**：

```
init → 写代码 → validate/schema → 离线测试 → build 宿主 .so → package-sign
 → verify 本地验签 → mock 本地联调 → firmware ESP32 固件构建
```

`quickstart` 会把这些步骤串起来，并自动生成本机开发密钥/开发 token/开发 sdkconfig。
三条事实必须分清：

- **离线开发 ≠ 真机验收**：离线流程证明构建、签名、验签、本地协议回环与固件可编译，不能替代 Pi + 模块实机。
- **本地开发密钥 ≠ 生产信任**：`package-sign` 默认在 `<project>/.devkit/keys/` 生成开发密钥，只在本机使用、已 gitignore。
  **开发包不能直接安装到生产 Pi**，除非生产 Pi 显式配置了该开发公钥；生产交付必须用生产私钥重新签名。
- **mock 有边界**：
  - `LAN`：真实 TLS 1.2+ 握手 + 证书指纹固定 + `CN=module_id` 校验 + `session_open`/`session_ready`、
    `ping/pong`、`package_get`/`package_chunk`、`data` 命令/数据事件、`session_close` 完整回环。
  - `BLE`/`DUAL_*`：本地 mock 只覆盖**构建、签名、包验证与 `module-transport-v1` 协议帧层**
    （双模额外跑 LAN lane 闭环）；真实 BlueZ/GATT、NimBLE SMP 加密、`0xB1‖challenge` 挑战应答
    与 BLE-only 热点配对必须真机验收，不能把本地 mock 结果写成 BLE 实机通过。
- **默认 native 固件仅开发验证**：`quickstart` 默认 `--arch native`（x86_64）用于无 aarch64 SDK 的开发机；
  它构建出的固件嵌入的是 x86_64 开发包，**不能用于生产 Pi**。生产必须用 `--arch aarch64` 及对应 SDK
  重新构建主机包与固件。

### 四种传输模式

模块在 LinkIt 握手后的 `module-transport-v1` 配置帧里上报 `transport_mode` 与 `package_transport`：

| CLI / firmware-build 模式 | `transport_mode` | 业务面 | 包通道 | 备注 |
| --- | --- | --- | --- | --- |
| `LAN` | `fixed_hotspot_lan` | LAN/TLS | `data` | 镜像不含 NimBLE，`CONFIG_BT_ENABLED=n` |
| `BLE` | `fixed_ble` | BLE GATT + 挑战应答 | 默认 `hotspot_lan`（Kconfig 可改） | 未配对时临时 LAN 配对入口；热点包 HTTP 需配置网关 |
| `DUAL_BLE_FIRST` | `dual_ble_first` | LAN + BLE，优先 BLE | `data` | 仅链路故障按优先级回退，每次切换重新认证 |
| `DUAL_LAN_FIRST` | `dual_lan_first` | LAN + BLE，优先 LAN | `data` | 仅链路故障按优先级回退，每次切换重新认证 |

安全/身份/token/挑战响应/密钥缺失等失败不回退。`firmware-build.sh` 会按模式写入
`CONFIG_APP_PI_TRANSPORT_*`、`CONFIG_APP_PI_PACKAGE_*` 与 `CONFIG_BT_*`，与运行时
`module_transport_mode_from_kconfig()` / `module_transport_package_from_kconfig()` 的映射一致。

## 快速开始（无需 Pi）

```sh
# 仓库根目录执行；独立 SDK 目录里把 module-devkit/ 前缀去掉
python3 module-devkit/module_devkit.py doctor
python3 module-devkit/module_devkit.py quickstart ./my-module \
  --module-id 200 --name "我的模块" --transport LAN --non-interactive
```

交互式（省略参数）会逐项询问工程目录、module_id、名称、传输模式；自动化/测试用 `--non-interactive`。
`quickstart` 依次执行并在每步打印进度与下一步：

| 步骤 | 产物 / 说明 |
| --- | --- |
| `init` | 模块工程（ABI v3 插件、QML、manifest、测试、四模式固件、`AGENTS.md`） |
| `validate` | manifest / `data_schema` / QML 入口校验 + `schema check` |
| `test` | 离屏 CMake 构建 + ctest（ABI、data_schema 字段、业务逻辑） |
| `build` | 宿主插件 `.so`（native 默认；或 `--arch aarch64` 交叉） |
| `package-sign` | 自动生成/复用 `.devkit/keys` 本地开发密钥，产出 `dist/package/{package.json,package.tar.zst}` |
| `verify` | 完全离线验签：Ed25519 签名、包摘要/大小、zstd 解包逐文件摘要、manifest/data_schema、ELF 架构 |
| `mock` | 启动本地回环 mock，按上述边界自检并报告 PASS |
| `firmware` | 自动生成 `.devkit/dev-sdkconfig`（开发 token，不含真实密码）、准备嵌入包、调用 `firmware-build.sh` 构建当前模式固件 |

- 自动探测本机 Qt 6.5.3（`/opt/Qt/6.5.3/gcc_64`、`~/Qt/...`、`ORPI_HOST_QT`、`CMAKE_PREFIX_PATH`），也可 `--qt-prefix`。
- 自动探测 ESP-IDF `export.sh`（`$IDF_PATH`、`~/esp/esp-idf-5.5/export.sh`、`~/esp/esp-idf/export.sh`），也可 `--idf-export`；`--skip-firmware` 可跳过。
- `--stop-after <step>` 可停在任一步；`--sdkconfig <私有配置>` 可改用私有 sdkconfig（不会打印/复制其中凭据）。
- 生成物（`.devkit/`、`build*/`、`dist/`、`embedded_package.*`、`sdkconfig*`）在模板 `.gitignore` 内，均不提交。

单独重跑各步骤：

```sh
python3 module-devkit/module_devkit.py build ./my-module --arch native
python3 module-devkit/module_devkit.py package-sign ./my-module --arch native
python3 module-devkit/module_devkit.py verify ./my-module/dist/package \
  --key ./my-module/.devkit/keys/public.pem --module-id 200 --arch native
python3 module-devkit/module_devkit.py mock ./my-module/dist/package \
  --key ./my-module/.devkit/keys/public.pem --module-id 200 --arch native --transport LAN
python3 module-devkit/module_devkit.py firmware ./my-module --mode LAN
```

`build`、`package-sign`、`verify`、`mock`、`firmware` 默认使用 `<project>/build/host`、
`<project>/dist/package`、`<project>/build/firmware-<mode>`；`--key`/`--public-key` 可换用自定义密钥。
`package-sign` 也接受 `--key <私钥>`；`quickstart --key <私钥>` 会在需要时从私钥推导公钥用于 `verify`。
`module-devkit/tools/package_tool.py` 本身也新增了 `verify` 子命令（`verify folder key module arch`），
供离线机或脚本直接验签；原有 `keys`/`build`/`verify-metadata`/`install*` 语义保持不变。

也可不经过 `quickstart`、直接手工用 mock 服务自检：

```sh
python3 module-devkit/mock-device.py ./my-module/dist/package --module-id 200 --tls \
  --self-check --public-key ./my-module/.devkit/keys/public.pem --arch native
# 或常驻起一个带 TLS 的回环 mock 设备（Ctrl-C 退出）：
python3 module-devkit/mock-device.py ./my-module/dist/package --module-id 200 --tls --tcp-port 4580 --http-port 4581
```

`mock-device.py --tls` 会打印本次临时证书的 `pin_sha256`，客户端需按指纹固定；`--self-check` 跑完
`session_open`/`package_get`/`data` 闭环即退出，不连接任何真机。

## 目录导航

| 路径 | 内容 |
| --- | --- |
| `module_devkit.py` | CLI：`init`、`quickstart`、`validate`、`schema`、`test`、`build`、`package-sign`、`verify`、`mock`、`firmware`、`release`、`stage`、`prepare-firmware`、`doctor` |
| `firmware-build.sh` | 按 `LAN` / `BLE` / `DUAL_BLE_FIRST` / `DUAL_LAN_FIRST` 构建固件变体，不烧录 |
| `ai_guide.py` | 为模块生成 AI 开发上下文（支持四模式） |
| `mock-device.py` | 本机回环 mock 入口（可选 `--tls`；`--self-check` 跑完 LAN/TLS 闭环后退出） |
| `tools/mock_client.py` | devkit 本地 mock 客户端：TLS 指纹固定、session_open/package_get/data 闭环、BLE 协议帧层说明 |
| `tools/package_tool.py` | 签名/验签/打包器（与主仓 `pi_terminal/tools/package_tool.py` 同步） |
| `sdk/include/` | 稳定主机 C ABI（`pi_module_api.h` v3）和 C++ 辅助头文件 |
| `sdk/esp32/` | 独立 LinkIt、数据面、通用传输运行时、标准板组件 |
| `toolchain/module-aarch64.cmake` | aarch64 交叉工具链：自动探测 Qt 6.5.3 SDK，校验基线，关闭 RPATH |
| `template/` | 通用模块模板：ABI、QML、测试、四模式固件（`module_transport_runtime`）、打包与 `AGENTS.md` |
| `tests/` | devkit 自动化测试（unittest；需要 Qt/IDF 的用例会实际构建，缺失环境明确 skip） |
| `docs/` | AI 分阶段指南、物理验收清单、ESP 工具链、SDK 维护说明 |

### 主要文档

- [AGENTS.md](AGENTS.md) — devkit 的 AI/开发者流程与边界
- [AI coding 引导](docs/AI-CODING-GUIDE.md)
- [物理 Pi 验收清单](docs/PHYSICAL-PI-TEST.md)
- [ESP 固件工具链](docs/ESP-TOOLCHAIN.md)
- [SDK 与正式 ESP 源码的维护关系](docs/MAINTENANCE.md)
- [通用 ESP 模块传输运行时](../docs/design/generic-module-runtime.md) — 四模式公共传输生命周期、接口与迁移说明
- [BLE / LAN 传输路线与 BLE 数据面加密契约](../docs/design/module-ble-transport.md)
- [模块包与安装模型](../docs/module-package-model.md) — 标准签名包与安装的唯一口径
- [桥板 RC522 UID 匿名化](../docs/design/nfc-uid-anonymization.md) — 桥板读卡事件的隐私边界
- [智能盆栽完整示例](../modules/smart-planter/README.md)（示例工程在主仓库 `modules/`）
- [智能盆栽已测/未测范围](../modules/smart-planter/VALIDATION.md)
- [简体中文 LCD 布局与颜色传输](../modules/smart-planter/esp/components/ui_env/LCD-DESIGN.md)
- [中文字体、许可证及生成方式](../modules/smart-planter/esp/components/ui_env/fonts/README.md)

## 从零开始（分步）

```sh
python3 module_devkit.py doctor
python3 module_devkit.py init /path/to/my-module --module-id 200 --name "我的模块"
python3 module_devkit.py validate /path/to/my-module
python3 module_devkit.py schema check /path/to/my-module
python3 module_devkit.py test /path/to/my-module
python3 module_devkit.py build /path/to/my-module
python3 module_devkit.py package-sign /path/to/my-module
python3 module_devkit.py verify /path/to/my-module/dist/package \
  --key /path/to/my-module/.devkit/keys/public.pem --module-id 200
python3 module_devkit.py mock /path/to/my-module/dist/package \
  --key /path/to/my-module/.devkit/keys/public.pem --module-id 200 --transport LAN
python3 module_devkit.py firmware /path/to/my-module --mode LAN
```

`init` 会复制模板并生成 `AGENTS.md`；`quickstart` 等价于按顺序执行上述步骤。`ai_guide.py` 可额外生成
`AI-CONTEXT.md`（不包含任何密钥）：

```sh
python3 ai_guide.py /path/to/my-module --module-id 200 --transport LAN
```

**数据格式（P1）**：模块需要在 `manifest.json` 顶层声明 `data_schema`。离线命令：

```sh
python3 module_devkit.py schema init  /path/to/my-module
python3 module_devkit.py schema check /path/to/my-module
python3 module_devkit.py schema check /path/to/my-module --strict
python3 module_devkit.py schema migrate /path/to/my-module --to 2
```

`schema init` 只生成草稿，字段类型/required/范围仍需人工确认。`schema check` 解析 `appData.append` /
`appendSample/Measurement/Reading` 的参数：对象字面量、`const payload = {...}`、`payload.field = ...`、
`...base` 展开、`Object.assign`、同文件/跨文件函数返回值，以及 C++ 的 `QJsonObject` / `QVariantMap` +
`appData.append(...)` / 裸 `appendSample(...)`。C++ 只取字段名，不猜类型；`emit_event` 的载荷是线上遥测，
不属于 `data_schema`，不参与字段校验。动态键、无法静态解析的函数返回值会打印 `[WARN]`；`--strict`/`--ci`
下按失败处理。它仍是静态近似，不是编译器级分析；宿主运行时 `DataSchema::validateRecord` 是最终防线。
模板 QML 的 `sampleRecord` 是动态记录名，所以 `schema check`（非 strict）能过但会有一条 WARN；若你要在
CI 中开启 `--ci`，请把记录名改为字面量或按需调整模板。`schema migrate` 默认只加字段；删/改字段必须加
`--force`，执行前会打印受影响字段清单。

## 模块身份、签名与打包

- 模块 ID（1–255）、实例名、地址、token 必须与 Pi profile 的接受范围一致；不要随手改既有身份后假设能接入。
- `package-sign` 需要先有对应架构的 `build` 产物；它把 `lib*.so`、`manifest.json`、整个 `qml/` 收集后
  用 `package_tool.py build` 生成带 Ed25519 签名的 `package.json` + `package.tar.zst`。
- 签名的 `package.json` 只含描述符与签名；`verify` 会校验签名、包 sha256/size、zstd 解包后的逐文件摘要、
  manifest 的 `module_id`/`package_id`/`package_version`/ABI/Qt/unload 契约、`data_schema` 与 ELF 架构。
- **生产 Pi 信任链不变**：平台公钥不随 SDK 分发。SDK 不自带任何生产私钥；本地开发密钥不能用于冒充生产包。
- 现有 `release` 也支持四模式固件：

```sh
python3 module_devkit.py release PROJECT OUTPUT /secure/platform-private.pem \
  --arch aarch64 --toolchain /secure/pi-toolchain.cmake \
  --firmware-mode DUAL_LAN_FIRST --sdkconfig /secure/sdkconfig
```

`--firmware-mode` 取值 `LAN` / `BLE` / `DUAL_BLE_FIRST` / `DUAL_LAN_FIRST`；`release` 默认 `--arch native`，
生产打包务必显式 `--arch aarch64` 并确认输出 `.so` 为 aarch64。签名可留在持有私钥的机器上完成：
`stage` 收集未签名包，之后在签名机运行 `package_tool.py build` 与 `package_tool.py verify`。

### 本地密钥与离线验签

`tools/package_tool.py keys <目录>` 在指定目录生成 `private.pem`（0600）与 `public.pem`。`quickstart` /
`package-sign` 默认把开发密钥放在 `<project>/.devkit/keys/`，并在日志中明确提醒“开发包不能直接装生产 Pi”。
`mock-device.py --tls` 会在临时目录生成一次性自签 P-256 身份（CN=`module_id`），退出即清理；它不是生产证书。

## 固件构建

`firmware/main/main.c` 使用 `module_transport_runtime`，只保留演示采样与宿主命令分发；四种模式通过
`firmware/main/Kconfig.projbuild` 选择，由 `firmware-build.sh` 写入派生 sdkconfig：

```sh
export PI_MODULE_SDKCONFIG=/path/to/private-or-dev-sdkconfig
export PI_MODULE_PACKAGE_DIR=/path/to/embedded-package-dir   # 含 embedded_package.*
./firmware-build.sh /path/to/my-module LAN /path/to/fw-build
```

- `LAN`：`fixed_hotspot_lan` + `data` + BT 关闭（`CONFIG_BT_ENABLED=n`，镜像中无 NimBLE 代码）。
- `BLE`：`fixed_ble` + 默认 `hotspot_lan` + BT/NimBLE 打开；热点包 HTTP 允许对端由
  `CONFIG_APP_PI_DATA_GATEWAY` / 自定义 WiFi 适配器提供。
- `DUAL_BLE_FIRST` / `DUAL_LAN_FIRST`：`data` + BT/NimBLE 打开。
- 不同模式用独立 build 目录；`firmware-build.sh` 会从私有 sdkconfig 派生模式配置并清理旧模式符号，不烧录。
- 固件嵌入包由 `prepare-firmware` 或 `firmware` / `release` 从签名包目录复制；私钥绝不进入固件工程。
- 模板默认生成占位 `embedded_package.*` 以便编译；通过 `quickstart` / `prepare-firmware` 会覆盖为签名包。

## 通用 QML 页面模板

`template/qml/ModulePage.qml` 是一份**结构与信息层级参照智能花盘、但不写死任何颜色**的通用页面，
`init` 生成的新模块直接就能跑起来。它已经接好宿主注入的全部接口：

- **数据**：`appData.query(record, {limit:1})` 定时取最近一行，用 `received_at` 判断在线（15 s 余量），
  而不是「有没有数据」——拔线后历史还在，只看有无数据会一直显示在线；30 s 自动 `appData.append` 落库。
- **建议**：`appAdvice` 完整状态机（`ready` / `busy` / `NO_ADVICE` / `error` / `unavailable`），
  `adviceReady` 的 `payload` 是 `{items:[{text,risk}], source}`，`source` 区分云端模型与端侧本地方案；
  打开建议视图只展示已有内容/加载历史，只有显式点击生成按钮才发请求。
- **布局**：建议入口卡 → 标题行 → Hero 卡（带主视觉插槽）→ 指标网格 → 页脚说明；建议页整幅同色底右滑。
- **主题**：颜色全部从 `hostTheme` 的 `background`/`surface`/`foreground`/`accent`/`scale` 派生
  （`veil`/`accentVeil`），不写死色值，浅色/深色主题都成立。

主要改文件顶部「模块配置」：`kicker`、`headline`、`heroNote`、`sampleRecord`（换成自己 `data_schema`
里的记录名）、`metrics`、`trendField`、`heroVisual`。

## 模块能用到的宿主能力（v3）

完整签名与踩坑说明见 [docs/AI-CODING-GUIDE.md](docs/AI-CODING-GUIDE.md)。摘要：

**QML 侧（按名字直接用）**

| 属性 | 用途 |
| --- | --- |
| `appData` | 模块数据入口（v3 名；`moduleData` 是兼容别名）：`records()`、`append(record, fields)`、`appendBatch`、`query(record, {from,to,limit})`、`series(record, field, {spanMs, stepMs})`、`validateRecord`、`requestAdvice()` |
| `appAdvice` | 建议通道：`setModuleId(id)` + `request({record, windowMs})`，异步回 `adviceReady` / `adviceFailed` |
| `appNetwork` | 异步 HTTP(S)：`request({method,url,headers,bodyBase64,timeoutMs})` → `finished(id, response)` |
| `appFiles` | 受控文件：`request(op, args)`；写权限需先 `requestWriteAccess()` |
| `sessionModel` / `userContext` / `hostTheme` | 会话、用户、主题 |

**C++ 侧（`pi_host_services`，SDK 已封装在 `pi_module_sdk.h`）**

`send_data`、`send_control`（仅桥板诊断）、`emit_event`、`publish_event`、`publish_action`、
`data_directory`、`log`、`network_request`、`file_request`。

容易踩的坑：

- **C++ 的 `network_request` / `file_request` 是同步阻塞**（最长 35 s），不要在 `on_data` 热路径里调；
  QML 的 `appNetwork.request` 才是异步的。
- 返回的 `const char*` 只活到下一次调用；`pi_module_sdk` 已拷成 `std::string`。
- 老宿主的函数指针可能是空的，调用前判空（封装里已经做了）。
- **上行业务数据走 `emit_event` / `pi_module_sdk::publish`**（模块 → 宿主）；`send_data` 是反方向
  （宿主把业务指令下发给模块，模块侧在 `pi_module_on_data` 里收），不要拿它当上行通道。
  `send_control` 是 PBR1 桥控制面，同样不是业务通道。
- **上行 ≠ 落库**：宿主收到 `sample` 只更新 `sessionModel.data`，真正入库靠页面
  `appData.append(record, fields)`；页面不写，曲线、建议与端→边遥测永远是空的且不报错。
- 单条业务上行 ≤ 512 字节；`CONFIG_ESP_MAIN_TASK_STACK_SIZE` 模板已设 16384（TLS 身份生成需要）。

## 接入新模块不需要改桥板固件

桥板（`S3_PiBridge_LinkIt_Host`）是通用链路层，不认识具体产品。新模块只需做到两件事：

1. 在 LNK1 帧里自报自己的 `module_id`；
2. 用 `POGO_CMD_MODULE_CONFIG`（0x03）上报合法的 `module-transport-v1`：

```json
{"schema":"module-transport-v1","transport_mode":"fixed_hotspot_lan",
 "package_transport":"data","module_instance":"<你的实例名>",
 "pin_sha256":"<64 位 hex>"}
```

- `pin_sha256` 是 LAN 必需项（SHA256(证书 DER)，由 `module_transport_runtime` 首次启动生成身份后上报）。
- BLE/双模还须上报 `boot_id`、`ble_name`、`ble_address`、`ble_key_ready`；拿到 LAN 地址后上报
  `lan_address`/`lan_port`。
- `module_instance` 必须与数据面 `session_open` 逐字一致；`token` 不在配置帧里，只在宿主 profile 与
  固件私有 sdkconfig 两处对齐。
- 设备直连字段（`business_adapter`、`https_port`）已从宿主与桥板移除，新模块不得上报。
- 字段细节见 `esp/bridge/S3_PiBridge_LinkIt_Host/README.md` 的「模块身份与配置透传」。

## Qt 基线：只有 6.5.3

全项目统一在 **Qt 6.5.3**（目标机与开发机同版本），**6.4.x 已不支持**。模板与所有模块的
`CMakeLists.txt` 都写 `find_package(Qt6 6.5 REQUIRED COMPONENTS Core)`，低于 6.5 直接配置失败。

**不要用板端系统 Qt 编模块。** Pi 发行版 Qt 是 6.4.2，编出来的 `.so` 与宿主 6.5.3 运行时不匹配。
正确做法是用 `dist/sdk/qt653-arm64`（Qt 6.5.3 aarch64 开发树）交叉编译。

## 主机构建与资源整理

交叉编译用 devkit 自带工具链，它会自动探测 `dist/sdk` 三件套并校验 Qt ≥ 6.5：

```sh
python3 module_devkit.py doctor        # 看 native Qt 与 aarch64 两节
python3 module_devkit.py build /path/to/my-module --arch aarch64
# 等价于：
cmake -S /path/to/my-module -B /path/to/host-build \
  -DMODULE_SDK_DIR="$PWD/sdk" \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/toolchain/module-aarch64.cmake"
cmake --build /path/to/host-build --parallel
python3 module_devkit.py stage /path/to/my-module /path/to/host-build \
  /path/to/package --arch aarch64
```

三件套（`qt653-arm64` / `host-qt` / `pi-sysroot`）是 GB 级二进制，**不随本 SDK 源码分发**。
在仓库根用 `./tools/fetch_artifacts.sh` 下载到 `dist/sdk/`；单独使用 SDK 时从 Release 获取。
也可用环境变量覆盖：`ORPI_QT_PREFIX`、`ORPI_SYSROOT`、`ORPI_HOST_QT`、`ORPI_STUB`。

工具链做了两件容易忽略的事：

- **不写 RUNPATH**。交叉编译默认把开发机 Qt 绝对路径写进 RPATH/RUNPATH，在 Pi 上不存在；
  `release` 对 aarch64 产物检查并拒绝带绝对 RPATH 的库。
- **`isoc23` 兼容桩**：宿主的 aarch64 交叉包 glibc 2.39 vs sysroot 2.36；工具链注入兼容桩避免
  `GLIBC_2.38` 需求。native `build` 不套用该限制（本机运行需要 Qt 前缀），只用于开发机联调。

`stage` 核对实际 ELF 架构并收集整个 QML 目录；输出目录必须为空。Pi 插件需要 ARM64，本机 x86_64
库不能当作 Pi 交付产物。

## 模块业务逻辑测试

模板自带测试骨架，不需要真机、不需要装模块：

```sh
python3 module_devkit.py test /path/to/my-module
# 等价于：cmake -S . -B build-test -DMODULE_TESTING=ON ... && ctest ...
```

它用假 host 抓 `emit_event`，断言模块按 manifest 声明的 `data_schema` 发记录；真机「页面没数据」
时先跑它能区分模块没发还是宿主没接。

## devkit 自动化测试

```sh
python3 -m unittest discover -s module-devkit/tests -p 'test_*.py' -v
```

覆盖：模板结构与四模式 Kconfig/脚本映射、`quickstart` 非交互流程（init→validate→test→build→
package-sign→verify→mock，以及有 ESP-IDF 时的固件构建）、`package-sign` 默认开发密钥、`verify`
对篡改包/错密钥/错架构的拒绝、mock LAN/TLS 闭环（错误指纹/缺包不通过）、BLE/双模的构建/签名/协议帧层
边界。需要 Qt 6.5.3 或 ESP-IDF 的用例在环境缺失时明确 `skip`，不会假装通过；本机实测命令与结果
记录在提交说明中。

## 平台规则与边界

- 控制面走 LinkIt/PBR1；业务按 `transport_mode` 走 LAN（TLS 1.2+ + 证书指纹 + token）或 BLE
  （NimBLE SMP 加密链路 + `0xB1` 挑战应答 + LAN 配对下发密钥）。双模只对链路故障按优先级回退，
  每次切换重新认证；安全/身份类失败不回退。验收按模块声明的实际模式逐项确认。
- `attach` 不是业务就绪；TLS 握手、证书指纹比对、token、序号及 `session_ready` 全部通过才算建立会话。
- 沿用 Pi 当前发布公钥时无须修改 Pi 配置；包须由匹配私钥签名。SDK 不自带私钥，不能凭公钥生成匹配私钥。
- 可脱离实机开发、构建和签名，前提是已有工具链与匹配私钥；最终硬件验收仍需实机。
- `pi_module_stop()` 同步停止所有线程、定时器、回调和发送后才允许卸载。
- 没有可靠外部电源检测接线时，供电来源为 unknown；不能用电池电量计推断 USB 供电。
- 不自动刷写 ESP、不改 Pi 信任配置、不停止终端服务。私有配置、密钥及 Flash 备份不公开分发。
