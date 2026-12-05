# 模型层第一阶段：shared student 端侧推理（2026-11-11）

> 基准：`端边云技术方案-v2.2.docx` §4.3；模型仓 `docs/60`/`docs/61`。
> 模型来源：用户提供的 `模型.tar.gz`（`shared_student_int8.onnx`，训练日期 2026-11-10）。

## 1. 做了什么

| 项 | 内容 |
|---|---|
| 模型 | `shared_student`：21 → 6144 → 3072 → 3（info/watch/alert），INT8 19.0 MB，FP32 76.1 MB |
| 输入 | 21 维 `dimensionless_v1` 窗口特征（5m/1h/24h × 7 项），顺序见 `shared_student.json` |
| 导出 | `tools/model/export_shared_student.py`：从 ONNX 提取 `MatMulInteger` 权重/scale/zero_point/bias，写成 `.orpi`（magic `ORPIMLP1`） |
| C++ 推理 | `src/hypervisor/SharedStudentModel.{h,cpp}`：纯 CPU int8 `MatMulInteger`，逐层 `DynamicQuantizeLinear` 复现 |
| 单测 | `tests/shared_student_model_test.cpp`：与 ONNX Runtime 参考 logits 对比，argmax 必须一致 |
| 部署 | `/usr/share/orange-pi-terminal/models/shared_student/{shared_student_int8.orpi,reference.json}` |

## 2. 为什么不用 onnxruntime

- Pi 3B 只有 1 GB RAM，onnxruntime 的运行时体积和 RSS 都超出端侧预算；
- 模型是纯 MLP，算子只有 `Gemm/Relu`（INT8 图里是 `DynamicQuantizeLinear/MatMulInteger`），
  手写 int8 推理即可，字节级可控；
- 端侧只部署 INT8 19 MB，满足 `hard_cap_mb=50`。

## 3. 验证

| 项 | 结果 |
|---|---|
| `shared_student_model_test` | 4/4：加载、21/3 维度、logits 与 ONNX Runtime 逐值差 < 0.05、argmax 一致 |
| 推理耗时 | 20 ms 量级（含加载 19 MB 的一次性读取） |
| 部署 | `deploy_pi.sh` 安装 19 MB 模型 + `reference.json` |

## 4. 下一步（模型层第二阶段）

1. **AlgorithmLayer**：从 `FeatureStore` 的 5m/1h/24h 窗口算 21 维 `dimensionless_v1`
   （n_log/z/rel_slope/rel_range/last_ratio/span_ratio/n_frac），并用 `shared_student.json`
   的 mean/std 归一化；
2. **AdviceComposer**：`RuleEngine` 候选 + 模型 risk/confidence 合并，规则负责方向/安全语义，
   模型只补趋势/统计异常（`origin=rule|model`）；
3. `HypervisorEngine` 在 `advice.req` 里接入模型路径，低置信度回退规则/`NO_ADVICE`；
4. 模型 SHA256 清单 + `models/` 目录约定写进文档。

## 5. 说明

- 数据/标签是合成 z-score 统计标签（模型仓 README 已声明），不能当医学/安防产品模型；
- 模型文件 19 MB 仍随仓库提交（< 20 MB CI 阈值）；若后续换更大模型，改走
  `tools/artifacts.manifest` + `fetch_artifacts.sh`。
