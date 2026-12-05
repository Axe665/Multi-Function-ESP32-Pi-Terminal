# 桥板电量显示：补丁合并、Qt 6.5.3 交叉编译与树莓派部署（2026-11-12）

承接 `Pi-Terminal-battery-patch-20261112.tar.gz`（基线 `f838d7b` / 分支 `feat/bridge-battery`）。
本轮范围：**合并补丁 → Qt 6.5.3 交叉编译 → 网线 SSH 部署到树莓派并实测**。

## 1. 补丁合并

`git apply -3` 在 `b6e9792` 上干净应用（15 个文件，484 insertions）：

| 侧 | 文件 |
|---|---|
| ESP 桥板 | `max17043.c/h`（新增）、`main.c`、`bridge_pins.h`、`main/CMakeLists.txt` |
| Pi 传输 | `PbrControl::plaintextTelemetryEvent()`、`PogoControlTransport`（`ORANGE_PI_PBR_PLAINTEXT`） |
| Pi 核心 | `ConnectionManager::handleBatteryEvent` + `batteryReported`、`TerminalApplication` 接 `PowerStatus` |
| UI | `Main.qml` 的 `StatusDock.status` 优先 `powerStatus`、无值回落 sysfs |
| 测试 | `tests/bridge_battery_test.cpp`（10 例） |

本机验证：`bridge_battery_test` 10/10、`power_status_test` 7/7。

## 2. Qt 6.5.3 交叉编译

工具链来自 GitHub Release `sdk-v1`（`tools/fetch_artifacts.sh`，约 1.5 GB）：
Qt 6.5.3 aarch64 运行时 + 目标开发树 + host Qt + Pi sysroot。三件套解压到
`dist/sdk/{qt653-arm64,host-qt,pi-sysroot}` 后 `sdk/verify-sdk.sh` **11 项全过**。

实际踩到并修掉的四个问题：

1. **SDK 根路径**：`cross-build/env.sh` 的 `ORPI_SDK_ROOT` 默认是
   `toolchain/qt-6.5.3-aarch64/dist/sdk`，而包解压在仓库根 `dist/sdk`。在 toolchain
   目录建 `dist → ../../dist` 软链即可。
2. **host Qt 的 `bin/moc`**：`build-project.sh` 检查 `$ORPI_HOST_QT/bin/moc`，但 Qt 6
   把 moc/rcc 装在 `libexec/`。在 `dist/sdk/host-qt/bin/` 建 `moc`、`rcc`、
   `qmlcachegen` 软链。
3. **dev 树缺运行时目录**：CMake 的 Qt6Gui/Qt6Qml 插件 target 会引用
   `plugins/…so` 与 `qml/QtQuick/Pdf/…so`，dev 包不含这些。解压运行时包到
   `dist/runtime/orpi-qt653-pi3`，把 `plugins/qml/libexec/bin/resources/translations`
   软链进 dev 树。
4. **脚本相对路径**：`build-project.sh` 用 `$(dirname "$0")` 拼 toolchain 文件，
   相对路径调用时 cmake 在工程目录解析会失败；用绝对路径 `"$PWD/cross-build/build-project.sh"`。

产物：`pi-stage653/`（261 MB，aarch64），主程序含
`ORANGE_PI_PBR_PLAINTEXT`、`batteryReported`、`PbrControl::plaintextTelemetryEvent`。

## 3. 部署到树莓派

- 网络：网线直连，Pi `192.168.77.1`（Debian 12 / aarch64 / Qt 6.4.2 系统包 +
  `/opt/orange-pi-terminal/qt` 里的 6.5.3 运行时）。
- 同步：`rsync pi-stage653/ → pi@192.168.77.1:~/pi-stage653/`。
- 替换旧版本（用户已授权直接替换）：停用户服务 → 备份
  `/opt/orange-pi-terminal/bin/orange_pi_terminal → bin.bak-battery-<时间戳>` →
  覆盖 `bin/lib/libexec/share`。**先停服务再覆盖**，否则 `Text file busy`。
- 开关：`~/.config/systemd/user/pi-module-terminal.service.d/plaintext.conf`
  写入 `Environment=ORANGE_PI_PBR_PLAINTEXT=1`，`daemon-reload` 后重启用户服务。

## 4. 实测结果

| 项 | 结果 |
|---|---|
| 新二进制启动 | 用户服务 `active`，PID 运行，RSS 约 190 MB（渲染中会涨到 ~380 MB） |
| 窗口与渲染 | `xwininfo` 有 1024×600 窗口；日志出现 `statusDockBlur` 的 FBO 渲染；GL 走 VC4 V3D |
| 桥板枚举 | USB `1a86:55d3` → `/dev/ttyACM0`，by-id 链接与 unit 的 `ORANGE_PI_CONTROL_DEVICE` 一致 |
| 电量事件 | **gdb 断点命中 `ConnectionManager::handleBatteryEvent`** —— battery 事件已从桥板到达 Pi |
| 界面 | Wayland 截图（`grim`）显示状态栏电池区（当前电池欠压为 0%） |

> 注意：`import -window root` 在 Wayland/wlroots 下截出来是全黑，要用 `grim`
> 或抓具体窗口；这是截图工具问题，不是应用没渲染。

## 5. 遗留与注意

1. **桥板固件**：补丁只含 Pi 侧；本次桥板已能发 battery 事件，说明板上已是带
   MAX17043 的固件。若换回旧固件，Pi 侧会一直回落到 sysfs（显示 0%/未知）。
2. **明文通道的已知限制**（补丁 README §五）：只放行 `battery/bridge_status/pong`，
   `attach/detach/rfid_card` 被挡，烧了这份固件后**模块接入功能会失效**。
3. 无充电检测：桥板没有 PG/VBUS，`charging` 恒未知，`source` 只会是
   `battery` / `battery_low`。
4. 交叉产物不进库：`dist/sdk`、`dist/runtime`、`pi-stage*`、artifacts 分卷已加
   `.gitignore`；需要时用 `tools/fetch_artifacts.sh` 重新拉。

## 6. 握手超时（PBR handshake failed: timeout）的根因与修复

补丁部署后日志每 4 秒刷一条 `PBR handshake failed: timeout`，模块接入也挂住。

根因有两层：

1. **桥板固件从来没有 secure 握手实现**：仓库里（含 archive）搜不到任何
   X25519 / ChaCha20 / AEAD 代码，桥板只做明文 PBR1 帧。Pi 侧发起的
   `pbr-handshake-v1` 必然没有回应。
2. **Pi 侧的跳过逻辑被短路**：`startHandshake()` 里
   `if (authenticated_ || hsActive_) return;` 在 `ORPI_PBR_INSECURE_SKIP`
   检查之前，一旦 `hsActive_` 被置位就再也进不去跳过分支，计时器反复超时。

修复（`d9be9a0`）：

- 新增 `plaintextBridgeFromEnv()`，`ORANGE_PI_PBR_PLAINTEXT` 或
  `ORPI_PBR_INSECURE_SKIP` 任一存在即视为明文桥板。为什么不能只用后者：
  运行期实测 `getenv("ORPI_PBR_INSECURE_SKIP")` 返回 NULL（虽然
  `/proc/<pid>/environ` 里有），而 `ORANGE_PI_PBR_PLAINTEXT` 可靠可读。
- `startHandshake` 把明文判断提到最前；`handshakeTimeout`、`restartHandshake`
  同步兜底，避免残留计时器再触发。
- 读帧 / 发命令 / AEAD 封装的判据一并统一——否则 `authenticated_=true` 后
  明文业务帧会被 AEAD 校验当成坏帧丢弃（battery 事件就是这样丢的）。

实测：树莓派日志出现 `PBR handshake skipped (plaintext bridge)`，
`handshake failed` 计数 0；gdb 断点 `ConnectionManager::handleBatteryEvent` 命中。
模块接入走同一条明文业务通路（`authenticated_=true`），补丁白名单不再需要挡
attach。

> 真要让桥板支持 secure 握手，需要在 ESP 侧移植整套 PBR secure v1
> （X25519 + HKDF + AEAD + 握手状态机），协议代码在 `pi_terminal/src/protocol/`，
> 属于独立工作量；当前用 Pi 侧明文模式即可恢复接入，代价是明文（开发期）。
