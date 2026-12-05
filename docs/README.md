# 文档索引

按“第一次上手 → 构建部署 → 运行与安全 → 性能 → 专项实现 → 开发记录”排序。
历史轮次记录在 [`devdocs/`](devdocs/)，不要按目录顺序当教程读。

## 文档可信度分级（先看这张表再引用）

| 目录/文件 | 级别 | 用法 |
|---|---|---|
| [`architecture/`](architecture/README.md) | **权威基线与实现状态** | 方案口径看 v2.3 docx；代码事实看 `architecture/README.md` 的「端侧实现状态」表（带 `file:line`） |
| [`design/`](design/) | 设计规范 | 改 UI 前读；与实现冲突时以代码为准并在同 PR 修正规范 |
| 根目录专题文档（`networking.md`、`DEPLOY.md`、`performance.md` 等） | 当前专题 | 按主题引用；带验证日期的数字优先信日期近的 |
| [`devdocs/`](devdocs/) | **历史开发日志** | 只用于追溯「当时为什么这么改」；描述当时状态，不代表当前实现 |
| [`archive/`](archive/) | 已归档 | 旧部署快照，仅存档（仓库根的 `archive/` 是固件历史快照，本目录的 `archive/` 是部署记录） |
| [`agent-handover.md`](agent-handover.md) | **仓库地图** | 接手时先读：目录职责、当前状态、坑；操作步骤看 [`handover.md`](handover.md) |

> 一句话：**当前实现以 `architecture/README.md` + 代码为准；devdocs 里的「已修/未修」都可能已被后续提交推翻。**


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
| [devdocs/55-hypervisor-skeleton-2026-11-09.md](devdocs/55-hypervisor-skeleton-2026-11-09.md) | HyperVisor skeleton：IPC/record/规则建议/ONNX 接口（主机，Pi 未实测） |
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

历史归档在 [`archive/`](archive/)（旧部署快照）。

- [`devdocs/`](devdocs/)：按日期的轮次记录，含任务清单、评审意见、验证结论；
  下面几条是 2026-11-10 前后的索引，**更晚的轮次看 `devdocs/README.md`**；
- 最新编号：[`devdocs/136-pr-description.md`](devdocs/136-pr-description.md)（编号到 136，现存 115 篇编号文件）；索引见 [`devdocs/README.md`](devdocs/README.md)。
- P2：[`devdocs/54-p2-sdk-schema-2026-11-09.md`](devdocs/54-p2-sdk-schema-2026-11-09.md)（SDK schema C++ 扫描、SDK 快照同步；**Pi 未实测**）。
- **当前模型方案**：[`devdocs/61-shared-student-offline-2026-11-10.md`](devdocs/61-shared-student-offline-2026-11-10.md)（算法层 + 单一 25–40MB student（当前 33.95MB），50MB 上限；旧 15KB 方案作废）。
- 算法/模型分层：[`devdocs/60-algorithm-model-layers-2026-11-10.md`](devdocs/60-algorithm-model-layers-2026-11-10.md)（15 KB 模型太小；先做算法层，再 shared encoder + head）。
- 训练结果：[`devdocs/59-trained-models-2026-11-09.md`](devdocs/59-trained-models-2026-11-09.md)（10 个 metric，CPU 训练；780M/ROCm 未完成）。
- 泛化设计：[`devdocs/58-generic-hypervisor-2026-11-09.md`](devdocs/58-generic-hypervisor-2026-11-09.md)（不被当前模块绑死；Pi 预算）。
- 多指标训练：[`devdocs/57-multimetric-training-2026-11-09.md`](devdocs/57-multimetric-training-2026-11-09.md)（不只血压；含样本/标签/限制）。
- 收尾快照：[`devdocs/56-hypervisor-round-wrapup-2026-11-09.md`](devdocs/56-hypervisor-round-wrapup-2026-11-09.md)（已做/未做清单；**Pi 未实测**）。
- P0 硬化：[`devdocs/63-p0-hardening-2026-11-10.md`](devdocs/63-p0-hardening-2026-11-10.md)（TTL 收紧、UI 审计、契约 draft.2、模型口径；主机 81/81，**Pi 未实测**）。
- HyperVisor 架构：不再单独维护实现架构图，以 [`architecture/README.md`](architecture/README.md) 的端侧实现状态表（每条带 `file:line`）与代码为准。
- 对齐 v2.2：[`devdocs/65-hypervisor-alignment-2026-11-10.md`](devdocs/65-hypervisor-alignment-2026-11-10.md)（假名、7 天基线、IPC、1h 去重；模型层未做）。
- 矩阵推进：[`devdocs/66-alignment-round2-2026-11-10.md`](devdocs/66-alignment-round2-2026-11-10.md)（系统级部署、单元隔离、基线回填、subjects 8 hex）。
- HyperVisor skeleton：[`devdocs/55-hypervisor-skeleton-2026-11-09.md`](devdocs/55-hypervisor-skeleton-2026-11-09.md)（UDS IPC、record/特征、规则建议、ONNX 训练说明；**Pi 未实测**）。

> 约定：`devdocs/` 是**过程记录**，可能包含已被后续提交推翻的描述；事实以
> 代码、`docs/` 下专题文档和 `tests/` 为准。发现冲突时先改专题文档，再在
> devdocs 里补一条“已被 XX 取代”。
