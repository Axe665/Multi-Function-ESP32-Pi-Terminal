# 文档索引

按“第一次上手 → 构建部署 → 运行与安全 → 性能 → 专项实现 → 开发记录”排序。
历史开发日志已随仓库整理移除，需要追溯时从 git 历史里按 `docs/devdocs/` 取。

## 文档可信度分级（先看这张表再引用）

| 目录/文件 | 级别 | 用法 |
|---|---|---|
| [`architecture/`](architecture/README.md) | **权威基线与实现状态** | 方案口径看 v2.3 docx；代码事实看 `architecture/README.md` 的「端侧实现状态」表（带 `file:line`） |
| [`design/`](design/) | 设计规范 | 改 UI 前读；与实现冲突时以代码为准并在同 PR 修正规范 |
| 根目录专题文档（`networking.md`、`DEPLOY.md`、`performance.md` 等） | 当前专题 | 按主题引用；带验证日期的数字优先信日期近的 |
| [`archive/`](archive/) | 已归档 | 旧部署快照，仅存档 |
| [`agent-handover.md`](agent-handover.md) | **仓库地图** | 接手时先读：目录职责、当前状态、坑；操作步骤看 [`handover.md`](handover.md) |

> 一句话：**当前实现以 `architecture/README.md` + 代码为准；模块包和安装口径以 [module-package-model.md](module-package-model.md) 为准。**


## 1. 入门

| 文档 | 内容 |
|---|---|
| [../README.md](../README.md) | 项目定位、架构图、最小上手路径 |
| [architecture/](architecture/README.md) | 端-边-云架构：v2.3 方案 + **端侧实现状态表**（带 `file:line`）+ 有意偏差 + 真实缺口 |
| [changes-vs-main.md](changes-vs-main.md) | **本分支相对 `origin/main` 新增了什么**（按用户可感知→工程排序） |
| [project-code-map.md](project-code-map.md) | 代码结构总览（QML / 源码 / 目录职责） |
| [native-runtime-modules.md](native-runtime-modules.md) | 主程序与 `libterminal_*` 动态库的边界 |

## 2. 构建与部署

| 文档 | 内容 |
|---|---|
| [build-from-scratch.md](build-from-scratch.md) | 从零编译：依赖、Qt 6.5.3 基线、交叉工具链 |
| [DEPLOY.md](DEPLOY.md) | 部署引导（给下一台电脑的 AI / 运维） |
| [module-package-model.md](module-package-model.md) | **模块包与安装模型的唯一口径**：标准签名包、测试专用预装、已移除的直连路径 |
| [legacy-module-paths.md](legacy-module-paths.md) | 过时但按保留要求不删的旧组件与文档清单（不要用于新模块） |
| [handover.md](handover.md) | **交接指南**：新机器从零到编译/部署/出 deb |
| [deb-packaging.md](deb-packaging.md) | DEB 打包：两个包、/opt 布局、构建与校验 |
| [known-issues.md](known-issues.md) | **已知问题与修复**：GLIBC、worker 路径、代理冲突、fake-IP |
| [archive/deployment-20261018.md](archive/deployment-20261018.md) | 2026-10-18 的 Pi 部署快照（**历史**；当前部署看 [DEPLOY.md](DEPLOY.md) 与 `build_scripts/deploy_pi.sh`） |
| [../build_scripts/](../build_scripts/) | 构建/检查依赖/部署/验证/打包脚本 |
| [../toolchain/README.md](../toolchain/README.md) | Qt 6.5.3 aarch64 交叉 SDK（完整仓库） |
| [../esp/README.md](../esp/README.md) | ESP 固件源码入口（根 `esp/`；上游 `#73` 起不再有 `sdk/` 快照目录） |
| [../module-devkit/docs/ESP-TOOLCHAIN.md](../module-devkit/docs/ESP-TOOLCHAIN.md) | ESP-IDF 5.5.4 工具链安装与构建 |

## 3. 运行、安全与网络

| 文档 | 内容 |
|---|---|
| [networking.md](networking.md) | 联网权限：默认拒绝 + root 策略 + 代理 + nftables |
| [pbr-secure-v1/](pbr-secure-v1/) | PBR 串口控制面协议、向量、签认记录 |
| [../pi_terminal/packaging/](../pi_terminal/packaging/) | systemd 单元、polkit、egress 脚本 |

## 4. 性能与渲染

| 文档 | 内容 |
|---|---|
| [performance.md](performance.md) | **性能与优化总纲**：A53/LTO/PGO、启动与登录、测量方法、限制 |
| [blur-performance.md](blur-performance.md) | 模糊预缓存算法与实机数据 |
| [pi-ui-regression.md](pi-ui-regression.md) | UI 修复与无人值守截图回归（含已废弃的 Qt 6.4 历史差异） |

## 5. 功能专项

| 文档 | 内容 |
|---|---|
| [native-music.md](native-music.md) · [music-playback-design.md](music-playback-design.md) | 音乐播放与队列 |
| [tv-hls-player-notes.md](tv-hls-player-notes.md) · [vlc-joystick.md](vlc-joystick.md) | 网络电视 / VLC / 摇杆 |
| [viper-browser-port.md](viper-browser-port.md) | Viper 浏览器内核集成 |
| [voice-tts.md](voice-tts.md) | 本地 flite 语音 |
| [weather.md](weather.md) | 天气 |
| [time-tools.md](time-tools.md) | 时钟/计时器/秒表/闹钟 |
| [arkpets-local.md](arkpets-local.md) | 桌宠彩蛋 |
| [enclosure-cad-merge.md](enclosure-cad-merge.md) | 外壳 CAD 与打印资料 |

## 6. 产品与资料

| 文档 | 内容 |
|---|---|
| [PRODUCT-MODULE-COMPOSITE-CASES.md](PRODUCT-MODULE-COMPOSITE-CASES.md) | 40 个产品选题 |
| [PARTS-LIST.md](PARTS-LIST.md) | 元件购买清单 |
| [../module-devkit/README.md](../module-devkit/README.md) | 模块 SDK 与模板 |
| [../hardware/enclosure/](../hardware/enclosure/) | STL / STEP / 3MF |
| [../一屏之内.pptx](../一屏之内.pptx) | 挑战杯路演 PPT（17 页，含 19 MB 内嵌演示视频） |

## 7. 开发记录

历史开发日志（`docs/devdocs/`，按日期的轮次记录、任务清单、评审意见、验证结论）已随仓库整理移除。
需要追溯时从 git 历史取：

```bash
git log --oneline -- docs/devdocs
git show <commit>:docs/devdocs/<编号>-<主题>.md
```

当前实现状态只看 [`architecture/README.md`](architecture/README.md) 的端侧实现状态表与代码。
