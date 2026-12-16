# 项目适配：Multi-Function-ESP32-Pi-Terminal

本项目是运行在 Linux 触屏终端上的 C++17 / Qt 6.5.3 / QML 主机程序，以及 ESP32-S3
固件和签名模块包。动手前先读本文件，再按任务读下列权威文档；它们记录的是特定时间的
事实，现场以当前源码、脚本、构建配置和设备状态为准。

## 权威文档与何时读取

| 文档 | 何时读 |
|---|---|
| [docs/DEPLOY.md](../../../docs/DEPLOY.md) | 构建、部署、`verify_install.sh`、沙箱、网络策略、卸载与清残留 |
| [docs/module-package-model.md](../../../docs/module-package-model.md) | 模块包、签名、`package_get`、`preinstalled` 与生产边界 |
| [docs/legacy-module-paths.md](../../../docs/legacy-module-paths.md) | 判断旧组件是否仍被引用、哪些路径不能用于新模块 |
| [docs/networking.md](../../../docs/networking.md) | 默认拒绝的联网、root 策略、代理、nftables、浏览器拦截 |
| [docs/known-issues.md](../../../docs/known-issues.md) | 已知失败、修复状态和易误判的环境问题 |
| [docs/native-runtime-modules.md](../../../docs/native-runtime-modules.md) | 内置共享库、worker、QLibrary 插件和同版发布约束 |
| [docs/pi-ui-regression.md](../../../docs/pi-ui-regression.md) | 真实 Xorg、截图回归、启动层与主机/真机验收分层 |
| [docs/pbr-secure-v1/pbr-secure-v1.md](../../../docs/pbr-secure-v1/pbr-secure-v1.md) | 安全会话、控制面与业务面认证链路 |

构建入口以 `build_scripts/` 和当前文件为准，常见入口是 `./build_scripts/check_deps.sh`、
`bash build_scripts/build_terminal.sh`、`bash build_scripts/test_terminal.sh`；部署/上机验证
请走 `docs/DEPLOY.md` 和 `./build_scripts/verify_install.sh`。

## 不可违反的项目约束

- 主程序与 `libterminal_system`、`libterminal_music`、`libterminal_ui` 是同一版本的内置
  共享库，不是可热卸载插件；必须整体安装和回滚。外接模块由 worker 进程经 C ABI 和
  `QLibrary` 加载，生命周期、卸载顺序和 C++ 辅助接口不要混同；不要改成 QPluginLoader。
  调试回退 `ORANGE_PI_MODULE_INPROCESS=1` 不能作为隔离验收证据。
- 模块生产只走标准签名包链路：模块固件内嵌 `embedded_package.*`，Pi 通过
  `package_get` 下载并验签。不要恢复设备直连（`business_adapter`、`https_port`、
  `DeviceDirectPolicy`）或生产 `profile.preinstalled` 路径，也不兼容没有内嵌签名包的老固件。
- `ORANGE_PI_TEST_PREINSTALLED` 只用于离线演示/测试，通过
  `./build_scripts/build_terminal.sh --test-preinstalled` 构建；生产构建不得开启，模块清单中
  也没有该字段。测试预装不是交付路径。
- 传输模式按 `module-transport-v1` 的四种 `transport_mode`（`fixed_hotspot_lan`、`fixed_ble`、
  `dual_ble_first`、`dual_lan_first`）选择 LAN 或 BLE 业务会话。只有双模按优先级对链路故障
  回退，每次切换重新认证；token、证书/身份、挑战响应、密钥缺失等安全失败不回退。
  PBR1/LinkIt 只做控制面；BLE 下临时租用热点只用于包下载或 `ble_pair` 配对，业务仍留在 BLE。
- 旧组件只保留源码：`module_control_service` 仍被演示模块（如 `modules/bed-sensor`）引用，
  不要删除或恢复为生产路径；旧设备直连文档/组件不作为新模块依赖。判断以
  `docs/legacy-module-paths.md` 为准。
- 未经当前任务明确授权，不刷写 ESP、不停止/重启 Pi 服务、不切换版本、不连接设备。
  同步用明确路径与校验，不用宽泛的 `rsync --delete`；不覆盖私有配置、密钥和用户数据。
- 主机侧基线 Qt 6.5.3、C++17、CMake 3.21+。x86 构建、ARM64 交叉构建、Pi 运行是不同任务；
  交叉构建用匹配目标 Qt 的 sysroot/工具链，Pi 只运行目标机回归。正式构建关闭测试/审计开关，
  测试或演示构建不能代表生产。
- 部署后必须运行 `./build_scripts/verify_install.sh`；检查的是沙箱属性、代理/file-daemon
  服务、polkit 和运行时目录，任何 `[FAIL]` 都不能说“编译好了”。空用户库启动应进入首次设置向导。
- 真机 UI 验收使用真实 Xorg 和硬件 OpenGL；offscreen/host-test 只验证布局与逻辑。
  物理触摸、真实 USB 挂载、实际音频听感、模块握手等必须现场确认，不能用主机结果替代。

## 设备与证据边界

- 设备身份（USB by-id、芯片/容量、分区、服务、真实可执行文件与库映射）每次现场核对；
  历史设备索引、旧安装目录和旧检查报告不能推断当前在线或版本状态。
- 刷写前核对并备份固件/配置；备份、dump 和含凭据文件留在受限位置，不进入仓库或报告。
- 失败时保留日志与证据，区分服务未就绪、传输未认证、协议/数据面失败和慢启动超时。
