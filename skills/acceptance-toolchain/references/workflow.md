# 执行协议与结果处理

本文件是 `plan → preflight → apply` 的详细参考。先读 SKILL.md 的硬约束；项目特有的
套件、检查和配置见 `project-*.md`。

## 命令顺序

把 `<toolchain>` 理解为技能内的 `scripts/toolchain/`，`<cfg>` 是 `acceptance.toml`，
`<env>` 是可选秘密环境文件：

```bash
python3 <toolchain>/acceptance.py plan \
  --config <cfg> [--suite SUITE ...]

python3 <toolchain>/acceptance.py preflight \
  --config <cfg> [--env-file <env>] [--suite SUITE ...]

# 交互式 apply：需先得到用户对变更的明确确认
python3 <toolchain>/acceptance.py apply \
  --config <cfg> [--env-file <env>] [--suite SUITE ...]

# 非交互只跑自动项；人工项保持 MANUAL_PENDING
python3 <toolchain>/acceptance.py apply \
  --config <cfg> [--env-file <env>] --yes --non-interactive [--suite ...]

# 操作员完成人工项后补记
python3 <toolchain>/acceptance.py checkpoint \
  --run <run-dir> --check <manual-check-id> \
  --status pass|fail|known-gap|skip|pending \
  [--note "人工备注"] [--evidence <文件> ...]

# 中断、异常或需要恢复时
python3 <toolchain>/acceptance.py restore --run <run-dir>
```

`--suite` 可重复、可逗号分隔，也接受 `all`。`apply` 会自动带入相关预检，不需要用户另写
`preflight`；单独的 `preflight` 默认覆盖全部目标预检，也可用 `--suite` 限定。

## 三个动作的边界

- `plan`：纯本地解析配置与检查矩阵，不接触设备、边或云。用于向用户展示范围与副作用。
- `preflight`：只读网关。会向设备写入临时远程助手、读取接口并在本地留证据，但不注入样本、
  不改时钟、不生成云端报告。预检失败时不得继续到 `apply`。
- `apply`：改动型。先自动预检，再确认、备份、注入或运行套件、执行人工检查点、恢复时钟与
  配置、输出报告。任何未确认的 apply 都不应执行。

## 自动变更与数据副作用

| 操作 | 性质 | 回滚 |
|---|---|---|
| 注入测试样本 | 设备/用户数据 | 不回滚，记录到 `side_effects` |
| 时钟模拟 | 设备时钟 | 正常结束/中断后恢复；必要时 `restore` |
| 夜间设置 IPC / 用户配置 | 服务设置 | 按配置的 `restore_files` 或人工恢复 |
| 边→云推送 | 数据/审计 | 不回滚，记录 |
| 云端 AI 报告或建议 | 报告/审计 | 不回滚，记录新 ID |
| 隐私确认 / 自动锁屏 / 云端自动等 GUI 设置 | 用户 GUI 配置 | 默认人工恢复；是否自动恢复 QSettings 以配置和文档为准 |

数据副作用不会因为运行结束而撤销。报告要说明哪些副作用保留、哪些配置已自动恢复、哪些需要
操作员人工恢复。

## 人工检查点

- 交互 apply：按提示在真实 GUI/设备上操作，保存截图或日志，选择通过/失败/known-gap/跳过/稍后。
  `--yes` 只跳过总体确认，不跳过这些提示。
- 非交互 apply：必须同时给 `--yes --non-interactive`；所有人工作业保持 `MANUAL_PENDING`，
  总体为 `INCOMPLETE`。不存在“自动变成通过”。
- 事后补记：`checkpoint --run ... --check ... --status ...`；`--evidence` 只把文件复制进
  人工证据目录，不伪造内容。`known-gap` 需检查本身配置了条件且运行 allowlist 包含它。
- 已中止的运行不能通过 `checkpoint` 变为完成；重新执行或只做 `restore`。
- 不得用脚本模拟点击、伪造截图/隐私确认，或把“工具没报错”当作人工确认。

## 完成与恢复

- 正常结束时工具恢复设备时钟（若模拟过）和配置中 `restore_files` 列出的文件，然后写
  `run.json`、`REPORT.md`、`summary.json`。
- 中断或恢复失败时用 `restore --run <run-dir>`；它会恢复该次运行的原始时钟和
  `restore_files` 并重写报告。恢复失败属于运行失败，必须报告。
- 恢复运行中的 GUI 配置可能不可靠：GUI 可能把内存中的测试值再次写回文件。默认尽量不自动
  覆盖 QSettings；把 QSettings 加入 `restore_files` 前要评估这一点。
- 不可逆副作用（样本注入、报告、推送、审计等）不因 restore 而消失。

## 报告解读

- 总体状态：`PASS`、`PASS_WITH_KNOWN_GAPS`、`INCOMPLETE`、`FAIL`。
- `PASS_WITH_KNOWN_GAPS` 表示唯一/剩余问题是被允许的已知条件，**不是完全通过**。
- 退出码：`0` PASS、`1` FAIL、`2` PASS_WITH_KNOWN_GAPS、`3` INCOMPLETE、
  `64` 配置/用法错误、`70` 工具内部异常、`130` 中断。
- 每个结果有检查 ID、`observed`、`evidence`、时间、是否必需、已知条件映射；先看失败检查的
  `message` 和证据，不要只读摘要表。
- 子集运行（用 `--suite` 限定）的结论仅覆盖所跑套件与依赖；报告中注明范围和未验证项。

## 失败定位顺序

1. 先看 `preflight.*`：连接、SSH/服务、设备身份、服务健康、模型、边设置、云认证、时钟权限。
2. 再看注入与请求是否成功、日志是否来自本次运行、等待窗口是否足够，以及设备是否处于预期状态。
3. 最后才判断业务功能；不要直接改数据、删检查或放宽 allowlist 来掩盖失败。
4. 环境问题（证书、DNS、时间/TOTP、代理、权限）先修复环境，再重新运行相关预检与套件。

## 首次使用

- 本工具链的能力不等于当前环境已验证。首次先运行 `plan` 和 `preflight`，由操作员核对主机、
  路径、凭据、服务和边/云配置；不要把设计期望当成已验证结果。
- 操作员应在开始前记录 GUI 的云端自动、自动锁屏、文案开关和夜间设置等原值，结束后按记录恢复。
- 任何改动工具链或配置模板的任务：运行离线测试与 `plan` 即可，不必也不应自动运行实机验收。
