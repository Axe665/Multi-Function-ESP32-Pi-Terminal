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

[认识项目](#认识项目) · [功能与边界](#功能与边界) · [展示与硬件](#展示与硬件) · [开始开发](#开始开发) · [文档入口](#文档入口)

</div>

---

## 认识项目

**Multi-Function ESP32 · Pi Terminal** 是一个把原生触屏应用、外接硬件模块和 3D 打印结构连接起来的模块化终端项目。

树莓派运行 C++ / Qt Quick 桌面，提供浏览器、文件与媒体等日常应用；ESP32-S3 模块负责设备侧业务与传感器。终端通过控制通道识别模块，再通过认证的数据通道接收数据和签名包，加载对应的原生插件与 QML 页面。目标不是把所有设备功能都写进一个庞大的主界面，而是让**连接、会话、模块业务与交互各司其职**。

> **项目状态**：仍在开发与实机验证中。实现、离屏测试、历史截图与真实设备验收是不同层次的证据；文档与展示素材不代表当前每条路径都已完成实机验收。

## 功能与边界

| 方向 | 当前实现 | 阅读入口 |
| :--- | :--- | :--- |
| 原生触屏桌面 | Qt Quick / QML、应用入口、中英文文案、窗口内输入法、系统音量与媒体体验 | [UI 回归说明](docs/pi-ui-regression.md) |
| 模块接入与扩展 | 控制面与数据面分离、认证会话、签名包验证、`QLibrary` 加载 C ABI 插件 | [模块 SDK](module-devkit/README.md) · [模块包模型](docs/module-package-model.md) |
| 基础触屏浏览器 | Qt WebEngine + Viper 核心能力，导航、标签、书签、历史、下载与权限提示 | [浏览器范围](docs/viper-browser-port.md) |
| 音乐 | 原生音乐服务、在线 API、本地播放、歌词与整曲缓存后的跳转 | [音乐实现](docs/native-music.md) |
| 本地视频与网络电视 | 本地视频使用 VLC；电视页面使用 GStreamer，含频道与线路选择 | [电视内核说明](docs/tv-hls-player-notes.md) |
| 文件与系统 | 文件操作、图片预览、受限 USB 存储访问、系统音量与播报降音 | [运行时设计](docs/native-runtime-modules.md) |
| 环境模块示例 | 温度、空气湿度、气压、照度、电量和日/周温度历史；**没有土壤传感器或浇水执行器** | [智能盆栽](modules/smart-planter/README.md) · [验证记录](modules/smart-planter/VALIDATION.md) |
| 外壳与制作 | 桌面主机、圆台外壳、花盆底座和一体化支架的可打印模型 | [CAD 总览](hardware/enclosure/README.md) |

### 系统如何连接

- **控制面**负责连接与模块控制，不承载业务数据或插件包载荷。
- **数据面**按 `module-transport-v1` 的 `transport_mode` 走 LAN 或 BLE（`fixed_hotspot_lan`、`fixed_ble`、`dual_ble_first`、`dual_lan_first`）。只有双模按优先级对链路故障回退，每次切换重新认证；安全/身份类失败不回退。路线契约见 [BLE/LAN 传输设计](docs/design/module-ble-transport.md)。
- **模块包**走标准签名包链路：模块固件内嵌签名包，Pi 通过 `package_get` 下载、验签后再加载插件与 QML 页面。唯一口径见 [模块包与安装模型](docs/module-package-model.md)；不提供设备直连或宿主预装包交付路径，也不读旧 `business_adapter` / `https_port` 字段。
- **内置共享库与外接插件不是一回事**：`terminal_system`、`terminal_music`、`terminal_ui` 随主程序启动并同版发布；外接模块通过稳定 C ABI 与 `QLibrary` 加载，在 Pi 上执行。

细节看 [运行时设计](docs/native-runtime-modules.md)、[架构与实现状态](docs/architecture/README.md) 和 [部署与验收](docs/DEPLOY.md)。

## 展示与硬件

连接状态工作台是源码语义演示，不连接真实设备：[连接工作台](docs/showcase/connection.html) · [外壳 STL 浏览器](docs/showcase/index.html)。克隆仓库后在根目录运行本地静态服务即可查看：

```sh
python3 -m http.server 8000 --bind 127.0.0.1
# http://127.0.0.1:8000/docs/showcase/connection.html
# http://127.0.0.1:8000/docs/showcase/
```

![真实 STL 生成的主机外壳分离展示封面](docs/assets/terminal-hero.svg)

![仓库真实 STL 模型：桌面主机、圆台外壳、花盆底座和一体化支架](docs/assets/enclosure-gallery.png)

外壳包含 Blender、FreeCAD、STEP、STL、3MF 与打印/装配资料；不同格式可能对应不同设计阶段，请以 [CAD 总览](hardware/enclosure/README.md) 和各目录文件说明为准。展示素材的来源与许可见 [展示资源说明](docs/showcase/README.md)。

## 开始开发

```sh
git clone https://github.com/Axe665/Multi-Function-ESP32-Pi-Terminal.git
cd Multi-Function-ESP32-Pi-Terminal
./build_scripts/check_deps.sh
bash build_scripts/build_terminal.sh
bash build_scripts/run_terminal.sh
```

主机侧基线是 **C++17、CMake 3.21+、Qt 6.5.3**（目标机与开发机同版本；6.4.x 已不支持）。构建目录、交叉工具链和部署流程以仓库脚本与 [部署与验收](docs/DEPLOY.md) 为准；不要把 x86_64 产物复制到 Pi，也不要只更新主程序而遗漏三个同版内置库。

模块开发从 [module-devkit](module-devkit/README.md) 开始；当前真实参考实现是 [智能盆栽](modules/smart-planter/README.md) 和 [啸天](modules/xiaotian/esp/README.md)。SDK 交叉包太大，放在 GitHub Release `sdk-v1`，需要时运行 `./tools/fetch_artifacts.sh` 并按 manifest 校验。

```sh
bash build_scripts/test_terminal.sh
```

改完代码后跑与改动对应的测试；涉及 QML 时还要做界面回归。提交前清理本机测试账户与 profile 残留，避免别人拉到分支后直接进入锁屏而不是首次设置向导。

## 文档入口

- 代码结构与入口：[源码地图](docs/project-code-map.md)
- 原生共享库与安装边界：[运行时设计](docs/native-runtime-modules.md)
- 模块开发、签名与物理验收：[SDK](module-devkit/README.md) · [AI 开发指南](module-devkit/docs/AI-CODING-GUIDE.md)
- 构建、部署与已知问题：[部署与验收](docs/DEPLOY.md) · [已知问题](docs/known-issues.md)
- 项目总览、路线图、产品选题与采购：[项目资料](docs/project/README.md)
- 性能、天气、时间、语音、桌宠、VLC、CAD 等专项说明：[AGENTS.md](AGENTS.md) 的入口表
- 给接手 AI / 维护者的完整入口表与硬约束：[AGENTS.md](AGENTS.md)
- 旧版主机↔模块连接说明与 8 张技术图（历史版）：[connection.md](docs/architecture/connection.md)

## 素材与第三方说明

- 连接工作台的 SVG 几何使用 [Anatomy](https://github.com/wheresryan22/anatomy) iso-kit 生成（MIT © 2026 Ryan），保留许可证于 SVG 内；交互状态模型为项目源码语义演示，不包含真实设备控制。真实外壳封面与模型图由仓库 STL 生成，和概念连接工作台分开标明。来源与使用方式见 [展示资源说明](docs/showcase/README.md)。
- Viper-Browser、YesPlayMusic、字体与图标分别保留自己的授权与来源说明。YesPlayMusic 是参考代码，不是终端的 Electron 播放运行路径。
- [频道源说明](resources/tv/SOURCE.md) 说明了第三方直播流的来源、网络与使用限制，不代表官方授权分发。
- 当前仓库根目录未提供统一的主项目 LICENSE；不要从第三方目录的许可证推导出主项目代码、CAD 或角色素材可自由商用。使用或再分发前，请核对相应授权并向维护者确认。完整清单见 [第三方说明](docs/THIRD-PARTY-CREDITS.md)。
