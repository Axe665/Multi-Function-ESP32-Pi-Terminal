# 模型产物与数据集（model-v1）

本目录**只放元数据、评估报告和清单**；模型权重与训练数据集不入 git。

## 为什么不入库

| 文件 | 大小 | 位置 |
|---|---|---|
| `shared_student.onnx` | 33.95 MB | GitHub Release `model-v1` |
| `training-data.jsonl.gz` | 4.9 MB | GitHub Release `model-v1` |
| `shared_student.json` | 3.4 KB | 本目录（入库） |
| `reports/*` | <1 KB | 本目录（入库） |

仓库纪律：`.github/workflows/large-files.yml` 拦截 PR 中新增的 >20 MB 文件；模型权重与数据集都超过该阈值。SDK 交叉包已采用同一模式（`tools/fetch_artifacts.sh` + `tools/artifacts.manifest`），模型沿用。

## 获取

```sh
./tools/fetch_models.sh          # 按 models/manifest.json 下载并校验 SHA256 + 大小
```

- 只下载缺失或校验不符的文件；先写 `.partdl`，校验通过才改名。
- `models/manifest.json` 的 `required=false` 文件（训练数据集）下载失败不阻塞。
- 可覆盖：`ORPI_MODELS_TAG`、`ORPI_MODELS_REPO`。

## 模型卡

| 项 | 值 |
|---|---|
| 名称/版本 | `shared_student` / 0.1.0（schema `orpi.hv.shared-student.v1`） |
| 结构 | 21 → 4096 → 2048 → 3（8.49M 参数），opset 17 |
| 输入 | `features [N,21]` float32，`dimensionless_v1` 无量纲变换 |
| 输出 | `risk_logits [N,3]` → info / watch / alert |
| 体积 | 33.95 MB（目标 25–40 MB，Pi 3B 硬上限 50 MB） |
| 训练 | 30 个跨领域合成 metric × 1,200 = 36,000 行，CPU 18 epochs |
| 留出 | 6 个 metric（security/transport），n=7,200，**accuracy 0.9836** |
| 召回 | info 0.9829 / watch 0.9825 / alert 0.9909 |
| 安全声明 | 合成数据 + 统计标签，**不是生产/医学/安防模型** |

## 特征变换

`dimensionless_v1`（每个窗口 7 个量，共 3×7=21）：

```text
n_log       = log1p(max(0,n)) / 6
z           = clamp(z, -3, 3) / 3
rel_slope   = clamp(slope * 3600 / scale, -5, 5)
rel_range   = clamp((max - min) / scale, 0, 10)
last_ratio  = clamp(last / scale, -10, 10)
span_ratio  = clamp((max - min) / (|mean| + sqrt(scale)), 0, 10)
n_frac      = clamp(n / 300, 0, 1)
scale       = |mean| + 1e-6
```

窗口顺序 `5m, 1h, 24h`；随后按 `shared_student.json` 的 `normalization.mean/std` 标准化。
**实现以 `tools/train_shared_student.py::generic_features()` 为准**，C++ 侧必须逐字节复刻
（见 `docs/devdocs/61-shared-student-offline-2026-11-10.md` §7.2）。

## 与运行时的关系

- 训练域 metric 用 `telemetry.<domain>.<subject>.<field>`；运行时键是 `<record>.<字段路径>`，
  两者由 `training/metric-map.json` 桥接（§7.1）。
- `hypervisord` **已经加载影子学生模型**：`HypervisorEngine.cpp:519` 从
  `<models>/shared_student/shared_student_int8.orpi` 载入，`:525` 再尝试 `head_generic.orpi`
  做 per-metric head；模型参与判定后 `ruleId` 记为 `model.shared_student`，
  `health` 里能读到 `shared_student_ready`。**加载失败按规则降级**，不影响 daemon 启动。
- 仍未接入的是 **`trend-mlp.onnx`**（产物未交付，见 `docs/devdocs/117`），以及**文案生成**
  （走 `advice-270m` GGUF，与本目录的判定模型是两条链路）。
- `shared_student.onnx`（33.95 MB）不入库，走 GitHub Release `model-v1`；
  入库的是 INT8 导出 `shared_student_int8.orpi`（19 MB）与 `head_generic.orpi`。

## trend-mlp（v2.3 §4.3，待训练）

v2.3 把判断侧从「21 维 INT8 自研格式」改成 `trend-mlp.onnx`（24 窗口 → 未来 6 h 趋势分，
<2 MB，<50 ms，子进程常驻 ≤60 MB）。**模型文件还没有**，训练规格（输入/输出/标签/数据/
预算/导出/端上验收）写在
[`../docs/devdocs/117-trend-mlp-training-2026-11-11.md`](../docs/devdocs/117-trend-mlp-training-2026-11-11.md)。

产物到位后按同一套流程走：`models/trend-mlp/{trend-mlp.onnx,trend-mlp.json}` +
`manifest.json` + `reports/`，不进 git。

## 发布模型新版本

1. 训练并写出 `shared_student.onnx` + `shared_student.json`（脚本已校验体积在 25–40 MB）；
2. 更新本目录的 `shared_student.json` 与 `reports/`；
3. 更新 `models/manifest.json` 的 `files[].sha256/size` 与 `model` 段；
4. 传到新的 GitHub Release tag（如 `model-v2`），同步改 `release_tag`；
5. 不在 PR 里直接提交 `.onnx` 或 `.jsonl.gz`。
