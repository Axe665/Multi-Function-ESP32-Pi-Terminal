# §4.8 失败模式（2026-11-10）

> 覆盖：聚合库损坏、磁盘满、网络恢复/补传、提示注入。时钟跳变见 70，
> 模型子进程属模型层（暂缓）。

## 1. 聚合库损坏 → 重建 + 审计

`HypervisorEngine::openAnalytics()`：

- 打开失败且错误含 `not a database` / `malformed` / `encrypted` 时判定为损坏；
- 把原文件改名为 `analytics.db.corrupt-<epoch-ms>`（保留现场，不直接删）；
- 重新建空库；成功则 `health.analytics.recovered=true`、`recoveries+1`；
- 写审计 `analytics.rebuild`（subject=system，result 记录备份文件名）；
- 原始用户库（SQLCipher `data.db`）不受影响。

测试 `corruptAnalyticsIsRebuilt`：往 `analytics.db` 写垃圾字节 → 构造 engine →
`ready=true`、`recovered=true`、备份文件存在。

## 2. 磁盘满 → 内存队列 1 h

- `ServerSideAggregator` 不再直接写库：构造时注入 `outboxQueue` 回调（引擎）；
- `HypervisorEngine::enqueueOutbox()`：先写 analytics `outbox` 表；失败（SQLITE_FULL 等）
  则进内存队列 `memoryOutbox_`；
- `drainMemoryOutbox(now)`：1 h 内到期重试，超时丢弃并 `outboxDropped_++`；
- `health` 暴露 `outbox_memory`（内存条数）、`outbox_dropped`（累计丢弃）、
  `outbox_pending`（库内待发）。

## 3. 网络恢复 / 补传（WiFi 切换）

- `HypervisorEngine::tickOutbox(now)`：先清内存队列，再让 `OutboxSender` 发送到期批次；
- daemon 启动一个 60 s 定时器调用 `tickOutbox`（`main.cpp`）；
- outbox 行按 `id` 顺序、`next_at` 退避（1 min × 2^tries，封顶 1 h）重试，
  成功写 `sent_at`，失败 `tries+1`；
- 无 endpoint 时 `flush` 返回 0，队列不动；网络恢复后自动补传，顺序不变。
- WiFi→有线切换本身由 `ConnectionManager/NetworkManager` 驱动（既有实现），
  本层不重复监听，只保证"恢复了就重试"。

## 4. 提示注入

- `redactText()` 追加控制字符清理：除 `\n`/`\t` 外的 `0x00–0x1F`、`0x7F` 全部移除；
- 建议载荷字段白名单：
  - HV `advice` 只输出 `text/risk/confidence/metric/generated_at`；
  - `L1OutClient::buildPayload` 只保留 L1-out 字段；
  - telemetry `advice[]` 契约 `additionalProperties:false`；
- HV 不调用任何工具（无 shell/文件/网络工具入口），模型返回文本只做展示；
- QML 用 `Text`（纯文本）渲染，不解析 HTML/Markdown。

测试 `redactTextRemovesSensitivePatterns` 增加控制字符断言；
`healthReportsOutboxBacklog` 断言新 engine 的 `outbox_memory/outbox_dropped/pending` 为 0
（独立 analytics 库）。

## 5. 验证

```sh
hypervisor_test        # 45/45
ui_responsive_touch    # 1024×600
bash build_scripts/test_all.sh
```

## 6. 残余

- 模型子进程崩溃接管（规则路径 + 连续 3 次不拉起）属模型层，暂缓；
- mDNS 不可用/静态地址兜底属边侧发现，端侧未接；
- 磁盘满只覆盖 analytics outbox；用户库写满由宿主 `UserDatabase` 既有错误路径处理。
