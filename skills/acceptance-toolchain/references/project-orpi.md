# 项目适配：橙派 ModularTerminal 端–边–云验收

本文件只保留本仓库的 SKILL 适配信息。通用执行协议、报告/退出码和 secrets 规则见
`workflow.md` 与 `configuration.md`；本文件不记录真实主机、账号、UID、设备清单或实验状态。

## 工具链位置

- 仓库内技能：`skills/acceptance-toolchain/`
- 工具链入口：`skills/acceptance-toolchain/scripts/toolchain/acceptance.py`
- 可提交配置模板：`skills/acceptance-toolchain/scripts/acceptance.toml`
- 秘密环境模板：`skills/acceptance-toolchain/scripts/acceptance.env.example`
- 通用示例：`skills/acceptance-toolchain/scripts/toolchain/examples/acceptance.example.toml`
- 离线测试：`skills/acceptance-toolchain/scripts/toolchain/tests/`
- 请使用共享安装器安装；安装后的技能不再带旧的独立安装脚本。

## 项目特有的验收范围

工具链默认套件（`--suite` 可裁剪，`preflight` 自动加入）：

| 套件 | 覆盖内容 |
|---|---|
| `preflight` | 端服务、IPC 与 k 门槛、端本地模型、边 API/MQTT/群体分析设置、云健康与模型、云管理员认证、夜间时钟权限 |
| `end` | 端侧服务在线、双模块上报、MQTT 链路、两个模块页的真实读数与自动采样 |
| `local_advice` | 向测试账户注入盆栽/护栏样本，验证端本地规则、本地文案模型和本地来源标签 |
| `cloud_advice` | 手动触发云端建议、云自动推理、日志证据、助手页/护栏页来源标签 |
| `edge` | 设备清单、端→边新批次 k=5、各设备最近批次、趋势查询、历史 k 统计、边→云推送 |
| `cloud` | 云端总览、云端 AI 报告、残留设备、GPU 人工证据 |
| `night` | 夜间用户/时段、时钟模拟与恢复、真锁屏、双模块多用户广播、解锁通知 |
| `demo` | 无头演示机的边数据流、批次与能力边界的人工确认 |

- 端侧涉及 `mt-hypervisor` 与 `pi-module-terminal` 两个服务和模块 80/81。
- 人工检查点集中在 `end`、`local_advice`、`cloud_advice`、`cloud`、`night`、`demo`；
  逐项操作以 `checkpoint` 的提示和项目运行手册为准。
- 已知条件由 `[known_gaps].allow` 管理；`workflow.py` 的 `KNOWN_GAPS` 定义其含义。
  具体允许清单是项目已声明的部署边界，不是“通过”；修改前确认条件仍成立。

## 配置模板说明

- `scripts/acceptance.toml` 是可提交模板：主机、SSH 账号、state/backup 路径、管理员 UID、
  云地址与 CA、参与者、设备实例等均使用占位符或环境变量，真实值由现场配置替换。
- 模板保留项目级常量：模块 ID、服务名、记录名、`thresholds.k_min = 5` 与
  `[known_gaps].allow` 清单。离线测试断言模板至少允许一个已知条件且 `k_min == 5`，
  并包含项目已知条件 `xiaotian_page_auto_sample`；不要为了“严格模式”清空这些项目模板值。
- 云端管理员口令/TOTP 等只通过环境变量或 `--env-file` 提供；模板只保留变量名。
- 通用示例 `examples/acceptance.example.toml` 保持 `allow = []` 的严格模式，仅作为复制起点。
- 模板中的 SSH、服务日志命令、云/边地址和备份路径都需要按你的部署修改；没有真实值就不要运行 `apply`。

## 离线验证（不访问设备/云）

```sh
cd skills/acceptance-toolchain/scripts/toolchain
PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s tests -v

cd ../../../..
python3 skills/acceptance-toolchain/scripts/toolchain/acceptance.py plan \
  --config skills/acceptance-toolchain/scripts/acceptance.toml
```

可选再运行 `python3 -m compileall` 做语法检查。上述离线测试与 `plan` 通过不代表端、边、云
已经真实验收；首次实机运行先看 `plan`/`preflight`，由操作员核对环境并确认变更。

## 相关项目文档

- 部署、沙箱、系统服务：[docs/DEPLOY.md](../../../docs/DEPLOY.md)
- 模块签名包与安装模型：[docs/module-package-model.md](../../../docs/module-package-model.md)
- 网络与权限：[docs/networking.md](../../../docs/networking.md)
- 已知问题与恢复边界：[docs/known-issues.md](../../../docs/known-issues.md)
