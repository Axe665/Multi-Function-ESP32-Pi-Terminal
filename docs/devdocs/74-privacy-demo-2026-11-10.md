# §8.1/8.2 删除权与脱敏、§8.5 演示模式（2026-11-10）

## 1. 删除权（§8.3）

- `AnalyticsStore::deleteSubject(subject, k=5)`：
  - 删除该 subject 在 `agg` 与 `advice` 的全部行；
  - 重算桶：同一 `(metric,bucket_ms,module_id)` 内剩余 subject `<k` 时**整桶丢弃**，
    避免"删一个人但桶还在"破坏 k 匿名；
  - 返回删除行数（含整桶）。
- daemon `privacy.delete`：
  - 用 `hello` 绑定的 subject（per-subject contribution token 即会话假名，不落盘）；
  - 写审计 `privacy.delete`（JSONL，subject 前 8 hex、删除行数）；
- 宿主 `HypervisorClient::deleteMyAnalytics()`：同步等待 daemon 应答，写用户库审计
  `data.purge`（target `hypervisor.analytics`）；
- QML：隐私与数据页"删除我的分析数据"。

## 2. 文本二次脱敏（§8.2）

`redactText()` 在规则建议与 telemetry 建议出端前统一执行：

| 模式 | 处理 |
|---|---|
| 手机号 `1[3-9]\d{9}` | 替换为 `[已脱敏]` |
| 邮箱 | 同上 |
| 身份证 `\d{17}[\dXx]` | 同上 |
| URL `https?://...` | 同上 |
| 长设备序列号 `[A-Z0-9]{10,}` | 同上 |

词典保持为空：姓名/地名无法穷举，正则先拦截高置信模式；后续可追加本地词典文件。
正常中文建议（不含上述模式）原样返回。

## 3. 分级落点（§8.1）

| 级别 | 端侧位置 | 出端 |
|---|---|---|
| L0 | 用户 SQLCipher 库 `measurements/module_records` | 不出（只有本人导出） |
| L1 | `analytics.db.agg`（HMAC subject） | 不出 |
| L1-out | `features.req` 返回 mean/slope/z/n/window | 默认出端，可关 |
| L2 | `telemetry` 聚合包（k≥5、subject 前 8 hex） | 出边/云 |
| L3 | 建议文本（rules / telemetry advice） | 随 L2 出端，先过 `redactText` |

## 4. 演示模式（§8.5）

`DemoMode`：

- `--demo` 或 `ORANGE_PI_DEMO_MODE=1` 激活；
- 为 5 个演示用户（`demo-01`…`demo-05`）写"数据分析"同意记录到
  `<AppConfig>/demo/consent.json`：`consent=analytics`、`at`、`operator=demo-init`、`build`；
- 同一 build 下重复初始化幂等（不刷新时间戳）；
- QML 设置 → 隐私与数据页显示"演示模式：数据由 mock 生成，不混入真实用户数据"横幅；
- 关闭隐私开关后只本地建议（`PrivacySettings` 已有开关，§4.5）。

## 5. 验证

```sh
hypervisor_test        # 43/43（新增脱敏、deleteSubject 桶重算）
demo_mode_test         # 4/4（5 条同意记录、幂等）
ui_responsive_touch    # 1024×600 布局
```

## 6. 残余

- 演示用户的实际 mock 数据生成（模块记录/测量）仍由部署脚本负责，端侧只保证
  同意记录与横幅；
- 授权变更的审计（网络策略、模块权限）下一批补；
- 删除目前只覆盖 analytics（聚合/建议），L0 用户库删除走既有 `deleteUserData`。
