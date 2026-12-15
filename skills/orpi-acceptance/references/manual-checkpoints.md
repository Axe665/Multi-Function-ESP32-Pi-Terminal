# 人工检查点

当前 46 个检查项中有 13 个人工检查点。工具在交互式 `apply` 中逐项提示；非交互运行会把它们保留为 `MANUAL_PENDING`，之后用 `checkpoint` 补记。证据放在 `scripts/runs/<run>/evidence/manual/<check-id>/`，也可以在 `checkpoint` 时用 `--evidence FILE` 复制进来。

不要在无证据或未实际完成时标为 `pass`。人工项的“通过”表示操作员已经看过界面/设备行为并确认，而不是工具替代操作员判断。

## 端（end）

| ID | 必需 | known-gap | 操作 |
|---|---|---|---|
| `end.module_ui` | 是 | 否 | 管理员账户登录 Pi 桌面，打开盆栽和护栏模块页，确认两个页面都显示实时读数/连接状态；截图（如 `planter.png`、`guardrail.png`）。 |
| `end.planter_page_write` | 是 | 否 | 让盆栽页在前台可见至少 70 秒；确认 daemon 日志或用户历史出现新的 module 80 `sample.environment` 记录，且页面读数变化；否则失败。 |
| `end.guardrail_page_write` | 是 | 是 | 让护栏页可见至少 70 秒，检查 daemon/历史是否出现新的 module 81 `sample.ir_fence`。当前安装页面不自动写入时，在允许条件启用的情况下标 known-gap；不要把之后由 IPC 注入的样本冒充页面自动写入。 |

## 端侧建议（local_advice）

| ID | 必需 | known-gap | 操作 |
|---|---|---|---|
| `local.ui_source` | 是 | 否 | 先在 GUI 设置关闭“云端自动”（若开启），再查看模块页/助手页的本地建议，确认来源文字为“端侧规则/本地模型”，不是“云端模型”；截图。 |

自动检查会在 CLI 里额外验证：注入 3 帧盆栽/1 帧护栏后，`advice.req(rewrite=false)` 的 `source=local` 且 `origin=rule`；`advice.req(rewrite=true)` 的 `rewritten>0`。不要把人工来源标签和自动建议检查混为一谈。

## 云端建议（cloud_advice）

| ID | 必需 | known-gap | 操作 |
|---|---|---|---|
| `cloud_advice.manual_trigger` | 是 | 否 | 确认 Pi GUI 已登录管理员；依次打开盆栽、护栏模块页，点“生成建议”，在隐私确认弹窗允许本次出网；等待助手页出现云端结果；保存截图。 |
| `cloud_advice.auto_setup` | 是 | 否 | 打开设置→智能建议→云端，确认“云端自动”开启且间隔 1 分钟。 |
| `cloud_advice.assistant_source_ui` | 是 | 否 | 在助手页确认云端建议标签显示“云端模型”，截图。 |
| `cloud_advice.guardrail_source_ui` | 是 | 是 | 查看护栏模块页云端建议来源文字；仍未更新且允许条件启用时标 known-gap，否则通过。 |

自动日志检查会要求人工触发后新增日志覆盖 module 80/81 的 `l1out: sending` 和 `source=api`。自动云端检查会等待 auto run；同签名 5 分钟节流时可能只有自动运行 + `l1out: skip`，这在报告中有说明，手工触发已经验证实际云端调用。

## 云端 GPU（cloud）

| ID | 必需 | known-gap | 操作 |
|---|---|---|---|
| `cloud.gpu_manual` | 是 | 否 | 在云节点桌面打开 Mission Center 的 GPU 页，查看 AI 报告生成期间的 GPU 使用率/显存曲线；保存截图与时间证据。cloud health 的 `gpu` 探测字段不可靠，以桌面/ROCm 证据为准。 |

## 夜间（night）

| ID | 必需 | known-gap | 操作 |
|---|---|---|---|
| `night.gui_setup` | 是 | 否 | 在 Pi GUI：夜间检查开启、时段 23:00–07:00、参与用户为配置的 5 个账户、自动锁屏 1 分钟；若云端自动开启先关闭。记录这些原值以便测试后恢复。 |
| `night.lock_ui` | 是 | 否 | 保持 Pi GUI 无操作，等自动锁屏生效，确认出现 PIN/锁屏界面；截图后不要解锁，继续下一步。 |
| `night.unlock_ui` | 是 | 否 | 解锁并确认通知面板有夜间提醒；保存截图；按 `configuration.md` 的恢复清单恢复测试前的自动锁屏/云端自动等设置。 |

## 演示机（demo）

| ID | 必需 | known-gap | 操作 |
|---|---|---|---|
| `demo.capability` | 是 | 是 | 按现有 demo/证据工具核对：rock64-01 本地规则建议可用，pine64-01 当前 `changes<3` 未命中；两台均无本地小模型/文案和云端建议。仅“演示机无模型/云端建议”这一受限条件可标 known-gap；rock64 规则也失败时标 fail。 |

## 人工检查顺序提示

- 本地面板来源检查前关闭云端自动，避免云端建议混入。
- 云建议 suite 先做手工触发（并验证日志），再做自动设置和自动运行；USB/网络等外部变化不要在这期间操作。
- 夜间 suite 前关闭云端自动并设置自动锁屏；真锁屏后保持无操作，直到解锁项。
- 当前工具默认自动恢复 Pi 时钟和 `pi.restore_files`（`night_users.json`），不自动覆盖 QSettings；云端自动/自动锁屏等由操作员在测试后恢复。
