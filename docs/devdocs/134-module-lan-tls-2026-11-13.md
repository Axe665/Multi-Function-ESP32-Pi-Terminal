# 134 · 模块 LAN 数据面改 TLS + 指纹登记（端到端打通）

日期：2026-11-13
范围：`ESP-Modular-Terminal-Service`（模块固件）、`S3_PiBridge_LinkIt_Host`（桥板）、`pi_terminal`

## 背景

133 打完桥板 attach 之后，模块会话卡在：

```
Module session state: 80 pogo-device-test error LAN 缺少已登记的证书指纹（pin_sha256）
```

`ConnectionManager::connectData()` 按 §0.8.1 要求 LAN 必须指纹固定，profile 里
`pin_sha256` 为空就拒绝建会话。而模块固件的数据面是裸 TCP
（`module_data_service.c` 的 `socket()/bind()/listen()/accept()`，WiFi 只做 STA），
给不出任何证书。这是模块固件与 Pi 端安全要求之间的架构冲突，只能改模块固件。

## 改动

### 模块固件（`esp/shared/module_data_service`）

新增 `module_data_tls.{h,c}`：

- mbedtls 服务端，`mbedtls_ssl_config_defaults(..., MBEDTLS_SSL_IS_SERVER, ...)`，
  最低 TLS 1.2；
- `module_data_tls_accept()` 在已 accept 的 fd 上强制握手，**失败即断开**——
  绝不回退裸 TCP，否则指纹固定机制形同虚设；
- 收发走 `mbedtls_ssl_read/write`，`tls_send/tls_recv` 用 lwip `send/recv`。

`module_data_service.c` 的 `service_task`：

- `accept()` 后先 `module_data_tls_accept()`，握手放在 `s_lock` 之外
  （ECDHE + 证书可能阻塞几百毫秒，占着锁会连带卡住 `send_json_locked` 的发布路径）；
- `send_all()`/`read_full()` 改为经 TLS；`s_client` 只保留给 `shutdown()`
  打断阻塞读；
- 断开时先 `module_data_tls_close()`（发 close_notify，需要 fd 还活着）再拆 TCP。

`module_tls_identity.h`：证书 + 私钥 + `MODULE_TLS_PIN_SHA256`。

### 指纹上报链路

模块 `main.c` 的 `s_module_transport_config` 增加 `pin_sha256`：

```json
{"schema":"module-transport-v1","transport_mode":"fixed_hotspot_lan",
 "package_transport":"data","pin_sha256":"<64 hex>"}
```

经 LinkIt `POGO_CMD_MODULE_CONFIG` → 桥板解析 → attach 的 `module_config` → Pi。

桥板只透传、不解析指纹内容；模块离线、LinkIt 离开 wired、配置非法时清空，
避免沿用上一块模块的指纹。

### Pi 端登记

`TransportPolicy::applyModuleConfig()`：

- profile 无 `pin_sha256` → 采用模块上报的值（首次登记，TOFU）；
- profile 已有且与上报不同 → **保留 host 值**并记警告。已固定的指纹不允许被
  模块单方面替换，否则模块能自己改写信任锚。

## 过程中发现的四个前提问题

这四处都不是 TLS 代码本身的问题，但不修就到不了 TLS 那一步：

1. **服务跑在 `--demo`**（`99-exec-usr-bin.conf`）。demo 分支把
   `hotspotLeaseRequested` 直接虚拟满足（`hotspotLeaseReady(instance, true)`），
   根本不调 `nmcli`，`pi-module-ap` 永远不激活。改为不带 `--demo` 后，
   `SystemTools::acquireHotspotLease` 才真正执行
   `sudo -n nmcli --wait 30 connection up pi-module-ap`。
   实测该命令本身在 Pi 上可用（免密 sudo 已配好）。
2. **证书 CN 必须是 module_id**。`HotspotLanTransport::onEncrypted()` 在比对完
   指纹后还校验 `CN == expectedModuleId`（80）。最初自签的 `CN=pogo-module-test`
   会在握手成功之后被拒。改用仓库预置的 `pi_terminal/.desktop/tls/80/cert.pem`
   （CN=80，2027-11 到期）。
3. **模块 token 为空**。`CONFIG_APP_PI_DATA_TOKEN` 默认 `""`，而 Pi profile 是
   `ESP_TEST_TOKEN`，`session_open` 的 `token_match` 会失败。
4. **静态 IPv4 未配**。Pi 热点是 `ipv4.method manual`（刻意不开 NAT/转发，
   模块只能访问 Pi 本身），没有 DHCP 服务器。模块默认 DHCP 拿不到地址，
   必须配 `192.168.50.2/24`，网关 `192.168.50.1`。

3、4 写进 `sdkconfig.defaults`。

## 验证

```
Module-provided config: pogo-device-test schema= module-transport-v1
  mode= fixed_hotspot_lan package= data
  pin= 060703bc9deeeceae96a688f043dc22041706b822e31a001b28af2a678391889
Module session state: 80 pogo-device-test connecting 正在按需启用模块热点
Session handshake selected: pogo-device-test hotspot_lan
Module session state: 80 pogo-device-test downloading_package 正在通过数据链路接收插件包
Plugin package chunk received: package.tar.zst offset= 24576 bytes= 205 total= 24781
Module session state: 80 pogo-device-test verifying_package 正在验证发布者签名
Module session state: 80 pogo-device-test loading_plugin 正在准备功能界面
```

模块侧同时可见：

```
I (88317) module_tls: TLS session established cipher=TLS-ECDHE-ECDSA-WITH-AES-256-GCM-SHA384
```

热点侧：`wlan0 192.168.50.1/24`，`192.168.50.2 lladdr 7c:4f:ad:1c:c0:74 REACHABLE`。

即：桥板 attach → 指纹登记 → 热点 → TLS + 证书固定 → 数据会话 → 插件包下载
（24781 字节完整）→ 发布者签名验证，全部通过。

## 剩余阻塞：插件 manifest 版本

`loading_plugin` 之后报：

```
Module session state: 80 pogo-device-test error platform/network/file API declaration missing or unsupported
```

`ModuleManager::verifyManifest()` 要求 manifest 是 v3：

- `platform_api == 2`
- `network_api ∈ {broker, none}`
- `file_api ∈ {none, home-read}`
- `data_schema` 必须是 object

而嵌入的 `smart-planter-3.0.0` 包（2026-11-09 构建）的 manifest 只有 id/
module_id/abi_version/qt_major/unload_contract/max_payload/protocols/capabilities，
缺上述字段。

修复需要**重新打包并重新签名**，签名密钥是 Pi 上的
`~/pi_debug/complex_qml_20261009/signing/private.pem`（与仓库里
`pi_terminal/.desktop/keys/private.pem` 不是同一把）。这条路没有动，
因为要动发布者私钥，且属于插件包内容层而非数据面。

## 复现

模块固件（`_esp-old` = ESP-Modular-Terminal-Service）：

```sh
cd esp/S3_Pi_Module
# 需要先备好 main/embedded_package.{json,tar.zst}（可从主仓库
# module-devkit/examples/smart-planter/firmware/ 复制）
source ~/esp/esp-idf/export.sh && idf.py set-target esp32s3 && idf.py build
python -m esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 write_flash \
  --flash_mode dio --flash_size 16MB --flash_freq 80m \
  0x0 build/bootloader/bootloader.bin 0x8000 build/partition_table/partition-table.bin \
  0x10000 build/s3_pogo_device.bin
```

桥板：见 133。Pi 端：`99-exec-usr-bin.conf` 去掉 `--demo`。

> 其中「剩余阻塞：插件 manifest 版本」已被 135-module-end-to-end-2026-11-14.md 取代（重新打包并签名后会话到 `ready`）；其余结论仍成立（2026-12-06 复核）。
