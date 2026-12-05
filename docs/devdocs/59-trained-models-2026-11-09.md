> **已被 [61-shared-student-offline-2026-11-10.md](61-shared-student-offline-2026-11-10.md) 取代。**
> 旧“15 KB per-metric / 15 KB generic 主模型”方案作废；以 61 的算法层 + 单一 shared student 为准。

# HyperVisor 训练结果（2026-11-09）

## 结论

- 已用 **CPU** 训练 10 个 metric 的 3 类风险模型（info/watch/alert）。
- 每个模型约 15 KB，输入 21 维 float32，输出 3 logits。
- 训练数据为 **合成数据**：10 metric × 2,000 行 = 20,000 行；不是医疗/安防产品模型。
- 本机 Radeon 780M 没有可用的 ROCm；PyTorch ROCm 6.2 wheel（3.97 GB）通过代理下载到约
  1.4 GB 后停滞，未完成安装，未做 GPU 实测。
- 选 CPU 的依据：小 MLP 的 GPU 初始化/传输开销大于计算；Pi 3B 推理目标也是 CPU；
  ROCm iGPU 支持不确定。不能把此结论外推为“780M 绝对比 CPU 慢”。

## 通用冷启动模型（generic 主模型）

除 10 个 per-metric 模型外，新增 `models/generic_risk/`。它是**默认 fallback**，不是已接线的运行时主路径：

- 输入 21 维**无量纲**特征（`dimensionless_v1`），不使用 metric 名/单位/module；
- 标签是通用 z-score 统计风险，不是主题阈值；
- 训练时留出 `light_lux`、`trigger_count` 两个 metric，holdout 准确率 **0.9707**；
- 新 metric 没有专用模型时可先走这个模型；有 profile/标签后再训练专用模型。
- `feature_transform` 在 `generic_risk.json`，C++ backend 必须按同一顺序转换。
- 当前 `hypervisord` 仍未加载 ONNX；generic 模型没有生效。

### per-metric 模型怎么用

- 只有 `models/index.json` 的 `overrides` 精确命中完整 metric 时才用专用模型；
- 专用模型按自己的 `model.json` mean/std 归一化 21 维原始特征；
- 未命中/加载失败/特征不符/低置信度 → generic；
- generic 也失败 → RuleEngine/NO_ADVICE；
- 默认部署只带 generic + 规则；per-metric 目录是可选资产，不启动时全量加载。
- 当前没有 `OnnxAdviceModel`/registry，所以这 10 个专用模型**尚未被运行时使用**。

## 指标与准确率

见 `reports/eval-cpu.md` 与 `reports/eval-cpu.json`：

- 血压三项：0.953–0.970
- 环境温度/湿度/气压/电池：0.973–0.987
- 围界触发计数：1.000
- 光照：0.733（弱，需要更多数据/特征）

## 打包

桌面：

```text
/home/yuanzingo/桌面/orpi-hypervisor-models-2026-11-09/
/home/yuanzingo/桌面/orpi-hypervisor-models-2026-11-09.tar.gz
```

内容：10 个 `model.onnx` + `model.json`、训练数据（gzip）、评估报告、CPU 训练日志、
CPU/ROCm 选择说明、训练脚本、多指标 catalog、C++ 接口。

## 未做

- 未接 ONNX Runtime；`IAdviceModel` 仍是接口，`hypervisord` 仍走规则。
- 未用真实数据训练；合成标签阈值只是 demo。
- 未做 Pi 3B 的推理延迟/RSS。
- 未完成 ROCm 安装和 GPU 训练对比。
