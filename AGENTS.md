# AGENTS.md — 给接手机器的 AI

这是一个 Linux 触屏终端项目：主机侧 C++17 / Qt 6.5.3 / QML，设备侧 ESP32-S3 固件。先核对当前仓库、构建脚本和设备状态，再行动；下面只写容易做错的约束，实现细节以代码、脚本和链接文档为准。

## 想了解什么，从哪里开始

| 想了解什么 | 从哪里开始 |
| :--- | :--- |
| 全部代码结构与入口 | [文档总索引](docs/README.md) · [源码地图](docs/project-code-map.md) |
| 原生共享库与运行时边界 | [运行时设计](docs/native-runtime-modules.md) · [架构与实现状态](docs/architecture/README.md) |
| 模块开发、签名、无 Pi 流程与物理验收 | [SDK](module-devkit/README.md) · [AI 开发指南](module-devkit/docs/AI-CODING-GUIDE.md) · [物理 Pi 验收清单](module-devkit/docs/PHYSICAL-PI-TEST.md) |
| 模块包契约与旧路径边界 | [模块包与安装模型](docs/module-package-model.md) · [过时模块路径](docs/legacy-module-paths.md) |
| 通用传输运行时、BLE/LAN 与 NFC 隐私 | [通用传输运行时](docs/design/generic-module-runtime.md) · [BLE / LAN 传输路线](docs/design/module-ble-transport.md) · [桥板 RC522 UID 匿名化](docs/design/nfc-uid-anonymization.md) |
| 真实环境模块与测试边界 | [智能盆栽](modules/smart-planter/README.md) · [验证记录](modules/smart-planter/VALIDATION.md) |
| 构建、部署与验收 | [部署与验收](docs/DEPLOY.md) · `build_scripts/` |
| 网络、安全与已知问题 | [联网与权限](docs/networking.md) · [已知问题](docs/known-issues.md) · [PBR 协议](docs/pbr-secure-v1/pbr-secure-v1.md) · [bridge_id](docs/pbr-secure-v1/BRIDGE-ID.md) · [安全状态界面](docs/pbr-secure-v1/SECURITY-STATUS-UI.md) |
| 外壳文件、打印与装配 | [CAD 总览](hardware/enclosure/README.md) · [CAD 文件说明](docs/enclosure-cad-merge.md) |
| 界面、设置、媒体与浏览器 | [UI 回归](docs/pi-ui-regression.md) · [设置规范](docs/design/settings-design-system.md) · [M3 参考](docs/design/material-design-3-reference.md) · [音乐](docs/native-music.md) · [音乐调度](docs/music-playback-design.md) · [电视](docs/tv-hls-player-notes.md) · [浏览器](docs/viper-browser-port.md) · [VLC](docs/vlc-joystick.md) |
| 性能、模糊与专项说明 | [性能总纲](docs/performance.md) · [模糊设计](docs/blur-performance.md) · [天气](docs/weather.md) · [时间](docs/time-tools.md) · [语音](docs/voice-tts.md) · [桌宠](docs/arkpets-local.md) · [桌宠入口](README-Arkpets.md) |
| 历史架构与技术文档（旧版） | [主机↔模块连接](docs/architecture/connection.md) · [架构草案](docs/architecture/架构草案.md) · [完整技术规格](docs/RaspberryPi_ESP32_Modular_Terminal_Technical_Spec.docx) · [技术咨询报告](docs/TECHNICAL-ADVISORY-REPORT.docx) · [旧 HyperVisor 图](docs/assets/hypervisor-architecture-2026-11-10.png) |
| 打包、第三方合规与维护技能 | [DEB 打包](docs/deb-packaging.md) · [第三方说明](docs/THIRD-PARTY-CREDITS.md) · [skills](skills/README.md) |

文档记录的是特定时间的事实。发生冲突时，优先核对当前源代码、目标构建配置、脚本和对应版本的验证记录；不要用旧记录推断当前设备状态。

## 构建、部署与验收

```sh
./build_scripts/check_deps.sh
bash build_scripts/build_terminal.sh
bash build_scripts/test_terminal.sh
```

- 主机侧基线是 **Qt 6.5.3、C++17、CMake 3.21+**；目标机与开发机同版本，6.4.x 已不支持。构建目录、工具链和部署路径以当前 `ls` 与脚本为准，不要凭空猜。
- x86 构建、ARM64 交叉构建、Pi 部署是不同任务。需要上机的改动必须真的部署并运行 `./build_scripts/verify_install.sh`；任何 `[FAIL]` 都要如实报告。没有目标机或权限时，明确说明只完成到哪一层，不能用“编译通过”代替上机验收。
- 部署或升级前确认目标、授权和回滚方式；不要擅自刷写设备、重启服务或切换版本。细节见 [部署与验收](docs/DEPLOY.md)。
- 改 QML 后按 [UI 回归](docs/pi-ui-regression.md) 跑对应检查；空库启动应进入首次设置向导。提交前清理本机测试账户与 profile 残留，避免别人直接进入锁屏。
- 不把预编译 deb、SDK 分卷、Flash 备份、构建产物、私有 profile 或含凭据的固件提交进仓库；大文件由 CI 拦截。SDK 交叉包按 `tools/artifacts.manifest` 与 `tools/fetch_artifacts.sh` 按需获取。

详情见 [部署与验收](docs/DEPLOY.md) 和 [已知问题](docs/known-issues.md)。

## 模块包与设备边界

- 当前模块包 smart-planter **3.0.1**、xiaotian **2.1.3** 只完成离线构建、签名/验签、主机测试与四模式固件编译，**未完成真机验收**；3.0.0 / 2.1.2 的验证记录是历史，不代表当前版本已验收。建议入口修复已进入 3.0.1 / 2.1.3 包；桥板 RC522 UID 匿名化与 BLE 控制器关闭崩溃修复已进入对应代码，真机路径与 NFC 验收仍待统一进行。
- 模块只走标准签名包链路：模块固件内嵌签名包，Pi 通过 `package_get` 下载并验签。参考 `modules/smart-planter` 与 `modules/xiaotian`；唯一口径是 [模块包与安装模型](docs/module-package-model.md)。
- 不恢复或新增设备直连模块（`business_adapter`、`https_port`、`DeviceDirectPolicy`），旧直连字段已从宿主与桥板移除，不再透传；也不恢复宿主 `profile.preinstalled` 快捷路径。生产构建不得传入 `-DORANGE_PI_TEST_PREINSTALLED=ON`；测试预装只用于演示和离线测试。
- 业务会话按 `module-transport-v1` 的 `transport_mode` 分四种：`fixed_hotspot_lan`、`fixed_ble`、`dual_ble_first`、`dual_lan_first`。只有双模按优先级对链路故障回退，每次切换重新认证；token、证书/身份、挑战响应、密钥缺失等安全失败不回退。串口/TCP/GATT 打开不等于会话就绪。不要兼容没有内嵌签名包的老模块固件。
- 内置共享库与外接插件是不同生命周期：内置库随主程序启动并同版发布；外接模块用 C ABI + `QLibrary` 加载。上下文见 [运行时设计](docs/native-runtime-modules.md)。
- 旧组件只保留源码，不改功能、不作为新模块依赖；`module_control_service` 仍被演示模块引用，不要删除。清单见 [过时模块路径](docs/legacy-module-paths.md)。

## 安全、清理与提交

- 不在仓库、日志、提交、技能或对话中写入口令、token、TOTP、私钥、Wi-Fi 密码、个人主机名/私网地址、账号、真实 UID、设备序列号或 CA 绝对路径。需要这些值时从用户现场配置或环境变量读取，只使用占位符和变量名。
- 未经当前任务授权，不连接设备、不刷写、不重启远端服务、不切换版本、不推送；同步资料用明确路径和校验，不用宽泛的 `rsync --delete`。清理前先分类，保留许可证、设计源文件、长期测试源码和必要素材，不按扩展名批量删除。
- 最小化改动，功能独立成文件；文案用中文，标识符和协议字段保持英文。提交信息用 `type(scope): 中文描述`。不要覆盖或回退用户未提交的改动，提交前看 `git diff` 与 `git diff --check`。
- 不要私自把凭据、私有配置、设备备份或本机环境信息写进文档和技能。

## 维护技能

仓库在 `skills/` 下提供四个通用技能，并各自带一个简短的项目适配文件：

- `debian-packaging` — Debian 打包、包内容与 RUNPATH 检查
- `embedded-device-debugging` — 设备调试、烧录、部署与验收流程
- `qml-settings-ui` — QML 设置页改动与验证
- `acceptance-toolchain` — plan → preflight → apply 验收工具链

在支持 Agent Skills 的客户端中使用前，先把技能安装到该客户端读取的技能目录（可用 `--target` 或环境变量 `AGENT_SKILLS_DIR` 指定）：

```sh
./skills/install-skill.sh <skill-name> --target <agent-skills-dir>
```

技能索引、用法和验证方式见 [skills/README.md](skills/README.md)。技能里的流程是通用方法；处理本项目时先读对应技能 `references/project-*.md`。不要让技能依赖某个人的本机路径、主机、账号或一次性实验记录。
