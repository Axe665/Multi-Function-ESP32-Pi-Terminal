# HyperVisor §4.2 设备聚合库（2026-11-10 第五轮）

> 方案 v2.2 §4.2「设备聚合库」。接在 68（DB 只读直连）之后；模型层仍未动。

## 1. analytics.db

- 路径：`<state-dir>/analytics.db`（系统级 `/var/lib/orpi-hypervisor/analytics.db`）。
- SQLCipher，密钥 = `HMAC-SHA256(device_salt, "orpi-hv-analytics-key-v1")`，与用户库、
  hello 签名密钥都不同源；不随导出，不落日志。
- 打开时硬化：`cipher_memory_security=ON`、`temp_store=MEMORY`、`journal_mode=DELETE`、
  `secure_delete=ON`；文件 0600。
- 三张表按方案原文：

| 表 | 用途 |
|---|---|
| `agg` | `(metric,bucket_ms,subject,module_id)` 主键；n/mean/min/max/std/slope/z/updated_at |
| `advice` | 建议文本（L2）：subject/module_id/text/risk/confidence/created_at/source |
| `outbox` | 出端队列：kind/payload/created_at/tries/next_at/sent_at |

## 2. 写入路径

- **agg**：`ServerSideAggregator::flush` 里，小时桶内 **不同 subject 数 ≥5** 才写；
  每个 subject 一行（该 subject 的 5m 特征：n/mean/min/max/std/slope/z）。
  `k<5` 的桶只留在内存，继续给本人 user-side 建议用（方案 §4.2 第 5 条）。
  1 h 内同一 `metric×module` 只写一次（沿用 `emitted`，跨 flush 累计）。
- **advice**：`record` 命中规则、`advice.req` 命中时写 `advice` 表；`source="rule"`。
- **outbox**：每次 flush 写 JSONL 的同时插入 `outbox(kind="telemetry")`；
  JSONL 保留给现有联调，DB 队列是 C4 出端/重试的正式载体（`sent_at` 由出端代码回填）。
- 表为空的写入（k 不足、没有建议）不产生行；`health.analytics` 暴露三表行数。

## 3. 保留期

`AnalyticsStore::prune(now)`：

| 表 | 保留 | 依据 |
|---|---|---|
| `agg` | 90 天 | L1 聚合（方案 §8.2） |
| `advice` | 30 天 | L2 建议文本 |
| `outbox` | 已发送 7 天 | 补传窗口 |

- `ServerSideAggregator` 每小时最多 prune 一次；
- `report.now` 也会 prune，并回 `{written, pruned, reason}`。

## 4. 接口

`health.analytics = {ready, agg, advice, outbox}`。

`HypervisorEngine::setAnalyticsPath()` 仅测试/部署覆盖用；`configureIdentity()` 重新加载
device-salt 后会按新路径重开（salt 变了密钥必须变）。

## 5. 验证

```sh
.orpi-test-build/hypervisor_test              # 35/35
.orpi-test-build/hypervisor_integration_test  # 7/7
```

新增用例：

- `analyticsStorePrunesExpiredRows`：三表写入、90/30 天 prune 各删 1 行；
- `analyticsKeepsKAnonymousBuckets`：5 个 subject × 3 条记录 → `agg=15` 行、`advice=15` 条、
  `outbox≥1`（独立 analytics 库，避免串味）；
- 集成 `dbGrantRoundTrip` 增加断言：`--state-dir` 下生成 `analytics.db`、`health.analytics.ready=true`。

全量 CTest：**82/82**（`ui_responsive_touch` 首次 flaky，`--repeat until-pass:2` 通过）。

用户级 daemon 实测：`health.analytics={ready:true,advice:18,agg:0,outbox:0}`，
`~/.local/state/orange-pi-terminal/analytics.db` 为 0600；
单用户时 `agg=0` 正是 k<5 不落库的预期行为。

## 6. 残余

| 项 | 状态 |
|---|---|
| `outbox` 出端（MQTT/mTLS、ack、重试、7 天补传） | ❌ C4，依赖边侧 |
| 删除权（per-subject token） | ❌ C6 |
| L1-out 出端与隐私开关 | ❌ C1 |
| 文本二次脱敏（正则+词典） | ❌ C7 |

> 本轮之后：payload 复核与单调时钟已由 `70-alignment-residuals-2026-11-10.md` 完成。
