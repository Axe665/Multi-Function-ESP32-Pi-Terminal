# 工具链操作流程（技能参考）

## 顺序

1. `plan`：离线阅读检查矩阵、变更项、人工检查点、已知条件。先向用户说明范围和副作用。
2. `preflight`：只读网关；建议先跑全量或目标子集对应的预检。上传 Pi 助手和本地证据不属于业务数据修改。
3. 用户确认后 `apply`：
   - 自动重跑预检；预检有 FAIL/INCOMPLETE 时中止，不注入；
   - 交互确认开始；备份配置；
   - 依次执行目标套件的自动项和人工项；
   - 恢复 Pi 时钟与 `pi.restore_files`；
   - 写 `run.json`、`REPORT.md`、`summary.json`。
4. 非交互运行时人工项为 `MANUAL_PENDING`，操作员完成后用 `checkpoint` 补记。总体状态只有全部必需项满足后才可能提升。
5. 中断/异常用 `restore --run` 恢复时钟/备份。

## 套件选择

- `--suite` 可重复、可逗号分隔、可 `all`。`apply` 与 `plan` 自动带入相关预检，不要求用户单独写 `preflight`。
- 预检项按依赖裁剪：例如仅 `local_advice` 不需要边/云访问；`edge` 需要 Pi（用于新 k=5 注入）和边；`cloud` 需要云管理凭据。
- `preflight` 命令默认按全部目标套件做预检；传 `--suite` 可限定预检范围。
- 子集验收的结论只能覆盖所跑套件和依赖，不要外推为全量结论。

## 自动变更与数据副作用

| 操作 | 性质 | 回滚 |
|---|---|---|
| 注入测试样本 | Pi 用户数据 | 不回滚，记录在 `side_effects` |
| 夜间时钟模拟 | Pi 时钟配置 | 结束时自动恢复；中断后 `restore` |
| 夜间设置 IPC（5 用户/时段） | daemon 设置 | GUI 手动设置按记录恢复；`night_users.json` 在 `pi.restore_files` 时自动恢复 |
| 边→云推送 | 数据/云审计 | 不回滚，记录 |
| 云端 AI 报告 | 报告/审计 | 不回滚，记录新报告 id |
| 云端建议/隐私确认 | 云端审计/隐私证据 | 不回滚；隐私开关按操作员记录恢复 |
| QSettings 手动修改 | GUI 配置 | 默认人工恢复；备份在 `backups/`，可选加入 `pi.restore_files` 自动回写并重启 GUI |

## 人工检查点处理

- **交互 apply**：按提示操作 GUI，保存截图到证据目录，选择通过/失败/known-gap/跳过/稍后。`--yes` 只跳过总体确认，不跳过这些提示。
- **非交互 apply**：必须 `--yes` 且 `--non-interactive`；所有人工项保持 `MANUAL_PENDING`，此时总体为 `INCOMPLETE`，不存在“自动变成通过”。
- **事后补记**：`checkpoint --run ... --check ... --status ...`；`known-gap` 需要该检查配置了条件且运行允许列表包含它。`--evidence` 只复制文件到人工证据目录，不伪造内容。
- **禁止**：伪造 GUI 操作、截图或隐私确认；为了让结果变绿而修改报告/检查输出/allowlist。
- 已中止的运行不能通过 `checkpoint` 变为完成；需要重新执行或只做 `restore`。

## 报告解读

- 总体状态：`PASS`、`PASS_WITH_KNOWN_GAPS`、`INCOMPLETE`、`FAIL`。
- `PASS_WITH_KNOWN_GAPS` 不是完全通过；它表示唯一剩余问题是已允许的已知条件。
- 退出码：0/1/2/3 对应上述状态；64 配置/用法错误；70 内部异常；130 中断。
- 报告和 `run.json` 记录每个检查的 `observed`、`evidence`、时间、是否必需、已知条件映射、副作用、备份和时钟信息。
- 失败优先看对应检查 ID 的 `message` 与证据；不要只读摘要表。

## 常见失败定位

| 检查 | 优先排查 |
|---|---|
| `preflight.pi_*` | SSH 密钥/主机密钥；`systemctl --user`；`journalctl --user`；模型/文案文件；`identity.ready`/`agg_k` |
| `preflight.edge_health` | 网络、MQTT、`cloud.configured`、边管理 token、`/overview` 授权 |
| `preflight.edge_settings` | `group_analysis=true`、`k_min>=5`；关闭时批次接口返回空 |
| `preflight.cloud_health` / `cloud_admin` | CA/DNS、模型名、可达性、认证环境变量、TOTP 时间步 |
| `local.*` | 注入是否成功、`features.req` 指标数、`origin=rule`、`source=local`、文案模型是否返回 `rewritten>0` |
| `cloud_advice.*` | 手工触发是否完成、隐私确认、GUI 日志基线、云端自动是否开启、TOTP/连接 |
| `edge.fresh_k5` | 5 用户注入、`report.now`、组分析开启、边是否收到新批次（等待窗口） |
| `edge.cloud_push` | 边云端配置/令牌、`queued`、`accepted`、rows；推送数据副作用 |
| `night.*` | 夜间时段与时钟、5 用户、锁屏状态、广播日志、GUI 连接 |
| `demo.*` | 演示机在边清单、数据批次、人工能力边界 |

## 首次使用注意

- 本构建未执行真实端/边/云验收；配置来自此前验证材料。首次先看 `plan`/`preflight`，按现场检查修正，不要把预期当已验证。
- 操作员在开始前记录 Pi GUI 的云端自动/间隔、自动锁屏、文案开关和夜间设置；结束时按记录恢复。
