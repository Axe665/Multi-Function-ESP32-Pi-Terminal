# 算法层 + 单一 shared student + 离线手动推理（2026-11-10）

本文件取代旧的“每 metric 一个 15 KB 极小模型 / 一个 15 KB generic 模型”方案。
旧方案作废，模型包中的旧 ONNX 产物应删除。

## 1. 最终架构

```text
record
  ↓
Algorithm Layer（确定性、可解释、C++/CPU）
  ├─ 校验/去重/时间窗/5m+1m 桶/24h
  ├─ robust stats：median/MAD/EWMA/slope/change point
  ├─ quality：n/missing/stale/duplicate/dropped/采样间隔
  ├─ metric profile：kind/unit/normal range（可选）
  ├─ RuleEngine → RuleCandidate
  └─ AlgorithmSnapshot + 固定 algo-v2 特征（64–128 维）
  ↓
Model Layer（ONNX，单模型）
  ├─ 一个 shared student，跨 metric
  ├─ 可选 per-metric head；不复制完整模型
  ├─ risk + confidence
  └─ 低置信度/失败 → RuleCandidate / NO_ADVICE
  ↓
AdviceComposer
  ├─ 规则负责方向/安全语义
  ├─ 模型只补充趋势/统计异常
  └─ advice.v1（source=local|api，origin=rule|model|offline）
```

## 2. 模型尺寸决策

- **目标范围：70–100 MB**（FP32 模型文件；训练目标）。
- **Pi 3B 部署硬上限：50 MB**；超过 50 MB 不进入端侧默认部署。
- 硬上限 50 MB 通过 INT8 量化满足；FP32 70–100 MB 只作为训练/研究产物。
- INT8 端侧模型必须过 Pi 3B 门槛：
  - p95 推理 < 1–2 s；
  - 推理 RSS 增量 < 200 MB；
  - 5 分钟连续运行不 OOM/不热降频；
  - 失败可超时回退。
- 不达标 → 退回更小模型或算法层规则。

## 3. 算法层要求

- 模型层不得读 DB、不得解析单位、不得依赖 metric 名。
- 算法层输出固定版本 `algo-v2` 特征；模型 metadata 记录特征版本/顺序/hash。
- 没有 profile 的 metric 仍接受；由相对统计特征 + 低置信度处理。
- 规则候选与模型预测分离，最终由 Composer 合并。
- 当前 `FeatureStore/RuleEngine/HypervisorEngine` 还未拆分；按 60 的迁移顺序做。

## 4. 离线手动推理 UX

按钮：`离线生成建议`，仅在无网络、已登录、模型可用、无备份/恢复时显示。

流程：

```text
点击
 → 检查无网络/模型/内存/温度
 → 模态“无网络，正在本地推理，请等待…”
 → 暂停应用内非必要任务（模块、音乐、浏览器、备份）
 → 禁用 QML 交互
 → 独立 inference-worker + cgroup（CPUQuota=300%，留 1 核）
 → 加载模型 + 推理
 → 成功/超时/OOM/热保护/模型错误
 → 关闭弹窗、恢复任务、解锁 UI
 → 显示建议或失败，source=offline
```

- **不字面冻结所有进程**：保留 systemd、显示/输入、watchdog、超时监控；
- 硬超时 60–120 s，超时杀 worker、恢复 UI；
- 模型懒加载/内存映射；50MB 模型加载时间可能 1–3 s；
- 推理不在 GUI 线程执行。

## 5. 已删除的旧方案

- 删除每个 metric 一个 15 KB MLP 的默认方案；
- 删除 15 KB generic_risk 作为“主模型”的方案；
- 删除 `models/<metric>/` 旧产物、旧评估和旧训练脚本；
- 旧 per-metric 模型只作为历史记录，不再进入运行时或模型包。

## 6. 当前状态（2026-11-10 更新）

- **shared student 已训练**：33.95 MB、21→4096→2048→3、opset 17，留出 6 个 metric
  accuracy 0.9836；元数据 `models/shared_student.json`，评估 `models/reports/eval-cpu.json`。
- **但尚未接线**：没有 `AlgorithmLayer`、`ModelRegistry`、`OnnxAdviceModel`、离线状态机，
  `hypervisord` 仍走规则；不能把"模型已训练"读成"建议已由模型生成"。
- 模型权重与数据集不入 git：走 GitHub Release `model-v1`，由 `tools/fetch_models.sh`
  按 `models/manifest.json` 校验下载。发布前需要人工上传资产（当前 Release 尚未创建）。
- 旧 15 KB per-metric/generic 产物已删除；`tools/train_advice_model*.py` 属历史脚本，待归档。
- Pi 3B 资源门槛（p95 1–2 s、RSS 增量 <200 MB、5 min 不 OOM）**未实测**
  —— 按要求本轮不做树莓派实测，见 `docs/devdocs/63-p0-hardening-2026-11-10.md`。

## 7. 口径裁决（2026-11-10，P0-9）

模型包引入后暴露出三处口径不一致：metric 命名空间、特征版本、`IAdviceModel` 入参。
以下裁决为唯一口径，后续实现与训练以此为准。

### 7.1 metric 命名空间

| 层 | 命名 | 例子 | 是否进入运行时 |
|---|---|---|---|
| 运行时键 | `<record>.<字段路径>`，由 `FeatureStore::ingest` 生成 | `measurement.blood_pressure.systolic` | **是，唯一键** |
| 训练域 | `telemetry.<domain>.<subject>.<field>`，跨领域泛化用 | `telemetry.health.vital.systolic` | 否 |
| 桥接 | `training/metric-map.json` 显式映射 | `measurement.blood_pressure.systolic → telemetry.health.vital.systolic` | 仅训练/评估 |

- 规则 JSON、`module_records`、`advice.v1`、`telemetry.v1` 只使用运行时键；不得把 `telemetry.*` 写进运行时配置。
- 训练数据里的 `telemetry.*` 是"领域泛化标签"，用于让模型学到跨单位、跨量纲的统计形态；不要求运行时 metric 与之一一对应。
- 没有映射的运行时 metric：走 `dimensionless_v1` 通用变换 + 通用模型（低置信度），不拒收。
- 模型 metadata 另记 `domain_metric`（训练域名）与可选 `runtime_metric`（映射目标），便于审计。

### 7.2 特征版本

- **当前交付锁定 `dimensionless_v1`**：21 维，逐窗口 7 个无量纲量
  （`n_log/z/rel_slope/rel_range/last_ratio/span_ratio/n_frac`），由 `FeatureStore` 的
  21 维绝对特征（`n/mean/slope/z/min/max/last`）变换而来。
- 变换公式**以 `tools/train_shared_student.py::generic_features()` 为唯一实现**，
  C++ 侧必须逐字节复刻，并用数据集前 N 行做向量测试（PyTorch 输出 vs C++ 输出的
  atol ≤ 1e-6）。
- 变换里的 `scale = |mean| + 1e-6`；`slope` 的单位口径必须与训练数据生成器一致
  （当前训练脚本按 `slope * 3600 / scale` 计算相对斜率，写 C++ 前先用向量锁定，
  不得凭注释猜测单位）。
- `algo-v2`（64–128 维 AlgorithmSnapshot 特征）是下一版本，**未实现前不重训**；
  模型 metadata 的 `feature_transform` 字段决定使用哪套变换，加载时校验版本。

### 7.3 `IAdviceModel` 接口

```cpp
// 目标形态（P1-11 引入 AlgorithmSnapshot 后）
class IAdviceModel {
public:
    virtual ~IAdviceModel() = default;
    virtual QVector<MetricPrediction> infer(const AlgorithmSnapshot &snapshot) = 0;
};
```

- 迁移期保留 `infer(const FeatureSnapshot &)` 作为 `RuleAdviceModel` 的兼容重载；
  `OnnxAdviceModel` 只实现 `AlgorithmSnapshot` 版本，并通过适配器把
  `FeatureSnapshot` 升级为最小 `AlgorithmSnapshot`（字段与 `dimensionless_v1` 对齐）。
- 模型层不得读 DB、不得解析单位、不得依赖 metric 名；`MetricPrediction` 只回
  `metric/moduleId/risk/confidence`，文案由 Composer 生成。
- 低置信度（< 阈值）、模型缺失、校验失败一律回退 `RuleAdviceModel`，不是回退到
  "空建议"；规则也不命中才返回 `NO_ADVICE`。

### 7.4 与离线推理的关系

离线手动推理（§4）只改变触发时机与资源隔离，**不改变上述三层口径**：离线路径同样
走 Algorithm Layer → Model Layer → Composer。

`advice.v1` 的来源标记按契约 v1 的兼容规则处理：

- `source` 保持 `local | api` 不变（v1 不扩枚举）；
- 新增**可选**字段 `origin ∈ {rule, model, offline}` 表达生成路径；
- 离线推理输出 `source: "local"` + `origin: "offline"`；
- 纯规则输出 `origin: "rule"`，模型输出 `origin: "model"`；缺失 `origin` 视为旧行为（规则）。
