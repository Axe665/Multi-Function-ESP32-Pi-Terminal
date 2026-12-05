# DEB 打包

仓库提供标准 `debian/`（debhelper 13），产两个包：

| 包 | 内容 | 谁装 |
|---|---|---|
| `orange-pi-terminal` | 运行时：主程序、`libterminal_*`、`network_proxy`、`kdf_worker`、file-daemon、flite、模块 worker/helper、语音与图标资源、**自带 Qt 6.5.3 运行时**、systemd 单元、polkit、desktop | 目标机 |
| `orange-pi-terminal-dev` | `pi_module_api.h`（只装 C ABI 头）、`OrangePiModuleSDKConfig.cmake`、`libpi_module_sdk` | 模块开发者 |

## 安装布局

```text
/opt/orange-pi-terminal/
├── bin/            orange_pi_terminal 及配套可执行
├── lib/            libterminal_*.so、其余共享库
├── libexec/        module_worker、net-policy-helper、music-api、arkpets
├── qt/             Qt 6.5.3 运行时（裁剪：去掉 include/lib/cmake/bin/mkspecs）
└── share/          voices、tts、licenses、示例配置

/usr/bin/orange-pi-terminal               wrapper（设 LD_LIBRARY_PATH/QT_PLUGIN_PATH 后 exec）
/usr/lib/systemd/system/                  worker@、net-proxy、file-daemon、egress
/usr/lib/systemd/user/pi-module-terminal.service
/etc/polkit-1/rules.d/50-orpi-worker.rules
/usr/share/polkit-1/actions/com.orangepi.terminal.network-policy.policy
/usr/share/applications/orange-pi-terminal.desktop
```

## 构建

```sh
# 三件套：sysroot、目标 Qt（dev 树）、host Qt
export ORPI_SYSROOT=/path/to/pi-sysroot
export ORPI_QT_PREFIX=/path/to/qt653-arm64
export ORPI_HOST_QT=/opt/Qt/6.5.3/gcc_64
export ORPI_FLITE_ROOT=/path/to/flite-aarch64

# 交叉 arm64（树莓派用）
./build_scripts/build_deb_arm64.sh
# 本机架构（开发机 x86_64 上验证打包流程用）
./build_scripts/build_deb.sh
```

`build_deb_arm64.sh` 内部就是 `dpkg-buildpackage -b -aarm64 -us -uc -d`，
`build_deb.sh` 不带 `-a`，出本机架构的包。`-d` 跳过 Build-Depends 检查
（debhelper 已装；Qt 由 SDK 提供，不进 Build-Depends）。
**注意**：本机交叉编译，必须在 arm64 上验证安装；x86 上只能做 `dpkg-deb -c` 与 `lintian`。

## 校验

```sh
dpkg-deb -c ../orange-pi-terminal_1.0.0_arm64.deb | head
lintian ../orange-pi-terminal_1.0.0_arm64.deb
```

常见 lintian 提示与取舍：

- `embedded-library`：Qt 自带库在 `/opt`，属预期，可 override；
- `no-manual-page`：kiosk 应用无 man page，可 override；
- `package-contains-vcs-control-file`：确认没有 `.git` 打进包（stage 已排除）。

## deb 专属路径修正（重要）

unit 文件里的默认 `ExecStart` 是 `/usr/bin/*`，deb 把二进制放在 `/opt/orange-pi-terminal/bin/`。
包内已经带两个 drop-in：

```
/usr/lib/systemd/system/orange-pi-net-proxy.service.d/10-deb-paths.conf
/usr/lib/systemd/system/orange-pi-file-daemon.service.d/10-deb-paths.conf
```

worker 走 `/usr/libexec/orange-pi-terminal/module_worker` 兼容链接，无需 drop-in。

### 代理不要开机自启

`sudo systemctl disable --now orange-pi-net-proxy`。原因见
[known-issues.md](known-issues.md) #4：system 代理与“应用自拉代理”用不同策略文件，
system 那份是空的，会全拒；应用自己拉的那份才有实时策略。

## 升级与卸载

- 升级：直接装新包，`/opt/orange-pi-terminal` 覆盖；用户数据在
  `~/.config/ModularTerminal/` 与 `~/.local/share/ModularTerminal/`，不随包删除；
- 卸载：`apt remove orange-pi-terminal` 会停用用户单元，但保留用户数据；
  `purge` 也不删用户数据（避免误删加密库）。

## 已知限制

- Qt 裁剪按运行所需模块保留（Core/Gui/Quick/Controls2/Network/Sql/WebEngine/
  Multimedia/TextToSpeech/SerialPort/Bluetooth/Svg/Concurrent/DBus/Positioning/
  PrintSupport/OpenGL/Widgets/Qml/QuickWidgets + 常用插件），QML 模块全量保留；
- 实测包体积 **243 MB**，安装后约 600 MB；`lintian` 0 error；
- 尚未做 `multiarch`、`debug symbols` 包；后续可按需加 `-dbgsym`。

## 运行依赖：apt 装 / 随包带 / 运行时下载

分三类。改依赖时 `debian/control`、`debian/stage-deb.sh`、`build_scripts/check_deps.sh`
三处必须一起改，本文跟着同步。

### 1. 系统包（写进 `Depends`，`apt install ./xxx.deb` 自动装）

| 类别 | 依赖 | 缺了会怎样 |
|---|---|---|
| 基础运行时 | `libc6` `libstdc++6` `libgcc-s1` `libssl3` | 起不来 |
| 加密与数据库 | `libsqlcipher0` `libmbedcrypto7` `libmbedx509-1` | 开库失败 / PBR 握手失败 |
| Qt 底层 | `libfontconfig1` `libfreetype6` `libpng16-16` `libicu72` `libpcre2-16-0` `libglib2.0-0` `libgobject-2.0-0` `libdbus-1-3` | `libQt6*.so` 加载失败，程序起不来 |
| X11 / xcb | `libx11-6` `libx11-xcb1` `libxcb1` `libxcb-cursor0` `libxcb-icccm4` `libxcb-image0` `libxcb-keysyms1` `libxcb-randr0` `libxcb-render0` `libxcb-render-util0` `libxcb-shape0` `libxcb-shm0` `libxcb-sync1` `libxcb-xfixes0` `libxcb-xkb1` `libxkbcommon0` `libxkbcommon-x11-0` `libsm6` `libice6`；`libegl1` `libgles2` | 建不出窗口（`xcb` 插件加载失败） |
| WebEngine 内核 | `libnss3` `libnspr4` `libevent-2.1-7` `libjpeg62-turbo` `libopus0` `libvpx7` `libwebp7` `libwebpdemux2` `libwebpmux3` `libexpat1` `libre2-9` `libsnappy1v5` `libminizip1` `libxml2` `libxslt1.1` `libpulse0` `libudev1` `libtiff6` | 浏览器页白屏 |
| 媒体 | `libgstreamer1.0-0` `libgstreamer-plugins-base1.0-0` `gstreamer1.0-plugins-{base,good,bad,ugly}` `gstreamer1.0-libav` `libvlc5` `vlc-plugin-base` `ffmpeg` `libasound2` `pulseaudio-utils` | 视频黑屏 / 本地音乐没有标题封面 / 无声 |
| 系统集成 | `nftables` `polkitd` `pkexec` `avahi-utils` `udisks2` `network-manager` `fonts-noto-cjk` `espeak-ng` `nodejs` `python3` `python3-pil` `python3-cryptography` | 出站白名单失效 / 改不了网络策略 / 中文变方框 / 语音无声 / 在线音乐不可用 |
| 桌宠 | `openjdk-17-jdk-headless` `ffmpeg` `xvfb` | 桌宠“缺依赖，无法下载/切换模型” |
| `Recommends` | `sqlcipher`（命令行工具，排障用） | 不影响运行 |

`pkexec` 要单独说：Debian 12 把它从 `polkitd` 里拆出去了，只装 `polkitd` 时
`net-policy-helper` 的两条提权链路 100% 失败，表现为“保存网络策略没反应”。

### 2. 随包内置（源里没有，或版本必须固定）

| 内容 | 位置 | 原因 |
|---|---|---|
| Qt 6.5.3 运行时 | `/opt/orange-pi-terminal/qt/` | Debian 12 只有 Qt 6.4，本项目基线是 6.5.3 |
| `libsqlcipher`（amd64） | `lib/orange-pi-terminal/` | Ubuntu 没有 `libsqlcipher0` 包 |
| `@neteaseapireborn/api` + 依赖 | `libexec/orange-pi-terminal/music-api/node_modules/` | npm 包不在 Debian 源 |
| 终端自身二进制/库/资源/语音 | `/opt/orange-pi-terminal/` | 项目本体 |

打包前必须存在 `pi_terminal/music_api/node_modules`（否则 `stage-deb.sh` 直接报错退出）：

```sh
./build_scripts/check_deps.sh              # 缺什么按提示补
bash pi_terminal/scripts/install-music-api.sh
```

**不进包**：`pi_terminal/tests/media/*.mp4`（两个 1080p 回归素材，约 18 MB）。
CMake 没给 `tests/` 写 install 规则，`stage-deb.sh` 另有一道 `find -name '*.mp4' -delete` 兜底。

### 3. 运行时联网下载（不打包，目标机需能上网）

| 内容 | 来源 | 说明 |
|---|---|---|
| 桌宠模型（`.atlas/.skel/.png`） | `raw.githubusercontent.com`（优先）；`api.github.com` 仅作提交查询回退 | 只下载所选角色，不下载整库；走 `pet` 通道 34008 |
| Spine 转换 JAR（lwjgl / gdx / spine-libgdx） | `repo.maven.apache.org` | 哈希锁定在 `pi_terminal/tools/arkpets/runtime-lock.json` |

两个 GitHub 域名都不通时桌宠下载会失败，但已下载的模型与内置角色不受影响。

### 4. 打包前自检

```sh
./build_scripts/check_deps.sh                                      # 逐项 [ok]/[缺]
dpkg-deb -c orange-pi-terminal_*.deb | grep -c '\.mp4$'            # 必须是 0
dpkg-deb -c orange-pi-terminal_*.deb | grep node_modules | head    # 必须非空
dpkg-deb -f orange-pi-terminal_*.deb Depends | tr ',' '\n' | grep -E 'vlc-plugin-base|pkexec|openjdk-17|ffmpeg'
```

`lintian` 对内置 Qt/私有库会报 `embedded-library` / `dir-or-file-in-opt`，
已在 `debian/orange-pi-terminal.lintian-overrides` 里说明。
