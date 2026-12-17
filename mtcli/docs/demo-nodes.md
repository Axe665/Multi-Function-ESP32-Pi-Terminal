# 演示机部署记录（rock64 / pine64）

> 本文件记录局域网内两台 aarch64 演示机的部署方式、边服务信息与验证结果。
> **安全提示**：本文只保留内网地址、设备名与运维步骤，不记录登录口令或管理员 PIN；现场凭据从受控记录获取，交付前必须轮换。历史提交中的旧值不等于已清理，仓库清洗也不替代凭据轮换。

## 1. 两台演示机

| 项 | 一号机 | 二号机 |
|---|---|---|
| 主机名 | `rock64` | `pine64` |
| 地址 | `192.168.31.106/24`（WiFi） | `192.168.31.52/24`（WiFi） |
| 登录 | `root`（口令见现场记录） | `root`（口令见现场记录） |
| 硬件 | Rock64（4 核 aarch64，1.9 GB RAM，15 GB SD） | Pine64（4 核 aarch64，1.9 GB RAM，15 GB SD） |
| 系统 | Armbian 26.11.7 noble（Ubuntu 24.04，glibc 2.39） | Armbian 26.11.0-trunk resolute（glibc 2.43） |
| 设备 ID / 证书 CN | `rock64-01` | `pine64-01` |
| 角色 | 一号演示机（端） | 二号演示机（端） |

## 2. 边服务机（本机）

| 项 | 值 |
|---|---|
| 地址 | `192.168.31.71/24`（wlan0） |
| 代码 | `/home/yuanzingo/文档/deepseek-harness/default-workspace/edge-repo` |
| 端口 | `8001` API / `8443` mTLS 建议 / `8444` 配对 / `18883` MQTT |
| 边 ID | `edge-lab-01` |
| 单元 | `systemd --user`：`edge-api`、`edge-model-https`、`edge-pair-https`、`mt-broker` |

## 3. 部署方式

两台机器相同：

1. 本机交叉编译（clang + Debian 12 sysroot）：
   ```bash
   export ORPI_SYSROOT=$PWD/dist/sdk/pi-sysroot
   export ORPI_QT_PREFIX=$PWD/dist/sdk/orpi-qt653-aarch64-dev
   export ORPI_HOST_QT=$PWD/dist/sdk/orpi-host-qt-6.5.3-gcc_64
   cmake -S pi_terminal -B build-aarch64-mtcli-clang \
     -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-aarch64-clang.cmake \
     -DTERMINAL_BUILD_GUI=OFF -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=Release
   cmake --build build-aarch64-mtcli-clang --target mtcli hypervisord -j8
   ```
2. 板子上准备 `/opt/qt653-arm64`（Qt 6.5.3 运行时）、`/opt/orange-pi-terminal/{bin,lib}`、
   ICU 72、SQLCipher、mbedTLS、`libterminal_i18n.so`。
3. **Debian 12 chroot**（关键）：板子 glibc ≥2.38 时 Qt 6.5.3 的 QJson 会崩，
   在 `/opt/debian12` 建 bookworm chroot，bind mount `/opt`、`/etc/orpi-demo`、
   `/root/.config`、`/root/.local/state`、`/run` 后运行。
4. 配对：`mtcli edge autopair`（取码 → CSR → redeem → 证书落 `/etc/orpi-demo/`）。
5. 启动：`mt-hypervisor --device-id <id> --edge-id edge-lab-01 --mqtt-* ...`
   + `mtcli demo serve --pace fast --users 5`。

### 网络说明（重要）

实验室 AP 开启了客户端隔离：板子能 ping 通本机，但 TCP 到 `8001/8444/18883` 全部被拒。
当前用**反向 SSH 隧道**打通（本机 → 板子 `-R 8001/8443/8444/18883`），
板子侧 `edge-endpoint` 指向 `127.0.0.1`。演示现场若换手机热点，建议同样做法或关闭 AP 隔离。

## 4. 验证结果

- **一号机（rock64-01）已打通**：daemon 通过 MQTT TLS1.3 发布
  `orpi/v1/rock64-01/telemetry`，载荷 13 个指标、`k=5`、`n_subjects=5`、`n_samples=6`；
  边 `/api/v1/batches` 出现 `rock64-01 / 7abbd50a9455307f / 13`，`mqtt.received` 递增。
- **二号机（pine64-01）已打通**：配对成功（证书剩余 364 天）、daemon 稳定、
  MQTT TLS 建链成功；`/api/v1/batches` 出现 `pine64-01 / a6f72b2768caa6e9 / 13`。
  首个窗口因 `k_too_small` 被抑制，第二个窗口正常出端。
- 踩坑记录：
  1. 端 telemetry 的 `edge_id` 默认是 `local-edge`，边要求 `edge-lab-01`，
     否则 `INGEST: EDGE_MISMATCH`。daemon 必须带 `--edge-id edge-lab-01`。
  2. 模块 manifest 要装到板子 `/usr/lib/orange-pi-terminal/modules/`；
     chroot 里还要 `mount --bind` 这个目录，否则 `mtcli demo` 报“找不到模块 manifest”。
  3. Qt 6.5.3 在 glibc ≥2.38 的 QJson 解析崩溃（`QArrayData reallocate` → malloc corruption），
     用 Debian 12 chroot（glibc 2.36）绕过。
  4. 实验室 AP 客户端隔离：板子→本机 TCP 全拒，用反向 SSH 隧道（`ssh -R`）打通。
  5. `HypervisorServer::readClient` 的 use-after-free：socket `errorOccurred` 同步删除
     Client 后继续读 `client.buffer`；已改为 `Qt::QueuedConnection` + 幂等 drop + send 后校验。
- 已知未闭环：`mtcli module inject` 的 PIN 与板子用户库不一致；
  `orpi-demo.service` 尚未装到板子（当前手工启动）；headless deb 已拆分但未在本机构建验证。
- 边侧最新批次（验证时间约 19:04）：
  `pine64-01 a6f72b2768caa6e9 13`、`rock64-01 a2192e47e0e4390e 13`、`rock64-01 7abbd50a9455307f 13`。

## 4.5 开机自启（已配置）

- 板子：`/etc/systemd/system/orpi-demo.service`（oneshot，`WantedBy=multi-user.target`，已 enable）。
  `ExecStart=/usr/local/sbin/orpi-demo-start.sh`：挂载 Debian 12 chroot、证书缺失/快过期时
  自动 `mtcli edge autopair --force`，再拉起 `mt-hypervisor` 与 `mtcli demo serve --pace real`。
  设备身份读 `/etc/orpi-demo/device-id`（`rock64-01` / `pine64-01`），边 ID 读 `/etc/orpi-demo/edge-id`。
- 本机：`~/.config/systemd/user/orpi-tunnel-{rock64,pine64}.service`（已 enable --now）：
  免密 SSH 反向隧道 `-R 8001/8443/8444/18883`，`Restart=always`。
- 节奏：默认 `--pace real`（30 s/record、5 用户轮换）；要快速演示把 unit 里的
  `--pace real` 改成 `--pace fast` 后 `systemctl restart orpi-demo`。

## 4.6 边的状态语义（本次修复）

- `online`：最近 15 分钟有数据；`connected`：最近 30 分钟有心跳但无数据；`offline`：连心跳都没有。
- 数据过期告警不再把 `connected` 算成掉线（`edge/store.py` 的 `alert_feed` 跳过 connected），
  页面用「已连接 · 暂无数据」展示；只有真正 `offline` 才产生掉线告警。
- 接入页「发现的设备」补了 `link_state/online`（`edge/api.py` 的 `/discovery`），
  状态列显示 已配对 + 在线/已连接·暂无数据/离线，链路列不再把 `link=offline` 当链路类型。
- 左侧「待处理 / 最近建议」改为卡片内滚动（`web/src/views/Overview.vue` 的 `.list-scroll`）。
- 提交：`edge-repo` 本地 `883597f`（未推送）。

## 5. 运维命令

```bash
# 状态
ssh root@192.168.31.106 'chroot /opt/debian12 /bin/bash -c \
  "export LD_LIBRARY_PATH=/opt/qt653-arm64/lib:/opt/orange-pi-terminal/lib XDG_RUNTIME_DIR=/run/user/0; \
   /opt/orange-pi-terminal/bin/mtcli system status"'

# 重新配对
ssh root@192.168.31.106 'chroot /opt/debian12 /bin/bash -c \
  "export LD_LIBRARY_PATH=/opt/qt653-arm64/lib:/opt/orange-pi-terminal/lib; \
   /opt/orange-pi-terminal/bin/mtcli edge autopair --force"'
```

## 6. 安全备注

- 自动取码依赖边当前 `admin_token=open`，**仅适用于内网演示机**；生产必须给边加 token。
- 板子 root 口令为演示用固定口令，交付时应改。

## 7. 真 Pi（mt-3b-01）接入与发现修复

> 现场口令/PIN 在交付前必须改；本文不记录具体值。

| 项 | 值 |
|---|---|
| 主机名 | `raspberrypi` |
| 地址 | `192.168.77.1/24`（eth0 直连边 `192.168.77.2`） |
| 型号 | Raspberry Pi 3 Model B Rev 1.2 |
| 系统 | Debian 12 bookworm（aarch64，glibc 2.36） |
| 登录 | `raspberrypi`（口令见现场记录） |
| 管理员 PIN | 现场管理员 PIN（演示用 6 位，不写入仓库） |
| 设备 ID / 证书 CN | `mt-3b-01` |
| 端布局 | deb `/opt/orange-pi-terminal`，GUI 进程 `pi-module-terminal.service`（`systemd --user`） |
| MQTT daemon | `mt-hypervisor.service`（`systemd --user`），socket `/run/user/1000/mt-hypervisor/hypervisor.sock`，启动参数带 `--mqtt-host 192.168.77.2 --mqtt-port 18883 --mqtt-cert ~/pi_debug/.../edge-device.crt --mqtt-key ...` |
| 静态边兜底 | `/etc/orange-pi-terminal/edge.json`（`name=edge-lab-01`、`address=192.168.77.2`、`port=18883`、`api_port=8443`、`ca=dc2b4705269bda8e`） |

### 7.1 发现修复（旧 GUI 提示“未发现可见边”）

- 边广播正常：`avahi-browse -rpt _orpi-edge._tcp` 在 Pi 上能看到
  `edge-lab-01`（`192.168.77.2:8001`，TXT `ca_fp=dc2b4705269bda8e`）。
- 部署最新端（`BUILD_TESTING=OFF` 交叉编译）后，端侧 `EdgeDiscovery` 加诊断日志：
  被拒广播打印 `advertised ca_fp` 与 `trusted`；发现结束打印 `edges/rejected/trusted/error`。
- 验证：以管理员 PIN 登录 → 设置 → 网络 → 「边与云/连通性」→ 扫描局域网，
  显示「发现 1 个可配对设备」`edge-lab-01 192.168.77.2:18883`；点「配对此设备」输入边侧
  生成的配对码后 redeem 成功（`paired edge applied`，证书写入 `~/pi_debug/.../edge-device.crt/.key`）。
- 注意静态 `edge.json` 的 `port` 是 **MQTT** 端口，GUI 配对/HTTPS 用 `api_port`。

### 7.2 本次踩到的真坑：HTTPS 兜底把 MQTT 配置覆盖掉

- 写完 `/etc/orange-pi-terminal/edge.json` 后，新 `mt-hypervisor` 启动却一直不连 MQTT
  （日志 `outbox tick: host=`；`ss` 看不到 18883 连接），边只显示 broker 保留的旧 status。
- 根因：`main.cpp` 读到 `edge.json` 后调用 `setEdgeConfig()` 走 HTTPS 兜底，而
  `HypervisorEngine::setEdgeConfig()` 旧实现 `new` 一个空的 `OutboxSender::Config`
  再 `setConfig()`，把刚由 `setEdgeMqttConfig()` 设好的 `mqttHost`/主题/证书整组清空。
- 修复：`setEdgeConfig()` 从 `outboxSender_.config()` 出发只补 HTTPS 字段；
  `edge.json` 拼 HTTPS 兜底改用 `api_port`（`port` 是 MQTT 端口）。
- 验证：`mqtt connect: host=192.168.77.2 port=18883 tls=1` →
  `mqtt tls established: TLS1.3 mqtt.edge.local`，`/devices` 的 `status` 每 60 s 刷新。

### 7.3 状态语义（四态）与配对空窗

- `online`：15 分钟内有数据且心跳正常；`connected`：5 分钟内收到过心跳但无数据；
  `awaiting`：刚配对，既没心跳也没数据（显示「等待心跳」，**不是离线**）；
  `offline`：收到过心跳/数据但已超过 5 分钟没有心跳（只有它触发数据过期告警）。
- `link` 由端按「到边地址的实际出口」判定（`ip route get <mqtt-host>`）：真 Pi 实际走
  `eth0`，现在报 `ethernet`；旧实现按 `wlan0` 优先把热点误报成 `wifi`。
- 配对成功后 GUI 立即发 `edge.reconnect` → daemon 用新证书重连 MQTT 并补发 status，
  避免 60 s 心跳空窗期间显示离线。
- `status.agg`（enabled / k / emitted / suppressed / reason）解释“暂无数据”：
  `disabled` 聚合关闭、`k_too_small` 人数不足、`samples_too_small` 样本不足、
  `pending_too_small` 新增不足、`no_samples` 无样本、`ok` 正常出端。
- 真 Pi 当前：`mt-3b-01` 已配对、`connected`；`agg.enabled=true, k=1, reason=no_samples`
  （模块暂无样本）。`mt-hypervisor.service.d/98-agg-k.conf` 把 k 调成了 1（调试档），
  生产/演示正式跑建议删除该 drop-in 恢复 k=5。

### 7.4 运维提醒

- 若 `mt-hypervisor.service` 没在跑，GUI 的 `HypervisorClient` 会自己拉起一个**不带
  `--mqtt-*` 参数**的 hypervisor，导致 MQTT 不连；先 `systemctl --user restart mt-hypervisor.service`
  再重启 GUI，或保证 `mt-hypervisor.service` 常驻（它 `Restart=on-failure`）。
- 边性能：`overview` 冷启动从约 12.5 s 降到 0.13 s（批量 finding + 线程内 SQLCipher 连接复用 +
  告警缓存 key 修复），见 `edge-repo` 提交 `5e56ac6`。
