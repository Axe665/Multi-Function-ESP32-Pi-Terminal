# 135 · 模块端到端打通：从「接不进来」到「已连接」

日期：2026-11-13 → 2026-11-14
范围：`pi_terminal`、桥板固件、模块固件（ESP-Modular-Terminal-Service）、Pi 系统部署

## 最终状态

```
Module session state: 80 pogo-device-test attached 检测到模块，Host 已完成唤醒确认
Module session state: 80 pogo-device-test connecting 正在连接模块
Module session state: 80 pogo-device-test downloading_package 正在通过数据链路接收插件包
Module session state: 80 pogo-device-test verifying_package 正在验证发布者签名
Module session state: 80 pogo-device-test loading_plugin 正在准备功能界面
Module session state: 80 pogo-device-test ready 模块已连接
Module data received: module_id= 80 instance= pogo-device-test transport= LAN payload_bytes= 308
```

桌面上模块卡片显示「已连接」，顶部「1 个模块已接入」；点开是完整的
「智能盆栽 · 环境看板」页面，温度 25.2 °C / 湿度 55.9 %RH / 光照 1 lux /
气压 1012.9 hPa 实时刷新，与模块串口读数一致。

`business data rejected`、`STORAGE_UNAVAILABLE`、`contact_detached` 在稳定运行
期间计数均为 **0**。

## 这次修了什么

按链路自下而上，每一层都曾是阻塞点。

### 1. 桥板 attach 缺 p0-control-v1 字段（见 133）

`PbrControl::validate` 要求 `schema`/`key_id`/32-hex `boot_id`/`session_id`/
`slot_id`/`binding_generation`，桥板只注入 `bridge_id` + `boot_id4` + `ttl_ms`，
整条事件判 `INVALID_MESSAGE` 静默丢弃。固件由 `pbr_send_frame` 统一注入，
`boot_id` 左对齐补零到 32 hex（前 8 位仍与 `hello_resp` 的 `boot_id4` 一致）。

### 2. 模块 LAN 数据面是裸 TCP（见 134）

Pi 端按 §0.8.1 要求证书固定，模块给不出指纹。新增
`module_data_service/module_data_tls.c`（mbedtls 服务端，握手失败即断开、
不回退明文），指纹经 `module_config.pin_sha256` 上报，Pi 侧首次登记。

### 3. 插件包 manifest 是旧版

`ModuleManager::verifyManifest` 要求 v3（`platform_api=2`、`network_api`、
`data_schema`），而嵌入固件的 `smart-planter-3.0.0` 包是 2026-11-09 构建的旧
manifest。仓库里的 `module-devkit/examples/smart-planter/manifest.json` 其实
早就是 v3——**是嵌入产物旧了**。用新 manifest 重新打包并签名：

```sh
# 在 Pi 上做，签名私钥不出机器
cd /tmp/pkg && mkdir src && tar --zstd -xf embedded_package.tar.zst -C src
cp manifest.json src/manifest.json
python3 /opt/orange-pi-terminal/libexec/orange-pi-terminal/package_tool.py build \
  src out /home/raspberrypi/pi_debug/complex_qml_20261009/signing/private.pem aarch64
# out/package.{json,tar.zst} → 模块工程 main/embedded_package.{json,tar.zst}
```

签名私钥必须用 Pi 上那把（`~/pi_debug/complex_qml_20261009/signing/private.pem`），
仓库里的 `pi_terminal/.desktop/keys/private.pem` 是**另一把**，用它签的包
Pi 侧验不过。

### 4. 模块 `.so` 的 ABI 不是 3

`PI_MODULE_API_VERSION` 已升到 3，11-09 的 `.so` 还是旧版，worker 直接
`ABI_VERSION_MISMATCH`。重新交叉编译：

```sh
source toolchain/qt-6.5.3-aarch64/cross-build/env.sh       # 必须先 source，
                                                            # 管道会把它丢进子 shell
cmake -S module-devkit/examples/smart-planter -B /tmp/sp-build -G Ninja \
  -DMODULE_SDK_DIR="$PWD/module-devkit/sdk" \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/toolchain/qt-6.5.3-aarch64/cross-build/toolchain-pi653.cmake"
cmake --build /tmp/sp-build --parallel 8
python3 module-devkit/module_devkit.py stage module-devkit/examples/smart-planter \
  /tmp/sp-build /tmp/sp-pkg --arch aarch64
```

`env.sh` 需要 `ORPI_SYSROOT` / `ORPI_QT_PREFIX` / `ORPI_HOST_QT` / `ORPI_CROSS_PREFIX`
/ `ORPI_STUB`，缺任何一个 cmake 都会报 `CMAKE_CXX_COMPILER not set`。

### 5. 模块 worker 起不来（Qt 版本）

```
/usr/libexec/orange-pi-terminal/module_worker: /lib/aarch64-linux-gnu/libQt6Core.so.6:
  version `Qt_6.5' not found
```

`/opt` 布局把 Qt 6.5.3 装在 `/opt/orange-pi-terminal/qt`，只有
`/usr/bin/orange-pi-terminal` 这个 wrapper 设了 `LD_LIBRARY_PATH`；worker 由
systemd 直接 exec，没有这份环境。宿主看到的是
`worker start failed: QLocalSocket::connectToServer: Invalid name`。

drop-in `orange-pi-worker@.service.d/10-qt-runtime.conf`：

```ini
[Service]
Environment=LD_LIBRARY_PATH=/opt/orange-pi-terminal/lib/orange-pi-terminal:/opt/orange-pi-terminal/lib:/opt/orange-pi-terminal/qt/lib
```

`orange-pi-net-proxy.service` 是同样的原因，同样加一份。

### 6. file-daemon 没有 token 文件

Pi 上的 unit 是旧版，缺仓库里的 `RuntimeDirectory` 与 `ExecStartPre`，token
从来没人生成，daemon 以 `cannot read token file` 退出 2。补 drop-in
`orange-pi-file-daemon.service.d/20-token-bootstrap.conf`：

```ini
[Service]
ExecStartPre=/bin/sh -c 'test -s /run/user/1000/orange-pi-file.token || head -c 32 /dev/urandom | od -An -tx1 | tr -d -c "0-9a-f" > /run/user/1000/orange-pi-file.token'
```

**坑**：不要写 `tr -d " \n"`。systemd 会把 `\n` 展开成真换行，命令被截断，
只留下一个 0 字节文件，daemon 随后报 `--token-file is required`。
`tr -d -c "0-9a-f"` 只保留十六进制字符，不需要任何转义。

### 7. net-proxy 与内置代理抢端口

应用在检测不到 systemd 代理时会自己起一个内置代理，占住 34001-34007。
必须先停应用、起 `orange-pi-net-proxy`、再起应用，后者检测到代理已存在就
不再起内置的。

### 8. 服务带着 `--demo` 跑

`99-exec-usr-bin.conf` 里是
`ExecStart=... --config ... --demo`。`TerminalApplication` 的 demo 分支把
`hotspotLeaseRequested` 直接虚拟满足（`hotspotLeaseReady(instance, true)`），
**根本不调 `nmcli`**，`pi-module-ap` 永远不会激活，模块连不上热点。
去掉 `--demo`。

### 9. 登录后模块会话不重绑（产品缺陷）

模块常常在用户登录**之前**就 attach（桥板一直在发）。`beginAttach()` 那时拿到
空 `userId`，`LaneGate::attached()` 恒为 false，此后所有业务数据都被判
`no active session`。而 `setActiveUserId()` 只做 `invalidateAll()`，不重绑，
登录后也恢复不了。

修 `ConnectionManager::setActiveUserId()`：空 → 非空时重新 `beginAttach()`
并对仍存活的 lane 补一次 `markAuthenticated()`——TLS/BLE 的链路认证没有失效，
失效的只是用户归属。

### 10. 未登录被打成 error（产品缺陷）

`receive()` 里 lane gate 拒绝时把 `RejectedNoSession` 映射成
`STORAGE_UNAVAILABLE` 并 `state(s, "error", ...)`。而状态机的 `error` 只能经
`connecting` 复出，用户登录后也回不到 `ready`，卡片永远是「连接失败」。

未登录不是错误：改为只记警告，等下一条数据在重绑后自然放行；只有安全层拒绝
（指纹不匹配、挑战失败）才报 `TRANSPORT_SECURITY_REQUIRED`。

### 11. DET 抖动误报 detach

桥板用单根 `POGO_PIN_DET` 判附着，实机上这根线接触不良，一抖就
`s_module_config_valid = false` 并补发 `detach`，Pi 侧会话反复进
`contact_detached`。

改为：LinkIt 明确处于 wired 运行态（`LINKIT_FLOW_S4_DUAL_MODE_RUNTIME`）时
模块一定在位，`contact_present = det_low || linkit_wired`。真拔出会让 LinkIt
掉线，wired 也随之消失。

## 部署前提（Pi 侧配置，不在代码里）

除了代码，Pi 上还需要这些系统配置才完整：

| 项 | 值 |
|---|---|
| polkit 策略 | `pi-stage653/usr/share/polkit-1/actions/com.orangepi.terminal.network-policy.policy` → `/usr/share/polkit-1/actions/` |
| net-proxy 策略引导 | `10-policy-bootstrap.conf`（已有，写空策略避免 reload 提前 return） |
| worker / net-proxy Qt 路径 | `10-qt-runtime.conf`（见第 5 条） |
| file-daemon token | `20-token-bootstrap.conf`（见第 6 条） |
| 免密 sudo | `orange-pi-net-proxy` 走 `sudo -n nmcli`，需 sudoers 放行 |
| 自动信任 | 无人值守时 `ORANGE_PI_AUTO_TRUST=1`（跳过首次信任弹窗，签名与指纹照验） |

登录：`ORANGE_PI_AUTO_LOGIN=<pin>` 可用第一个用户自动登录；没有 PIN 时
UI 左下角「访客登录」同样能建立会话（`SessionManager::beginGuest()`）。

## 验证方式

```sh
# 应用侧
grep -a "Module session" /tmp/term.log | tail
# 期望最后一条：ready 模块已连接

# 系统服务
systemctl is-active orange-pi-net-proxy orange-pi-file-daemon \
  orange-pi-worker@pogodevicetest.service      # 三个都 active

# 反向断言（稳定运行时必须为 0）
grep -ac "business data rejected\|STORAGE_UNAVAILABLE\|contact_detached" /tmp/term.log
```

## 遗留

- `module_worker` 的 socket 名由 `safeToken()` 生成，会把 `pogo-device-test`
  里的 `-` 去掉，得到 `pogodevicetest`。两侧一致所以能工作，但与实例名不再
  直观对应，排查时容易找错 unit。
- Pi 3B 上模块页首次打开有约 1-2 秒白屏（插件包 52 KB 解压 + QML 编译）。
- 触点信号仍是单根线，本次只是让它的抖动不再破坏会话；硬件层建议加 RC 去抖。

> 其中「内置代理占住 34001-34007」已被 `pi_terminal/src/net/NetChannels.h` 的 8 条通道 34001–34008（新增 `pet`）取代；「模块 LAN 数据面是裸 TCP」只是本轮的诊断，现为 TLS 1.2+ 的 4580 服务端 + `pin_sha256`（2026-12-06 复核）。
