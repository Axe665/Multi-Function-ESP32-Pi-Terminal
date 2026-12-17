# 啸天红外护栏：硬件接线与运行语义交接

> 当前实现、四种传输模式与构建命令看 [README.md](README.md)；文档入口见 [项目文档总索引](../../../docs/README.md)。
> 本文保留历史上游交接中仍有效的硬件、接线、pogo 身份、运行语义和现场验收要点；
> 旧的独立面板、USB 工具与设备直连适配链路已移除，不再在本仓库提供。

## 范围

- 产品：啸天红外护栏 pogo 模块，`module_id` = **81 / 0x51**，装在终端桥板的 pogo 座上。
- 模块只走标准签名包链路：LinkIt 握手 → `module-transport-v1` → 认证的 LAN/BLE 会话；
  插件包由固件内嵌并由宿主下载验签。
- 固件不包含独立面板，也不暴露独立业务主机。本地诊断与配网走 USB 串口单行 JSON。

## 一、焊线

两块板断电后接线；端子左右位置取决于所焊连接器，不按外观猜针序，用万用表确认对应 GPIO。

| 桥板 | 红外模块板 | 作用 |
|---|---|---|
| GPIO17 / TX | GPIO18 / RX | 桥 → 模块 |
| GPIO18 / RX | GPIO17 / TX | 模块 → 桥 |
| GPIO21 / DET | GPIO21 / DET | 接触检测 |
| GND | GND | 共地 |

- **板间不接 5V 或 3.3V。** 各自供电，pogo 仅传信号；5 针连接器若剩一个位置，本版留空。
- 红外光耦 OUT 仍接 GPIO4；输出侧 3.3V/GND 沿用原接线，不接到 pogo。12V 不进 GPIO。
- USB 与外部 5V 同时供电前，先确认开发板的防倒灌设计。

## 二、运行逻辑

```text
pogo 碰接 → UART 身份握手 → 桥板通知宿主“触点接入”
                              （不携带个人登录凭据）
红外 GPIO4 → 模块状态机 → 认证 LAN/BLE 数据面 → 宿主的模块页与个人记录
```

- 上电联网但待机、不采样；软件“启用”后才监测。
- **pogo 拔开不停止无线、不改变 `enabled`、不结束个人会话**，只更新触点状态，监测继续；
  这样模块可以被拿走摆放。重新碰接再次握手。
- 软件“停用”清掉记录并停止采样，网络保留；之后可再启用，不必重新碰 pogo。
- 退出用户只结束个人记录，已启用的监测继续。记录每秒续租，**5 秒**未收到续租即结束并清空
  模块 RAM 事件；旧个人记录不会自动续给下一个用户。
- 无线断线重连属于通信恢复，不等于用户停用。
- ESP 复位总回待机（`enabled=false`），记录与登录态不持久化；宿主重新建立会话后按需启用。
- 64 条 RAM 环形事件缓存；采集历史不写 Flash。应用密钥与 Wi-Fi 配置保存在 NVS。

## 三、pogo 身份与传输

- 复用 LinkIt SDK，UART1 GPIO17/18、DET21；低速 115200 握手，运行态 2 Mbps；产品 ID **0x51=81**，
  握手类型映射 **XIAOTIAN**。ESP-NOW 关闭，SDK 不初始化 Wi-Fi 或切信道，不抢本应用无线。
- 触点进入有线态后每秒发一次配置帧（0x03），**每次按当前状态重建**，发完留 80 ms 再继续，
  避免桥板单接收槽被紧随的心跳覆盖。
- `module-transport-v1` 字段：`schema`、`transport_mode`、`package_transport`、`module_instance`、
  `pin_sha256`、`boot_id`；BLE/双模还带 `ble_name`、`ble_address`、`ble_key_ready`；
  取得 Wi-Fi 地址后带 `lan_address`、`lan_port`，未取得地址时省略这两项。
- `transport_mode` 由构建模式决定：`fixed_hotspot_lan`、`fixed_ble`、`dual_ble_first`、`dual_lan_first`。
  LAN-only 固件不上报 BLE 字段，也不链接 NimBLE。
- `pin_sha256` 来自本机 NVS 生成的 **CN=81** 证书（键 `cert81`/`key81`）；每次启动生成新的
  `boot_id`（32 位小写 hex）。旧独立主机身份的 NVS `cert`/`key` 会在启动时擦除。
- BLE 会话密钥（32 字节）只经 LAN TLS 写入 NVS `orpi_ble/session_key`；`ble_key_ready` 表示是否已写入。
  BLE-only 未配对时在 `lan_port` 打开临时 LAN 配对入口，配对成功后自动关闭；BLE/双模在已认证的 LAN
  会话中处理配对。密钥、token 与 Wi-Fi 密码都不写日志。
- `status` 的 `pogo.ready=true` 只说明初始化完成；`pogo.wired=true` 才表示当时处于握手后的有线态。
  断开后状态可能等待协议超时才刷新，不是精确触点测量仪。

## 四、构建与烧录

- 四种模式的构建命令见 [README.md](README.md)：`build_scripts/build_module_variant.sh` 按模式生成
  sdkconfig（包括 `CONFIG_BT_ENABLED`）；LAN-only 必须关闭 BT，BLE/双模开启 NimBLE 并持久化绑定。
- 分区表不变：`nvs 0x9000`、`phy_init 0xf000`、`factory 0x10000`，app 区 3 MB。16 MB DIO 40 MHz。
- **只写 0x10000** 即可升级，不动 NVS 就不会丢 token、证书、Wi-Fi 配置与 BLE 会话密钥；不要整片擦除。
- 新板会在首次启动时自行生成身份与 token，不能认为同固件的两块板密钥相同。
- 烧录前确认目标板与授权；不扫描自动刷其它板。不要把带凭据的 sdkconfig、token 或设备私有文件提交进仓库。

## 五、现状验收清单

以下为现场需要逐项确认的行为，硬件实测记录以现场结果为准：

1. 串口 `status` 返回版本、`device_id`、`pogo`、`ip`；`pogo.ready=true` 不等于已握手。
2. 桥板日志看到 XIAOTIAN / 模块帧 0x51；模块 `status.wired=true` 且 `rx_frames` 增长；
   桥板侧收到的 `module-transport-v1` 模式、实例、`pin_sha256`、`boot_id` 与配置一致。
3. LAN-only：Pi 能发现并凭 `pin_sha256` 建立 LAN 会话；启用/停用与插件包安装通过 `data` 通道完成。
4. BLE-only：未配对时宿主能连到上报的 `lan_address:lan_port` 完成配对（校验证书指纹与 CN），
   之后 `ble_key_ready=true`、配对入口关闭、BLE 会话可用；插件包经 Pi 热点到模块 4581 的只读 HTTP 获取。
   模块未加入 Pi 热点时，配对入口与热点包通道不可用。
5. 双模：宿主按模式优先顺序认证；仅在允许的链路故障时切换 lane，每次切换重新认证；
   token、证书、挑战响应、密钥缺失等安全失败不切换。任何时候只允许一条业务会话。
6. 先启用，拔开 pogo，再经认证链路遮挡/恢复，监测不中断；重新碰接可恢复握手。
7. 记录：启用后才能开始；退出用户只结束本人记录；停用后 `stable=-1`、`recording=false`，无线仍可达；
   5 秒租约到期后记录结束、事件清空。
8. 升级只写 app 时 NVS 保留；首次启动旧 `cert`/`key` 被擦除并打印一次日志；串口与日志不含 token、
   Wi-Fi 密码或 BLE 会话密钥。
