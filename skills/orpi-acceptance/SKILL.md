---
name: orpi-acceptance
description: >-
  运行或排查本项目的端–边–云验收工具链（橙派 ModularTerminal）：按 plan/preflight/apply
  验收端侧服务与盆栽/护栏双模块、端本地小模型和本地规则、云端千问手动/自动建议、边 k=5
  聚合与趋势、云端总览/AI 报告/GPU、5 用户锁屏夜间推理和两台无头演示机；维护已知条件、
  人工检查点、证据与配置回滚。Used when the user asks to run, build, or repair the
  end-edge-cloud acceptance toolchain, local-model/cloud-Qwen advice acceptance,
  lock-screen night acceptance, edge k=5/demo-node checks, or its reports and checkpoints.
---

## 定位与路径

本技能针对本项目的端–边–云验收工具链，不是 DSH 插件。加载技能后会给出技能目录（下文记作 `<skill>`）：

- 仓库内技能目录：`skills/orpi-acceptance/`（下文记作 `<skill>`）；已安装副本在 `~/.dsh/skills/orpi-acceptance/`。
- 工具链入口：`<skill>/scripts/toolchain/acceptance.py`（下文命令里的 `<toolchain>` 指 `<skill>/scripts/toolchain/`）。
- 技能内配置：`<skill>/scripts/acceptance.toml`
- 两份布局（仓库内技能与已安装副本）都可能存在，优先使用本次要维护/运行的那一份，并明确告知用户使用的 `--config` 路径；两者配置不一致时不要静默混用。
- 工具链只依赖 Python 3.11+ 标准库（核心）；离线测试在 `<skill>/scripts/toolchain/tests/`。
- 运行证据默认写到配置同目录的 `runs/`（例如 `scripts/runs/`），该目录已在技能 `.gitignore` 中排除；不要把运行证据提交进仓库。

## 必须先做的判断

1. **先 `plan`，再 `preflight`，最后才可能 `apply`。**
   - `plan` 只读本地配置，解析检查矩阵，不访问端、边、云。
   - `preflight` 是只读网关：会向 Pi 的 `/tmp` 放远程助手、读取接口并在本地写证据，但不注入样本、不改时钟、不生成云端 AI 报告。
   - `apply` 才会注入样本、可能改 Pi 时钟、触发云端建议/AI 报告、推送边→云。
2. **不要在未得到用户确认时运行改动型 `apply`。**
   - 先展示目标套件、自动变更项、人工检查点数、已知条件 allowlist 和数据副作用说明。
   - 确认后使用交互式终端运行；默认会再次要求输入 `yes`。
   - 用户若只要求只读体检，只运行 `plan`/`preflight`。
   - 子集套件（`--suite`）的结果不是全量验收结论，报告时要说明范围。
3. **夜间套件会临时改 Pi 时钟。** 选择 `night` 或全量 apply 前明确提示；结束/中断由工具恢复，仍须知道中断后可用 `restore`。
4. **Secrets 不落盘、不进对话、不进报告。**
   - 口令/TOTP/ token 只从环境变量或用户给的 `--env-file` 读取；不要 `cat`/`grep` 云主机 `.env` 到对话，也不要回显值。
   - 环境文件应 `chmod 600` 且不提交。缺失时只询问“环境文件路径”，不要索要秘密本身。
   - 云端通常用 `ORPI_CLOUD_ADMIN_PASSWORD` + `ORPI_CLOUD_ADMIN_TOTP`（对应云主机 `CLOUD_ADMIN_PASSWORD` / `CLOUD_ADMIN_TOTP`）。`ORPI_CLOUD_ADMIN_TOKEN` 仅在云另配了 `ADMIN_TOKEN` 时使用。
   - 边 API token 若有需要才设 `ORPI_EDGE_ADMIN_TOKEN`。
5. **已知条件（known-gap）不是通过。** 不要为了得到绿色结果删改 allowlist、报告或检查代码。确实修复后，按用户决定从 `[known_gaps].allow` 移除或保留为历史边界。
6. **人工检查点必须由操作员完成。** 不要伪造 GUI 操作、截图、隐私确认、锁屏截图或通知证据；不要在无证据时用 `checkpoint` 标 pass。

## 常用命令

把 `<cfg>` 替换为 `<skill>/scripts/acceptance.toml` 或其他环境配置，`<env>` 为可选的秘密环境文件：

```bash
python3 <toolchain>/acceptance.py plan \
  --config <cfg> [--suite SUITE ...]

python3 <toolchain>/acceptance.py preflight \
  --config <cfg> [--env-file <env>] [--suite SUITE ...]

# 交互式 apply（推荐；需用户先确认变更）
python3 <toolchain>/acceptance.py apply \
  --config <cfg> [--env-file <env>] [--suite SUITE ...]

# 非交互只跑自动项（必须 --yes；人工检查点变 PENDING）
python3 <toolchain>/acceptance.py apply \
  --config <cfg> [--env-file <env>] --yes --non-interactive [--suite ...]

# 操作员完成人工项后补记
python3 <toolchain>/acceptance.py checkpoint \
  --run <run-dir> --check <manual-check-id> \
  --status pass|fail|known-gap|skip|pending \
  [--note "人工备注"] [--evidence <文件> ...]

# 中断/异常运行恢复 Pi 时钟与 pi.restore_files
python3 <toolchain>/acceptance.py restore --run <run-dir>
```

`--suite` 可重复，也接受逗号分隔和 `all`。`apply` 自动包含 `preflight` 并按目标套件裁剪预检；`preflight` 命令默认覆盖全部预检范围。

## 结果处理

- 读取运行目录的 `REPORT.md`（人读）与 `summary.json`（程序读），必要时看 `run.json` 的 `side_effects`、`backups`、`clock`、`evidence`。
- 退出码：`0` PASS；`1` FAIL；`2` PASS_WITH_KNOWN_GAPS（不是完全通过）；`3` INCOMPLETE；`64` 配置/用法；`70` 工具内部；`130` 中断。
- 失败时定位到具体检查 ID，先处理预检网关（SSH/服务/模型/边设置/云认证/TOTP/时钟权限），不要直接改数据来“凑”结果。
- `INCOMPLETE` 通常意味着有人工检查点未确认；向用户列出待确认 ID，之后用 `checkpoint` 更新。
- 已中止（`aborted_reason` 非空）的运行不能用 `checkpoint` 视为完成；先修复并重新运行，或使用 `restore` 处理时钟/备份。
- 运行目录是证据来源；不要把报告路径当成配置路径，也不要移动单个证据文件而不更新结果。

## 人工检查点与已知边界

人工检查项有 13 个，按套件覆盖：端双模块页面/自动采样、本地来源标签、云端手动触发/自动设置/来源标签、GPU 证据、夜间设置/锁屏/解锁恢复、演示机能力。逐项说明见 `references/manual-checkpoints.md`。运行时会打印更精确的操作指引和证据目录。

- 本地来源检查前先关闭“云端自动”，避免云端建议混入。
- 夜间检查前关闭云端自动、设置自动锁屏 1 分钟；测试后恢复 GUI 手动设置。工具默认只自动恢复 Pi 时钟和 `pi.restore_files`（当前 `night_users.json`），不会自动覆盖 QSettings；详见 `references/configuration.md`。
- 云端自动检查中，如手工云建议覆盖了同签名 5 分钟内的实际调用，自动轮次可能只出现 `auto run` + `l1out: skip`；工具会按设计记录并在报告中说明，不要把这一情况简单当作云端功能失败。实际云端调用由手工触发验证。
- 当前允许的 10 个 known-gap 条件和映射见 `references/known-gaps.md`。

## 何时读参考文件

- 需要完整操作步骤、回滚清单、排障：`references/workflow.md`（`references/full-workflow.md` 为完整版）。
- 工具链目录、安装方式与交付边界：`references/toolchain-overview.md`。
- 人工检查逐项细节：`references/manual-checkpoints.md`。
- 当前环境的主机/账户/配置路径、环境变量与秘密处理、QSettings 边界：`references/configuration.md`。
- 已知条件逐项映射与关闭方法：`references/known-gaps.md`。
- 若用户只是要求修改工具链/文档：不要运行实机验收；改完后跑 `python3 -m compileall` 和离线单元测试，除非用户明确要求再验收。

## 运行环境提醒

- Pi SSH 用户、UID、`lab01`–`lab04` 和路径均以 `acceptance.toml` 为准；当前实验环境是此前验证材料的延续。
- `preflight.edge_settings` 要求边 `group_analysis=true` 且 `k_min>=5`；不满足时边批次接口会返回空，不能用其它现象掩盖。
- 云端 TOTP 同一 30 秒时间步只成功一次，且连续失败会锁定；不要连续重试，等待下一个时间步。
- 本技能交付的工具链在构建时未执行实机验收；首次实机运行先看 `plan`/`preflight`，不要把设计期望当成已验证结果。
