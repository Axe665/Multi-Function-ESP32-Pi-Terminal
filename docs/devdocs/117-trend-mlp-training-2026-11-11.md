# trend-mlp ONNX 产物要求（判断侧，v2.3 §4.3）

> **状态**：待训练产物。本文是拿到有独立显卡的台式机上训练时照着做的执行规格。
> 产物落地后按第 12 节装机、第 11 节验收。
>
> **依据**：`端边云技术方案-v2.3(1).docx`（sha256 `9e95f6be…`，下称 v2.3-1）§4.3 模型层第 2 条、
> §11.2 性能预算、§10 技术栈「端 · 模型运行时」。
> 附录 G 是**端侧文案模型（Gemma 3 270M）的要求**，不适用于 trend-mlp；本文只在
> 「与文案模型的分工」处引用它。
>
> **v2.3-1 的模型相关变化（相对 v2.3）**：端侧模型要求（§4.3、附录 G、§11.2 的
> `<2 MB / <50 ms / ≤60 MB / ≤15 s`）**逐字未变**；变的是云侧——默认云端模型从
> Qwen2.5-7B q4 改为 **Qwen3.5-9B q4**（可选 OpenAI 兼容 API 默认 `qwen3.5`，默认关），
> 推理卡从 P104-100 **改为卡待定（CUDA 或 ROCm）**。本文第 8 节训练环境与第 6.4 节
> 教师口径已按此更新。
>
> **当前实现差距**：判断仍走 `SharedStudentAdvisor`（21 维 `dimensionless_v1` + 自研 INT8
> `.orpi`），技术路线是「自研量化格式」而不是 v2.3 要求的 ONNX；`health.trend_model`
> 固定返回 `{"available": false, "note": "trend-mlp.onnx not installed"}`。
> 功能位（risk/confidence）是通的，缺的是产物和 ONNX 运行时。

## 0. 一句话

训一个 **≤ 150k 参数** 的多任务小模型，导出 **`trend-mlp.onnx`**（≤ 2 MB，p95 < 50 ms，
常驻 ≤ 60 MB）：输入最近 **6 h 的 24 个 15 min 窗口**特征，输出「未来 6 h 风险分级 +
趋势强度」；端上只把它当**判断侧增强**，缺文件、崩溃、超时一律回规则路径。

## 1. 必须交付的产物

| 文件 | 内容 | 硬性要求 |
|---|---|---|
| `trend-mlp.onnx` | 推理图 | opset 17，≤ 2 MB，输入输出名与形状见 §3/§4 |
| `trend-mlp.json` | 元数据 | schema `orpi.hv.trend-mlp.v1`；含特征版本、窗口定义、归一化参数、风险阈值、训练统计、SHA256 |
| `trend-mlp-eval.json` | 留出集评估 | 混淆矩阵 + 三档召回 + trend MAE/Spearman；数据见 §10.1 |
| `trend-mlp-calib.jsonl` | 定标样本 | **200 条**固定输入的 ONNX Runtime 参考输出，供 C++ 单测逐值对比 |
| `SHA256SUMS` | 校验清单 | 上面四个文件各一行，`sha256sum` 输出原样 |

`trend-mlp.json` 最小字段：

```json
{
  "schema": "orpi.hv.trend-mlp.v1",
  "name": "trend-mlp",
  "version": "0.1.0",
  "opset": 17,
  "feature_version": "trend24_v1",
  "window": {"count": 24, "window_ms": 900000, "stride_ms": 900000, "order": "oldest_first"},
  "inputs": [
    {"name": "x_stat", "shape": ["batch", 24, 7], "dtype": "float32"},
    {"name": "x_mask", "shape": ["batch", 24], "dtype": "float32"}
  ],
  "outputs": [
    {"name": "risk_logits", "shape": ["batch", 3], "dtype": "float32"},
    {"name": "trend_score", "shape": ["batch", 1], "dtype": "float32"}
  ],
  "classes": ["info", "watch", "alert"],
  "normalization": {
    "baked_in": true,
    "mean": [0.412, -0.031, 0.208, 1.734, 0.052, 0.881, 0.227],
    "std":  [0.198, 0.442, 0.913, 1.205, 0.611, 1.402, 0.104]
  },
  "risk_thresholds": {"alert": 3.0, "watch": 1.5},
  "activation": {"trend_score": "sigmoid"},
  "training": {"params": 0, "epochs": 0, "seed": 0, "samples": 0},
  "sha256": "trend-mlp.onnx 的 sha256"
}
```

## 2. 运行时契约（训练前先对齐，否则产物接不上）

| 项 | 约定 |
|---|---|
| 装机路径 | `/usr/share/orange-pi-terminal/models/trend-mlp/{trend-mlp.onnx,trend-mlp.json}` |
| 覆盖变量 | `ORPI_HV_TREND_MODEL_DIR`（联调用，指向同结构的目录） |
| 进程模型 | 方案 §4.1 的 `mt-hypervisor-model`：**按需拉起的子进程（Python 3.12）**，daemon 与它用行分隔 JSON 走 stdin/stdout，**不做进程内推理** |
| 生命周期 | 首次需要判断时拉起；**空闲 60 s 退出**（§4.1）；下次需要再拉起 |
| 协议 | `{"op":"trend","model":"trend-mlp","x_stat":[[...]],"x_mask":[...]}` → `{"ok":true,"risk":"watch","confidence":0.72,"trend_score":0.41}` |
| 超时 | 单次 ≤ 500 ms（p95 目标是 50 ms，留 10× 余量）；超时或崩溃 → 规则路径，且本会话最多拉起重试 3 次 |
| 内存口径 | 子进程 RSS ≤ 60 MB（§11.2「ONNX ≤60 MB」），与 daemon 的 120 MB 分开计 |
| 降级 | 模型缺失 / 加载失败 / 输出形状不符 / 数值非有限 → `health.trend_model.available=false`，建议照出 |

**为什么坚持子进程**：onnxruntime 的会话初始化与线程池会把 daemon 的常驻内存推高到
不可控范围，且 OOM/崩溃会带走整个过滤层；方案 §4.3 明确把 ONNX 放在
`mt-hypervisor-model` 里，崩溃只降级。

> 运行时侧（onnxruntime 链接、子进程、协议、健康上报）目前还没写；本文只交付模型产物。
> 产物按本文形状交付后，运行时按上表实现即可，不需要再改模型。

> **60 MB 的风险提示**：方案 §4.1 把 `mt-hypervisor-model` 定为 Python 3.12 子进程，
> 而解释器 + numpy + onnxruntime 的空载 RSS 经验值在 60–100 MB 量级，已经贴着或超出
> §11.2 给 ONNX 的 60 MB。也就是说：**产物只有几十 KB，超预算的是运行时不是模型。**
> 训练机上 `import onnxruntime` 之后 `ps -o rss= -p $$` 顺手量一下，把这个数带回来；
> 端上若超标，两条路：① 写一个**独立的 C++ 子进程**（不是塞进 daemon）链接 onnxruntime，
> 保住 §4.3「崩溃只降级」的隔离，RSS 约 15–25 MB，代价是与 §4.1 写的「Python 3.12」不符；
> ② 保留 Python 子进程，把这条预算按进程重议。**这不该由训练侧解决**，但训练前要知道
> 验收时这条大概率会红。

## 3. 输入契约

### 3.1 时间轴

- **24 个窗口**，每个 **15 min**，`stride = 15 min`，**从旧到新**排列（index 0 = 最早的窗口，
  index 23 = 最近一个已结束的窗口）。
- 覆盖最近 **6 h**；预测目标是**其后 6 h**（§4.3「24 窗口 → 未来 6 h 趋势分」）。
- 窗口边界按 UTC 15 min 整除对齐（`window_start_ms % 900000 == 0`），不跟随用户时区。

**与 §4.2 的 5 min 聚合怎么衔接**：§4.2 的窗口聚合默认 5 min，保持不变；
运行时把连续的 **3 个 5 min 桶合并成 1 个 15 min 窗口**——`n` 求和、`mean/min/max`
按样本量加权合并、`std` 由合并后的二阶矩重算、`slope` 在合并后的样本上重拟合、`z`
用合并窗口对近 7 天同时段基线**重算**（不是把三个 z 取平均）。训练数据必须按同一
合并口径生成，否则训练/推理特征分布不一致。

### 3.2 每窗口 7 维（`trend24_v1`）

与现有 `dimensionless_v1` 的**逐窗变换完全相同**，只是把窗口从 `5m/1h/24h` 换成
24 个 15 min。实现见 `pi_terminal/src/hypervisor/SharedStudentAdvisor.cpp::appendDimensionless`，
训练脚本必须逐行复刻：

| 维 | 名称 | 公式 | 范围 |
|---|---|---|---|
| 0 | `n_log` | `log1p(max(0,n)) / 6` | `[0, ~1.2]` |
| 1 | `z_norm` | `clamp(z, -3, 3) / 3` | `[-1, 1]` |
| 2 | `rel_slope` | `clamp(slope * 3600 / scale, -5, 5)` | `[-5, 5]` |
| 3 | `rel_range` | `clamp((max - min) / scale, 0, 10)` | `[0, 10]` |
| 4 | `last_ratio` | `clamp(last / scale, -10, 10)` | `[-10, 10]` |
| 5 | `span_ratio` | `clamp((max - min) / (abs(mean) + sqrt(scale)), 0, 10)` | `[0, 10]` |
| 6 | `n_frac` | `clamp(n / 300, 0, 1)` | `[0, 1]` |

其中 `scale = abs(mean) + 1e-6`。`slope` 单位是「每秒」，所以乘 3600 转成每小时。

### 3.3 缺失窗口与 `x_mask`

`x_mask[b, i] = 1` 表示第 i 个窗口有样本（`n > 0`），`0` 表示没有。
**没有样本的窗口 `x_stat[b, i, :]` 必须全 0**（不要填 NaN、不要前向填充）。
冷启动（用户刚建库）时窗口大量为 0 是正常输入，模型必须能只靠少量有效窗口出结果。

### 3.4 归一化：烘进图里

`dimensionless_v1` 的 21 维是「先无量纲、再按训练集 mean/std 标准化」。这里同理：

1. 训练时统计每维（共 7 维，24 个窗口共用同一组）在**有效窗口**上的 mean/std；
2. **把标准化作为 `Mul`/`Add` 常量烘进 ONNX 图**，运行时只喂 §3.2 的原始无量纲值；
3. `trend-mlp.json` 里仍要记录 mean/std（审计与复算用），但运行时不读它做变换。

烘进去的理由：少一处「C++ 与 JSON 各算一遍」的漂移点。掩码位置上的 0 经过标准化会变成
`(0-mean)/std`，不影响结果，因为池化前会被 mask 掉（§7.2）。

### 3.5 禁止事项

- 不要引入 metric 名、module_id、单位、label 作为输入特征——模型必须指标无关
  （同一原则见附录 G「通用性」：不按具体指标写死）。
- 不要用原始值序列；只允许窗口统计量（§4.2 第 6 条「不含任何原始值序列」）。
- 不要对 `x_stat` 之外的维度做归一化。

## 4. 输出契约

| 输出 | 形状 | 语义 |
|---|---|---|
| `risk_logits` | `[batch, 3]` | 顺序固定 `info / watch / alert`，**未过 softmax 的 logits** |
| `trend_score` | `[batch, 1]` | 未来 6 h 趋势强度，`sigmoid` 激活后 `[0,1]`：0 = 平稳，1 = 强趋势 |

运行时映射（与现有 `SharedStudentAdvisor` 保持同一套消费逻辑）：

- `risk = argmax(softmax(risk_logits))`，`confidence = max(softmax(...))`；
- `confidence < 0.6` 不采用（沿用 `modelAdvice` 现有阈值）；
- `risk == info` 不单独出卡（沿用现有逻辑）；
- `trend_score` 只做两件事：写进 `health.trend_model` 便于验收；以及作为 `AdviceItem`
  的附加字段（可选），**不参与风险分级**。

### 4.1 为什么 `trend_score` 不带方向

特征经过无量纲变换后**不含「高是坏还是低是坏」**的信息：血压升高是坏、血氧升高是好，
模型看不到指标名，学不出符号。方向由规则层给——`config/hypervisor-rules.default.json`
的 `range` / `gte` / `threshold_high` 已经编码了「哪个方向算异常」。
所以本文把「趋势分」定义为**强度**（`[0,1]`），而不是带符号的偏移。

如果以后确实要方向，加一个独立输出 `direction [N,2]`（`deteriorating / improving`），
标签由规则表推出来再喂给模型——**这是新增工作，不在本文范围内**（见 §14）。

## 5. 标签定义

对每个样本时刻 `t`（15 min 网格上，`t` 是**输入窗口的右边界**）：

1. **基线**：同 subject 近 7 天、同一「时刻位置」的均值与标准差
   （`baseline_mean`、`baseline_std`），**只能用 `t` 之前的数据**。
   基线样本 < 3 时视为基线缺失，该样本不进训练集（不要用 0 冒充）。
2. **未来窗口**：`(t, t + 6h]` 内所有样本的均值 `future_mean`。
   未来窗口内样本数 < 3 的样本丢弃。
3. `trend_z = (future_mean - baseline_mean) / max(baseline_std, 1e-6)`
4. **趋势强度**（回归标签）：`trend_score = clamp(abs(trend_z) / 3, 0, 1)`
5. **风险分级**（分类标签）：

| 标签 | 条件 | 含义 |
|---|---|---|
| `info` | `abs(trend_z) < 1.5` | 未来 6 h 仍在基线附近 |
| `watch` | `1.5 ≤ abs(trend_z) < 3.0` | 明显偏离 |
| `alert` | `abs(trend_z) ≥ 3.0` | 强偏离 |

阈值 `1.5 / 3.0` 与回归标签的分母 `3.0` 必须写进 `trend-mlp.json` 的
`risk_thresholds`（方案没有冻结阈值，附录 G 开头也写明「只写要求，不冻结验收阈值」；这里给的是
可直接训练的基线值，端上实测后允许只改 JSON 不改模型）。

## 6. 训练数据要求

没有现成数据集：`training/test-data/sample-features.jsonl` 是**3 窗口的行式特征**，
不是时间序列，不能直接用来训 trend-mlp。需要先按下面口径生成序列。

### 6.1 序列生成器（在台式机上跑）

每条序列 = 一个「metric × subject」的 15 min 栅格时间序列，长度 ≥ 30 天（≥ 2880 点）。
生成器必须是**确定性**的（固定 seed），并把 seed 写进 `trend-mlp.json`。

叠加成分（缺一不可，否则留出集会虚高）：

| 成分 | 说明 |
|---|---|
| 水平 | 该 metric 的典型量级 `μ`，按 metric 随机取（跨 2 个数量级） |
| 日周期 | 1–2 个正弦分量，幅度 `0.05–0.3 μ`，相位随机 |
| 周周期 | 幅度 `0.03–0.1 μ`，可选 |
| 随机游走 | 步长 `0.01–0.05 μ`，让基线缓慢漂移 |
| 事件冲击 | 每条序列 2–10 次，幅度 `1–5 σ`，持续 2–12 个窗口，形状分阶跃/斜坡/衰减 |
| 噪声 | 高斯 `σ` 取 `μ` 的 1%–5%，再叠少量离群点（0.5% 的 `±(6–15)σ`） |
| 缺失段 | 5%–15% 的窗口整段缺样本（模拟用户不测），另有 10% 的窗口只有 1–2 个样本 |

### 6.2 规模与覆盖

- **≥ 60 个不同 metric** × 每个 3–5 条序列 × 30 天 ⇒ **≥ 20 万样本**；
- 量级覆盖 `10⁻²–10³`，噪声比覆盖 1%–20%；
- 缺失率覆盖 0%–40%（含冷启动序列：前 24 个窗口几乎全空）；
- **按 metric 划分训练/留出**：留出 **20% 的 metric 完全不参与训练**（对应方案
  「5–8 类并保留 20% 未见模块」），不允许按时间随机切分。

### 6.3 类别平衡

合成数据里 `alert` 天然稀少。训练集统计后按 `weight = clamp(N / (3 * N_c), 1, 20)` 加权，
并把实际分布写进 `trend-mlp-eval.json`。**不允许靠过采样把 `alert` 堆到 33%**——
合成分布的偏斜是真实情况的一部分。

### 6.4 教师与云端模型（v2.3-1 口径）

**trend-mlp 不需要教师模型**：标签由 6.1 的合成序列 + 第 5 节的规则算出来（确定性），
所以训练完全离线，不依赖云。

如果以后在这台机器上顺带训**文案模型**（附录 G 的 Gemma 3 270M），教师按 v2.3-1 是：

| 项 | v2.3-1 口径 |
|---|---|
| 默认 | 云端 Ollama + **Qwen3.5-9B q4**（GPU offload，关 thinking，4K 上下文，并发 1，p95 ≤30 s/份） |
| 可选 | OpenAI 兼容 API，默认模型 `qwen3.5`，可配；**默认关** |
| 边界 | L1 永不走公有 API；只把脱敏特征 + 规则候选发给教师 |

与本文的关系：只影响「以后要不要在同一台机器上跑教师」，不影响 trend-mlp 的训练。

## 7. 模型与预算

### 7.1 硬预算

| 项 | 上限 | 来源 |
|---|---|---|
| 文件体积 | **2 MB** | §4.3 |
| 参数量 | ≤ 150k（fp32 约 0.6 MB，留出图结构与元数据空间） | 由体积倒推 |
| 推理 p95 | **< 50 ms**（Pi 3B / A64 单核，单线程） | §11.2 |
| 常驻内存 | **≤ 60 MB**（进程 RSS，含 onnxruntime） | §11.2 |

### 7.2 参考结构（可替换，但必须满足预算）

```text
x_stat [N,24,7] ──┐
                  ├─ 标准化常量(Mul/Add) ─ Conv1D(7→48, k=3, pad=1) ─ ReLU
x_mask [N,24] ────┘                                        │
                                                    Conv1D(48→48, k=3, pad=1) ─ ReLU
                                                           │
                                        掩码平均池化（mask 为 0 的位置排除）
                                                           │
                                              ┌────────────┴────────────┐
                                        Gemm(48→3)                  Gemm(48→1)
                                        risk_logits               trend_score(sigmoid)
```

- 参数量约 `7*48*3 + 48*48*3 + 48*3 + 48 ≈ 8.3k`，fp32 约 **40 KB**，离 2 MB 有很大余量；
  宽度可以放大到 128 仍有富裕，但**不要**为了「更准」堆到 2 MB 上限附近——端上 50 ms
  的预算在 A53 上比参数空间更紧。
- 掩码池化：`sum(x * mask) / max(sum(mask), 1)`，不要用 `GlobalAveragePool`（它会把缺失
  窗口当真实 0 拉低均值）。
- 算子白名单（XNNPACK 友好）：`Conv, Relu, Sigmoid, Gemm, MatMul, Add, Mul, ReduceSum,
  Div, Clip, Max, Reshape, Transpose, Concat, Slice`。
- **禁止**：`LSTM`/`GRU`（A53 上慢一个数量级）、`NonMaxSuppression`、自定义算子、
  动态 shape 的 `Gather`。

### 7.3 量化策略

先交 **fp32**。只有当端上实测 p95 超 50 ms 时才做 **动态量化（`dynamic_quantize`，weight
int8 / activation fp32）**，且必须重跑 §10.2 的定标对齐与 §11.3 的端上验收，
量化前后 risk 标签一致率 ≥ 99.5%。`trend-mlp.json` 的 `version` 要能区分 `fp32` 与 `int8`。

## 8. 训练步骤

### 8.1 环境（台式机 / 独显）

```bash
python3 -m venv .venv && source .venv/bin/activate
# 显卡不锁定型号（v2.3-1 §13.3「GPU 卡待定，CUDA 或 ROCm」），按本机装对应轮子：
pip install torch --index-url https://download.pytorch.org/whl/cu124   # NVIDIA / CUDA 12.x
# pip install torch --index-url https://download.pytorch.org/whl/rocm6.2  # AMD / ROCm
pip install onnx onnxruntime numpy
```

只用 CPU 也能训（8k 参数），GPU 主要省生成/预处理时间。**导出必须在 CPU 上做**：
在 CUDA/ROCm 上导出的图可能混进设备专有算子，换到端侧 CPU 推理就跑不起来；
CPU 导出后产出的 `.onnx` 与训练卡无关。

### 8.2 建议超参

| 项 | 值 |
|---|---|
| batch | 512 |
| 优化器 | AdamW，`lr = 1e-3`，`weight_decay = 1e-5` |
| epochs | 30，留出集 `watch` 召回连续 3 轮不涨即停 |
| loss | `CrossEntropyLoss(weight)` + `0.5 * MSELoss(trend_score)` |
| 混合精度 | 训练可开 AMP，导出前转 fp32 |
| seed | 固定，写进 `trend-mlp.json` |

### 8.3 训练日志

保留 `training.log`（每轮 loss / 留出集召回），连同 `trend-mlp-eval.json` 一起带回来。

## 9. 导出

```python
torch.onnx.export(
    model, (torch.zeros(1, 24, 7), torch.ones(1, 24)),
    "trend-mlp.onnx",
    input_names=["x_stat", "x_mask"],
    output_names=["risk_logits", "trend_score"],
    dynamic_axes={"x_stat": {0: "batch"}, "x_mask": {0: "batch"},
                  "risk_logits": {0: "batch"}, "trend_score": {0: "batch"}},
    opset_version=17,
    do_constant_folding=True,
)
```

导出后必须：

1. `onnx.checker.check_model(path)` 通过；
2. `onnx.shape_inference.infer_shapes` 后确认输出形状是 `[batch,3]` / `[batch,1]`；
3. 文件 ≤ 2 MB（超过就减宽度，不要减特征）；
4. 用 `onnxruntime` 在 **CPU、单线程、`intra_op_num_threads=1`** 下跑一遍 200 条定标样本，
   把输入与输出写进 `trend-mlp-calib.jsonl`（每行
   `{"x_stat": [...], "x_mask": [...], "risk_logits": [...], "trend_score": [...]}`）。

## 10. 训练机自测

### 10.1 留出集门槛

| 指标 | 门槛 |
|---|---|
| risk accuracy（未见 metric） | ≥ 0.90 |
| recall `alert` | ≥ 0.85 |
| recall `watch` | ≥ 0.85 |
| recall `info` | ≥ 0.95 |
| trend_score MAE | ≤ 0.08 |
| trend_score Spearman | ≥ 0.70 |

不达标就回去改数据生成器或结构，**不要**靠调阈值凑指标——阈值已经写进 JSON，端上可调，
训练指标必须反映模型本身。

### 10.2 定标对齐

`trend-mlp-calib.jsonl` 的 200 条必须能被 C++ 侧逐值复现：`atol = 1e-4`、`rtol = 1e-4`。
这是端上 `trend_mlp_test` 的唯一比对基准，**必须随产物一起交付**。

### 10.3 单线程延迟

在台式机上量「单线程、batch=1、warmup 20 次后 500 次」的 p95，记进 `trend-mlp-eval.json`
的 `latency_ms_p95_desktop` **仅供参考**（A53 上是另一个数量级，见 §11.3）。

## 11. 端上验收（产物拿回来之后）

### 11.1 装机

```bash
sudo install -Dm644 trend-mlp.onnx /usr/share/orange-pi-terminal/models/trend-mlp/trend-mlp.onnx
sudo install -Dm644 trend-mlp.json /usr/share/orange-pi-terminal/models/trend-mlp/trend-mlp.json
sha256sum -c SHA256SUMS
```

### 11.2 加载与健康

```bash
echo 213213 | sudo -S systemctl restart mt-hypervisor
orange-pi-terminal --headless --help >/dev/null   # 或直接看 health
# health 里应当出现：
#   "trend_model": {"available": true, "model": "trend-mlp.onnx", "version": "0.1.0"}
```

### 11.3 性能与内存（§11.2 的门槛）

| 项 | 怎么量 | 门槛 |
|---|---|---|
| 推理 p95 | 子进程 `--bench 500`（运行时实现后提供）或端上脚本循环 500 次 | **< 50 ms** |
| 子进程 RSS | `ps -o rss= -p <model-pid>` 稳定后 | **≤ 60 MB** |
| daemon RSS | `performance_budget_test`（已量真实 daemon，当前 37 MB） | < 120 MB |

### 11.4 降级验证

四条都必须验：

1. 删掉 `trend-mlp.onnx` 重启 → `available=false`，建议照出（规则路径）；
2. 放一个截断的 onnx → 加载失败不崩，`available=false`；
3. 子进程 `kill -9` → 该会话最多重试 3 次，之后只走规则；
4. 输出写成 `NaN` → 丢弃本次结果，不写进 advice。

## 12. 发布与回滚

- 产物按 `models/README.md` 的流程走 Release：`.onnx` 不入 git（>20 MB 纪律虽然这次
  用不上，但沿用同一机制，避免以后换大模型要改流程）；
- 更新 `models/manifest.json` 的 `files[]`（`path/size/sha256`）与 `model` 段；
- `trend-mlp-eval.json`、`training.log` 放进 `models/reports/`；
- 回滚 = 换回上一版 `trend-mlp.onnx` + `manifest.json`，不涉及代码。

## 13. 交付检查表

- [ ] `trend-mlp.onnx` ≤ 2 MB，opset 17，输入 `x_stat[1,24,7]` / `x_mask[1,24]`，输出 `risk_logits[1,3]` / `trend_score[1,1]`
- [ ] `trend-mlp.json` 字段齐全，sha256 与实际文件一致
- [ ] `trend-mlp-eval.json` 达到 §10.1 全部门槛
- [ ] `trend-mlp-calib.jsonl` 200 行，CPU 单线程生成
- [ ] `SHA256SUMS` 用 `sha256sum` 原样输出
- [ ] 训练 seed、样本数、参数数写进 JSON
- [ ] 训练机上单线程 p95 已记录（仅供参考）
- [ ] 没有引入 metric 名/单位/原始值序列作为输入
- [ ] 缺失窗口填 0 + mask，没有 NaN/前向填充

## 14. 未决项

| # | 事项 | 现状 |
|---|---|---|
| 1 | ONNX 运行时（`mt-hypervisor-model` 子进程 + onnxruntime 链接 + 协议） | 代码未实现，等产物形状定稿后按 §2 实现 |
| 2 | 15 min 窗口与 §4.2 的 5 min 聚合 | 本文取「3 个 5 min 桶合并」，§4.2 不改；若改成 24 × 5 min（覆盖 2 h）需要重定标签视野 |
| 3 | `trend_score` 是否需要方向输出 | 当前定义为强度 `[0,1]`；要方向需加 `direction` 头（§4.1） |
| 4 | 风险阈值 1.5 / 3.0 | 方案不冻结阈值；训练用这组，端上实测后可只改 JSON |
| 5 | 要不要 int8 | 先 fp32；p95 超 50 ms 再做动态量化（§7.3） |
| 6 | 训练算力、GPU 厂商与数据来源 | v2.3-1 把云端推理卡改成「卡待定（CUDA 或 ROCm）」，附录 G 仍把训练算力列为未定；本文按合成数据 + 规则标签给出可执行口径 |
| 7 | 子进程运行时用 Python 3.12 还是 C++ | §4.1 写 Python 3.12，但 60 MB 预算与 Python + onnxruntime 的基线冲突（§2 风险提示）；等实测数据再定 |
| 8 | 教师模型（仅文案模型用） | v2.3-1 改为 Qwen3.5-9B q4 / OpenAI 兼容 `qwen3.5`（默认关）；trend-mlp 不用教师 |

> 其中「运行时侧（onnxruntime 链接、子进程、协议、健康上报）还没写」已被 `pi_terminal/src/hypervisor/TrendModelClient.h` 的实现取代（`health.trend_model` 现报 `configured`/`ready`/`error`）；`trend-mlp.onnx` 产物本身仍未交付（2026-12-06 复核）。
