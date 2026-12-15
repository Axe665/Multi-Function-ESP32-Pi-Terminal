# 项目总览（给组员做资料用）

> 2026-12-04 审计后修订：设置分类数、ctest/UI 审计用例数与主页连接管理入口按代码校正。
> 原文生成于 2026-11-27，对应分支 `feat/xiaotian-next` @ `60dad81`（该 HEAD 已过期，仅记录出处）。
> 本文是"把项目讲清楚"的入口，讲**是什么**；实现现状以
> [`architecture/README.md`](architecture/README.md) 与代码为准。

---

## 一、这是什么

**Multi-Function ESP32 · Pi Terminal** —— 一个把「原生触屏应用 + 外接硬件模块 +
3D 打印结构」连起来的模块化终端。主机是一块 1024×600 的触摸屏（树莓派 4），
模块通过一块 ESP32 桥板用 pogo 触点接上来，插上就能用。
端侧还带本地 AI 建议（规则 + 270M 文案模型），可以接边、云做聚合分析。

三条产品线：

1. **原生应用**：浏览器、音乐、视频、电视、文件、计算器、便签、画图、天气、时间、桌宠。
2. **可插模块**：盆栽环境、床边守护、血压读数、红外护栏等，一个模块一个插件包。
3. **端-边-云**：端侧 HyperVisor 做假名聚合与建议，边做异常检测，云做报表与跨边对比。

---

## 二、目标设备与技术栈

| 项 | 值 |
|---|---|
| 主机 | Raspberry Pi 4（aarch64），1024×600 触摸屏 |
| 开发机 | x86_64 Linux（Ubuntu 24.04 / Debian 12 验证过） |
| 宿主框架 | C++17 / Qt 6.5.3 / QML（Material 风格），QtWebEngine |
| 桥板 | ESP32-S3，ESP-IDF 5.5.4，LinkIt 模块通道 + PBR1 控制面 |
| 模块固件 | ESP32-S3 / ESP32-C3，模块 SDK API v3 |
| 媒体 | libVLC（视频）、GStreamer（音乐/电视） |
| 语音 | vendored flite + 中文音节拼接；TTS 播报 |
| 本地 AI | llama.cpp（270M 文案模型）+ 规则/ONNX 判断 |
| 安全 | SQLCipher 用户库、polkit、systemd 沙箱、nftables 出网策略 |

---

## 三、仓库结构

| 目录 | 内容 | 体积（跟踪） |
|---|---|---:|
| `pi_terminal/` | 宿主程序：C++ 源码、QML、测试、打包 | 约 8 MB |
| `modules/` | 模块源码：页面、插件、固件、测试 | 约 24 MB |
| `resources/` | 运行期资源与模型：声库、字体、图标、提示音 | 约 211 MB |
| `third_party/` | 内置依赖：VLC 封装、llama、SQLCipher、OpenSSL、LVGL 等 | ~122 MB |
| `esp/` | ESP32 固件工程：控制桥与模块共享组件（模块固件在 `modules/<名>/esp/`） | ~5 MB |
| `module-devkit/` | 模块开发套件：模板、SDK 组件（示例已并入 `modules/`） | ~2 MB |
| `hardware/` | 3D 打印外壳、支架、装配图（STL / CAD） | ~16 MB |
| `docs/` | 文档：部署、网络、设备页、已知问题、代码地图、图片 | ~10 MB |
| `tools/` | 构建辅助脚本、模块索引测试 | ~192 KB |
| `build_scripts/` | 依赖检查、部署、验收、出 deb | ~76 KB |
| `contracts/` | 端-边-云数据契约（`orpi.telemetry.v1`） | ~68 KB |
| `training/` | 端侧模型的训练脚本与配置 | ~48 KB |
| `archive/` | 已移除（原为 2026-10-18 的模块交接包、啸天围界 mock 快照） | — |
| `debian/` | Debian 打包规则与安装后置脚本 | 小 |
| `toolchain/` `dist/` | 交叉编译 SDK（`dist/sdk` 约 3.1 GB，**不入库**） | — |

**不入库**（`.gitignore` 已排除，clone 后需要单独获取）：

- 构建产物：`pi_terminal/build-*/`、`**/build/`、`*.o`、`*.elf`
- 交叉 SDK：`dist/sdk/`、`toolchain/qt-6.5.3-aarch64/artifacts/`
- 语音模型大文件：`resources/models/advice/*.gguf`
- 缓存：`__pycache__/`、`node_modules/`、`sdkconfig`、`managed_components/`

---

## 四、端侧功能清单

### 原生应用（从应用抽屉进入）

| 应用 | 入口 | 说明 |
|---|---|---|
| 浏览器 | section 2 | QtWebEngine + Viper 扩展；独立网络栈走本地代理；网页视频可交给 VLC |
| 文件 | — | 浏览、双指/鼠标拖动滚动、双击打开、U 盘导出 |
| 音乐 | section 9 | 离线目录 + 在线歌单（网易云 API），按用户隔离登录态 |
| 视频 | section 10 | 本地视频 + libVLC；输出规格 480/720/1080p |
| 网络电视 | section 11 | HLS/直播线路，码率选择 |
| 计算器 / 便签 / 画图 | section 6/8/7 | 计算器历史、便签富文本、画图工具；均可导出 |
| 天气 | section 14 | 多数据源降级链（Open-Meteo / OpenWeather / 自定义 / MET Norway） |
| 时间 | section 12 | 世界时钟、校时、整点语音报时 |
| 设置 | section 4 | 13 类设置（见下） |
| 用户与权限 | section 15 | 账户、PIN、恢复码、安全状态、数据管理 |
| ~~连接管理~~ | ~~section 1~~ | **已下线**：并入「设置 → 设备与模块」；`Main.qml:4047` 只剩一个空占位 `Item` |
| 桌宠 | 彩蛋 | 可换角色、调大小与画质 |

### 设置（13 类，与 `pi_terminal/qml/SettingsPage.qml:15-28` 一致）

| # | 分类 | key |
|---|---|---|
| 0 | 网络 | `network` |
| 1 | 显示 | `display` |
| 2 | 个性化 | `personal` |
| 3 | 声音 | `sound` |
| 4 | 时间 | `time` |
| 5 | 天气 | `weather` |
| 6 | 浏览器 | `browser` |
| 7 | 用户 | `user` |
| 8 | 智能建议 | `advice` |
| 9 | 安全 | `security` |
| 10 | 开发者 | `developer` |
| 11 | 设备与模块 | `devices` |
| 12 | 关于本机 | `about` |

访客只看到 `devices` 一项。旧版「14 类」里的「无障碍 / 隐私与数据」已并入
「安全」「用户」等分类，不再有独立一级入口。

其中天气与浏览器是 2026-11-26 从功能页收编进来的，功能页不再有设置入口。

### 系统能力

- 用户体系：多用户、角色、PIN 解锁、恢复码、访客模式
- 解锁遮罩：异步认证的忙碌标记与收尾
- 网络：WiFi/热点、联网总闸、按功能联网权限（polkit 免密，root 只在安装时用）
- 隐私：记录保留期限、一键清除、假名聚合
- 建议：本地规则 + 270M 文案模型 + 云端降级链
- 模块：插件包（manifest + `.so` + QML），systemd 沙箱隔离
- 设备绑定：SQLite 全局表，管理员共同首绑

---

## 五、两条链路，一个会话

```
模块固件 ──UART(LinkIt v2.1)──► 桥板 MCU ──PBR1──► Pi 宿主
                                                │
                                          控制面：module_config
                                          （标准传输字段与证书指纹）
                                                │
                                          数据面：BLE / LAN 业务会话
                                                │
                                          插件包：package_get → 验签 → 安装 → 加载
```

- **控制面**：桥板透传模块自报的标准 `module_config`；宿主按 `TransportPolicy` 选择 BLE、热点 LAN 等传输策略。设备直连字段已从宿主移除。
- **数据面**：模块走标准 PBR 业务通道；插件跑在 `PrivateNetwork=yes` 的 worker 沙箱里。
- **会话状态机**：标准链路依次经过下载、校验、安装、加载，没有 `attached → ready` 的直连旁路。
- **插件包**：模块固件内嵌签名包，Pi 通过 `package_get` 下载并验签后加载。参考实现是花盆和啸天，口径见 [module-package-model.md](module-package-model.md)。

---

## 六、构建、运行、测试

### 本机（x86 开发机，Qt 6.5.3）

```bash
cd pi_terminal
cmake --build build-x86 --parallel 8
XDG_CONFIG_HOME=$(mktemp -d) XDG_DATA_HOME=$(mktemp -d) \
  ./build-x86/orange_pi_terminal --window-size 1024x600
```

### 交叉编译到 Pi

```bash
export ORPI_SYSROOT=... ORPI_QT_PREFIX=... ORPI_HOST_QT=/opt/Qt/6.5.3/gcc_64
cd pi_terminal && cmake --preset aarch64-cross && cmake --build --preset aarch64-cross
```

产物要求：`readelf -d` 的 RUNPATH 含 `$ORIGIN/../lib/orange-pi-terminal`，
`GLIBC` 最高不超过目标机版本（Debian 12 / 2.36）。

### 部署与验收

```bash
./build_scripts/deploy_pi.sh        # 脚本自己申请 root
./build_scripts/verify_install.sh   # 沙箱属性、polkit、服务状态，必须全绿
```

### 测试

```bash
ctest --test-dir build-x86 --output-on-failure   # 108 注册（2026-12-04 实测 1/108…108/108）
ctest --test-dir build-x86 -R "ui_responsive_touch|ui_highdpi_touch"   # 每个 51 cases 的 UI 审计
```

**注意**：`ctest` 必须带 `--test-dir build-x86`，否则会在源码目录生成 `Testing/` 垃圾。

---

## 七、文档地图

| 文档 | 用途 |
|---|---|
| [`README.md`](../README.md) | 项目介绍、交互式装配预览、仓库导航 |
| [`AGENTS.md`](../AGENTS.md) | 给接手的 AI/开发者的硬性要求（部署、验收、依赖边界） |
| [`DEPLOY.md`](DEPLOY.md) | 部署步骤与症状对照表 |
| [`module-package-model.md`](module-package-model.md) | **模块包与安装模型的唯一口径** |
| [`legacy-module-paths.md`](legacy-module-paths.md) | 过时旧组件与文档清单 |
| [`DEVICE_PAGES.md`](DEVICE_PAGES.md) | 设备直连模块宿主侧说明（**历史**，宿主支持已移除） |
| [`networking.md`](networking.md) | 联网权限、代理、fake-IP 共存 |
| [`known-issues.md`](known-issues.md) | 已知问题的现象/根因/修法/验证 |
| [`project-code-map.md`](project-code-map.md) | 自动生成的文件级代码地图（**注意：停在 11-07，偏旧**） |
| [`architecture/README.md`](architecture/README.md) | 端-边-云架构与实现核对（**表格部分偏旧**） |
| [`module-devkit/docs/DEVICE-DIRECT.md`](../module-devkit/docs/DEVICE-DIRECT.md) | 设备直连模块开发说明（**历史**，不要用于新模块） |
| [`hardware/`](../hardware/) | 外壳与支架的 STL/CAD 与装配说明 |
| [`docs/showcase/index.html`](showcase/index.html) | WebGL 3D 模型浏览页（克隆后本地打开） |

---

## 八、当前进度与注意事项

### 已经能用的（真机验证过）

- 模块插上识别、控制面握手、插件包加载、页面注入、建议链路
- 啸天红外护栏：固件 2.1 + 桥板透传 + Pi 面板 + 记录入库
- 用户体系、解锁、换人、数据隔离
- 浏览器/文件/音乐/视频/电视/天气/时间等原生应用
- 联网权限的 polkit 免密与 fake-IP 共存

### 还没修的问题（做文档时别写成已完成）

1. 桥板复位后 PBR1 序号永久拒帧（只打日志，不自愈）
2. 充电态恒 `Unknown`，界面永远显示「放电中」
3. 设备注册表 JSON→SQLite 无迁移，升级后旧归属失效
4. 账号 A→B 直切时模块数据被打成 `error`，要拔插恢复
5. 设置主页首帧有 2 条既有 QML 布局告警；UI 门禁抓不到（700 ms 后才挂监听）
6. `docs/architecture/README.md` 的「端侧实现状态」表已于 2026-12-04 按代码重写；如再发现冲突，以源码为准

### 树莓派

截至 2026-11-26，目标机失联（`enp2s0` DOWN，`192.168.77.1` 不可达），
真机相关验证全部待恢复后补做。

---

## 九、给组员的建议分工

- **写产品/功能文档**：从本文第四节出发，配合 `docs/DEVICE_PAGES.md` 与真机截图（`docs/figures/`）。
- **写技术方案**：`docs/architecture/` + `contracts/` + `module-devkit/docs/`。
  架构文档的状态表已于 2026-12-04 按代码重写，引用前先看表里的 `file:line`。
- **写操作手册**：`docs/DEPLOY.md` + `build_scripts/`，以 `verify_install.sh` 的输出为准。
- **写测试报告**：`ctest` 全量 + UI 审计每个用例 64 个布局用例（2026-12-05 起 `ui_responsive_touch` /
  `ui_highdpi_touch` 都是 Passed、0 error、0 skip），历史失败根因见 [`known-issues.md`](known-issues.md) 第 9 节。
- **做演示材料**：`hardware/` 的 STL、`docs/showcase/` 的 WebGL 预览、真机截图。
