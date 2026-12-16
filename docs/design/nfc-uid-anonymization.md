# 桥板 RC522 UID 匿名化与宿主隐私加固

> 状态：已实现（软件构建与主机/C 测试通过；未烧录真机）。文档入口：[项目文档总索引](../README.md)。
> 范围：`esp/bridge/S3_PiBridge_LinkIt_Host/` 与 `pi_terminal/` 的 NFC 读卡路径；不改宿主 C ABI v3、模块业务协议与其它功能。
> 规范入口：[pbr-secure-v1](../pbr-secure-v1/pbr-secure-v1.md) §6.4；桥板说明：[S3_PiBridge_LinkIt_Host/README.md](../../esp/bridge/S3_PiBridge_LinkIt_Host/README.md)。

## 1. 目标与边界

改前：桥板把 RC522 读到的原始 UID 以 hex 写进 `rfid_card` 事件，宿主收到原始 UID 后再用 `deriveUidIndex()` 做 HMAC。原始 UID 因此经过串口、宿主进程内存和测试路径。

改后：

- 桥板在自身的 RAM 中完成 HMAC，事件只带 32 字节索引的 64 位小写 hex（`uid_index`）。原始 UID 不出桥板，不转 hex、不进日志、不进事件。
- 宿主只接收索引；`rfid_card` 带旧 `uid` / `uid_len` 字段即整条拒绝，宿主源码与测试不再有生产原始 UID 路径。
- 索引算法与域标签与宿主 `pi_terminal/src/protocol/uid_index.cpp` **逐字节一致**，数据库里已存在的同一索引继续命中，已绑卡无需重绑；`uid_index.key` 的备份/轮换语义保持不变（轮换后旧索引全部失配，需重新绑卡）。
- RC522 状态遥测复用现有 PBR1 控制事件流：桥板周期发 `rfid_status`，宿主过滤、校验后暴露给界面/诊断；状态事件不包含任何 UID 或索引。
- 不做的事：不改宿主 C ABI v3、不改模块业务协议、不烧录/不刷写设备、不改其它 worktree、不把密钥或真实 UID 写进仓库/日志。

## 2. 索引算法（与宿主 KAT 对齐）

```text
uid_index = HMAC-SHA256(key, "p0-rfid-index-v1" || u8(uid_len) || rawUid)
```

- `key` = 宿主 `AppConfigLocation/uid_index.key` 的 32 字节内容（0600，整机单钥）。
- `uid_len` ∈ {4, 7, 10}，只接受这三个值；其它长度失败关闭。
- 输出固定 32 字节，线上形式为 64 位**小写** hex。
- 桥板实现：`main/rfid_uid_index.c`；宿主实现：`pi_terminal/src/protocol/uid_index.cpp`。
- KAT：桥板 `tests/test_uid_index.c` 与宿主 `tests/uid_index_test.cpp` 使用同一组 `key=00..1f` 的 4/7/10 字节向量（合成占位数据，不是真实卡号）。

## 3. 密钥下发与会话生命周期

| 阶段 | 谁 | 行为 |
|---|---|---|
| PBR1 认证完成 | 宿主 | `PogoControlTransport` 在 `hello_ok` 后发出 `sessionAuthenticated()`；`ConnectionManager` 才调用 `RfidKey::buildDeliveryCommand()` 并把 `{"command":"rfid_key","key":"<64 hex>"}` 经 AEAD 命令帧（kind=2）下发 |
| 接收 | 桥板 | `pbr_handle_command()` 显式检查 `pbr_secure_authenticated()` 后才调用 `rfid_service_set_key_hex()`；密钥只写 RAM，不写 NVS/Flash |
| 周期刷新 | 宿主 | 认证后每 20 s 重发一次 `rfid_key`：刷新桥板空闲计时，并让运行中轮换的 `uid_index.key` 下个周期生效 |
| 会话结束 | 桥板 | 新的 `hello_req`、认证丢失、收到 `rfid_key_clear`，或 60 s 没有已认证宿主帧时清零；重启自然清零 |
| 正常关闭/重握手上 | 宿主 | `close()` / `restartHandshake()` / `abortBridge()` 在清会话密钥前尽力发送 `rfid_key_clear`（也走 AEAD）；异常退出由桥板 60 s 空闲超时兜底 |
| 密钥缺失/损坏 | 宿主 | `RfidKey::buildDeliveryCommand()` 返回 false，不下发、不伪造占位密钥；桥板保持 `key_ready=false`，不产生 `rfid_card` |

桥板侧实现：`pbr_secure_set_session_reset_callback(rfid_service_clear_key)` 在 `pbr_secure.c` 的会话重置点调用；`main.c` 的 `linkit_task` 负责空闲超时。密钥清除用 `mbedtls_platform_zeroize()` 覆盖 RAM，并递增密钥代次以重置卡片去重状态。

## 4. 事件与宿主校验

### 4.1 `rfid_card`（桥板级，kind=1 AEAD 内）

桥板事件专有字段（公共字段由 `pbr_send_frame()` 注入）：

```json
{"event":"rfid_card","reader_id":"front-reader","uid_index":"<64 lowercase hex>","uptime_ms":12345}
```

公共字段：`schema=p0-control-v1`、`bridge_id`、`key_id`、`event_id`、`boot_id`、`session_id`、`binding_generation`、`slot_id`、`ttl_ms=3000`。

宿主校验（`PbrControl::validate` + `HostEventDetector`）：

- `reader_id` 必须是 1–64 字符 `[A-Za-z0-9_-]`。
- 出现 `uid` 或 `uid_len` → `INVALID_MESSAGE`（即使同时带合法 `uid_index`，防降级）。
- `uid_index` 必须存在且匹配 `^[0-9a-f]{64}$`（64 位小写 hex）。
- `ttl_ms` 必须为 3000；`event_id`、`boot_id`、`session_id`、`bridge_id`、`key_id` 沿用 PBR1 公共校验与去重。

### 4.2 `rfid_status`（桥板级遥测）

桥板每 5 s 在已认证会话内发送：

```json
{"event":"rfid_status","reader_id":"front-reader","enabled":true,"online":true,
 "version":146,"reports":9,"read_errors":8,"tx_failures":0,"last_error":0,"key_ready":true}
```

宿主校验：

- `reader_id` 同 `rfid_card`。
- `enabled` / `online` / `key_ready` 必须是布尔；`version` 0–255；`reports` / `read_errors` / `tx_failures` / `last_error` 为 0–4294967295 的整数。
- 出现 `uid` / `uid_len` / `uid_index` → `INVALID_MESSAGE`（状态字段不得包含原始 UID）。
- 不要求模块位置字段；`event_id`/`ttl_ms`/`schema` 等走公共必填校验。

宿主消费路径：

- `PogoControlTransport`：先验 tag、再验 `auth_seq` 单调性，之后才解 JSON；`boot_id` 与握手值比对，`bridge_id` 与会话身份逐字节比对；`event_id` 去重；`ttl_ms`/`uptime_ms` 判龄。
- `HostEventDetector`：按 `PbrControl::validate` 判定后，将 `rfid_card` / `rfid_status` 作为桥板级事件直接上抛（不参与按 `module_instance` 的序号窗口）。
- `ConnectionManager`：`rfid_card` 只把 `uid_index` 通过 `cardPresented` 交给安全服务；`rfid_status` 存入 `rfidStatus` 属性并通过 `rfidStatusChanged` 通知界面/诊断，桥板断开时清空。
- `SecurityStatus`：暴露只读 `rfidStatus`；`SecurityStatusPage.qml` 展示读头、在线/离线、版本、密钥是否下发与计数，`DeveloperSettingsPage.qml` 的诊断输出包含同一份状态。
- `SecurityService`：`resolveCard` / `bindCard` / `revokeCard` 只接受 32 字节索引的 64 位小写 hex；`boundCards` 返回 `uidIndexHex`（伪名索引，不是原始 UID）供界面挂失定位。收到旧 raw UID hex（例如 8 位）一律 `INVALID_MESSAGE`。

## 5. 隐私与安全断言

新增/更新的回归测试覆盖：

- 宿主协议：合法 `uid_index` 通过；旧 `uid`/`uid_len` 拒绝；与合法索引同时出现也拒绝；短/大写/非 hex 索引拒绝；`rfid_status` 合法通过、带 UID/索引或缺少 `key_ready` 拒绝。
- 宿主事件检测器：`rfid_card`/`rfid_status` 才会被上抛；旧 raw 事件不产生信号；状态事件不需要模块字段。
- 宿主密钥命令：`rfid_key` 只在已认证会话内构造为 `{"command","key"}` 两个字段；构造过程不写日志；清除命令不含 `key`；`PogoControlTransport` 测试断言 `rfid_key` 的明文 hex/原始密钥字节不出现在串口线上，只在 AEAD 明文里出现。
- 宿主卡片流程：`resolveCard` 拒绝旧 raw UID 输入；用独立 HMAC 测试替身生成的索引可以绑定/匹配/撤销/换绑；映射表落盘内容不含原始 UID hex，只含 32 字节索引的 base64；QML 不再引用 `rawUidHex`/`uid_len`。
- 桥板 C 测试：HMAC 4/7/10 字节向量与宿主 KAT 一致；非法长度/NULL 失败关闭；刷卡事件只带 `uid_index`、无旧 UID 字段；状态事件含 `key_ready` 且无 UID/索引字段。
- 桥板构建：ESP-IDF 5.5 固件编译通过（见提交记录）；未烧录真机。

## 6. 已知边界与后续

- **真机未执行**：未烧录新固件，未做双卡/持卡/移卡、RC522 掉线重连、桥板断电后重新下发密钥的实机回归；这些仍属验收项，不能用软件测试替代。
- **串口异常退出**：宿主进程崩溃或串口直接被拔时无法发送 `rfid_key_clear`，桥板依赖 60 s 已认证帧空闲超时清零；期间密钥仍在桥板 RAM。若需要更短窗口，可缩短宿主重发/桥板超时，但会增加串口控制帧频率。
- **桥板观察到的主机静默**：桥板每 5 s 发 `rfid_status` 是单向事件，不作为宿主存活依据；存活依据是宿主每 20 s 的加密 `rfid_key`（或其它命令）。
- **UI 语义**：当前 `rfidStatus` 是最近一次遥测快照，桥板断开时清空；界面需结合 `bridgeConnected` 解读，不把它当历史日志。
- **历史文档**：桥板 README 中 2026-10-25 的实机记录属于匿名化前基线固件；旧固件的原始 UID 事件会被新宿主拒绝，旧 raw 路径不提供兼容模式。
