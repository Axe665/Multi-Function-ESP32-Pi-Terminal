# 桥板固件(S3_PiBridge_LinkIt_Host)与 RC522 NFC 读卡

> 角色：控制桥 ｜ 不是模块 ｜ 目录：`esp/bridge/S3_PiBridge_LinkIt_Host/`
>
> 文档入口：[项目文档总索引](../../../docs/README.md) · [NFC UID 匿名化设计](../../../docs/design/nfc-uid-anonymization.md)

> **设备直连已移除**：旧设备直连字段 `business_adapter`、`https_port` 已从桥板固件删除，不再解析也不再转发；新模块只上报 `module-transport-v1` 的标准字段。模块包口径见 [module-package-model.md](../../../docs/module-package-model.md)，当前传输契约见 [module-ble-transport.md](../../../docs/design/module-ble-transport.md)。

本工程是 ESP32-S3 桥板固件:通过板载 CH343 USB-UART 以 PBR1 二进制帧与电脑/树莓派通信,通过 UART1 承载 LinkIt 模块通道。RC522 读 UID 后会在桥板内计算 HMAC 索引再上报,原始 UID 不出桥板;索引密钥由宿主在 PBR1 认证后经加密控制通道下发,只存 RAM。

## 2026-12 UID 匿名化（软件验证，未烧录真机）

设计说明见 [桥板 RC522 UID 匿名化与宿主隐私加固](../../../docs/design/nfc-uid-anonymization.md)；以下为固件侧现状。

- 刷卡事件只带 `uid_index`（32 字节 HMAC-SHA256 的 64 位小写 hex），不再带 `uid` / `uid_len`；宿主严格拒绝旧 raw 字段。
- `rfid_key` / `rfid_key_clear` 命令只在 `pbr_secure_authenticated()` 的 PBR 会话里下发/清除索引密钥；桥板不写 NVS/Flash，新握手、显式清除、认证丢失或 60 s 无已认证宿主帧时清零。
- 新增每 5 s 的 `rfid_status` 遥测（`enabled/online/version/reports/read_errors/tx_failures/last_error/key_ready`），走同一条已认证控制事件流；宿主过滤校验后暴露给界面/诊断。
- 本轮只跑固件编译与主机 C 测试；未烧录真机、未执行实机刷卡/拔插回归。下方 2026-10-25 的实机记录属于**改动前基线固件**。

## 2026-11-21 通用透传

桥板不再写死某一个模块的产品 ID：

- `module_id` 取模块在 LNK1 帧里自报的值，没自报才回退 `CONFIG_PBRIDGE_MODULE_ID`；
- `module_instance` / `package_available` 等字段从 `POGO_CMD_MODULE_CONFIG`(0x03) 透传，
  只校验类型、长度和字符集；
- `package_transport` 支持 `http`，业务 lane × 包通道不再做组合限制；
- 删除啸天专用分支和 `xiaotian-` 前缀校验。

> 历史说明：该版曾原样透传旧设备直连字段 `business_adapter` / `https_port`。设备直连路线
> 已废弃，这两个字段现已从桥板移除、完全禁用，不再透传；新模块不得上报。当前字段见
> 下文「模块身份与配置透传」。

源码在 `main/main.c`；官方 2026-11-21 构建产物（bin/flash.sh/SHA256）归档在
[`releases/2026-11-21/`](releases/2026-11-21/README.md)。官方包用于实机回滚，
后续维护以源码重新编译为准。已用 ESP-IDF 5.5.4 编译通过，未烧录验证。

## 历史验证状态(2026-10-25，匿名化改动前的基线固件)

以下为 2026-10-25 **改动前基线固件**的实机记录，不适用于匿名化后的新固件（新固件尚未烧录真机）：
已在本机 ESP-IDF 5.5.4 完整构建并烧录桥板:bootloader、分区表、应用三段写入均通过 esptool hash 校验。复位后 PBR1 `status` 往返正常;RC522 在线(版本寄存器 0x92),已在串口监听中捕获真实 4 字节卡 UID 的 `rfid_card` 事件,PBR1 CRC 正确,固件累计成功上报计数由 8 增至 9。历史累计 `read_errors` 存在,捕获时 `last_error=0`、`tx_failures=0`。本地验证记录保存在工程下 `verification/`(运行输出,已被 git 忽略,不入库)。

尚未完成:树莓派端接收、Pi 页面展示、两张卡/持卡/移卡完整回归、模块板重新接回后的 LinkIt 插拔回归、MAX17043 电量读取。软件单元测试通过不代表上述实机项已通过。

## 接线和 GPIO

以下编号是开发板上标注的 **GPIO 编号**,不是排针序号。断电接线,RC522 使用 **3.3V**,共地。

| 用途 | 模块引脚 | 桥板 GPIO | 说明 |
|---|---|---|---|
| RC522 | SDA / SS | 10 | SPI 片选,不是 I²C SDA |
| RC522 | SCK | 12 | SPI 时钟 |
| RC522 | MOSI | 11 | ESP32 → RC522 |
| RC522 | MISO | 13 | RC522 → ESP32 |
| RC522 | RST | 14 | 复位 |
| RC522 | 3.3V / GND | 3V3 / GND | IRQ 不接 |
| MAX17043 预留 | SDA | 8 | I²C,后续驱动使用 |
| MAX17043 预留 | SCL | 9 | I²C,后续驱动使用 |
| MAX17043 预留 | ALRT(可选) | 7 | 不用报警中断时可不接 |
| 已有 LinkIt | TX / RX / DET | 17 / 18 / 21 | 保持原接线 |
| 已有电脑/Pi 通道 | UART0 TX / RX | 43 / 44 | 已接板载 CH343,无须再跳线 |

RC522 走 SPI3、模式 0、1 MHz。共分配/预留 13 个信号 GPIO;GPIO1、2、4、5、6、15、16、38~42、47 仍未分配,后续使用需核对具体开发板引出情况。GPIO19/20 留给原生 USB;GPIO26~37 是板上 Flash/PSRAM;GPIO0/3/45/46 为启动配置脚;GPIO48 按板载灯预留;ESP32-S3 没有 GPIO22~25。`main/bridge_pins.h` 在编译期检查 RC522 引脚不落入上述禁区,且不与 MAX17043 预留脚、LinkIt 脚、UART0 脚冲突。

MAX17043 目前**只有引脚预留,没有电量读取驱动**,固件未启动 I²C。RC522 仅支持 ISO14443A / 13.56 MHz 卡的 UID 读取(通常一次放一张卡),不支持其他 NFC 协议或 125 kHz 卡,不读写卡片内容。

## 桥板到电脑/树莓派通道

沿用板载 CH343 的 USB-UART:**115200、8N1、无流控**;固件不切换到 ESP32 原生 USB。Windows 上桥板枚举为某个 COM 口,每次操作前需重新核对端口与 CH343 序列号。

树莓派上用 USB 线连接同一 UART 口,建议按 USB 序列号稳定识别设备,而不是可能变动的 `/dev/ttyUSB*`:

```sh
ls -l /dev/serial/by-id/
# 桥板 CH343 的路径形如(序列号为占位符,以 ls 实际输出为准):
# /dev/serial/by-id/usb-1a86_USB_Serial_<CH343-SERIAL>-if00-port0
```

固件运行时关闭主、次控制台,PBR1 独占 UART0。sdkconfig 保留默认 `CONFIG_BOOT_ROM_LOG_ALWAYS_ON=y`,不烧写关闭 ROM 日志的 eFuse;复位时 UART0 上仍可能出现 ROM 启动文字噪声,接收端必须按 `PBR1` 帧头重新同步(见下文)。

## PBR1 帧格式(完整规范)

UART0 上承载的是 PBR1 二进制帧,总长 14+N 字节:

| 偏移 | 长度 | 字段 | 说明 |
|---|---|---|---|
| 0 | 4 | 魔数 | ASCII `PBR1`(`50 42 52 31`) |
| 4 | 1 | direction | `1` = 桥板→主机(事件);`0` = 主机→桥板(命令) |
| 5 | 1 | kind | `1` = JSON 事件;`2` = JSON 命令;`3` = JSON 错误 |
| 6 | 4 | sequence | 无符号整数,小端;每方向独立递增 |
| 10 | 2 | payload 长度 | 无符号整数,小端,最大 2048 |
| 12 | N | payload | UTF-8 编码 JSON,N ≤ 2048 |
| 12+N | 2 | CRC16 | 小端 |

CRC16/CCITT-FALSE:多项式 `0x1021`,初值 `0xFFFF`,输入输出均不反射,异或输出 `0`。覆盖范围是 **direction 至 payload 末尾**(偏移 4 至 12+N),不含魔数和 CRC 自身。

接收端(树莓派)必须处理:

- **启动噪声**:复位后 ROM 文字先于帧出现,按魔数 `PBR1` 扫描重同步,丢弃噪声字节;
- **半包/粘包**:按帧头长度字段组装完整帧再校验,流式解析不能假设一次读到整帧;
- **CRC 错帧**:丢弃坏帧及其残留,从下一个魔数位置恢复,不要让一个坏帧阻塞后续帧;
- **序号重置**:桥板重启后 sequence 从 1 重新开始,不要因序号回绕/变小而丢帧;同向序号应单调递增,重复序号帧可丢弃;
- 主机→桥板命令帧使用相同封装(direction=0),桥板对 `ping`/`status` 命令回复 JSON 事件；已认证会话内另有 `rfid_key` / `rfid_key_clear` 用于下发/清除 RAM 中的 UID 索引密钥（见下文）。

`tools/pbr1_tool.py` 是该协议的 Python 参考实现(编解码、串口 listen/send/verify、selftest),其中的 `iter_frames()` 展示了带噪声恢复的流式解析做法,树莓派端可直接参考或移植。

## 模块身份与配置透传(通用,不含产品分支)

桥板是**通用链路层**,固件里不认识任何具体产品。适配新模块**不需要改桥板固件**——只要模块按下面的
约定自报身份与传输配置,桥板原样转发给树莓派。

模块通过 `POGO_CMD_MODULE_CONFIG`(0x03)帧上报一段 `module-transport-v1` JSON:

| 字段 | 是否必需 | 桥板处理 |
| --- | --- | --- |
| `schema` | 必需 | 必须等于 `module-transport-v1`,否则整帧拒绝 |
| `transport_mode` | 必需 | `fixed_hotspot_lan` / `fixed_ble` / `dual_ble_first` / `dual_lan_first` |
| `package_transport` | 必需 | `data` / `hotspot_lan` / `http` |
| `pin_sha256` | 可选 | 64 hex 才采用,否则清空(不沿用上一块模块的值) |
| `module_instance` | 可选 | 1–64 可见 ASCII,原样透传,**不校验前缀** |
| `boot_id` | 可选 | 32 位小写 hex；BLE 模式由宿主要求必填 |
| `ble_name` | 可选 | BLE GAP 名；可含空格，长度 < 64 |
| `ble_address` | 可选 | `aa:bb:cc:dd:ee:ff`（小写冒号） |
| `ble_key_ready` | 可选 | 布尔，表示模块 NVS 是否已有 BLE 会话密钥 |
| `lan_address` | 可选 | 模块当前 LAN 地址字符串（IPv4）；未拿到时可省略 |
| `lan_port` | 可选 | 1–65535 整数，与 `lan_address` 成对出现 |
| `package_available` | 可选 | 布尔,原样透传 |
| `module_uid` | 由 LinkIt 握手产生 | 有则带上,缺失不发全零或占位值 |

`module_instance` 只做字符集校验(排除空白、控制字符、引号、反斜杠)。它和其余新字段都会被拼进
JSON 转发给树莓派,校验目的只是**防注入**，不限定产品；`boot_id` / `ble_address` / `lan_port`
另做基本格式校验，取值语义（例如由宿主判定该模式是否必须上报 BLE 字段）仍以 Pi 侧
`TransportPolicy::applyModuleConfig()` 为准。任何**出现但格式非法**的可选字段都会让整帧被拒
(`s_module_config_valid=false`)，不会把半截配置传给树莓派；换模块时透传缓冲区全部清空，不会
沿用上一块的 instance、BLE/LAN 字段或端口。

配置帧（`POGO_CMD_MODULE_CONFIG`）单帧上限 768 字节。旧的直连字段 `business_adapter` /
`https_port` 已删除，出现也不会被转发；桥板不会因收到它们而拒绝整帧，但宿主按标准字段处理。

身份兜底规则:

- `module_id`:取模块在 LNK1 帧里自报的 ID(花盘 0x50、啸天 0x51 …);模块报通用类型 1 时回退
  `CONFIG_PBRIDGE_MODULE_ID`。
- `module_instance`:模块没自报时用 `CONFIG_PBRIDGE_INSTANCE`。

**唯一需要与树莓派侧同步的是取值集合**,即上表的 `transport_mode` 与 `package_transport`。它们是协议级
枚举,不是产品标识;改动时必须同步 `pi_terminal/src/core/TransportPolicy.h` 的
`applyModuleConfig()`,两处判定集不一致会出现「桥板拒了 Pi 本可接受的配置」。当前
`transport_mode` 是四种固定/双模取值（见上表）；桥板不额外限制业务 lane 与包通道的组合，
组合合法性以 Pi 侧 `TransportPolicy` 为准（四种模式 × 三种包通道共 12 种组合）。

树莓派侧消费 `schema` / `transport_mode` / `package_transport` / `pin_sha256` 与
`boot_id` / `ble_name` / `ble_address` / `ble_key_ready` / `lan_address` / `lan_port`；
`package_available` 等其余字段照透传。

## `rfid_card` 与 `rfid_status` 事件

**原始 UID 不出桥板**：RC522 读到的 4/7/10 字节 UID 只在桥板 RAM 里参与 HMAC，
不转 hex、不进日志、不进事件。桥板用宿主下发的 `uid_index.key` 计算索引，算法与
`pi_terminal/src/protocol/uid_index.cpp` 逐字节一致：

```text
uid_index = HMAC-SHA256(key, "p0-rfid-index-v1" || u8(uid_len) || rawUid)
```

### 密钥下发与会话生命周期

宿主在 PBR1 认证握手真正完成后，经已加密控制通道发送：

```json
{"command":"rfid_key","key":"<64 位 hex（32 字节密钥）>"}
```

桥板只在 `pbr_secure_authenticated()` 为真时接受 `rfid_key`，把密钥放在 RAM（不写
NVS/Flash），成功下发前不产生刷卡事件。宿主每 20 s 重发一次 `rfid_key`；桥板在所有
已认证宿主帧空闲超过 60 s 时清零密钥。以下情况也立即清零：新的 `hello_req` 开始新
PBR 会话、认证丢失、收到 `{"command":"rfid_key_clear"}`（宿主正常关闭/重握手前发送）。
`rfid_key` 的响应/错误不回显密钥；桥板日志不记录密钥内容。

### 刷卡事件

下面是**协议示例（合成占位数据），不是实机读卡结果**。公共字段
（`schema/bridge_id/key_id/event_id/boot_id/session_id/binding_generation/slot_id/ttl_ms`）
由 `pbr_send_frame()` 在已认证会话内统一注入；这里只列事件专有字段。

```json
{"event":"rfid_card","reader_id":"front-reader","uid_index":"<64 位小写 hex>","uptime_ms":12345}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| `event` | string | 固定 `rfid_card` |
| `reader_id` | string | 读头标识，来自 `CONFIG_BRIDGE_RFID_READER_ID`，默认 `front-reader` |
| `uid_index` | string | 32 字节 UID 索引的 **64 位小写 hex**；不是原始 UID，不能反推 UID |
| `uptime_ms` | int | 本次启动后的毫秒数 |

旧的 `uid` / `uid_len` 字段已删除；宿主对带这两个字段的事件整条拒绝（即使同时带
合法 `uid_index`）。`rfid_card` 是独立的桥板级事件，**不依赖 LinkIt 模块 attach 状态，
不冒充任何 module_id，不走外部模块的 BLE/LAN 业务通道**。UID 索引只是伪名识别信息，
**不是安全认证凭据**，不能直接当作 Linux 登录或门禁认证使用。

### 读卡器状态遥测

桥板每 5 s 在已认证会话内发一条 `rfid_status`（公共字段同上）：

```json
{"event":"rfid_status","reader_id":"front-reader","enabled":true,"online":true,
 "version":146,"reports":9,"read_errors":8,"tx_failures":0,"last_error":0,
 "key_ready":true}
```

`enabled` 是否编译进读卡服务；`online` 读卡器当前是否应答（未接读卡器时 `online=false` 属预期）；
`version` RC522 版本寄存器（0x92=146）；`reports` 本次启动累计成功发送的读卡事件数；
`read_errors` 启动以来累计读错误（含历史值，不表示当前故障）；`tx_failures` 发送失败计数；
`last_error` 最近一次错误码，0 表示无；`key_ready` 桥板 RAM 中是否持有宿主下发的索引密钥
（`false` 时不会产生刷卡事件）。状态事件不含任何 `uid` / `uid_len` / `uid_index`。

`ping`/`status` 以 `request_sequence` 关联的旧诊断回复里同样带 `rfid` 对象，并在本轮
增加了 `key_ready` 字段；宿主的界面/诊断消费的是上面 `rfid_status` 控制事件。

## 读卡行为

读卡任务优先级 3(低于 LinkIt 的 8),每轮轮询间隔 100 ms。同一张卡持续放置在 天线上只上报一次;连续确认无卡 400 ms 后重新允许该卡上报(实际移开约 0.5 秒再放回即可再次触发);RF 错误、碰撞和读卡器掉线不计入移卡确认;不同 UID 可直接切换上报。RC522 缺失/掉线时每约 2 秒重试初始化,不影响 LinkIt 任务和状态回复。

固件内 LinkIt、状态回复与 RFID 共用一把发送互斥锁,保护全局序号分配和完整帧写入,两个任务并发发送时帧不会交错。

## 构建与软件检查

构建脚本为本机路径做了默认值,可用参数覆盖:`.\build.ps1 -IdfPath <ESP-IDF 路径> -ToolsPath <.espressif 路径>`。

```powershell
.\build.ps1
& 'S:\esp\.espressif\python_env\idf5.5_py3.10_env\Scripts\python.exe' .\tests\run_host_tests.py
```

Linux 主机测试（不烧录，使用真实 MbedTLS 源码编译 HMAC KAT）：

```sh
python3 tests/run_host_tests.py --cc gcc \
  --mbedtls-dir "$HOME/esp/esp-idf-5.5/components/mbedtls/mbedtls"
```

不提供 `--mbedtls-dir` / `MBEDTLS_DIR` 时，UID 索引 KAT 会明确显示 SKIP；其余 C 测试照常执行。

- `sdkconfig` 被 git 忽略,新克隆中不存在;`build.ps1` 首次构建会直接从 `sdkconfig.defaults` 生成配置,构建成功后再把最终配置写回工程目录的 `sdkconfig` 供后续复用。
- 构建在英文临时暂存目录进行,规避本机 CMake/Kconfig 的中文路径兼容问题;暂存目录不删除,便于排查。
- 构建后脚本强制校验最终配置:NFC 选项存在、`CONFIG_BOOT_ROM_LOG_ALWAYS_ON=y`(拒绝任何关闭 ROM 日志的方案)、主/次控制台均为 `NONE`(拒绝任何会占用 UART0 的控制台方案),校验不过则不导出产物。
- 产物导出到 `artifacts/`(git 忽略):三份二进制、ELF、`sdkconfig.verified`、改写为平铺相对路径的 `flasher_args.json` 和 `sha256.json`。
- 修改 NFC 开关、引脚、`reader_id`、轮询/移卡时间:改工程 `sdkconfig` 中 `CONFIG_BRIDGE_RFID_*` 项;初始默认值见 `main/Kconfig.projbuild`。
- host tests 编译真实驱动 C 代码(模拟 SPI 响应验证 UID 级联、CRC-A/BCC、碰撞、超时、掉线恢复、去重),用两个 POSIX/Windows 线程测试并发 PBR1 发送(200 帧 CRC/序号),并用 `pbr1_tool.py` 回验,再以正反例编译检查引脚守卫。新增：`test_uid_index.c`（桥板 HMAC 与宿主同一组 KAT）、`test_rfid_event.c`（刷卡事件只带 `uid_index`、状态事件含 `key_ready` 且无 UID 字段）。需要本机 GCC（Windows 默认 `S:\Qt\Tools\mingw1310_64\bin\gcc.exe`，Linux 默认 `gcc`，可用 `--cc` 指定）。软件测试不打开串口,也不能代替接线后的实机测试。

## 烧录参数

烧录 `artifacts/` 三份二进制:bootloader `0x0`、分区表 `0x8000`、应用 `0x10000`;ESP32-S3、DIO、16 MB Flash、80 MHz。始终显式指定桥板串口,不执行全片擦除,不写 eFuse。

## 实机检查流程

1. 断电核对 RC522 的 3.3V、GND 和五根 SPI/RST 信号(IRQ 留空),以及桥板串口身份。
2. 烧录新固件并用宿主完成 PBR1 认证握手；监听应看到每 5 s 的 `rfid_status`，`key_ready=true` 后再刷卡。旧固件/未下发密钥时 `key_ready=false` 属预期（不产生刷卡事件）。
3. 先开监听再刷卡；`rfid_card` 只应带 64 位小写 `uid_index`，不得出现 `uid`/`uid_len`；同一张卡保持不动只应上报一次，移开约 1 秒再放回应再次上报；保留原始串口字节解码核对 CRC 与连续序号。
4. 断电拔掉 RC522 后重启,应继续回复状态;恢复接线后应重新上线。

```powershell
& 'S:\esp\.espressif\python_env\idf5.5_py3.10_env\Scripts\python.exe' .\tools\pbr1_tool.py send <PORT> '{"command":"status"}' --seq 100
& 'S:\esp\.espressif\python_env\idf5.5_py3.10_env\Scripts\python.exe' .\tools\pbr1_tool.py listen <PORT> 15
```

同一桥板启动内重复发命令时递增 `--seq`(重复命令序号会被接收端丢弃);串口同一时刻只能被一个程序占用。卡片 UID 无需预先写入;重新打开监听不会重放之前已上报的事件,累计数看 `status.rfid.reports`。
