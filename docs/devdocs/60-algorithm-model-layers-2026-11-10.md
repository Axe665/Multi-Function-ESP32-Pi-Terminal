> **已被 [61-shared-student-offline-2026-11-10.md](61-shared-student-offline-2026-11-10.md) 取代。**
> 旧“15 KB per-metric / 15 KB generic 主模型”方案作废；以 61 的算法层 + 单一 shared student 为准。

# 算法层 / 模型层拆分

当前 HyperVisor 把窗口聚合、特征计算、规则和模型接口放在同一条链路里；21→64→32→3
的小模型只有 3,587 个参数（约 15 KB），这不是“模型层”的合理边界。建议明确拆成两层。

## 1. 分层

```text
record
  ↓
Algorithm Layer（确定性、可解释、可在 Pi CPU 跑）
  ├─ 时间窗/缺失/乱序/去重
  ├─ 5m 原始 + 1m 桶、24h 保留
  ├─ robust stats：median/MAD/EWMA/趋势/变点
  ├─ metric profile：kind/unit/normal range（可选）
  ├─ 规则/阈值候选（RuleEngine）
  └─ AlgorithmSnapshot + FeatureBundle
  ↓
Model Layer（学习层，ONNX）
  ├─ shared generic encoder（冷启动/未知 metric）
  ├─ per-metric head（可选，不为每个 metric 复制完整模型）
  ├─ risk + confidence
  └─ 低置信度/失败回退 Algorithm 的规则
  ↓
Advice Composer
  ├─ 规则候选 + 模型预测合并
  ├─ 安全/方向语义以规则/profile 为准
  └─ advice.v1（source=local）
```

## 2. 算法层职责

- 数据质量：时间戳、乱序、重复、缺失、样本数不足。
- 窗口与统计：5m/1h/24h、median/MAD、EWMA、斜率、相对变化、变点。
- 语义/单位：可选 metric profile；没有 profile 也能处理。
- 规则：确定性阈值、方向、冷却、免责声明；规则必须可单测。
- 输出稳定的 `AlgorithmSnapshot`，不依赖模型。
- 在 Pi 3B 上纯 C++ CPU，成本和延迟可预测。

## 3. 模型层职责

- 只学习算法层输出的抽象特征/序列，不直接读 DB、不解析单位。
- **shared encoder**：跨 metric 共享，处理未知 metric 的冷启动。
- **per-metric head**：在共享 encoder 上加小头，而不是为每个 metric 存一个完整模型。
- 输出 `risk + confidence`，不生成自由文本。
- 模型版本、opset、feature order、hash、阈值、回退策略独立管理。
- 模型失败/低置信度 → 算法层规则或 `NO_ADVICE`。

## 4. 为什么现在的模型太小

- 21→64→32→3 只有 3,587 参数，15 KB；容量被输入/结构限制。
- 训练样本是合成 20k 行，标签是 z-score 规则；模型主要学了一个统计阈值，不是领域模型。
- 单纯把 MLP 放大不会解决语义/数据问题；先把算法层特征做厚，再让模型学 residual/趋势。
- 建议下一版模型层：
  - 输入 64–128 维 AlgorithmSnapshot（多尺度统计、质量、profile、趋势）；
  - shared encoder 96→128→64，约 2–5 万参数（100–200 KB）；
  - per-metric head 3–5k 参数；
  - 可选 1D CNN/GRU 处理 5m 序列，但需 Pi 实测；
  - 目标：模型 <2 MB、session <20 MB、单次 <10 ms（待 Pi 实测，不提前宣称）。

## 5. 接口建议

```cpp
struct AlgorithmSnapshot {
    QString metric;
    QString kind;       // optional
    QString unit;       // optional
    double normalMin;   // optional
    double normalMax;   // optional
    WindowStats windows[3];
    QualityStats quality;
    QVector<RuleCandidate> rules;
    QVector<float> modelFeatures; // 版本化
};

class IAlgorithmLayer {
    virtual AlgorithmSnapshot analyze(const RecordInput&, qint64 now) = 0;
};

class IAdviceModel {
    virtual QVector<MetricPrediction> infer(const AlgorithmSnapshot&) = 0;
};

class IAdviceComposer {
    virtual QVector<AdviceItem> compose(const AlgorithmSnapshot&,
                                        const QVector<MetricPrediction>&) = 0;
};
```

- `FeatureStore` 的窗口/特征逻辑上移到 Algorithm Layer；
- `RuleEngine` 也属于 Algorithm Layer；
- `IAdviceModel` 只吃 `AlgorithmSnapshot`；
- `HypervisorEngine` 只做编排和 IPC，不直接拼规则/模型。

## 6. 迁移顺序

1. 抽出 `AlgorithmSnapshot`/`WindowStats`/`QualityStats`，保持现有行为；
2. 把 FeatureStore + RuleEngine 标记为 Algorithm Layer；
3. 训练脚本按 AlgorithmSnapshot 重新导出 64–128 维特征；
4. 训练 shared encoder + per-metric head；
5. 接入 `OnnxAdviceModel` + `ModelRegistry`；
6. Advice Composer 合并规则/模型，保留 source 标记；
7. Pi 3B 测 RSS/延迟/5min 批次。

## 7. 当前状态

- 还没有代码拆分；`FeatureStore/RuleEngine/HypervisorEngine` 仍混在一起。
- `generic_risk`/per-metric 模型是旧 21 维特征训练产物，不应作为模型层最终形态。
- 先拆层，再决定是否重训；不要用“放大 15 KB MLP”替代算法层建设。

## 8. 模型体积目标

- **目标范围：70–100 MB**（FP32 模型文件；训练目标）。
- **Pi 3B 部署硬上限：50 MB**；超过 50 MB 不进入端侧默认部署。
- 因此 FP32 70–100 MB 是训练目标；Pi 3B 默认部署使用 INT8（目标 ≤50 MB），不能直接部署 70–100 MB FP32。
- 体积不是唯一指标：还要过 p95、RSS、热降频和超时回退门槛；不达标就退回更小模型或算法层规则。
