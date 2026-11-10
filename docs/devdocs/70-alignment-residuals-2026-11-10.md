# HyperVisor §4.1/§4.2 残余修复（2026-11-10 第六轮）

> 收尾 67/68/69 留下的四项：payload 复核、单调时钟、可共享 device-key、
> `mt-hypervisor` 路径迁移。模型层仍未动。

## 1. payload 复核（§4.2 第 1 条）

`record` 在落库前对 `payload` 再做一次校验，不信任宿主：

- 必须是扁平对象：字段数 ≤32、键长 ≤64；
- 值只允许 number / bool / string / null；**禁止嵌套对象与数组**；
- number 必须有限（拒绝 NaN/Inf）；string ≤512 字节；
- 已知记录加必填与范围：
  - `measurement.blood_pressure`：`systolic`、`diastolic` 必填且 20–300；
  - `pulse` 可选，20–250；
- 其它记录只做基础校验（前向兼容新模块）。

失败统一 `INVALID_ARGUMENT`，错误信息指出字段。

## 2. 单调时钟（§4.8）

- `HypervisorEngine::currentTimeMs()` 以 `std::chrono::steady_clock` 为基准，
  用墙钟校准一次（`wallBase + (mono - monoBase)`）；
- 墙钟与单调投影偏差 >60 s（NTP 大跳/手动改时间）时，**按单调继续推进**，
  `clockJumps_++`，窗口/冷却/基线不受跳变影响；
- `HypervisorServer` 不再直接取 `QDateTime::currentMSecsSinceEpoch()`，改用
  `engine_->currentTimeMs()`；
- `health.clock = {source:"steady_clock", jumps:N}`。

记录自带 `recorded_at` 仍是墙钟（用户可见时间），窗口判断用它和校准后 now 比较；
两者都来自同一校准源，不会互相漂移。

## 3. 可共享 device-key（§4.1 系统级签名前置）

- `DeviceIdentity::deviceKey()`（HMAC(device_salt, "orpi-hv-device-key-v1")）派生值
  写到 `<state-dir>/device-key`，64 字符 hex，权限 **0640**；
- 系统级（root）额外 `chown root:orpi-hypervisor`，宿主用户在组内即可读；
- daemon 启动/`configureIdentity` 后写；写失败只告警，不阻塞启动；
- 宿主 `HypervisorClient::ensureIdentity()` 读取顺序：
  1. `ORANGE_PI_HV_DEVICE_KEY_FILE`；
  2. `/var/lib/orpi-hypervisor/device-key`（系统级共享）；
  3. `<state-dir>/device-key`（用户级同 uid）；
  4. 本地 device-salt 派生（兼容旧部署）；
- 读到后用于 `hello` 签名；仍保留 `--require-hello-sig` 开关。

> 系统级强制签名仍**未开启**：需要宿主用户重新登录使 `orpi-hypervisor` 组生效，
> 否则系统级 socket 连接会被拒。本轮只把"宿主能拿到同一份 key"这件事打通。

## 4. `mt-hypervisor` 路径迁移（§4.1）

| 项 | 旧 | 新 |
|---|---|---|
| 系统 socket | `/run/orpi-hypervisor/hypervisord.sock` | `/run/mt-hypervisor/hypervisor.sock` |
| 用户 socket | `$XDG_RUNTIME_DIR/orpi-hypervisor.sock` | `$XDG_RUNTIME_DIR/mt-hypervisor/hypervisor.sock` |
| 用户服务 | `hypervisord.user.service` | 同名（单元名暂不迁移，避免打断现有 user session） |
| 宿主探测 | 只认旧路径 | 新路径优先，旧路径回退（`legacySocketPathForUid`） |

- `packaging/hypervisord.socket`、`hypervisord.user.socket`、`hypervisord.service`
  （`RuntimeDirectory=mt-hypervisor`）已更新；
- 系统级单元已安装到 `/etc/systemd/system/`，但保持 **disabled**（组权限前置未满足）；
- 用户级已迁移并实测：`systemctl --user is-active hypervisord.user.socket` → active，
  socket `srw------- yuanzingo yuanzingo .../mt-hypervisor/hypervisor.sock`。

### 用户级单元的另一个修复

`hypervisord.user.service` 的 `ProtectHome=read-only` 之前只放行
`~/.local/share/orange-pi-terminal/hypervisor`，导致 daemon 无法写
`~/.local/state/orange-pi-terminal/` 下的 `device-salt`/`device-key`/`analytics.db`。
现 `ReadWritePaths` 同时放行该 state 目录。

## 5. 验证

```sh
.orpi-test-build/hypervisor_test              # 38/38
.orpi-test-build/hypervisor_integration_test  # 7/7
bash build_scripts/test_all.sh                # 全量
```

新增用例：

- `recordPayloadIsRevalidated`：嵌套对象、缺字段、越界、超长字符串全部拒绝，合法载荷通过；
- `healthReportsMonotonicClock`：`clock.source=steady_clock`、`jumps=0`；
- `deviceKeyFileRoundTrips`：写/读往返、0640 权限、用文件 key 签 hello 且换 uid 验签失败。

真实验证：

- 用户级 daemon：`health.clock={jumps:0,source:"steady_clock"}`、`analytics.ready=true`；
- 用 `~/.local/state/orange-pi-terminal/device-key` 现算签名发 `hello` →
  `ok=true, signed=true, session` 回显一致；
- `device-key` 权限 `-rw-r-----`。

全量 CTest：**81/82 直接通过**；`ui_highdpi_touch` 在并行负载下两次分别报
`Missing visible Y-rotated/blurred card previews`、`Settings touch vertical scroll failed`，
单独重跑通过（已知 flaky，与本次 IPC/DB 改动无关）。
