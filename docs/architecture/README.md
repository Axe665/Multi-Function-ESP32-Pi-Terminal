# 端-边-云架构资料

| 文件 | 内容 |
|---|---|
| [`端边云架构图-v2.2.png`](端边云架构图-v2.2.png) | 架构图（2560×1440） |
| [`端边云架构图-v2.2.html`](端边云架构图-v2.2.html) | 同一张图的可交互版本，浏览器打开 |
| [`端边云技术方案-v2.2.docx`](端边云技术方案-v2.2.docx) | 完整技术方案 |
| [`架构草案.md`](架构草案.md) | 草案笔记：端侧改造（数据格式、HyperVisor）、三终端联调、边/云职责 |

> 这些是**规划文档**，描述目标架构，不代表当前代码已全部实现。
> 代码现状以 [`../project-code-map.md`](../project-code-map.md) 和 `pi_terminal/` 为准。
>
> **端侧 P0/P1（2026-11-09）**：契约草案已落在仓库根 [`contracts/`](../../contracts/README.md)，状态 `1.0.0-draft.1`，**待边/云签认**，不是 frozen v1。校验入口：`python3 tools/contracts/check_contracts.py --check`。
> P1 已落地 `module_records` + `appData.append/query/series/appendBatch` + 旧三表幂等迁移 + 备份 v3（全量 history+records）+ 后台进度/取消 + SDK `schema init/check/migrate`，并切换到 `PI_MODULE_API_VERSION=3`（缺 `data_schema`/`platform_api=2` 的包拒载）。P2 已把 `schema init/check/migrate` 扩到 C++ `append*`，并用 `tools/sync_sdk_devkit.py` 同步 SDK 快照、给 SDK `smart-planter` 补 v3 schema；旧的无 schema 包仍拒载。**主机测试完成，尚未在 Pi 3B 实测**。
> 注意：本目录内仓库版 `端边云技术方案-v2.2.docx` 与 2026-11-09 收到的附件不是同一份；附件含 v2.1/v2.2 增补与附录 H，端侧开发以附件为准，建议尽快回填。

> **HyperVisor skeleton（2026-11-09）**：独立 `hypervisord`、UDS IPC、record/规则建议、`IAdviceModel` 已落在 `pi_terminal/src/hypervisor/`；ONNX 尚未接入。详见 [`../devdocs/55-hypervisor-skeleton-2026-11-09.md`](../devdocs/55-hypervisor-skeleton-2026-11-09.md)；收尾/未做清单见 [`../devdocs/56-hypervisor-round-wrapup-2026-11-09.md`](../devdocs/56-hypervisor-round-wrapup-2026-11-09.md)。
