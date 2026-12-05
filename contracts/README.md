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
- `privacy.raw` 必须是 `false`，`privacy.k >= 5`。
- `model.request.v1` 的 `data_class` 必须是 `L1-out`，metrics 只含 `metric/window_ms/n/mean/slope/z`。
- `advice.v1` 的 `source` 只能是 `local` 或 `api`；`confidence ∈ [0,1]`。

## 与文档的关系

字段口径来自 `端边云技术方案-v2.2.docx` 第 3/4/7 章与附录 A/B/C。`data_schema` 是 **manifest 顶层对象** 的 schema，不是整份 manifest；完整 manifest 示例见技术方案附录 A。

## 版本与签认

- 当前版本：`1.0.0-draft.6`（逐版变更以 `CHANGELOG.md` 为准，本节不复述，避免两处漂移）。
- `1.0.0-draft.1`～`draft.6`：P0 草案，端内部可校验；边/云可先 vendor 做联调。
- `1.0.0`：边/云书面确认字段与语义后冻结；之后只允许加可选字段。
- 破坏性变更：升 major（`2.0.0`），三仓同步升级。
