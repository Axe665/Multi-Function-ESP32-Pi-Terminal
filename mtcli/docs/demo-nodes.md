# 演示机部署记录（rock64 / pine64）

> 本文件记录局域网内两台 aarch64 演示机的部署方式、边服务信息与验证结果。
> **安全提示**：包含演示机 root 口令与边地址，仅限内网演示环境使用，不要带入公开仓库或生产环境。

## 1. 两台演示机

| 项 | 一号机 | 二号机 |
|---|---|---|
| 主机名 | `rock64` | `pine64` |
| 地址 | `192.168.31.106/24`（WiFi） | `192.168.31.52/24`（WiFi） |
| 登录 | `root` / `rock64` | `root` / `1145141919810` |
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
