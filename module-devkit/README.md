# 模块开发者工具包

> 路径说明：旧文档里的 `esp/...` 现位于 `esp/...`（完整仓库快照随主仓分发）。外部仓库
> [gggitj/ESP-Modular-Terminal-Service](https://github.com/gggitj/ESP-Modular-Terminal-Service) 里的相对路径不变。


面向固定 ESP32-S3 / LinkIt / Pi 终端平台的独立 SDK。复制本目录即可开发，不需要主仓库源码。主机 `.so` 在 Pi 上运行，ESP 负责传感器、控制面、数据面及插件包提供。

## 能力边界（先读）

这份公开 SDK 覆盖“打包、签名、验签、清单校验、明文 mock 联调”。当前分支的传输路线以
[docs/design/module-ble-transport.md](../docs/design/module-ble-transport.md) 为准：模块在
`module-transport-v1` 上报四种 `transport_mode`（`fixed_hotspot_lan`、`fixed_ble`、
`dual_ble_first`、`dual_lan_first`），宿主按模式选择 LAN 或 BLE 业务会话；双模按优先级
切换，只对链路故障回退（每次切换重新认证，token/身份/挑战响应/密钥缺失等安全失败不回退）。
三条路径的成熟度**不一样**：

- **LAN（可通）**：`module_data_service` 已是 **TLS 1.2+ 服务端**（`module_data_tls.c`），
  自签证书 + 指纹钉扎（`pin_sha256`）+ token；证书 CN 必须等于十进制 `module_id`。
  `modules/smart-planter` 按这条跑到了 `session_ready`。
- **BLE（按契约实现）**：BLE 业务使用 **NimBLE SMP（LE Secure Connections + bonding）**，
  GATT 写特征要求加密链路；应用层用 `0xB1‖challenge` 的 HMAC-SHA256 挑战应答证明模块持有
  32 字节会话密钥。密钥只通过 LAN TLS 的 `ble_pair` 配对下发并存入模块 NVS，宿主按设备
  保存在本机。验收时按实际模式确认 BLE 会话到 `session_ready`，不能用 LAN 结果替代。
  旧版把 BLE 记为不可用的说明已过时；实际状态以当前契约与各模块的验证记录为准。
- **`template/` 生成的工程（旧模板，不是新模块的通信参考）**：控制面仍用已过时的
  `module_control_service`，上报的 `module_config` 缺少 `pin_sha256` 与 `module_instance`。
  新模块不要照抄模板的固件控制面；参考 `modules/smart-planter` 与 `modules/xiaotian`。
  模板只保留 ABI、QML 和打包骨架，通信实现未对齐当前标准。

因此请把本文的“离线包验证”与“业务面联调”分开验收；不要因为包签名验过，
就认为业务链路已经通了。

另外注意：BLE 示例配置的 write/notify UUID 是
`9b860002-214c-4de0-a9f4-f70e6a100002` / `9b860003-214c-4de0-a9f4-f70e6a100003`；
此前示例误写成两个 `…100001`，按旧示例接真实硬件会找不到特征（已修）。

## 目录导航

| 路径 | 内容 |
| --- | --- |
| `module_devkit.py` | 初始化、环境检查、校验、资源整理、签名发布、准备固件嵌入包 |
| `firmware-build.sh` | 按 `MODE`（`LAN` / `BLE` / `DUAL_BLE_FIRST` / `DUAL_LAN_FIRST`）构建传输变体，不烧录 |
| `ai_guide.py` | 为模块生成 AI 开发上下文 |
| `mock-device.py` | 本机回环 TCP/HTTP 模拟设备入口 |
| `sdk/include/` | 稳定主机 C ABI 和 C++ 辅助头文件 |
| `sdk/esp32/` | 独立 LinkIt、控制面、业务数据面、标准板组件 |
| `toolchain/module-aarch64.cmake` | aarch64 交叉工具链：自动探测 Qt 6.5.3 SDK，校验基线，关闭 RPATH |
| `template/` | 旧模板骨架：ABI、通用 QML 页面、测试和打包；固件通信实现未对齐当前标准，不要用于新模块的通信参考 |
| `tools/` | 自带的签名/验签配包器和模拟协议实现 |
| `docs/` | AI 分阶段指南、物理验收清单、SDK维护与同步说明 |

### 主要文档

- [AI coding 引导](docs/AI-CODING-GUIDE.md)
- [物理 Pi 验收清单](docs/PHYSICAL-PI-TEST.md)
- [SDK 与正式 ESP 源码的维护关系](docs/MAINTENANCE.md)
- [BLE / LAN 传输路线与 BLE 数据面加密契约](../docs/design/module-ble-transport.md)
- [智能盆栽完整示例](../modules/smart-planter/README.md)（示例工程在主仓库 `modules/`）
- [智能盆栽已测/未测范围](../modules/smart-planter/VALIDATION.md)
- [简体中文LCD布局与颜色传输](../modules/smart-planter/esp/components/ui_env/LCD-DESIGN.md)
- [中文字体、许可证及生成方式](../modules/smart-planter/esp/components/ui_env/fonts/README.md)

## 从零开始

下面从 SDK 目录执行；在主仓库中先 `cd module-devkit`。

```sh
python3 module_devkit.py doctor
python3 module_devkit.py init /path/to/my-module --module-id 200 --name "我的模块"
python3 ai_guide.py /path/to/my-module --module-id 200 --transport LAN
python3 module_devkit.py validate /path/to/my-module
```

**数据格式（P1，可选）**：模块需要在 `manifest.json` 顶层声明 `data_schema`。SDK 提供三个离线命令：

```sh
python3 module_devkit.py schema init  /path/to/my-module
python3 module_devkit.py schema check /path/to/my-module
python3 module_devkit.py schema check /path/to/my-module --strict
python3 module_devkit.py schema migrate /path/to/my-module --to 2
```

`schema init` 只生成草稿，字段类型/required/范围仍需人工确认。`schema check` 解析 `appData.append` / `appendSample/Measurement/Reading` 的参数：对象字面量、`const payload = {...}`、`payload.field = ...`、`...base` 展开、`Object.assign`、同文件/跨文件函数返回值，以及 C++ 的 `QJsonObject` / `QVariantMap` + `appData.append(...)` / 裸 `appendSample(...)`。C++ 只取字段名，不猜类型；`emit_event` 的载荷是线上遥测，不属于 `data_schema`，不参与字段校验。动态键、无法静态解析的函数返回值会打印 `[WARN]`；`--strict` 下按失败处理。它仍是静态近似，不是编译器级分析；宿主运行时 `DataSchema::validateRecord` 是最终防线。`schema migrate` 默认只加字段；删/改字段必须加 `--force`，执行前会打印受影响字段清单。宿主已切 `PI_MODULE_API_VERSION=3`：缺 `data_schema`、`platform_api=2` 或 `min_host_api=3` 的包在加载前拒载。

让 AI 阅读生成的 `AI-CONTEXT.md` 和 `docs/AI-CODING-GUIDE.md`。最小模板不是完整业务实现；希望直接参考真实传感器、图示、历史存储和测试时，阅读智能盆栽示例。

**模块身份不能随意改后就保证接入。** 模块 ID、实例、地址、token 必须与既有 Pi profile 的接受范围一致；本项目实测智能盆栽使用 module_id=80。不修改 Pi 配置的前提下，应沿用已 provision 的身份及签名链。

## 模块能用到的宿主能力（v3）

新模块不只是「收数据、画页面」，宿主还提供了这些能力。完整签名与踩坑说明见
[docs/AI-CODING-GUIDE.md](docs/AI-CODING-GUIDE.md) 的「宿主能提供什么」一节。

**QML 侧（模块页直接可用，无需 import）**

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

三个容易踩的坑：

- **C++ 的 `network_request` / `file_request` 是同步阻塞**（最长 35 s），不要在 `on_data`
  热路径里调；QML 的 `appNetwork.request` 才是异步的。
- 返回的 `const char*` 只活到下一次调用。`pi_module_sdk` 已拷成 `std::string`。
- 老宿主的函数指针可能是空的，调用前判空（封装里已经做了）。

**上行业务数据一律走 `emit_event` / `pi_module_sdk::publish`**（模块 → 宿主）；
`send_data` 是**反方向**：宿主把业务指令下发给模块（模块侧在 `pi_module_on_data`
里收），不要拿它当上行通道用——这条在旧实现里被写反过，症状是模块页发出去的
命令被当成一条样本记进了库。`send_control` 是 PBR1 桥控制面，同样不是业务通道。

**上行 ≠ 落库。** 宿主收到模块的 `sample` 事件后只更新 `sessionModel.data`
供页面显示，**不会**自动写进 `module_records`。真正入库的是模块页里的
`appData.append(record, fields)`；页面不写，曲线、建议、端→边遥测就永远是空的，
而且不会报任何错。所有示例的 QML 和旧模板页面都自带 30 s 自动采样，新模块照抄 QML 这一段即可。

## 接入新模块不需要改桥板固件

桥板（`S3_PiBridge_LinkIt_Host`）是通用链路层，固件里不认识任何具体产品。新模块只要做到两件事，
桥板就不用动：

1. 在 LNK1 帧里自报自己的 `module_id`（花盘 0x50、啸天 0x51 …）；
2. 用 `POGO_CMD_MODULE_CONFIG`（0x03）上报一段合法的 `module-transport-v1`：

```json
{"schema":"module-transport-v1","transport_mode":"fixed_hotspot_lan",
 "package_transport":"data","module_instance":"<你的实例名>",
 "pin_sha256":"<64 位 hex>"}
```

`pin_sha256` 是 **LAN 的必需项**，不是可选项：宿主在 `TransportPolicy` 里用它做首次
信任登记（TOFU），缺失时 `ConnectionManager` 直接报「LAN 缺少已登记的证书指纹」，
会话永远起不来。它的值是 **SHA256(证书 DER)**（不是 PEM），由固件在启动时算出来
—— 照 `modules/smart-planter/esp/main/main.c` 的 `init_identity*()` 抄。
BLE 可以不带这一项。

`module_instance` 会被桥板搬到 attach 帧顶层；没自报时桥板回退
`CONFIG_PBRIDGE_INSTANCE`。注意它与固件数据面里的 `module_instance` **必须逐字相同**，
否则 `module_data_service` 会把 `session_open` 直接丢掉（表现为“连接超时”，不报错）。

`token` 不在这帧里：它只在宿主 profile 与固件 Kconfig 两处手工对齐，不一致时
固件同样静默丢弃 `session_open`。

`business_adapter` 与 `https_port` 是已从生产实现与桥板移除的设备直连字段，新模块不得上报
（桥板已不再解析或转发它们）。桥板对 `module_instance`、`boot_id`、`ble_name`、`ble_address`、
`ble_key_ready`、`lan_address`、`lan_port`、`package_available` 等字段做结构性校验（类型、长度、
字符集/基本格式），不限定产品取值；实例前缀可以自定，但 `module_instance` 必须与数据面逐字
一致。只有 `transport_mode` 与 `package_transport` 是协议级枚举，必须与树莓派侧
`TransportPolicy::applyModuleConfig()` 一致
（`fixed_hotspot_lan`/`fixed_ble`/`dual_ble_first`/`dual_lan_first`
× `data`/`hotspot_lan`/`http`）。BLE/双模模式还须按契约上报 `boot_id`、`ble_name`、
`ble_address`、`ble_key_ready`，拿到 LAN 地址后上报 `lan_address`/`lan_port`。

模块没自报的字段桥板会兜底：`module_id` 回退编译期配置、`module_instance` 回退
`CONFIG_PBRIDGE_INSTANCE`；任何**出现但格式非法**的可选字段会让整帧被拒，不会把半截配置传下去。

细节见 `esp/bridge/S3_PiBridge_LinkIt_Host/README.md` 的「模块身份与配置透传」。

## Qt 基线：只有 6.5.3

全项目统一在 **Qt 6.5.3**（目标机与开发机同版本），**6.4.x 已不支持**。模板与所有
`modules/` 模块的 `CMakeLists.txt` 都写 `find_package(Qt6 6.5 REQUIRED COMPONENTS Core)`，
低于 6.5 直接配置失败——这是故意的，别为了编过把门槛调低。

**不要用板端系统 Qt 编模块。** Pi 的发行版 Qt 是 6.4.2，用它编出来的 `.so` 会和宿主的
6.5.3 运行时不匹配；症状是模块加载失败或运行时找不到符号，而错误现场离构建很远。
正确做法是用 `dist/sdk/qt653-arm64`（Qt 6.5.3 aarch64 开发树）交叉编译。

## 主机构建与资源整理

交叉编译用 devkit 自带的工具链，它会自动探测 `dist/sdk` 三件套并校验 Qt ≥ 6.5：

```sh
python3 module_devkit.py doctor        # 先看 aarch64 那一节的 OK/MISSING
cmake -S /path/to/my-module -B /path/to/host-build \
  -DMODULE_SDK_DIR="$PWD/sdk" \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/toolchain/module-aarch64.cmake"
cmake --build /path/to/host-build --parallel
python3 module_devkit.py stage /path/to/my-module /path/to/host-build \
  /path/to/package --arch aarch64
```

三件套（`qt653-arm64` / `host-qt` / `pi-sysroot`）是 4 GB 级二进制，**不随本 SDK 源码分发**。
在项目仓库里用仓库根的 `./tools/fetch_artifacts.sh` 下载到 `dist/sdk/`；单独使用本 SDK 时，
从项目 Release（tag `sdk-v1`）取这三件放到 `<devkit>/dist/sdk/`。也可以用自己的路径覆盖：

```sh
export ORPI_QT_PREFIX=/path/to/qt653-arm64
export ORPI_SYSROOT=/path/to/pi-sysroot
export ORPI_HOST_QT=/path/to/host-qt
export ORPI_STUB=/path/to/isoc23_compat.o   # 可选，见下
```

工具链做了两件容易被忽略但必须做的事：

- **不写 RUNPATH**。CMake 交叉编译默认会把 Qt 的绝对路径写进产物的 RPATH/RUNPATH；
  模块要在目标机上由宿主进程加载，那条开发机路径并不存在。`release`/`stage` 之后
  `module_devkit.py` 会检查并拒绝带开发机路径的产物。
- **`isoc23` 兼容桩**。宿主的 aarch64 交叉包 glibc 是 2.39，sysroot 是 2.36；不补桩时
  产物会记录 `GLIBC_2.38` 需求，在目标板上报 `version 'GLIBC_2.38' not found`。
  工具链用 `-L` 把 sysroot 的 libc/libm 提前，并注入 `cross-build/isoc23_compat.o`。

`stage` 核对实际 ELF 架构并收集整个 QML 目录，不只收集入口页面。输出目录必须为空，避免混入旧资源。Pi 插件需要 ARM64；本机 x86_64 库不能当作 Pi 产物。

## 通用 QML 页面模板

`template/qml/ModulePage.qml` 是一份**结构与信息层级参照智能花盘、但不写死任何颜色**的
通用页面，`init` 生成的新模块直接就能跑起来。它已经接好宿主注入的全部接口：

- **数据**：`appData.query(record, {limit:1})` 定时取最近一行，用 `received_at` 判断在线
  （15 s 余量），而不是「有没有数据」——拔线后历史还在，只看有无数据会一直显示在线；
- **建议**：`appAdvice` 完整状态机（`ready` / `busy` / `NO_ADVICE` / `error` / `unavailable`），
  `adviceReady` 的 `payload` 是 `{items:[{text,risk}], source}`，`source` 区分云端模型与端侧本地方案；
- **布局**：建议入口卡 → 标题行 → Hero 卡（带主视觉插槽）→ 指标网格（列数随数量自适应，
  宽屏最多 4 列、窄屏 2 列）→ 页脚说明；建议页整幅同色底右滑，沿用花盘的平移动画。

颜色策略是这份模板的重点：宿主只注入 `background` / `surface` / `foreground` / `accent` / `scale`
五个令牌，模板**不写任何色值**，卡片层次靠 `veil(alpha)`（前景色低透明度）和
`accentVeil(alpha)` 派生。因此同一份页面在浅色与深色主题下都成立，也不会和宿主主题打架。

新模块主要改文件顶部「模块配置」那一段：`kicker`、`headline`、`heroNote`、
`sampleRecord`（换成自己 `data_schema` 里的记录名）、`metrics`、以及可选的 `heroVisual`。

## 模块业务逻辑测试

模板自带一个测试骨架，不需要真机、不需要装模块：

```sh
cmake -S /path/to/my-module -B /path/to/test-build \
  -DMODULE_SDK_DIR="$PWD/sdk" -DMODULE_TESTING=ON \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.5.3/gcc_64
cmake --build /path/to/test-build --parallel
ctest --test-dir /path/to/test-build --output-on-failure
```

它用一个假 host 把 `emit_event` 抓下来，断言模块按 manifest 声明的 `data_schema` 发了记录。
真机上出现「页面没数据」时，先跑这个能区分是模块没发，还是宿主没接。

## 签名与固件

```sh
python3 tools/package_tool.py build /path/to/package /path/to/signed /secure/private.pem aarch64
python3 tools/package_tool.py install-local /path/to/signed /secure/public.pem /path/to/test-cache 80 aarch64
python3 module_devkit.py prepare-firmware /path/to/signed /path/to/embedded
export PI_MODULE_SDKCONFIG=/secure/sdkconfig
export PI_MODULE_PACKAGE_DIR=/path/to/embedded
./firmware-build.sh /path/to/my-module LAN /path/to/firmware-build
```

签名可留在持有私钥的机器上完成。示例中的 `80` 应与实际模块一致；BLE和LAN使用独立构建目录。固件构建会将嵌入包复制到目标工程的 `firmware/`，这些生成文件已忽略。

也可使用 `module_devkit.py release PROJECT OUTPUT KEY --arch aarch64 --toolchain TOOLCHAIN --firmware-mode LAN --sdkconfig CONFIG` 完成构建和配包闭环。需要本机可读取签名私钥；不希望私钥离开 Pi 时，使用上面的 `stage` 和分离签名流程。

## 平台规则与边界

- 控制面走 LinkIt/PBR1；业务按 `transport_mode` 走 LAN（TLS 1.2+ + 证书指纹 + token）或
  BLE（NimBLE SMP 加密链路 + `0xB1` 挑战应答 + LAN 配对下发密钥）。双模只对链路故障按优先级
  回退，每次切换重新认证；安全/身份类失败不回退。验收按模块声明的实际模式逐项确认。
- `attach` 不是业务就绪；TLS 握手、证书指纹比对、token、序号及 `session_ready`
  全部通过才算建立会话。
- 沿用 Pi 当前发布公钥时无须修改 Pi 配置；包须由匹配私钥签名。SDK不自带私钥，不能凭公钥生成匹配私钥。
- 可脱离实机开发、构建和签名，前提是已有工具链与匹配私钥；最终硬件验收仍需实机。
- `pi_module_stop()` 同步停止所有线程、定时器、回调和发送后才允许卸载。
- 没有可靠外部电源检测接线时，供电来源为 unknown；不能用电池电量计推断USB供电。硬件过放保护、自锁按钮及真正切电不是软件或SDK可以替代的。
- 不自动刷写ESP、不改Pi信任配置、不停止终端服务。私有配置、密钥及Flash备份不公开分发。
