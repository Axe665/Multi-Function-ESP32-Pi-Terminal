# skills 目录

本目录是**给下一台开发机上的 AI / 维护者**用的项目技能，不是通用教程。
每个技能一个子目录，入口是 `SKILL.md`，细项放 `references/`。

| 技能 | 适用场景 |
|---|---|
| [`esp32-pogo-debugger/`](esp32-pogo-debugger/SKILL.md) | 固件、PBR1/BLE/LAN 协议、Qt/QML 终端维护、UI 审计、模糊预缓存、媒体、部署与清理 |
| [`esp32-pogo-debugger/references/build-test.md`](esp32-pogo-debugger/references/build-test.md) | aarch64 交叉构建、RUNPATH、树莓派全量部署、沙箱/安全/联网三连证、测试套件、出 deb（原 `build-release/` 目录已不存在） |
| [`deb-packaging/`](deb-packaging/SKILL.md) | 两个 deb 的拆分、/opt 布局、Qt 裁剪、lintian 与安装校验 |
| [`pi-settings-ui/`](pi-settings-ui/SKILL.md) | 设置页 13 分类、字阶与间距硬规则、`Settings*` 组件用法、UI 回归 |
| [`orpi-acceptance/`](orpi-acceptance/SKILL.md) | 端–边–云验收：Pi 双模块、本地建议、云端建议与边 k=5、AI 报告、夜间锁屏、演示机，含 plan/preflight/apply 与证据回滚 |

## 本轮用到的通用技能（DSH 技能目录，不在本仓）

构建/性能类：`cmake`、`cross-gcc`、`gcc`、`linkers-lto`、`pgo`、`linux-perf`、
`hardware-counters`、`flamegraphs`、`heaptrack`、`valgrind`、`cpu-cache-opt`、
`memory-hierarchy-and-caches`、`branch-prediction-and-speculation`。

Qt/QML 类：`qt-cmake-project`、`qt-qml`、`qt-qml-review`、`qt-cpp-review`、
`qt-qml-profiler`、`qt-6-5-to-6-4-downgrade`。

工程类：`clean-code`、`refactoring-patterns`、`technical-writing`、
`documenting-legacy-codebases`、`working-with-legacy-code`。

需要时在 DSH 会话里显式加载；本仓只保留与项目强绑定的四个技能，避免把通用技能
正文复制进来造成版本漂移。
