# P1：module_records、备份 v3/后台任务、API v3 与 SDK schema（2026-11-09）

> 状态：代码与主机测试完成；**未在 Raspberry Pi 3B 实机实测**。
> 本文只记录本轮改动与验证边界，不把主机基准当成目标机结论。

## 0. 一句话

端侧 P1 把“模块只能写固定三表”改成“按 manifest `data_schema` 写通用 `module_records`”，并补齐备份、保留期、API v3 和 SDK 的 schema 工具。

## 1. 数据模型

- `module_records`：
  - `module_id / instance / record / kind / schema_version / retention_days / recorded_at / received_at / source / payload / valid`
  - 索引：`(module_id, record, recorded_at)`、`(recorded_at)`、`(module_id, instance, record, recorded_at)`
  - `source` 是宿主元数据（device.auto / device.manual / user.entry / unknown），不放进 payload。
  - `retention_days` 写入时取 schema 的声明值；清理时取 `min(用户设置, retention_days)`。
- 旧 `samples / measurements / readings` 保留只读；首次打开用户库时幂等复制到 `module_records`（`module_id=0` 表示 legacy），旧表不删除。
- 实测 bundled SQLCipher 3.15.2 **没有 `json_extract`**，因此 `query/series` 用 C++ 解析 payload，不依赖 JSON1。

## 2. appData

新增（`ModuleDataApi`，模块页同时注入 `moduleData` 别名）：

```qml
appData.append("measurement.blood_pressure", { systolic: 128, diastolic: 82 })
appData.appendBatch("measurement.blood_pressure", [ {...}, {...} ])  // ≤64，原子
appData.query("measurement.blood_pressure", { from, to, limit })
appData.series("measurement.blood_pressure", "systolic", { spanMs, stepMs })
appData.pruneRecords(userRetentionDays)
```

- `append` 返回 `{ok,id}` 或 `{ok,error}`；`appendBatch` 返回 `{ok,count}` 或带 `index` 的错误。
- 单条 ≤8 KiB、单批 ≤64、写入 ≤100 条/秒/模块（进程内滑动窗口）。
- 旧 `appendSample/appendMeasurement/appendReading` 改写 `module_records`；读不到时回退旧表，避免升级后历史突然消失。
- `query` 返回扁平字段 + `id/record/kind/recorded_at/received_at/source/valid`；`series` 返回 `{t,n,mean,min,max}`，空桶省略。

## 3. 备份 v3

- `Backup::kFormatVersion = 3`，body schema 为 `orange-pi-backup-v3`。
- v3 导出**全部原始 `module_history` 分钟桶**（不再 365 天/60 秒截断）+ 全部 `module_records`。
- v3 恢复是完整快照：同一事务内先清空 `module_history` 和 `module_records`，再写回；空 v3 备份合法，恢复结果就是空库。
- `module_kv` 与旧 `samples/measurements/readings` 不参与快照，也不在恢复时清理。
- 旧格式矩阵：v2 的 history 合并、`module_records` 整体替换；v1 的 history 合并、`module_records` 保持不动。
- 恢复前先完整解析校验；版本高于 3 返回 `UNSUPPORTED_VERSION`，无法识别版本直接拒绝。
- `Backup::peekVersion()` 只读文件头，UI 用它做 v1/v2/v3 确认提示。
- 冻结 fixture：`pi_terminal/tests/fixtures/backup/`，覆盖 v1、v2、v2 缺 `records[]`、v4 过高版本；生成脚本同目录。
- 个人备份仍只覆盖当前用户；跨用户恢复继续拒绝。

### 3.1 后台任务

- 新增 `BackupJob`：数据库读写留在主线程按块推进，PBKDF2/加解密/文件 IO 放 worker；不跨线程使用 SQLCipher 连接。
- 备份导出期间冻结外部写入（`UserDatabase::setExternalWritesBlocked`），模块 `append` 返回 `BUSY_BACKUP`；读仍可用。
- 备份先写 `<path>.part`，完成后才 rename 到正式文件；取消删除临时文件，不覆盖旧备份。
- 恢复先解密/校验，再在单事务里清空/写回；取消回滚，模块页写入被拒绝。
- 进度按阶段 + 条数上报；加密阶段为不确定进度；UI 是模态进度框，可取消。
- 锁屏/登出/切用户会请求取消并清理密码/明文缓冲。
- 恢复成功后卸载当前模块页，下次打开重新查询。

## 3.2 UI 落地

- **模块拒载原因**：`Main.qml` 的连接卡片显示 `cardData.message`，把 `MANIFEST_SCHEMA_MISSING`、`manifest incompatible`、`platform/network/file API`、`data_schema invalid`、`min_host_api unsupported` 等映射成可读中文，并提示更新模块包；不再只有一句“连接失败”。
- **清空本用户数据**：`UserDatabase::purgeUserData()` 在单事务里删除 `module_history`、`module_records`、旧三表与 `audit`；`module_kv`、账户与密钥保留。确认文案同步改为“历史、读数与模块记录”。
- **保留期**：设置页文案改为“健康记录与模块数据”，并说明模块可以声明更短保留期。
- **备份/恢复页**：恢复前按文件头版本显示 v1/v2/v3 具体行为；备份显示“已备份 vN 快照：历史 N 桶、模块记录 M 条”，恢复同理。错误码通过 `SecurityService.lastBackupError` 映射，`Backup::describe()` 只保留英文日志。
- **模块数据展示**：仍由各模块页自己负责；宿主不新增通用“模块数据”页面。

## 4. API v3

- `PI_MODULE_API_VERSION=3`；manifest 必须 `platform_api=2`、`min_host_api=3`、`data_schema`。
- `ModuleManager::verifyManifest`：缺 `data_schema` → `MANIFEST_SCHEMA_MISSING`；旧 `platform_api=1` 拒载。
- `module-devkit`：template、smart-planter、blood-pressure、xiaotian-fence、终端 `modules/example` 全部补 schema；两个硬编码 ABI 1 的示例改为宏。
- `package_tool.py` 同样拒绝无 `data_schema` 的包。
- 这是**破坏性变更**：现有旧包必须重签/重打包。

## 5. SDK schema 命令

```sh
python3 module_devkit.py schema init  PROJECT
python3 module_devkit.py schema check PROJECT
python3 module_devkit.py schema check PROJECT --strict
python3 module_devkit.py schema migrate PROJECT --to 2
python3 module_devkit.py schema migrate PROJECT --to 3 --force
```

- `init` 从 `appData.append` / `appendSample/Measurement/Reading` 的参数生成草稿；支持对象字面量、`const payload = {...}`、`payload.field = ...`、`...base` 展开、`Object.assign` 与同文件/跨文件函数返回值。
- `check` 对动态键、无法静态解析的函数返回值打印 `[WARN]`，默认不失败；`--strict` 下按失败处理。它仍是静态近似，不是编译器级分析；宿主运行时 `DataSchema::validateRecord` 是最终防线。
- `migrate` 默认只加字段；删/改字段必须 `--force`，执行前打印影响面。

## 6. 测试与基准

主机（x86_64，Qt 6.5.3，SQLCipher 3.15.2）：

- CTest 9/9：`module_records_v3`、`module_manifest_v3`、`backup_restore_roundtrip`、`backup_async_job`、`module_data_api_scope`、`sqlcipher_user_isolation`、`contracts_schema`、`schema_tool_contract`、`signed_package_integration`。
- UI 回归：`login_lock_user_pages`、`pairing_ui_page` 通过（拒载原因、进度框、版本确认、清空/保留期文案后重跑）。
- `module_records_test` 12 项（append/query/series、batch 原子性、legacy 映射、迁移、备份、清空数据、备份冻结写入、保留期、批量查询边界）。
- `backup_test` 16 项，含 v1/v2/v3 恢复矩阵、v3 全量历史、空快照、v4 拒绝、错误码。
- `backup_job_test` 4 项，覆盖异步备份/恢复、v3 全量替换、取消清理与写冻结。
- `module_records_bench`：1000 条插入约 **6.0–6.2 s**（约 6 ms/条，逐条 SQLCipher 提交）、查询 1000 行约 **3.5–4.1 ms**、6 h/1 h series 约 **1.9–2.1 ms**（三次主机运行）。

**未在 Raspberry Pi 3B 实测**：

- 没有 Pi 3B 上的 DB 写入 p95、查询/series 延迟、5 min 批次耗时、HyperVisor/headless 内存数据。
- 没有在 Pi 3B 上用真实旧版备份文件做 v1 恢复；v1/v2/v4 fixture 是主机按旧格式生成并回归的。
- 没有在 Pi 3B 上验证 v3 全量快照的大小、备份/恢复耗时、后台进度与取消；主机只验证了逻辑。
- 没有真实 SQLCipher 3.4.1 目标库、ARM64 构建、microSD I/O、供电/降频条件下的数据。
- 上述主机数字只能作为回归基线，不能写成“Pi 已达标”。

## 7. 未完成

- `appData` 批量接口已做，但未在 Pi 上测吞吐。
- v3 备份与旧程序不兼容：旧终端读 v3 会明确拒绝；升级前需保留 v2 文件或先升级终端。
- HyperVisor、headless、设备 mTLS/MQTT 仍属后续 P1/P2。
- `schema check` 仍是静态近似：跨文件函数体的数据流、运行时拼接的键、从外部 JSON 反序列化的对象无法完全验证；这类位置会告警，运行时校验兜底。

## 8. 保存/恢复确认与结果弹窗（2026-11-09）

- “导出数据库”改为复用 v3 快照：写入 U 盘的 `.optbk` 包含全部 history 与 `module_records`，可在恢复页直接打开；不再使用旧的 7 天 history `.enc` 导出。
- 导出、备份开始前各弹一次保存确认；恢复保留版本说明确认，再弹一次“确认覆盖当前账户”的最终确认。
- 保存/导出/备份/恢复统一使用异步进度框：确认后立即打开，至少显示 2 秒；后台未结束时不会自动关闭。取消也先留满 2 秒，再显示“已取消”。
- 结束后弹模态结果框：保存成功、恢复成功、保存失败、恢复失败或已取消；页面内联 message 保留作为关框后的兜底。
- 截图（UI 测试桩，模拟 U 盘）：`docs/devdocs/assets/backup-dialogs-2026-11-09/`。
