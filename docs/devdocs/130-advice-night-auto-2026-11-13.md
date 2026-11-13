# 夜间自动推理与静默时段（2026-11-13）

## 需求

1. 智能建议助手支持**夜间自动推理**；
2. 可设置**静默推理时段**；
3. 连不到边时，**不登录**也默认开始推理；
4. **不登录**也弹出推理通知。

## 实现

| 层 | 改动 |
|---|---|
| daemon 配置 | `--night-advice` 语义由 `ORPI_NIGHT_ADVICE`/`ORPI_NIGHT_START_MIN`/`ORPI_NIGHT_END_MIN` 控制，默认开启、23:00–07:00；`advice.night` IPC 可由宿主改写（写 QSettings） |
| daemon 调度 | `main.cpp` 新增 `nightTimer`（默认 60 s，`ORPI_HV_NIGHT_TICK_MS` 可调）；`HypervisorEngine::tickNightAdvice()` 判断时段、跑本地规则推理 |
| 无会话推理 | hello 时记录最近 `userKey`（假名）；没有会话时用它跑规则；从未登录过则用设备级集体建议兜底；都没有就不发 |
| 去重 | 同一文案 6 h 内不重复；生成成功后才占用 30 min 节流窗口（避免启动早期空跑把窗口占满） |
| 广播 | 新增 `adviceBroadcast` 信号 + `HypervisorServer::broadcastAdvice()`，发给**所有**连接，不校验 `session.bound` |
| 客户端 | 未登录也连接 daemon（只收广播，不发 hello）；收到 `night=true` 帧后 emit `nightAdviceReady(text, risk, edgeReachable)` |
| UI | 设置 → 智能建议助手 → 本地推理：夜间自动推理开关 + 静默时段（0–23 时，可跨零点）；主界面 `Connections` 收到信号后 `notify()`，边不可达时标题带「边未连接」 |

## 验证（本机，x86）

探针（`hello` + 3 条血压记录 + `advice.night{enabled:true,start:0,end:0}`）→ daemon 日志
`night advice: broadcast module=83 risk=watch`；客户端日志
`hypervisor client: connected (user=-)` → `night advice received: items=1`。

说明未登录（`user=-`）也能收到广播并弹通知；`edge_reachable=false` 时标题显示「夜间推理 · 边未连接」。

## 测试开关

- `ORPI_HV_NIGHT_TICK_MS=3000`：把夜间检查从 60 s 调到 3 s，便于现场观察；
- `start_min=end_min=0`：时段视为全天，便于白天测试。

生产部署不要设置这两个，保持默认 60 s / 23:00–07:00。

## 已知边界

- 从未登录过且 analytics 库里没有集体建议时不会推送（没有数据就不造假建议）；
- 通知在登录页可见，但「建议」页内的历史列表仍需登录会话；
- 真正「夜间推理写库」仍按 `source=local/edge` 落 `advice` 表，subject 为空（设备级）。
