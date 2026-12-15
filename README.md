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

[认识项目](#认识项目) · [连接工作台](#连接工作台) · [功能与边界](#功能与边界) · [技术图解](#技术图解) · [硬件与外壳](#硬件与外壳) · [开始开发](#开始开发) · [项目路线图](#项目路线图)

</div>

---

## 认识项目

**Multi-Function ESP32 · Pi Terminal** 是一个将原生触屏应用、外接硬件模块和 3D 打印结构连接起来的模块化终端项目。

树莓派运行 C++ / Qt Quick 桌面，提供浏览器、文件与媒体等日常应用；ESP32-S3 模块负责设备侧业务与传感器。终端通过控制通道识别模块，再通过认证的数据通道接收数据和模块包，加载对应的原生插件与 QML 页面。

目标不是把所有设备功能都写进一个庞大的主界面，而是让**连接、会话、模块业务与交互各司其职**。目前已有可独立分发的模块 SDK、智能盆栽环境看板示例，以及从主机到支架的外壳设计资料。

<table>
<tr>
<td width="33%" valign="top">

### 01 / 使用

面向触屏的原生 Qt/QML 界面，统一桌面、应用入口、输入法、系统音量与媒体体验。

</td>
<td width="33%" valign="top">

### 02 / 扩展

通过 SDK 构建 ESP 设备业务与 Pi 插件。原生动态库在 Pi 执行，QML 呈现模块自己的界面。

</td>
<td width="33%" valign="top">

### 03 / 制作

查看、修改和打印主机外壳、圆台外壳、花盆底座与一体化支架，让软件落到实体设备上。

</td>
</tr>
</table>

> **项目状态**：仍在开发与实机验证中。以下介绍依据当前主线源码；“已有实现”不代表每台设备都已完成验收。原有路线图的文字与复选框状态完整保留在文末。

## 连接工作台

**接上设备，不代表模块已经可以使用。** 控制桥发现模块只是起点：固定业务通道、认证会话、签名包、用户信任、原生插件与页面准备必须各自完成。

新的 [交互连接工作台](docs/showcase/connection.html) 使用 **Anatomy iso-kit** 构建 65 个实体部件：终端、USB 连接件、控制桥电路板、导轨、插座和可移动模块。终端屏幕、模块插接位置、无线弧线与状态读数由同一个演示模型驱动，而不是各自循环播放的装饰动画。

| 在工作台上操作 | 观察到什么 | 对应实现 |
| :--- | :--- | :--- |
| 逐步接入 / 播放接入过程 | `attached → connecting → downloading_package`；认证后才接收包 | `ConnectionManager.cpp` |
| 检查包与确认信任 | 数据链路路径进入 `verifying_package`；在 `awaiting_trust` 停下，等待你确认 | `PackageReceiver.cpp`、包工具与信任门槛 |
| 加载功能 | `loading_plugin → ready`，终端指示灯和“插件已加载 / 已认证”一起变化 | `ModuleManager.cpp`、C ABI / QML |
| 拔出触点 | 模块沿导轨退出，状态变为 `contact_detached`；无线弧线仍亮、插件仍在 | 物理触点与业务会话分离 |
| 模拟数据丢失 / 恢复 | 进入 `data_lost`，无线弧线变暗；已加载插件重新认证后恢复 | 不跨 BLE/LAN 模式偷偷回退 |
| 模拟认证失败 | 留在 `error`，只能显式重试；不冒充“已就绪” | 身份与会话校验 |
| 关闭会话 | `disconnecting → unloading → closed`，先退出页面，再收束插件和释放库 | 同步卸载契约 |

> **这是源码语义演示，不是设备监视器。** 工作台是机制解释用的概念造型，不是实体外壳复刻或电气针脚图；不会连接真实设备、读取 token、下载模块包或执行 `.so`，不生成虚假传感器读数。包下载路径不同，宿主状态序列也有差异，页面会按显式包策略处理。

GitHub README 只显示静态 SVG，不能运行交互脚本。克隆仓库后在根目录执行：

```sh
python3 -m http.server 8000 --bind 127.0.0.1
# 连接状态工作台：http://127.0.0.1:8000/docs/showcase/connection.html
# 真实 STL / WebGL：http://127.0.0.1:8000/docs/showcase/
```

工作台支持键盘可聚焦按钮、手机布局、减少动态效果偏好；离屏或切换标签时停止自动演示。所有状态迁移遵守当前 `SessionStateMachine.cpp` 的合法边。**BLE-only / LAN-only 是互斥的业务会话**；临时热点包下载不等于开启双业务模式。

## 功能与边界

| 方向 | 当前主线中的实现 | 阅读入口 / 注意事项 |
| :--- | :--- | :--- |
| 原生触屏桌面 | Qt Quick / QML、应用入口、中英文文案、窗口内输入法、启动遮罩 | [界面与回归说明](docs/pi-ui-regression.md)。主要面向 1024×600 触屏；不是 Web 桌面套壳。 |
| 模块接入 | 控制面与数据面分离、认证会话、签名包验证、`QLibrary` 加载 C ABI 插件 | [模块 SDK](module-devkit/README.md)。串口连接成功不等于业务会话就绪。 |
| 基础触屏浏览器 | Qt WebEngine + Viper 核心能力，导航、标签、书签、历史、下载与权限提示 | [浏览器范围](docs/viper-browser-port.md)。不是完整移植 Viper；不提供用户脚本、凭据自动填充等全部上游功能。 |
| 音乐 | 原生音乐服务、在线 API、本地播放、歌词与整曲缓存后的跳转 | [音乐实现](docs/native-music.md)。在线 API 按需拉起；可用性受上游服务及网络影响。 |
| 本地视频与网络电视 | 本地视频使用 VLC（`VlcVideoItem`，已并入主线）；电视页面使用 `GstVideoItem` / GStreamer，含频道与线路选择 | [电视内核说明](docs/tv-hls-player-notes.md) · [VLC 说明](docs/vlc-joystick.md)。VLC 后端尚未做树莓派实机性能验证。 |
| 语音播报 | 本地 flite 前端 + 单文件声库（9 套，仓库无 wav）；英文走离线 slt；五击彩蛋解锁角色测试音色 | [语音播报](docs/voice-tts.md)。运行时临时 wav 播完即删；未做实机听感验收。 |
| 文件与系统 | 文件操作、图片预览、文本编辑、受限 USB 存储访问、系统音量及播报时媒体降音 | [系统库与运行时](docs/native-runtime-modules.md)。USB 与音量控制需要相应系统服务。 |
| 时间 | 时钟、世界时钟（20 城市可选，最多 8 个）、计时器、秒表与闹钟；闹钟、城市与最近设置写入本机设置 | [时间页说明](docs/time-tools.md)。世界时钟默认用内置标准时区，校时依赖第三方公开接口，失败显式报错、不改用猜测值；闹钟按分钟匹配，终端休眠跨过整分钟不会补响。 |
| 渲染与个性化 | 双槽背景模糊缓存、普通/节能渲染模式 | [模糊设计](docs/blur-performance.md)。 |
| 环境模块示例 | 温度、空气湿度、气压、照度、电量和日/周温度历史 | [智能盆栽](modules/smart-planter/README.md) · [验证范围](modules/smart-planter/VALIDATION.md)。**没有土壤传感器或浇水执行器**。 |

<details>
<summary><strong>实现与验收不能画等号</strong></summary>

- 电视播放仍有音频卡顿等待优化；第三方频道源可能受地区、运营商或带宽限制，不保证长期可用。
- 音乐、模糊、模块示例的历史测试记录只对应各自记录中的构建和设备，不意味着当前完整测试全绿。
- 电池电量计不能替代 USB/外部供电检测；无可靠检测接线时，供电来源应保持 unknown。软件深睡眠也不等于物理断电。
- HTTPS 数据面、桥板电量管理、双触点握手、NFC/RFID 多用户等仍属于原有路线图，不能从现有认证或签名机制推导出它们已经完成。

</details>

## 系统如何连接

```mermaid
flowchart LR
    User[用户 / 触屏] --> UI[原生 Qt Quick 桌面]
    UI --> Apps[浏览器 · 文件 · 音乐 · 视频 · 电视]
    UI --> Session[连接 / 会话 / 模块管理]
    Session <-->|PBR1 / LinkIt 控制面| Bridge[控制桥 / 模块识别]
    Bridge <--> ESP[ESP32-S3 模块]
    Session <-->|固定热点 LAN：TLS 1.2+ / TCP 4580| ESP
    ESP --> Sensors[传感器 / 设备侧业务]
    Session --> Verify[包签名 / 哈希 / 架构检查]
    Verify --> Plugin[Pi 原生插件 + QML 页面]
    Plugin --> UI
```

### 两条通道，一个明确的会话

- **控制面**负责连接与模块控制，不承载业务数据或插件包载荷。
- **数据面**按模块配置固定为 BLE-only 或 LAN-only，不因为失败就静默切换另一种业务模式。
- **包传输**可以按显式配置选择认证数据通道或短期热点下载；下载路径不改变模块的业务通道。
- **就绪条件**包括身份、认证、协议和 `session_ready`。仅插上设备、打开串口或 TCP，不算完成接入。

### 原生库与外接插件不是一回事

`terminal_system`、`terminal_music`、`terminal_ui` 是随主程序启动的内置共享库，需与主程序同版发布。外接模块则通过稳定 C ABI 和 `QLibrary` 加载；模块动态库在 **Pi** 上执行，ESP 负责设备业务、数据与包提供，不执行 Pi 的 `.so`。

参见 [源码地图](docs/project-code-map.md)、[运行时模块](docs/native-runtime-modules.md) 与 [SDK 开发指南](module-devkit/docs/AI-CODING-GUIDE.md)。

## 技术图解

下面使用项目刚重绘的最新版插图。读图顺序建议为：**职责 → 接入 → 状态 → 插件 → 传输 → 包验证**。这些图描述源码中的机制，不表示已经重新完成所有实机验收。

### 01 / 看懂系统，先分清两条链路

![模块系统架构：Pi 运行时、Host 控制桥、认证无线业务和 Pi 侧插件](docs/figures/01_system_architecture.png)

**控制桥报告设备接入，认证无线通道传业务，Pi 插件承载模块功能。** 内置 `terminal_*` 共享库与可加载的外接模块插件不是同一种生命周期。

### 02 / 从识别模块到真正可用

![从 attach 到 ready：认证、包验证、信任和插件加载流程](docs/figures/03_pogo_handshake.png)

只有 `ready && loaded && !stopping` 时模块功能才算可用。首次信任不会因为包有有效签名就被自动略过；触点拔出也不等于无线业务结束。

<details>
<summary><strong>展开其余 6 张机制图：控制/数据、状态机、插件、策略、连接、包验证</strong></summary>

#### 控制面与数据面

![PBR1 控制面与 LAN 数据面的职责边界](docs/figures/02_control_data_plane.png)
> 数据面当前只有 LAN（TLS 1.2+ / 4580）可用；BLE 通道只有 GATT 分片骨架，
> 缺宿主强制的 `0xB1` 挑战应答，业务会话到不了 `session_ready`。

#### 会话状态机

![模块会话状态、触点分离、数据恢复及有序退出](docs/figures/04_state_machine.png)

#### 插件生命周期

![先验证和信任，再加载；先关闭页面，再同步停止和卸载插件](docs/figures/05_plugin_lifecycle.png)

#### 会话与插件包的传输策略

![固定 BLE 或 LAN 会话与独立插件包路径的允许组合](docs/figures/06_transport_selection.png)

#### 硬件逻辑连接

![Pi、控制桥与功能模块的逻辑连接，不作为针脚接线图](docs/figures/07_hardware_connection.png)

#### 签名模块包

![签名包的分段接收、逐层验证、信任门槛和内容寻址缓存](docs/figures/08_plugin_package_transfer.png)

</details>

需要完整技术说明时，阅读 [更新后的 Word 技术文档](docs/RaspberryPi_ESP32_Modular_Terminal_Technical_Spec.docx)。文档与图表是说明性材料，不代替实际板卡图纸、目标构建和实机验证。

## 硬件与外壳

![真实 STL 生成的主机外壳分离展示封面](docs/assets/terminal-hero.svg)

![仓库真实 STL 模型：桌面主机、圆台外壳、花盆底座和一体化支架](docs/assets/enclosure-gallery.png)

*上图由仓库中的真实 STL 网格生成，不是产品实拍。主机仅展示上、下壳，圆台仅展示主体；封面将主机上下壳沿竖直方向分开以便观察，不代表真实装配间距。*

| 组件 | 用途 | 文件入口 |
| :--- | :--- | :--- |
| **Host shell** | 桌面主机上下壳、面板、背板、底盖与走线槽盖；含下壳 A/B 分段及打印拼盘 | [主机模型](hardware/enclosure/host-shell/) |
| **Cone case** | 便携终端圆台主体与盖件 | [圆台模型](hardware/enclosure/cone-case/) |
| **Pot base** | 花盆托盘/底座，保留原版、螺纹最终版与临时定位版本 | [底座模型](hardware/enclosure/pot-base/) |
| **One-piece stand** | 一体化支撑结构 | [支架模型](hardware/enclosure/stand/) |

提供 **Blender · FreeCAD · STEP · STL · 3MF** 多种资料，另附 17 份打印、装配和设计验证文档。不同格式可能对应不同设计阶段，不应假设所有导出件都与原生模型完全等价。

**从这里开始：** [CAD 总览与规格](hardware/enclosure/README.md) · [逐文件说明](docs/enclosure-cad-merge.md) · [装配与打印资料](hardware/enclosure/docs/)

> `host-shell/freecad/Host_Shell.FCStd` 当前 Git 内容为 **LFS 指针**，并非完整 FreeCAD 工程。若未取得对应 LFS 对象，请使用现有 STEP/STL 查看，不要将指针重命名或当作可打开的模型。文件扩展名和历史 README 不能替代文件内容检查。

### 交互式 3D 模型浏览

附带一个无需 CDN 或前端构建的 [WebGL 模型浏览页](docs/showcase/index.html)，直接读取本仓库 STL，支持旋转、缩放、模型切换和主机上下壳分离展示。**GitHub README 不执行 JavaScript，点击 HTML 源文件不会直接运行预览**；克隆后在仓库根目录执行：

```sh
python3 -m http.server 8000 --bind 127.0.0.1
# 浏览器打开 http://127.0.0.1:8000/docs/showcase/
```

无 WebGL 时显示静态模型图。预览用于浏览几何，不替代网格修复、配合检查或打印验收。

## 仓库导航

```text
.
├── pi_terminal/       主机程序：C++ / Qt Quick、原生库、QML 与测试
├── modules/           模块源码：<名>/{qml,src,esp,tests}
├── module-devkit/     可独立使用的模块 SDK 与模板（示例模块已并入 modules/）
├── resources/         运行期资源与模型：声库、字体、图标、提示音、INT8 模型
├── hardware/
│   └── enclosure/    外壳 CAD、STL / STEP / 3MF、打印和装配资料
├── build_scripts/     构建/依赖检查/部署/验证/打包/出 deb（唯一入口）
├── toolchain/         交叉编译 SDK：Qt 6.5.3 aarch64 完整仓库快照
├── esp/               ESP32 固件：控制桥与模块共享组件（ESP-IDF 工程）
├── docs/              架构、专项实现和验证记录
├── tools/             配包、维护、数据生成和文档素材工具
└── third_party/       第三方内容：Viper、VLC 适配层、GStreamer、内置依赖、llama 引擎
```

`toolchain/` 随主仓分发（不含自己的 `.git`），`esp/` 就是本仓库的固件工程目录，
保证下一台开发机不需要再猜版本：

| 目录 | 内容 | 固定版本 |
|---|---|---|
| `toolchain/qt-6.5.3-aarch64/` | Qt 6.5.3 aarch64 交叉 SDK 的构建脚本与文档（二进制按需下载） | `d8c0c52` |
| `esp/` | 控制桥固件与模块共享组件的 ESP-IDF 工程（模块固件在 `modules/<名>/esp/`） | 随本仓库 |

SDK 交叉包的分片太大，不跟着 git 走，放在 GitHub Release `sdk-v1` 上。
需要时跑 `./tools/fetch_artifacts.sh` 补齐（自动校验 SHA256），构建脚本缺文件时会自己调它。

固件工具链（ESP-IDF / xtensa 编译器）的安装与版本要求见
[module-devkit/docs/ESP-TOOLCHAIN.md](module-devkit/docs/ESP-TOOLCHAIN.md)。

预编译的 deb 不再分发，需要时用 [`build_scripts/build_deb.sh`](dist/README.md) 自己打。
文档入口见 [docs/README.md](docs/README.md)（按“上手 → 构建 → 运行 → 性能 → 专项 → 记录”排序）；
性能与编译优化先看 [docs/performance.md](docs/performance.md)。

## 开始开发

### 1. 获取代码

```sh
git clone https://github.com/Axe665/Multi-Function-ESP32-Pi-Terminal.git
cd Multi-Function-ESP32-Pi-Terminal
```

完整 clone 约 630 MB（历史里已不含 1.7 GB 构建产物分卷）。
需要交叉编译时跑 `./tools/fetch_artifacts.sh`。

### 2. 原生终端

主机侧使用 **C++17、CMake 3.21+、Qt 6.5.3**（全项目唯一基线，目标机与开发机同版本；6.4.x 已不支持，见下方 Qt 版本说明）。Qt 组件包括 Quick/QuickControls2、Widgets、Network、Bluetooth、SerialPort、WebEngine、Multimedia、TextToSpeech、StateMachine 与构建期 ShaderTools；开启测试时还需要 Qt Test。完整组件清单以 [`pi_terminal/CMakeLists.txt`](pi_terminal/CMakeLists.txt) 为准。

Linux 还需准备匹配的 GStreamer 运行库/插件与开发头文件；Qt WebEngine 等依赖不能仅靠安装 Qt Core 满足。现有 `third_party/gst/` 开发入口可用 [`tools/fetch_gst_headers.sh`](tools/fetch_gst_headers.sh) 准备。系统音量使用 `pactl`，可移动存储按需使用 `udisksctl`；在线音乐 API 另需 Node.js 和相应依赖，见 [音乐说明](docs/native-music.md)。

准备好依赖后，使用项目现有构建入口：

```sh
# 可选：指向自己的 Qt 安装，不指定时脚本会尝试默认 SDK 目录
export OPI_QT_ROOT=/path/to/Qt/6.5.3/gcc_64
bash build_scripts/build_terminal.sh
bash build_scripts/run_terminal.sh
```

这不是一键安装操作系统依赖的脚本。树莓派发布需使用与目标 Qt/系统匹配的 ARM64 工具链交叉编译，并在实机验证；不要把 x86_64 产物复制到 Pi，也不要只更新主程序而遗漏三个同版内置库。历史现场部署信息见 [部署记录](docs/archive/deployment-20261018.md)，其中机器路径不是通用安装要求。

### 3. 编写自己的模块

当前模块实现的参考是 [`modules/smart-planter`](modules/smart-planter/README.md) 和 [`modules/xiaotian`](modules/xiaotian/esp/README.md)。`module-devkit` 的 `template/` 只保留 ABI、QML 和打包骨架，固件控制面仍用旧组件，不要把它当作通信实现模板。模块包与安装口径见 [`docs/module-package-model.md`](docs/module-package-model.md)。

```sh
cd module-devkit
python3 module_devkit.py doctor
python3 module_devkit.py init /path/to/my-module --module-id 200 --name "我的模块"
python3 ai_guide.py /path/to/my-module --module-id 200 --transport LAN
python3 module_devkit.py validate /path/to/my-module
```

随后按 [SDK README](module-devkit/README.md) 完成 ARM64 主机库构建、资源整理、签名和设备固件构建。示例 ID 不代表设备已获信任；实际身份、token、公钥及传输配置必须符合终端接受范围。不要公开私钥、设备私有配置或包含凭据的固件产物。

### 4. 测试与贡献

```sh
# 已准备所需 Qt / GStreamer / 测试依赖后，在仓库根目录执行
bash build_scripts/test_terminal.sh
```

专项入口见 [界面回归](docs/pi-ui-regression.md)、[模糊性能](docs/blur-performance.md) 和 [模块实机验收清单](module-devkit/docs/PHYSICAL-PI-TEST.md)。离屏测试、编译通过、历史截图和真实触摸/音频/握手验收是不同层次的证据。本次 README 与展示素材不宣称重新完成这些产品测试。

**贡献原则：** 最小化改动、功能独立成文件、不污染 Main；涉及设备功能须经过匹配环境交叉编译、树莓派实机验证及代码审查，再通过 Pull Request 合入。不要提交私有 profile、密钥、Flash 备份或本机缓存。

## 深入阅读

| 想了解什么 | 从哪里开始 |
| :--- | :--- |
| 全部代码结构与入口 | [源码地图](docs/project-code-map.md) |
| 原生共享库与安装边界 | [运行时设计](docs/native-runtime-modules.md) |
| 模块开发、签名与物理验收 | [SDK](module-devkit/README.md) · [AI 开发指南](module-devkit/docs/AI-CODING-GUIDE.md) |
| 真实环境模块与测试边界 | [智能盆栽示例](modules/smart-planter/README.md) · [验证记录](modules/smart-planter/VALIDATION.md) |
| 外壳文件、打印与装配 | [CAD 总览](hardware/enclosure/README.md) · [文件说明](docs/enclosure-cad-merge.md) |
| 界面、媒体与浏览器 | [UI 回归](docs/pi-ui-regression.md) · [音乐](docs/native-music.md) · [电视](docs/tv-hls-player-notes.md) · [浏览器](docs/viper-browser-port.md) |

文档可能记录特定时刻或本机环境；发生冲突时优先核对当前源代码、目标构建配置与对应版本的验证记录。

## 素材与第三方说明

- 连接工作台的 SVG 几何使用 [Anatomy](https://github.com/wheresryan22/anatomy) iso-kit 生成（MIT © 2026 Ryan），保留许可证于 SVG 内；交互状态模型为项目源码语义演示，不包含真实设备控制。真实外壳封面与模型图仍由仓库 STL 生成，和概念连接工作台分开标明。来源与使用方式见 [展示资源说明](docs/showcase/README.md)。
- Viper-Browser、YesPlayMusic、字体与图标分别保留自己的授权与来源说明。YesPlayMusic 是参考代码，不是终端的 Electron 播放运行路径。
- [频道源说明](resources/tv/SOURCE.md) 说明了第三方直播流的来源、网络与使用限制，不代表官方授权分发。
- 当前仓库根目录未提供统一的主项目 LICENSE；不要从第三方目录的许可证推导出主项目代码、CAD 或角色素材可自由商用。使用或再分发前，请核对相应授权并向维护者确认。

---

<a id="项目路线图"></a>

# 项目路线图
## Warning
- [ ] 代码要求做最小化改动 必须交叉编译到树莓派上进行实机验证+代码审查后才会Merge Code
- [ ] 功能做成单独的代码文件 不要污染Main

## 场景与体验

- [ ] 数据安全与隐私保护
- [ ] 适老化体验（New Feature: 在线电视观看功能开发 技术选择自由搭配 目前已完成+实机测试 有音频卡顿）
- [ ] 面向有限网络环境的延伸场景

## 模块规划

- [ ] 安全围栏模块（实现方式待评估）
- [ ] 血压计模块

## 用户与数据

- [ ] 增加 NFC 或 RFID 刷卡切换用户（模块做）
- [ ] 在终端 QML 中封装用户登录流程（SDK示例）
- [ ] 实现多用户使用及用户数据存储（QML）

## 通信与硬件

- [ ] 加密 HTTPS 数据传输（pi终端代码 数据面实现 双端代码都需要改）
- [ ] 桥板电池电量管理（桥板+OS改动）
- [ ] 双触点握手（需要修改pi终端代码+控制面代码改动 需要实机测试）

## 安全更新

- [ ] 评估 OTA 更新方案（软件OTA？ 暂且不做 可以参考模块页面实时增加或销毁）
- [ ] 安全与隐私作为 OTA 设计优先项（加强安全系统设计 软件运行环境SandBoxing 沙箱化 要加强围绕安全和隐私 收紧权限管理 模块连接时验证步骤检查）
- [ ] 联网功能数据安全控制

## bug fixes or improving features
- [ ] 视频播放器 后端从QT Multimedia -> VLC 目前已经完成 未做树莓派性能测试 需要实机验证
- [ ] 增加一个joystick用来控制网页浏览  无实机测试
- [ ] 浏览器界面优化 增大网页显示面积 布局排版优化 + 可见的bug fixes planed  （移植功能是否有bug？见移植功能MD备注文件 + 修复跳转网页时部分网页显示错误（比如b站）+在线播放视频无法播放（可以使用本地功能解决 可选思路 具体可行性未知）
