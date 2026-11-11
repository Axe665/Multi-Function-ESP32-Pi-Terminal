# 数据格式 v3 迁移：从固定表到 data_schema 白名单（2026-11-11）

> 对应方案 §3（数据格式声明与 DB API v3）、§3.7（兼容与迁移）。
> 面向：要给模块补 `data_schema` 的模块作者、升级宿主后排查 `SCHEMA_*` 的维护者。
> 本文是**操作指南**；实现细节见 §7 的文件索引，历史过程见 `110-v19-p0-legacy-schema.md`、`54-p2-sdk-schema-2026-11-09.md`。

## 1. 一句话规则

v3 起，模块**必须**在 `manifest.json` 顶层声明 `data_schema`；宿主只放行声明过的记录类型与字段，未声明一律拒绝。旧的 `samples / measurements / readings` 三张固定表停写，数据统一落 `module_records`。

## 2. 三类迁移对象

| 对象 | 旧状态 | v3 行为 | 错误码 |
|---|---|---|---|
| manifest 无 `data_schema` | v2 可加载 | 加载前拒载，安装器提示升级 | `MANIFEST_SCHEMA_MISSING` |
| `.so` 的 `abi_version` < 3 | v2 可加载 | 拒载 | `ABI_VERSION_MISMATCH` |
| 用户库里的旧三表数据 | 直接读旧表 | 首次登录幂等复制到 `module_records`，旧表保留只读 30 天 | 无（迁移失败只记审计，不阻塞登录） |

`PI_MODULE_API_VERSION` 已升到 `3u`（`src/modules/api/pi_module_api.h`）。模块编译期就会拿到 3，运行期 `pi_module_api_version()` 返回 3；宿主逐项比对，不一致直接拒。

## 3. manifest 要加什么

在 `manifest.json` 顶层、与 `platform_api` 平级：

```json
"data_schema": {
  "version": 1,
  "records": {
    "measurement.blood_pressure": {
      "kind": "measurement",
      "label": "血压测量",
      "retention_days": 365,
      "fields": {
        "systolic":    {"type": "int", "unit": "mmHg", "min": 40, "max": 260, "required": true},
        "diastolic":   {"type": "int", "unit": "mmHg", "min": 20, "max": 200, "required": true},
        "pulse":       {"type": "int", "unit": "bpm",  "min": 20, "max": 250},
        "measured_at": {"type": "int", "unit": "ms",   "required": true}
      }
    }
  },
  "kv_keys": ["unit_preference"]
}
```

字段语义：

| 键 | 必填 | 说明 |
|---|---|---|
| `version` | 是 | 整数；同一 `platform_api` 内只增不改 |
| `records.<name>` | 是 | `kind.语义`，模块内全局唯一 |
| `kind` | 是 | `sample` / `measurement` / `reading` / `event` |
| `fields.<name>.type` | 是 | `int` / `double` / `bool` / `string` / `enum` |
| `min` / `max` | 否 | 数值范围，**越界拒绝，不是截断** |
| `unit` | 否 | 单位字符串，仅展示与换算校验 |
| `required` | 否 | 缺省 `false`；缺失即整条拒绝 |
| `enum` | 否 | `type=enum` 的取值集合 |
| `retention_days` | 否 | 端内原始数据保留期，缺省 365 |
| `kv_keys` | 否 | 允许写的 kv 键；不声明则 kv 全拒 |

**不要把用户名写进字段。** 身份由 SQLCipher 库作用域（`moduleId + instance + userId`）+ 会话绑定决定，写进 payload 既冗余又会随导出泄露。HV 侧现在还有一道独立断言（§6），出现身份字段直接拒收并计数。

## 4. 迁移步骤（模块作者）

```bash
# 1. 生成草稿：扫 appData.append/append* 的字面量字段，推出最小 schema
python3 module_devkit.py schema init ./my-module

# 2. 检查：列出代码里写了但 schema 没声明的字段（CI 用 --strict 阻断）
python3 module_devkit.py schema check ./my-module --strict

# 3. 加字段：只做加字段/加记录类型
python3 module_devkit.py schema migrate ./my-module --to 1
```

三条命令都离线可跑，不需要连宿主。

`schema init` 的边界：C++ 侧只认字段名、不猜类型。从 C++ 表达式推不出来的类型会留空，需要人工补；推不出来时直接报错而不是伪造。

## 5. QML 侧要改什么

v3 的 API 叫 `appData`，`moduleData` 作为别名保留一个版本周期（`src/core/ModulePageHost.cpp`）：

```qml
// 写：只接受声明过的 record
appData.append("measurement.blood_pressure", {
    systolic: 128, diastolic: 82, pulse: 71, measured_at: Date.now()
})

// 写：批量（≤64 条/批，原子；任一条不过校验则整批不写）
appData.appendBatch("measurement.blood_pressure", rows)

// 读：只返回声明内字段
appData.query("measurement.blood_pressure", { from: t0, to: t1, limit: 100 })

// 聚合：只对声明为数值的字段开放
appData.series("measurement.blood_pressure", "systolic", { spanMs: 86400000, stepMs: 3600000 })

// kv：只允许 kv_keys 内的键
appData.setValue("unit_preference", "mmHg")
```

新模块请直接用 `appData`；`moduleData` 只保证旧页面还能跑。

## 6. 强制规则与错误码对照

| 规则 | 行为 | 错误码 |
|---|---|---|
| 记录类型未声明 | 拒绝 | `SCHEMA_UNKNOWN_RECORD` |
| 字段未声明 | 拒绝整条（不再静默丢弃） | `SCHEMA_UNKNOWN_FIELD` |
| 类型不符 | 拒绝 | `SCHEMA_TYPE_MISMATCH` |
| 越界 | 拒绝 | `SCHEMA_OUT_OF_RANGE` |
| 缺必填 | 拒绝 | `SCHEMA_REQUIRED_MISSING` |
| 单条 >8 KiB | 拒绝 | `SCHEMA_RECORD_TOO_LARGE` |
| 单批 >64 条 | 拒绝整批 | `BATCH_LIMIT` |
| >100 条/秒/模块 | 拒绝 | `RATE_LIMITED` |
| 包内 schema 解析失败 | 拒载 | `data_schema invalid: …` |
| 无 schema 且要求 fail-closed | 拒收 | `SCHEMA_UNAVAILABLE` |
| **含身份/原始值字段** | 拒收 + 计数 | `SCHEMA_RAW_IDENTITY_FIELD` |

最后一条是 v3 新增的独立断言：即使某个包的 schema 把 `userId` 声明成合法字段，摄取侧也拒收。名单见 `HypervisorEngine.cpp` 的 `kRawIdentityKeys`（`userId` / `user_name` / `subject` / `email` / `phone` / `serial_number` 等 17 项，大小写不敏感）。命中数在 `health.quality.raw_field_blocked`，验收要求恒为 0。

## 7. 实现索引

| 位置 | 作用 |
|---|---|
| `src/core/DataSchema.{h,cpp}` | manifest 解析、`validateRecord`、8 KiB 上限 |
| `src/core/ModuleDataApi.{h,cpp}` | `appData` 表面、批量/限流、写 `module_records` |
| `src/core/ModuleManager.cpp` | 加载前拒载（`MANIFEST_SCHEMA_MISSING`） |
| `src/security/UserDatabase.cpp` | `module_records` DDL、`migrateLegacyRecords()` |
| `src/hypervisor/HypervisorEngine.cpp` | HV 二次校验（按包内 schema）+ 身份字段断言 |
| `contracts/manifest/data-schema.v1.json` | 契约与示例 |
| `tests/data_schema_test.cpp`、`tests/module_records_test.cpp` | 行为回归 |
| `tests/hypervisor_quality_test.cpp` | 拒收分类与身份字段断言 |

## 8. 已验证的行为（2026-11-11）

- `data_schema_test` / `module_records_test` 覆盖解析、类型、范围、必填、批量；
- `hypervisor_quality_test` 覆盖按错误码计数、身份字段拒收、subject 碰撞、health 的 `quality` 块；
- 旧三表数据在首次登录时幂等迁移，`migrateLegacyRecords()` 失败只记审计、不阻塞登录。

## 9. 还没做的

- `schema check` 对 `string`/`enum` 的类型推断仍是"留空让人补"，没有从 C++ 返回值反推；
- 旧三表 30 天只读期结束后没有自动 DROP（保留不占空间，等确认无回滚需求再删）。
