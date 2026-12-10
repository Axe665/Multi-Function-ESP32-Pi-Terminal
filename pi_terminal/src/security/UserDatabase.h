#pragma once
#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QVector>
#include <QtGlobal>

namespace security {


class SqlCipherStore;

// 数据来源（报告 §12.1：UI 与存储必须区分来源，避免重复记录）。
enum class SampleSource {
    Unknown,
    DeviceAuto,   // 设备自动测量
    DeviceManual, // 设备上手动触发
    UserEntry,    // 用户在终端手工录入
};

// 一条传感器样本。字段与 f-day1 §6 一致：缺失值必须是 null，不能用 0 伪造。
struct SensorSample {
    qint64 receivedAtMs = 0;    // Pi 侧单调时间，由可信宿主填，不接受模块自报
    qint64 sampleSeq = 0;
    QString deviceId;
    bool hasTemperature = false;
    double temperatureC = 0;
    bool hasHumidity = false;
    double humidityRh = 0;
    bool hasPressure = false;
    double pressureHpa = 0;
    bool hasLight = false;
    double lightLux = 0;
    bool hasBatteryV = false;
    double batteryV = 0;
    bool hasBatteryPct = false;
    int batteryPct = 0;
    // 来源与有效性（§12.1 / §12.3）：异常读数标无效，不补造数据。
    SampleSource source = SampleSource::Unknown;
    bool valid = true;
    QString invalidReason;   // 仅 valid=false 时有意义
};

// 每用户独立 SQLCipher DB。userId 由可信会话决定，不接受 worker/调用方自报。
//
// 目录布局：<root>/<userId>/data.db
// 文件名不含用户名/UID 明文；userId 本身是随机不透明 ID（见 UserService）。
class UserDatabase {
public:
    // root 为空时用 AppConfigLocation/users（不是模块可读的 AppLocalDataLocation）。
    explicit UserDatabase(QString root = {});
    ~UserDatabase();

    // userId 必须来自 SessionManager；dbKey 必须由 PIN 经 KEK 解封得到。
    bool openForSession(const QString &userId, const QByteArray &dbKey);

    // 临时会话专用：关闭当前库并删除该会话的整个目录（库文件、WAL、附件）。
    // 只对合法 userId 生效；不存在时返回 false（不视为错误）。
    bool discardSession(const QString &userId);
    void close();

    bool isOpen() const;
    // 当前打开的用户（不透明 ID）。备份用它做归属校验。
    QString openUserId() const { return openUserId_; }
    // 失败原因码；打开被拒时返回具体原因（如 SCHEMA_NEWER_THAN_BUILD），
    // 否则返回底层存储码（STORAGE_UNAVAILABLE 等）。第 3 条。
    QString errorCode() const;

    // 备份/恢复期间冻结外部写入。读仍可用；restoreHistoryBucket 等内部
    // 恢复入口不受影响（调用方必须先持有恢复事务）。
    void setExternalWritesBlocked(bool blocked) { externalWritesBlocked_ = blocked; }
    bool externalWritesBlocked() const { return externalWritesBlocked_; }

    // 写入归属当前打开的用户；userId 参数不存在，防止越权写入他人库。
    // A-4：以下三个 append* 是**旧三表**（samples/readings/measurements）
    // 的写入入口，v3 起旧表只作只读兼容，生产新代码只应写 module_records
    // （UserDatabase::appendModuleRecord / ModuleDataApi::append）。这里保留
    // 可见性仅因为迁移前的旧库、测试与 headless mock 仍在使用；新调用一律
    // 视为缺陷。彻底降为 private 需要同步改 app/HeadlessMain.cpp 与 tests/。
    //
    // 方案 §3.4「旧表保留 30 天只读」：旧三表上有 BEFORE INSERT/UPDATE/DELETE
    // 触发器（RAISE(ABORT,'legacy_table_readonly')），所以这三个入口**不再写
    // 旧表**，而是转成内置 legacy schema（sample.environment /
    // measurement.blood_pressure / reading.generic）写进 module_records；
    // 对应查询（queryRecent/queryMeasurements/queryReadings）两边都读。
    Q_DECL_DEPRECATED_X("旧三表已转只读兼容；新代码请写 module_records（appendModuleRecord）")
    bool appendSample(const SensorSample &sample);

    // ---- 模块页的键值存储（报告 §6.1：QML 不持有 DB/SQL）----
    // 作用域由宿主给定：moduleId + instance。QML 只能读写自己这一格。
    bool setModuleValue(int moduleId, const QString &instance, const QString &key,
                        const QByteArray &encodedValue);
    QByteArray moduleValue(int moduleId, const QString &instance, const QString &key) const;
    bool removeModuleValue(int moduleId, const QString &instance, const QString &key);
    QStringList moduleKeys(int moduleId, const QString &instance) const;
    bool clearModuleValues(int moduleId, const QString &instance);

    // 一次测量（报告 §12.1）：同一次测量可能包含收缩压/舒张压/脉搏多个指标，
    // 必须作为一条记录保存并共享来源、型号、时间与有效性，
    // 否则无法区分"一次测了三个值"和"测了三次"。
    struct Measurement {
        qint64 receivedAtMs = 0;
        qint64 measuredAtMs = 0;
        QString source;          // device.auto / device.manual / user.entry
        QString deviceId;
        QString deviceModel;
        QString unit;
        // 每项独立可缺：缺失用 has* = false 表示，不写 0。
        bool hasSystolic = false;   double systolic = 0;
        bool hasDiastolic = false;  double diastolic = 0;
        bool hasPulse = false;      double pulse = 0;
        bool valid = true;
        QString invalidReason;
    };
    // A-4：旧 measurements 表写入入口，只读兼容期后停用（见 appendSample 说明）。
    Q_DECL_DEPRECATED_X("旧三表已转只读兼容；新代码请写 module_records（appendModuleRecord）")
    bool appendMeasurement(const Measurement &measurement);
    QVector<Measurement> queryMeasurements(int limit = 50) const;

    // 一条读数记录（报告 §12.1：保留型号、来源、单位、时间、有效性）。
    struct Reading {
        qint64 receivedAtMs = 0;
        qint64 measuredAtMs = 0;
        QString source;        // device.auto / device.manual / user.entry
        QString deviceId;
        QString deviceModel;
        QString metric;        // pressure / ...
        bool hasValue = false;
        double value = 0;
        QString unit;
        bool valid = true;
        QString invalidReason;
    };
    QVector<Reading> queryReadings(int limit = 50) const;

    // 手工录入（报告 §12.1）：与设备来源分开记录，UI 据此避免重复录入。
    // 只写当前打开的用户库；未登录/库未打开时返回 false。
    bool appendManualReading(double value, const QString &unit, const QString &deviceModel);

    // 设备上报的读数（报告 §12.1）：来源由调用方给定，与手工录入分开。
    // source 只接受 device.auto / device.manual，其它值按 device.auto 处理。
    // A-4：旧 readings 表写入入口，只读兼容期后停用（见 appendSample 说明）。
    Q_DECL_DEPRECATED_X("旧三表已转只读兼容；新代码请写 module_records（appendModuleRecord）")
    bool appendDeviceReading(double value, const QString &unit, const QString &deviceModel,
                             const QString &source, const QString &deviceId);

    struct Record {
        qint64 receivedAtMs = 0;
        SampleSource source = SampleSource::Unknown;
        bool valid = true;
        qint64 sampleSeq = 0;
        QString deviceId;
        double temperatureC = 0;
        bool hasTemperature = false;
    };
    QVector<Record> queryRecent(int limit = 50) const;

    // ---- 模块数据 v3：通用记录表（P1）----
    // module_records 是 v3 的写入目标；旧 samples/measurements/readings 只读保留。
    // payload 是已按 manifest data_schema 校验过的 JSON object。
    struct ModuleRecord {
        qint64 id = 0;
        int moduleId = 0;
        QString instance;
        QString record;
        QString kind;
        int schemaVersion = 1;
        int retentionDays = 365;
        qint64 recordedAt = 0;   // 模块给的测量时间
        qint64 receivedAt = 0;   // 宿主接收时间
        QString source;          // device.auto / device.manual / user.entry / unknown
        QJsonObject payload;
        bool valid = true;
    };

    // ---- 建议历史（v2.3 起用户库为唯一权威；设备聚合库 advice 表停写）----
    // 建议文本属于个人健康内容，放在随用户加密的用户库里，而不是设备级聚合库。
    // 去重口径由调用方决定（宿主按「同规则/同指标 + 10 分钟」判重）。
    struct AdviceRow {
        qint64 id = 0;
        int moduleId = 0;
        QString instance;
        QString text;
        QString risk;
        double confidence = 0.0;
        qint64 createdAt = 0;
        QString source;   // rule / model / api
        QString ruleId;
        QString metric;
    };
    bool appendAdvice(const AdviceRow &row, qint64 *idOut = nullptr);
    QVector<AdviceRow> queryRecentAdvice(int limit = 50) const;
    // 宿主写库前去重：同规则/同指标在 sinceMs 之后是否已有记录。
    bool hasRecentAdvice(const QString &ruleId, const QString &metric, qint64 sinceMs) const;
    // 全量建议（备份导出用）。按时间升序，恢复后顺序稳定。
    QVector<AdviceRow> allAdvice() const;
    // 清空建议历史（备份恢复 v4 覆盖前调用）；返回是否执行成功。
    bool clearAdvice();
    // 建议历史保留期（默认 365 天）；返回删除行数。
    int pruneAdvice(qint64 nowMs, int retentionDays = 365) const;

    // 方案 §4.2：db.grant 前把 WAL 落主库，HV 以 immutable=1 只读打开。
    bool checkpoint();
    // 授权窗口内关闭自动 checkpoint，避免改主库破坏 HV 的 immutable 读。
    bool setAutoCheckpoint(bool enabled);

    // 方案 §8.4：磁盘水位保护；低于阈值（默认 100 MiB，可用
    // ORPI_STORAGE_MIN_BYTES 覆盖）时拒绝普通写入。
    bool storageLow() const;
    static qint64 storageMinimumBytes();

    bool appendModuleRecord(int moduleId, const QString &instance, const QString &record,
                            const QString &kind, int schemaVersion, int retentionDays,
                            qint64 recordedAt, qint64 receivedAt, const QString &source,
                            const QJsonObject &payload, bool valid,
                            qint64 *idOut = nullptr);
    // 批量写入：同一事务，任一失败整体回滚；用于 appData.appendBatch。
    bool appendModuleRecords(const QVector<ModuleRecord> &records);

    // 时间窗查询；record 为空表示该模块全部 record；fromMs < 0 不设下界；
    // limit 会被夹到 1..5000。
    QVector<ModuleRecord> queryModuleRecords(int moduleId, const QString &instance,
                                             const QString &record, qint64 fromMs,
                                             qint64 toMs, int limit = 500) const;

    // 实际保留期口径（第 8 条：产品已定，保持现状 —— 用户选择优先于模块声明）：
    //   userRetentionDays > 0  -> 删除 recorded_at 早于 now - min(userRetentionDays, retention_days) 的行
    //   userRetentionDays <= 0 -> 按记录自带的 retention_days 清理（文档 §3.2 口径）。
    // 「永久保留」由调用方在 userRetentionDays==0 时跳过（pruneModuleRecordsIfDue
    // 与 appendModuleRecord 的节流路径都已这样处理），不放在本方法里。
    // 旧注释写成 userRetentionDays==0 ? retention_days : min(...)，与实现相反。
    // 用记录里的 retention_days，未打开模块也能被正确清理。返回删除行数。
    // moduleId>0 时只清理该模块自己的记录（方案 §3.3 跨模块隔离）。
    int pruneModuleRecords(qint64 nowMs, int userRetentionDays, int moduleId = 0,
                           const QString &instance = {}) const;

    // 方案 §3.2 的模块保留期没有「调用方」的兜底实现（P1）：
    // pruneModuleRecords 只被宿主登录/切用户时调过，模块持续写入时不会清理。
    // 现在 appendModuleRecord 内部按模块节流触发（每 100 次写或 10 min 一次），
    // 并在 openForSession（登录成功）时一次性清一遍。forceAll=true 忽略节流。
    // 返回删除行数。
    int pruneModuleRecordsIfDue(bool forceAll = false);

    // 用户显式保留期（天）：>0 = 用户设置的上限；0 = 永久保留（不自动清理）；
    // <0（默认）= 未设置，按每条记录自带的 retention_days 清理（文档 §3.2 口径）。
    // 宿主在登录/改设置时调用；不调用时按文档默认真空行为执行。
    void setUserRetentionDays(int days) { userRetentionDays_ = days; }
    int userRetentionDays() const { return userRetentionDays_; }

    // 首次登录迁移旧三表到 module_records；幂等。旧表不删除。
    bool migrateLegacyRecords();
    // 方案 §3.4：迁移失败不阻塞登录，但必须留审计痕迹。
    bool legacyMigrationFailed() const { return legacyMigrationFailed_; }
    // 方案 §3.4：旧表迁移后保留 30 天只读，到期 DROP（返回删除的表数）。
    int pruneLegacyTables(qint64 nowMs, int retentionDays = 30);

    // 方案 §8.3「可删除」：purgeUserData 原来在 GUI 线程同步跑 7 表 DELETE +
    // VACUUM（VACUUM 要把整库重写一遍，Pi 上数百 ms，删除期间界面冻住）。
    // 现在只把 VACUUM 延后：事务里写 meta('vacuum_pending')，真正的 VACUUM 由
    // 下一次 openForSession（登录）或外部显式调用本方法执行。
    // 返回 true 表示本次真的执行了 VACUUM（并把标记清掉）。
    bool vacuumIfPending();

    // 旧三表是否仍存在（迁移兼容期内为 true，30 天后 DROP 变 false）。
    // 触发器只在表存在时创建，所以外部也能用它判断"旧表只读"是否生效。
    bool legacyTablesPresent() const;

    // 备份/恢复：当前打开用户的全部 module_records。
    QVector<ModuleRecord> allModuleRecords() const;
    int moduleRecordCount() const;
    // 分页查询，供后台备份按块导出。
    QVector<ModuleRecord> moduleRecords(int offset, int limit) const;
    // 每个 (module_id, instance) 的最新一条记录。
    //
    // 助手「已连接模块」行的小胶囊只需要「现在是什么值」，不关心历史；
    // 用全表分页查询自己挑最新会在记录多时把整库读一遍。
    QVector<ModuleRecord> latestModuleRecords() const;
    bool clearModuleRecords();
    bool restoreModuleRecord(const ModuleRecord &record);
    // 备份恢复 v4：建议历史的全量写回（事务内调用）。
    bool restoreAdvice(const AdviceRow &row);
    // 备份恢复：同一事务内清空并写回，失败整体回滚。
    bool replaceModuleRecords(const QVector<ModuleRecord> &records);

    // 备份恢复的跨表事务：history 与 module_records 必须一起成功或一起失败，
    // 否则坏文件会让用户看到「历史回来了、记录没回来」的半恢复状态。
    // 调用顺序：beginRestoreTransaction -> restoreHistoryBucket /
    // replaceModuleRecordsInTransaction -> commit 或 rollback。
    bool beginRestoreTransaction();
    bool commitRestoreTransaction();
    bool rollbackRestoreTransaction();
    // 备份导出用：持读事务，保证分块读到的 history/records 是同一时点。
    bool beginSnapshotRead();
    bool endSnapshotRead(bool commit);
    // 事务内版本：不自己 BEGIN/COMMIT。
    bool replaceModuleRecordsInTransaction(const QVector<ModuleRecord> &records);
    bool clearModuleRecordsInTransaction();
    bool clearHistoryInTransaction();
    bool clearAdviceInTransaction();
    bool clearBoundDevicesInTransaction();

    // 清空当前用户的全部时序数据：module_history、module_records、旧三表与 audit。
    // 账户、密钥、模块 kv 保留；供“清空本用户数据”使用，单事务提交。
    bool purgeUserData();

    // ---- 模块设备绑定（设备绑定功能 §2.1）----
    // 用户隔离：A 用户的库里只出现 A 绑过的设备；device_uid 是模块指纹
    // （SHA256(module_mac‖module_type)[0:16] → 32 hex），不存明文 MAC。
    struct BoundDevice {
        QString deviceUid;
        int moduleId = 0;
        // 最近一次见到该设备时的会话实例名（attach 的 module_instance）。
        // 绑定表主键是指纹、会话键是实例名，没有这层映射就无法只凭绑定记录
        // 找到/重建对应会话 —— 自动重连依赖它。
        QString moduleInstance;
        QString label;              // 用户可改显示名；空则用模块名
        QString firstBoundBy;       // 本用户库内即本用户；保留以支持导出
        qint64 boundAtMs = 0;
        qint64 lastSeenMs = 0;
        bool autoConnect = true;
    };
    // 幂等：已存在则更新 module_id/label/last_seen/auto_connect，不动 bound_at
    // 与 first_bound_by（首位绑定时间不允许被重连改写）。
    // 备份恢复 v4：绑定设备的全量写回（事务内调用）。
    bool restoreBoundDevice(const BoundDevice &device);
    bool upsertBoundDevice(const BoundDevice &device);
    QVector<BoundDevice> boundDevices() const;
    bool boundDevice(const QString &deviceUid, BoundDevice *out) const;
    bool removeBoundDevice(const QString &deviceUid);
    bool touchBoundDevice(const QString &deviceUid, qint64 seenMs);
    // 只切自动连接开关，不动 last_seen/bound_at（「我的设备」页的开关）。
    bool setBoundDeviceAutoConnect(const QString &deviceUid, bool enabled);
    // 用户改名后的显示名回写（label 为空时 UI 用模块名，非空时用 label）。
    bool setBoundDeviceLabel(const QString &deviceUid, const QString &label);

    // ---- 模块历史的可信存储（替代模块自己写明文 JSON，报告 §6.1）----
    // 模块只发原始观测；聚合与持久化都在宿主侧完成，模块拿不到 DB。
    struct HistoryBucket {
        qint64 bucketMs = 0;      // 按 minute 对齐的时间戳
        double sum = 0;
        double low = 0;
        double high = 0;
        int count = 0;
    };
    // 把一条观测并入当前分钟桶。返回 false 表示样本无效或库未打开。
    bool addHistorySample(qint64 observedAtMs, double value);

    // 直接写入一个已聚合的桶（恢复备份用）。
    // 与 addHistorySample 的区别：不重新聚合，保留原 sum/low/high/count。
    bool restoreHistoryBucket(const HistoryBucket &bucket);
    // 全部原始分钟桶（v3 完整快照用），不做 365 天/60 秒截断。
    QVector<HistoryBucket> allHistoryBuckets() const;
    int historyBucketCount() const;
    QVector<HistoryBucket> historyBuckets(int offset, int limit) const;
    // 按 [now - span, now] 取聚合序列，stepMs 为分组宽度。
    QVector<HistoryBucket> historySeries(qint64 nowMs, qint64 spanMs, qint64 stepMs) const;
    // 清理早于 nowMs - retentionMs 的桶。
    int pruneHistory(qint64 nowMs, qint64 retentionMs);
    // 审计入口：只在本用户库内可写，管理员也读不到他人审计。
    // 返回 nullptr 表示库未打开。
    class AuditLog *audit();

    // 旧明文 JSON 是否已迁移（供界面区分"还没导入"与"没有历史"）。
    bool legacyHistoryMigrated() const;
    bool markLegacyHistoryMigrated();

    // 跨用户拒绝：用 A 的会话打开 B 的库必须失败。
    // 返回 false 表示被拒绝（这正是期望行为）。
    bool openForeign(const QString &userId, const QByteArray &dbKey);

    QString databasePathFor(const QString &userId) const;
    // 当前打开用户库的绝对路径；未打开返回空。仅宿主内部用于下发只读授权。
    // D-03 核对结论：只读直连**已实现**，不在本类 —— HyperVisor 侧
    // hypervisor/HypervisorReadStore.cpp 的 ReadOnlyDb::open() 以
    // SQLITE_OPEN_READONLY|immutable + PRAGMA query_only=ON 打开本路径；
    // 短时授权由宿主经 HypervisorClient.cpp 的 "db.grant" 下发，查询审计在
    // HypervisorEngine.cpp（appendAudit "db.grant"）。本类只负责给出路径。
    QString databasePath() const {
        return openUserId_.isEmpty() ? QString() : databasePathFor(openUserId_);
    }
    QString cipherVersion() const;
    // 删除该用户的整个数据目录（<root>/<userId>/）。当前打开的若是该用户先关闭。
    // 返回 false 表示目录存在但无法删除；目录本就不存在视为成功。
    bool deleteUserData(const QString &userId);

    // 方案 §8.3 可携带：导出当前用户 L0（测量 + 模块记录），JSON 结构。
    // 只含本人数据；不含 audit、凭据、KV 或他人记录。
    QJsonObject exportL0() const;

private:
    bool checkCipherMajor(const QString &currentMajor);
    // 方案 §3.4：对 samples/measurements/readings 建 BEFORE INSERT/UPDATE/DELETE
    // 触发器（RAISE(ABORT,'legacy_table_readonly')）。表不存在（已 DROP）时跳过。
    // DELETE 例外：宿主自己的「删除我的数据」/保留期清理要能删，
    // 通过 legacy_maintenance 表的显式授权行放行（一次性、同事务、不落盘）。
    bool installLegacyReadonlyTriggers();
    bool legacyTableExists(const QString &table) const;
    // 打开/关闭 legacy 表的 DELETE 维护窗口。必须在调用方的事务内成对使用，
    // 这样进程崩溃时授权行随事务回滚，不会留下"旧表可删"的持久后门。
    bool setLegacyMaintenanceMode(bool enable);
    // 方案 §3.2：appendModuleRecord 内部的节流清理状态（每模块一份）。
    struct PruneState {
        int writes = 0;
        qint64 lastPruneMs = 0;
        QString instance;
    };

    QString root_;
    class AuditLog *audit_ = nullptr;
    QString openUserId_;
    SqlCipherStore *store_ = nullptr;
    bool externalWritesBlocked_ = false;
    bool legacyMigrationFailed_ = false;
    // 方案 §3.2：用户显式保留期（天）。<0 = 未设置（按记录 retention_days）。
    int userRetentionDays_ = -1;
    QHash<int, PruneState> pruneState_;
    // 第 3 条：打开被拒的明确原因（如库 schema 比本程序新）。
    // 打开失败时 store_ 已被销毁，只有它能区分「key 错」与「版本不兼容」。
    QString openErrorCode_;
};

}  // namespace security
