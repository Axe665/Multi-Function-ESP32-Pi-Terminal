# 配置与秘密

## 配置位置

- 仓库内技能：`skills/orpi-acceptance/scripts/acceptance.toml`
- 已安装技能：`~/.dsh/skills/orpi-acceptance/scripts/acceptance.toml`
- 安装脚本位于技能根目录（`skills/orpi-acceptance/install-skill.sh`）；`--force` 才会覆盖已存在技能。
- 运行证据默认写到配置目录的 `runs/`（例如 `skills/orpi-acceptance/scripts/runs/`），已由技能内 `.gitignore` 排除，不要提交。
- 工具链核心仅依赖 Python 3.11+ 标准库；无需安装额外包。

当前配置是 2026-12-15 实验环境参数（主机、路径、账户沿用此前验证材料），换环境时必须改配置而不是改代码。

## 关键字段

```toml
[pi]
ssh = "raspberrypi@192.168.77.1"
socket = "/run/user/1000/mt-hypervisor/hypervisor.sock"
state_dir = "/home/raspberrypi/.local/state/orange-pi-terminal"
test_uid = "63ff34f70f29801d6b8e4a37e14bbd67"
backup_files = [night_users.json, OrangePiTerminal.conf]
restore_files = [night_users.json]

[edge]
base_url = "http://127.0.0.1:8001"
admin_token_env = "ORPI_EDGE_ADMIN_TOKEN"
expected_devices = ["mt-3b-01", "rock64-01", "pine64-01"]

[cloud]
base_url = "https://yuanzingo-b660.local:8443"
ca_file = ".../cloud-live/docker/certs/cloud-ca.crt"
admin_token_env = "ORPI_CLOUD_ADMIN_TOKEN"
admin_password_env = "ORPI_CLOUD_ADMIN_PASSWORD"
admin_totp_env = "ORPI_CLOUD_ADMIN_TOTP"
model = "qwen3.5:9b"

[night]
participants = ["63ff34...", "lab01", "lab02", "lab03", "lab04"]
start_min = 1380
end_min = 420
simulate_clock = true
simulate_at = "02:00"
```

- `test_uid` 是管理员 UID；`night.participants` 是 Pi QSettings 中的 5 个夜间用户 ID（管理员 + `lab01`–`lab04`），当前来自之前验证的 `pi-settings-final` 记录。
- `payloads.planter` 为 80 模块生成 `light_lux=2.5` 等环境样本；`payloads.guardrail` 为 81 模块生成 `changes=6`。
- 试验性改动载荷/窗口后要先跑相应预检和局部 suite；不要直接改报告。
- `known_gaps.allow` 当前包含 10 个条件；详见 `known-gaps.md`。未知 ID 会让 `preflight.config` 失败。
- `edge.admin_token_env` 未设置时：边当前若为开放模式，可不发 token；如边配置了 token，必须设置。边设置中 `group_analysis=true`、`k_min>=5` 是 k=5 验收前置条件。

## 秘密环境文件

复制技能内的 `scripts/acceptance.env.example` 为 `scripts/acceptance.env`（`chmod 600`，已由技能 `.gitignore` 排除），然后填写：

- `ORPI_CLOUD_ADMIN_PASSWORD` ← 云主机 `CLOUD_ADMIN_PASSWORD`
- `ORPI_CLOUD_ADMIN_TOTP` ← 云主机 `CLOUD_ADMIN_TOTP`（TOTP secret）
- 仅当云主机配置了 `ADMIN_TOKEN` 时：`ORPI_CLOUD_ADMIN_TOKEN`
- 仅当边管理 API 需要 token 时：`ORPI_EDGE_ADMIN_TOKEN`

运行：

在技能根目录（仓库内为 `skills/orpi-acceptance/`，安装后为 `~/.dsh/skills/orpi-acceptance/`）运行：

```bash
python3 scripts/toolchain/acceptance.py apply \
  --config scripts/acceptance.toml --env-file scripts/acceptance.env
```

注意：

- 环境文件的值不会出现在 TOML、`REPORT.md`、`summary.json` 或工具输出中；配置快照中保存的是环境变量名。
- 不要在对话中粘贴密码/TOTP/token，也不要把它们提交到 Git 或放进证据目录。
- 云端 TOTP 有 30 秒时间步重放保护，且连续错误会锁定；失败后等下一个时间步，不要密集重试。云主机时间不准也会导致失败。
- 万一使用的条目是旧 `CLOUD_ADMIN_TOTP` 而不是 secret，登录可能失败；以云主机实际配置的环境变量类型为准（此前代码读取的是 secret）。

## 备份、恢复与 QSettings

- 每次 `apply` 确认后、注入前，会备份 `pi.backup_files`（当前 `night_users.json` 和 `OrangePiTerminal.conf`）到 `scripts/runs/<run>/backups/`（以配置的 `run_root` 为准）。
- 结束/异常时自动恢复：
  - Pi 时钟（若 `night` 模拟过）；
  - `pi.restore_files` 中列出的文件（当前仅 `night_users.json`）。
- **默认不自动写回 QSettings**。测试期间通过 GUI 手动改变的云端自动、自动锁屏、本地文案开关等，应由操作员在结束后按记录恢复。QSettings 的备份供取证或人工拷贝。
- 若确实要把 QSettings 纳入自动恢复：把其远端路径加入 `pi.restore_files`，结束时需重启 Pi GUI。注意：运行中的 GUI 可能把测试期内存值重新写回文件，自动回写不保证最终运行态；默认配置因此选择手动恢复。
- 中断运行可用 `restore --run <run>`，它会恢复该次运行的原始时钟和 `pi.restore_files`，并重写报告。
- 数据副作用不回滚：IPC 注入、云端 AI 报告、边→云推送、审计、k=5 批次等都会保留并写入 `side_effects`。

## 云端与边接口要点

- 云端管理认证顺序：`admin_token_env` 的 token（如有）→ 否则用口令+TOTP 登录（`/api/v1/auth/login`）。登录只使用一次会话；TOTP 每个时间步只能成功一次。
- 云端健康要求 `ai_mode=local`、模型名等于 `cloud.model`（当前 `qwen3.5:9b`）、`model.reachable=true`；`model.match=false` 会失败。
- 边管理 API 使用 `Authorization: Bearer <token>`（若有）；有 token 时工具同时发送旧版 `X-Admin-Token` 头以兼容旧 edge。当前实验边的开放模式可不发。`preflight.edge_health` 会实际调用只读 overview 验证管理访问。
- 边 `group_analysis` 关闭时 `GET /api/v1/batches` 返回空列表；`preflight.edge_settings` 会提前失败而不是让后续检查误判。
- 夜间当前 GUI 原值（来自此前验证材料）：云端自动开启、间隔 1 分钟、夜间开启 23:00–07:00、5 用户、文案开启、超时 120000 ms。测试前请以操作员现场记录为准，不能只依赖这份历史记录。

## 当前配置的选择

- 在技能根目录运行 `python3 scripts/toolchain/acceptance.py` 时，未传 `--config` 会自动找 cwd 或 `scripts/` 下的 `acceptance.toml`。
- 仓库内技能和 `~/.dsh/skills/orpi-acceptance/` 安装副本各自带一份配置；两边可能不同，运行时要明确指定 `--config`，并在报告中说明使用的配置版本。
- 技能目录或证据目录移动/改名后，手动更新 `config` 路径或使用 `--config`；`ca_file`、Pi/边/云路径等是环境相关的。
