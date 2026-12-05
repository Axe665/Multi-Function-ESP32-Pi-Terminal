# 智能体交接：仓库地图与当前位置

> 写给下一个接手的智能体。目标不是讲设计，而是让你在 5 分钟内知道**东西在哪、
> 怎么跑、现在是什么状态**。设计细节见文末索引，硬性交付要求见仓库根 `AGENTS.md`。

## 0. 一句话定位

树莓派触屏终端（Linux + Qt 6.5.3 + QML，C++17），带 ESP32 桥板/模块生态：
终端是主体，另有固件工程、模块 SDK、契约与打包脚本。全部在本仓库。

- **分支**：以 `git branch --show-current` 为准（本文修订时为 `feat/xiaotian-next`）；
  HEAD 也用 `git rev-parse --short HEAD` 现查，别信文档里的哈希。
- **远端**：`origin = git@github.com:Axe665/Multi-Function-ESP32-Pi-Terminal.git`；
  仓库另有 `soma` 远端（上游镜像）。
- `origin/main` = `4aa50a0`，是用户口中的「老库」基线；本分支历史从 `ce2e0e6` 分出。

## 1. 顶层目录（按用途）

| 路径 | 是什么 |
| :--- | :--- |
| `pi_terminal/` | **终端主体**（C++ + QML + 测试 + 构建脚本）。日常改动 95% 在这里 |
| `module-devkit/` | 模块开发包：`module_devkit.py`（打包/校验）、`sdk/`（模块侧 SDK）、`docs/`、`mock-device.py`、`examples/` |
| `contracts/` | 端云/模块契约：`manifest/`、`wire/`、`model/`、`vendor/`、`SHA256SUMS`、`CHANGELOG.md` |
| `esp/` | ESP32 固件工程（控制桥 `S3_PiBridge_LinkIt_Host/`、模块 `S3_Pi_Module/`、`shared/`）；上游 `#73` 起由 `sdk/esp-firmware/` 提升为根目录 |
| `hardware/` | 外壳/结构件（CAD、Blender 模型等） |
| `build_scripts/` | 仓库级脚本：`check_deps.sh`、`build_terminal.sh`、`deploy_pi.sh`、`verify_install.sh`、`build_deb.sh`、`test_all.sh` |
| `debian/` | deb 打包规则、`stage-deb.sh`、postinst；入口脚本在 `build_scripts/build_deb*.sh` |
| `toolchain/` | Qt 6.5.3 交叉 SDK 的脚本与清单（分片在 GitHub Release，`tools/fetch_artifacts.sh` 拉取） |
| `docs/` | 全部文档（索引见 §6） |
| `skills/` | 本仓库内的技能包（如 `pi-settings-ui`），给智能体读的约定 |
| `third_party/` | 内置依赖（OpenSSL/mbedTLS/SQLCipher、Viper-Browser 等）与补丁 |
| `archive/`、`projects/`、`training/`、`models/`、`dist/` | 历史归档、独立产品、训练脚本、模型产物、本地构建产物。**通常不用碰** |
| `AGENTS.md` | 硬性交付要求（部署、验收、提 PR 前清数据、依赖边界、提交规范） |

## 2. `pi_terminal/` 结构与关键文件

### 2.1 `pi_terminal/qml/`（顶层 92 个 .qml，含子目录共 100 个）

| 文件 | 职责 |
| :--- | :--- |
| `Main.qml` | **应用外壳与总接线**（~6000 行）：桌面壳、应用启动/切换、状态栏、所有页面实例化、全局弹窗、调试/审计入口 |
| `SettingsPage.qml` | 设置外壳：左栏分类 + 顶部胶囊分段 + 右栏内容（分类页见 §2.3） |
| `SettingsSection/Row/RowAction/Hint/PopupSelect.qml` | 设置设计系统组件（v1.3，规范见 `docs/design/settings-design-system.md`） |
| `WeatherTools.qml` / `WeatherEngine.qml` / `WeatherMath.js` | 天气页 / 引擎（多地点、数据源降级、缓存）/ 纯函数解析 |
| `TimeTools.qml` / `TimeMath.js` / `TimeSync.qml` / `AlarmEngine.qml` / `TimePane.qml` | 时间页 / 纯函数 / 校时 / 闹钟与计时器引擎 / 页内容器 |
| `MusicPlayer.qml` / `MusicText.qml` | 音乐播放器（本地离线 + 网易云在线，靠 `music_api/` 的 Node 服务） |
| `VideoPlayer.qml` / `TvPlayer.qml` / `Browser*.qml` | 视频 / 网络电视 / 浏览器（QtWebEngine，Viper-Browser 内核） |
| `Theme.qml` / `I18n.qml` / `CarText.qml` / `CarButton.qml` / `IconButton.qml` / `MaterialIcon.qml` | 设计 token / 翻译表（中英）/ 文本 / 按钮 / 图标按钮 / 图标 |
| `AdviceWidgetsPanel.qml` 等 `Advice*` | 助手（智能建议）面板与模块徽标 |
| `icons/material/{light,dark}/`、`icons/settings/` | 图标资源（SVG） |
| `qml/*.js` | 纯逻辑（`TimeMath.js`、`WeatherMath.js`、`BrowserScroll.js`、`WheelStrings.js` 等） |

### 2.2 `pi_terminal/src/`（C++）

| 目录/文件 | 职责 |
| :--- | :--- |
| `app/` | 装配层：`TerminalApplication`（应用主对象）、`TerminalRuntime`（运行时服务）、`TerminalOptions`（命令行）、`DiagnosticRunner`（`--preview-*`/`--ui-audit`/截图）、`OnboardingController`、`AdminInitializer`、`HeadlessMain` |
| `ui/` | `SystemTools`（**QML 上下文入口**：设置、文件、语音、壁纸等）、`TerminalUi`、`MusicService`（音乐 API 客户端）、`DesktopShell`、`GstVideoItem`、`PetLibrary/PetSpriteItem`、`RemovableStorage`、`PerformanceMonitor` 等 |
| `core/` | 数据与基础设施：`UserDatabase`（SQLCipher）、`ModuleSummaryModel`（模块徽标）、`RtcClock`、网络状态、路径 |
| `security/` | 认证、会话、密钥、PIN、锁定 |
| `hypervisor/` | 与宿主 hypervisor（`/run/mt-hypervisor/hypervisor.sock`）的协议客户端 |
| `modules/` | 模块运行时/沙箱/插件装载（`pi_terminal/modules/<id>/` 是打包后的模块） |
| `net/`、`transport/`、`protocol/` | 网络门控（`NetworkGate`）、传输与协议 |
| `files/` | 文件服务（沙箱取决于部署的 `orange-pi-worker@.service`） |
| `i18n/` | C++ 侧文案翻译表（`Translations`） |
| `main.cpp` | 入口：平台选择、Chromium flags、单实例、启动参数 |

### 2.3 设置分类页（`qml/`，与 `Main.qml` 的 `pageComponents` 一一对应）

分类 key 与标题以 `SettingsPage.qml` 的 `defaultCategories` 为准（13 个）：
network / display / personal / sound / time / weather / browser / user / advice / security / developer / devices / about。

对应页面组件：`WifiSettings` + `HotspotSettings` + `NetworkPermissionsSettingsPage` + `EdgeCloudSettings`（网络）、
`DisplaySettingsPage`、`PersonalizationSettingsPage`、`VoiceSettingsPage`（声音）、`TimeSyncSettings`、
`WeatherSettings`、`BrowserSettingsPage`、`UserSecurityPage`（用户）、`AdviceSettingsPage`、
`SecuritySettingsPage`、`DeveloperSettingsPage`、`DeviceModuleSettingsPage`、`AboutDevicePage`。

### 2.4 其它

| 路径 | 说明 |
| :--- | :--- |
| `pi_terminal/tests/` | 约 100 个 QtTest 源文件（`.cpp`）+ node 纯函数（`.cjs`）+ Python（契约、schema 工具、UI 审计 `run_ui_audit.py`）；ctest 注册数以 `ctest -N` 为准 |
| `pi_terminal/scripts/` | `env.sh`（**cmake 前必须 source**）、`build.sh`、`install-music-api.sh`、`run-desktop.sh` |
| `pi_terminal/music_api/` | 音乐 API 的 Node 服务（`server.cjs`，在线音乐依赖它） |
| `pi_terminal/modules/` | 模块包（`xiaotian`、`blood_pressure`、`example`…） |
| `pi_terminal/assets/` | 铃声、字体、图片等运行期资源 |
| `pi_terminal/CMakeLists.txt` | 唯一构建入口（约 1720 行，含全部 target 与测试注册） |
| `pi_terminal/build-x86/` | **本机开发构建目录**（Qt 6.5.3 在 `/opt/Qt/6.5.3/gcc_64`）；preset 生成的目录是 `build-qt653/` |
| `pi_terminal/build-pi653/`、`build-pi-new/` | 交叉构建目录（aarch64） |

## 3. 怎么跑（本机 x86）

```bash
cd pi_terminal
source scripts/env.sh                      # 解析 Qt 6.5.3，必须
cmake --build build-x86 --parallel 8       # 增量构建；首次配置用
                                           # cmake -S . -B build-x86 -DCMAKE_BUILD_TYPE=Release

# 正常启动（触屏 1024×600）
QT_QPA_PLATFORM=xcb DISPLAY=:0 ./build-x86/orange_pi_terminal --window-size 1024x600

# 预览某个内置页（page 编号见 §4）；--screenshot 由窗口自己抓，最可靠
QT_QPA_PLATFORM=xcb DISPLAY=:0 ./build-x86/orange_pi_terminal \
  --no-login --window-size 1024x600 --preview-page 12 --screenshot /tmp/time.png

# 预览设置分类 + 二级分段
... --preview-page 4 --preview-settings 9
... --preview-page 4 --preview-panel settings-sub-security-0

# 测试
cd build-x86 && ctest --output-on-failure
ctest -R "ui_responsive_touch|ui_highdpi_touch" --output-on-failure   # QML 改动后必跑
node ../tests/time_math_test.cjs                                      # 纯函数可单独跑
```

部署到树莓派（**改代码后按 AGENTS.md 必须做**）：

```bash
cd .. && ./build_scripts/deploy_pi.sh        # 脚本自己 exec sudo 申请提权
./build_scripts/verify_install.sh            # 沙箱/网络策略/服务必须全绿
```

## 4. 页面 section 编号（`--preview-page N` / `builtin(N)`）

`2` 浏览器 · `3` 文件 · `4` 设置 · `6` 计算器 · `7` 画图 · `8` 文本便笺 ·
`9` 音乐 · `10` 视频 · `11` 网络电视 · `12` 时间 · `13` 语音音色 · `14` 天气
（`0` 关闭应用/回主屏；`1`、`5` 无内置页）。

## 5. 当前状态（2026-12-06，接手请先读这段）

1. **天气 / 时间 / 音乐已回退到 `origin/main`（4aa50a0）实现**，提交 `b80be23`。
   - 回退范围（**只回退主页功能板块**）：`WeatherTools/WeatherEngine/WeatherMath`、
     `TimeTools/TimeMath/TimeSync/TimePane/AlarmEngine`、`MusicPlayer.qml` 及其测试与文档。
   - **设置页保持最新**：`WeatherSettings.qml`（设置 → 天气）用新版单页滚动；
     主页天气页右上角的齿轮与其内嵌设置层（老版 `WeatherSettings` 的 `section` 结构）
     **已整体删除**，天气的所有设置统一进「设置 → 天气」。
   - 设置外壳、助手、其它功能保持本分支最新实现。
   - `Main.qml` 只改了两处接线（去掉新版 `MusicPlayer` 的 `keyboardRequested`，
     否则老版 MusicPlayer 会导致整份 `Main.qml` 加载失败、应用起不来）。
2. **看板版天气/时间实现已备份**在工作区根：
   `../../board-redesign-backup-2026-12-05/`（含 README 说明来源提交与依赖上下文）。
   不要直接拷回仓库。
3. 测试基线：`ctest` 里 `ui_responsive_touch` / `ui_highdpi_touch` 是**绿基线**
   （64 个布局用例、0 error、0 skip），改动 QML 后必须保持绿。
   已知红项：`schema_tool_contract`（`--strict` 之外的动态 record 用例也判失败，改文档前就红，
   见 `docs/known-issues.md`）；`module_devkit_sync_check` 已于 2026-12-06 收敛为绿。
4. 音乐在线播放依赖 `music_api/` 的 Node 服务与网易云登录态；本地离线播放走
   QML `MediaPlayer` + `SystemTools.files/localMusicMetadata`。用户报告「音乐彻底死掉」
   时的直接原因已定位为 `Main.qml` 引用了不存在的信号（回退过程中暴露），当前已修。
5. 时间功能的 RTC 兜底（`src/core/RtcClock.*`）与 `TimeSyncClient` 的日志仍在代码里，
   但回退后的老版 `TimeSync.qml` **不使用**它们；是否删除待用户决定。

## 6. 文档索引（按需读，别通读）

| 主题 | 文档 |
| :--- | :--- |
| 交付/部署硬要求 | `AGENTS.md`、`docs/DEPLOY.md`、`docs/handover.md`（新机器从零接手） |
| 项目总览与代码地图 | `docs/PROJECT-OVERVIEW.md`、`docs/project-code-map.md`、`docs/architecture/README.md` |
| 设计规范 | `docs/design/settings-design-system.md`（设置设计系统 v1.3）、`docs/design/material-design-3-reference.md` |
| 天气 / 时间 | `docs/weather.md`、`docs/time-tools.md`（**回退后仍是老版描述**） |
| 音乐 | `docs/native-music.md`、`docs/music-playback-design.md` |
| 浏览器 / 视频 / 电视 | `docs/viper-browser-port.md`、`docs/vlc-joystick.md`、`docs/tv-hls-player-notes.md` |
| 模块与固件 | `MODULES.md`、`module-devkit/README.md`、`module-devkit/docs/`、`contracts/README.md` |
| UI 回归与已知问题 | `docs/pi-ui-regression.md`、`docs/known-issues.md`、`docs/performance.md` |
| 语音 | `docs/voice-tts.md`（含音色页与彩蛋） |

## 7. 踩过的坑（省你几小时）

- **QML 布局**：`ColumnLayout` 里混「填充宽的行 + 居中的行 + 自动换行文本」会在 Qt 6.5
  触发 `Layout polish loop`，日志刷爆整窗卡死。看板/表单类页面用 `Column` + `anchors`。
- **`Loader.height` 绑定**：`height` 既由 item.implicitHeight 驱动、item 又被 Loader
  resize 时，Qt 会报 `Binding loop detected` 并把绑定**永久冻死**。改成命令式赋值 +
  自绘测量函数。
- **普通 `Item` 的 `implicitHeight` 恒为 0**：窄页/懒加载里写 `height: implicitHeight`
  会得到 0 高，用 `childrenRect.height` 或显式高度。
- **`--debug-click "x,y"` 坐标不可靠**（窗口局部逻辑像素）；预览优先用
  `--preview-page` / `--preview-panel` / 临时改属性初值（记得改回）。
- **截图**：用程序自己的 `--screenshot`（窗口自抓），外部 `import` 常抓到旧帧。
- **杀进程**：`pkill -f orange_pi_terminal` 会把自己那条 shell 一起杀掉；用
  `ps -eo pid,args --no-headers | awk '$2 ~ /orange_pi_terminal$/ {print $1}' | xargs kill`。
- **WebEngine 退出 SIGSEGV**：Mesa/AMD 环境已知问题，启动加
  `QTWEBENGINE_CHROMIUM_FLAGS=--disable-gpu` 规避（见 `docs/known-issues.md`）。
- **提交风格**：`type(scope): 中文描述`；不要在未授权时推 GitHub。
- **本机 sudo 需要密码**：`deploy_pi.sh` / `verify_install.sh` 只能在交互式终端里跑，
  自动化环境里会失败，失败时如实报告，不要假装部署过。

## 8. 快速定位表

| 想改什么 | 去哪 |
| :--- | :--- |
| 启动流程、页面切换、全局弹窗、状态栏 | `pi_terminal/qml/Main.qml` |
| 设置页外壳 / 分类 | `qml/SettingsPage.qml` + `qml/*SettingsPage.qml` |
| QML 能读到的一切后端能力 | `src/ui/SystemTools.h`（属性/可调用函数清单） |
| 应用装配、命令行、审计/截图 | `src/app/TerminalApplication.*`、`TerminalOptions.*`、`DiagnosticRunner.*` |
| 数据库/迁移/模块记录 | `src/core/UserDatabase.*`、`src/core/ModuleSummaryModel.*` |
| 模块沙箱/装载 | `src/core/ModuleManager.*`、`src/core/ModuleWorkerClient.*`、`src/core/module_worker_main.cpp`、`pi_terminal/packaging/orange-pi-worker@.service`（`src/modules/` 下只有 `api/pi_module_api.h` 一个头文件，没有装载代码） |
| 契约字段 | `contracts/manifest/*.json`、`contracts/CHANGELOG.md` |
| 测试注册 | `pi_terminal/CMakeLists.txt`（搜索 `add_test`） |
