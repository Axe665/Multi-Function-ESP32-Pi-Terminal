# 模型层第二阶段：算法特征 + HV 接入（2026-11-11）

> 基准：`端边云技术方案-v2.2.docx` §4.3；模型仓 `docs/60`/`docs/61`。
> 第一阶段见 `112-model-shared-student-2026-11-11.md`。

## 1. 做了什么

| 项 | 内容 |
|---|---|
| Algorithm Layer | `SharedStudentAdvisor::dimensionless`：把 `FeatureStore` 的 5m/1h/24h `WindowFeature` 按训练脚本 `generic_features` 逐行变换成 21 维 `dimensionless_v1` |
| 归一化 | 用 `shared_student.json` 的 `normalization.mean/std`（导出到 `reference.json`），与训练一致 |
| 模型推理 | `SharedStudentAdvisor::evaluate` → INT8 shared student → softmax → `risk`/`confidence` |
| HV 接入 | `HypervisorEngine::modelAdvice`：每个模块最多一条模型建议；`info`/置信度 <0.6 不产出；`advice.req` 与 `record` 两条路径都合并规则 + 模型 |
| origin | `advice.v1` 的 `origin` 按结果区分 `rule`/`model`（混合时以规则为准）；`analytics.advice` 的 source 同样区分 |
| 加载 | `configureIdentity` 从 `/usr/share/orange-pi-terminal/models/shared_student/` 加载；可用 `ORPI_HV_MODELS_DIR` 覆盖；失败只告警、规则路径不受影响 |

## 2. 特征公式（与训练脚本一致）

每个窗口 `n, mean, slope, z, lo, hi, last`：

```
scale      = |mean| + 1e-6
n_log      = log1p(max(0,n)) / 6
z_norm     = clamp(z, -3, 3) / 3
rel_slope  = clamp(slope*3600/scale, -5, 5)
rel_range  = clamp((hi-lo)/scale, 0, 10)
last_ratio = clamp(last/scale, -10, 10)
span_ratio = clamp((hi-lo)/(|mean|+sqrt(scale)), 0, 10)
n_frac     = clamp(n/300, 0, 1)
```

## 3. 验证

| 项 | 结果 |
|---|---|
| `shared_student_model_test` | 5/5：模型加载、onnxruntime 参考 logits 对比、**raw→dimensionless→归一化→推理** 与参考一致（argmax=watch，confidence>0.9） |
| `hypervisor_test` | 54/54（规则路径未受影响） |
| daemon | 日志 `hypervisor: model layer ready (/usr/share/orange-pi-terminal/models/shared_student)` |
| 部署 | 模型 + `reference.json` 安装到 `/usr/share/orange-pi-terminal/models/shared_student/` |

## 4. 设计取舍

- **模型不生成文本**：只输出 `risk`/`confidence`，文案由宿主按 risk 生成，避免不可信自由文本；
- **模型不覆盖规则**：方向/安全语义以 `RuleEngine` 为准，模型只补趋势/统计异常；
- **低置信度回退**：`confidence < 0.6` 或 `info` 不产出建议，`advice.req` 仍返回 `NO_ADVICE`；
- **模型可选**：加载失败只 `qWarning`，规则路径继续工作。

## 5. 仍未做

- 模型仓的 `per-metric head`（docs 60 建议的共享 encoder + 小头）；
- 0.5B LLM 兜底（方案 §4.3 的"低置信度本地 LLM"，属后续阶段）；
- 模型 SHA256 清单进 `tools/artifacts.manifest`（当前 19 MB 随仓库提交，低于 CI 20 MB 阈值）。

> 其中「per-metric head」与「0.5B LLM 兜底」已被 114-model-head-llm-manifest-2026-11-11.md 取代（head 加载/推理/回退接口与 `LlmFallback` 均已落地，模型 SHA256 清单同轮补齐）；head 训练产物与 LLM 真实模型仍未交付（2026-12-06 复核）。
