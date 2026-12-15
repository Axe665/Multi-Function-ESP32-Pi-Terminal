# 配置与 secrets

本文件说明通用配置结构、环境变量和恢复边界。项目级取值、套件与配置模板来源见
`project-orpi.md`；不要把真实主机、账号、UID、序列号或秘密值写进本文件或技能。

## 配置位置与解析

- 默认配置是与技能一起分发的 `scripts/acceptance.toml`；运行时用 `--config` 指定实际文件。
- 仓库内技能与安装副本可能各带一份配置；二者路径不同，不要静默混用。报告中写明使用的配置。
- 运行证据默认写到配置同目录的 `runs/`（由 `acceptance.run_root` 可改），应被技能
  `.gitignore` 排除，不提交。
- 工具链核心通常仅依赖 Python 3.11+ 标准库，离线测试在 `scripts/toolchain/tests/`。
- 配置中的字符串支持 `${ENV_NAME}` 展开（在环境文件加载之后）；未设置的环境变量保留
  字面量 `${ENV_NAME}`，可用于提醒缺值。
- 配置快照会做脱敏：键名含 token/password/secret/totp 且不是 `*_env` 的值会被替换为
  `<redacted>`；秘密值不应出现在快照中。

## 关键配置结构

以下只说明通用字段；具体值由使用者按现场填写：

```toml
[acceptance]
name = "验收名称"
run_root = "runs"
ssh_timeout_sec = 10
http_timeout_sec = 20
cloud_report_timeout_sec = 180
default_suites = ["<suite>", "..."]
# env_file = "acceptance.env"   # 可选；命令行 --env-file 优先

[known_gaps]
allow = []                      # 只放当前部署仍存在的已声明条件

[pi]
ssh = "user@device.example"
ssh_port = 22
ssh_extra_args = []
socket = "/run/user/<uid>/<service>/<socket>"
state_dir = "/home/<user>/.local/state/<product>"
helper_path = "/tmp/<tool>_helper.py"
expected_services = ["<service-a>", "<service-b>"]
expected_modules = [0, 0]
test_uid = "REPLACE_WITH_TEST_UID"
daemon_log_command = "journalctl --user -u <service-a> -n 1500 --no-pager"
gui_log_command = "journalctl --user -u <service-b> -n 1500 --no-pager"
backup_files = ["/home/<user>/.../config.json"]
restore_files = ["/home/<user>/.../config.json"]

[thresholds]
k_min = 5
night_users = 5

[payloads.<target>]
module_id = 0
record = "<record>"
instance = "<instance-placeholder>"
frames = 1
spacing_ms = 0

[local_advice]
advice_timeout_ms = 30000
text_timeout_ms = 120000
text_slow_ms = 135000

[cloud_advice]
auto_wait_sec = 120
poll_interval_sec = 5

[edge]
base_url = "http://edge.example:8001"
admin_token_env = "<EDGE_TOKEN_ENV>"

[cloud]
base_url = "https://cloud.example:8443"
ca_file = "/path/to/ca.crt"
verify_tls = true
admin_token_env = "<CLOUD_TOKEN_ENV>"
admin_password_env = "<CLOUD_PASSWORD_ENV>"
admin_totp_env = "<CLOUD_TOTP_ENV>"
model = "<model-name>"

[night]
participants = ["<user-1>", "<user-2>", "<user-3>", "<user-4>", "<user-5>"]
start_min = 1380
end_min = 420
simulate_clock = true
simulate_at = "02:00"
wait_sec = 120
```

- `test_uid`、输出参与者、`instance`、设备名、主机和路径都必须在现场确认；使用任何个人值前
  确认任务授权，并以占位符写模板。
- `expected_services`、`expected_modules`、`payloads.*.record` 等项目常量由项目适配文件说明；
  模板中只保留结构，或用明显占位符。
- `known_gaps.allow` 中出现未知 ID 会让配置预检失败；不要在模板里猜 ID。项目级允许清单见
  `scripts/acceptance.toml`，修改前确认对应条件仍是真实边界。
- 变更载荷、窗口、阈值等会改变验收语义；改后先 `plan` 再跑相关 `preflight`/子集，不要直接改报告。

## Secrets 环境文件

- 复制项目提供的环境模板为例如 `scripts/acceptance.env`，由用户填写并 `chmod 600`；该文件
  不应提交（技能 `.gitignore` 应包含它）。
- 口令、TOTP、Bearer token 只通过环境变量或 `--env-file` 传给工具；环境文件支持
  `KEY=VALUE`、可选的 `export ` 前缀、注释和引号。
- 环境变量优先于文件中的同名值（`os.environ.setdefault` 语义）。不要把秘密写到 TOML 的
  字面值、命令行参数、报告、日志或技能里。
- 需要秘密时只问“环境文件路径”或“环境变量名”，不要让用户在对话中贴出值。不要 `cat`/`grep`
  远端 `.env` 或把结果带到对话/证据目录。
- 云端 TOTP 通常有 30 秒时间步重放保护，连续错误还可能锁定；失败后等下一个时间步，不要密集重试。
  云主机与运行机时间偏差也会导致失败。
- 若云主机另配了 Bearer token，才需要对应的 `*_token_env`；否则使用口令 + TOTP。边管理
  token 只在边 API 需要时设置；开放模式不要凭空构造 token。

## 备份、恢复与 GUI 设置

- `apply` 在确认后、注入前备份 `pi.backup_files` 到运行目录的 `backups/`；路径不存在应被如实
  记录为缺失，不伪造备份。
- 结束时自动恢复 `pi.restore_files` 中的文件（若配置），以及被模拟的设备时钟。
- **默认不自动覆盖 QSettings/GUI 配置文件**的情况很常见，原因是运行中的 GUI 会把内存值再次
  写回。需要自动回写时把对应文件加入 `restore_files`，并确认 GUI 重启和写回时序。
- `restore --run <run-dir>` 恢复该次运行的时钟与 `restore_files` 并重写报告；中断后先恢复再判断
  是否需要重跑。
- 数据注入、云端报告、边→云推送、审计、批次等副作用不自动回滚；应在 `run.json` 的
  `side_effects` 与报告中记录。
- 运行目录路径、配置路径和被改动文件要分别记录；不要把报告路径当成配置路径，也不要移动单个
  证据文件而不更新结果。
