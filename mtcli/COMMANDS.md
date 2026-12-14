# mtcli 命令表

> 完整说明见 [DESIGN.md](DESIGN.md)；本文件是可直接照用的命令参考。
> 退出码：`0` 成功，`2` 用法错误，`3` 超时，`4` daemon 不可用，`5` 鉴权/会话失败，
> `6` 数据不存在，`7` 冲突/忙碌，`8` 协议不兼容。

## 全局选项

| 选项 | 说明 |
|---|---|
| `--json` | 机器可读输出，字段对齐 `contracts/`；错误时输出 `{"schema":"mtcli.v1","command":...,"data":{"error":...}}` |
| `--plain` | 去颜色与装饰，适合管道 |
| `--no-color` / `--color` | 强制颜色开关 |
| `--lang zh\|en` | 语言；默认跟随 `LANG`/`LC_ALL`，中文环境中文 |
| `--socket PATH` | mt-hypervisor socket；默认 `$XDG_RUNTIME_DIR/mt-hypervisor/hypervisor.sock` |
| `--data-root DIR` | 配置根覆盖（测试隔离） |
| `--state-dir DIR` | daemon 状态目录（device-key / analytics.db） |
| `--offline` | 不连 daemon，只读本地文件 |
| `--yes` | 确认破坏性操作 |
| `--width N` | 表格宽度（默认 80 或 `COLUMNS`） |
| `--version` / `--help` | 版本 / 帮助 |

PIN 来源（用户管理类命令需要）：TTY 隐藏输入、`--pin-file FILE`、`--pin-stdin`。
**不接受 `--pin` 参数**（会泄漏到 `ps`/shell history）。

---

## system

| 命令 | 说明 | 示例 |
|---|---|---|
| `mtcli system status` | daemon、协议、k、outbox、MQTT 汇总 | `mtcli system status --json` |
| `mtcli system doctor` | 检查 socket、配置目录、用户库、analytics.db，输出 `[ok]/[fail]` | `mtcli system doctor` |
| `mtcli system version` | 版本与协议版本 | `mtcli system version` |

退出码：daemon 不在时 `system status` 返回 `4`。

## module

| 命令 | 语法 | 说明 |
|---|---|---|
| 列表 | `mtcli module list` | 读安装目录/开发树的 `manifest.json` |
| 详情 | `mtcli module show <id>` | 输出 manifest 字段 |
| 读数 | `mtcli module readings <id> [--record R] [--limit N] [--sparkline]` | 登录后读当前用户库；表格 + 可选块图 |
| 实时 | `mtcli module watch <id> [--interval S]` | TTY 下定时刷新（Ctrl-C 退出） |
| 注入 | `mtcli module inject <id> [--record R] [--count N]` | 调 `injectTestSamples`；需 `ORANGE_PI_ALLOW_SAMPLE_INJECT=1` |
| 导出 | `mtcli module export <id> --format csv\|jsonl [--out FILE]` | 导出当前用户该模块记录 |
| 动作 | `mtcli module action <id> <action>` | 需要真实模块连接；server 无硬件时返回 `6` 并提示 |

示例：

```bash
mtcli module readings 80 --record sample.environment --limit 20 --sparkline
mtcli module export 83 --format jsonl --out bp.jsonl
mtcli module inject 80 --count 12
```

## advice

| 命令 | 语法 | 说明 |
|---|---|---|
| 建议 | `mtcli advice show [--limit N]` | 读 daemon 聚合建议（需要 hello 会话） |
| 历史 | `mtcli advice history [--limit N]` | 同 `show`，显式命名 |
| 请求 | `mtcli advice request [--module ID]` | 触发一次建议 |
| 夜间 | `mtcli advice night [--enable\|--disable] [--start HH:MM] [--end HH:MM] [--users N]` | 读写夜间推理时段 |
| 模型 | `mtcli advice model [--set full\|fast]` | 查看/切换本地模型档位 |
| 云端 | `mtcli advice cloud [--enable\|--disable] [--interval MIN]` | 写 `advice/cloud/*` 设置 |

## user

| 命令 | 语法 | 说明 |
|---|---|---|
| 列表 | `mtcli user list` | 读 `users.json`（不需要 PIN） |
| 新建 | `mtcli user add <name> [--admin] [--actor UID]` | 需要 PIN；输出一次性恢复码 |
| 删除 | `mtcli user remove <uid> [--name NAME]` | 需要管理员 PIN + 目标显示名精确匹配 |
| 禁用 | `mtcli user disable <uid>` | 需要 PIN |
| 启用 | `mtcli user enable <uid>` | 需要 PIN |
| 改名 | `mtcli user rename <uid> <name>` | 仅本人；需要 PIN |
| 登录 | `mtcli user login <uid>` | 验证 PIN 并打开用户库（仅供本次命令） |
| 访客 | `mtcli user guest` | 创建临时访客会话（不落盘） |

PIN 输入示例：

```bash
mtcli user add "实验室 06" --admin --actor <管理员uid> --pin-stdin < pin.txt
mtcli user remove <uid> --name "临时用户" --pin-file ~/.config/mtcli-admin.pin
```

## privacy / network

| 命令 | 语法 | 说明 |
|---|---|---|
| 查看 | `mtcli privacy get` | 三个开关 |
| 设置 | `mtcli privacy set personalization\|group-analytics\|l1-out on\|off` | 写当前用户 `privacy.ini` |
| 删除 | `mtcli privacy delete --yes` | 经 daemon 删除聚合数据 |
| 联网 | `mtcli network permissions` | 8 通道放行状态 |
| 联网 | `mtcli network permissions set <channel> on\|off` | 改 `network-policy.json` 并触发 reload |

## report

| 命令 | 语法 | 说明 |
|---|---|---|
| 状态 | `mtcli report status` | outbox 待发/已发/失败、MQTT 状态 |
| 触发 | `mtcli report now` | 触发一次 `report.now` |
| 重发 | `mtcli report outbox retry` | 重发失败项（需要 daemon 支持时） |

## settings / data / diag

| 命令 | 语法 | 说明 |
|---|---|---|
| 列出 | `mtcli settings list [--prefix K]` | 读 `OrangePiTerminal.conf` |
| 读 | `mtcli settings get <key>` | 不存在返回 `6` |
| 写 | `mtcli settings set <key> <value>` | 写失败返回 `7` |
| 导出 | `mtcli data export --out FILE [--user UID]` | 当前用户全部模块记录 |
| 清理 | `mtcli data prune --days N --yes` | 按保留期清理 |
| 诊断 | `mtcli diag ping` / `mtcli diag ipc` | IPC 连通性 / 方法清单 |
| 日志 | `mtcli diag logs [--lines N]` | 最近日志（journald 或文件） |
| REPL | `mtcli shell` | 仅 TTY；`:q` 退出，`:h` 帮助 |

## demo（假模块/假数据）

| 命令 | 语法 | 说明 |
|---|---|---|
| 服务 | `mtcli demo serve [--pace real\|fast] [--users N] [--pin PIN] [--force]` | 内嵌注入循环；real=30 s/record，fast=1 s/record |
| 状态 | `mtcli demo status` | 读 `/run/mtcli-demo/state.json` |
| 启停 | `mtcli demo start` / `mtcli demo stop` | 控制 `orpi-demo.service` |

覆盖模块：80 花盆、83 血压、81 围界、131 相机、130 计数器；检测到真实模块时退让（`--force` 强制）。

## 输出约定

- 人读：`┌─┬─┐` 表格（`--plain` 用 `-+-`）；`─` 分隔线；键值对齐。
- 块图：`▁▂▃▄▅▆▇█`；`TERM=dumb` 或 `--plain` 降级为 ` .:-=+*#%@`。
- JSON：`{"schema":"mtcli.v1","command":"<domain.verb>","data":{...}}`；
  `advice`/`telemetry`/`manifest` 字段沿用 `contracts/` 原名。
- 错误：stderr 输出 `code: message`，退出码见文首。

## 已知限制

- `module action` 需要真实模块连接；server 无硬件时返回 `6`。
- `module watch` 只在 TTY 下刷新；管道输出退化为一次性列表。
- `advice history` 读 daemon 聚合库，与 GUI 的「本机建议历史」口径不同（后者在用户库）。
- 用户管理写操作会短暂打开用户库；与 GUI 同时操作时以文件锁为准，冲突返回 `7`。
