# 全量对照 v5：方案 v2.2 逐章复核（2026-11-10）

> 基准：`端边云技术方案-v2.2.docx`（1,631 段，逐段重读）+ 代码 `HEAD c9191bb`。
> 范围：端侧；模型层、边、云、三台/72 h 不在本轮。
> 完整清单在工作区：`Pi-Terminal-HyperVisor-差距与对照-v5-2026-11-10.md`。
>
> **2026-11-10 修复注记**：本文列出的 P0-4/P0-5、P1-12/13/14、N6/N7/N8/N9/N10/N11/N12
> 已在 `91-v5-fixes-2026-11-10.md` 全部落实；文中「现状」保留为修复前快照，以 91 为准。

## 1. 与 v4 的差异

v4 之后 P0/P1/P2 已落地（见 88/89）。本轮重读原文发现 v4 **漏判或误判**：

- P2-8 当时被当作「口径差异」，实际是**两处字段长度不符**（P0-4/P0-5）；
- appAdvice 返回形态、锁屏失效、L3 保留期未在 v4 列出（P1-12/13/14）；
- outbox 过期、windowMs、ABI 错误码、server-side 返回值未消费、WiFi 切换未列（P2）。

## 2. 新发现

### P0-4 假名 `subject` 应为 16 hex（64-bit）

- 方案 §4.2/§8.2：`HMAC-SHA256(device_salt, userId)[0:8]`（8 字节 → 16 hex）；
- 实现 `DeviceIdentity::subjectFor`：`digest.left(16).toHex()`（16 字节 → 32 hex）；
- 影响：`agg.subject`、`privacy.delete`、文档口径全部是 32 hex，与方案/边契约不一致。

### P0-5 出端 `subjects[]` 应为前 16 hex（64-bit）

- 方案 §4.6/§0.2-14/§11.4：出端截断保留前 **16 hex**、碰撞 0（64-bit）；
- 实现 `ServerSideAggregator`：`subject.key().left(8)`（8 hex = 32-bit）；
- 契约 `contracts/wire/telemetry.v1.json` 也写死 `^[0-9a-f]{8}$` 与「32-bit」描述，
  属于**契约随实现漂移**，需要一起改；
- 影响：32-bit 前缀在 6.5 万 subject 规模下碰撞概率约 50%，边内去重会误合并。

**改动面**：`HypervisorIdentity::subjectFor`、`ServerSideAggregator`、`telemetry.v1.json`、
`hypervisor_test` 两处断言、65/66/69/89 号文档；`analytics.db` 旧数据（32 hex）需要
清空重建或按旧前缀保留只读。**端侧改完还需边侧同步字段长度**。

### P1-12/13/14

| 项 | 方案 | 现状 |
|---|---|---|
| appAdvice 返回 | `onAdviceReady(requestId, {items, source})` | `(requestId, items)`，`source` 丢失 |
| 锁屏失效 | 锁屏/待改 PIN 时 `ready=false` | 只看 `loggedIn()`，锁屏仍 ready |
| L3 保留 | 建议文案 1 年 | `analytics.advice` 30 天 |

### P2（7 个）

outbox 未发送行无 7 天过期（N6）；部署路径/属主/组与方案不同（N7）；
二进制名 `hypervisord` vs `mt-hypervisor`（N8）；`windowMs` 未使用（N9）；
旧 .so 错误码不是 `ABI_VERSION_MISMATCH`（N10）；server-side 返回值未消费（N11）；
WiFi 30 s 切有线未落地（N12，系统层）。

## 3. 方案内部冲突 / 有意差异

| 项 | 说明 |
|---|---|
| L1-out 默认出端 | §0.2/§8.1/§11.1/§12 说默认开；§4.7 说 34007 通道默认关。实现：隐私开关默认开、通道默认关 → 实际默认不出端。需产品确认 |
| `PrivateNetwork=yes` | 方案要求；实现用 `IPAddressDeny=any + Allow=localhost`（私有 netns 会隔离 127.0.0.1，连不上 34007）。保留实现，文档标注 |
| IPC「行协议」 | §10 写行协议；§4.1 要求 ≤64 KiB 可分片，实现用 u32le 长度前缀。保留实现，文档标注 |

## 4. 已核对完成（v4 后）

P0-1/2/3、P1-1…P1-9/P1-11、P2-1/2/3/4/5/7/10 全部落实；
§3 的 data_schema/通用表/迁移/SDK 三命令/8 KiB/64 条/100 条每秒齐全；
§4.1 重连 1/5/30 s；§4.2 7 天基线 + 1h 桶；§4.6 二次脱敏；
§4.8 损坏重建审计；§8.4 提示注入；§8.5 演示同意 + 构建号；§11.2 性能预算达标。

## 5. 下一步

1. 与边侧确认 `subject`/`subjects` 字段长度，然后改端 + 契约 + 测试（P0-4/P0-5）；
2. P1-12/13/14 一并做；
3. P2 批量：N6/N9/N10/N11；
4. N7/N8 放到下一轮部署迁移；D1 需产品确认，D2/D3 在方案标注。
