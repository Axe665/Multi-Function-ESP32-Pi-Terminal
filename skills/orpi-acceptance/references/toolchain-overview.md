# 端–边–云验收工具链

本技能是端–边–云验收工具链、工作流与 DSH 技能源码，维护在本仓库 `skills/orpi-acceptance/`，随仓库提交，不再单独放桌面。

> **交付状态**：当前版本仅完成工具链构建与代码级离线自检，**未执行实际端、边、云验收**。配置中的主机、账户和路径沿用此前验证材料；首次使用前应先运行 `plan` / `preflight`，由操作员核对环境。

## 覆盖范围

工作流默认覆盖 46 个检查项（33 个自动、13 个人工检查点）：

| 套件（`--suite`） | 内容 |
|---|---|
| `preflight` | Pi SSH/服务/IPC/k、共享学生模型与文案模型、边 API/MQTT/管理认证、边群体分析开关与 k 门槛、云端健康与千问模型、云端管理员凭据、夜间时钟模拟权限 |
| `end` | Pi 在线、双模块上报、MQTT、模块页真实读数、盆栽/护栏页面自动采样 |
| `local_advice` | 3 帧盆栽与护栏样本注入、本地规则（origin=rule）、本地文案模型改写、本地来源标签 |
| `cloud_advice` | 手动云端千问建议（GUI + 隐私确认 + 日志证据）、自动云端推理、助手页/护栏页来源文字 |
| `edge` | 设备清单、端→边新 k=5 批次、各设备最近 k 批次、完整/短指标趋势、历史 k_min、边→云推送 |
| `cloud` | 云端总览、千问 AI 报告（新报告 id/model/status）、历史设备残留、GPU 桌面证据 |
| `night` | 5 用户夜间设置、时钟模拟与恢复、夜间节流重置、真锁屏、双模块 5 用户广播、解锁通知与恢复 |
| `demo` | 两台无头演示机的边数据流、批次数 k、人工核对其规则/能力边界 |

云端“两模型”在本工具中按**两种建议模式**理解：云端千问（`qwen3.5:9b`）模式与端本地小模型模式（`shared_student_int8.orpi` 判定 + `advice-270m-mini10m.gguf` 文案）。工作流会分别验证模型健康和实际建议链路。

## 目录

```text
skills/orpi-acceptance/
├── SKILL.md                     # 技能入口
├── install-skill.sh             # 安装 DSH 技能
├── references/
│   ├── toolchain-overview.md    # 本文件
│   ├── full-workflow.md         # 操作员/技能使用的完整验收工作流
│   ├── workflow.md              # 流程速查
│   ├── configuration.md         # 配置与秘密
│   ├── known-gaps.md            # 已知条件
│   └── manual-checkpoints.md    # 人工检查点
└── scripts/
    ├── acceptance.toml          # 当前实验环境配置（仅含环境变量名，无秘密）
    ├── acceptance.env.example   # 秘密环境文件模板
    └── toolchain/
        ├── acceptance.py        # 命令行入口
        ├── orpi_acceptance/     # 实现（标准库；Python 3.11+）
        ├── examples/            # 通用配置示例
        └── tests/               # 单元测试
```

## 快速开始

```bash
cd skills/orpi-acceptance

# 1. 先离线看计划/套件范围；不会访问设备
python3 scripts/toolchain/acceptance.py plan

# 2. 只读预检（默认覆盖全部；可 --suite 限定）
python3 scripts/toolchain/acceptance.py preflight

# 3. 准备秘密环境文件（不要提交）
cp scripts/acceptance.env.example scripts/acceptance.env
chmod 600 scripts/acceptance.env
# 编辑 scripts/acceptance.env：填 ORPI_CLOUD_ADMIN_PASSWORD / ORPI_CLOUD_ADMIN_TOTP，
# 需要时填 ORPI_EDGE_ADMIN_TOKEN；云主机另配 ADMIN_TOKEN 时才填 token。

# 4. 交互式 apply：自动先预检，随后确认变更，再跑目标套件与人工检查点
python3 scripts/toolchain/acceptance.py apply --env-file scripts/acceptance.env

# 只跑部分套件（preflight 仍会自动带上）
python3 scripts/toolchain/acceptance.py apply --env-file scripts/acceptance.env --suite local_advice --suite night

# 5. 非交互只跑自动项，人工检查点保留为 MANUAL_PENDING
python3 scripts/toolchain/acceptance.py apply --env-file scripts/acceptance.env --yes --non-interactive

# 6. 操作员完成人工检查后补记
python3 scripts/toolchain/acceptance.py checkpoint --run scripts/runs/apply-20261215-213000 \
  --check local.ui_source --status pass --note "已确认端侧来源标签"
```

`apply` 需要终端交互；`--yes` 只跳过“是否开始 apply”的总体确认，不会跳过人工检查点。非交互 `apply` 必须同时给 `--yes`（否则工具报错）。

### 运行中的人工检查

- 交互运行会在每个检查点等待操作员；证据保存在 `scripts/runs/<run>/evidence/manual/<check-id>/`。
- 也可把截图/日志复制进该目录后继续。
- 非交互运行先把人工项记为 `MANUAL_PENDING`；之后用 `checkpoint --run ... --check ... --status pass|fail|known-gap|skip|pending` 补记，并可用 `--evidence FILE [FILE ...]` 复制证据文件。
- 已中止（`aborted_reason` 非空）的运行不能用 `checkpoint` 视为完成。

## 退出码

| 值 | 含义 |
|---|---|
| `0` | `PASS`，全部必需项通过 |
| `1` | `FAIL`，有必需项失败，或恢复失败 |
| `2` | `PASS_WITH_KNOWN_GAPS`，仍有允许的 known-gap，**不是完全通过** |
| `3` | `INCOMPLETE`，人工检查点待确认或有必需项跳过 |
| `64` | 配置/参数/用法错误 |
| `70` | 工具内部异常 |
| `130` | 用户中断 |

## 输出

每次 `apply`（以及每次 `preflight`）在配置的 `run_root` 下创建独立运行目录，默认是配置目录内 `scripts/runs/`：

```text
scripts/runs/<run>/
├── run.json          # 完整状态、配置快照、结果、副作用、备份、时钟
├── REPORT.md         # 可直接阅读的报告；`checkpoint`/`restore` 会重写
├── summary.json      # 机器可读摘要
├── evidence/         # 每次检查的响应、日志、人工证据
└── backups/          # Pi 配置备份（如有）
```

## 已知条件与回滚

- `[known_gaps].allow` 是 allowed known-gap 列表；列表项不会算作通过。删除某项会把对应失败变为硬失败。当前 10 项说明见 [full-workflow.md](full-workflow.md) 或技能 `references/known-gaps.md`。
- 自动变更项包括 IPC 样本注入、边→云推送、云端 AI 报告、夜间时钟模拟等。**数据副作用不回滚**，都会记录在 `run.json` / `REPORT.md` 的副作用区。
- 自动配置回滚（目标涉及 Pi 时）：Pi 时钟（若模拟）和 `pi.restore_files` 列出的文件（当前为 `night_users.json`）。若运行中断，可执行 `restore --run <run>` 恢复；恢复后建议核对报告。
- QSettings（`OrangePiTerminal.conf`）会备份，但**默认不自动覆盖**，避免运行中的 GUI 把内存值写回；测试期间的云端自动、自动锁屏、文案开关等 GUI 手动设置，按 `full-workflow.md` 记录并恢复。把 QSettings 加入 `pi.restore_files` 可启用文件级自动恢复，但恢复后需重启 GUI 才能生效，且运行中的 GUI 可能再次写回，需自行评估。
- 未配置 `night.simulate_clock` 时，夜间套件无法在白天运行；当前配置为 `true`，结束/中断会自动恢复原时钟。

## 环境与安全

- 本技能内只保存连接目标、环境变量名和示例参数，不保存 SSH/sudo 密码、设备 PIN、云端口令或 TOTP secret；验收用的 `scripts/acceptance.env` 和 `scripts/runs/` 已由技能 `.gitignore` 排除。
- 需要 Python 3.11+；核心仅用标准库。Pi 需预先配置好免密 SSH；`ssh` 会自动接受新主机密钥（`StrictHostKeyChecking=accept-new`），可影响你的 known_hosts。
- 云端默认走 `https://yuanzingo-b660.local:8443`，本地 CA 为 `cloud-ca.crt`；使用 `ORPI_CLOUD_ADMIN_PASSWORD` + `ORPI_CLOUD_ADMIN_TOTP` 登录管理员（TOTP 有 30 秒重放窗口，失败后等下一个时间步再试）。口令/TOTP 不写入配置、报告或证据。
- 边管理 API 默认使用 `Authorization: Bearer <ORPI_EDGE_ADMIN_TOKEN>`；为兼容旧版 edge，有 token 时同时发送 `X-Admin-Token`。当前实验边如为开放模式可不设 token。
- 远程助手只上传到 Pi 的 `pi.helper_path`（默认 `/tmp/orpi_acceptance_helper.py`），不读取 PIN/device-key 内容到日志。

## 技能安装

```bash
cd skills/orpi-acceptance
./install-skill.sh
# 已存在时需显式 --force；安装后将给出现用技能目录和下一步命令
```

技能安装到 `~/.dsh/skills/orpi-acceptance`，含工具链副本、当前配置副本和参考文档；仓库内和安装副本各自带一份配置，运行证据默认写到配置目录的 `scripts/runs/`；不要把证据提交回仓库。详见 [SKILL.md](../SKILL.md)。

## 离线自检

当前版本未运行任何端/边/云验收。代码级自检在 `scripts/toolchain/tests/`：

```bash
cd scripts/toolchain
python3 -m unittest discover -s tests -v
```

另行可运行 `python3 -m compileall` 和 `plan` 做离线检查。测试不访问网络、Pi、边或云。
