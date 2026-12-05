# 端侧验收报告（v2.2 §4.4–§11，2026-11-10）

> 范围：端侧实现与可自动化验收。模型层按约定暂缓；三台真机与 72 h 长跑属部署批次。
> 基线：`94311bc`（含 `0198b40`…`1f4c0a1` 的 §4.4–§11 批次、`f838d7b` 电量回退、
> `fbd5b6e` 无头模式、`94311bc` 稳定性冒烟）。

## 1. 逐章完成情况

| 章节 | 结论 | 关键证据 |
|---|---|---|
| §4.1 进程/IPC | ✅ | hello 签名（`--require-hello-sig`）、分片、record/advice.req/report.now 字段、系统级 socket 启用（79/80） |
| §4.2 过滤层 | ✅ | DB 只读直连（`dbGrantRoundTrip`）、analytics 三表（`analyticsKeepsKAnonymousBuckets`）、k 抑制、保留期（68/69） |
| §4.4 DB/File | ✅ | 用户库 `/var/lib`、`exportAdvice`/`exportL0`（宿主代理+审计）、attachments 声明（71/77） |
| §4.5 user-side | ✅ | `features.req` L1-out + `L1OutClient`（72）、隐私开关（`privacy_settings_test`） |
| §4.6 server-side | ✅ | telemetry `advice[]`/`quality=low`、outbox 队列、MQTT QoS1（73/81/83） |
| §4.7 网络 | ✅ | 34007 + `Purpose::Advice`（71）、mDNS 发现 + CA 指纹（78）、mTLS 客户端（72/81） |
| §4.8 失败模式 | ✅ | 聚合库重建（`corruptAnalyticsIsRebuilt`）、磁盘满内存队列、60 s 补传、提示注入（75） |
| §8.1/8.2 隐私 | ✅ | 分级落点、删除权（`deleteSubjectDropsSmallBuckets`）、文本二次脱敏（74） |
| §8.3 合规 | ✅ | L0 可携带、导出/删除/授权变更审计（73/74） |
| §8.5 演示 | ✅ | DemoMode 5 用户同意记录（`demo_mode_test`）、横幅、seed 脚本（74/77） |
| §11 验收 | 🟡 | 性能/稳定性/数据质量脚本（76）；三台与 72 h 未跑 |

## 2. §11.1 功能验收逐条

| 用例 | 状态 | 证据 |
|---|---|---|
| schema 拒绝 | ✅ | `recordPayloadIsRevalidated` |
| HyperVisor 假名/窗口/k≥5 | ✅ | `deviceIdentityPseudonymizes`、`featuresAcrossWindowsUseBuckets`、`analyticsKeepsKAnonymousBuckets` |
| user-side 只回当前用户 | ✅ | `usersAreIsolated` |
| server-side 出聚合包 | ✅ | `serverSideAggregationIsAnonymous`、`telemetryCarriesLowConfidenceAdvice` |
| 隐私开关 | ✅ | `privacy_settings_test` 5/5；QML 三开关 |
| L1-out 默认出端 | ✅ | `featuresExportOnlyL1Out`、`buildPayloadKeepsOnlyL1OutFields`；无 endpoint 不出端 |
| 关闭后只本地建议 | ✅ | `L1OutClient::configured()==false` → `L1OUT_FALLBACK` |
| DB 只读 | ✅ | `dbGrantBackfillsAndExpires`、集成 `dbGrantRoundTrip` |
| device_salt | ✅ | 每设备不同、0600、不导出；系统级 `/var/lib/orpi-hypervisor/device-salt` |
| 提示注入 | ✅ | 控制字符清理、字段白名单、无工具调用 |
| server-side 限流 | ✅ | `oneHourContributionIsDeduplicated` |
| mDNS 发现 | ✅ | `edge_discovery_test` 6/6（解析/指纹/假边拒绝）；真实边未接入 |
| 配对与 mTLS | 🟡 | 客户端 mTLS 已实现；配对码/证书签发属边侧 |
| 双网切换 | 🟡 | 既有 `ConnectionManager`；outbox 60 s 重试 |
| 三台终端上线 | ❌ | 无真机 |
| 无头 10 用户 | ✅ | `orange_pi_terminal_headless`：10 用户 × 1 轮、10 个隔离库（85） |
| 72 h 稳定性 | 🟡 | 脚本就绪 + 本机 10 min 冒烟 PASS（18 MB，-2%；86）；未在目标机长跑 |
| 备份恢复 | ✅ | 既有 `backup_test`/`backup_async_job`（全量中通过） |

## 3. §11.2 性能（开发机 Release，`hypervisor_perf`）

| 指标 | 预算 | 实测 p95 |
|---|---|---|
| `record` 单条 | <2 ms | **0.09 ms** |
| `advice.req` 端到端 | <50 ms | **0.085 ms** |
| 5 min 批次生成+入队 | <100 ms | **0.4 ms** |

常驻内存/72 h：脚本采样 RSS，目标机执行。

## 4. §11.4 数据质量

`tools/perf/quality_check.py contracts/examples/telemetry.blood-pressure.json`：
批次 1、桶 2、k≥5 占比 100%，无违规字段，advice 带 `source/quality`。

## 5. 系统级运行状态（本机实测）

- `hypervisord.socket`：enabled + active；
- `/run/mt-hypervisor/hypervisor.sock`：`srw-rw---- root:orpi-hypervisor`；
- 普通用户 health：`status=ok`、`hello_signature=required`、`identity.ready=true`、
  `analytics.ready=true`、`clock.source=steady_clock`；
- 签名 hello：用 `/var/lib/orpi-hypervisor/device-key` 现算 HMAC → `signed=true`。

## 6. 未完成 / 外部依赖

1. 三台真机（Pi 3B + A64/Rock64）与 72 h 长跑；
2. ~~`--headless` 目标与 10 用户轮换~~（已完成，见 85）；
3. 边侧配对码/证书签发、mDNS 真实边联调；
4. 模型层（§4.3）按约定暂缓；
5. `ui_responsive_touch` 在软件渲染下偶发 flaky（与产品代码无关，`ui_highdpi_touch` 同构建可通过）；
6. 稳定性只做了 10 min 冒烟（86），72 h 待目标机。

## 7. 复现命令

```sh
bash build_scripts/test_all.sh                 # 88/89（1 项 UI flaky；mqtt_broker_integration 默认 SKIP）
ORPI_MQTT_TEST=1 .orpi-test-build/mqtt_broker_integration_test   # 需本地 TLS mosquitto
tools/contracts/check_contracts.py --check
tools/perf/quality_check.py contracts/examples/telemetry.blood-pressure.json
```
