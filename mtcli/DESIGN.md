# mtcli — 端边云终端命令行（设计）

> 状态：设计定稿，待实现。
> 目标：在无图形框架的 server 版 Linux 上，用纯文本覆盖 Pi Terminal 的非图形核心功能。
> 分支：`pr/mtcli`（基于 `origin/main`，只含本 PR 增量）。

## 1. 目标与非目标

**目标**

- 单二进制 `mtcli`，不依赖 QML/Quick/WebEngine/VLC/GStreamer/X11/Wayland。
- 覆盖六域：用户与鉴权、模块与数据、智能建议、隐私与联网权限、上报与 outbox、设置与诊断。
- 默认可读人读输出；`--json` 对齐 `contracts/`；`--plain` 去装饰。
- 图形类信息用文本化呈现：Unicode 块图、ASCII 条形图、表格、卡片。
- 中英双语，跟随 `LANG`，默认中文。

**非目标**

- 浏览器（QtWebEngine）、视频/电视（GStreamer/VLC）、桌宠、桌面壳、画图渲染。
  这些在 `mtcli system status` 中标注「GUI-only（CLI 不支持）」。
- 边/云服务端实现（不在本仓库）；`mtcli` 只做端侧配置与状态呈现。
- 像素级还原 GUI 布局。

## 2. 进程与数据模型

```
mtcli ──(Unix socket IPC)──> mt-hypervisor (systemd 常驻)
  │                                │
  ├──(--offline 只读)──> 用户库/analytics.db/配置
  └──(用户管理/登录)──> terminal_core_base 内嵌引擎（同一进程）
```

| 模式 | 触发 | 能力 |
|---|---|---|
| 在线 | 默认，socket 可用 | 全部命令 |
| 离线 | `--offline` 或 socket 不存在 | 只读查询 + 用户管理（写库）+ 配置读写 |

- **数据目录**：与 GUI 共用 XDG 路径；`--data-root` 覆盖（测试隔离）。
- **并发**：写库沿用 GUI 的锁语义；用户管理写 `users.json` 时加 `O_EXCL` 锁，冲突报 `E_BUSY`。
- **版本**：IPC `schema=orpi.hv.ipc.v1`；版本不匹配报 `E_PROTOCOL` 并提示升级。

## 3. 命令树

全局选项：

```
mtcli [--json|--plain] [--no-color|--color=auto|always|never]
      [--lang zh|en] [--data-root DIR] [--socket PATH] [--offline]
      [--pin-file FILE|--pin-stdin] [--yes] [--width N] [--verbose|--quiet]
      [--version] [--help]
```

### 3.1 system

| 命令 | 说明 | 输出 |
|---|---|---|
| `mtcli system status` | daemon、用户、模块、建议、outbox、边/云连接汇总 | 卡片 + 表格 |
| `mtcli system doctor` | socket 权限、DB 密钥、依赖、配置、时钟 | `[ok]/[warn]/[fail]` 行 |
| `mtcli system version` | 版本、协议、Qt、构建时间 | 键值 |

### 3.2 module

| 命令 | 说明 |
|---|---|
| `mtcli module list` | 模块清单：id/名称/状态/最近读数/建议数 |
| `mtcli module show <id>` | 详情：描述、能力、KV、最新 1 条读数 |
| `mtcli module readings <id> [--metric M] [--hours N] [--sparkline]` | 历史读数表 + 块图 |
| `mtcli module watch <id> [--interval S]` | 实时刷新（TTY，Ctrl-C 退出） |
| `mtcli module inject <id> [--count N]` | 注入测试样本（等价 GUI「注入测试样本」） |
| `mtcli module action <id> <action>` | 模块动作（manifest 声明） |
| `mtcli module export <id> --format csv\|jsonl [--out FILE]` | 导出记录 |

### 3.3 advice

| 命令 | 说明 |
|---|---|
| `mtcli advice show [--limit N]` | 最近建议（文本/置信度/来源/时间） |
| `mtcli advice history [--limit N] [--offset N]` | 历史分页 |
| `mtcli advice request [--module <id>]` | 请求建议（本地/云端按设置） |
| `mtcli advice night` / `night set --start HH:MM --end HH:MM [--enable/--disable]` | 夜间时段 |
| `mtcli advice model [--set variant]` | 模型状态/切换 |
| `mtcli advice cloud [--enable/--disable] [--interval MIN]` | 云端开关与间隔 |

### 3.4 user

| 命令 | 说明 |
|---|---|
| `mtcli user list` | 用户列表（id/名称/管理员/禁用） |
| `mtcli user add <name> [--admin]` | 建用户（PIN 交互/文件/stdin） |
| `mtcli user remove <id> --yes` | 删除 |
| `mtcli user disable <id>` / `enable <id>` | 禁用/启用 |
| `mtcli user rename <id> <name>` | 改名 |
| `mtcli user login <id>` / `logout` / `guest` | 会话（REPL 内复用） |

### 3.5 privacy / network

| 命令 | 说明 |
|---|---|
| `mtcli privacy get` | 三开关状态 |
| `mtcli privacy set personalization\|group-analytics\|l1-out on\|off` | 写 `privacy.ini` |
| `mtcli privacy delete --yes` | 删除分析数据 |
| `mtcli network permissions` | 8 通道放行状态 |
| `mtcli network permissions set <channel> on\|off` | 改 `network-policy.json` 并 reload |

### 3.6 report

| 命令 | 说明 |
|---|---|
| `mtcli report now` | 触发 `report.now` |
| `mtcli report outbox [--limit N]` | outbox 列表/统计 |
| `mtcli report outbox retry` | 重发失败项 |
| `mtcli report status` | 边/云连接与最近上报时间 |

### 3.7 settings / data / diag

| 命令 | 说明 |
|---|---|
| `mtcli settings list [--prefix K]` | 列出已知键 |
| `mtcli settings get <key>` / `set <key> <value>` | 读写 `settings.ini`/`OrangePiTerminal.conf` |
| `mtcli data export --out FILE [--users U]` | 导出记录 |
| `mtcli data prune --days N` | 保留期清理 |
| `mtcli diag ping` | IPC 往返延迟 |
| `mtcli diag ipc` | 方法/能力清单 |
| `mtcli diag logs [--lines N]` | 最近日志（journald 或文件） |
| `mtcli shell` | REPL（仅 TTY） |

## 4. 输出层

- **人读**：表格用 `┌─┬─┐`，卡片用缩进 + 分隔线；宽度取 `--width`/`COLUMNS`/80。
- **块图**：`▁▂▃▄▅▆▇█`，按 5 分钟/小时聚合；`--ascii` 或 `TERM=dumb` 用 ` .:-=+*#%@`。
- **JSON**：`{"schema":"mtcli.v1","command":"module.list","data":{...}}`；`advice`/`telemetry` 字段直接复用 `contracts/` 定义。
- **颜色**：仅 TTY 且 `NO_COLOR` 未设；`--color=never` 强制关。
- **退出码**：`0` 成功；`2` 用法错误；`3` 超时；`4` daemon 不可用；`5` 权限/鉴权失败；`6` 数据不存在；`7` 冲突/忙碌；`8` 协议不兼容。

## 5. 安全

- PIN 只从 TTY（不回显）、`--pin-file`、stdin 读取；不接受 `--pin` 参数。
- 破坏性操作（`user remove`、`privacy delete`、`data prune`）必须 `--yes`。
- `--json` 输出中不包含 PIN、密钥、恢复码。
- 日志脱敏复用 `HypervisorTextFilter` 的规则。

## 6. 构建

- 主 `pi_terminal/CMakeLists.txt` 新增：
  ```cmake
  option(TERMINAL_BUILD_GUI "构建 GUI（QML 桌面与内置应用）" ON)
  option(TERMINAL_BUILD_CLI "构建 mtcli" ON)
  ```
- `TERMINAL_BUILD_GUI=OFF` 时只 find_package Core/Gui/Network/Concurrent/StateMachine/Bluetooth/SerialPort，
  跳过 VLC/Viper/modules/terminal_system/terminal_ui/terminal_music/flite/worker/tv_probe/主程序/GUI 测试。
- `mtcli` target：`qt_add_executable(mtcli ...)`，链 `terminal_core_base`，安装到 `${CMAKE_INSTALL_BINDIR}`。
- 纯 server 依赖：`qt6-base-dev qt6-connectivity-dev qt6-serialport-dev qt6-scxml-dev`（Qt ≥ 6.5）。

## 7. 测试

- 单元测试（QtTest）：输出层、i18n、参数解析、sparkline、JSON schema。
- 集成测试：起 `mt-hypervisor`（临时 socket/state-dir）+ `mock_bridge`/`mock_module`，跑 `module/advice/report` 命令。
- CI：无 GUI job（`TERMINAL_BUILD_GUI=OFF` + `QT_QPA_PLATFORM=offscreen`），只跑 mtcli 测试。

## 8. 交付

1. 旧 PR（`pr/xiaotian-fw-bridge-fixes`）先合入 main。
2. `pr/mtcli` 基于 `origin/main` 只含本 PR 增量；单独 PR 给作者审核。
3. 含：代码、单测、集成测试、CI、README/`mtcli --help`、安装说明。
