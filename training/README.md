# HyperVisor 多指标训练数据

这里不是只有血压：覆盖健康、环境、盆栽、围界、通用事件等**示例**数值 metric。

**这些不是支持上限。** HyperVisor 核心接受任意 `<record>.<字段>` metric；`metric-profile.schema.json` 是可选描述，缺 profile 不拒收。

- `metric-catalog.json`：**示例** metric、module_id、unit、kind、21 维特征顺序（不是白名单）；
- `metric-profile.schema.json`：可选 metric profile；
- `rule-labels.json`：demo 标签阈值（不是医疗/安防认证）；
- `test-data/sample-features.jsonl`：11 个 metric 的合成样本，每行 21 维；
- `tools/train_advice_models.py`：按 metric 循环训练，输出每个 metric 一个模型目录；
- `tools/train_advice_model.py`：单 metric 训练实现。

示例：

```sh
python3 tools/train_advice_models.py   --data training/test-data/sample-features.jsonl   --out release/models
```

当前 `hypervisord` 的默认规则仍以血压示例为主；模型训练/接入范围已经覆盖更多 metric。
