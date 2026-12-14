# mtcli — 端边云终端的纯文本命令行

`mtcli` 是 Pi Terminal 的非图形版本：在**没有 QML / Quick / WebEngine / VLC / X11** 的
server 版 Linux 上，用纯文本管理用户、模块数据、建议、隐私与上报。

- 设计：[DESIGN.md](DESIGN.md)
- 协议：复用 `mt-hypervisor` 的 UNIX socket IPC（`orpi.hv.ipc.v1`）
- 构建：`TERMINAL_BUILD_GUI=OFF` 时只依赖 Qt Core/Gui/Network/Concurrent/StateMachine/Bluetooth/SerialPort

## 构建

```bash
cmake -S pi_terminal -B build-cli \
      -DTERMINAL_BUILD_GUI=OFF \
      -DCMAKE_PREFIX_PATH=/opt/Qt/6.5.3/gcc_64
cmake --build build-cli --target mtcli -j8
```

产物：`build-cli/mtcli/mtcli`。

> Qt 必须 ≥ 6.5（项目基线 6.5.3）；Debian 12 自带 6.4.2 不满足。

## 使用

```bash
mtcli system status           # daemon / outbox / MQTT 汇总
mtcli system doctor           # 检查 socket、配置、用户库、analytics.db
mtcli module list             # 模块清单（读 manifest）
mtcli module show <id>
mtcli advice show             # 最近建议（需要 hello 会话）
mtcli user list
mtcli privacy get
mtcli privacy set group-analytics on
mtcli network permissions
mtcli report status
mtcli report now              # 触发上报
mtcli diag ping
mtcli shell                   # 交互式 REPL（仅 TTY）
```

全局选项：`--json`、`--plain`、`--no-color`、`--lang zh|en`、`--socket PATH`、
`--data-root DIR`、`--state-dir DIR`、`--offline`、`--yes`、`--help`、`--version`。

退出码：`0` 成功，`2` 用法错误，`4` daemon 不可用，`5` 鉴权/会话失败，
`6` 数据不存在，`7` 冲突/忙碌，`8` 协议不兼容。

## 与 GUI 的关系

- 默认共用 GUI 的 XDG 路径（`~/.config/ModularTerminal/OrangePiTerminal`、
  `~/.local/share/...`），所以看到的是同一批用户与设置。
- `--offline` 时不连 daemon，只读本地文件。
- 会话由 `device-key` 与 `hello` 签名建立；设备密钥文件权限 0640（组 `mt-hypervisor`）。

## 假模块与假数据（server 无硬件）

`mtcli demo serve` 不接 PTY 假桥、不跑 mock_module：按各模块 manifest 的
`data_schema` 直接往当前用户加密库写记录，并转发给 mt-hypervisor。

```bash
mtcli demo serve --pace real --users 5   # 真机节奏：30 s/record，5 用户轮换
mtcli demo serve --pace fast --users 5   # 演示：1 s/record
mtcli demo status                        # 读 /run/mtcli-demo/state.json
mtcli demo start|stop                    # 控制 orpi-demo.service
```

- 覆盖模块：80 花盆、83 血压、81 围界、131 相机、130 计数器；缺 manifest 的模块会跳过。
- 检测到真实模块（`ORANGE_PI_CONTROL_DEVICE` 或 `/dev/ttyACM*`）时自动退让，`--force` 可强制。
- 开机默认：安装 `mtcli/packaging/orpi-demo.service` 后 `systemctl enable --now orpi-demo.service`。

## 测试

```bash
bash mtcli/tests/smoke.sh build-cli/mtcli/mtcli
```

CI：`.github/workflows/mtcli.yml`（无 GUI job）。

## 命令参考

完整命令表见 [COMMANDS.md](COMMANDS.md)。当前已覆盖：

- `system status|doctor|version`
- `module list|show|readings|watch|inject|export|action`
- `advice show|history|request|night|model|cloud`
- `user list|add|remove|disable|enable|rename|login|guest`
- `privacy get|set|delete`
- `network permissions|permissions set`
- `report status|now|outbox retry`
- `settings list|get|set`
- `data export|prune`
- `diag ping|ipc|logs`
- `demo serve|status|start|stop`
- `shell`

## 已知限制

- `module action` 需要真实模块连接，server 无硬件时返回 6。
- `module watch` 只在 TTY 下循环刷新。
- `user enable` 暂无接口（`UserService` 没有 enable），返回 6 并提示用 GUI。
- `advice history` 读 daemon 聚合库，与 GUI 的「本机建议历史」口径不同。
