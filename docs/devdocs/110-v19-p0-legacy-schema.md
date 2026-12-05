# v19 P0 修复：legacy 写入与包内 schema 对齐（2026-11-11）

> 基准：`端边云技术方案-v2.2.docx` 2026-11-07 修订版。
> 对应清单 `Pi-Terminal-HyperVisor-差距与对照-v19-2026-11-11.md` 的 V19-1。

## 1. 问题

`--modules-dir` 生效后，HV 按包内 `data_schema` 二验。legacy `append*` 写入的 record
（`sample.environment`/`measurement.blood_pressure`/`reading.generic`）与 payload 字段
（`device_id`/`sample_seq`/`invalid_reason`）都不在示例模块的 `data_schema` 里，
导致示例模块的数据全部被 `SCHEMA_UNKNOWN_RECORD`/`SCHEMA_UNKNOWN_FIELD` 拒掉。

## 2. 按方案怎么修

方案 §3.4：**legacy 方法按"内置 legacy schema"写入 module_records**；
方案 §4.2：**daemon 按包内 schema 再验一次**。两条一起落地：

1. **legacy 适配器不再塞 schema 外元数据**（`ModuleDataApi.cpp`）：
   - `appendSample`：去掉 `sample_seq`、`device_id`、`invalid_reason`；
   - `appendMeasurement`：去掉 `device_id`、`invalid_reason`；
   - `appendReading`：去掉 `device_id`、`invalid_reason`；
   - `device_id` 由 `module_records.instance` 表达；`recentSamples` 从 `entry.instance`
     补回 `device_id`，UI 不受影响。
2. **HV 二验增加内置 legacy schema**（`HypervisorEngine.cpp`）：
   - 包内声明了该 record → 用包内 schema 校验（原逻辑）；
   - 包内没声明、但 record 是内置 legacy record → 用固定字段集校验；
   - 包内没声明、也不是 legacy record → **拒绝**（防篡改，不依赖开关）；
   - 根本没 manifest、且不是 legacy record → 只有 `--require-module-schema` 时才拒。
   - 内置字段集：
     - `sample.environment`：temperature_c/humidity_rh/pressure_hpa/light_lux/battery_v/battery_pct
     - `measurement.blood_pressure`：systolic/diastolic/pulse/unit/device_model/measured_at
     - `reading.generic`：metric/value/unit/device_model/measured_at

## 3. 验证（2026-11-11 13:4x）

| 项 | 结果 |
|---|---|
| 全量 CTest | **91/91**（160.23 s） |
| `hypervisor_test` | 54/54（含 `schemaRecheckRejectsTamperedRecord`、`recordPayloadIsRevalidated`） |
| `module_data_api_test` | 16/16 |
| `module_records_test` | 12/12 |
| 部署 | `deploy_pi.sh` 通过；`mt-hypervisor` 重启 PID 143137 |

## 4. 剩余

模型层、`status`/`cmd`/`ack`、`_orpi-device` 广播、NTP/RTC、CRL、§11.4 统计、
三台真机 + 72 h。
