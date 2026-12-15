# 双槽重连修复记录（2026-12-14）

本文记录桥板双模块槽「拔了连不回来 / 一个槽断开把另一个槽拖死 / 拔掉仍显示已连接」
三个缺陷的根因与修复。改动落在**桥板 host 侧**（`esp/.../main/main.c` 与 `linkit_sdk`）
与 **Pi 侧槽位路由**（`pi_terminal/src/core/SlotRouter.cpp` 的 `release()`），模块侧 SDK
不需要跟着改，原因见最后一节。

## 三个缺陷的根因

### 1. 拔插后连不回来（`STALE_GENERATION`）

Pi 端 `SlotRouter::release()` 在 detach 时会把当前代次 `retire` 掉：

```cpp
// pi_terminal/src/core/SlotRouter.cpp
retire(slotId, existing.generation);
current_.remove(slotId);
```

而桥板旧实现的 `binding_generation` 只由 `boot_id`（会话内固定）+ 槽号组成，
不含代次；模块拔插一次后，重新 attach 用的还是同一个 generation，于是：

```
Slot attach rejected: pogo-device-test STALE_GENERATION generation was already superseded
```

`isRetired()` 命中，之后**所有** attach 都被拒，直到桥板重启换 boot_id。

修法（桥板侧，`main/main.c`）：`gen_seq` 在三个时机递增——WIRED 上升沿、
DET 拔出边沿、30 s 兜底各一次——generation 改成
`boot_id 前 8 位 + 槽号(6 hex) + gen_seq(18 hex)`，正好 32 位 hex
（`%06x%018lx`）。同时 Pi 侧 `SlotRouter::release()` 去掉 `retire()`：
同一设备同一代次在 detach 后重新 attach 是合法场景。

注意两个坑：

- 必须凑满 **32 位**：`pi_terminal/src/protocol/control_event.cpp:59` 用 `hex128()`
  校验，31 位会整条判 `INVALID_MESSAGE` 静默丢弃。
- 不要在 `snprintf` 之后再写 `generation[31] = '\0'`，那会把最后一位 hex 截掉。

### 2. 一个槽断开把另一个槽拖死

两个独立机制：

**a. keepalive 计时器跨槽共享。** `linkit_core.c` 的 WIRED 分支里
`static uint32_t last_ka_ms;` 是函数级静态变量，两个槽共用。先轮询的槽把时间戳
刷掉，后轮询的槽永远判不到「到期」，一个 keepalive 都发不出去。模块侧
`LINKIT_WIRED_RX_SILENCE_TIMEOUT_MS = 800 ms`，收不到帧就自己回落到 115200，
而桥板还停在 2 Mbps WIRED。

`linkit_ctx_t` 在本次修复前**没有** `last_ka_ms` / `last_poll_ms` /
`last_valid_data_ms` 这几个字段，keepalive 计时用的是 `linkit_core.c` 里的函数级
`static uint32_t last_ka_ms;`。修法：给每槽上下文新增这些字段（连同
`rx_parser`、`det_ever_low`），并改用 `g_ctx->last_ka_ms`。

**b. legacy 帧解析器跨槽共享。** `linkit_state.c` 的 `static linkit_rx_parser_t s_rx`
被两个槽的 UART 字节流交替喂入，帧边界错位；`reset()` 还会清掉另一槽的半包。
修法：把 `linkit_rx_parser_t` 搬进 `linkit_ctx_t`（字段 `rx_parser`），
`linkit_frame_parser_feed/reset` 改用 `linkit_ctx_current()->rx_parser`。

### 3. 拔掉模块仍显示已连接

`main/main.c` 的接触判定：

```c
const bool linkit_wired = status_valid && status.wired_state == LINKIT_FLOW_S4_DUAL_MODE_RUNTIME;
const bool det_low = gpio_get_level(ctx->config.det.gpio_num) == 0;
const bool contact_present = det_low || linkit_wired;   // ← 两个条件互相支撑
```

DET 引脚配了内部上拉，模块拔掉后读高；但 `linkit_wired` 要等 RX 超时才退。
这段窗口里 `contact_present` 恒为 true，`else if (!contact_present …)` 的 detach
分支永远不成立，而且每 `PBRIDGE_ANNOUNCE_MS` 还在重发 attach。

更糟的是看门狗用「收到任意字节」续命（`linkit_core.c`，修复前是函数级静态
`last_valid_data_time = now;`）：

```c
last_valid_data_time = now;   // 读循环里，任意字节都刷新（含悬空引脚噪声）
```

模块拔掉后 RX 引脚悬空，2 Mbps 采样下几乎必然产生随机字节，2.5 s 超时永不成立。

修法三处：

- `contact_present` 改成以 DET 为唯一权威，`linkit_wired` 只给「DET 从未读到低电平
  （线没接/接触不良）」的板子兜底：`det_low || (linkit_wired && !ctx->det_ever_low)`
- 看门狗只在**解出合法帧**时刷新（`linkit_v21_on_frame` + legacy 帧解析成功），
  新增 `last_rx_byte_ms` 只用于诊断
- DET 拔出分支去掉 `!g_detless_wired` 的整段抑制，改成
  `(!g_detless_wired || ctx->det_ever_low)`：只要 DET 曾经正常读到过插入，
  拔出仍然立即生效

### 附带修的三处

- **DET 拔出防抖 1000 ms → 400 ms**（`linkit_protocol.h`）：快速拔插时状态机根本
  看不到拔出边沿，UART 一直停在 2 Mbps，重新插上的模块在 115200 等 `WHO?` 永远等不到。
- **`module_instance` 必须保持模块自报原值**（`main.c` 的 `pbr_send_link_event`）：
  两槽模块的实例名确实相同（编译期常量 `pogo-device-test`），但**不能靠给 instance
  加后缀来区分**——模块固件 `module_data_service.c` 用 `strcmp` 逐字比对自报实例名，
  带 `-s0`/`-s1` 后缀会被静默丢弃 `session_open`，表现为 TLS 握手成功、TCP 被模块
  关闭、Pi 端一直「正在连接」。正确做法是 instance 原样透传，槽位用 attach 载荷里
  单独的 `slot`（0/1）字段区分。**以前若有文档写「强制带槽号」，那是错的。**
- **attach 必须等模块身份就绪**：`device_id` 优先用模块指纹，指纹没就绪时退回
  instance。若先用 instance 发一条、握手后再用指纹发一条，同一 generation 下
  device_id 变了，Pi 端会把旧代次 retire 掉，之后全判 `STALE_GENERATION`。

### 附带修的第四处：PBR 安全握手前不灌业务帧

桥板在 `pbr_secure_authenticated()` 仍为假时就往控制串口写 attach / 电量事件，
Pi 侧按 `pbr-secure-v1` 校验会拒（`PBR handshake failed: timeout`）。
修法：`pbr_send_link_event()` 入口加门禁，未完成安全握手直接返回 false；
同一提交给电量事件也加了同样的门禁。

## 为什么模块侧 SDK 不用改

`module-devkit/sdk/esp32/components/linkit_sdk` 是给**模块**用的（device 角色，
`linkit_role_device.c`）。上面所有修复都在 host 角色路径上：

| 修复点 | 文件 | 角色 |
|---|---|---|
| keepalive 计时器 | `linkit_core.c` WIRED 分支 | host |
| legacy 帧解析器 | `linkit_state.c` | host 的 UART 读取路径 |
| 接触判定 / attach / 代次 | 桥板 `main/main.c` | 桥板应用层 |
| DET 拔出分支 | `linkit_core.c` | host |

模块只有一根 UART、一个槽，`s_rx` 和 `last_ka_ms` 共享与否对它没有意义。
所以模块侧保持原样，避免为了「一致」而引入无谓的回归面。

## 验证方法

物理验证必须两槽都插模块、交叉拔插。桥板串口日志（115200）里关注：

```
slot1 state: DET=0 contact=1 attached=1 config_valid=1 auth=1
slot1 [LINK] S4_WIRED peer=7C:4F:AD:1C:C0:74 type=GENERIC id=0x01 mtu=21
link event attach module=0x50 instance=pogo-device-test slot=1 len=374 authenticated=1
```

实例名两槽相同是正常的（模块自报原值），槽位以 `slot=` 区分。

Pi 端 `/tmp/term.log` 里应当看到：

```
PBR event: 分派 event= attach event_id= N
Module session state: 80 pogo-device-test attached 检测到模块，Host 已完成唤醒确认
```

不应再出现 `STALE_GENERATION`、`INVALID_MESSAGE`、`CONFLICT`。
拔掉模块后应当在 1 s 内看到 `Module session state: … data_lost` 或 detach 事件。

## 2026-12-15 补修：detach 路由、代次与 error 恢复

12-14 的修复之后，实机又出现“无线数据正常，但模块卡在连接失败，重插/换槽不恢复”。继续排查后确认是三条仍在生效的缺陷：

1. **Pi 的 detach 永远跳过 `SlotRouter::release()`**：桥板 detach 载荷按
   `pbr-secure-v1 §4.3` 只带 `slot_id` + `binding_generation`，不带 `device_id`；
   Pi 的 `slotPositionOf()` 却要求 `device_id` 非空，`position.valid()` 恒为 false。
   修法：detach 的位置有效性只看 `bridge_id` + `slot_id` + `binding_generation`；
   只有 attach 建立新绑定时才要求 `device_id`（由 `SlotRouter::bind()` 校验）。
   测试 `two_slot_sim.cpp` 的 detach 现在按真实载荷省略 `device_id`。

2. **桥板 detach 使用了“下一代”的 generation**：DET 拔出边沿先 `gen_seq++`，随后
   才发 detach，导致 detach 里的 `binding_generation` 必然不等于 Pi 当前绑定。
   即使补上 `device_id` 也会被判 `GENERATION_MISMATCH`。修法：DET 拔出不再提前
   递增；detach 成功发出后再递增，为下一次插入准备代次。**删除每 30 秒无条件
   `gen_seq++`**（它是旧 `release()` retire 时代的兜底，现在只会造成在线绑定代次抖动，
   并让 detach 在“上次 attach 后、本次 detach 前”的窗口内再次错代）。

3. **Pi 的 `error` 会话无法在物理重插/换槽时恢复**：一次 `INVALID_MESSAGE` 把
   `s->state` 钉在 `error`，但 `s->ready` 仍为 true，无线数据继续入库；
   后续 detach 的 `contact_detached`、重连的 `data_lost`/`ready` 全被状态机拒绝。
   修法：`error → ready` 增加为合法边，但只在“物理重插/真正换槽 + 插件已加载 +
   无线会话仍 ready + 错误正是 `INVALID_MESSAGE`”时由 `ConnectionManager::attach()`
   原地清除错误；其他 `error` 走一次完整 `retry()`。每 3 秒重播的周期 attach
   不会清除错误。

此外补充了同一模块换槽的兜底：新槽 attach 成功后，如果同一 bridge 的旧槽仍绑定
同一 `device_id`（detach 晚到或丢失），Pi 主动释放旧槽并把它视为物理重插处理。

验证注意：桥板正式构建关闭 UART0 控制台（`CONFIG_ESP_CONSOLE_NONE=y`），
因此不能在 115200 上看到 `slotN state` 之类的 ESP_LOGI 文本；调试构建才有。
正式构建下以 Pi 日志中的 `Slot detach accepted` / `Slot migrate` /
`Module session state`、没有 `Slot attach rejected` 以及槽位快照为准。
