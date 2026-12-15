# 端–边–云验收工作流

本文是操作员和 DSH 技能使用的流程说明。工具链命令、参数与退出码以 [toolchain-overview.md](toolchain-overview.md) 和 `python3 scripts/toolchain/acceptance.py --help` 为准。

> **交付边界**：工具链按此前端–边–云验证材料实现，**当前版本未在真实 Pi/边/云上执行验收**。首次运行先做 `plan` 和 `preflight`，不要跳过对当前环境的核对。当前配置里的主机、目录、管理员 UID、`lab01`–`lab04` 来自之前的实验材料。

## 1. 目标与角色

工作流以“自动执行 + 人工检查点”的混合方式验收：

- **端（Pi）**：`mt-hypervisor`、`pi-module-terminal` 服务，盆栽 80/护栏 81 双模块，本地 `shared_student` 判定和本地文案模型，真锁屏夜间推理。
- **边**：设备/MQTT 链路、群体分析 k=5、历史趋势、边→云推送。
- **云**：云端千问模型、手动/自动两种云端建议路径、云端总览、AI 报告和 GPU。
- **演示机**：rock64-01、pine64-01 两台无头机的数据链和已知能力边界。

两种建议模式在工具里分别对应 `local_advice` 与 `cloud_advice` 套件；不是“两个云端模型”。

**操作员必须做的事**：在 Pi 桌面上完成 GUI 操作、隐私确认、锁屏、截图和人工判断。工具不会伪造这些确认，也不会在非交互模式下把人工项记成通过。

## 2. 前置条件

1. **运行机**：Python 3.11+，能免密 SSH 到 Pi；`ssh` 使用普通 ssh 配置/密钥，自动接受新主机密钥（`accept-new`）。
2. **Pi**：`raspberrypi` 用户可登录，`mt-hypervisor` 与 `pi-module-terminal` active；Pi GUI 已登录管理员账户，两个模块页可打开。
3. **边**：管理 API 可访问；`GET /api/v1/settings` 中 `group_analysis=true`、`k_min>=5`；`/api/v1/health` 中 MQTT 已连接、`cloud.configured=true`。
4. **云**：`https://yuanzingo-b660.local:8443` 可达，CA 文件路径有效；千问模型健康；管理员口令+TOTP 或 Bearer token 可用。
5. **夜间**：Pi 5 个账户为配置中的管理员 + `lab01`–`lab04`；需要时可用 passwordless sudo 临时改时钟。
6. **准备秘密**：复制 `scripts/acceptance.env.example` 为 `scripts/acceptance.env`（已由技能 `.gitignore` 排除），填入云端管理员口令/TOTP（变量名见 `toolchain-overview.md`）。TOTP 每个 30 秒时间步只能成功登录一次；刚失败或被复用时，等下一个时间步再试。任何秘密不要写进 TOML、报告、截图或技能文档。
7. **记录 GUI 原值**：开始前记下 Pi 设置中的“云端自动/间隔”“自动锁屏”“本地文案开关”“夜间用户/时段”。工具不会自动恢复这些 GUI 手动开关；QSettings 只在运行目录备份，供人工恢复。当前配置的 GUI 设置不会改变工具自动恢复 `night_users.json` 的能力。

> 建议在测试前停止其它会改同一账户数据、云自动或锁屏的活动。工作流会注入 5 个测试账户的样本、触发云端建议和 AI 报告。

## 3. 状态流转

```text
plan (离线)
  -> preflight (只读网关；不注入、不改时钟、不生成 AI 报告)
  -> apply:
       自动预检 -> 用户确认 -> 配置备份
       -> end -> local_advice -> cloud_advice -> edge -> cloud -> night -> demo
       -> 恢复时钟/配置 -> REPORT.md + summary.json
  -> 若人工项未确认：MANUAL_PENDING -> checkpoint 补记
  -> 中断/异常：restore -> 恢复时钟/配置
```

`apply` 在预检失败或人工取消时不会进入注入阶段。`plan` 只读本地配置，不访问设备。

## 4. 标准执行步骤

### 4.1 plan

```bash
cd skills/orpi-acceptance
python3 scripts/toolchain/acceptance.py plan --config scripts/acceptance.toml
# 只关心某几个套件：
python3 scripts/toolchain/acceptance.py plan --config scripts/acceptance.toml --suite edge --suite night
```

确认：目标套件、允许的 known-gap、自动变更项和人工检查点符合本次意图。

### 4.2 preflight

```bash
python3 scripts/toolchain/acceptance.py preflight \
  --config scripts/acceptance.toml --env-file scripts/acceptance.env
# 全量预检是默认行为；也可 --suite 限定范围。
```

`preflight` 是只读网关：会在 Pi 的 `/tmp` 放远程助手并在本地写预检证据，但不会注入样本、改时钟或生成云端 AI 报告。通过标准为 `PASS`（或没有未处理项的状态；预检不应留下 `MANUAL_PENDING`）。

常见预检失败处理见第 8 节。

### 4.3 apply

```bash
python3 scripts/toolchain/acceptance.py apply \
  --config scripts/acceptance.toml --env-file scripts/acceptance.env
```

交互运行会先自动做预检，然后要求显式 `yes`。确认后它会：

1. 若目标涉及 Pi，备份 `pi.backup_files`（当前为 `night_users.json` 和 `OrangePiTerminal.conf`）到本次运行目录；
2. 按套件顺序运行自动检查与人工检查点；
3. 若目标涉及 Pi，结束时恢复 Pi 时钟（若模拟）和 `pi.restore_files`（当前 `night_users.json`）；QSettings 不自动覆盖，见第 6 节；
4. 生成 `REPORT.md`、`summary.json`，并保存 `run.json`。

`--suite` 可重复，用于只验收部分套件；`preflight` 仍自动包含且按目标套件裁剪。`all` 表示全部非预检套件。

**非交互模式**（例如脚本）必须显式传 `--yes --non-interactive`。非交互只跑自动项，所有人工检查点转为 `MANUAL_PENDING`，所以总体状态是 `INCOMPLETE`（退出码 3）。若需要完整通过，必须完成人工检查点后用 `checkpoint` 补记，或重新交互运行。

### 4.4 人工检查点完成后

```bash
python3 scripts/toolchain/acceptance.py checkpoint \
  --run scripts/runs/apply-YYYYMMDD-HHMMSS \
  --check local.ui_source --status pass --note "已确认端侧来源标签" \
  --evidence ~/Desktop/local-ui.png
```

`--status` 可为 `pass`、`fail`、`known-gap`、`skip`、`pending`。`known-gap` 只能用于检查本身配置了条件且本次运行允许的情况。报告会用更新后的结果重算总体状态。

### 4.5 中断/异常恢复

```bash
python3 scripts/toolchain/acceptance.py restore --run scripts/runs/apply-YYYYMMDD-HHMMSS
```

`restore` 会恢复该运行记录的原始 Pi 时钟和 `pi.restore_files`（若尚未恢复），并重写报告。`run.json` 在操作开始时已记录原始时钟；即使进程被中断，也应先执行恢复。

## 5. 套件与自动检查判据

| 套件 | 自动检查要点 |
|---|---|
| `preflight` | Pi SSH/服务/IPC；`identity.ready`、`agg_k`；共享学生与文案模型就绪；边健康/MQTT/管理认证/`group_analysis`/k 门槛；云端健康、`ai_mode=local`、模型 `qwen3.5:9b` 可达；云端管理员凭据存在；夜间时钟权限 |
| `end` | 边 devices 含 `mt-3b-01`、模块 `[80,81]`、link 在线、MQTT 连接；人工确认双模块真实读数、盆栽页写样本、护栏页写样本（known-gap） |
| `local_advice` | 对管理员 UID 注入 3 帧盆栽/1 帧护栏；`features.req` 有指标；`advice.req(rewrite=false)` 返回 `items` 且 `source=local`、`origin=rule`；`advice.req(rewrite=true)` 返回 `rewritten>0`（慢则 known-gap）；人工确认本地来源标签 |
| `cloud_advice` | 人工在两个模块页手动生成云端建议并允许出网；新增日志 `l1out: sending` 覆盖 80/81，且有 `source=api`；人工开启云端自动；新增 `cloud advice: auto run` 且实际发送或同签名 5 分钟节流跳过；人工确认助手页云端标签、护栏模块页来源文字 |
| `edge` | 设备清单；向 5 个测试账户各注入 1 帧并 `report.now`，等待新 k>=5 批次；各设备最近批次 k；完整指标趋势有 points；短指标趋势为 known-gap；overview 历史 k_min 为 known-gap；POST `/api/v1/report/cloud` 返回 `accepted=true` 且 rows>0 |
| `cloud` | 云端 overview 的 edges/devices/rows_7d；生成新的 `weekly_narrative` 报告且 id/model/status 正确；历史 `test-rock64` 为 known-gap；人工提供 GPU 使用证据 |
| `night` | 人工确认夜间设置；时钟进入 23:00–07:00（不在时段则模拟）；IPC 下发夜间用户并重置节流；人工锁屏；注入 5 个用户的盆栽/护栏样本并等待广播日志覆盖 5 用户 × 两模块；人工解锁确认通知并恢复 |
| `demo` | rock64-01/pine64-01 在边清单；最近批次 k 达标；人工核对本地规则/能力边界 |

**关键数值（当前配置）**：

- k 门槛：5 个不同主体 × 至少 1 样本 × 同一指标 × 同一 5 分钟窗口；边 `group_analysis` 必须开启。
- 盆栽本地规则：5 分钟窗口 3 帧；本工具用 `light_lux=2.5` 等载荷触发本地规则（`origin=rule`）。
- 护栏本地规则：1 帧、`changes=6`；默认 1 小时窗口请求。
- 夜间：23:00–07:00（`start_min=1380`、`end_min=420`）、5 个账户、自动锁屏 1 分钟、云端自动关闭，锁屏状态由操作员确认。
- 夜间样本：每账户 3 帧盆栽 + 1 帧护栏；广播日志按 `night advice: broadcast module=... user=...` 计数。
- 云端自动：同签名 5 分钟内节流；手工云建议覆盖实际云端调用时，自动轮次只出现 auto run + l1out 节流跳过会被记作“已运行”，报告中说明。

## 6. 已知条件、备份和回滚

### 6.1 已知条件

全部条件及当前映射见 [workflow.py](../scripts/toolchain/orpi_acceptance/workflow.py) 中的 `KNOWN_GAPS` 和报告。当前允许项：

| ID | 影响检查 | 当前条件 |
|---|---|---|
| `xiaotian_page_auto_sample` | `end.guardrail_page_write` | 护栏 81 页面不自动写样本 |
| `xiaotian_cloud_source_label` | `cloud_advice.guardrail_source_ui` | 护栏模块页云端来源文字不更新 |
| `local_text_full_on_wait` | `local.text_model` | 文案模型 + 共享学生全开时页面等待可能超过 135s |
| `edge_short_metric_names` | `edge.trend_short` | 历史短指标名无序列 |
| `edge_kmin_history` | `edge.kmin_history` | 边 overview 受历史低 k 行影响 |
| `demo_no_cloud_or_model` | `demo.capability` | 演示机无模型/云端建议能力 |
| `cloud_stale_test_rock64` | `cloud.stale_device` | 云端残留历史设备 |
| `cloud_gpu_vendor_probe` | 文档条件 | health GPU 探测字段不可靠，以桌面证据为准 |
| `pi_no_rtc_ntp` | 文档条件 | Pi 无 RTC/NTP，时间靠人工校正 |
| `cloud_ai_report_demo_battery_anomaly` | 文档条件 | AI 报告电池指标受演示假数据影响 |

`PASS_WITH_KNOWN_GAPS` 绝不会被写成 `PASS`；删除对应 allow 条目后，相关项会变成硬失败。条件不是“ waived 后通过”，而是报告中单独列出的边界。

### 6.2 自动配置回滚与人工恢复

| 对象 | 自动处理 | 说明 |
|---|---|---|
| Pi 时钟 | 是 | 仅在 `night` 需要模拟时；结束/中断/异常恢复；`restore` 可补做 |
| `pi.restore_files`（当前 `night_users.json`） | 是 | 运行前备份，结束时回写；文件路径不存在会写入报告备注 |
| Pi GUI QSettings（`OrangePiTerminal.conf`） | **默认否** | 备份到 `backups/`；测试中改动的云端自动、自动锁屏、文案开关等由操作员按记录恢复。运行中的 GUI 会写回内存值，故不默认自动覆盖 |
| 数据副作用 | 不 | IPC 注入、新 k=5 批次、云端 AI 报告、边→云推送、审计等保留在系统和 `side_effects` |

如果要把 QSettings 纳入自动恢复：把它的远端路径加入 `pi.restore_files`。工具会回写文件，但当前 GUI 进程仍可能用内存值重新写回；结束时需重启 Pi GUI 才能确保生效。默认配置不启用该行为。

**人工恢复清单**：云端自动开关及间隔、云端自动的初始状态、自动锁屏超时（通常 30 分钟）、本地文案开关、夜间用户/时段（若测试前改过）。若操作员在测试前记录了原值，按原值恢复；QSettings 备份可作为取证/文件级恢复来源。

## 7. 人工检查点一览

| 检查 ID | 什么时候做 | 操作要点 | 允许 known-gap |
|---|---|---|---|
| `end.module_ui` | 端套件 | 管理员账户打开盆栽/护栏页，确认真实读数；截图 | 否 |
| `end.planter_page_write` | 端套件 | 盆栽页可见 ≥70 秒，确认出现新 module 80 样本 | 否 |
| `end.guardrail_page_write` | 端套件 | 护栏页可见 ≥70 秒；若当前页面仍不写入则标 known-gap，不要用后续 IPC 注入冒充页面写入 | 是 |
| `local.ui_source` | 本地建议套件 | 先关闭云端自动；查看模块页/助手页本地建议来源为端侧规则/本地模型 | 否 |
| `cloud_advice.manual_trigger` | 云建议套件 | 两模块分别点“生成建议”，允许本次出网，等待助手页云端结果；截图 | 否 |
| `cloud_advice.auto_setup` | 云建议套件 | 打开设置→智能建议→云端自动，间隔 1 分钟 | 否 |
| `cloud_advice.assistant_source_ui` | 云建议套件 | 助手页显示“云端模型”并截图 | 否 |
| `cloud_advice.guardrail_source_ui` | 云建议套件 | 查看护栏模块页云端来源文字；仍不更新则 known-gap | 是 |
| `cloud.gpu_manual` | 云套件 | 云桌面 Mission Center GPU 页与 AI 报告生成时间对应；截图 | 否 |
| `night.gui_setup` | 夜间套件 | 夜间开启、23–07、5 用户、云端自动关闭、自动锁屏 1 分钟；记录原值 | 否 |
| `night.lock_ui` | 夜间套件 | 等待自动锁屏生效，确认 PIN/锁屏画面；截图 | 否 |
| `night.unlock_ui` | 夜间套件 | 解锁确认夜间通知；按第 6.2 节恢复 GUI 手动设置并截图 | 否 |
| `demo.capability` | 演示机套件 | 按报告核对 rock64 规则可用、pine64 changes<3 未命中、无模型/云端；仅能力限制时标 known-gap | 是 |

详细操作文本在每项检查运行时打印，也保存在工具链 `workflow.py` 的 `manual_instructions` 中。人工检查的证据目录：`scripts/runs/<run>/evidence/manual/<check-id>/`。

## 8. 故障排查

| 现象 | 处理 |
|---|---|
| `preflight.pi_ssh` 失败 | 检查 SSH 目标/密钥、`ssh -T`；`ssh_extra_args` 可传自定义选项。首次连接需接受主机密钥。 |
| `preflight.pi_services` 失败 | 在 Pi 上确认 `systemctl --user` 两个服务；检查 journal。 |
| `preflight.pi_models` 失败 | 检查 `shared_student_ready`、`advice_text.available` 和模型/文案路径；确认没有正在进行的建议请求占用。 |
| `preflight.edge_health` 失败 | 检查边 API、MQTT、`cloud.configured`、管理凭据。当前边为开放模式时可不设 token；若设了 token，使用 `ORPI_EDGE_ADMIN_TOKEN`（工具同时发送 Bearer 与旧版 X-Admin-Token 头）。 |
| `preflight.edge_settings` 失败 | 打开边群体分析、确认 k_min≥5（边设置接口 `group_analysis`）。关着时批次接口会返回空列表。 |
| `preflight.cloud_health` / `cloud_admin` 失败 | 检查 CA 路径、DNS `.local`、模型名/可达性；确认云主机时间正确，TOTP 未被上一时间步消费；等下一个 30 秒再重试。 |
| 云端 TOTP 登录失败 | `cloud/auth.py` 限制同一时间步只用一次；等下一个时间步。连续失败会锁定，停止重试。 |
| 自动云端检查超时 | 确认 GUI 已开启云端自动、间隔 1 分钟、系统已连接且没有正在进行的建议。手工云建议已覆盖实际云端调用时，自动轮次可能因为同签名节流只显示 auto run + skip；报告会注明。 |
| `local.planter_advice` 返回 origin 不是 rule | 当前注入载荷未触发本地规则；检查 `payloads.planter.values`、窗口/帧数和账户。不要通过手动改报告绕过。 |
| 夜间检查找不到 5 个用户广播 | 检查 `night.participants`、`thresholds.night_users`、`night.configure` 是否成功、是否已真锁屏、夜间时间是否在时段内。广播日志计数需要 5 个不同 user 前缀。 |
| `restore` 后时钟仍异常 | 检查 Pi 上是否有其他时间同步进程，重新执行 `restore`；日志会保留原始时间。必要时按 `run.json` 中 `original_epoch` 手工 `date -s`。 |
| 人工检查点待确认 | 用 `checkpoint` 补记；非交互运行不能自动通过。 |

## 9. 交付边界与首次实机建议

- 当前版本只完成工具链、工作流、技能与离线代码测试，**没有执行真实端边云验收**；因此不要把计划的检查项当作已验证。
- 首次实机建议顺序：`plan` → 针对全部或若干套件 `preflight` → 修正预检失败 → 记录 GUI 原值 → 交互 `apply`。夜间套件会临时改 Pi 时钟，确认可以接受后再选 `night`。
- 如果只做**代码/配置接口核对**，使用 `--suite local_advice` 或 `--suite cloud` 等子集；但子集结果不能替代全量验收结论。
- 数据副作用会留下，尤其是注入的样本、AI 报告、云审计和边的 k=5 批次；不要把验收环境当生产环境运行。
