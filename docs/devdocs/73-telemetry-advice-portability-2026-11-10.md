# §4.6 telemetry advice[] 与 §8.3 可携带导出（2026-11-10）

## 1. telemetry `advice[]`（§4.6）

`ServerSideAggregator::flush` 在聚合包中新增 `advice` 数组：

- 触发条件（按聚合桶）：
  - `|z| ≥ 1.5` → "近 7 天同时段均值出现明显偏离，建议关注趋势并复测"（watch，confidence 0.35）；
  - 否则 `|slope| ≥ 0.5` → "近 1 小时指标呈持续上升/下降，建议复测并留意变化"（info，confidence 0.30）；
- 每条最多 4 条，字段：`text/risk/confidence/metric/generated_at/source=local/quality=low`；
- `quality=low` 显式表示"云不可达时的本地低精度建议"，消费方不得把 confidence 当高置信度；
- 文本是固定模板，不含姓名、地名、设备序列号，也不含具体数值。

契约 `wire/telemetry.v1.json`（`1.0.0-draft.4`）：

- `advice[]` 项新增**可选** `source`（`local|api`，缺失按 local）与 `quality`（`normal|low`）；
- 示例 `examples/telemetry.blood-pressure.json` 增加一条 `quality=low` 建议；
- `tools/contracts/check_contracts.py --check` 通过（4 schemas / 4 examples / SHA256SUMS）。

## 2. outbox 出端（§4.6 / §4.7）

- `AnalyticsStore` 新增队列接口：`pendingOutbox(now, limit)`、`pendingOutboxCount`、
  `markOutboxSent`、`markOutboxFailed`；`next_at` 做指数退避（1 min × 2^tries，封顶 1 h）；
- `OutboxSender`：读最多 10 条到期记录，HTTPS POST 到 `--edge-endpoint`，
  TLS 1.3 + mTLS（`--edge-ca/--edge-cert/--edge-key`）；
- `report.now` 后触发一次 `flush`；`health` 增加
  `outbox_pending/outbox_sent/outbox_failed`；
- 未配置 endpoint 时 `flush` 直接返回 0，队列留在本地，不丢数据。

> MQTT（TLS1.3 + mTLS、8883）尚未接入：当前环境没有 Qt MQTT 模块，
> 先用 HTTPS 过渡；契约与队列格式不变，替换发送器即可。

## 3. 可携带导出（§8.3）

- `UserDatabase::exportL0()`：当前用户 `measurements`（5000 条）+ `module_records`（5000 条），
  缺失指标保持缺键（不伪造 0），**不含** audit、凭据、KV、他人记录；
  schema `orpi.export.l0.v1`；
- `HypervisorClient::exportL0()`：与建议导出共用 `writeExport()`，经宿主代理写
  `/var/lib/orange-pi-terminal/exports/l0-<utc>.json`，写授权 24 h；
- 审计：`AuditAction::ExportData`，target `hypervisor.l0` / `hypervisor.advice`，成功/失败都记；
- QML：隐私与数据页新增"导出我的数据（JSON）"。

## 4. 验证

```sh
tools/contracts/check_contracts.py --check   # 通过
hypervisor_test                              # 41/41
user_database_test                           # 18/18
ui_responsive_touch                          # 1024×600 布局
```

新增用例：

- `telemetryCarriesLowConfidenceAdvice`：5 subject × 3 条递增记录 → telemetry `advice[0]`
  为 `quality=low`、`source=local`、`confidence≤0.4`；
- `outboxQueueRetriesAndMarksSent`：入队 2 条、标记发送 1 条、失败退避后到期重试；
- `exportL0CarriesOwnDataOnly`：1 条测量导出、缺失 `pulse` 不出现、无 `audit`。

## 5. 残余

- MQTT 客户端（边侧 8883）待接入；
- 删除权（per-subject token）仍属 §8.1/8.2 下一批；
- 审计只覆盖导出；删除与授权变更的审计补全下一批。

> 其中「MQTT（TLS1.3 + mTLS、8883）尚未接入」已被 83-mqtt-real-broker-2026-11-10.md 取代（自研 MQTT 3.1.1 客户端 + TLS 1.3 mTLS）；其余残余项仍成立（2026-12-06 复核）。
