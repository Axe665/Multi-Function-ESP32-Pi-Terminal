# P0 收口：群体开关下发、L1-out 契约字段、个性化阻断（2026-11-10）

> 对应 v2.2 §0.2（数据分级/默认口径）、§4.5（user-side 出端）、§8.3（隐私开关与演示）。
> 本轮只做端；§4.3 模型层与 §11.1 三台真机/72 h 长跑仍搁置。

## 1. 三条差距与修法

| # | 差距 | 修法 | 验收 |
|---|---|---|---|
| P0-1 | 群体分析默认关只停在宿主 UI，daemon 的 `ServerSideAggregator`/`OutboxSender` 不受控 | 新增 IPC `privacy.set`；daemon 默认关，关闭时不产生/不发送 L2 聚合 | `hypervisor_test` 新增 2 例；端到端 health 由 false→true→false |
| P0-2 | L1-out 载荷缺契约必填 `request_id` | `L1OutClient::buildPayload` 生成 UUIDv4，可传固定 id 便于重放 | `l1out_client_test::buildPayloadCarriesRequestId` |
| P0-3 | 关闭个性化后 L1-out 仍出端 | `L1OutClient::allowed()` 要求「已配置 ∧ L1-out 开 ∧ 个性化开」 | `l1out_client_test::l1OutRequiresBothSwitches` |

## 2. `privacy.set` 契约

宿主 → daemon，`hello` 之后调用：

```json
{
  "schema": "orpi.hv.ipc.v1",
  "id": "<uuid>",
  "method": "privacy.set",
  "params": {
    "personalization": true,
    "group_analytics": false,
    "l1_out": true
  }
}
```

- 三个字段都可选，但**出现时必须是 bool**，否则 `INVALID_ARGUMENT`；
- 未 `hello` 时返回 `NO_SESSION`（与 `privacy.delete` 一致）；
- 返回 `result.group_analytics` 为 daemon 实际状态，`personalization`/`l1_out` 仅回显本次下发的值；
- daemon **不持久化**：重启回到默认关（`group_analytics=false`），宿主在每次 hello 成功后补发一次。

宿主侧实现：`HypervisorClient::pushPrivacy()`，由 hello 成功回调和 `PrivacySettings::changed` 触发。
开关仍由 `PrivacySettings`（QSettings，每用户 profile）持久化。

## 3. 关闭群体分析的语义

关闭时（默认）：

- `record` 不调用 `ServerSideAggregator::flush`：不写 `analytics.agg`、不产生 telemetry batch；
- `report.now` 的 force flush 同样跳过（仍执行 outbox 剪枝与 `prune`）；
- `tickOutbox` 直接返回：已入队的 outbox 行**保留**但不再发送；
- `enqueueOutbox` 丢弃入队请求：不写 outbox、不进内存队列；
- 从开切到关时 `ServerSideAggregator::reset()` 丢弃未满 k 的中间态；
- `health.result.group_analytics` 反映当前状态。

重新打开后，关闭前已经生成的行会继续按退避发送（它们是开启期间产生的数据）。
若需彻底清除，走 `privacy.delete`。

## 4. L1-out 载荷

```json
{
  "schema": "orpi.model.request.v1",
  "request_id": "<uuid v4>",
  "task": "trend_advice",
  "data_class": "L1-out",
  "metrics": [ ... ],
  "locale": "zh-CN",
  "max_tokens": 256
}
```

字段白名单不变（仍不含 `min`/`max`/`subject`/`userId`/原始序列）。
`request_id` 每次请求新生成，边侧可据此去重/关联。

## 5. 验证

```sh
cmake --build <build> --parallel 8
./hypervisor_test                 # 47 passed
./l1out_client_test               # 7 passed
./hypervisor_integration_test     # 7 passed
python3 tools/contracts/check_contracts.py   # 4 schemas / 4 examples / SHA256SUMS
```

端到端（独立 daemon，`--socket /tmp/...`，无强制签名）：

```
health(default) group_analytics = false
hello → ok
privacy.set {group_analytics: true}  → {"group_analytics": true}
health → true
privacy.set {group_analytics: false} → {"group_analytics": false}
health → false
```

## 6. 仍未覆盖

- §11.1 三台真机与 72 h 长跑：需部署批次（见 87）；
- 系统级 daemon 的实际开关状态依赖宿主 hello 后下发；若边侧直接读 health，默认看到 `false` 属预期；
- 演示模式的 `enableDemoGroupAnalytics` 目前只改 QSettings 并发审计信号，新一轮 `pushPrivacy` 会把它下发到 daemon。
