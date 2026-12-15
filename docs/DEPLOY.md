# 部署引导（给下一台电脑的 AI / 运维）

本文说明如何在一台全新的 Linux 机器上从 clone 到可用。**正式交付产物是 deb**；
`build_scripts/deploy_pi.sh` 只用于没有 deb、需要手动安装的开发/实验场景。

> 当前统一布局：**所有可执行文件、库、脚本、模块根都在 `/opt/orange-pi-terminal`**
> （headless 在 `/opt/orange-pi-headless`）。`/usr` 只放系统集成文件：
> `/usr/bin/orange-pi-terminal` 入口 wrapper、systemd 单元、polkit、desktop、图标。
> 不再往 `/usr` 叠第二套可执行文件，也不再有 `/usr/libexec/orange-pi-terminal` 兼容链接。

## 0. 先选安装方式

| 场景 | 方式 | 目标发行版 |
|---|---|---|
| 正式安装 / 升级 / 卸载 | `debian/` 打出的 deb（`apt install ./xxx.deb`） | Debian 12 arm64（Pi）、Ubuntu 24.04 x86_64（开发机） |
| 没有 deb 的开发机、临时验证 | `build_scripts/deploy_pi.sh` | 本机需有 Qt 6.5.3；仍装到 `/opt` |
| 只编译 | CMake | Arch 也可，仅用于编译 |

两类安装不要叠在一起：

- `deploy_pi.sh` 检测到已安装 `orange-pi-terminal` deb 会拒绝运行（可用
  `ORPI_DEPLOY_ALLOW_WITH_DEB=1` 强制，通常不需要）；
- `deploy_pi.sh` 检测到旧版 `/usr/bin/*`、`/usr/libexec/orange-pi-terminal` 等
  残留会拒绝，要求先卸载或用 `ORPI_CLEAN_LEGACY_USR=1` 显式清理；
- deb 包安装后也会清理旧 deploy 留在 `/usr` 的无人管副本与旧 drop-in。

### 症状表

| 症状 | 排查 |
| --- | --- |
| 启动直接进桌面，没有管理员也不弹向导 | 数据库/数据目录没初始化成功；先确认 `~/.local/share/ModularTerminal/OrangePiTerminal` 可写、SQLCipher 能开库 |
| 模块加载失败、`module_worker` 启动即退出 | `orange-pi-worker@.service` 没装，或 `/opt/orange-pi-terminal/libexec/orange-pi-terminal/module_worker` 不存在 |
| 网络策略保存失败、helper 不存在 | 缺 `net-policy-helper` 或 polkit 策略；确认 `/opt/.../libexec/orange-pi-terminal/net-policy-helper` 与 `/usr/share/polkit-1/actions/com.orangepi.terminal.network-policy.policy` |
| 模块没有沙箱 | worker 单元没装或没 `daemon-reload`；用 `verify_install.sh` 检查沙箱属性 |
| 联网权限改了仍不通 | 检查 `/run/orpi-net-proxy` 属主是否为 `terminal-user` 指定的用户；检查 `nft list table inet orpi_egress` |
| GUI/服务找不到库 | 检查构建是否按 `/opt/orange-pi-terminal` 配置；`ldd` 是否还有 `not found` |

## 1. 依赖

```bash
./build_scripts/check_deps.sh
```

- **已内置**：OpenSSL / mbedTLS / SQLCipher 在 `third_party/deps`（x86_64 副本）；
- **编译必需**：Qt **6.5.3**（全项目基线，最低 6.5；6.4.x 不支持）、GStreamer、X11/OpenGL；
- **功能级**：`nft`（出站白名单）、`polkitd`/`pkexec`（改策略）、`python3`（Arkpets 与脚本）、
  `python3-pil`、`openjdk-17-jdk-headless`、`xvfb`、`ffmpeg`（桌宠转换）、
  `espeak-ng`、`avahi-utils`、`nodejs`、`udisks2`、`network-manager`、`fonts-noto-cjk`。

deb 的 `Depends` 由 `dpkg-shlibdeps` 按构建发行版生成，并给跨发行版改名的库补了
`A | B` 备选包；不要在 `debian/control` 里再写死 `libicu72`、`libasound2` 这类
Debian 12 专属版本名。

## 2. 编译

```bash
cd pi_terminal
source scripts/env.sh          # 或自行 export CMAKE_PREFIX_PATH 指向 Qt 6.5.3
cmake -S . -B build-x86 -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_INSTALL_PREFIX=/opt/orange-pi-terminal
cmake --build build-x86 --parallel 8
```

`cmake --install` 的 helper/package_tool/polkit exec.path 会在**配置期**按
`CMAKE_INSTALL_PREFIX` 烘焙，因此正式构建必须从配置起就用 `/opt/orange-pi-terminal`。
`deploy_pi.sh` 会检查构建目录的 `CMAKE_INSTALL_PREFIX`，不一致直接拒绝。

## 3. 正式安装：deb

```bash
# Debian 12 arm64（Pi 上用 arm64 包）
./build_scripts/build_deb_arm64.sh
# Ubuntu 24.04 x86_64（开发机本机包）
./build_scripts/build_deb.sh

sudo apt install ./orange-pi-terminal_*.deb      # 或 sudo dpkg -i 后 apt -f install
```

Python 依赖细节、包内容、构建与排障见 [deb-packaging.md](deb-packaging.md)。

postinst 会幂等地：建 `/opt/.../modules` 与 `/var/lib/orange-pi-terminal`、解析终端用户并写
`/etc/orange-pi-terminal/terminal-user`、创建 `mt-hypervisor` 组并加入终端用户、清理旧
`/usr` 残留、启用并重启 `orange-pi-net-proxy`、`orpi-egress`、`mt-hypervisor.socket`，以及
全局启用用户单元 `pi-module-terminal.service` 与 `orange-pi-file-daemon.service`。

> `orpi-wifi-failover.service/timer` 只随包安装，**默认不 enable**。
> 终端日常不使用 eth0，eth0 只给 SSH 调试；不要把“切到 eth0 上网”当作正常联网方案，
> 也不要用开启 AP shared/NAT 的方式让模块上公网。

## 3.5 手动部署（无 deb 时）

```bash
./build_scripts/deploy_pi.sh [build-dir]
```

脚本会申请 root，且做这些事（幂等）：

1. `cmake --install <build> --prefix /opt/orange-pi-terminal`（构建目录必须已按此前缀配置）；
2. 安装 `/etc/systemd/system` 系统单元、`/etc/systemd/user` 用户单元、polkit 策略/规则、
   desktop、图标和 `/usr/bin/orange-pi-terminal` wrapper；
3. 解析终端用户、写 `/etc/orange-pi-terminal/terminal-user`，建状态目录与模块根；
4. 通过 `packaging/install-hypervisord-system.sh` 创建组/状态目录/单元并启用 HyperVisor；
5. 启用系统级 `orange-pi-net-proxy`（唯一代理）、`orpi-egress` 与用户级 file-daemon；
6. 默认停用 `orpi-wifi-failover.timer`，最后执行 `verify_install.sh`。

`deploy_pi.sh` 与 deb 的单元/脚本内容完全一致，只是系统单元落在 `/etc`（手动安装）而不是
`/usr/lib`（包管理）。不要同时保留两套。

## 4. 必须验收：`/opt` + 沙箱 + 网络策略

```bash
./build_scripts/verify_install.sh
```

默认检查 `/opt/orange-pi-terminal`，内容包括：

| 检查 | 含义 |
| --- | --- |
| `/opt` 下主程序、proxy、file-daemon、worker、net-policy-helper、mt-hypervisor、egress/启动脚本、Arkpets 脚本、模块根与词典 | 布局是否完整 |
| 各 systemd 单元真实的 `ExecStart`（systemctl show） | 是否真的指向 `/opt` |
| `orange-pi-worker@.service` 的 `DynamicUser/PrivateNetwork/ProtectHome/ProtectSystem/NoNewPrivileges/ReadOnlyPaths` | 模块沙箱是否真的存在 |
| `net-policy-helper` 可执行、`ldd` 无缺失、`--check` 实际运行成功 | helper 是否真的能运行（不是只存在文件） |
| `orange-pi-net-proxy`、`orpi-egress`、`mt-hypervisor{.socket,}` active；用户级 file-daemon 单元存在 | 能力是否在跑 |
| polkit 策略存在、`exec.path` 指向 `/opt` helper、allow_active/any/inactive 语义 | 网络策略授权前提 |
| `/run/orpi-net-proxy` 属主=实际终端用户、非 world-writable | 网络策略保存与代理读取 |
| nft 表 `inet orpi_egress` 已加载且绑定实际用户 cgroup | 出站白名单是否真的生效；需要 root |
| `/usr/bin/orange_pi_terminal` 等旧 `/usr` 可执行文件、旧 drop-in | 是否还有混合安装 |

任何一项 `[FAIL]` 都说明部署不完整；此时程序可能能启动，但沙箱/网络策略缺失。
egress 需要 root 检查；`--headless` 检查 `/opt/orange-pi-headless`。

## 4.5 运行验收

```bash
systemctl status orange-pi-net-proxy --no-pager
systemctl status orpi-egress --no-pager
systemctl status mt-hypervisor.socket --no-pager
# 普通终端用户检查用户级服务：
systemctl --user status orange-pi-file-daemon --no-pager

# 空库启动应当直接进开机向导（没有任何账户）
XDG_DATA_HOME=$(mktemp -d) XDG_CONFIG_HOME=$(mktemp -d) \
  /opt/orange-pi-terminal/bin/orange_pi_terminal --window-size 1024x600
```

预期：出现「开始使用 / 第 1 步，共 5 步」。如果直接进桌面，说明数据目录里已有账户。

## 5. 沙箱说明

模块 worker 的隔离在 `orange-pi-worker@.service`：

- `DynamicUser=yes`、`PrivateNetwork=yes`、`ProtectHome=yes`、`ProtectSystem=strict`
- `NoNewPrivileges=yes`、`RestrictAddressFamilies=AF_UNIX`、`MemoryDenyWriteExecute=yes`
- `ReadOnlyPaths=/opt/orange-pi-terminal/lib/orange-pi-terminal/modules`
- `ExecStart=/opt/orange-pi-terminal/libexec/orange-pi-terminal/module_worker`

模块只能经宿主文件 API 访问数据，worker 看不到 home，也没有网络。
**模块网络不经过 Pi 转发，也不上公网；不要修改 AP 的 shared/NAT 语义。**

## 5.5 接边：MQTT over TLS（可选）

部署版默认只在本地跑（outbox 落盘，不出端）。要接边管理节点：

1. 把边 CA 签发的 `ca.crt` / `device.crt` / `device.key` 放到
   `/etc/orange-pi-terminal/mqtt/`（root 只读，`device.key` 0600）。
2. 编辑 `/etc/orange-pi-terminal/hypervisor.env`：

   ```ini
   ORPI_HV_MQTT_HOST=<边 broker 主机>
   ORPI_HV_MQTT_PORT=8883
   ORPI_HV_MQTT_CA=/etc/orange-pi-terminal/mqtt/ca.crt
   ORPI_HV_MQTT_CERT=/etc/orange-pi-terminal/mqtt/device.crt
   ORPI_HV_MQTT_KEY=/etc/orange-pi-terminal/mqtt/device.key
   ORPI_HV_DEVICE_ID=mt-3b-01
   ORPI_HV_EDGE_ID=edge-lab-01
   ```

3. `sudo systemctl restart mt-hypervisor.socket && sudo systemctl restart mt-hypervisor`
   （顺序不能反：daemon 的 fd 3 来自 socket 单元）。

HyperVisor 二进制、socket/service 与组都在 GUI 包内；headless 包只带 mtcli/无 GUI 运行时。
终端用户要读取系统 `device-key`，需要属于 `mt-hypervisor` 组（postinst 自动加，重新登录后生效）。

## 6. 网络策略

- 系统级常驻 `orange-pi-net-proxy.service` 是**唯一代理**；启动后应用不再自己拉第二个。
  它由 deb postinst / deploy 启用并常驻。
- 运行期策略在 `/run/orpi-net-proxy/policy.json`，目录属主是实际终端用户（
  `/etc/orange-pi-terminal/terminal-user`），权限 0755，文件 0644；不是 world-writable。
- `net-proxy-prepare.sh` 在单元 `ExecStartPre` 里以 root 建目录/初始化策略并 chown；
  不使用 `RuntimeDirectory=orpi-net-proxy`（DynamicUser 会把属主覆盖回动态用户，见
  [networking.md](networking.md)）。
- `net-egress.sh` 与 `orpi-egress-start.sh` 在 `/opt/orange-pi-terminal/libexec/orange-pi-terminal/`。
  `orpi-egress-start.sh` 按 `terminal-user` 的 UID 生成
  `user.slice/user-<uid>.slice/user@<uid>.service/app.slice` 并等待它出现；不写死 `user-1000`。
- deb 在 Debian 12 arm64 与 Ubuntu 24.04 x86_64 上都启用 egress；开发机也一样，卸载时
  prerm/postrm 会删 nft 表、停服务、清运行时目录并清理组。
- `net-policy-helper` 在 `/opt/.../libexec/orange-pi-terminal/`，polkit 策略/规则仍装在
  `/usr/share/polkit-1/actions/` 与 `/etc/polkit-1/rules.d/`（polkit 不扫 `/opt`）。

## 7. 提 PR 之前：清掉本机数据残留

本机跑过之后，`~/.config/ModularTerminal/OrangePiTerminal/users.json` 里会有账户，别人拉分支
一跑会直接进锁屏而不是开机向导。提 PR 前执行：

```bash
rm -rf ~/.config/ModularTerminal/OrangePiTerminal
rm -rf ~/.local/share/ModularTerminal/OrangePiTerminal
```

需要保留现场时不要删；用隔离目录验证：

```bash
XDG_CONFIG_HOME=$(mktemp -d) XDG_DATA_HOME=$(mktemp -d) \
  /opt/orange-pi-terminal/bin/orange_pi_terminal --window-size 1024x600
```

## 8. 卸载

### deb

```bash
sudo apt remove orange-pi-terminal     # 或 dpkg -r
sudo apt purge orange-pi-terminal      # 需要连同 /etc、/var/lib 系统状态一起删时
```

- `remove`：停服务、删 nft 表、清 `/run` 运行时目录与 HyperVisor 组，保留
  `/etc/orange-pi-terminal`（含 `terminal-user`）与 `/var/lib/orange-pi-terminal`（含用户库/导出）；
- `purge`：再删除上述 `/etc`、`/var/lib` 系统状态；
- 用户自己的数据始终在 `~/.config/ModularTerminal/` 与 `~/.local/share/ModularTerminal/`，
  不会随包删除。

### 手动部署

```bash
sudo systemctl disable --now orange-pi-net-proxy orpi-egress mt-hypervisor.socket mt-hypervisor 2>/dev/null
sudo systemctl --global disable pi-module-terminal orange-pi-file-daemon 2>/dev/null
sudo nft delete table inet orpi_egress 2>/dev/null || true
sudo rm -f /etc/systemd/system/orange-pi-{worker@,net-proxy,egress}.service \
  /etc/systemd/system/orpi-{egress,wifi-failover.service,wifi-failover.timer,headless.service} \
  /etc/systemd/system/mt-hypervisor.{service,socket}
sudo rm -rf /etc/systemd/user/pi-module-terminal.service /etc/systemd/user/orange-pi-file-daemon.service
sudo rm -f /usr/bin/orange-pi-terminal \
  /usr/share/polkit-1/actions/com.orangepi.terminal.network-policy.policy \
  /etc/polkit-1/rules.d/50-orpi-worker.rules \
  /usr/share/applications/orange-pi-terminal.desktop
sudo rm -rf /usr/share/icons/hicolor/*/apps/orange-pi-terminal.*
sudo rm -rf /opt/orange-pi-terminal /etc/orange-pi-terminal /var/lib/orange-pi-terminal \
  /run/orpi-net-proxy /run/mt-hypervisor /run/orange-pi-worker-*
sudo groupdel mt-hypervisor 2>/dev/null || true
sudo systemctl daemon-reload
```

用户数据在 `~/.local/share/ModularTerminal/OrangePiTerminal` 与
`~/.config/ModularTerminal/OrangePiTerminal`，卸载不清。
