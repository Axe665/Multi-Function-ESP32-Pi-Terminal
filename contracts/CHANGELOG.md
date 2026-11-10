# CHANGELOG

## 1.0.0-draft.2 — 2026-11-10

P0 硬化：模型接入前的口径收敛。**仍待边/云签认**。

- `wire/advice.v1.json` 新增**可选**字段 `origin`（`rule|model|offline`）：
  - `source` 保持 `local|api` 不扩枚举，避免破坏已 vendor 的消费方；
  - 离线手动推理输出 `source=local` + `origin=offline`；
  - 缺失 `origin` 视为旧行为（规则），消费方可忽略。
- 明确 metric 命名空间（见 `devdocs/61-shared-student-offline-2026-11-10.md` §7.1）：
  - 运行时唯一键为 `<record>.<字段路径>`（如 `measurement.blood_pressure.systolic`）；
  - `telemetry.<domain>.<subject>.<field>` 只用于训练/模型侧泛化，不进入运行时配置；
  - 两者用 `training/metric-map.json` 桥接。

## 1.0.0-draft.1 — 2026-11-09

P0 草案（端内部可校验；**待边/云签认**，不要当 frozen v1 使用）。

- 新增 `manifest/data-schema.v1.json`：
  - record 名 `<kind>.<语义>`，kind 与首段一致；
  - field 类型 `int/double/bool/string/enum`；`min/max` 闭区间；`required` 默认 false；
  - `retention_days` 1–3650，默认 365；`kv_keys` 白名单；
  - 所有对象 `additionalProperties: false`。
- 新增 `wire/telemetry.v1.json`：
  - 5 min 窗口（`step_ms=300000`）、L2 聚合、`k>=5`、`privacy.raw=false`；
  - 不含 `batch_id`（边按 `deviceId+from+to` 计算）。
- 新增 `wire/advice.v1.json`：
  - `schema/module_id/items/source`；item `text/risk/confidence`；
  - `risk ∈ {info,watch,alert}`，`confidence ∈ [0,1]`。
- 新增 `model/request.v1.json`：
  - `request_id` UUID、`task=trend_advice`、`data_class=L1-out`；
  - metrics 只含 `metric/window_ms/n/mean/slope/z`。
- 新增 `examples/` 四个正例与 `SHA256SUMS`。
- 新增 `tools/contracts/check_contracts.py` 与 `pi_terminal/tests/contracts_test.py`。

### 待确认

- 边/云对 `edge_id` 必填、`batch_id` 由边计算、`advice` 是否随 telemetry 一起发没有异议。
- `device_id`/`edge_id` 的命名规则（当前 `[A-Za-z0-9_-]{1,64}`）是否与边/云分配规则一致。
- `model.request.v1` 的 `request_id` 由宿主还是 HV 生成。
