# 允许的已知条件（known-gap）

来源：`workflow.py` 的 `KNOWN_GAPS` 和 `[known_gaps].allow`。**known-gap 不是通过**；它们让总体状态变成 `PASS_WITH_KNOWN_GAPS`（退出码 2），并在报告中单独列出。

## 当前允许的 10 项

| ID | 对应检查（若有） | 当前条件 | 处理 |
|---|---|---|---|
| `xiaotian_page_auto_sample` | `end.guardrail_page_write` | 护栏 81 当前页面不自动写样本 | 人工确认后标 known-gap；之后若修复，删 allow 条目。 |
| `xiaotian_cloud_source_label` | `cloud_advice.guardrail_source_ui` | 护栏模块页云端来源文字可能仍显示本地 | 人工查看；助手页/`source=api` 日志继续作为云端证据。 |
| `local_text_full_on_wait` | `local.text_model` | 共享学生 + 文案模型全开时，页面等待可能超过 135s | 自动检查在请求超时或耗时超过慢阈值时按 known-gap 记录；文案模型本身失败仍为 FAIL。 |
| `edge_short_metric_names` | `edge.trend_short` | 历史短指标名无序列 | 短指标查询 404/空序列时按 known-gap；使用完整指标名验收趋势。 |
| `edge_kmin_history` | `edge.kmin_history` | 边库历史低 k 行使 overview 的 k_min 偏低（旧值 1） | 新批次 k=5 仍由 `edge.fresh_k5` / `edge.batches` 独立验证。 |
| `demo_no_cloud_or_model` | `demo.capability` | 两台无头演示机无本地模型/文案与云端建议能力 | 只验证数据链和本地规则；不要把此限制混同为普通通过。 |
| `cloud_stale_test_rock64` | `cloud.stale_device` | 云端 devices 含历史残留 `test-rock64` | 记录；设备总数包含该项。 |
| `cloud_gpu_vendor_probe` | 文档条件 | 云端 health 的 GPU 探测字段不可靠 | 人工用 Mission Center/ROCm 证据补充。 |
| `pi_no_rtc_ntp` | 文档条件 | Pi 无 RTC、NTP 未同步 | 需要时人工校时；夜间用工具允许的临时模拟时钟。 |
| `cloud_ai_report_demo_battery_anomaly` | 文档条件 | AI 报告电池均值受演示机假数据影响 | 解读报告时不要把该异常当作真实硬件故障。 |

最后三项不是自动检查的 known-gap 返回值，而是报告中保留的部署边界；删除 allow 条目不会改变某个自动检查，但会改变允许条件清单的文档含义。若要改变检查判定，先实现对应检查或调整配置。

## 如何关闭/收紧 known-gap

- 在 `scripts/acceptance.toml` 的 `[known_gaps].allow` 删除 ID。对应自动检查如果返回 `KNOWN_GAP`，会被转为 `FAIL`；人工检查点的 known-gap 选项在交互模式中也不再提供（`checkpoint --status known-gap` 会被拒绝）。
- 不要删除检查代码里的 known-gap 映射来“绕过”；如果当前部署已修复，应从 allowlist 移除并把结果作为 PASS 记录。
- 如果 `[known_gaps].allow` 有未知 ID，`preflight.config` 会失败，防止拼写错误悄悄生效。

## 设计说明

- 诊断工具不会把 known-gap 算作 `PASS`；`PASS_WITH_KNOWN_GAPS` 是单独的总体状态。
- 接口/日志/硬件证据仍然是逐项检查的主要依据；known-gap 只描述当前版本仍存在的受限条件，不是放弃检查。
