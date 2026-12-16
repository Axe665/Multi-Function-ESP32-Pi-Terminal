# 项目总览（给组员做资料用）

> 更新：2026-12-16。
> 本文讲“项目是什么、怎么组成、当前做到哪一步”。工程接手约束看 [AGENTS.md](../../AGENTS.md)，项目资料索引看 [README.md](README.md)，实现状态看 [架构与实现状态](../architecture/README.md) 与代码。旧项目总览中已经过期的设备失联状态、旧测试数和本机地址已删除。

## 一、这是什么

**Multi-Function ESP32 · Pi Terminal** 是一个把「原生触屏应用 + 外接硬件模块 + 3D 打印结构」连起来的模块化终端。主机是一块 1024×600 触摸屏，模块通过 ESP32 桥板和 pogo 触点接入；端侧带本地 AI 建议，并可接边、云做聚合分析。

当前包含三条产品线：

1. **原生应用**：浏览器、音乐、视频、电视、文件、计算器、便签、画图、天气、时间、设置、用户与桌宠。
2. **可插模块**：智能盆栽环境看板（module 80）、啸天红外护栏（module 81）、血压读数（module 83）、床边守护（module 84）等，一个模块一个签名包。
3. **端-边-云**：端侧 HyperVisor 做假名聚合与建议，边做异常检测和趋势，云做报表与跨边对比；本仓库包含端侧实现、契约、文档和验收工具链，边/云实现见各自仓库。

项目仍在开发与实机验证中。代码、离屏测试、历史截图和真机验收是不同层次，不能互相替代。

## 二、目标设备与技术栈

| 项 | 当前值 |
|---|---|
| 主机 | Raspberry Pi 3 Model B（aarch64），1024×600 触摸屏；当前实机验证基线，其他 arm64 机型未逐项验证 |
| 开发机 | x86_64 Linux（Ubuntu 24.04 / Debian 12 已验证） |
| 宿主框架 | C++17 / Qt 6.5.3 / QML，QtWebEngine |
| 控制桥 | ESP32-S3，ESP-IDF 5.5.4，LinkIt 模块通道 + PBR1 控制面 |
| 模块固件 | ESP32-S3 / ESP32-C3，模块 SDK API v3 |
| 媒体 | 本地视频用 VLC；网络电视用 GStreamer；音乐用 Qt Multimedia + Node 音乐 API |
| 语音 | flite + 中文音节拼接，系统 TTS 播报 |
| 本地 AI | 规则 + shared student INT8 判断 + 270M 文案模型；`trend-mlp.onnx` 尚未交付 |
| 安全 | SQLCipher 用户库、polkit、systemd 沙箱、nftables 出网策略 |
| 显示基线 | 1024×600；触控热区按项目规则保证 |

## 三、仓库结构

| 目录 | 内容 |
|---|---|
| `pi_terminal/` | 宿主程序：C++ 源码、QML、资源、测试、打包与内置共享库 |
| `modules/` | 模块源码：`<名>/{qml,src,esp,tests}` |
| `module-devkit/` | 模块 SDK、模板、校验工具与导出组件；示例模块已并入 `modules/` |
| `esp/` | ESP32 固件工程：控制桥与模块共享组件（模块固件在 `modules/<名>/esp/`） |
| `hardware/` | 外壳、支架、STL/STEP/3MF、打印与装配资料 |
| `docs/` | 架构、设计、协议、功能实现说明、已知问题、验证资料与项目资料 |
| `skills/` | 四个 Agent Skill：打包、设备维护、设置界面、验收工具链 |
| `projects/` | 独立的小型 UI/技术试验项目，不是模块包 |
| `resources/` | 运行期声库、字体、图标、提示音与模型 |
| `third_party/` | 第三方与内置依赖：VLC 适配层、GStreamer、SQLCipher、mbedTLS、LVGL 等 |
| `build_scripts/` | 依赖检查、构建、测试、部署、验收、打包与出 deb 的唯一入口 |
| `contracts/` | 端-边-云数据契约（如 `orpi.telemetry.v1`） |
| `training/` | 端侧模型的训练脚本与配置 |
| `tools/` | 配包、维护、数据生成和文档素材工具 |
| `debian/` | Debian 打包规则与安装后脚本 |
| `toolchain/` | Qt 6.5.3 aarch64 交叉 SDK 与构建说明（大产物按需获取） |

构建产物、`dist/sdk/`、交叉 SDK 分卷、语音/模型大文件、Flash 备份和私有配置不随仓库提交。SDK 分卷由 `tools/artifacts.manifest` 与 `tools/fetch_artifacts.sh` 按需获取。

## 四、端侧功能

### 原生应用

| 应用 | 说明 | 参考 |
|---|---|---|
| 浏览器 | QtWebEngine + Viper 核心能力；独立网络栈走本地代理 | [浏览器范围](../viper-browser-port.md) |
| 文件 | 文件浏览、图片预览、文本编辑、受限 USB 存储访问 | [运行时设计](../native-runtime-modules.md) |
| 音乐 | 原生音乐服务、在线 API、本地播放、歌词、整曲缓存后跳转 | [音乐实现](../native-music.md) · [音乐调度设计](../music-playback-design.md) |
| 视频 | 本地视频使用 VLC；浏览器网页视频可交给 VLC | [VLC 说明](../vlc-joystick.md) |
| 网络电视 | GStreamer HLS/直播线路与码率选择 | [电视说明](../tv-hls-player-notes.md) |
| 计算器 / 便签 / 画图 | 计算器历史、便签富文本、画图工具 | 源码与界面回归 |
| 天气 | 多数据源降级链；校时/刷新设置 | [天气说明](../weather.md) |
| 时间 | 时钟、世界时钟、计时器、秒表、闹钟、整点报时 | [时间说明](../time-tools.md) |
| 设置 | 16 个分类，含网络、蓝牙连接、显示、个性化、声音、时间、天气、浏览器、用户、智能建议、安全、数据、开发者、电池、设备与模块、关于本机 | [设置设计规范](../design/settings-design-system.md) |
| 用户与权限 | 多用户、PIN、恢复码、锁屏、访客、安全状态与数据管理 | 源码与 `login_lock_user_pages` 等测试 |
| 桌宠 | 彩蛋功能；角色、大小、画质与动作 | [桌宠入口](../../README-Arkpets.md) · [实现说明](../arkpets-local.md) |
| 性能与渲染 | 双槽背景模糊缓存、普通/节能渲染模式 | [性能总纲](../performance.md) · [模糊设计](../blur-performance.md) |

「连接管理」入口已下线，相关内容并入「设置 → 设备与模块」。

### 模块

| 目录 | 名称 | ID | 形态 | 传输 |
|---|---|---:|---|---|
| `smart-planter` | 智能盆栽 · 环境看板 | 80 | 完整双端（ESP + 主机 + QML） | 可构建 LAN/BLE/双模变体（示例默认 LAN） |
| `xiaotian` | 啸天红外护栏 | 81 | 完整双端 | 可构建 LAN/BLE/双模变体（示例默认 LAN） |
| `blood-pressure` | 血压读数 | 83 | 仅主机（无 ESP 固件） | LAN |
| `bed-sensor` | 床边守护 | 84 | 完整双端 | 旧 BLE 演示（未按当前契约改造） |

唯一权威的模块命名与身份表是 [MODULES.md](../../MODULES.md)。`planter-fake` 只是桌面演示，不接传感器。

当前仓库跟踪的签名包版本：`smart-planter` **3.0.1**、`xiaotian` **2.1.3**。验证记录中的 3.0.0、2.1.2 属于历史版本，不自动适用于当前包。

### 端侧系统能力

- 多用户与按用户加密存储；登录、锁屏、换人、访客、PIN/恢复码、设备绑定。
- 联网总开关、按功能权限、root 策略、代理与 nftables 兜底；详见 [联网与权限](../networking.md)。
- 模块包签名、验签、安装和 worker 沙箱隔离；详见 [模块包与安装模型](../module-package-model.md)。
- 建议链路：规则/判断 + 270M 文案模型，登录/重连/模块页就绪时加载历史，支持夜间多用户推理；细节见 [架构与实现状态](../architecture/README.md)。

## 五、主机与模块怎么连接

```mermaid
flowchart LR
    User[触屏] --> UI[Qt Quick 界面]
    UI --> Session[宿主：连接 / 会话 / 模块管理]
    Session <-->|PBR1 / LinkIt 控制面| Bridge[控制桥]
    Bridge <--> Module[ESP32-S3 模块]
    Session <-->|固定热点 LAN：TLS 1.2+ / TCP 4580| Module
    Session --> Verify[package_get / 验签 / 安装]
    Verify --> Worker[模块 worker 进程]
    Worker --> Plugin[模块 .so + QML 页面]
    Plugin --> UI
```

- **控制面**：Pi 经控制桥用 PBR1 / LinkIt 识别模块、交换连接与控制事件；不承载业务数据或插件包载荷。
- **数据面**：模块在 `module-transport-v1` 上报 `transport_mode`（`fixed_hotspot_lan`、`fixed_ble`、`dual_ble_first`、`dual_lan_first`）。LAN 走固定热点 / TLS 1.2+ / TCP 4580；BLE 按契约使用 NimBLE SMP 加密链路、`0xB1` 挑战-应答与经 LAN `ble_pair` 下发的 32 字节会话密钥。只有双模按优先级对链路故障回退，每次切换重新认证，安全/身份类失败不回退。路线契约见 [module-ble-transport.md](../design/module-ble-transport.md)。
- **模块包**：固件内嵌签名包，Pi 通过 `package_get` 下载、验签后安装；包传输路径不改变模块业务通道。
- **宿主内部**：主程序为每个会话启动 `orange-pi-worker@<session>.service`，worker 在沙箱里用 `QLibrary` 加载模块 `.so`；`libterminal_*` 是随主程序启动的内置共享库，二者生命周期不同。
- **就绪条件**：身份、认证、协议/序号和 `session_ready` 都通过；插上触点、串口打开或端口监听都不算业务就绪。

当前口径见 [架构与实现状态](../architecture/README.md)、[运行时模块](../native-runtime-modules.md) 和 [模块包与安装模型](../module-package-model.md)。旧版“系统如何连接 + 技术图解”原样保存在 [connection.md](../architecture/connection.md)（历史版，不代表当前实现）。

## 六、构建、运行与验证

```sh
./build_scripts/check_deps.sh
bash build_scripts/build_terminal.sh
bash build_scripts/run_terminal.sh
bash build_scripts/test_terminal.sh
```

交叉构建使用 `pi_terminal/CMakePresets.json` 的 `aarch64-cross` 预设或 `build_scripts/` 对应入口；部署和真机验收见 [DEPLOY.md](../DEPLOY.md)。上机验证必须真正部署并运行 `./build_scripts/verify_install.sh`，任何 `[FAIL]` 都要报告；没有目标机或权限时只能说明本机验证到哪一层。

当前记录的验证基线：

- 最近一次本机清理后 CTest 注册 **118 项**。
- UI 审计记录为 **64 个布局用例、0 error、0 skip**，截图 **45 / 48 张**；细节见 [UI 回归](../pi-ui-regression.md)。
- `ctest` 要带 `--test-dir <build-dir>`，否则容易在源码目录留下 `Testing/`。
- 真机状态每次都现场确认，不用旧 IP、旧主机名或旧会话状态推断当前设备。

## 七、资料入口

- 文档总索引：[docs/README.md](../README.md)；项目级资料：[项目资料索引](README.md)、[项目总览](PROJECT-OVERVIEW.md)、[项目路线图](ROADMAP.md)。
- 工程入口与硬约束：[README.md](../../README.md)、[AGENTS.md](../../AGENTS.md)。
- 架构与实现：[架构与实现状态](../architecture/README.md)、[运行时模块](../native-runtime-modules.md)、[旧版连接说明](../architecture/connection.md)。
- 传输与 NFC：[模块 BLE / LAN 传输路线](../design/module-ble-transport.md)、[通用 ESP 传输运行时](../design/generic-module-runtime.md)、[桥板 UID 匿名化](../design/nfc-uid-anonymization.md)、[桥板固件说明](../../esp/bridge/S3_PiBridge_LinkIt_Host/README.md)。
- 模块开发：[module-devkit README](../../module-devkit/README.md)、[模块包与安装模型](../module-package-model.md)。
- 运行与排障：[DEPLOY.md](../DEPLOY.md)、[known-issues.md](../known-issues.md)、[networking.md](../networking.md)。
- 设计、协议与专项：[设置设计规范](../design/settings-design-system.md)、[PBR 协议](../pbr-secure-v1/pbr-secure-v1.md)、[性能总纲](../performance.md)、[智能盆栽示例](../../modules/smart-planter/README.md)。
- 硬件、展示与技能：[外壳 CAD](../../hardware/enclosure/README.md)、[展示说明](../showcase/README.md)、[skills](../../skills/README.md)。

## 八、当前进度与注意事项

已有实现或验证记录的主要方向：标准签名包链路、智能盆栽（80）与啸天红外护栏（81）、多用户/锁屏/数据隔离、浏览器/文件/音乐/视频/电视/天气/时间等原生应用、联网权限与 nftables 策略、PBR 协议和端侧建议链路。真机状态和证据层次以当前设备、[智能盆栽验证记录](../../modules/smart-planter/VALIDATION.md)、[啸天固件说明](../../modules/xiaotian/esp/README.md)、[架构与实现状态](../architecture/README.md) 和 [已知问题](../known-issues.md) 为准。

仍未关闭或尚未交付的主要事项：

- 桥板复位后 PBR1 序号永久拒帧，只告警、不自愈。
- 设备注册表旧 JSON 归属没有迁移到 SQLite；账号 A→B 直切后模块 lane 不会自动恢复。
- 桥板电量只有电压趋势/CRATE 推断，无 PG/VBUS；低电自动关机未接线。
- `runtime_models_state_files` 失败；`trend-mlp.onnx` 未交付；文案模型体积和 Pi 3B 延迟未关闭。
- P2 迁移数据归属、旧表只读；CI 尚未区分 UI 审计与常规用例。
- BLE 挑战-应答在宿主与模块固件中均有实现，但真实 BlueZ/GATT、NimBLE 配对与双模回退尚未完成真机验收；VLC 的 Pi 性能、B 站类兼容和网页内视频直放仍需明确收口。

完整状态见 [项目路线图](ROADMAP.md) 与 [已知问题](../known-issues.md)。不要把“已有代码”“测试通过”“真机验证”混写成同一种结果。
