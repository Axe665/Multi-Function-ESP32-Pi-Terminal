# 项目适配：Multi-Function-ESP32-Pi-Terminal

本文件只保留本仓库打包的稳定事实与硬约束。完整包内容、依赖和排障说明以
[docs/deb-packaging.md](../../../docs/deb-packaging.md) 为准；部署与验收见
[docs/DEPLOY.md](../../../docs/DEPLOY.md)，已知问题见
[docs/known-issues.md](../../../docs/known-issues.md)。

文档入口：[项目文档总索引](../../../docs/README.md) · [模块包与安装模型](../../../docs/module-package-model.md) ·
[通用传输运行时](../../../docs/design/generic-module-runtime.md) ·
[BLE / LAN 传输路线](../../../docs/design/module-ble-transport.md) ·
[桥板 RC522 UID 匿名化](../../../docs/design/nfc-uid-anonymization.md) · [模块 SDK](../../../module-devkit/README.md)。

## 当前版本与离线交付边界

- 仓库当前模块包为 smart-planter **3.0.1**、xiaotian **2.1.3**（建议入口修复后重签）；两个版本只完成
  离线交叉构建、签名/验签、主机测试与四模式固件编译，**未完成真机验收**。3.0.0 / 2.1.2 的历史验证记录不适用于当前版本，
  不能写成当前版本已通过。
- 传输运行时/四模式（`fixed_hotspot_lan`、`fixed_ble`、`dual_ble_first`、`dual_lan_first`）由
  `module_transport_runtime` 消费，打包不改变协议；BLE-only、热点包、双模回退和 NFC 实机路径仍待真机验收。
- 开发机无 Pi 的模块流程（`init` / `quickstart` / `package-sign` / `verify` / `mock` / `firmware`）见
  [模块 SDK](../../../module-devkit/README.md)。开发密钥、`dist/`、`.devkit/`、固件构建产物与私有 sdkconfig
  都不得随 deb 或提交带入；开发包不能直接装到生产 Pi，除非生产 Pi 显式信任开发公钥。
- 桥板 RC522 的原始 UID 不出桥板，宿主只接收 `uid_index`；打包、调试和日志中不得出现真实 UID、
  `uid_index.key` 或 `rfid_key` 密钥内容。

## 包与构建入口

- `debian/` 使用 debhelper 13，产三个包：
  - `orange-pi-terminal`：GUI 运行时、主程序、`libterminal_*`、系统服务与 helper、
    随包 Qt 6.5.3 运行时、systemd/polkit/sysusers、桌面集成与 Arkpets 工具。
  - `orange-pi-terminal-headless`：`mtcli` 与无 GUI 运行时，不带 Qt Quick/QML/WebEngine/VLC，
    也不带 `mt-hypervisor`。
  - `orange-pi-terminal-dev`：只含 `pi_module_api.h` 等公开开发头、SDK CMake 配置与开发库。
- 构建入口：`build_scripts/build_deb_arm64.sh`（Debian 12 arm64）与
  `build_scripts/build_deb.sh`（Ubuntu 24.04 x86_64）；真正执行 `dpkg-buildpackage` 的配置在
  `debian/rules`，拆包、裁剪 Qt 和改 RUNPATH 在 `debian/stage-deb.sh`。
- 交叉构建依赖 `ORPI_SYSROOT`、`ORPI_QT_PREFIX`、`ORPI_HOST_QT`、`ORPI_FLITE_ROOT`；
  具体取值现场查 `debian/rules` 和 SDK 目录，不写死在技能里。
- 按目标发行版分别打包。Debian 12 arm64 包必须在 Debian 12 的 dpkg 数据下生成依赖，
  Ubuntu 24.04 x86_64 包同理；不要交叉复用两边的 shlibs 结果。
- `build_scripts/package_build.sh` 只是本机调试目录，不是可分发成品；正式产物只来自 `debian/`。

## 安装布局与必须检查的硬点

- 运行时统一安装在 `/opt/orange-pi-terminal/`：`bin/`、`lib/orange-pi-terminal/`、
  `libexec/orange-pi-terminal/`、`qt/`、`share/`；模块安装根为
  `/opt/orange-pi-terminal/lib/orange-pi-terminal/modules/`。
- 唯一用户入口是 `/usr/bin/orange-pi-terminal` wrapper，负责设置库/QML 环境后 exec
  `/opt/orange-pi-terminal/bin/orange_pi_terminal`。不要再造 `/usr` 下的第二套可执行文件或
  旧兼容链接；unit 直接指向 `/opt` 路径。
- 包内 ELF 的 RUNPATH 必须指向 `/opt/orange-pi-terminal/lib/orange-pi-terminal` 或
  `/opt/orange-pi-terminal/qt/lib`；不能残留宿主 SDK、构建目录或开发者 home。
- `systemd`、polkit、sysusers 和 desktop 文件随 GUI 包安装；`orange-pi-net-proxy` 是系统级
  唯一代理；`orange-pi-file-daemon` 只有用户级单元；`orpi-wifi-failover` 只安装不启用；
  `orpi-egress` 按 `/etc/orange-pi-terminal/terminal-user` 解析实际 UID。
- 随包 Qt 运行时需裁剪 `include/`、`lib/cmake/`、`bin/`、`mkspecs/`、`*.a`，保留运行所需
  库和 `libexec/`；不要把开发文件、测试素材、`.git` 或 `.mp4` 带进运行时包。
- 模块交付只走包内标准签名包链路；打包改动不能重新引入设备直连、宿主预装路径或
  `ORANGE_PI_TEST_PREINSTALLED` 到生产包。相关口径见
  [docs/module-package-model.md](../../../docs/module-package-model.md)。

## 安装、升级与数据保留

- 升级使用 `sudo apt install ./orange-pi-terminal_*.deb`；postinst 要幂等处理旧 drop-in、
  旧兼容链接和旧 deploy 残留，并重建模块根。
- `apt remove` 停服务并清理临时状态，但保留 `/etc/orange-pi-terminal`、
  `/var/lib/orange-pi-terminal` 和用户 home 数据；`apt purge` 才删除系统级配置与状态，
  用户 home 数据始终不删。以 `debian/` 中的 prerm/postrm 和文档为准做实测。
- 干净环境验证至少覆盖：安装后运行 `./build_scripts/verify_install.sh`（沙箱、网络策略、
  服务与 polkit）、服务状态、升级、remove 后数据保留、purge 行为。

## 已知易错点（详细说明见文档）

- 目标机 `GLIBC_2.x not found`：链接捡到宿主库/错误 sysroot，先查工具链与
  `readelf --version-info`。
- 安装后找不到共享库或运行路径错误：检查所有 ELF 的 RUNPATH 与 wrapper，而不是只看主程序。
- 包体积过大：Qt 未裁剪或误带开发/测试文件；按 `docs/deb-packaging.md` 的裁剪规则复检。
- 代理/服务冲突、worker 沙箱与旧 `/usr` 布局问题：优先对照 `docs/known-issues.md` 与
  `docs/DEPLOY.md` 的当前口径，不从历史报告推断设备状态。
