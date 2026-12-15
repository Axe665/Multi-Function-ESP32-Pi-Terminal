# DEB 打包

仓库提供标准 `debian/`（debhelper 13），产三个包：

| 包 | 内容 | 谁装 |
|---|---|---|
| `orange-pi-terminal` | 运行时：主程序、`libterminal_*`、`network_proxy`、`kdf_worker`、file-daemon、flite、`module_worker`、`net-policy-helper`、`mt-hypervisor`、egress/启动脚本、Arkpets 转换脚本与模型工具、语音与图标资源、**自带 Qt 6.5.3 运行时**、systemd 单元、polkit、desktop、sysusers | 目标机 |
| `orange-pi-terminal-headless` | `mtcli` + 无 GUI 运行时（不含 Qt Quick/QML/WebEngine/VLC），自带 Qt 运行时；不再带 mt-hypervisor | 无头节点 |
| `orange-pi-terminal-dev` | `pi_module_api.h`（只装 C ABI 头）、`OrangePiModuleSDKConfig.cmake`、`libpi_module_sdk` | 模块开发者 |

## 安装布局（统一 `/opt`）

```text
/opt/orange-pi-terminal/
├── bin/            orange_pi_terminal、network_proxy、orange-pi-file-daemon、terminal_kdf_worker、flite
├── lib/orange-pi-terminal/
│   ├── libterminal_*.so
│   └── modules/    ← 模块安装根（worker ReadOnlyPaths、宿主默认根、HyperVisor --modules-dir）
├── libexec/orange-pi-terminal/
│   ├── module_worker、net-policy-helper、mt-hypervisor
│   ├── net-egress.sh、net-proxy-prepare.sh、orpi-egress-start.sh、orpi-terminal-user.sh
│   ├── orpi-wifi-failover.sh、orpi-gen-egress-ports.py
│   ├── package_tool.py、module_install_helper.py、advice-270m、trend-mlp
│   ├── arkpets/{character_worker.py,pack_sprites.py,ExportSprites.java,runtime-lock.json}
│   ├── music-api/、llama/
├── qt/             Qt 6.5.3 运行时（裁剪：去掉 include/lib/cmake/bin/mkspecs）
└── share/          voices、tts、licenses、示例配置、systemd 单元模板、模型、redact-dict.txt

/usr/bin/orange-pi-terminal              唯一入口 wrapper（设置库/QML 环境后 exec /opt）
/usr/lib/systemd/system/                  worker@、net-proxy、orpi-egress、mt-hypervisor{.service,.socket}
/usr/lib/systemd/system/                  orpi-wifi-failover.{service,.timer}（只装不启用）
/usr/lib/systemd/user/                    pi-module-terminal.service、orange-pi-file-daemon.service
/usr/lib/sysusers.d/mt-hypervisor.conf
/etc/polkit-1/rules.d/50-orpi-worker.rules
/usr/share/polkit-1/actions/com.orangepi.terminal.network-policy.policy
/usr/share/applications/orange-pi-terminal.desktop + hicolor 图标
```

要点：

- **不再有** `/usr/libexec/orange-pi-terminal` 兼容链接，也**不再有** `10-deb-paths.conf`、
  `10-policy-bootstrap.conf` drop-in。单元本身直接写 `/opt` 路径，deploy_pi.sh 使用同一份文件。
- **file-daemon 只有用户级单元**：`ExecStart=/opt/.../orange-pi-file-daemon --socket=%t/orange-pi-file.sock --token-file=%t/orange-pi-file.token`，
  与宿主 `FileApiBroker` 实际查找的 `$XDG_RUNTIME_DIR` 一致。之前装系统级实例既连不上（SO_PEERCRED
  按 UID 拒绝），又会因 `%t`/`/run/user/<uid>` 产生 226/NAMESPACE；新包不再安装系统级 file-daemon，
  postinst 会停用旧实例。
- **net-proxy 是系统级唯一代理**：`orange-pi-net-proxy.service` 随包启用并常驻，不再“deb 安装后不要 enable”。
  应用探测到 34001 已监听就不再自己拉代理，策略统一写 `/run/orpi-net-proxy/policy.json`。
- **mt-hypervisor 留在 GUI 包**：二进制、`mt-hypervisor.service`、`mt-hypervisor.socket`、sysusers 都在
  `orange-pi-terminal`，postinst 建组并启用 socket/service。
- **egress 两种架构都启用**：`orpi-egress.service` 的 ExecStart 调
  `/opt/.../libexec/orange-pi-terminal/orpi-egress-start.sh`，按
  `/etc/orange-pi-terminal/terminal-user` 解析实际 UID 生成 cgroup，不写死 `user-1000`。
- **wifi-failover 只装不启用**：终端日常不用 eth0（eth0 只给 SSH 调试），不能把切有线当主要联网方案；
  模块网络不得经 Pi 转发上公网。

## 构建

```sh
# 三件套：sysroot、目标 Qt（dev 树）、host Qt
export ORPI_SYSROOT=/path/to/pi-sysroot
export ORPI_QT_PREFIX=/path/to/qt653-arm64
export ORPI_HOST_QT=/opt/Qt/6.5.3/gcc_64
export ORPI_FLITE_ROOT=/path/to/flite-aarch64

# Debian 12 arm64（树莓派用）：建议在 Debian 12 环境（原生 arm64 或 Debian 12 chroot）执行
./build_scripts/build_deb_arm64.sh
# Ubuntu 24.04 x86_64（开发机本机）：在 Ubuntu 24.04 执行
./build_scripts/build_deb.sh
```

`build_deb_arm64.sh` 内部是 `dpkg-buildpackage -b -aarm64 -us -uc -d`，`build_deb.sh` 不带 `-a`。
`-d` 跳过 Build-Depends 检查（Qt 由 SDK 提供，不进 Build-Depends）。

**为什么按发行版构建**：`Depends` 中的库包名由 `dpkg-shlibdeps` 按构建环境的 shlibs/符号信息生成。
Debian 12 与 Ubuntu 24.04 的包名不同（如 `libicu72`/`libicu74`、`libasound2`/`libasound2t64`、
`libsqlcipher0`/`libsqlcipher1`），跨发行版不能复用同一份自动依赖结果。Debian 12 arm64 包应在
Debian 12 的 dpkg 数据下生成依赖；在其它宿主交叉构建时请使用 Debian 12 sysroot/chroot，避免把
宿主包名写进 arm64 包。

## 依赖声明

`debian/control` 的原则：

1. **ELF 库依赖交给 `${shlibs:Depends}`**，不在 control 里硬编码 Debian 12 版本化的库名；
2. 对已知跨发行版改名、且随包/随系统二选一的库补 `A | B` 备选：
   `libssl3 | libssl3t64`、`libglib2.0-0 | libglib2.0-0t64`、
   `libasound2 | libasound2t64`、`libicu72 | libicu74`、
   `libsqlcipher0 | libsqlcipher1`、`libmbedcrypto7 | libmbedcrypto7t64`、
   `libmbedx509-1 | libmbedx509-1t64`；
3. **dlopen/子进程/运行时工具**必须显式列出（shlibdeps 看不到）：
   - 系统集成：`nftables`、`polkitd`、`pkexec`、`python3`、`python3-cryptography`、`python3-pil`；
   - GStreamer/VLC：`gstreamer1.0-plugins-{base,good,bad,ugly}`、`gstreamer1.0-libav`、
     `libvlc5`、`vlc-plugin-base`、`ffmpeg`、`pulseaudio-utils`；
   - 桌宠转换（Arkpets）：`openjdk-17-jdk-headless`（`java`/`javac`）、`xvfb`、`ffmpeg`、
     `python3-pil`（`from PIL import Image`）；转换脚本本体在
     `/opt/orange-pi-terminal/libexec/orange-pi-terminal/arkpets/`，由 CMake 安装；
   - 其它：`nodejs`（在线音乐 API）、`espeak-ng`、`avahi-utils`、`udisks2`、
     `network-manager`、`fonts-noto-cjk`。
4. `Recommends: sqlcipher` 只是命令行排障工具，不影响运行。

Qt 6.5.3 运行时随包封装在 `/opt/orange-pi-terminal/qt/`，因此不依赖发行版 Qt 版本；
Arkpets 运行时下载的 Spine 转换 JAR 与角色模型仍需要目标机能联网（走 pet 通道 34008），
不是安装依赖。

## 随包内置 / 不进包

- 随包：Qt 6.5.3 运行时；x86_64 的 SQLCipher/mbedTLS/OpenSSL 副本；
  `music_api/node_modules`；模型、语音、Arkpets 转换脚本。
- 不进包：`pi_terminal/tests/media/*.mp4`（CMake 无 install，stage 另有 `find -name '*.mp4' -delete`）。
- `pi_terminal/music_api/node_modules` 会随运行时包安装；`build_deb.sh`、`build_deb_arm64.sh` 和 `deploy_pi.sh` 发现它缺失时会自动调用 `pi_terminal/scripts/install-music-api.sh`（构建机需有 Node/npm）。也可以事先手动执行：

```sh
./build_scripts/check_deps.sh
bash pi_terminal/scripts/install-music-api.sh
```

  `npm` 已列为 `Build-Depends`；目标机只需 `nodejs`，npm 不需要装到目标机。

## 升级、卸载与清理

- 升级：`sudo apt install ./orange-pi-terminal_*.deb`；dpkg 负责替换 `/opt` 文件，postinst 清理旧
  drop-in、`/usr/libexec` 兼容链接与旧 deploy 残留，重建模块根。
- `apt remove`：停服务、删 nft 表 `inet orpi_egress`、清 `/run/orpi-net-proxy` 与 HyperVisor 组，
  **保留** `/etc/orange-pi-terminal`、`/var/lib/orange-pi-terminal` 与用户 home 数据；
- `apt purge`：再删 `/etc/orange-pi-terminal`、`/var/lib/orange-pi-terminal`（`/var/lib` 下含系统级
  用户库与导出，属系统状态）；用户 home 数据从不删除。
- postinst/prerm/postrm 都幂等；服务/组/nft/临时目录在 remove 后不残留。

## 校验

```sh
dpkg-deb -c ../orange-pi-terminal_1.0.0_arm64.deb | head
lintian ../orange-pi-terminal_1.0.0_arm64.deb
# 确认没有 /usr 第二套可执行文件与旧兼容链接：
dpkg-deb -c ../orange-pi-terminal_*.deb | grep -E 'usr/(libexec|bin/orange_pi_terminal|bin/network_proxy)'
# 确认 unit 的 ExecStart 指向 /opt：
dpkg-deb --fsys-tarfile ../orange-pi-terminal_*.deb | tar -xO --wildcards ./usr/lib/systemd/system/*.service | grep ExecStart
```

已知 lintian 提示：`embedded-library`（Qt 自带库在 `/opt`）、`dir-or-file-in-opt`、
`no-manual-page`、`package-contains-vcs-control-file`（stage 已排除 `.git`）。

## 打包脚本边界

`build_scripts/package_build.sh` 只生成 `~/orpi-builds/` 下的**本机调试目录**，故意不包含 Qt 运行时、
systemd 单元、helper、Arkpets 脚本与 HyperVisor；它不能当作可分发成品。正式产物只有 `debian/` 打出的 deb。
