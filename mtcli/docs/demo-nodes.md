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

- 端 → 边：两台 daemon 均通过 MQTT TLS1.3 发布 `orpi/v1/<device>/telemetry`，
  载荷含 13 个指标、`k=5`、`n_subjects=5`、`n_samples=6`，窗口 5 分钟。
- 边侧入库：edge-api 的 MQTT 消费此前拒收，原因是端 telemetry 的 `edge_id` 为默认
  `local-edge`，边要求 `edge-lab-01`（`EDGE_MISMATCH`）。daemon 启动参数需带
  `--edge-id edge-lab-01`。
- 已知未闭环：Qt 6.5.3 在 glibc ≥2.38 的 QJson 崩溃（已用 chroot 绕过）；
  板子 `mtcli module inject` 的 PIN 与 demo 用户不一致（用户库 PIN 需对齐）；
  `orpi-demo.service` 尚未装到板子（当前手工启动）。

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
