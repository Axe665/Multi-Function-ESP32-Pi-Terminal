# 模块 BLE / LAN 传输路线与 BLE 数据面加密

> 文档入口：[项目文档总索引](../README.md) · [通用传输运行时](generic-module-runtime.md) · [蓝牙设置页](bluetooth-settings.md) · [模块包与安装模型](../module-package-model.md)

本文是模块 BLE / LAN 多传输路线的实现契约。适用对象：`esp/shared/module_data_service`、
`modules/smart-planter/esp`、`modules/xiaotian/esp`、`pi_terminal`、`mtcli` 与模块插件包。

## 1. 传输模式

模块在 LinkIt 握手的 `module-transport-v1` JSON 里上报下面四种 `transport_mode`：

| `transport_mode` | 固件种类 | 启动的服务 | 插件包通道 |
| :--- | :--- | :--- | :--- |
| `fixed_hotspot_lan` | LAN-only | 仅 LAN 业务服务（TLS + mDNS）；不编译 BLE 源码（IDF 组件依赖表保留 `bt` 槽位以满足早期依赖展开，但 `CONFIG_BT_ENABLED=n` 时不产生任何 BLE/NimBLE 代码或符号） | `data` |
| `fixed_ble` | BLE-only | BLE GATT；WiFi 用于 LAN 配对入口与热点插件包（`hotspot_lan`） | `hotspot_lan` |
| `dual_ble_first` | 双模 | LAN 业务服务 + BLE GATT；宿主优先 BLE，链路故障时回退 LAN | `data` |
| `dual_lan_first` | 双模 | LAN 业务服务 + BLE GATT；宿主优先 LAN，链路故障时回退 BLE | `data` |

宿主不再接受旧的“单模式”假设：`TransportPolicy` 必须同时支持以上四种值。

```text
host_profiles[module_id].address / port   宿主配置的 LAN 目标（可选）
module_config.lan_address / lan_port      模块当前 LAN 实际地址（可选；WiFi 拿到地址后上报）
```

- 宿主连接 LAN 时优先使用模块上报的 `lan_address/lan_port`，缺失时回退 profile 的
  `address/port`；两者都没有则报告“缺少 LAN 目标地址”，不是链路故障。
- 双模、LAN-only 与 BLE-only 的 Wifi 管理仍由固件各自负责；LAN-only 固件不得包含任何
  BLE/NimBLE 源码或符号。
- 双模固件同时启动两个服务；同一时刻只允许一条业务会话。宿主切换 lane 时先关闭旧
  transport，再在新 lane 上执行 `session_open`，每次切换都必须重新完成该 lane 的认证。

### 1.1 宿主回退规则

- 允许回退的故障（link failure）：发现超时、连接失败、非预期断开、写超时、TLS/TCP 链路
  错误、链路层配对失败/超时。
- 不允许回退的故障（security failure，直接 `error`）：token 不匹配、证书指纹/CN 不匹配
  （`IDENTITY_REJECTED`）、BLE 会话密钥缺失（`TRANSPORT_SECURITY_REQUIRED`）、挑战-响应
  HMAC 不匹配、协议身份（module_id / module_instance / version / seq）不匹配。
- 单次 attach 或手动重试周期内最多切换 lane 3 次；每次切换重新认证；一次成功连接不重置
  计数，只有新的 attach 或用户手动“重试”才重置。
- 自动回退只发生在双模模式；LAN-only 与 BLE-only 的链路故障保持原有 `data_lost` 重试
  逻辑（不换 lane）。
- 热点策略：`LanOnly` 与 `dual_lan_first` 始终需要 Pi 模块热点；`dual_ble_first` 只在
  尝试 LAN（初始 BLE 缺少密钥需 LAN 配对、或 BLE 回退 LAN）时才申请热点。
- 手动断开（所有模式统一）：用户点“断开”后停止业务会话并抑制该实例的自动重连，直到
  用户点“连接”或模块物理重新插拔（attach 触点经历 detach 再 attach）；非预期丢失仍然
  自动重连/回退。模块主动请求断开且 `auto_reconnect=false` 时沿用同一抑制规则。
  卡片在手动断开后仍保留并显示“已断开”，提供“连接”操作。

## 2. 模块上报字段（module-transport-v1）

在原有 `schema`、`transport_mode`、`package_transport`、`module_instance`、`pin_sha256`
基础上新增（均由模块在每次 LinkIt 配置帧里按当前状态重建）：

| 字段 | 类型 | 说明 |
| :--- | :--- | :--- |
| `boot_id` | string，32 位小写 hex | 每次启动重新生成（16 字节随机数）。BLE 模式必填；LAN-only 可省略 |
| `ble_name` | string | BLE GAP 名。BLE 模式必填 |
| `ble_address` | string `aa:bb:cc:dd:ee:ff`（小写冒号） | 模块 BLE MAC。BLE 模式必填 |
| `ble_key_ready` | bool | 模块 NVS 中是否已有 32 字节 BLE 会话密钥。BLE 模式必填 |
| `lan_address` | string IPv4 | 模块当前 LAN 地址；未拿到地址时省略 |
| `lan_port` | number | LAN 端口；与 `lan_address` 一起出现 |

宿主 `TransportPolicy::applyModuleConfig()` 校验：字段存在但类型/格式错误→整份配置无效；
BLE 相关模式缺少 `boot_id/ble_name/ble_address/ble_key_ready`→配置无效。LAN-only 固件不
上报 BLE 字段。宿主把校验通过的值写入会话 profile（`boot_id`、`ble_name`、`ble_address`、
`ble_key_ready`、`lan_address`、`lan_port`），模块上报值优先于 profile 中静态的
`ble.device_name` / `ble.address`。

当 `package_transport=hotspot_lan` 且模块上报了 `lan_address/lan_port` 时，宿主把
`package_url` 设为 `http://<lan_address>:<lan_port + 1>`（模块的热点 HTTP 包接口固定
使用数据端口 + 1，例如 4581）；profile 中手写的旧 `package_url` 不得覆盖模块当前地址。

## 3. BLE 数据面安全（F-REVIEW-2 §D2）

- 链路层：NimBLE SMP，`NoInputNoOutput` + Just Works 可接受，LE Secure Connections +
  bonding（`CONFIG_BT_NIMBLE_NVS_PERSIST=y`）；GATT 写特征带 `BLE_GATT_CHR_F_WRITE_ENC`，
  未加密链路不能写入挑战帧与业务帧。`token` 与业务数据只在加密链路上传输。
- 应用层：模块 NVS（命名空间 `orpi_ble`，键 `session_key`）保存 32 字节会话密钥。
  连接后宿主发送 `0xB1 ‖ 32 字节随机 challenge`；模块回复
  `0xB1 ‖ HMAC-SHA256(key, challenge ‖ module_id 十进制 ASCII ‖ boot_id ASCII)`。
  HMAC 只用于证明模块持有密钥；数据机密性由 BLE 链路层加密提供，不做应用层 AEAD。
- 密钥不存在时模块不回应挑战、拒绝 BLE `session_open`；宿主没有 32 字节密钥时在 BLE
  连接前直接失败（`TRANSPORT_SECURITY_REQUIRED`），不能明文降级。
- BLE 链路断开时，模块立即作废当前位于 BLE lane 上的数据会话（清 `session_ready`、收发序号与待处理断连状态）。重连后必须重新完成挑战-响应并由宿主发送 `session_open`；在认证完成前周期业务数据不得发出，否则宿主按 fail-closed 记 `TRANSPORT_SECURITY_REQUIRED`（`business data before authentication`）。
- BLE 断链后模块继续重新广播；若约 2 秒内宿主未重连，模块主动重启 NimBLE GATT 服务并按 2s→4s→8s…最多 60s 退避重试，直到重新收到连接事件。重启只影响 BLE 服务，LAN/双模的 LAN 会话与监测状态不受影响；宿主侧仍按既有节奏重试连接。
- 单条业务 payload 上限 512 字节不变；BLE 传输层负责 20 字节分片/重组，对上层透明。
- 业务消息 `data` 的 `payload` 是插件数据的 base64；外层 JSON 开销使 BLE 上插件载荷
  约 260–300 字节。超过上限返回 `INVALID_MESSAGE`，不截断。

### 3.1 BLE 会话密钥配对

密钥只通过 LAN TLS 通道下发（模块证书指纹由 `pin_sha256` 固定）：

- 双模 / LAN 固件：在已认证的 LAN 业务会话里发送
  `{"event":"ble_pair","version":1,"module_id":N,"module_instance":"...","seq":N,"key":"<base64 32B>"}`；
  模块存 NVS 后回复 `ble_pair_ack`（`ok`、`key_ready`、可选 `error`）。已配对模块可用同一
  命令替换旧密钥。BLE lane 上不处理 `ble_pair`。
- BLE-only 固件：未配对时由固件在 `config.port` 上临时开启 LAN 配对入口（4 字节大端长度 +
  JSON + 4 字节小端 CRC32，TLS 服务端）。宿主连接 `lan_address:lan_port` 并校验证书
  `pin_sha256` + CN 后发送带同一 `token` 的
  `{"event":"ble_pair","version":1,"module_id":N,"module_instance":"...","token":"...","seq":1,"key":"<base64 32B>"}`；
  模块校验 token 后保存密钥、回复 `ble_pair_ack` 并自动关闭配对监听（不提供业务会话、
  不广播 mDNS）。配对成功后入口不再打开；BLE-only 重新配对需要清空模块 NVS 密钥
  （恢复出厂）后重启，双模可通过已认证 LAN 会话重新配对。
- 宿主密钥存储：按设备（`deviceUid`，缺失时用 `module_instance`）保存在本机
  `QSettings`（键 `ble/sessionKey/<id>` 或等价独立文件，权限 0600），不写日志。
- 自动配对：仅当当前为已登录非访客用户且访问门控判定可使用该设备时；模块上报
  `ble_key_ready=false` 或宿主本机无密钥时自动执行一次。双模经 LAN 业务会话；BLE-only
  经 LAN 配对入口。手动“重新配对”只允许设备所有者或管理员，经已认证 LAN 会话执行。
- 双模首次无密钥：初始走 LAN 完成配对（BLE-first 模式也如此），配对成功后切回 BLE；
  这次切换计入 3 次上限，但密钥缺失本身不算“链路故障”。

## 4. 访问门控（审批是使用前提）

- 未审批用户只能看到模块卡片/状态与“申请/等待”入口：不能打开模块页面、不能读写
  appData/appStorage、不能执行模块动作、不能触发建议/上游数据处理、不能自动入库。
- 后端强制：`ModulePageHost::load`、`ModuleDataApi` 全部读写、`ModuleAdviceApi`、
  `ConnectionManager::receive/action`、worker 加载、Hypervisor 自动建议/`db.grant`、
  `mtcli` 使用模块数据都必须检查门控；仅隐藏 QML 不算。
- 授权按设备实例（deviceUid + module_instance），不是 module_id。
- 设备有效所有者/审批者 = 首个所有者 + 当前所有启用状态的管理员（`admin && !disabled`）；
  不再把历史 `kind=admin` 行当权限依据，新管理员无需批量回写。
- 首次绑定：首个登录并完成信任的用户自动成为所有者并使用；其他用户需要审批。
- “仅本次使用”删除；审批通过是使用的前提。访客/未登录/锁定/`mustChangePin` 均拒绝。
- 已批准用户的解绑必须撤销其已批准请求并清本机绑定；`bound_devices` 只是本机缓存，
  全局 `device-registry.db` 是权威。
- 所有者删除：待审批请求保留给管理员；已批准继续有效；首所有者行删除但设备在有启用
  管理员时不消失；不转移数据；删除该用户的所有数据文件（含 AppConfig/AppLocalData）。
- 撤销后立即停止新的读/写/建议/页面；历史数据保留在个人库并纳入个人完整备份，重新
  批准后恢复访问。
- 锁屏：已批准用户的模块后台采集与自动建议继续；现有显示/播报系统行为不变；未批准、
  访客、未登录、`mustChangePin` 绝不采集。
- 稳定错误码：`MODULE_ACCESS_NOT_APPROVED`、`MODULE_ACCESS_PENDING`、
  `MODULE_ACCESS_GUEST`、`MODULE_ACCESS_UNBOUND`、`MODULE_ACCESS_OWNER_UNAVAILABLE`、
  `MODULE_ACCESS_REVOKED`，以及既有 `SESSION_REQUIRED`、`SESSION_LOCKED`、
  `SESSION_PIN_CHANGE_REQUIRED`。

## 5. 蓝牙设置页

- 新设置分类“蓝牙连接”（短标题“蓝牙”），所有已登录非访客用户可操作；位置在“网络”之后，
  用 key 查找分类索引，不再新增硬编码下标。
- 使用独立 BlueZ D-Bus 后端（`QDBusConnection` + `ObjectManager.GetManagedObjects` +
  `Device1`/`Adapter1`）；BlueZ 是配对与已知设备的唯一事实来源，不缓存未配对设备用于
  连接。模块地址在设置页与动作层双重过滤。
- 应用内配对码（PIN/Passkey/数字比较）由自定义 `org.bluez.Agent1` 处理；普通用户被
  BlueZ 拒绝权限时优雅降级为“配对助手不可用”，并记录所需 D-Bus policy/特权助手方案。
- 每设备按设备声明的 profile UUID 连接/断开；常见 profile 显示中文名，未知显示原始 UUID；
  不管理音频 codec/路由与 RFCOMM/SPP/BLE GATT 数据。
- 保留系统工具快捷面板；`debian/control` 增加 `Recommends: bluez`；BlueZ/适配器/权限
  缺失时运行时降级，不影响其他设置页。
- 模块 BLE 配对/连接操作仍位于“设备与模块”页的模块区，不放在旧“配对”区。

## 6. 固件构建

`module-devkit/firmware-build.sh MODULE_PROJECT MODE BUILD_DIR`，`MODE` 取值：

| MODE | transport_mode | BT_ENABLED | 包通道 |
| :--- | :--- | :--- | :--- |
| `LAN` | `fixed_hotspot_lan` | n | data |
| `BLE` | `fixed_ble` | y | hotspot_lan |
| `DUAL_BLE_FIRST` | `dual_ble_first` | y | data |
| `DUAL_LAN_FIRST` | `dual_lan_first` | y | data |

固件工程 Kconfig 使用四个枚举值；LAN 模式生成的 sdkconfig 必须关闭 `CONFIG_BT_ENABLED`。
