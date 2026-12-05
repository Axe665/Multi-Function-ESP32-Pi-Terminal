# HyperVisor skeleton（IPC + record + 规则建议）

状态：主机 skeleton 完成；已接 terminal_core 自动拉起与 QML 建议页；已提供 systemd/DynamicUser 单元；已实现 server-side k≥5 匿名聚合 outbox。**未在 Pi 3B 实测**，ONNX 尚未加载。  
范围：本地 Unix socket IPC、用户会话绑定、记录归一化与 24h 特征、JSON 规则建议、ONNX 抽象接口。

## 1. 进程与目录

```text
hypervisord（独立 Qt/Core 进程）
  ├─ Unix domain socket（默认 $XDG_RUNTIME_DIR/orpi-hypervisor.sock）
  ├─ hello / record / advise / health
  ├─ FeatureStore（24h 内存窗口，不落盘）
  ├─ RuleEngine（JSON 规则，默认血压演示规则）
  └─ IAdviceModel（当前 RuleAdviceModel；ONNX 后端以后替换）
```

代码：

- `pi_terminal/src/hypervisor/HypervisorServer.*`：`QLocalServer`、peer UID 检查、帧循环
- `pi_terminal/src/hypervisor/HypervisorEngine.*`：方法分发、`advice.v1` 投影
- `pi_terminal/src/hypervisor/HypervisorIpc.*`：`u32le 长度 + JSON`、错误响应
- `pi_terminal/src/hypervisor/FeatureStore.*`：拍平、去重、窗口/特征
- `pi_terminal/src/hypervisor/RuleEngine.*`：规则解析、冷却、命中
- `pi_terminal/src/hypervisor/AdviceModel.*`：`IAdviceModel` / `RuleAdviceModel`
- `pi_terminal/config/hypervisor-rules.default.json`：默认演示规则
- `pi_terminal/tests/hypervisor_test.cpp`、`hypervisor_integration_test.cpp`

启动：

```sh
./hypervisord --socket /tmp/orpi-hv.sock \
  --rules pi_terminal/config/hypervisor-rules.default.json
```

不传 `--rules` 时使用编译期默认路径；读不到则回退到代码内默认规则。socket 目录不存在会自动创建；stale socket 会先删除。socket 权限 `0600`，peer UID 必须等于当前进程 UID。

## 2. IPC 契约

帧格式与现有 worker 一致：`u32le 长度 + UTF-8 JSON`，帧上限 **65536**，超时建议 **5 s**。

请求：

```json
{
  "schema": "orpi.hv.ipc.v1",
  "id": "uuid",
  "method": "hello",
  "params": {}
}
```

成功响应：

```json
{"schema":"orpi.hv.ipc.v1","id":"uuid","ok":true,"result":{}}
```

失败响应：

```json
{"schema":"orpi.hv.ipc.v1","id":"uuid","ok":false,
 "error":{"code":"INVALID_ARGUMENT","message":"..."}}
```

错误码：`INVALID_ARGUMENT`、`NOT_AUTHORIZED`、`NO_SESSION`、`UNKNOWN_METHOD`、`NO_ADVICE`、`BUSY`、`INTERNAL`。

### 2.1 hello

每个连接只能 hello 一次，绑定一个不透明 `user_id`：

```json
{"user_id":"user-1","protocol_versions":[1],"locale":"zh-CN","client":"terminal_core"}
```

- 服务端只保存 `SHA-256(user_id)`，不记录明文；
- `locale` 只用于选择规则文案（`zh`/`en`）；
- 未 hello 调 `record`/`advise` 返回 `NO_SESSION`；
- `health` 不需要 hello。

### 2.2 record

```json
{
  "record": "measurement.blood_pressure",
  "module_id": 83,
  "module_instance": "bp-1",
  "ts_ms": 1762693200000,
  "source": "device",
  "payload": {"systolic": 150, "diastolic": 95, "pulse": 105, "unit": "mmHg"}
}
```

返回：

```json
{
  "accepted": true,
  "record_id": "uuid",
  "module_id": 83,
  "metrics": ["measurement.blood_pressure.systolic", "..."],
  "inserted": 3,
  "duplicates": 0,
  "advice": { "...": "有命中时才出现" }
}
```

- `payload` 里有限数值字段拍平成 `<record>.<字段路径>`；字符串/对象元数据跳过；
- 允许乱序；按 `metric + module_id + ts_ms` 去重；
- `ts_ms` 超过当前时间 5 min 或早于 24h 直接拒绝；
- HyperVisor 不打开 SQLCipher 用户库；`UserDatabase` 仍是唯一写入口。

### 2.3 advise

```json
{"module_id":83}
```

- 只查询当前连接绑定的用户；
- 规则全不命中返回 `NO_ADVICE`，不伪造 `info`；
- `advise` 不消耗 cooldown，`record` 的同步建议会消耗。

### 2.4 health

返回 `status/protocol/rules/series/uptime_ms`，不含用户 ID。

## 3. 特征

内存策略：

- 5min：保留原始点；
- 1h/24h：按 1 分钟桶聚合；
- 重启清空，不落盘；单用户/metric 约 300 原始点 + 1440 个分钟桶。

三个窗口：`5m`、`1h`、`24h`。每个窗口字段：

| 字段 | 含义 |
|---|---|
| `n` | 样本数（桶窗口为原始样本数之和） |
| `mean` | 均值 |
| `slope` | 最小二乘斜率，单位为“值/小时” |
| `z` | `(last - 24h_mean) / 24h_stddev`，std 接近 0 时为 0 |
| `min` / `max` | 窗口最小/最大 |
| `last` | 最新样本值/最新分钟桶最后值 |

规则可用 `min_samples` 控制冷启动；默认 3。

## 4. 规则与建议

规则文件：

```json
{
  "schema": "orpi.hv.rules.v1",
  "disclaimer": "本建议仅供参考，不构成诊断。",
  "rules": [{
    "id": "bp-systolic-watch",
    "metric": "measurement.blood_pressure.systolic",
    "window_ms": 300000,
    "op": "range",
    "threshold": 140,
    "threshold_high": 180,
    "min_samples": 3,
    "risk": "watch",
    "confidence": 0.6,
    "text": {"zh": "...", "en": "..."},
    "cooldown_ms": 600000
  }]
}
```

- `op`：`gt/gte/lt/lte/range/outside`；`range` 低闭高开，`outside` 低外或高含；
- 单条件规则；复合条件用多条规则表达；
- 默认血压演示规则：收缩压 140/180、舒张压 90/120、脉搏 100/130；watch/alert 各一条；
- 命中后输出 `orpi.advice.v1`，`source="local"`，item 带 `metric/risk/confidence/text`；
- 冷却按 `user + module + rule` 记录；`record` 命中才更新，`advise` 不更新；
- 所有默认文案都带“不构成诊断”，不得当作医疗器械输出。

建议载荷示例：

```json
{
  "schema":"orpi.advice.v1",
  "module_id":83,
  "request_id":"uuid",
  "items":[{"text":"收缩压偏高。...","risk":"watch","confidence":0.6,
            "metric":"measurement.blood_pressure.systolic","generated_at":1762693200000}],
  "source":"local",
  "generated_at":1762693200000
}
```

## 5. ONNX 接入接口

当前**不加载 ONNX**，只冻结抽象边界：

```cpp
struct WindowFeature {
    int n; double mean, slope, z, min, max, last;
};

struct MetricFeature {
    QString metric; int moduleId; QString moduleInstance;
    QMap<QString, WindowFeature> windows; // 5m/1h/24h
};

struct FeatureSnapshot {
    QString userKey; // SHA-256(user_id)，不含明文
    QVector<MetricFeature> metrics;
    qint64 generatedAtMs;
};

struct MetricPrediction {
    QString metric; int moduleId; QString ruleId;
    QString risk;   // info/watch/alert
    double confidence;
};

class IAdviceModel {
public:
    virtual ~IAdviceModel() = default;
    virtual QVector<MetricPrediction> infer(const FeatureSnapshot &) = 0;
};
```

- `RuleAdviceModel` 是规则命中的参考投影实现，已有单测；当前 `record/advise` 的文案仍由 `RuleEngine` 直接生成，ONNX 接入时把这一层替换为 `IAdviceModel` + 模板；
- 训练完成的 ONNX 后端实现 `IAdviceModel`，只把 `FeatureSnapshot` 转成张量；
- 后端不接触 IPC、不生成自由文本；`risk` 映射到本地模板，避免模型输出不可控文案；
- 模型缺失、校验失败、特征数不匹配、置信度低于阈值时回退规则建议。

推荐每个 metric 一个小模型（输入 21 维，输出 3 类），比共享大模型更适合 Pi；如果共享模型，必须把 metric 作为额外 one-hot 输入并写进 metadata。

## 6. 本地测试

```sh
cmake -S pi_terminal -B /tmp/orpi-hv-build -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON \
  -DCMAKE_PREFIX_PATH=/opt/Qt/6.5.3/gcc_64
cmake --build /tmp/orpi-hv-build --target hypervisord hypervisor_test hypervisor_integration_test
/tmp/orpi-hv-build/hypervisor_test
/tmp/orpi-hv-build/hypervisor_integration_test
```

覆盖：

- frame 编解码/坏帧；
- hello 绑定、二次 hello 拒绝、NO_SESSION；
- record 拍平、去重、时间窗外拒绝、24h 窗口；
- 5m/1h/24h 特征、slope/z/min/max/last；
- 默认规则数量/文件加载、阈值命中、冷却、无命中；
- `IAdviceModel` 的 `RuleAdviceModel` 投影；
- 真正启动 `hypervisord` 的 UDS 集成测试、socket 权限、错误码。

**未测**：Pi 3B 上 DB 写入 p95、HV RSS、5min 批次 <100 ms、真实 U 盘/断电恢复、systemd 用户隔离。

> 多指标训练范围见 [57-multimetric-training-2026-11-09.md](57-multimetric-training-2026-11-09.md)：健康、环境、盆栽、围界、通用事件；本文的 BP 示例只是其中一类。
> 已训练模型/CPU 选择见 [59-trained-models-2026-11-09.md](59-trained-models-2026-11-09.md)；generic 主模型是冷启动 fallback，ONNX 尚未接线。

## 7. ONNX 训练说明

### 7.1 目标与边界

模型只做 **per-metric 风险分级**：`info / watch / alert` + `confidence`。  
不是诊断模型，不生成自由文本；文案仍由 HyperVisor 模板生成。

默认标签来源（skeleton 阶段）：

1. 用规则对历史特征生成 `risk` 标签（蒸馏）；
2. 抽样人工复核，修正明显误标；
3. 规则无法覆盖的样本标 `info`，不要强行造 `alert`；
4. 必须保留“规则标签”和“人工复核”两个 source 字段，训练时可按 source 加权。

### 7.2 数据导出

从 `module_records` 按用户/模块/metric 导出，不导出 PIN、密钥、原始 user_id 明文。建议每条样本：

```json
{
  "sample_id": "hash-or-uuid",
  "metric": "measurement.blood_pressure.systolic",
  "window": "5m",
  "features": [3, 145.0, 300.0, 0.8, 140.0, 150.0, 150.0, "..."],
  "label": 1,
  "label_source": "rule|human",
  "confidence_target": 0.8,
  "collected_at_ms": 1762693200000
}
```

`features` 顺序固定为 3 个窗口 × 7 个字段：

```text
[5m.n, 5m.mean, 5m.slope, 5m.z, 5m.min, 5m.max, 5m.last,
 1h.n, 1h.mean, 1h.slope, 1h.z, 1h.min, 1h.max, 1h.last,
 24h.n, 24h.mean, 24h.slope, 24h.z, 24h.min, 24h.max, 24h.last]
```

标签：`0=info, 1=watch, 2=alert`。

### 7.3 切分与防泄漏

- 按 **用户 + 时间** 切分，不能把同一用户同一时间段的样本随机分到 train/test；
- 建议 train/val/test = 70/15/15，test 至少覆盖 5 个用户和所有风险类；
- 归一化 mean/std 只在 train 上拟合；
- 缺失窗口用 `n=0`、其他字段 0，并加 `has_window` 掩码，不能拿 0 当真实值；
- 类别不平衡：alert 少时用 class weight / focal loss，但必须报告 alert recall 与 false alert rate。

### 7.4 模型与训练

推荐小 MLP（先求可解释和可部署）：

```text
input 21 -> Linear(64) -> ReLU -> Dropout(0.1)
         -> Linear(32) -> ReLU -> Linear(3)
```

- 输入 `float32 [batch,21]`；
- 输出 `risk_logits [batch,3]`；
- loss：weighted cross entropy；可选 focal loss；
- 置信度：`softmax(logits)` 的 max，或温度缩放校准；
- 训练脚本模板：`tools/train_advice_model.py`（不参与主构建）。

### 7.5 ONNX 导出

```python
torch.onnx.export(
    model, dummy, "systolic.onnx",
    input_names=["features"], output_names=["risk_logits"],
    dynamic_axes={"features": {0: "batch"}, "risk_logits": {0: "batch"}},
    opset_version=17, do_constant_folding=True)
```

- opset 17；opset 变化必须同步 metadata；
- 输入 `[1,21]`，输出 `[1,3]`（batch 轴动态）；
- 导出后跑 `onnx.checker` + 一次 onnxruntime 推理，和 PyTorch 输出做数值对齐（atol 1e-5）；
- 保存模型 metadata：

```json
{
  "schema": "orpi.hv.model.v1",
  "metric": "measurement.blood_pressure.systolic",
  "version": "1.0.0",
  "opset": 17,
  "input": "features",
  "output": "risk_logits",
  "feature_order": ["5m.n", "..."],
  "classes": ["info", "watch", "alert"],
  "normalization": {"mean": ["..."], "std": ["..."]},
  "sha256": "..."
}
```

### 7.6 评估与上线门槛

至少报告：

- macro-F1、每类 precision/recall；
- alert recall（漏报）与 false alert rate（误报）；
- ECE / 置信度校准；
- 按用户、按模块、按时间段的稳定性；
- 推理延迟（Pi 上另测，本轮不测）。

建议上线门槛（skeleton 默认，不是医疗标准）：

- alert recall ≥ 0.85；
- false alert rate ≤ 0.10；
- ECE ≤ 0.10；
- 任一指标不达标就保持 `RuleAdviceModel`，不要上线。

### 7.7 C++ 接入步骤

1. 增加 `OnnxAdviceModel : public IAdviceModel`，用 ONNX Runtime C/C++ API 加载模型；
2. 读 metadata，校验 `feature_order`、normalization、opset、model hash；
3. 把 `FeatureSnapshot` 转成 21 维 float，缺窗口按训练约定填 0；
4. 推理得到 logits，softmax 后取 risk/confidence；
5. 置信度低于阈值或模型异常时回退 `RuleAdviceModel`；
6. 不改 IPC/规则/advice.v1；模型路径和版本只通过配置/manifest 进入。

### 7.8 隐私与安全

- 训练数据不包含明文 `user_id`，使用哈希/样本 ID；
- 不把原始序列或 user_id 放进 server-side/L1-out 请求；
- 模型文件带 SHA-256，加载失败必须 fail closed 到规则；
- 输出必须保留“仅供参考，不构成诊断”；
- 不把规则标签模型包装成医疗器械或临床建议。

## 8. terminal_core 自动启动与 QML 页面

- `TerminalApplication` 持有 `HypervisorClient`，启动时自动 spawn `hypervisord --socket ... --outbox ...`，或优先连接 systemd socket `/run/orpi-hypervisor/hypervisord.sock`。
- 登录/切换用户后客户端按 `activeUserId` 发一次 `hello`；登出断开，锁屏不持有新用户。
- 数据页“健康建议”区块调用客户端：
  1. 从当前用户库读取最近 24h `module_records`；
  2. 逐条 `record` 推给 HV；
  3. `advise` 拉取建议并投影到 QML。
- QML 只持有 `hypervisorClient.advice/status/lastError`，不接触数据库、密钥或 user_id。
- 代码：`src/core/HypervisorClient.*`、`qml/HypervisorAdviceView.qml`。

## 9. systemd / DynamicUser

`packaging/hypervisord.socket`：

```ini
[Socket]
ListenStream=/run/orpi-hypervisor/hypervisord.sock
SocketMode=0660
SocketGroup=orpi-hypervisor
```

`packaging/hypervisord.service`：

- `DynamicUser=yes`；
- `--systemd-socket --no-peer-uid-check`；
- `StateDirectory=orpi-hypervisor`，outbox 写 `/var/lib/orpi-hypervisor/outbox.jsonl`；
- `ProtectSystem=strict`、`ProtectHome=yes`、`PrivateTmp=yes`、`RestrictAddressFamilies=AF_UNIX`。

系统级安装（需要 root）：

```sh
sudo pi_terminal/packaging/install-hypervisord-system.sh
# 重新登录后当前用户才进入 orpi-hypervisor 组
```

DynamicUser 下 socket 由 systemd 创建，peer UID 与宿主不同，因此服务端关闭 peer UID 校验；访问控制由 socket 的 `0660 + orpi-hypervisor` 组负责。

**没有 root 时的用户级启用（本机已实际启用）**：

```sh
mkdir -p ~/.local/bin ~/.local/share/orange-pi-terminal/hypervisor
cp /tmp/orpi-p0-build/hypervisord ~/.local/bin/
cp pi_terminal/config/hypervisor-rules.default.json ~/.local/share/orange-pi-terminal/
# 用户级 socket：%t/orpi-hypervisor.sock，0600，同 UID
systemctl --user enable --now hypervisord.socket
```

用户级 socket 仍走 `--systemd-socket` + fd 3，但保留 peer UID 校验；`HypervisorClient` 会优先复用已存在的 `$XDG_RUNTIME_DIR/orpi-hypervisor.sock`，不会重复 spawn。

## 10. server-side 匿名聚合 / outbox

- `ServerSideAggregator` 按 `metric + module_id` 汇总所有用户 5m 特征。
- 只有 `n_subjects >= 5` 且 `n_samples >= 5` 才写出；不写 user_id/原始序列/min/max。
- 输出 `orpi.telemetry.v1` JSONL 到 `--outbox`，包含 `privacy{k:5, pseudonym:"hmac16", raw:false}`。
- 默认 5min 节流；`--outbox` 路径由客户端本地模式或 systemd `StateDirectory` 提供。
- 本轮不联网；边侧拉取/推送、mTLS/MQTT 留给下一轮。
- 代码：`src/hypervisor/ServerSideAggregator.*`；单测覆盖 k=5、无 user_id。

## 11. 未完成 / 下一轮

- Pi 3B 的 DB p95、HV RSS、5min 批次时延；
- ONNX Runtime 后端和真实模型接入；
- 边侧 outbox 拉取、mTLS/MQTT；
- 规则热加载/多语言文案管理。
