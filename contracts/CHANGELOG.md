# CHANGELOG

## 1.0.0-draft.6 — 2026-12-04

模块数据胶囊（助手「已连接模块」行）。**向后兼容**：新字段全部可选。

- `manifest/data-schema.v1.json` 的 record 新增两个可选键：
  - `summary`：胶囊声明，单个对象或 1..3 项数组。每项
    `{fields, format, stale_after}`，`fields` 必须是该 record 已声明的字段，
    `format` 里的占位符必须是本胶囊 `fields` 里的字段；宿主按最新一条记录渲染。
  - `stale_after`（30..86400 秒，默认 600）：超过这么久没有新记录时，
    宿主把胶囊按「过期」显示（变灰 + 补采集时间）。
- 新增 `$defs/summaryEntry`；不写 `summary` 的模块行为不变（仍显示「已连接」）。
- 示例：`pi_terminal/modules/blood_pressure`（血压 + 脉搏两个胶囊）、
  `pi_terminal/modules/xiaotian`（护栏状态 / 变化次数 / 电量三个胶囊）。

## 1.0.0-draft.5 — 2026-11-10

§4.6/§0.2-14 subject 截断口径修正（64-bit）。**不兼容变更，需边/云同步**。

- `wire/telemetry.v1.json` 的 `aggregates[].subjects`：
  - 每项从「前 8 hex（32-bit）」改为「前 **16 hex**（64-bit）」；
  - `pattern` 改为 `^[0-9a-f]{16}$`；
  - 原因：方案要求边端去重保留 16 hex/64-bit、subject 碰撞 0；32-bit 前缀在
    6.5 万 subject 规模下碰撞概率约 50%，会误合并桶。
- 端侧假名 `subject` 同步改为 `HMAC-SHA256(device_salt, userId)[0:8]`（16 hex）。

## 1.0.0-draft.4 — 2026-11-10

§4.6 telemetry 建议与低置信度标注。**仍待边/云签认**。

- `wire/telemetry.v1.json` 的 `advice[]` 项新增**可选**字段：
  - `source`：`local|api`，缺失按 `local`；
  - `quality`：`normal|low`，`low` 表示云不可达时的本地低精度建议；
  - 不改变 `confidence` 的数值语义（0–1），消费方不得把 `low` 当高置信度。
- 示例 `examples/telemetry.blood-pressure.json` 增加一条 `quality=low` 的本地建议。

## 1.0.0-draft.3 — 2026-11-10

HyperVisor server-side 二次脱敏对齐（方案 §4.6）。**仍待边/云签认**。

- `wire/telemetry.v1.json` 的 `aggregates[]` 新增**可选** `subjects`：
  - 每项是桶内 subject 的**前 8 hex**（32-bit 前缀），只用于边内去重；
  - 禁止输出完整 32 hex、明文 user_id 或原始序列；
  - 缺失时边按 `device_id + metric + window` 去重，行为与旧版一致。
- 明确 `mean` 保留 1 位小数（端侧已实现，契约不加约束以免截断误差）。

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

## 1.0.0-draft.2b — v2.3(1) MQTT 主题补齐（原误编为 draft.2，保留内容仅改编号）

- 新增 `wire/status.v1.json`（端→边，retained）：`device_id/online/version/modules/queue_depth/ts_ms`，
  只放设备级信息；`online=false` 用于停机时的离线广播。
- 新增 `wire/cmd.v1.json`（边→端）：白名单 `report_now / set_cadence / ping`；
  `set_cadence` 必须带 `interval_s`（60–3600，端点内再限幅）。
- 新增 `examples/status.terminal.json`、`examples/cmd.set-cadence.json`。
- 说明：`ack`（边→端 `{batch_id, accepted, code}`）结构极简且嵌在主题里，未单独立 schema，
  由 `mqtt_topics_test.py` 端到端覆盖；需要时可补 `wire/ack.v1.json`。
- 修正 v2.3(1) §5.2 的 `ack` 方向：端→边 → 边→端（端只订阅，不发送）。

## 1.0.0-draft.3b — 与边仓对齐（v2.3(1)）（原误编为 draft.3，保留内容仅改编号）

- **status / cmd 不以本仓为 owner**：两份 schema 移出 `wire/`，改为
  `vendor/edge/{status@v1,cmd@v1}.json`（源：边仓 `main@92a395b`，带 SOURCE + SHA256SUMS，
  `check_contracts.py --check` 校验校验和）。
- 端侧实现按边仓修正：`set_cadence` 读 **`seconds`**（`interval_s` 仅兼容别名）；
  status 补 **`fw`** 与 **`link`**（wifi/ethernet/offline）。
- `telemetry.v1.json` 的 `adviceItem` 删掉 `metric` / `generated_at` / `quality`：
  边的 `Advice` 模型是 `extra="forbid"`，带这三个字段会让**整批 telemetry 被拒**。
  低精度建议改用 `confidence` 表达（§4.6 本来就没要求 `quality`）。
- `examples/telemetry.blood-pressure.json` 跟着收窄成四个键。

### 待确认

- 边/云对 `edge_id` 必填、`batch_id` 由边计算、`advice` 是否随 telemetry 一起发没有异议。
- `device_id`/`edge_id` 的命名规则（当前 `[A-Za-z0-9_-]{1,64}`）是否与边/云分配规则一致。
- `model.request.v1` 的 `request_id` 由宿主还是 HV 生成。
