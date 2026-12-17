<div align="center">

![Pi Terminal 连接工作台：终端、控制桥和插接模块的等距机制示意](docs/assets/connection-atelier.svg)

# Multi-Function ESP32 · Pi Terminal

**一块触屏，一个终端，让不同的硬件模块拥有自己的界面。**

树莓派原生桌面 × ESP32-S3 模块 × 可打印外壳

![Qt 6.5.3](https://img.shields.io/badge/Qt-6.5.3-214c3d?style=flat-square&logo=qt&logoColor=white)
![C++17](https://img.shields.io/badge/C%2B%2B-17-214c3d?style=flat-square&logo=cplusplus&logoColor=white)
![ESP32-S3](https://img.shields.io/badge/ESP32-S3-214c3d?style=flat-square&logo=espressif&logoColor=white)
![CAD](https://img.shields.io/badge/CAD-STL%20%C2%B7%20STEP%20%C2%B7%203MF-a07736?style=flat-square)
![Status](https://img.shields.io/badge/status-in%20development-a07736?style=flat-square)

[目录](#目录) · [文档总索引](docs/README.md) · [维护技能](skills/README.md)

</div>

---

## 目录

- [项目是什么](#项目是什么)
- [当前功能与边界](#当前功能与边界)
- [架构](#架构)
- [四种传输模式](#四种传输模式)
- [NFC 与 RC522](#nfc-与-rc522)
- [模块开发](#模块开发)
- [文档总索引](#文档总索引)
- [维护技能](#维护技能)
- [硬件与展示](#硬件与展示)
- [构建与验收](#构建与验收)
- [已知限制](#已知限制)
- [历史资料](#历史资料)
- [素材与第三方说明](#素材与第三方说明)

## 项目是什么

**Multi-Function ESP32 · Pi Terminal** 是一个把原生触屏应用、外接硬件模块和 3D 打印结构连接起来的模块化终端项目。

树莓派运行 C++ / Qt Quick 桌面，提供浏览器、文件与媒体等日常应用；ESP32-S3 模块负责设备侧业务与传感器。终端通过 LinkIt/PBR1 控制面识别模块与传输配置，再经认证的数据面接收业务数据和签名包，加载对应的原生插件与 QML 页面。目标不是把所有设备功能写进一个庞大的主界面，而是让**连接、会话、模块业务与交互各司其职**。

> **当前状态**：smart-planter **3.0.1** / xiaotian **2.1.3** 已重签，只完成离线交叉构建、签名/验签、主机测试与四模式固件编译，**未完成真机验收**。建议入口修复已进入这两个签名包；桥板 RC522 UID 匿名化与 BLE 控制器关闭崩溃修复已进入对应代码。BLE-only、热点包、双模回退等需要真机的路径与 NFC 实机验收仍待最终统一进行。3.0.0 / 2.1.2 的历史记录不自动适用于当前版本。

## 当前功能与边界

| 方向 | 当前实现 | 阅读入口 |
| :--- | :--- | :--- |
| 原生触屏桌面 | Qt 6.5.3 / QML、应用入口、中英文文案、窗口内输入法、系统音量与媒体体验 | [UI 回归说明](docs/pi-ui-regression.md) |
| 模块接入与扩展 | 控制面与数据面分离、认证会话、签名包验证、`QLibrary` 加载 C ABI 插件、通用传输运行时 | [通用传输运行时](docs/design/generic-module-runtime.md) · [模块包模型](docs/module-package-model.md) |
| 模块传输 | 四种 `transport_mode`；双模只在链路故障时按优先级回退，每次切换重新认证 | [BLE / LAN 传输路线](docs/design/module-ble-transport.md) |
| 桥板与 NFC | 桥板 RC522 在板内计算 `uid_index`，原始 UID 不出桥板；宿主只接收索引并拒绝旧 raw UID 事件；密钥仅经认证 PBR1 会话下发、桥板只存 RAM | [UID 匿名化](docs/design/nfc-uid-anonymization.md) · [桥板说明](esp/bridge/S3_PiBridge_LinkIt_Host/README.md) |
| 基础触屏浏览器 | Qt WebEngine + Viper 核心能力，导航、标签、书签、历史、下载与权限提示 | [浏览器范围](docs/viper-browser-port.md) |
| 音乐 | 原生音乐服务、在线 API、本地播放、歌词与整曲缓存后的跳转 | [音乐实现](docs/native-music.md) |
| 本地视频与网络电视 | 本地视频使用 VLC；电视页面使用 GStreamer，含频道与线路选择 | [电视内核说明](docs/tv-hls-player-notes.md) |
| 文件与系统 | 文件操作、图片预览、受限 USB 存储访问、系统音量与播报降音 | [运行时设计](docs/native-runtime-modules.md) |
| 环境模块示例 | 智能盆栽 3.0.1 / 啸天 2.1.3 两个参考实现；**没有土壤传感器或浇水执行器** | [智能盆栽](modules/smart-planter/README.md) · [啸天](modules/xiaotian/esp/README.md) |
| 外壳与制作 | 桌面主机、圆台外壳、花盆底座和一体化支架的可打印模型 | [CAD 总览](hardware/enclosure/README.md) |

当前版本边界：

- 智能盆栽 3.0.1 与啸天 2.1.3 是为建议入口修复重新签名的包，只完成了离线验证；3.0.0 的实机记录在 [VALIDATION.md](modules/smart-planter/VALIDATION.md)，2.1.2 的构建记录在 [RESULTS.md](modules/xiaotian/esp/verification/RESULTS.md)，都是历史，不代表当前版本已通过。
- 桥板 RC522 匿名化与 BLE 控制器关闭崩溃修复已有源码与测试/构建证据；新桥板固件尚未烧录真机，BLE-only、热点包、双模回退与 NFC 实物路径仍需统一验收。
- 模块只走标准签名包链路：固件内嵌签名包，Pi 通过 `package_get` 下载并验签后再加载插件与 QML；不提供设备直连或生产环境宿主预装包路径，也不读取旧 `business_adapter` / `https_port` 字段。唯一口径见 [模块包与安装模型](docs/module-package-model.md)。
- 内置共享库 `terminal_system`、`terminal_music`、`terminal_ui` 随主程序启动并同版发布；外接模块通过稳定 C ABI 与 `QLibrary` 加载。两者不是同一种生命周期。

## 架构

- **控制面**：LinkIt / PBR1 负责设备识别、PBR1 认证与模块控制。模块通过 `0x03` 配置帧上报 `module-transport-v1`；配置帧周期 1000 ms、发送后间隔 80 ms、上限 768 B，不承载业务载荷。桥板是通用链路层，不认识具体产品；模块只需要自报身份与合法配置。
- **数据面**：`module_data_service` 按模块声明的 `transport_mode` 启动 LAN（TLS 1.2+）或 BLE（NimBLE SMP + `0xB1` 挑战应答），同一时刻只允许一条业务会话。单条业务 payload ≤512 B；BLE 按 20 B 分片/重组；插件包走 `data` 或 `hotspot_lan` 通道。
- **通用传输运行时**：`esp/shared/module_transport_runtime` 统一 LinkIt 安装与轮询、配置帧重建、每设备 TLS 身份、数据面启动、BLE-only 配对入口、WiFi 适配、mDNS/热点包 HTTP 恢复与内嵌签名包读取。花盆（0x50）与啸天（0x51）只保留业务回调、产品命令和配网策略；组件本身不含产品名或产品分支。
- **宿主侧**：`TransportPolicy` / `ConnectionManager` 按四种模式选择 lane，双模仅对链路故障回退，单次 attach 或手动重试最多切换 3 次、每次重新认证；安全/身份/挑战响应/密钥缺失失败不回退。串口、TCP 或 GATT 打开不等于会话就绪，`session_ready` 仍需认证与数据面全部通过。

![通用传输运行时与数据面机制示意：四轨转车台、唯一业务会话、认证信号与 0x03 控制台](docs/assets/transport-runtime.svg)

> 概念机制示意，不连接真实设备，也不是实机验收记录。四条轨道对应四种 `transport_mode`；转车台是共享的 `module_transport_runtime`；小车是同一时刻唯一的已认证业务会话；控制台的 `0x03` 纸带、信号机与 32 齿密钥分别表示控制面配置帧、认证门与 BLE 会话密钥。交互页见 [通用传输运行时与数据面机制图](docs/showcase/transport-runtime.html)。

设计细节见 [通用传输运行时](docs/design/generic-module-runtime.md)、[BLE / LAN 传输路线](docs/design/module-ble-transport.md)、[运行时设计](docs/native-runtime-modules.md) 与 [架构与实现状态](docs/architecture/README.md)。

## 四种传输模式

模块在 LinkIt 握手后的 `module-transport-v1` 配置帧中上报 `transport_mode` 与 `package_transport`：

| `transport_mode` | 固件 / 业务面 | 包通道 | 回退规则 | 当前验收 |
| :--- | :--- | :--- | :--- | :--- |
| `fixed_hotspot_lan` | 仅 LAN 业务服务（TLS + mDNS）；`CONFIG_BT_ENABLED=n`，镜像不含 NimBLE | `data` | 固定通道，不做 lane 回退；链路故障重试或 `data_lost` | 四模式固件已编译；真机待验 |
| `fixed_ble` | BLE GATT + 挑战应答；WiFi 用于 LAN 配对入口与热点插件包 | 默认 `hotspot_lan`（Kconfig 可改） | 固定通道，不做 lane 回退 | 四模式固件已编译；BLE-only / 热点包真机待验 |
| `dual_ble_first` | LAN + BLE，宿主优先 BLE | `data` | 仅链路故障按优先级回退；每次切换重新认证；单次 attach/重试最多 3 次 | 四模式固件已编译；双模回退真机待验 |
| `dual_lan_first` | LAN + BLE，宿主优先 LAN | `data` | 同上 | 四模式固件已编译；双模回退真机待验 |

- BLE 会话密钥为 32 字节，只经 LAN TLS 下发（双模经已认证 LAN 会话，BLE-only 经临时 LAN 配对入口），不通过 BLE 传输，也不写日志；模块在 NVS 命名空间 `orpi_ble`、键 `session_key` 保存该密钥。
- 双模切换上限按单次 attach 或手动重试计数，成功连接不重置；只有新的 attach 或用户手动“重试”才重置。
- 当前 3.0.1 / 2.1.3 的验证范围仅到离线构建、签名/验签、主机测试与四模式固件编译。**没有把 BLE-only、热点包或双模回退写成实机通过**；这些路径需要真机完成最终统一验收。

## NFC 与 RC522

桥板 `S3_PiBridge_LinkIt_Host` 的 RC522 读卡路径已完成匿名化：原始 UID 不出桥板，桥板用 `uid_index.key` 在自身 RAM 中计算 `HMAC-SHA256(key, "p0-rfid-index-v1" || u8(uid_len) || rawUid)`，只把 32 字节索引的 64 位小写 hex 发进 `rfid_card` 事件。宿主只接收 `uid_index`；出现旧 `uid` / `uid_len` 时整条拒绝，即使同时带合法索引也不兼容。`rfid_status` 周期遥测只带读头在线、版本、密钥是否就绪与计数，不带 UID 或索引。

密钥在 PBR1 认证完成后由宿主经 AEAD 命令下发，桥板只写 RAM；认证会话结束、收到清除命令、空闲 60 s 或重启时清零。`uid_index.key` 的备份/轮换语义不变：轮换后旧索引失配，需要重新绑卡。已绑卡继续使用同一索引；映射表只存伪名索引。

状态：桥板 C 测试、宿主协议/流程测试与 ESP-IDF 固件编译已通过；**未烧录真机**。双卡/持卡/移卡、RC522 掉线重连、桥板断电后重新下发密钥以及旧 raw UID 事件被拒的实机回归仍属验收项。细节与已知边界见 [UID 匿名化设计](docs/design/nfc-uid-anonymization.md) 与 [桥板说明](esp/bridge/S3_PiBridge_LinkIt_Host/README.md)。

## 模块开发

从 [module-devkit](module-devkit/README.md) 开始。当前真实参考实现是 [智能盆栽](modules/smart-planter/README.md) 与 [啸天](modules/xiaotian/esp/README.md)。SDK 交叉包较大，放在 GitHub Release `sdk-v1`；需要时运行 `./tools/fetch_artifacts.sh` 并按 [manifest](tools/artifacts.manifest) 校验。

**没有 Pi 实机也能完成离线开发流程**，由 `quickstart` 串联：

```text
init → （写代码）→ validate / schema → test → build 宿主 .so
     → package-sign → verify → mock → firmware
```

```sh
python3 module-devkit/module_devkit.py doctor
python3 module-devkit/module_devkit.py quickstart ./my-module \
  --module-id 200 --name "我的模块" --transport LAN --non-interactive
```

| 步骤 | 离线产物与边界 |
| :--- | :--- |
| `init` | 生成带 ABI v3 插件、QML、manifest、测试、四模式固件与 `AGENTS.md` 的模块工程 |
| `validate` / `schema check` | 校验 manifest、`data_schema`、QML 入口与静态报表字段 |
| `test` | 离屏 CMake 构建 + ctest，验证 ABI、字段与业务逻辑 |
| `build` | 宿主插件 `.so`；默认 native 只用于离线验证，生产 Pi 需 `--arch aarch64` |
| `package-sign` | 用 `.devkit/keys/` 的本地开发密钥生成 Ed25519 签名包 |
| `verify` | 完全离线验签、摘要/大小、zstd 解包逐文件摘要、manifest/data_schema 与 ELF 架构 |
| `mock` | 本机回环联调；LAN 覆盖真实 TLS 握手、指纹固定与 `session_open`/`package_get`/`data` 闭环 |
| `firmware` | 生成开发 sdkconfig 与嵌入包、按 `LAN`/`BLE`/`DUAL_BLE_FIRST`/`DUAL_LAN_FIRST` 构建固件，不烧录 |

必须分清的三条边界：

- **离线开发 ≠ 真机验收**。mock 的 LAN 路径覆盖完整 TLS 闭环；BLE/双模本地 mock 只到构建、签名、包验证与 `module-transport-v1` 协议帧层（双模另跑 LAN lane）。真实 BlueZ/GATT、NimBLE SMP、`0xB1` 挑战应答、BLE-only 热点包与双模回退必须真机确认。
- **本地开发密钥 ≠ 生产信任**。`.devkit/keys/`、dev token 与开发 sdkconfig 都只在本机生成且已 gitignore；开发包不能直接安装到生产 Pi，除非生产 Pi 显式信任开发公钥。生产交付必须用发布私钥重新签名。`quickstart` 默认 `--arch native` 生成的 x86_64 包也不适用于生产 Pi。
- **模板与模块页的建议入口行为**：打开建议入口只展示已有内容或加载历史，只有显式点击“提建议/生成建议”才请求；模板与两个模块当前都保持这一行为。QML 位于已签名包内，改 QML 后要重新 `package-sign` / `verify` 并升包版本，不能只改源码。

不需要经过 `quickstart` 也可以单独调用同名子命令（`init`、`validate`、`schema check`、`test`、`build`、`package-sign`、`verify`、`mock`、`firmware`）；参数、mock 边界与四模式固件说明见 [SDK README](module-devkit/README.md)、[AI 开发指南](module-devkit/docs/AI-CODING-GUIDE.md) 与 [物理 Pi 验收清单](module-devkit/docs/PHYSICAL-PI-TEST.md)。

## 文档总索引

所有文档导航以 [docs/README.md](docs/README.md) 为准；标有「历史」「已废弃」的资料只用于追溯。常用入口：

| 想找什么 | 从哪里开始 |
| :--- | :--- |
| 文档导航、阅读约定与完整索引 | [项目文档总索引](docs/README.md) |
| 代码结构与入口 | [源码地图](docs/project-code-map.md) |
| 架构与端侧实现状态 | [架构与实现状态](docs/architecture/README.md) · [通用传输运行时](docs/design/generic-module-runtime.md) · [BLE / LAN 传输路线](docs/design/module-ble-transport.md) |
| 模块开发、签名与验收 | [模块 SDK](module-devkit/README.md) · [AI 开发指南](module-devkit/docs/AI-CODING-GUIDE.md) · [ESP 工具链](module-devkit/docs/ESP-TOOLCHAIN.md) · [SDK 维护说明](module-devkit/docs/MAINTENANCE.md) |
| 部署、打包与已知问题 | [部署与验收](docs/DEPLOY.md) · [DEB 打包](docs/deb-packaging.md) · [已知问题](docs/known-issues.md) |
| 界面、设置与视觉规范 | [UI 回归](docs/pi-ui-regression.md) · [设置设计系统](docs/design/settings-design-system.md) · [蓝牙设置页](docs/design/bluetooth-settings.md) |
| 展示资源与第三方合规 | [展示资源说明](docs/showcase/README.md) · [第三方说明](docs/THIRD-PARTY-CREDITS.md) |
| 项目资料与路线图 | [项目资料](docs/project/README.md) · [路线图](docs/project/ROADMAP.md) |
| 给 AI / 维护者的入口表与硬约束 | [AGENTS.md](AGENTS.md) |

## 维护技能

仓库在 `skills/` 下维护四个通用 Agent Skill，各自带一个项目适配文件；通用方法不依赖项目名，项目适配文件优先链接仓库文档，不写本机路径、主机、账号或真实设备标识。

| 技能 | 何时使用 | 本项目适配文件 |
| :--- | :--- | :--- |
| [debian-packaging](skills/debian-packaging/SKILL.md) | 构建、拆包、检查、安装、升级、卸载 Debian 包；排查 RUNPATH、systemd、lintian | [project-pi-terminal.md](skills/debian-packaging/references/project-pi-terminal.md) |
| [embedded-device-debugging](skills/embedded-device-debugging/SKILL.md) | 授权后诊断、构建、烧录、部署、验证实体设备与固件/模块 | [project-pi-terminal.md](skills/embedded-device-debugging/references/project-pi-terminal.md) |
| [qml-settings-ui](skills/qml-settings-ui/SKILL.md) | 新增/修改设置项、控件、图标与宿主接线，并做 UI 回归 | [project-pi-terminal.md](skills/qml-settings-ui/references/project-pi-terminal.md) |
| [acceptance-toolchain](skills/acceptance-toolchain/SKILL.md) | 运行、排查或维护 plan → preflight → apply 验收工具链 | [project-orpi.md](skills/acceptance-toolchain/references/project-orpi.md) |

安装到支持 Agent Skills 的客户端前，先复制到该客户端读取的技能根目录：

```sh
./skills/install-skill.sh <skill-name> --target <agent-skills-dir>
```

技能索引、安装校验与边界见 [skills/README.md](skills/README.md)。**Anatomy 是 README 插图的生成工具，不是仓库维护技能**；它不在 `skills/` 中，也不需要安装到客户端才能查看展示图，来源与许可见 [素材与第三方说明](#素材与第三方说明)。

## 硬件与展示

外壳包含 Blender、FreeCAD、STEP、STL、3MF 与打印/装配资料；不同格式可能对应不同设计阶段，请以 [CAD 总览](hardware/enclosure/README.md) 和各目录文件说明为准。

![真实 STL 生成的主机外壳分离展示封面](docs/assets/terminal-hero.svg)

![仓库真实 STL 模型：桌面主机、圆台外壳、花盆底座和一体化支架](docs/assets/enclosure-gallery.png)

展示与交互页面在仓库内用本地静态服务预览：

```sh
python3 -m http.server 8000 --bind 127.0.0.1
# http://127.0.0.1:8000/docs/showcase/connection.html    连接状态工作台
# http://127.0.0.1:8000/docs/showcase/transport-runtime.html  通用传输运行时与数据面机制图
# http://127.0.0.1:8000/docs/showcase/                   真实外壳 STL 浏览器
```

连接工作台是源码语义演示（不连接真实设备）；传输运行时机制图也是概念示意，按钮只移动本地 SVG，不代表真实认证、配对或真机状态。GitHub README 不运行 JavaScript 或 WebGL，因此 README 使用静态 SVG/PNG；HTML 链接是源文件入口，不是已部署站点。展示素材的来源、生成方式、Anatomy 署名与许可见 [展示资源说明](docs/showcase/README.md)。外壳真实模型图由项目 STL 渲染，和概念连接/传输图分开标明。

## 构建与验收

主机侧基线是 **C++17、CMake 3.21+、Qt 6.5.3**（目标机与开发机同版本；6.4.x 已不支持）。构建目录、交叉工具链与部署流程以仓库脚本和 [部署与验收](docs/DEPLOY.md) 为准；不要把 x86_64 产物复制到 Pi，也不要只更新主程序而遗漏三个同版内置库。

```sh
./build_scripts/check_deps.sh
bash build_scripts/build_terminal.sh
bash build_scripts/run_terminal.sh

bash build_scripts/test_terminal.sh
# 部署到目标机后至少运行：
./build_scripts/verify_install.sh
```

- 改 QML 后按 [UI 回归](docs/pi-ui-regression.md) 跑对应检查；空库启动应进入首次设置向导。提交前清理本机测试账户与 profile 残留。
- 模块与 SDK 的离线测试见 [module-devkit/README.md](module-devkit/README.md)；文档索引测试可运行 `python3 -m unittest tools/tests/test_modules_index.py`，验收工具链测试见 [skills/README.md](skills/README.md)。
- 构建通过、离屏测试、历史截图和真实设备验收是不同层次的证据。需要上机的改动必须真的部署并运行验收脚本；任何 `[FAIL]` 都要如实报告。没有目标机或权限时，说明只完成到哪一层，不用“编译通过”代替上机验收。
- 部署或升级前确认目标、授权与回滚方式；不要擅自刷写设备、重启服务或切换版本。细节见 [部署与验收](docs/DEPLOY.md)。

## 已知限制

- 当前模块包 **3.0.1 / 2.1.3 未完成真机验收**；BLE-only、热点包 HTTP、双模回退、BLE 控制器关闭崩溃修复后的真机回归与 NFC 匿名化实机路径仍需统一验收。3.0.0 / 2.1.2 的历史记录不自动适用。
- 智能盆栽没有土壤传感器或浇水执行器；页面与固件能展示真实温湿度/气压/照度/电量等已接入数据。没有运行满 24 小时或 7 天的真实历史；日/周聚合与文件重读由隔离测试验证。
- 模块交付只走内嵌签名包与 `package_get` 验签链路；不兼容没有内嵌签名包的老模块固件，不恢复设备直连、旧 `business_adapter` / `https_port` 或生产 `profile.preinstalled` 路径。测试预装只用于演示与离线测试。
- 桥板 RC522 在串口异常退出时无法收到清除命令，密钥依赖 60 s 已认证帧空闲超时清零；期间密钥仍在桥板 RAM。界面中的 `rfidStatus` 是最近一次遥测快照，桥板断开时清空，需要结合 `bridgeConnected` 解读。
- WebEngine、VLC、GStreamer、BlueZ/配对助手、语音和桌宠等能力依赖目标环境与随包资源；已知问题、修复状态与复现方式以 [已知问题](docs/known-issues.md) 为准，不用历史报告推断当前设备状态。

## 历史资料

以下资料只用于追溯，不代表当前实现或验收结论：

- [主机↔模块连接（历史版）](docs/architecture/connection.md) 与 8 张旧技术图解；清理前的连接说明。
- [端边云架构草案（历史版）](docs/architecture/架构草案.md)。
- [完整技术规格（Word）](docs/RaspberryPi_ESP32_Modular_Terminal_Technical_Spec.docx) 与 [技术咨询报告（Word）](docs/TECHNICAL-ADVISORY-REPORT.docx)。
- [旧 HyperVisor 架构图](docs/assets/hypervisor-architecture-2026-11-10.png)。
- [2026-11-21 SDK 更新说明（已废弃）](module-devkit/docs/UPDATE-2026-11-21.md)。
- [智能盆栽 3.0.0 实机验收记录](modules/smart-planter/VALIDATION.md) 与 [啸天 2.1.2 构建记录](modules/xiaotian/esp/verification/RESULTS.md)。

更多历史与归档入口见 [项目文档总索引](docs/README.md)。旧版连接说明中的 8 张技术图在 `docs/figures/`，仅作历史参考。

## 素材与第三方说明

- 连接工作台与通用传输运行时机制图的 SVG 几何使用 [Anatomy](https://github.com/wheresryan22/anatomy) iso-kit 在上游提交 `1482e8469b0a9e0d8cc18ea2740a01423d29ae80` 生成（MIT，© 2026 Ryan）。完整 MIT 许可证保留在两份 SVG 的 XML 注释中；静态 SVG 自带样式与几何，没有远程依赖或 CDN。仓库不包含 Anatomy 的源码或技能本体，`skills/` 中也不包含 Anatomy；运行页面不需要安装它。来源与使用边界见 [展示资源说明](docs/showcase/README.md)，完整第三方清单见 [第三方说明](docs/THIRD-PARTY-CREDITS.md)。
- Viper-Browser、YesPlayMusic、字体与图标分别保留自己的授权与来源说明。YesPlayMusic 是参考代码，不是终端的 Electron 播放运行路径。
- [频道源说明](resources/tv/SOURCE.md) 说明了第三方直播流的来源、网络与使用限制，不代表官方授权分发。
- 当前仓库根目录未提供统一的主项目 LICENSE；不要从第三方目录的许可证推导出主项目代码、CAD 或角色素材可自由商用。使用或再分发前，请核对相应授权并向维护者确认。完整清单见 [第三方说明](docs/THIRD-PARTY-CREDITS.md)。
