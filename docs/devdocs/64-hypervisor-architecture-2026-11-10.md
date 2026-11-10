# HyperVisor 当前实现架构（2026-11-10）

> 范围：**已经落地的部分**（主干 + 用户级 systemd），不包含规划。
> 未接线项在文末单列，并标注"未实现"，避免把设计当现状。
> 图：`../assets/hypervisor-architecture-2026-11-10.png`（1800×1320）、同名 `.svg`。

![HyperVisor 当前实现架构](../assets/hypervisor-architecture-2026-11-10.png)

> **会话绑定口径**：方案 §2.3 的「会话 token」与 §4.1 的 hello 签名是同一机制；
> 实现按 §4.1（`sig=HMAC(device_key, session|uid|exp)`），见 95 号。
>
> **2026-11-10 P2 重绘注记**：图已按 P0–P2 收口后的实现重绘（1800×1320）。
> 下文正文是 09:35 的快照，其中「系统级未安装」「无 analytics.db / MQTT / outbox 发送」
> 「24 h 窗口」「orpi-hypervisor.sock」等描述已过时；以新图、88 号与 89 号为准。
>
> **2026-11-10 更新注记（图与本文后续条目以此为准）**
> 假名 `HypervisorIdentity`（HMAC-SHA256 + device_salt）、`appAdvice`（`ModuleAdviceApi`）、
> 7 天同时段基线（`backfill` 通道）、跨 flush 累计的小时桶（1 h 去重）、出端 `subjects` 前 16 hex（64-bit）
> 已落地；图中仍把 FeatureStore 写作“24 h 窗口”，实际分钟桶与去重表已扩到 7 天。
> 未接线项仍见文末 §6（其中“假名”“appAdvice”“1 h 去重”已不再是缺口）。


## 1. 组件与职责

| 组件 | 位置 | 职责 | 关键约束 |
|---|---|---|---|
| `HypervisorAdviceView.qml` | 宿主 QML | 显示连接状态、建议卡片、刷新按钮；只读 `hypervisorClient` | 不接触数据库/密钥/user_id |
| `HypervisorClient` | `src/core/` | 复用 systemd socket 或 spawn daemon；登录 hello；refresh 拉 24h 记录推 HV | 断线 400 ms 重连；登出断开 |
| `UserDatabase` | `src/security/` | 模块数据唯一写入口；提供 24h `module_records` 查询 | HV 不打开该库；查询只读 |
| `HypervisorServer` | `src/hypervisor/` | QLocalServer（0600）、peer UID 校验、systemd fd3、帧循环 | 单帧 ≤64 KiB |
| `HypervisorEngine` | 同上 | 方法分发、单连接会话绑定、`advice.v1` 投影 | 未 hello 调 record/advise → `NO_SESSION` |
| `FeatureStore` | 同上 | payload 拍平、去重、**7 天分钟桶 + 5m 原始**、5m/1h/24h 特征与 7 天同时段基线 z | 内存态，重启清空 |
| `RuleEngine` | 同上 | JSON 规则、冷却、命中生成 `AdviceItem` | 无命中 → `NO_ADVICE`；文案不含诊断结论 |
| `HypervisorIdentity` | 同上 | device_salt + HMAC 假名（16 hex / 64-bit） | salt 0600、首启生成、不导出 |
| `ModuleAdviceApi` | `src/core/` | 模块页 `appAdvice` 注入；只回当前用户 + 本模块 | 未登录/未连接 → UNAVAILABLE |
| `IAdviceModel` / `RuleAdviceModel` | 同上 | 模型接口；当前把规则命中投影成预测 | ONNX 后端未接入 |
| `ServerSideAggregator` | 同上 | 全用户快照按 metric+module 聚合，k≥5 写 outbox | 不写 user_id/原始序列/min/max |
| `HypervisorPaths` | 同上 | 默认 socket / 规则路径 | 覆盖项见 §4 |

## 2. 数据流（user-side）

```text
登录 → hello(user_id) → 服务端只存 SHA-256(user_id)
打开/刷新“健康建议” → UserDatabase.queryModuleRecords(module, 24h, ≤500)
  → 逐条 record 推给 HV
  → FeatureStore：拍平 <record>.<field>、去重(metric+module+ts)、5m 原始 + 1m 桶
  → 快照：5m/1h/24h × (n/mean/slope/z/min/max/last)
  → RuleEngine：min_samples≥3、冷却按 user+module+rule
  → advice.v1（items: text/risk/confidence/metric）
  → HypervisorClient 投影 → QML 卡片
```

## 3. 数据流（server-side / outbox）

```text
Engine 周期/触发 flush
  → ServerSideAggregator.allSnapshots
  → 按 (module_id, metric) 分组，取 5m 窗口
  → k≥5 且 n_samples≥5 → 写一条 orpi.telemetry.v1 JSONL
  → privacy{k:5, pseudonym:"hmac16", raw:false}
  → 5 min 节流（force 供测试/手动）
```

**outbox 是本轮终点**：没有 MQTT/HTTP 拉取、mTLS、ack、重试、轮转。

## 4. IPC 与路径

```text
帧：u32le 长度 + UTF-8 JSON，单帧 ≤64 KiB，超时 5 s
方法：hello / record / advise / health
错误码：INVALID_ARGUMENT / NOT_AUTHORIZED / NO_SESSION /
        UNKNOWN_METHOD / NO_ADVICE / BUSY / INTERNAL
```

| 项 | 用户级（当前 active） | 系统级（未安装） |
|---|---|---|
| socket | `%t/mt-hypervisor/hypervisor.sock`（用户级） | `/run/mt-hypervisor/hypervisor.sock`（0660，组） |
| 服务 | `hypervisord.user.service` | `hypervisord.service`（`DynamicUser=yes`） |
| outbox | `~/.local/share/orange-pi-terminal/hypervisor/outbox.jsonl` | `/var/lib/orange-pi-terminal/outbox.jsonl` |
| 规则 | `~/.local/share/orange-pi-terminal/hypervisor-rules.default.json` | `/usr/share/orange-pi-terminal/hypervisor-rules.default.json` |
| peer UID 校验 | 保留 | 关闭（`--no-peer-uid-check`，靠 socket 组） |

覆盖：`ORANGE_PI_HYPERVISOR_SOCKET`、`ORANGE_PI_HYPERVISORD`；宿主 spawn 时传
`--socket … --outbox …`。

## 5. 状态与失败语义

- Client 状态：`starting → connecting → ready`，登录前 `waiting_login`，
  计算中 `refreshing`，无命中 `no_advice`，异常 `error / unavailable / disconnected`。
- HV 无规则命中 → `NO_ADVICE`，不伪造 `info`。
- `record` 的 `ts_ms` 超出 `[now−24h, now+5min]` → `INVALID_ARGUMENT`。
- 模型/ONNX 失败（未来）→ 回退规则；规则也不命中才 `NO_ADVICE`。

## 6. 未接线（图中虚线）

| 项 | 现状 |
|---|---|
| `AlgorithmLayer` / `AlgorithmSnapshot` | 未拆分，`FeatureStore`+`RuleEngine` 仍混在引擎内 |
| `OnnxAdviceModel` / `ModelRegistry` | 33.95 MB shared student 已训练，`hypervisord` 未加载 |
| 离线手动推理 | 未实现（需 inference-worker + cgroup + 硬超时） |
| 持久化 | 无；重启丢 24h 窗口 |
| batch record / 限流 / 背压 | 无；客户端回填上限 500 条 |
| 用户删数据后失效 | 删除不会通知 HV 清理内存 |
| IPC token / 远程鉴权 | 仅 UDS peer UID 或 socket 组权限 |
| 边侧网络 | 无 MQTT/HTTP 拉取、mTLS、ack/重试/轮转 |

## 7. Mermaid（可渲染版）

```mermaid
flowchart TB
  subgraph HOST["orange_pi_terminal · 宿主进程"]
    QML["QML HypervisorAdviceView"]
    CLIENT["HypervisorClient"]
    DB[("UserDatabase<br/>module_records")]
    QML <--> CLIENT
    CLIENT -->|"queryModuleRecords 24h ≤500"| DB
  end

  IPC["IPC: Unix socket<br/>u32le + JSON ≤64 KiB<br/>hello/record/advise/health"]

  subgraph HV["hypervisord（独立进程）"]
    SRV["HypervisorServer"]
    ENG["HypervisorEngine"]
    FS["FeatureStore<br/>5m 原始 + 1m 桶 / 24h"]
    RULE["RuleEngine<br/>JSON 规则 + 冷却"]
    MODEL["IAdviceModel<br/>RuleAdviceModel（当前）"]
    AGG["ServerSideAggregator<br/>k≥5 / 5min"]
    SRV --> ENG
    ENG -->|"ingest"| FS
    FS -->|"snapshot 5m/1h/24h"| RULE
    RULE -->|"AdviceItem"| ENG
    ENG <--> MODEL
    ENG -->|"flush"| AGG
  end

  CLIENT <-->|"请求/响应"| IPC
  IPC <--> SRV
  DB -.->|"宿主推送 record"| CLIENT
  RULE --- RULES[("rules JSON")]
  AGG -->|"orpi.telemetry.v1 JSONL"| OUT[("outbox.jsonl")]

  subgraph PENDING["未接线"]
    ALGO["AlgorithmLayer / AlgorithmSnapshot"]
    ONNX["OnnxAdviceModel / ModelRegistry"]
    OFFLINE["离线手动推理"]
  end

  subgraph DEPLOY["systemd"]
    USOCK["用户级 socket 0600 · active"]
    SSOCK["系统级 socket 0660 · 未安装"]
  end
  USOCK -.-> SRV
  SSOCK -.-> SRV
```

## 8. 相关文档

- 设计与协议：`55-hypervisor-skeleton-2026-11-09.md`
- 收尾与未做：`56-hypervisor-round-wrapup-2026-11-09.md`
- 模型口径与离线推理：`61-shared-student-offline-2026-11-10.md` §7
- 本轮硬化（TTL/测试/部署状态）：`63-p0-hardening-2026-11-10.md`
