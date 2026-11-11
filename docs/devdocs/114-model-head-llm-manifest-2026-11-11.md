# 模型层第三阶段：per-metric head、LLM 兜底、模型清单（2026-11-11）

> 基准：`端边云技术方案-v2.2.docx` §4.3；模型仓 `docs/60`/`docs/61`。
> 前置：`112`（推理层）、`113`（算法特征 + HV 接入）。

## 1. per-metric head（共享 encoder + 小头）

- `SharedStudentModel::predictHidden()` 返回最后一层之前的 3072 维隐层；
  `predictHead()` 只用最后一层算 logits；`predict()` = 两者组合。
- `SharedStudentModel::loadHead(path)` 加载单层 `.orpi`（3×3072）替换最后一层，
  encoder 不动；`SharedStudentAdvisor::loadHead` 转发。
- `tools/model/export_shared_student.py` 额外导出 `head_generic.orpi`（9 KB），
  用来验证"encoder + head"接口：单测要求换 head 后输出与全模型**逐值相同**。
- `configureIdentity` 若模型目录存在 `head_generic.orpi` 就自动加载。
- 真正的 per-metric head 需要按 metric 训练（`docs/60` 建议 3–5k 参数/头），
  本轮先把加载/推理/回退接口打通，训练脚本与数据留在模型仓。

## 2. 0.5B LLM 兜底

- `LlmFallback`：调用部署方提供的 `llama-cli`，模型路径由 `ORPI_HV_LLM_MODEL` 指定；
  模型文件或 `llama-cli` 任一缺失 → `available()=false`，整层禁用。
- `HypervisorEngine::modelAdvice`：模型 `confidence < 0.6` 且 LLM 可用时，生成一句
  保守建议（`risk=info`、`confidence=0.4`、`ruleId=llm.offline`），仍过 `redactText`
  并限制 200 字；不覆盖规则的安全语义。
- 端侧不链接 llama.cpp，避免 0.5B 运行时把 Pi 3B 内存吃满；CLI 路径由部署方决定。

## 3. 模型 SHA256 清单

- `pi_terminal/models/shared_student/SHA256SUMS`：模型 + head + reference 三个文件。
- `tools/artifacts.manifest` 追加模型路径条目（文件仍随仓库，19 MB < CI 20 MB 阈值）。
- `tools/fetch_artifacts.sh` 增加模型校验：文件存在就比对 SHA256，缺失/不匹配 `[FAIL]`；
  换成 Release 分发后由原有下载循环处理。

## 4. 验证

| 项 | 结果 |
|---|---|
| `shared_student_model_test` | 6/6：含 `genericHeadMatchesFullModel`（换 head 后逐值相同） |
| `hypervisor_test` | 54/54 |
| 部署 | `head_generic.orpi` 已安装；daemon `model layer ready` |
| 清单 | `SHA256SUMS` 三行；`fetch_artifacts.sh` 对模型做 SHA256 校验 |

## 5. 未完成

- per-metric head 的**训练产物**：需要 torch + 按 metric 数据，模型仓脚本待跑；
- LLM 兜底的**真实模型**：需要 0.5B GGUF + `llama-cli`，本轮只做接口与禁用逻辑；
- LLM 输出白名单（当前只有 `redactText` + 200 字上限）。
