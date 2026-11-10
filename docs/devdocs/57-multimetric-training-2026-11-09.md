> **已被 [61-shared-student-offline-2026-11-10.md](61-shared-student-offline-2026-11-10.md) 取代。**
> 旧“15 KB per-metric / 15 KB generic 主模型”方案作废；以 61 的算法层 + 单一 shared student 为准。

# HyperVisor 多指标训练（不只血压）

前一版训练包只给出血压力样本；这版把训练范围扩到现有模块的数值 metric。

**注意：下面这些 metric 是示例集，不是 HyperVisor 的支持上限。** 泛化设计见 [58-generic-hypervisor-2026-11-09.md](58-generic-hypervisor-2026-11-09.md)。

## 1. 覆盖的 metric

| kind | metric 示例 | module |
|---|---|---|
| health | `measurement.blood_pressure.systolic/diastolic/pulse` | 83 |
| environment | `sample.environment.temperature_c` | 80 |
| environment | `sample.environment.humidity_rh` | 80 |
| environment | `sample.environment.pressure_hpa` | 80 |
| environment | `sample.environment.light_lux` | 80 |
| environment | `sample.environment.battery_v` | 80 |
| environment | `sample.environment.battery_pct` | 80 |
| security | `sample.environment.trigger_count` | 82 |
| generic | `event.demo.value` | 80 |

数据契约在 `training/metric-catalog.json`；样本在 `training/test-data/sample-features.jsonl`；合成样本标签阈值在 `training/rule-labels.json`。

## 2. 训练方式

- 仍是 21 维通用特征（5m/1h/24h × n/mean/slope/z/min/max/last）。
- 每个 metric 单独一个 3 类风险模型，推荐 Pi 部署；不共享大模型。
- `tools/train_advice_models.py` 从混合 JSONL 中自动分组，逐个调用单 metric 训练脚本。
- 输出：

```text
release/models/
  measurement_blood_pressure_systolic/model.onnx + model.json
  sample_environment_temperature_c/model.onnx + model.json
  ...
```

- `IAdviceModel` 的 `MetricPrediction` 已带 `moduleId`，后续 ONNX backend 按 metric 选择模型。

## 3. 标签边界

- 标签是 demo 规则阈值 + 小样本人审，不是医疗/安防认证。
- 环境/电池/围界阈值只是演示，不能直接当生产告警阈值。
- `event.demo.value` 没有明确语义，只用于跑通通用分类管线，默认 label=info。

## 4. 运行时现状

- `hypervisord` 的默认规则仍主要覆盖血压；这不等于模型只能学血压。
- 模型训练/接入已按多 metric 准备；要把非血压建议真正显示在 QML，需要把对应规则或 ONNX backend 接进 `RuleEngine/AdviceModel` 主路径。
- ONNX Runtime 仍未接入；训练包是模板/数据/接口，不是已训练多模型。

## 5. 训练命令

```sh
python3 tools/train_advice_models.py \
  --data training/test-data/sample-features.jsonl \
  --out release/models
```

单 metric：

```sh
python3 tools/train_advice_model.py \
  --data training/test-data/sample-features.jsonl \
  --metric sample.environment.temperature_c \
  --out release/models/temperature
```

## 6. 未做

- 没有真实环境/围界/电池数据。
- 没有多任务共享模型；目前是 per-metric 模型。
- 没有将非血压规则加入默认 `hypervisor-rules.default.json`。
- 没有 ONNX backend 的模型路由/校验/回退实现。
