# 端侧契约（orpi contracts）

本目录是**端**拥有的契约，供边/云 vendor。P0 阶段先冻结结构，当前状态为 `1.0.0-draft.6`（见 `CHANGELOG.md` 顶部），待边/云签认后再打 `v1.0.0` tag。

| 契约 | Owner | 文件 | 消费方 |
|---|---|---|---|
| manifest `data_schema` | 端 | `manifest/data-schema.v1.json` | 端宿主 / SDK；边/云只读存档 |
| telemetry（端→边） | 端 | `wire/telemetry.v1.json` | 边（vendor） |
| advice（HV/宿主/模块页） | 端 | `wire/advice.v1.json` | 边（vendor） |
| model request（端→边→云） | 端 | `model/request.v1.json` | 端 HyperVisor、边代理、云适配层 |
| status / cmd（v2.3(1) §5.2） | **边** | `vendor/edge/{status@v1,cmd@v1}.json` | 端（vendor） |

## 目录

```text
contracts/
├── manifest/data-schema.v1.json
├── wire/telemetry.v1.json
├── wire/advice.v1.json
├── model/request.v1.json
├── vendor/edge/status@v1.json     # 边仓拥有，端只 vendor
├── vendor/edge/cmd@v1.json
├── examples/*.json
├── SHA256SUMS
├── CHANGELOG.md
└── README.md
```

## 校验

```sh
python3 tools/contracts/check_contracts.py --check
python3 tools/contracts/check_contracts.py --update-sums   # 改了 schema/example 后
python3 pi_terminal/tests/contracts_test.py                # CTest 同款
```

依赖 `jsonschema>=4.18`（仅开发/测试，目标机不需要）：

```sh
python3 -m pip install -r pi_terminal/tools/requirements.txt
```

## 规则

- JSON Schema 2020-12；所有对象 `additionalProperties: false`，未知字段直接拒绝。
- v1 内只允许**显式新增可选字段**；删改字段必须升 v2。
- `data_schema` 的 record 名必须是 `<kind>.<语义>`，且 `kind` 与首段一致。
- `telemetry.v1` 只允许 L2 聚合值；禁止 `userId/subject/min/max/原始序列`。
- `privacy.raw` 必须是 `false`，`privacy.k >= 5`（`aggregate.n_subjects` / `n_samples` 同理）。
- `aggregate` 的 `label` / `unit` / `table` / `package_id` / `decimals` 是**可选**展示字段，
  端不报时边按 metric 名兜底登记；`privacy.suppressed` 同理（缺省 0，边用它累计抑制计数）。
- `data_schema.kv_keys` 的键名规则比字段名宽松（`^[A-Za-z0-9_.-]{1,64}$`），与宿主
  `DataSchema::kvKeyIsValid` 同口径——这类键常来自界面状态、设备名等外部来源，不要收紧。

### 关于 `k=1`（调试档，不是产品口径）

端侧 `ServerSideAggregator` 的 `k` 默认 5，可用环境变量 `ORANGE_PI_AGG_MIN_K` 临时调到 1；
边侧默认 5，可用 `EDGE_K_MIN` 调整。**这只是端到端联调用的调试档**，契约里的
`minimum: 5` 不因此放宽。用它之前必须知道四件事：

1. **两端必须同时降**。只降端：端能出队、边按 `K_BELOW_MIN` 整批拒收；只降边：端自己
   就出不来（`pending_too_small`）。
2. **降档期间写进边库的 `aggregates` 行会永久带 `k=1`**，把门限改回 5 不会清除它们；
   `edge/api.py` 的 `k_min` 统计与 `analysis.py` 的聚合会如实显示 1。
3. **云侧目前不做二次过滤**（`edge/cloudpush.py` 不按 k 过滤），k=1 的聚合会原样上云。
4. **语义上 k=1 等于没有匿名性**——这一行就是一个主体的数据。生产必须 ≥5。

端启动时若门限被调离生产口径，日志会打显眼的 `*** 群体上报门限被调成 k=N ***` 警告，
`health` 里也会带 `agg_k_override: true`，避免“以为在跑生产口径”。
- `model.request.v1` 的 `data_class` 必须是 `L1-out`，metrics 只含 `metric/window_ms/n/mean/slope/z`。
- `advice.v1` 的 `source` 只能是 `local` 或 `api`；`confidence ∈ [0,1]`。

## 与文档的关系

字段口径来自 `端边云技术方案-v2.2.docx` 第 3/4/7 章与附录 A/B/C。`data_schema` 是 **manifest 顶层对象** 的 schema，不是整份 manifest；完整 manifest 示例见技术方案附录 A。

## 版本与签认

- 当前版本：`1.0.0-draft.6`（逐版变更以 `CHANGELOG.md` 为准，本节不复述，避免两处漂移）。
- `1.0.0-draft.1`～`draft.6`：P0 草案，端内部可校验；边/云可先 vendor 做联调。
- `1.0.0`：边/云书面确认字段与语义后冻结；之后只允许加可选字段。
- 破坏性变更：升 major（`2.0.0`），三仓同步升级。
