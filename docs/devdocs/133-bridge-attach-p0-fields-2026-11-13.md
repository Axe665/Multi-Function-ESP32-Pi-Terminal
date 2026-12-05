# 133 · 桥板 attach 补齐 p0-control-v1 字段（模块接入打通）

日期：2026-11-13
范围：`esp/S3_PiBridge_LinkIt_Host`、`pi_terminal/src/{transport,core}`

## 症状

Pi 端界面一直显示模块未接入。串口上有数据、握手能成功、桥板固件日志显示
`link event attach` 正常发出，但 `ConnectionManager` 从未收到 `attach`。

整条链上**没有任何一层报错**：transport 说"解密成功并分派"，上层
`HostEventDetector::consume` 直接 `return`，没有日志。

## 逐层定位结果

排查时先后排除了三个"看起来像"的原因，它们都不是真凶：

1. **加密帧没进事件处理** — 假象。日志被 `FBO_BLUR_RENDER` 刷屏后 `tail`
   截断，关键行被挤出去了。加大日志后确认帧已解密、已分派。
2. **`auth_seq` 被 replay 窗口拒绝** — 加了 verdict 日志后确认全部 `Accepted`。
3. **TTL 判龄过期** — `uptime_ms` 注入与 `EVENT_EXPIRED` 已在此前修掉。

真凶在 `PbrControl::validate`（`pi_terminal/src/protocol/control_event.cpp`）：
`p0-control-v1` 对 `attach`/`detach`/`status` 要求

```
schema == "p0-control-v1"   bridge_id(label)   key_id(2 hex)
boot_id(32 hex)             session_id(32 hex) uptime_ms(integer)
module_instance(label)      module_id(1..255)
slot_id(0..1)               binding_generation(32 hex)
event_id(1..2^32-1)         ttl_ms == 3000
```

而桥板 `pbr_send_frame` 只注入 `bridge_id` / `boot_id`（8 hex）/ `ttl_ms`，
`uptime_ms` 视事件是否自带而定。缺 `schema`、`key_id`、`session_id`、
`slot_id`、`binding_generation`，且 `boot_id` 只有 8 hex → 判
`INVALID_MESSAGE` → `HostEventDetector::valid()` 返回 false → 静默丢弃。

`pi_terminal/src/app/TerminalRuntime.cpp` 的 demo 路径里早就有一份完整的
字段清单（注释写明"必须补齐 … 否则会被静默丢弃"），与这次的问题同源。

## 修复

### 固件（`main.c` / `pbr_secure.{h,c}`）

`pbr_send_frame` 在已认证时统一注入规范前缀，事件自身仍只关心业务字段：

```json
{"schema":"p0-control-v1","bridge_id":"…","key_id":"24",
 "boot_id":"<32 hex>","session_id":"<32 hex>","binding_generation":"<32 hex>",
 "slot_id":0,"ttl_ms":3000,"uptime_ms":…, …}
```

- `pbr_secure_boot_id_hex32()`：`boot_id4` 左对齐补零到 32 hex。前 8 位必须
  与 `pbr_secure_boot_id_hex()` 完全相同——Pi 侧仍用它与 `hello_resp` 里的
  `boot_id4` 比对（§3.5）。
- `pbr_secure_session_id_hex()`：`SHA256(transcript_hash)[0:16]` 转 hex。二次
  哈希是为了让上报的会话标识不等于派生会话密钥的材料。`s_transcript_hash`
  在 `pbr_derive_keys` 里保存、在 `pbr_secure_init` 里清零。
- `binding_generation` 复用 32-hex `boot_id`：绑定代次随 boot 变化。
- `slot_id` 固定 0（LinkIt 单槽）。
- `pbr_secure_key_id()` 暴露握手用的桥板 key id，按 `%02x` 输出。

### Pi 端（`PogoControlTransport` / `HostEventDetector`）

只补日志，不改判定逻辑：

- `已认证但 bridgeToPiKey_ 长度≠32`：此前直接 `continue`，模块永远接不进来。
- `auth_seq 被拒`：打印 verdict、authSeq、last_accepted。
- `解密成功`：前 8 帧打完整明文，之后每秒一条摘要——否则"解密成功但后续被丢"
  与"根本没解密"在日志上无法区分。
- `分派 event=…`：把 transport 与上层的边界标出来。
- `p0-control-v1 校验拒绝`：打印 `reason` 与关键字段。`battery` / `pong` /
  `bridge_status` / `replay` 本来就不在控制事件集内（分别由电池通路、诊断通路、
  transport 序号告警消费），不报误警。
- `按 instance 的序号窗口拒绝`：桥板单独复位（USB 不掉）时序号回到 1，
  Pi 侧窗口还停在旧值，新会话事件会被判"回退"丢掉。

## 验证

烧录固件 + 部署 Pi 端后实测：

```
PBR handshake ok, session 455ddfc199222c50b3ee83c39ca04d0f
PBR event: 解密成功 auth_seq= 1 len= 453 plain= {"schema":"p0-control-v1",
  "bridge_id":"br-test-01","key_id":"24",
  "boot_id":"a24d86f9000000000000000000000000",
  "session_id":"548e72eb72063737c3a5e0d78559e400",…}
PBR event: 分派 event= attach event_id= 12
Module-provided config: pogo-device-test schema= module-transport-v1 mode= fixed_hotspot_lan package= data
Module session state: 80 pogo-device-test attached 检测到模块，Host 已完成唤醒确认
Module session state: 80 pogo-device-test connecting 正在连接模块
```

`battery` 事件同时恢复（此前因重复 `uptime_ms` 被 `payloadAcceptable` 整帧拒收）。

## 仍未打通：模块数据面

桥板层通了之后，模块会话卡在：

```
Module session state: 80 pogo-device-test error LAN 缺少已登记的证书指纹（pin_sha256）
```

`ConnectionManager::connectData()` 按 §0.8.1 要求 LAN 必须指纹固定，profile
里 `pin_sha256` 为空就拒绝连接（"空指纹等于不校验，宁可连不上也不降级明文"）。

但模块固件（`ESP-Modular-Terminal-Service`，本机快照 `_esp-old`，HEAD `16aebdd`）
的数据面是**纯 TCP**：

- `esp/shared/module_data_service/module_data_service.c` 用
  `socket()/bind()/listen()/accept()`，无 TLS 握手；
- `module_data_wifi.c` 只做 STA 连热点，无证书；
- 插件包走 `esp_http_server`，`package_url` 是 `http://192.168.50.2:4581`。

也就是说这套模块固件给不出证书指纹。这是模块固件与 Pi 端安全要求之间的
**架构冲突**，不是配置遗漏：要打通需要模块固件补 TLS 数据面（自签证书 +
把 SHA256 指纹上报给 Pi 登记），或改用带配对下发的 BLE 通道。

## 复现与回滚

- 固件构建：`cd esp/S3_PiBridge_LinkIt_Host && source ~/esp/esp-idf/export.sh && idf.py build`
- 烧录（串口在 Pi 上，CH343 `5CF8045563`）：停 `pi-module-terminal.service` 后
  `python3 -m esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 write_flash --flash_mode dio --flash_size 16MB --flash_freq 80m 0x0 bootloader.bin 0x8000 partition-table.bin 0x10000 s3_pogo_host.bin`
- Pi 端备份：`/home/raspberrypi/orpi-bin-backup-20261113`

> 其中「或改用带配对下发的 BLE 通道」已被 134-module-lan-tls-2026-11-13.md 的 LAN TLS 数据面取代：模块固件仍缺 `0xB1` 挑战应答，BLE 永远到不了 `session_ready`，不是可行备选（2026-12-06 复核）。
