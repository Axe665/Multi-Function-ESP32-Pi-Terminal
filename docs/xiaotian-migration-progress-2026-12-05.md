# 啸天迁移进度（2026-12-05 凌晨）

> 用途：用户睡觉期间的交接记录。当前 Pi 处于**可用状态**；迁移只完成了
> 代码侧的 TLS 数据面合入，固件/插件/manifest 的切换**尚未执行**，原因见 §3。
> 下次接手先读 §3 的阻塞项，不要直接烧录。

## 1. 已完成并验证

| 项 | 证据 |
|---|---|
| 最新终端（`1ea0b18`）已交叉编译并替换 Pi 上的旧版 | `/opt/orange-pi-terminal/bin/orange_pi_terminal` 时间 04:59，md5 `ce7c51f8…`；`verify_install.sh` 全绿 |
| 啸天模块页重做（深色护墙 + 琥珀光束） | 应用页点「红外护栏」→ 模块页正常渲染，截图见 `/tmp/pi-mod-state2.png`（本机） |
| 助手 → 模块入口修通 | 助手面板「已连接模块」整行可点；点击后走应用页 `openModule` 路径，模块页正常打开（截图 `/tmp/pi-assistant-launch.png`） |
| 页面加载失败根因修复 | 新页面缺 `import "components"`，导致 `TrendChart/ActionButton is not a type`；补齐后加载成功 |
| 建议入口 `page.badge` TypeError 修复 | 改为固定 chip 宽度，不再引用不存在的属性 |
| TLS 数据面合入主仓 | `sdk/esp-firmware/esp/shared/module_data_service/{module_data_tls.c,include/module_data_tls.h,include/module_tls_identity.h}`；`module_data_service.c` 的 LAN 读写全部走 TLS；`S3_Pi_Module` 上报 `pin_sha256` |
| 花盆固件编译验证 | ESP-IDF 5.5.0，`S3_Pi_Module` 构建成功（`/tmp/esp-build-planter`，0x139570，16% 余量） |
| 本地提交 | `0a27726` 模块页/助手/工具链；`HEAD` 之后 TLS 合入提交（见 `git log -3`） |

## 2. 当前运行状态

- Pi：`raspberrypi@192.168.77.1`，用户服务 `pi-module-terminal.service`，窗口 1024×600（labwc/Wayland + XWayland）。
- 模块：`xiaotian-d885acddb3b8`，直连会话 `ready 模块已就绪（设备直连）`，pin 前缀 `none`（直连路径不要求）。
- 模块页：`/usr/lib/orange-pi-terminal/modules/xiaotian-81/qml/ModulePage.qml`（05:03 起为新版）。
- 备份：`~/orpi-pi-backup-20261205/`（旧 `/opt` 的 bin/lib/libexec/share、/usr/bin、/var/lib、systemd 单元、用户服务）。
- 旧固件/模块未动，HTTPS 直连仍可用。

## 3. 迁移阻塞（未执行烧录的原因）

1. **Pi 侧没有 81 的 profile。** `product-ble-hotspot-live-20261012.json` 的 `modules`
   只有 `80`；标准 LAN 会话在 `ConnectionManager::attach` 会因
   `s->profile` 为空直接 `error("缺少预置模块配置/认证信息")`。
2. **网段不对。** 啸天现在连家里 Wi-Fi（配对文件 host `192.168.31.166`，Pi `wlan0`
   是 `192.168.31.204` station）；标准插件要求固定 Pi 热点 LAN（花盆是
   `192.168.50.2:4580`）。迁移前必须确认：热点 SSID/密码、模块静态 IP、
   Pi 热点接口是否已拉起。
3. **证书 CN 不是 81。** 啸天 NVS 证书的 CN 是 `xiaotian-<mac>`；Pi 的
   `HotspotLanTransport` 在指纹之后还校验 `CN == module_id`（`"81"`）。
   需要给标准数据面单独生成 `CN=81` 的证书（建议 NVS key 用 `cert81/key81`，
   不覆盖 HTTPS 直连用的旧证书），并把新指纹写进 profile。
4. **标准插件要包。** 非直连路径会走 `download → verify → install`，而啸天
   固件没有内嵌签名包。两条路：
   - 固件内嵌包（`module_devkit.py prepare-firmware` + `EMBED_FILES`），或
   - 宿主改为「预装包优先」（`ConnectionManager::install` 先查
     `findPreinstalledPackage`，命中则跳过下载）。
   推荐后者先打通会话，再补内嵌包。
5. **token 对齐。** 标准会话的 `session_open.token` 来自 profile；啸天 NVS 的
   token 是 `190b6313…`（见配对文件），profile 必须用同一个值。

## 4. 下一步（现场确认后按顺序）

```bash
# 1) 确认热点与模块 IP（在 Pi 上）
nmcli device status
ip -brief addr show wlan0

# 2) 在 product.json 的 modules 下加 81（token 用配对文件里的值）
#    address 用模块在 Pi 热点网段的 IP，port 统一 4580
#    transport_mode=fixed_hotspot_lan, package_transport=data, module_id=81

# 3) 固件加标准数据面（TLS 4580）与 CN=81 证书，保留 HTTPS 过渡
# 4) 插件：on_data -> emit_event("status")、action -> send_data；
#    manifest: network_api=none, permissions=["transport.hotspot_lan"],
#    control_protocol=pogo-control-v1, data_protocol=module-defined-v1,
#    actions=[enable,disable,sync]
# 5) 宿主：install 时优先预装包（避免卡在下载）
# 6) 烧录前备份：
python -m esptool --chip esp32s3 -p /dev/ttyACM0 read_flash 0 0x1000000 \
  /tmp/xiaotian-flash-backup-$(date +%s).bin
# 只写应用区 0x10000，不做全片 erase
```

## 5. 已确认的产品决策

- pogo 拔开 = **继续监测**（花盆与啸天现状一致；`ConnectionManager.cpp` 的
  detach 只置 `contact=false`，数据会话继续）。迁移后保持这条语义，不额外加心跳。
- 迁移范围：全做；过渡期保留 HTTPS，标准数据面跑通后再删。
- 提交：本地 commit，不 push。
- 烧录：允许自主烧录 + 全片备份 + 失败回滚。

## 6. 回滚

```bash
# 终端：旧版已备份，覆盖回去即可
rsync -a ~/orpi-pi-backup-20261205/opt/ raspberrypi@192.168.77.1:/opt/orange-pi-terminal/
# 固件：烧录前 read_flash 的备份写回 0
# 服务：systemctl --user restart pi-module-terminal
```
