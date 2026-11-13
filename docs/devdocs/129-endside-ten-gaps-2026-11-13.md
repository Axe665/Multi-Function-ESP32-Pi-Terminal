# 端侧 v2.3 缺口修复（10 项，2026-11-13）

本轮按《端侧 v2.3 全量对照》清单的「一、端侧代码缺口」逐项收口。
不改渲染与模糊实现（见上一轮交接），只动 hypervisor / core / headless 与测试。

## 一、逐项结果

| ID | 事项 | 实现 | 验证 |
|---|---|---|---|
| E-10 | 建议生成异步化 | 新增 `AdviceAsyncWorker`（独立 QThread + 常驻 writer）；`HypervisorEngine` 改 `QObject`，`advice.req` 在文案模型可用时立即回 `status=pending`，完成后 emit `adviceResultReady`；`HypervisorServer` 把结果推给发起会话；`HypervisorClient` 处理 pending 与主动帧 | 新增 `hypervisor_ipc_integration::asyncAdvicePush`（假后端 → pending → 主动帧，含文案断言） |
| E-01 | 文案 logprob 校验 | `AdviceTextWriter` 读后端 `logprob`，低于 `kDefaultMinLogprob=-1.2`（可用 `ORPI_ADVICE_MIN_LOGPROB` 覆盖）回规则模板；`scripts/advice_backend.py` 优先走常驻 `llama-server`（`/completion` + `logprobs`）算 token 平均 logprob，没有 server 时退回 `llama-cli` 并明确返回 `logprob:null` | 编译 + 现有 `advice_text_writer` 测试；新路径需在带 `llama-server` 的部署上跑 |
| E-09 | 文案 p95 ≤15 s | 后端常驻（省掉每次进程启动）+ 异步化（UI 不再等）；生成时间本身受 Pi 3B 算力限制，需实测 | **Pi 实机未测**（本轮结束时 Pi 网卡无载波） |
| E-02 | 集体 advice 消费端 | `AnalyticsStore::collectiveAdvice()` 读 `subject='' AND source='edge'`；`advice.history` 结果带 `collective`；客户端新增 `adviceCollective` 属性 | 代码 + 编译；QML 展示留待下一轮（避免动布局审计） |
| E-03 | headless 持续 1 Hz | `HeadlessMain` 改为会话期间 `QEventLoop + QTimer(1000)` 持续注入 `intervalSeconds` 条；mock 期间暂停外层轮换 timer，避免重入 | `headless_rotation`（10 用户）、`headless_memory` 均通过 |
| E-05 | 三条 p95 断言 | `performance_budget_test` 新增：过滤层 ingest p95 <2 ms、规则建议 p95 <50 ms、5 min 批次 p95 <100 ms | 本机实测 14 µs / 规则通过 / ~7 ms（均达标） |
| E-06 | DB 写入 p95 <5 ms | 既有断言保留并复跑 | 本机通过；**Pi 3B 未复测**（历史 10.2 ms） |
| E-07 | 24 h 0 崩溃记录 | `tools/perf/hypervisor_stability.sh` 增加崩溃检测（进程消失立即判 FAIL）+ JSON 报告（`ORPI_STABILITY_REPORT`，含 samples/crashed/growth） | 脚本语法 + 短跑；24 h 记录待真机 |
| E-08 | 写授权 24 h | 核实 `FileApiBroker::grantWrite(..., ttlSeconds=86400)`，导出路径显式传 86400 | 新增 `performance_budget_test::fileWriteGrantTtl` |
| E-04 | trend-mlp ONNX 路径 | 新增 `TrendModelClient`（行 JSON、50 ms 推理预算、崩溃 3 次熔断）；`HypervisorEngine::setTrendModelBackend()`，缺后端时回退 shared student / 规则；`scripts/trend_model_backend.py`（onnxruntime 可选，缺产物返回 `model_missing`/`onnxruntime_missing`）；`health.trend_model` 暴露状态；deploy 安装为 `libexec/.../trend-mlp` | 编译 + 回退路径；**`trend-mlp.onnx` 产物仍缺**（训练规格见 devdocs 117） |

## 二、协议变化

`advice.req` 响应新增一种形态（向后兼容：模型不可用时仍是原来的同步结果）：

```json
{"ok": true, "result": {"status": "pending", "request_id": "<uuid>", "window_ms": 300000}}
```

生成完成后 daemon 主动发一帧（`id` 为新 uuid，客户端按 `result.request_id` 匹配）：

```json
{"ok": true, "result": {"status": "ok", "request_id": "<uuid>",
  "advice": {"schema": "orpi.advice.v1", "module_id": 83, "items": [...], "source": "local"},
  "rewritten": 1, "elapsed_ms": 15234}}
```

`advice.history` 响应新增 `collective: []`（边/云集体建议，`source=edge`）。

## 三、验证记录

- 本机（x86，host Qt 6.5.3）：全量构建通过；`ctest` 全绿（见本轮测试日志）。
- 交叉编译（aarch64，`toolchain-pi653.cmake` + `cross-build/env.sh`）：通过。
- 实机：本轮结束时 Pi `enp2s0` 无载波（`NO-CARRIER`），SSH 不可达，E-06/E-09 的 Pi 实测与部署顺延。

## 四、遗留

1. E-04 的模型产物（`trend-mlp.onnx`）与 onnxruntime 依赖仍需训练/打包。
2. E-01 的 logprob 只有在部署 `llama-server` 后才真正生效（`third_party/llama-aarch64/` 目前只有 `llama-cli`）。
3. E-02 的 QML 展示（建议页“集体建议”区块）未动，数据已在 `adviceCollective`。
4. Pi 恢复后：部署新包 → 跑 `performance_budget`（DB p95）与 `hypervisor_stability.sh`（24 h）。
