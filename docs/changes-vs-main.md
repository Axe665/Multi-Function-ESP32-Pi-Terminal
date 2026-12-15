# 相对 main 主线新增了什么（2026-12-06）

基线：`origin/main` @ `4aa50a0`（2026-11-23）。本分支从 `ce2e0e6` 分出，累计 426 个提交，
覆盖 11-14 ～ 12-06 的进度，并按你的仓库规范做了目录归位与清理。
按「用户可感知 → 工程」排序；提交粒度的过程记录见早期开发日志（已移除，续编到 136）。

## 1. 用户能感知的变化

- **模块数据面打通**：插上模块不再只显示「已连接」，助手页那一行显示
  `24.3 ℃ · 60 %RH · 300 lux` 这样的实时摘要（manifest 的 `summary` 数据胶囊）。
- **建议链路可用**：模块页开着时每 30 秒自动记一帧（页面自己写库），规则引擎的
  5 分钟窗口才有输入；点「提建议」不再掉线重连（mTLS 客户端配置改为缓存复用，
  修掉和模块 TLS 连接抢 OpenSSL 运行时导致的 `expecting an rsa key`）。
- **设置页图标不再变拼图**：`iconName` 指向不存在的 SVG 会静默退化成占位图；
  「文案模型」的星标与「互联网」的地球都换成了存在的图标。
- **音乐服务能起来**：`server.cjs` 的 `require('@neteaseapireborn/api/server')` 补 `.js`
  （该包没有 `exports` 子路径，新版 Node 直接 `Cannot find module`）。
- **桌宠能联网装角色**：新增 `pet` 出站通道（34008），`character_worker.py` 走
  `HTTPS_PROXY`；目录解析不再撞 GitHub API 限额；依赖（JDK 17 / ffmpeg / espeak-ng）进 Depends。

## 2. 协议与模块

- **模块 API v3**：`PI_MODULE_API_VERSION 3u`，`platform_api=2`、`min_host_api` 1–3、
  `data_schema` 成为加载前置条件（缺了直接 `MANIFEST_SCHEMA_MISSING`，不做 legacy 兼容）。
- **每台设备自己的 TLS 身份**：模块首次启动在 NVS 生成 P-256 自签证书（CN = 十进制 module_id），
  指纹经 `module_config.pin_sha256` 上报做 TOFU 登记；宿主 `ConnectionManager` 强制校验，
  没有 pin 直接拒连。以前所有 S3 共用仓库里那把 module 80 私钥。
- **数据面统一为 TLS**：`module_data_service` 是 TLS 1.2+ 服务端（`module_data_tls.c`），
  端口 4580，帧格式 4B 大端长度 + JSON + 小端 CRC32，上行 ≤512B。
  **BLE 只有 GATT 分片**，缺宿主强制的 `0xB1` 挑战应答，业务会话到不了 `session_ready`。
- **模块下行通道**：`send_data` 曾实现成「发一条上行 sample」，现在走真正的 `reportDownlink`。
- **xiaotian 迁标准插件**：从独立面板变成 `modules/xiaotian/`（`xiaotian.ir_fence`），
  固件源码在 `modules/xiaotian/esp/`（过渡版：HTTPS 8443 保留 + 标准 LAN 4580）；
  旧独立基线 `projects/xiaotian-pogo/` 已删除。
- 契约新增 `contracts/`：`orpi.telemetry.v1` 补 `label`/`unit`/`table`/`package_id`/`decimals`
  与 `privacy.suppressed`；`data_schema` 的 `kv_keys` 放宽成 `^[A-Za-z0-9_.-]{1,64}$`。
  `k` 的 `minimum: 5` **没动**（`k=1` 只是调试档，四个后果写在 `contracts/README.md`）。

## 3. 联网与安全

- **出站通道从 7 条变 8 条**：`browser/music/tv/qml/timesync/updates/advice/pet`，
  端口 34001–34008，策略文件 `version 5`；`advice` 默认放行、`pet` 默认关闭，其余默认拒绝。
  `NetworkGate` 的本地覆盖入口 `setAdviceAllowedFromUi()` 已删除，开关只能落盘再 refresh。
- **代理引导**：已废弃的 `orange-pi-net-proxy.service.d/10-policy-bootstrap.conf` 删除，
  引导逻辑折进主单元的 `ExecStartPre`（带 `+` 以 root 绕过沙箱，八进制转义写合法 JSON）。
- **egress**：`PROXY_PORTS` 覆盖 34001–34008，出口端口改由
  `/etc/orange-pi-terminal/egress-tcp-ports` 派生，绑 `app.slice` level 4。
- **群组上报**：端 `ServerSideAggregator` 与边 `EDGE_K_MIN` 都是 k=5；
  端侧支持 `ORANGE_PI_AGG_MIN_K` 覆盖，但会在日志里喊 `*** 群体上报门限被调成 k=N ***`。

## 4. 构建与打包

- **两个 deb 入口**：`build_scripts/build_deb.sh`（本机架构）+ `build_scripts/build_deb_arm64.sh`
  （交叉 arm64）。Qt 6.5.3 随包打进 `/opt/orange-pi-terminal/qt`，安装时不需要联网拉 Qt。
- `debian/control` 的 `Depends` 补全：`pkexec`（Debian 12 从 polkitd 拆出）、`libvlc5` /
  `vlc-plugin-base`、GStreamer 全套、`libmbedx509-1`、整套 xcb 与 WebEngine 依赖、
  `fonts-noto-cjk`、`ffmpeg`、`espeak-ng`、`avahi-utils`、`udisks2`、`network-manager`、
  `openjdk-17-jdk-headless`、`xvfb`。
- `stage-deb.sh`：修掉引用不存在的 drop-in 导致 `set -e` 当场退出；Qt 解包同时接受
  单文件 `.tar.zst` 与分卷 `.part*`；新增 `*.mp4` 清除兜底（测试素材不进包）。
- `postinst` 建 `/opt/orange-pi-terminal/lib/orange-pi-terminal/modules`、
  `/var/lib/orange-pi-terminal/{users,exports}`、`/etc/orange-pi-terminal`，解析终端用户并写
  `terminal-user`，清理旧 `/usr` 残留；全局启用用户单元 `pi-module-terminal.service` 与
  `orange-pi-file-daemon.service`，启用系统级 `net-proxy`、`orpi-egress`、`mt-hypervisor.socket`；
  `orpi-wifi-failover.timer` 只装不启用。
- `network_proxy` 补 `INSTALL_RPATH`（独立单元启动，缺 RUNPATH 会 `status=127` 反复重启）。

## 5. 文档、技能与第三方

- `docs/` 新增：`design/`（设置设计系统 v1.3 + Material 3 参考）、`PROJECT-OVERVIEW.md`、
  `THIRD-PARTY-CREDITS.md`、`DEVICE_PAGES.md`、`agent-handover.md`；
  历史开发日志从 53 续编到 136（该目录已移除）。
- `skills/` 四个项目技能：`esp32-pogo-debugger`、`deb-packaging`、`pi-settings-ui`、`orpi-acceptance`（端–边–云验收工具链）。
- `module-devkit/` 按当前实现重写：能力边界（LAN 可用 / BLE 封锁）、模板固件
  （`main/idf_component.yml`、0x177000 分区、运行期 TLS 身份）、`summary`/`stale_after` 校验。
- `models/` 与 `training/` 入库（影子学生模型与训练脚本）；`.orpi` 产物入库、`.onnx` 走 Release。

## 6. 仍与 main 不同的取舍

- 仓库体积：`toolchain/` 的 SDK 走 GitHub Release 分片按需下载，不再随仓跟踪二进制。
- `sdk/` 已按 `#73` 删除，固件提升为根 `esp/`；`archive/` 曾同步提到根目录，现已移除。
- `deb-packaging/` 整目录删除（`debian/` 的旧副本已不同步，依赖清单并入 `docs/deb-packaging.md`）。
- `_learn/`（会话笔记 + 含 PIN/MAC 的真机截图）不入库。
- 未实现：`trend-mlp.onnx` 产物、BLE 的 `0xB1` 挑战应答、`multiarch`/`-dbgsym` 包。
