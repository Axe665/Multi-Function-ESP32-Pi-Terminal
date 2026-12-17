# 项目文档总索引

仓库文档的导航入口。日常开发从「开始使用」进入；改模块、传输、安全、UI 时先读对应设计/契约文档，再以代码和最新验证记录为准。

- 仓库首页：[README.md](../README.md)
- 工程硬约束：[AGENTS.md](../AGENTS.md)
- 模块身份唯一表：[MODULES.md](../MODULES.md)

> **阅读约定**：标有「历史」「已废弃」的资料只用于追溯，不代表当前实现；设计/规范说明约定，是否落地以代码和验证记录为准。历史验证带当时的版本与日期，不自动适用于后续版本（例如 `smart-planter` 3.0.0、`xiaotian` 2.1.2 的记录不构成 3.0.1、2.1.3 的验证结论）。

## 目录

- [开始使用](#开始使用)
- [架构与运行时](#架构与运行时)
- [模块开发](#模块开发)
- [传输与安全](#传输与安全)
- [NFC](#nfc)
- [网络与部署](#网络与部署)
- [设置与 UI](#设置与-ui)
- [性能与渲染](#性能与渲染)
- [应用](#应用)
- [硬件与展示](#硬件与展示)
- [项目资料与历史](#项目资料与历史)

## 开始使用

| 文档 | 说明 |
| --- | --- |
| [项目首页](../README.md) | 项目定位、最小上手路径、架构图与主要入口。 |
| [AGENTS.md](../AGENTS.md) | AI 与开发者接手机器的硬约束、构建/部署/模块边界和安全规则。 |
| [项目总览](project/PROJECT-OVERVIEW.md) | 项目是什么、技术栈、目录、功能与当前进度；面向组员的资料入口。 |
| [模块索引](../MODULES.md) | 模块命名、ID、形态与目录的唯一权威表。 |
| [源码地图](project-code-map.md) | 自动生成的代码/脚本清单与 QML 到原生代码的关系。 |
| [维护技能](../skills/README.md) | 四个通用 Agent Skill 的索引与安装方式。 |
| [构建脚本](../build_scripts/) | 依赖检查、构建、测试、部署、验收与打包的唯一脚本入口。 |
| [交叉工具链](../toolchain/README.md) | Qt 6.5.3 aarch64 交叉 SDK 与构建说明。 |

## 架构与运行时

| 文档 | 说明 |
| --- | --- |
| [架构与实现状态](architecture/README.md) | v2.3 需求基线与端侧实现状态（带代码证据）、有意偏差、真实缺口及变更记录。 |
| [端边云技术方案 v2.3](architecture/端边云技术方案-v2.3.docx) | 需求侧基线（Word）；配套[架构图 PNG](architecture/端边云架构图-v2.3.png) / [可交互 HTML](architecture/端边云架构图-v2.3.html)。 |
| [通用 ESP 模块传输运行时](design/generic-module-runtime.md) | `module_transport_runtime` 的职责边界、接口、四种传输模式、WiFi 适配与花盆/啸天迁移。 |
| [主程序与内置动态库](native-runtime-modules.md) | 主程序、`libterminal_*` 内置库与外接模块的生命周期边界、构建和安装。 |
| [过时模块路径](legacy-module-paths.md) | 按要求保留但不再作为新模块依赖的旧组件；列出已移除的设备直连路径。 |

## 模块开发

| 文档 | 说明 |
| --- | --- |
| [模块开发者工具包](../module-devkit/README.md) | SDK 能力边界、无 Pi 的 `quickstart` 全流程、四模式固件、签名与验签、宿主能力清单。 |
| [AI 模块开发引导](../module-devkit/docs/AI-CODING-GUIDE.md) | 写给 AI coding 工具的操作契约、宿主 v3 能力与容易踩的坑。 |
| [ESP 固件工具链](../module-devkit/docs/ESP-TOOLCHAIN.md) | ESP-IDF 5.5.x/5.5.4 的安装、四模式构建、烧录、调试与常见错误。 |
| [SDK 维护说明](../module-devkit/docs/MAINTENANCE.md) | `esp/` 正式源码与 `module-devkit/sdk/` 导出副本的同步规则和组件归属。 |
| [物理 Pi 终端验收记录](../module-devkit/docs/PHYSICAL-PI-TEST.md) | 发布前与现场逐项验收清单；含 2026-10-19 早期 SDK 基线实测记录（历史）。 |
| [智能盆栽说明](../modules/smart-planter/README.md) | 模块 80 的功能、电源保护、构建配包与回归入口。 |
| [智能盆栽验证记录](../modules/smart-planter/VALIDATION.md) | 3.0.0 实机验收记录与「不可混同为通过」边界；当前版本说明见文件头。 |
| [智能盆栽固件说明](../modules/smart-planter/esp/README.md) | 固件身份、四模式、应用分区 `0x300000`、构建与文件说明。 |
| [LCD 设计说明](../modules/smart-planter/esp/components/ui_env/LCD-DESIGN.md) | 240×240 简体中文 LCD 布局、配色与 RGB565 传输约定。 |
| [字体资源说明](../modules/smart-planter/esp/components/ui_env/fonts/README.md) | Noto Sans CJK SC / Roboto 子集、来源许可与重新生成步骤。 |
| [智能盆栽 3.0.0 签名包说明](../modules/smart-planter/artifacts/smart-planter-3.0.0/README.md) | 3.0.0 历史制品、适配范围和私有 provision 警告。 |
| [智能盆栽制品目录](../modules/smart-planter/artifacts/) | 当前 3.0.1 与历史 3.0.0 的签名包、`validation.json`；3.0.1 仅离线验证。 |
| [啸天红外护栏固件说明](../modules/xiaotian/esp/README.md) | 模块 81 的标准链路、四模式、构建烧录、串口命令与现场验收边界。 |
| [啸天硬件接线与运行语义移交](../modules/xiaotian/esp/UPSTREAM-HANDOVER.md) | 仍有效的焊线、pogo 身份、运行语义与现场验收要点。 |
| [啸天固件构建验证](../modules/xiaotian/esp/verification/RESULTS.md) | 2026-12-16 基于 2.1.2 内嵌包的四模式编译记录（历史）；真机待验。 |
| [啸天 SDK 来源](../modules/xiaotian/esp/components/PROVENANCE.md) | 自带组件的上游来源、局部变更与许可证边界。 |
| [床边守护说明](../modules/bed-sensor/README.md) | 模块 84 的传感器/标定/数据格式、构建与已验证范围（旧 BLE 演示）。 |
| [血压读数说明](../modules/blood-pressure/README.md) | 模块 83 的主机侧录入、能力与边界。 |
| [盆栽演示模块说明](../modules/planter-fake/README.md) | 仅 x86_64 的桌面演示模块与假数据生成方式。 |

## 传输与安全

| 文档 | 说明 |
| --- | --- |
| [模块 BLE / LAN 传输路线](design/module-ble-transport.md) | 四种 `transport_mode`、宿主回退规则、`module-transport-v1` 字段、BLE 数据面与访问门控契约。 |
| [模块包与安装模型](module-package-model.md) | 标准签名包、验签、worker 安装的唯一口径；列出不支持的路径与测试预装边界。 |
| [蓝牙连接设置页与 BlueZ 后端](design/bluetooth-settings.md) | 蓝牙设置页、配对助手、D-Bus policy、profile 边界与验证入口。 |
| [pbr-secure-v1 协议规范](pbr-secure-v1/pbr-secure-v1.md) | PBR 控制面协议（修订 2/3）：算法、握手、密钥派生、AEAD、序号、重连与 NFC 章节。 |
| [bridge_id 持久化与绑定](pbr-secure-v1/BRIDGE-ID.md) | 桥板身份持久化、绑定、升级影响与验证步骤。 |
| [安全状态界面接点](pbr-secure-v1/SECURITY-STATUS-UI.md) | 安全状态页的接口/字段、语义约定、审计结果与明确不做的部分。 |
| [PBR 验收测试规格](pbr-secure-v1/T-07-ACCEPTANCE-TESTS.md) | T-07 用例表、覆盖矩阵与 2026-11-10 实现状态复核（未覆盖项不得当作通过）。 |
| [PBR 第二轮审查记录](pbr-secure-v1/F-REVIEW-2.md) | **历史审查与任务书**：PR 复核、已修问题、证据与 D 的任务边界，保留用于协议追溯。 |

## NFC

| 文档 | 说明 |
| --- | --- |
| [桥板 RC522 UID 匿名化设计](design/nfc-uid-anonymization.md) | 原始 UID 不出桥板的实现、索引算法、密钥下发/会话生命周期、事件校验与已知边界。 |
| [桥板固件说明](../esp/bridge/S3_PiBridge_LinkIt_Host/README.md) | 桥板 PBR1、LinkIt 透传、RC522 接线、`rfid_card`/`rfid_status`、构建与实机检查；含历史验证状态。 |

## 网络与部署

| 文档 | 说明 |
| --- | --- |
| [部署引导](DEPLOY.md) | 从依赖、编译、deb/手动安装到 `/opt` 沙箱、网络策略、验收、清理和卸载。 |
| [DEB 打包](deb-packaging.md) | 两个 deb 的安装布局、构建环境、依赖声明、校验与升级边界。 |
| [联网权限](networking.md) | 默认拒绝、分功能权限、root 策略、出站代理、nftables 与浏览器逐请求拦截。 |
| [已知问题与修复记录](known-issues.md) | 已修/未修问题、症状、根因与验证命令；标日期的条目包含验证环境。 |

## 设置与 UI

| 文档 | 说明 |
| --- | --- |
| [设置界面设计系统](design/settings-design-system.md) | 16 个分类、三套导航、字阶/尺寸/颜色/图标与组件规范，以及蓝牙页接入记录。 |
| [Material Design 3 参考](design/material-design-3-reference.md) | 本项目落地版的形状、排版、颜色、高度、动效与组件几何。 |
| [Pi UI 修复与截图回归](pi-ui-regression.md) | 无人值守截图回归脚本、审计规则、限制与 Qt 6.4 历史差异。 |

## 性能与渲染

| 文档 | 说明 |
| --- | --- |
| [性能与优化总纲](performance.md) | Pi 3B 目标、AArch64/LTO/PGO、启动/登录/存储优化、测量方法与限制。 |
| [模糊预缓存与实机验证](blur-performance.md) | 双槽背景模糊缓存、失效与画质、可重复测试和 2026-10-18 实机结果。 |

## 应用

| 文档 | 说明 |
| --- | --- |
| [原生音乐播放器](native-music.md) | 音乐 API 服务、界面约束、系统音量与播报优先。 |
| [音乐播放调度](music-playback-design.md) | 当前播放路径与兼容代码的边界。 |
| [VLC 视频后端与浏览器摇杆](vlc-joystick.md) | VLC 验收范围、构建测试、摇杆约定与平台验证状态。 |
| [网络电视播放内核](tv-hls-player-notes.md) | GStreamer HLS 实现、帧节奏、线路切换、失效源清理与 UI 改版。 |
| [Viper 浏览器集成](viper-browser-port.md) | 浏览器内核集成范围与验证方式。 |
| [语音播报](voice-tts.md) | flite 前端、声库数据、引擎选择、行为契约与已知限制。 |
| [天气](weather.md) | 数据源、字段映射、单位、布局、持久化、隐私与测试。 |
| [时间](time-tools.md) | 时钟/世界时钟/计时器/秒表/闹钟的布局、引擎、铃声、校时与验证。 |
| [桌宠实现说明](arkpets-local.md) | 桌宠角色、下载与转换、渲染质量、测试入口与授权。 |
| [桌宠入口](../README-Arkpets.md) | 桌宠彩蛋的简要入口。 |

## 硬件与展示

| 文档 | 说明 |
| --- | --- |
| [外壳 CAD 文件说明](enclosure-cad-merge.md) | 主机/圆台/花盆/支架各目录的模型格式、打印布局、脚本与测试报告。 |
| [CAD 总览](../hardware/enclosure/README.md) | 外壳、支架、花盆底座与装配资料的统一入口。 |
| [展示资源说明](showcase/README.md) | README 展示图的来源、生成方式、Anatomy 署名与授权。 |
| [连接工作台](showcase/connection.html) | 源码语义演示（不连接真实设备）。 |
| [通用传输运行时与数据面机制图](showcase/transport-runtime.html) | 四模式、通用运行时与数据面的机制演示（不连接真实设备）。 |
| [外壳 STL 浏览器](showcase/index.html) | 仓库真实 STL 模型的本地浏览页。 |

## 项目资料与历史

| 文档 | 说明 |
| --- | --- |
| [项目资料索引](project/README.md) | 当前版资料、产品选题/采购资料（2026-10）与旧架构说明的分组入口。 |
| [项目路线图](project/ROADMAP.md) | 已完成/进行中/未做/暂不计划的状态，以及等待产品确认的条目。 |
| [产品选题 40 项](project/PRODUCT-MODULE-COMPOSITE-CASES.md) | 2026-10 的选题线索、来源核验与查重边界（不是当前产品计划）。 |
| [元件购买清单](project/PARTS-LIST.md) | 2026-10 的小批量估算清单（采购前需重新核价）。 |
| [第三方清单与致谢依据](THIRD-PARTY-CREDITS.md) | 平台、库、数据、字体、外部服务与再分发缺口。 |
| [主机与模块连接（历史版）](architecture/connection.md) | 清理前的连接说明与 8 张技术图解（历史，不代表当前实现）。 |
| [端边云架构草案（历史版）](architecture/架构草案.md) | 早期草案笔记（历史）。 |
| [2026-11-21 SDK 更新说明](../module-devkit/docs/UPDATE-2026-11-21.md) | **已废弃的历史更新记录**；其中的设备直连字段与旧组合说明已从生产实现和桥板移除。 |
| [完整技术规格（Word）](RaspberryPi_ESP32_Modular_Terminal_Technical_Spec.docx) | 旧版完整技术说明，供追溯。 |
| [技术咨询报告（Word）](TECHNICAL-ADVISORY-REPORT.docx) | 历史技术建议报告，供追溯。 |

> 本索引只覆盖文档入口；`docs/project/` 下的 Word/PDF、`docs/architecture/` 下的 v2.3 图文件与 `docs/assets/`、`docs/figures/` 素材由各自说明或引用处维护。

> 维护约定：新增、移动或删除文档时同步本索引与对应的下级 README 导航；历史资料保留原文并加「历史」「已废弃」状态说明，必要时移入归档并从所有入口修正链接；历史验证只按当时版本叙述，不改成当前结论。
