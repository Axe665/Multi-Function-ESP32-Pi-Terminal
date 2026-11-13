# 端侧文案模型运行时接入 + 隐私修复（2026-11-13）

前一轮（127）只完成 UI/IPC/文件摆放，模型运行时没通；本轮补齐并修
`_subjects` 出端问题。

## 一、模型运行时（P0）

| 项 | 做法 |
|---|---|
| llama.cpp | 交叉编译 aarch64（CPU 后端）：`llama-cli` + `libggml*/libllama*`，放 `pi_terminal/third_party/llama-aarch64/` |
| 子进程后端 | `pi_terminal/scripts/advice_backend.py`：line-JSON 协议，调 `llama/llama-cli` 单次推理（Pi 3B 约 2–5 s），输出 `{"ok","text","confidence"}` |
| 安装布局 | `libexec/orange-pi-terminal/advice-270m`（wrapper，与 main.cpp 默认一致）、`libexec/orange-pi-terminal/llama/`、`share/orange-pi-terminal/models/advice-270m/*.gguf` |
| 档位切换 | `AdviceTextWriter::setModelVariant` 选 full/fast；hello 后 `pushAdviceModelVariant()` 补发（daemon 重启不再丢档位） |
| fast 清单 | `models/advice/manifest-fast.json`（sha256 `43b8527d…`，82,241,536 B） |

## 二、隐私：`_subjects` 出端（P0）

- `ServerSideAggregator` 把 `_subjects` 写在**每个 aggregate** 里（端内删除权用），
  原 `OutboxSender` 只删根字段 → 16-hex 假名随 MQTT 出端，且边契约 `extra=forbid` 会整批拒收。
- 修复：
  - 提取 `OutboxSender::stripInternalFields()`：根 + `aggregates[]._subjects` 全删；
  - 磁盘 outbox `deleteSubjectOutbox` 与内存 outbox `dropSubjectFromMemoryOutbox`
    改为读 `aggregates[]._subjects`（兼容旧批次的根字段）；
  - 新增测试 `HypervisorTest::outboxStripsInternalSubjects`（16-hex 不再残留）。

## 三、其他（P2 部分）

- `dbGrant`：只读库路径拒绝 `/etc` `/usr` `/bin` `/sbin` `/boot` `/dev` `/proc` `/sys`
  （原有 owner 校验之外再加根限定）。
- `tools/perf/headless_memory.sh`：除 RSS 还断言「每个用户都真的注入过 mock 数据」
  （防登录 RATE_LIMITED 时脚本静默 PASS）。

## 四、仍待办（不在本轮）

- 证书吊销/续期闭环（P1，按要求跳过）。
- deb 交付路径（P1，跳过）。
- 文案生成异步化（现在仍主线程同步等子进程，最长 15 s/指标）。
- logprob 校验（wrapper 目前固定 confidence=0.8）。
- trend-mlp ONNX 与 `mt-hypervisor-model` 子进程（无模型产物）。
- 集体 advice（subject=""）消费端。
- headless 真 1 Hz 节拍（现在是单次 burst 30 条）。
- CI 的 UI 审计在 Qt 6.4.2 下 SKIP。
- 无头 WiFi U 盘导入、无头接入链路（用户暂缓）。
- 真机：三台/72 h/双网/mDNS。

## 验证

- 本机（x86，host Qt 6.5.3）：`hypervisor_test` 61 passed（含新增 `outboxStripsInternalSubjects`）
- 交叉编译（aarch64 / Qt 6.5.3）：通过，安装布局已核对
  （`libexec/orange-pi-terminal/{advice-270m,llama/}`、`share/.../models/advice-270m/*.gguf`）
