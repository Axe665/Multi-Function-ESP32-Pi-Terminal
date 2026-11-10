> **已被 [61-shared-student-offline-2026-11-10.md](61-shared-student-offline-2026-11-10.md) 取代。**
> 旧“15 KB per-metric / 15 KB generic 主模型”方案作废；以 61 的算法层 + 单一 shared student 为准。

# HyperVisor 泛化设计（避免被当前模块绑死）

结论：**运行时核心已经是通用的**，但训练资料、默认规则和文案把“示例模块”写成了“覆盖范围”。这会让新模块看起来必须先改代码/重训模型才能接入，方向不对。

## 1. 当前哪些是通用核心

- `FeatureStore` 以 `<record>.<字段路径>` 为 metric key，不依赖 module_id 白名单。
- `record` 只要求合法 record 名 + 数值 payload；新模块不需要改 HyperVisor。
- 规则 JSON 的 `metric` 是任意字符串；默认血压规则只是示例，不是契约。
- `IAdviceModel` 的输入是 21 维特征 + metric/module，不依赖具体模块类型。
- `HypervisorClient` 按 module_id 查 `module_records`，module_id 由页面/模块决定。
- outbox 按 metric/module 聚合，不枚举模块。

## 2. 当前过拟合点

- `training/metric-catalog.json` 列了 11 个现有 metric，容易被误读成“只支持这些”。
- `training/rule-labels.json` 的阈值是现有模块的 demo，不是通用标签规范。
- `hypervisor-rules.default.json` 只有血压，容易让新模块以为必须改默认规则。
- 训练说明以血压/环境为例，缺少“未知 metric 冷启动”的明确路径。
- QML 默认 module_id=83，只是默认值，不是限制；文档没有强调。

## 3. 泛化目标

### 3.1 metric profile 可选描述

模块 manifest 可选增加 `hypervisor_profile`（不强制）：

```json
{
  "metric": "sample.environment.temperature_c",
  "kind": "environment",
  "unit": "C",
  "normal_min": 10,
  "normal_max": 30,
  "label_policy": "optional-rule-id"
}
```

- 有 profile：可用单位/正常范围做规则标签和模型归一化；
- 无 profile：仍接收任意 metric，走统计特征 + 通用冷启动，不给强结论；
- HyperVisor 不因缺 profile 拒收 record。

### 3.2 模型分层

1. **通用冷启动模型**：所有 metric 共用，输入 21 维标准化特征，输出 info/watch/alert + confidence；
   - 不依赖 metric 名称/单位；
   - 对未知 metric 先给统计异常/趋势建议，标注低置信度。
2. **可选 per-metric 微调**：有足够标签时再训练专用小模型；
   - 不让“每新增一个模块就必须训练一个新模型”成为接入前提。
3. **规则 fallback**：无模型/低置信度/新 metric 时使用配置规则或 `NO_ADVICE`。

### 3.2.1 `generic_risk` 的准确边界

`generic_risk` 是一个**共享小 MLP**，不是 LLM/领域诊断模型：

- 输入：5m/1h/24h 各 7 个无量纲量（`n_log/z/rel_slope/rel_range/last_ratio/span_ratio/n_frac`），共 21 维；
- 不使用 metric 名、unit、module_id；
- 输出：`info/watch/alert` + confidence；
- 标签：合成数据的通用 z-score 统计风险，不是医学/安防标签；
- 用途：新 metric 没有专用模型时的冷启动 fallback；
- 局限：只判断“相对自身 24h 基线的统计异常/趋势”，不知道低血压/高血压的方向语义，不能替代规则/领域标签。

模型文件：`models/generic_risk/generic_risk.onnx` + `generic_risk.json`。
per-metric 模型是可选 override，不是接入新模块的前提，也不是默认全部加载。

### 3.3 Pi 3B 预算

- 输入固定 21 个 float32，不接高维 embedding/大上下文；
- 通用模型建议 MLP ≤ 2k 参数，模型 < 1 MB，int8 可选；
- 推理目标：单 metric < 10 ms、常驻内存增量 < 8 MB（待 Pi 实测，当前不宣称达标）；
- 不为每个模块加载大模型；共享模型 + 可选小模型覆盖。

### 3.4 标签与隐私

- 通用模型只学趋势/统计异常，不声称医学/安防结论；
- 模块可提供 label policy 或人工标签；没有标签就输出低置信度或不输出；
- 训练数据不绑 module_id 枚举，只记录 metric/kind/unit（可选）；
- outbox 仍 k≥5、无 user_id。

## 3.5 模型路由（计划）

```json
{
  "schema": "orpi.hv.model-index.v1",
  "generic": "generic_risk",
  "overrides": {
    "measurement.blood_pressure.systolic": "measurement_blood_pressure_systolic"
  }
}
```

- `overrides` 的 key 是完整 metric，精确匹配；
- 无命中 → `generic_risk`；
- 专用模型使用各自 mean/std，generic 使用 `dimensionless_v1`；
- 懒加载，最多缓存 1–2 个 session；
- 模型缺失/损坏/低置信度 → generic → 规则/NO_ADVICE。

## 4. 需要改的接口（下一轮）

1. manifest 可选 `hypervisor_profile` 解析（缺省不拒载）。
2. `record` 可选携带 `metric_profile`/`unit`；FeatureStore 保存 descriptor。
3. `MetricPrediction`/`IAdviceModel` 增加可选 profile，供通用模型归一化。
4. 默认规则拆成 `examples/rules.*.json`；核心默认不再暗示只有血压。
5. 训练 JSONL 支持 `kind/unit/normal_min/normal_max` 可选字段；通用模型忽略 metric 名。
6. QML 页面默认 module_id 改为“从当前模块上下文取”，无上下文时提示输入；83 只是演示默认。

## 5. 测试补充

- 未知 metric（未出现在任何 catalog）record → 不拒收，按规则/冷启动输出或 NO_ADVICE。
- 无 profile 的 metric 训练/推理走通用模型。
- Pi 3B：通用模型 RSS/延迟/5min 批次。
- 新模块只改 manifest/规则，不改 HyperVisor 代码即可接入。

## 6. 现状

- 运行时核心不需要模块枚举；当前 11 个 metric 只是**示例集**，不是支持上限。
- 默认规则仍是血压 demo；通用模型/ONNX 尚未实现。
- 训练包已有通用 21 维特征和多 metric 循环，但 `metric-catalog` 名称应理解为示例。
