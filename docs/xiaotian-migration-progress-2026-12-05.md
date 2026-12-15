# 啸天迁移进度（2026-12-05）

> **历史文档，不代表当前实现。** 当前生产已移除设备直连和预装包，文中 `preinstalled=true` 等描述只记录当时状态。当前口径见 [module-package-model.md](module-package-model.md)。

> 当前状态：**迁移已打通到「标准插件 LAN 会话 ready」**；数据和绑定页还需要
> 一个登录用户才能最终验证（LaneGate 按设计拒绝未登录业务数据）。
> 隧道/固件/插件/manifest/宿主已全部改完并烧录。
>
> **固件源码位置**：`modules/xiaotian/esp/`（2026-12-14 从 PR #75 的
> `projects/xiaotian-pogo/firmware/` 整理进来；旧的 `projects/xiaotian-pogo/`
> 已删除）。形态是过渡版：HTTPS 8443 保留 + 标准 LAN 4580。

## 1. 已完成

| 项 | 证据 |
|---|---|
| 最新终端（`1ea0b18`）交叉编译并替换 Pi 旧版 | `/opt/.../bin/orange_pi_terminal`；`verify_install.sh` 全绿 |
| 啸天模块页重做（深色护墙 + 琥珀光束） | 应用页点「红外护栏」正常渲染 |
| 助手 → 模块入口修通 | 整行可点；走应用页 `openModule` 路径 |
| TLS 数据面合入主仓 | `module_data_service/module_data_tls.*`；花盆固件编译通过 |
| 啸天标准 LAN 数据面 | 用共享组件 `esp/shared/module_data_service`（**没有**自研 `data_lan.c/h`），TLS 服务端监听 **4580**；证书 **CN=81**（NVS `cert81/key81`）；源码见 `modules/xiaotian/esp/main/node_main.c` 的 `init_identity81()` |
| 固件配置上报 | `module-transport-v1` 改为 `{transport_mode, package_transport, pin_sha256, module_instance}`，去掉 `business_adapter/https_port` |
| 插件标准模式 | `pi_module_on_data` 解析推送、`send_data` 下行、manifest 改 `network_api=none` / `transport.hotspot_lan` / `pogo-control-v1` |
| 宿主预装包短路 | `ConnectionManager::install` 命中 `preinstalled` 时用 `findPreinstalledPackage` 直接加载，不走下载/验签 |
| nft 出站白名单 | `net-egress.sh` 私网 TCP 放行 `443, 8443, 4580` |
| 账户绑定兜底 | 桥板当前不上报 `module_uid`，宿主用实例名 SHA256 派生稳定指纹并打 `qWarning`；绑定判定已出现 `FirstBind` |
| Pi 热点 | SSID `PI_MODULE_NET`，WPA2，密码 `xiaotian-pi-2026`；模块 DHCP 固定 `192.168.50.211` |
| Pi profile 81 | `product-ble-hotspot-live-20261012.json` 增加 `address=192.168.50.211`、`port=4580`、`token`、`pin_sha256`、`preinstalled=true` |

## 2. 当前现象

- 模块会话：`attached → connecting → loading_plugin → ready 模块已连接`（标准 LAN，不是直连）。
- 数据帧已到宿主机，但被 `LaneGate` 拒绝：`business data rejected by lane gate: no active session`。
  这是设计中的用户闸门：**未登录不允许消费模块业务数据**，不是协议故障。
- 绑定判定：`device binding: xiaotian-… 18606a16… FirstBind`，同样要等登录用户才落库。

## 3. 需要验证（登录一次即可）

1. 在 Pi 屏上登录管理员（PIN）。
2. 期望日志：`Module data received: module_id=81 … payload_bytes=…`，
   `device binding: bound … to <user>`，绑定页出现「红外护栏」。
3. 页面指标应显示 `监测中 / 触发次数 / 无遮挡 / 触点帧`。

## 4. 回滚

- 终端：`~/orpi-pi-backup-20261205/`（旧 `/opt`、`/usr/bin`、用户库、systemd）。
- 固件：**旧的 `/tmp/xiaotian-flash-backup-20261205.bin` 已不存在**（/tmp 被清）。
  现在回滚用源码重建：`cd modules/xiaotian/esp && idf.py -B build build`，
  再 `esptool write_flash 0x10000 build/xiaotian_io4_probe.bin`。
- 热点/配置文件备份：`product-…json.bak-20261205-mig`、`xiaotian-device.json.bak-20261205`。

## 5. 已知未做

- 桥板固件未升级，`module_uid` 仍由宿主派生（桥板升级后自动切回真实指纹）。
- `package_get/package_chunk` **已在固件里实现**（`embedded_package.*` 内嵌真实签名包）；
  Pi 侧目前仍靠 `preinstalled=true` 短路，要切标准下发需改 profile 并补
  `module_install_helper` 的 polkit 策略。
- HTTPS 8443 保留为过渡回退；确认稳定后再删 `business_adapter` 相关死代码。
