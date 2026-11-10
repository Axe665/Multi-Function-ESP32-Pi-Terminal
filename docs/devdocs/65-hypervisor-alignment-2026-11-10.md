# HyperVisor 对齐 v2.2 方案：本轮进展（2026-11-10）

> 对照 `端边云技术方案-v2.2`（附件版）的"当前 HyperVisor vs 方案"差距表逐项落地。
> 本轮**不含模型部分**（按要求先不动）。每项都保持构建通过、全量 CTest 81/81。

## 1. 已对齐

| 方案要求 | 实现 | 验证 |
|---|---|---|
| 假名 `subject = HMAC-SHA256(device_salt, userId)[0:16]`（32 hex） | `HypervisorIdentity`（OpenSSL HMAC-SHA256）；`hello` 写入 `session->userKey` | `deviceIdentityPseudonymizes`：32 hex、稳定、不同 user 不同、换 salt 不同 |
| `device_salt` 每设备独立、0600、首启生成、不导出 | 状态目录优先级 `--state-dir` > `ORANGE_PI_HV_STATE_DIR` > `$XDG_STATE_HOME/orange-pi-terminal`；文件 0600 | 同上；`health.identity.{ready,kind,salt_path}` |
| `health` 暴露身份状态 | `identity:{ready, kind:"hmac16"/"fallback-sha256", salt_path}`、`outbox` 开关 | `healthReportsIdentityAndCapabilities` |
| 特征补 `std` 与窗口边界 | `WindowFeature` 新增 `std/windowStartMs/windowMs`；`featureSnapshotToJson` 输出 `std/window_start_ms/window_ms` | `featuresCarryStdAndWindowBounds` |
| z 用"近 7 天同时段基线" | `baselineStats()`：7 天内、同日时段 ±30 min、桶数 ≥3；基线不足时 z=0 | 同测（无基线时 z=0，不伪造异常） |
| 桶保留期支撑 7 天基线 | 分钟桶与去重表都扩到 **7 天**（原始点仍 5 min） | 现有窗口测试不受影响 |
| `advice.req` 方法名 | `advise` 别名；`capabilities` 同时列出两者 | `adviceReqAliasMatchesAdvise` |
| `report.now {reason}` | 立即 `flush(force=true)`，返回 `{written:N}` | `reportNowFlushesOutbox` |
| `subjects` 前 8 hex（契约 draft.3） | 见上 | ✅ |
| 同一 subject×metric×1h 最多一次 | 聚合器改为**跨 flush 累计的小时桶**（`HourBucket`），emitted 后本小时不再写 | `oneHourContributionIsDeduplicated`：第二次 flush 返回 0 |
| 出端二次脱敏：subject 前 8 hex、mean 1 位小数 | 契约 `telemetry.v1` 新增可选 `subjects`（8 hex，边内去重用）；聚合器输出排序后的前 8 hex；`mean` 已截断 1 位 | `serverSideAggregationIsAnonymous` 断言 5 个 8 hex |
| 断线退避 1 s / 5 s / 30 s | `HypervisorClient` 用 `reconnectAttempts_` 递增，连接成功清零 | 全量测试通过 |
| user-side `appAdvice` | `ModuleAdviceApi`（模块页独立注入）：`request({record,windowMs})` → `onAdviceReady(items)`；只回当前用户 + 本模块；未登录/未连接/无模块 → `UNAVAILABLE`，不伪造建议 | `module_advice_api_test` 5/5 |

### 过程中的一个真实 bug

最初的 1h 去重是"每次 flush 只处理当前快照"，导致逐个到达的用户被互相挤掉：
第 1 次 flush 只看到 user0 并标记，第 2 次跳过 user0、只标记 user1……聚合桶永远凑不齐 k≥5。
改为**跨 flush 累计**后，k 能正常达到（`reportNowFlushesOutbox` 覆盖了这个场景）。

## 2. 未对齐（按依赖排序）

| 项 | 原因 / 下一步 |
|---|---|
| `hello` 签名 `HMAC(device_key, session\|uid\|exp)` | ✅ 已实现：`session/uid/exp/sig` 校验，`--require-hello-sig` 强制（见 67） |
| IPC 分片（>64 KiB） | ✅ 已实现：frag 帧 + 重组，两端自动分片（见 67） |
| DB 只读直连（短时只读密钥） | ✅ 已实现：`db.grant` + mode=ro + 7 天补读 + 审计（见 68） |
| `analytics.db` 三表 + 保留期 | ✅ 已实现：agg/advice/outbox + k≥5 + 90/30/7 天（见 69） |
| 第 7 通道 34007 + `NetworkGate` purpose `Advice` | 独立改动，涉及 5 处网络配置 |
| L0/L1/L1-out/L2 分级、隐私开关、删除权 | 依赖出端与 UI |
| outbox 出端（MQTT TLS1.3 + mTLS、ack/重试/轮转） | 依赖边侧就绪 |
| mDNS / mTLS | 同上 |
| headless target / 10 用户轮换 | 多终端批次 |
| 模型层（`OnnxAdviceModel` / 子进程） | **本轮按要求不做** |

## 3. 测试与验证

```sh
bash build_scripts/test_all.sh        # 全量 81/81（失败项重试一次）
```

- `hypervisor_test`：**23/23**（新增 6 项：假名、health/capabilities、advice.req、report.now、1h 去重、std/窗口）。
- `module_advice_api_test`：**5/5**（appAdvice 的降级语义）。
- `hypervisor_integration_test`：4/4。
- 全量：**82/82**（`ui_responsive_touch`/`ui_highdpi_touch` 各偶发一次，重试通过；见 63 §5 判定口径）。

## 4. 部署注意

- 用户级 daemon 现在会在 `$XDG_STATE_HOME/orange-pi-terminal/device-salt` 生成 salt；
  系统级单元建议加 `--state-dir /var/lib/orpi-hypervisor` 并确保目录属主。
- `identity.kind=fallback-sha256` 表示 salt 不可用（回退旧行为），此时不建议出端。
- 轮换 salt 会使历史 subject 全部失效，等同重置假名空间。
