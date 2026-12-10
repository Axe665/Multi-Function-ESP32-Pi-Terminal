#include "security/UserDatabase.h"
#include "security/AuditLog.h"

#include <QStringList>

#include <cmath>
#include <algorithm>

#include "security/SqlCipherStore.h"

#include <QDateTime>
#include <QStorageInfo>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

#include <sqlite3.h>

namespace security {


namespace {

// 不放 AppLocalDataLocation：那是 ModuleManager::dataDirectory() 交给模块的目录。
QString defaultRoot() {
    const QString override = qEnvironmentVariable("ORANGE_PI_USER_DB_ROOT").trimmed();
    if (!override.isEmpty()) return override;
    // 方案 §4.4：用户库固定在 /var/lib/orange-pi-terminal/users，
    // HyperVisor 通过 systemd BindReadOnlyPaths 只读挂载。
    const QString systemRoot = QStringLiteral("/var/lib/orange-pi-terminal/users");
    if (QFileInfo(systemRoot).isDir() && QFileInfo(systemRoot).isWritable()) return systemRoot;
    // 开发机/未完成系统级部署时回退；生产路径以 /var/lib 为准。
    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
        + QStringLiteral("/users");
}

// schema 版本随库文件走，便于将来迁移时不猜兼容。
// v5：新增 legacy_maintenance 表（旧三表只读兼容期的 DELETE 维护授权），
// 并对 samples/measurements/readings 建只读触发器（方案 §3.4）。
constexpr int kSchemaVersion = 5;

// 方案 §3.2「retention_days 是端内原始数据保留期」：pruneModuleRecords 必须
// 有调用方，否则过期数据会一直堆在库里。节流口径：每模块每 100 次写入或
// 10 分钟清理一次（两次清理之间不会每个 INSERT 都扫一遍表）。
constexpr int kPruneWriteBatch = 100;
constexpr qint64 kPruneIntervalMs = 10LL * 60 * 1000;
// 旧三表只读兼容期的 DROP 标记（迁移时间）与"待 VACUUM"标记。
constexpr auto kVacuumPendingKey = "vacuum_pending";

const char *kSchema = R"SQL(
CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS samples(
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    received_at_ms INTEGER NOT NULL,
    sample_seq INTEGER NOT NULL,
    device_id TEXT NOT NULL,
    temperature_c REAL,
    humidity_rh REAL,
    pressure_hpa REAL,
    light_lux REAL,
    battery_v REAL,
    battery_pct INTEGER,
    -- 报告 §12.1：来源必须可区分，避免手工录入与设备读数重复。
    source TEXT NOT NULL DEFAULT 'unknown',
    valid INTEGER NOT NULL DEFAULT 1,
    invalid_reason TEXT
);
CREATE INDEX IF NOT EXISTS samples_by_time ON samples(received_at_ms);
-- 血压读数（报告 §12）：单独一张表，字段与项目记录 schema 对齐。
-- 缺失值一律 NULL，不用 0 伪装；invalid 行保留但标注原因。
CREATE TABLE IF NOT EXISTS readings(
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    received_at_ms INTEGER NOT NULL,
    measured_at_ms INTEGER,
    source TEXT NOT NULL DEFAULT 'unknown',
    device_id TEXT NOT NULL,
    device_model TEXT,
    metric TEXT NOT NULL,
    value REAL,
    unit TEXT,
    valid INTEGER NOT NULL DEFAULT 1,
    invalid_reason TEXT
);
CREATE INDEX IF NOT EXISTS readings_by_time ON readings(received_at_ms);
-- 一次测量（报告 §12.1）：收缩压/舒张压/脉搏作为一条记录，共享来源与时间。
-- 缺失指标一律 NULL，不用 0 伪造。
CREATE TABLE IF NOT EXISTS measurements(
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    received_at_ms INTEGER NOT NULL,
    measured_at_ms INTEGER,
    source TEXT NOT NULL DEFAULT 'unknown',
    device_id TEXT NOT NULL,
    device_model TEXT,
    unit TEXT,
    systolic REAL,
    diastolic REAL,
    pulse REAL,
    valid INTEGER NOT NULL DEFAULT 1,
    invalid_reason TEXT
);
CREATE INDEX IF NOT EXISTS measurements_by_time ON measurements(received_at_ms);
-- v3 通用记录表（P1）：旧三表保留只读，新模块只写这里。
-- 实测 bundled SQLCipher 3.15.2 没有 JSON1，查询在 C++ 侧解析 payload；
-- source 是宿主元数据，不放进 payload（避免模块伪造来源）。
CREATE TABLE IF NOT EXISTS module_records(
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    module_id INTEGER NOT NULL,
    instance TEXT NOT NULL,
    record TEXT NOT NULL,
    kind TEXT NOT NULL,
    schema_version INTEGER NOT NULL,
    retention_days INTEGER NOT NULL DEFAULT 365,
    recorded_at INTEGER NOT NULL,
    received_at INTEGER NOT NULL,
    source TEXT NOT NULL DEFAULT 'unknown',
    payload TEXT NOT NULL,
    valid INTEGER NOT NULL DEFAULT 1
);
CREATE INDEX IF NOT EXISTS module_records_scope
    ON module_records(module_id, record, recorded_at DESC);
CREATE INDEX IF NOT EXISTS module_records_time ON module_records(recorded_at);
CREATE INDEX IF NOT EXISTS module_records_instance
    ON module_records(module_id, instance, record, recorded_at DESC);
-- 摘要查询按 (module_id, instance, record) 取 MAX(id)；这条索引让 SQLite 直接
-- 反向扫索引取每组最大 id，不再全表扫 + 临时分组。
CREATE INDEX IF NOT EXISTS module_records_latest
    ON module_records(module_id, instance, record, id);
-- 模块页的键值存储（报告 §6.1）：QML 拿不到 DB，只能通过 ModuleStore 门面
-- 读写自己这一格。作用域 = module_id + instance，随用户库加密。
CREATE TABLE IF NOT EXISTS module_kv(
    module_id INTEGER NOT NULL,
    instance TEXT NOT NULL,
    kv_key TEXT NOT NULL,
    kv_value BLOB NOT NULL,
    updated_at_ms INTEGER NOT NULL,
    PRIMARY KEY(module_id, instance, kv_key)
);
-- 模块历史的可信聚合（替代模块侧明文 JSON，报告 §6.1）。
-- 一条记录 = 一个按分钟对齐的桶；模块只发原始观测，聚合在宿主完成。
CREATE TABLE IF NOT EXISTS module_history(
    bucket_ms INTEGER PRIMARY KEY,
    sum_value REAL NOT NULL,
    low_value REAL NOT NULL,
    high_value REAL NOT NULL,
    sample_count INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS module_history_by_time ON module_history(bucket_ms);
-- 审计（报告 §3.2）：只记动作与结果，不记任何值。
-- 禁止此表出现 PIN、token、卡号、健康数值；写入侧有白名单校验。
CREATE TABLE IF NOT EXISTS audit(
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    at_ms INTEGER NOT NULL,
    actor TEXT NOT NULL,
    action TEXT NOT NULL,
    target TEXT NOT NULL,
    result TEXT NOT NULL
);
CREATE INDEX IF NOT EXISTS audit_by_time ON audit(at_ms);
-- 模块设备绑定（设备绑定功能 §2.1）。用户隔离：A 用户的库里只出现 A 绑过
-- 的设备。device_uid 是模块指纹（32 hex），不存明文 MAC。
CREATE TABLE IF NOT EXISTS bound_devices(
    device_uid     TEXT PRIMARY KEY,
    module_id      INTEGER NOT NULL,
    module_instance TEXT NOT NULL DEFAULT '',
    label          TEXT NOT NULL DEFAULT '',
    first_bound_by TEXT NOT NULL,
    bound_at_ms    INTEGER NOT NULL,
    last_seen_ms   INTEGER NOT NULL DEFAULT 0,
    auto_connect   INTEGER NOT NULL DEFAULT 1
);
CREATE INDEX IF NOT EXISTS bound_devices_seen ON bound_devices(last_seen_ms);
-- 方案 §3.4：旧三表 30 天只读兼容期的维护授权表。
-- 正常运行时旧表上有 BEFORE INSERT/UPDATE 无条件拒绝的触发器；DELETE 也拒绝，
-- 只在本表存在 scope='delete' 行时放行。宿主自己的「删除我的数据」/保留期清理
-- 在**自己的事务内**插入该行，提交或回滚后行即消失，不会留下持久后门。
CREATE TABLE IF NOT EXISTS legacy_maintenance(scope TEXT PRIMARY KEY);
-- 建议历史（v2.3）：用户库是唯一权威库。设备聚合库的 advice 表停写，
-- 只为「夜间未登录」保留暂存；宿主登录后把暂存迁到这里。
-- source 是 rule/model/api；rule_id/metric 供宿主 10 分钟去重与 QML 展示。
CREATE TABLE IF NOT EXISTS advice(
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    module_id INTEGER NOT NULL,
    instance TEXT NOT NULL DEFAULT '',
    text TEXT NOT NULL,
    risk TEXT NOT NULL,
    confidence REAL NOT NULL,
    created_at INTEGER NOT NULL,
    source TEXT NOT NULL DEFAULT 'rule',
    rule_id TEXT NOT NULL DEFAULT '',
    metric TEXT NOT NULL DEFAULT ''
);
CREATE INDEX IF NOT EXISTS advice_by_time ON advice(created_at);
CREATE INDEX IF NOT EXISTS advice_dedup ON advice(rule_id, metric, created_at);
)SQL";

}  // namespace

UserDatabase::UserDatabase(QString root) : root_(root.isEmpty() ? defaultRoot() : std::move(root)) {}

UserDatabase::~UserDatabase() {
    // 必须显式 close：audit_ 持有 store_ 的裸指针，
    // 先析构 store_ 会让 AuditLog 悬空（实测 SIGSEGV）。
    close();
}

QJsonObject UserDatabase::exportL0() const
{
    if (!isOpen()) return {};
    QJsonArray measurements;
    // 方案 §8.3：导出有上限，必须在返回值里声明是否截断，UI 才能提示。
    const QVector<Measurement> measurementRows = queryMeasurements(5001);
    const bool truncatedMeasurements = measurementRows.size() > 5000;
    for (const Measurement &measurement : measurementRows.mid(0, 5000)) {
        QJsonObject row{{QStringLiteral("received_at_ms"),
                         static_cast<double>(measurement.receivedAtMs)},
                        {QStringLiteral("measured_at_ms"),
                         static_cast<double>(measurement.measuredAtMs)},
                        {QStringLiteral("source"), measurement.source},
                        {QStringLiteral("device_id"), measurement.deviceId},
                        {QStringLiteral("device_model"), measurement.deviceModel},
                        {QStringLiteral("unit"), measurement.unit},
                        {QStringLiteral("valid"), measurement.valid}};
        if (measurement.hasSystolic) row.insert(QStringLiteral("systolic"), measurement.systolic);
        if (measurement.hasDiastolic) row.insert(QStringLiteral("diastolic"), measurement.diastolic);
        if (measurement.hasPulse) row.insert(QStringLiteral("pulse"), measurement.pulse);
        if (!measurement.invalidReason.isEmpty())
            row.insert(QStringLiteral("invalid_reason"), measurement.invalidReason);
        measurements.append(row);
    }
    QJsonArray records;
    const QVector<ModuleRecord> recordRows = moduleRecords(0, 5001);
    const bool truncatedRecords = recordRows.size() > 5000;
    for (const ModuleRecord &record : recordRows.mid(0, 5000)) {
        records.append(QJsonObject{
            {QStringLiteral("id"), static_cast<double>(record.id)},
            {QStringLiteral("module_id"), record.moduleId},
            {QStringLiteral("instance"), record.instance},
            {QStringLiteral("record"), record.record},
            {QStringLiteral("kind"), record.kind},
            {QStringLiteral("schema_version"), record.schemaVersion},
            {QStringLiteral("recorded_at"), static_cast<double>(record.recordedAt)},
            {QStringLiteral("received_at"), static_cast<double>(record.receivedAt)},
            {QStringLiteral("source"), record.source},
            {QStringLiteral("payload"), record.payload},
            {QStringLiteral("valid"), record.valid},
        });
    }
    return QJsonObject{
        {QStringLiteral("schema"), QStringLiteral("orpi.export.l0.v1")},
        {QStringLiteral("exported_at"), static_cast<double>(QDateTime::currentMSecsSinceEpoch())},
        {QStringLiteral("measurements"), measurements},
        {QStringLiteral("module_records"), records},
        {QStringLiteral("truncated"), truncatedMeasurements || truncatedRecords},
    };
}

QString UserDatabase::databasePathFor(const QString &userId) const {
    return root_ + QLatin1Char('/') + userId + QStringLiteral("/data.db");
}

bool UserDatabase::discardSession(const QString &userId)
{
    if (userId.isEmpty()) return false;
    // 与 openForSession 同一套字符白名单：删目录比开库更不能容忍路径穿越。
    for (const QChar c : userId) {
        if (!(c.isLetterOrNumber() && c.unicode() < 128)) return false;
    }
    close();
    const QString dir = root_ + QLatin1Char('/') + userId;
    QDir target(dir);
    if (!target.exists()) return false;
    return target.removeRecursively();
}

bool UserDatabase::openForSession(const QString &userId, const QByteArray &dbKey) {
    close();
    // 第 3 条：上一次打开失败的明确原因（schema 版本不兼容等）不能残留到这次。
    openErrorCode_.clear();
    // userId 不透明且由服务端给定；仍做一次字符集检查，防止路径穿越。
    if (userId.isEmpty()) return false;
    for (const QChar c : userId) {
        if (!(c.isLetterOrNumber() && c.unicode() < 128)) return false;
    }
    const QString path = databasePathFor(userId);
    QDir().mkpath(QFileInfo(path).absolutePath());

    store_ = new SqlCipherStore;
    if (!store_->open(path, dbKey)) {
        qWarning("user database open failed: %s (%s)", qPrintable(path),
                 qPrintable(store_->lastError()));
        delete store_;
        store_ = nullptr;
        return false;
    }
    if (!store_->exec(QString::fromLatin1(kSchema))) {
        qWarning("user database schema failed: %s (%s)", qPrintable(path),
                 qPrintable(store_->lastError()));
        close();
        return false;
    }
    // 第 3 条（P2）：schema 版本必须「先读后写」。
    // 原实现每次 open 都无条件 INSERT OR REPLACE meta('schema_version','2')：
    // 旧版本程序打开新库会把版本号改回去，后续升级再也判断不出真实结构。
    // 这里先读；库版本高于本程序支持的上限就拒绝打开（不能猜未来结构），
    // 只有 stored <= kSchemaVersion 时才写入本程序的版本。
    {
        QString storedText;
        void *versionStmt = nullptr;
        if (!store_->prepare(QStringLiteral(
                "SELECT value FROM meta WHERE key='schema_version'"), &versionStmt)) {
            qWarning("user database schema version probe failed: %s (%s)",
                     qPrintable(path), qPrintable(store_->lastError()));
            close();
            return false;
        }
        if (store_->step(versionStmt)) storedText = store_->columnText(versionStmt, 0);
        store_->finalize(versionStmt);
        bool parseOk = false;
        const int stored = storedText.trimmed().toInt(&parseOk);
        if (!storedText.isEmpty() && !parseOk) {
            // 版本号读不懂时同样失败关闭：猜一个版本去写库比拒绝更危险。
            qWarning("user database schema version is unreadable ('%s'): %s",
                     qPrintable(storedText), qPrintable(path));
            openErrorCode_ = QStringLiteral("SCHEMA_VERSION_INVALID");
            close();
            return false;
        }
        if (stored > kSchemaVersion) {
            qWarning("user database schema is newer than this build: %s (stored=%d supported=%d)",
                     qPrintable(path), stored, kSchemaVersion);
            openErrorCode_ = QStringLiteral("SCHEMA_NEWER_THAN_BUILD");
            close();
            return false;
        }
        if (stored < kSchemaVersion
            && !store_->exec(QStringLiteral(
                   "INSERT OR REPLACE INTO meta(key, value) VALUES('schema_version', '%1')")
                   .arg(kSchemaVersion))) {
            close();
            return false;
        }
    }
    // P1 开发期表结构演进：旧 P1 库可能没有 source/retention_days。
    // 只做 ADD COLUMN，不删数据；新库由 kSchema 一次建好。
    {
        bool hasSource = false;
        bool hasRetention = false;
        void *columns = nullptr;
        if (store_->prepare(QStringLiteral("PRAGMA table_info(module_records)"), &columns)) {
            while (store_->step(columns)) {
                const QString name = store_->columnText(columns, 1);
                if (name == QLatin1String("source")) hasSource = true;
                if (name == QLatin1String("retention_days")) hasRetention = true;
            }
            store_->finalize(columns);
        }
        if (!hasSource)
            store_->exec(QStringLiteral("ALTER TABLE module_records ADD COLUMN source TEXT NOT NULL DEFAULT 'unknown'"));
        if (!hasRetention)
            store_->exec(QStringLiteral("ALTER TABLE module_records ADD COLUMN retention_days INTEGER NOT NULL DEFAULT 365"));
    }
    // v4：bound_devices 增加 module_instance。绑定表按指纹做主键、会话按实例名
    // 做键，缺这一列时登录后无法只凭绑定记录找回会话，自动重连就无从谈起。
    {
        bool hasModuleInstance = false;
        void *columns = nullptr;
        if (store_->prepare(QStringLiteral("PRAGMA table_info(bound_devices)"), &columns)) {
            while (store_->step(columns)) {
                if (store_->columnText(columns, 1) == QLatin1String("module_instance"))
                    hasModuleInstance = true;
            }
            store_->finalize(columns);
        }
        if (!hasModuleInstance)
            store_->exec(QStringLiteral(
                "ALTER TABLE bound_devices ADD COLUMN module_instance TEXT NOT NULL DEFAULT ''"));
    }
    // 锁定的 SQLCipher 大版本（§0.1：DB 不跨大版本互换）；schema 版本已在上面读写过。
    const QString cipher = store_->cipherVersion();
    if (!cipher.isEmpty()) {
        const QString major = cipher.section(QLatin1Char(' '), 0, 0).section(QLatin1Char('.'), 0, 0);
        // 已有库记着别的大版本就必须拒绝打开：4.x 与 3.x 的默认 KDF 参数不同，
        // 强行打开会得到乱码而不是错误，比失败更危险。
        if (!checkCipherMajor(major)) {
            close();
            return false;
        }
        store_->exec(QStringLiteral("INSERT OR IGNORE INTO meta(key, value) VALUES('cipher_version', '%1')")
                         .arg(major));
    }
    openUserId_ = userId;
    // v5：切用户后清空节流状态（写入计数属于上一个打开的库）。
    pruneState_.clear();
    // P1：首次打开时把旧三表幂等复制到 module_records。失败不阻塞登录，
    // 但会留下 warning；旧表本身仍然可读，不会丢数据。
    if (!migrateLegacyRecords()) {
        legacyMigrationFailed_ = true;
        qWarning("legacy module_records migration failed for %s", qPrintable(userId));
        // 方案 §3.4：迁移失败不阻塞登录，但必须留审计（不记数据值）。
        // 注意：openForSession 里 audit_ 通常还是空的（close() 会销毁它，只有
        // audit() 会懒创建）。这里显式调 audit() 而不是读成员，否则这行是死代码，
        // 审计只会由 SessionManager::openDatabase 兜底记一次。
        if (auto *log = audit(); log)
            log->record(userId, security::AuditAction::MigrateData,
                        QStringLiteral("legacy_module_records"),
                        QStringLiteral("failed"));
    }
    // 方案 §3.4：迁移后旧三表只读。迁移本身只 SELECT 旧表，所以放在迁移之后
    // 建触发器也不会挡住它；表已被 DROP 时跳过（触发器随表一起没了）。
    if (!installLegacyReadonlyTriggers())
        qWarning("legacy tables readonly triggers incomplete for %s", qPrintable(userId));
    // 方案 §3.4：迁移满 30 天后删除旧三表（只读兼容期结束）。
    const int dropped = pruneLegacyTables(QDateTime::currentMSecsSinceEpoch());
    if (dropped > 0)
        qInfo("legacy tables dropped for %s: %d", qPrintable(userId), dropped);
    // 方案 §3.2：登录成功后一次性清理模块记录（用户显式设置过保留期才执行；
    // 默认口径"按记录自带 retention_days"由写入路径节流执行，见
    // pruneModuleRecordsIfDue / appendModuleRecord）。登录后是唯一能确定
    // "现在没有任何模块在写"的时点，适合做全库清理。
    const int pruned = pruneModuleRecordsIfDue(true);
    if (pruned > 0) qInfo("module_records pruned for %s: %d", qPrintable(userId), pruned);
    // 上一次「删除我的数据」只提交了删除事务，VACUUM 被延后到这里（空闲时）。
    vacuumIfPending();
    return true;
}

bool UserDatabase::checkCipherMajor(const QString &currentMajor) {
    if (currentMajor.isEmpty()) return true;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral("SELECT value FROM meta WHERE key='cipher_version'"), &stmt))
        return true;   // 新库还没有这条记录
    bool ok = true;
    if (store_->step(stmt)) {
        const QString stored = store_->columnText(stmt, 0).section(QLatin1Char('.'), 0, 0);
        // 只比较大版本；小版本差异由 SQLCipher 自己兼容。
        if (!stored.isEmpty() && stored != currentMajor) ok = false;
    }
    store_->finalize(stmt);
    return ok;
}

void UserDatabase::close() {
    delete audit_;
    audit_ = nullptr;
    delete store_;
    store_ = nullptr;
    openUserId_.clear();
    externalWritesBlocked_ = false;
    // 节流清理状态属于"上一个打开的库"，不能带到下一个用户。
    pruneState_.clear();
}

bool UserDatabase::deleteUserData(const QString &userId) {
    if (userId.isEmpty()) return false;
    // userId 会拼进路径：与 openForSession 用同一套字符白名单。
    for (const QChar c : userId)
        if (!(c.isLetterOrNumber() || c == QLatin1Char('-') || c == QLatin1Char('_')))
            return false;
    if (isOpen() && openUserId_ == userId) close();
    QDir dir(root_ + QLatin1Char('/') + userId);
    if (!dir.exists()) return true;
    return dir.removeRecursively();
}

bool UserDatabase::isOpen() const { return store_ && store_->isOpen(); }

QString UserDatabase::errorCode() const {
    // 第 3 条：库比程序新这类「打开被拒」的原因必须能被调用方看到，
    // 否则只会得到 STORAGE_UNAVAILABLE，排查时分不清「key 错」和「库太新」。
    if (!openErrorCode_.isEmpty()) return openErrorCode_;
    return store_ ? store_->errorCode() : QString::fromLatin1(StorageCode::Unavailable);
}

bool UserDatabase::legacyTableExists(const QString &table) const
{
    if (!isOpen() || table.isEmpty()) return false;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?"), &stmt))
        return false;
    store_->bindText(stmt, 1, table);
    const bool exists = store_->step(stmt);
    store_->finalize(stmt);
    return exists;
}

bool UserDatabase::legacyTablesPresent() const
{
    return legacyTableExists(QStringLiteral("samples"))
        || legacyTableExists(QStringLiteral("measurements"))
        || legacyTableExists(QStringLiteral("readings"));
}

bool UserDatabase::installLegacyReadonlyTriggers()
{
    if (!isOpen()) return false;
    // 方案 §3.4「旧表保留 30 天只读」：兼容期内旧三表只允许 SELECT。
    //   INSERT/UPDATE —— 无条件拒绝（v3 起不再有"旧表写入"的合法路径）；
    //   DELETE       —— 也拒绝，但宿主自己的「删除我的数据」/保留期清理要能删，
    //                   通过 legacy_maintenance 的授权行放行（见 setLegacyMaintenanceMode）。
    // 每个触发器都用 IF NOT EXISTS：每次登录都会跑，必须幂等。
    static const struct LegacyTrigger {
        const char *table;
        const char *event;
        const char *guardScope;   // 空 = 无条件拒绝
    } triggers[] = {
        {"samples", "INSERT", ""},
        {"samples", "UPDATE", ""},
        {"samples", "DELETE", "delete"},
        {"measurements", "INSERT", ""},
        {"measurements", "UPDATE", ""},
        {"measurements", "DELETE", "delete"},
        {"readings", "INSERT", ""},
        {"readings", "UPDATE", ""},
        {"readings", "DELETE", "delete"},
    };
    bool ok = true;
    for (const LegacyTrigger &trigger : triggers) {
        const QString table = QString::fromLatin1(trigger.table);
        // 表已被 30 天 DROP 掉时跳过：CREATE TRIGGER 指向不存在的表会直接报错，
        // 而 openForSession 会把这种失败当成"用户库打不开"，变成登录失败。
        if (!legacyTableExists(table)) continue;
        const QString event = QString::fromLatin1(trigger.event);
        const QString name = QStringLiteral("legacy_readonly_%1_%2")
                                 .arg(table, event.toLower());
        QString sql = QStringLiteral("CREATE TRIGGER IF NOT EXISTS %1 BEFORE %2 ON %3 ")
                          .arg(name, event, table);
        if (trigger.guardScope && *trigger.guardScope) {
            sql += QStringLiteral("WHEN NOT EXISTS(SELECT 1 FROM legacy_maintenance"
                                  " WHERE scope='%1') ")
                       .arg(QLatin1String(trigger.guardScope));
        }
        sql += QStringLiteral("BEGIN SELECT RAISE(ABORT,'legacy_table_readonly'); END;");
        if (!store_->exec(sql)) {
            qWarning("legacy readonly trigger failed (%s %s): %s", trigger.table,
                     trigger.event, qPrintable(store_->lastError()));
            ok = false;
        }
    }
    return ok;
}

bool UserDatabase::setLegacyMaintenanceMode(bool enable)
{
    if (!isOpen()) return false;
    if (enable)
        return store_->exec(QStringLiteral(
            "INSERT OR REPLACE INTO legacy_maintenance(scope) VALUES('delete')"));
    return store_->exec(QStringLiteral(
        "DELETE FROM legacy_maintenance WHERE scope='delete'"));
}

int UserDatabase::pruneModuleRecordsIfDue(bool forceAll)
{
    if (!isOpen() || externalWritesBlocked_) return 0;
    // 方案 §8.3：用户选「永久保留」时任何自动清理都不许删他的数据。
    if (userRetentionDays_ == 0) return 0;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (forceAll) {
        // 登录成功后一次性清理。只在**用户显式设置过保留期**（>0）时执行：
        // 默认口径（-1）是按每条记录自带的 retention_days，交给写入路径节流执行，
        // 不能在登录瞬间拿"记录自带 365 天"去扫一遍全库 —— 那会在迁移刚完成的
        // 同一秒把历史数据删掉（迁移 + 立即桶清理），也会让"永久保留"失效。
        if (userRetentionDays_ <= 0) return 0;
        const int removed = pruneModuleRecords(now, userRetentionDays_, 0, {});
        // 同步节流状态，避免紧接着的第一次写入又触发一次全库清理。
        for (auto it = pruneState_.begin(); it != pruneState_.end(); ++it) {
            it.value().writes = 0;
            it.value().lastPruneMs = now;
        }
        return removed;
    }
    int removed = 0;
    for (auto it = pruneState_.begin(); it != pruneState_.end(); ++it) {
        PruneState &state = it.value();
        const bool dueWrites = state.writes >= kPruneWriteBatch;
        const bool dueTime = state.lastPruneMs > 0 && now - state.lastPruneMs >= kPruneIntervalMs;
        if (!dueWrites && !dueTime) continue;
        // moduleId>0 且 instance 非空 -> 只清该模块自己的行（§3.3 跨模块隔离）；
        // moduleId=0（宿主 legacy 入口）没有模块归属，走全库按记录 retention 清理。
        removed += pruneModuleRecords(now, userRetentionDays_, it.key(), state.instance);
        state.writes = 0;
        state.lastPruneMs = now;
    }
    return removed;
}

bool UserDatabase::vacuumIfPending()
{
    if (!isOpen()) return false;
    bool pending = false;
    {
        void *stmt = nullptr;
        if (!store_->prepare(QStringLiteral("SELECT 1 FROM meta WHERE key=? AND value='1'"), &stmt))
            return false;
        store_->bindText(stmt, 1, QString::fromLatin1(kVacuumPendingKey));
        pending = store_->step(stmt);
        store_->finalize(stmt);
    }
    if (!pending) return false;
    // 方案 §8.3「可删除」：SQLCipher 的 DELETE 只把页标成 free，旧页仍在库里；
    // 持有库密钥的人（后续接手设备者）可以恢复被删记录，所以清空后要 VACUUM。
    // 但 VACUUM 会把整库重写一遍，不能放在「删除我的数据」的点击路径上冻住界面：
    // purgeUserData 只写标记，真正的重写放在这里（下次登录 / 外部显式调用）。
    if (!store_->exec(QStringLiteral("VACUUM"))) {
        // 失败就留着标记，下次打开再试；不能报告"已物理删除"。
        qWarning("user database: deferred VACUUM failed; deleted pages may remain");
        return false;
    }
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral("DELETE FROM meta WHERE key=?"), &stmt)) return true;
    store_->bindText(stmt, 1, QString::fromLatin1(kVacuumPendingKey));
    store_->step(stmt);
    store_->finalize(stmt);
    return true;
}

bool UserDatabase::appendSample(const SensorSample &sample) {
    if (storageLow()) return false;
    if (!isOpen() || externalWritesBlocked_) return false;
    // 归属由打开的会话决定，不接受 sample 里自报的 userId（本类没有这个字段）。
    //
    // 方案 §3.4：samples 已是只读兼容表（BEFORE INSERT/UPDATE/DELETE 触发器
    // RAISE(ABORT)），这里转成内置 legacy schema 写 module_records。
    // instance 记旧 API 的 device_id（迁移行同一口径），module_id=0 表示
    // 「不属于任何模块」—— 用户手工/宿主采集的数据不该被某个模块认领。
    QJsonObject payload;
    // 缺失值必须不写字段，不能写 0：0 是有效读数。
    if (sample.hasTemperature) payload.insert(QStringLiteral("temperature_c"), sample.temperatureC);
    if (sample.hasHumidity) payload.insert(QStringLiteral("humidity_rh"), sample.humidityRh);
    if (sample.hasPressure) payload.insert(QStringLiteral("pressure_hpa"), sample.pressureHpa);
    if (sample.hasLight) payload.insert(QStringLiteral("light_lux"), sample.lightLux);
    if (sample.hasBatteryV) payload.insert(QStringLiteral("battery_v"), sample.batteryV);
    if (sample.hasBatteryPct) payload.insert(QStringLiteral("battery_pct"), sample.batteryPct);
    if (payload.isEmpty()) return false;

    // 来源与有效性：缺失时写 unknown/invalid，不猜成设备自动读数。
    const char *sourceName = "unknown";
    switch (sample.source) {
    case SampleSource::DeviceAuto: sourceName = "device.auto"; break;
    case SampleSource::DeviceManual: sourceName = "device.manual"; break;
    case SampleSource::UserEntry: sourceName = "user.entry"; break;
    case SampleSource::Unknown: break;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 received = sample.receivedAtMs > 0 ? sample.receivedAtMs : now;
    const QString instance = sample.deviceId.isEmpty() ? QStringLiteral("legacy") : sample.deviceId;
    return appendModuleRecord(0, instance, QStringLiteral("sample.environment"),
                              QStringLiteral("sample"), 1, 365, received, received,
                              QString::fromLatin1(sourceName), payload, sample.valid, nullptr);
}

bool UserDatabase::setModuleValue(int moduleId, const QString &instance, const QString &key,
                                  const QByteArray &encodedValue) {
    if (storageLow()) return false;
    if (!isOpen() || externalWritesBlocked_ || instance.isEmpty() || key.isEmpty()) return false;
    // 单值上限：模块页不是文件系统，禁止塞大块数据。
    if (encodedValue.size() > 64 * 1024) return false;

    void *stmt = nullptr;
    // SQLCipher 3.4.1 基于 SQLite 3.15.2，不支持 UPSERT，先删后插。
    if (!store_->prepare(QStringLiteral(
            "INSERT OR REPLACE INTO module_kv(module_id, instance, kv_key, kv_value,"
            " updated_at_ms) VALUES(?,?,?,?,?)"), &stmt))
        return false;
    store_->bindInt(stmt, 1, moduleId);
    store_->bindText(stmt, 2, instance);
    store_->bindText(stmt, 3, key);
    struct Blob {
        static bool apply(void *statement, int index, const QByteArray &value) {
            return sqlite3_bind_blob(static_cast<sqlite3_stmt *>(statement), index,
                                     value.constData(), value.size(), SQLITE_TRANSIENT)
                == SQLITE_OK;
        }
    };
    if (!Blob::apply(stmt, 4, encodedValue)) { store_->finalize(stmt); return false; }
    store_->bindInt(stmt, 5, QDateTime::currentMSecsSinceEpoch());
    const bool ok = !store_->step(stmt) && store_->lastSqliteCode() == 101;
    store_->finalize(stmt);
    return ok;
}

QByteArray UserDatabase::moduleValue(int moduleId, const QString &instance,
                                     const QString &key) const {
    if (!isOpen() || instance.isEmpty() || key.isEmpty()) return {};
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "SELECT kv_value FROM module_kv WHERE module_id=? AND instance=? AND kv_key=?"),
            &stmt))
        return {};
    store_->bindInt(stmt, 1, moduleId);
    store_->bindText(stmt, 2, instance);
    store_->bindText(stmt, 3, key);
    QByteArray out;
    if (store_->step(stmt)) {
        auto *raw = static_cast<sqlite3_stmt *>(stmt);
        const auto *blob = static_cast<const char *>(sqlite3_column_blob(raw, 0));
        const int bytes = sqlite3_column_bytes(raw, 0);
        if (blob && bytes > 0) out = QByteArray(blob, bytes);
    }
    store_->finalize(stmt);
    return out;
}

bool UserDatabase::removeModuleValue(int moduleId, const QString &instance,
                                     const QString &key) {
    if (!isOpen() || externalWritesBlocked_) return false;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "DELETE FROM module_kv WHERE module_id=? AND instance=? AND kv_key=?"), &stmt))
        return false;
    store_->bindInt(stmt, 1, moduleId);
    store_->bindText(stmt, 2, instance);
    store_->bindText(stmt, 3, key);
    const bool ok = !store_->step(stmt) && store_->lastSqliteCode() == 101;
    store_->finalize(stmt);
    return ok;
}

QStringList UserDatabase::moduleKeys(int moduleId, const QString &instance) const {
    QStringList keys;
    if (!isOpen()) return keys;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "SELECT kv_key FROM module_kv WHERE module_id=? AND instance=? ORDER BY kv_key"),
            &stmt))
        return keys;
    store_->bindInt(stmt, 1, moduleId);
    store_->bindText(stmt, 2, instance);
    while (store_->step(stmt)) keys.append(store_->columnText(stmt, 0));
    store_->finalize(stmt);
    return keys;
}

bool UserDatabase::clearModuleValues(int moduleId, const QString &instance) {
    if (!isOpen() || externalWritesBlocked_) return false;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "DELETE FROM module_kv WHERE module_id=? AND instance=?"), &stmt))
        return false;
    store_->bindInt(stmt, 1, moduleId);
    store_->bindText(stmt, 2, instance);
    const bool ok = !store_->step(stmt) && store_->lastSqliteCode() == 101;
    store_->finalize(stmt);
    return ok;
}

bool UserDatabase::appendDeviceReading(double value, const QString &unit,
                                       const QString &deviceModel, const QString &source,
                                       const QString &deviceId) {
    if (!isOpen() || externalWritesBlocked_) return false;
    // 设备读数只允许这两个来源；user.entry 必须走 appendManualReading，
    // 否则界面无法区分"设备测的"与"人填的"（报告 §12.1）。
    const QString normalized =
        source == QLatin1String("device.manual") ? QStringLiteral("device.manual")
                                                 : QStringLiteral("device.auto");

    // 方案 §3.4：readings 只读兼容，转写 module_records（reading.generic）。
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QJsonObject payload;
    payload.insert(QStringLiteral("metric"), QStringLiteral("pressure"));
    payload.insert(QStringLiteral("value"), value);
    if (!unit.isEmpty()) payload.insert(QStringLiteral("unit"), unit);
    if (!deviceModel.isEmpty()) payload.insert(QStringLiteral("device_model"), deviceModel);
    payload.insert(QStringLiteral("measured_at"), static_cast<double>(now));
    const QString instance = deviceId.isEmpty() ? QStringLiteral("device") : deviceId;
    return appendModuleRecord(0, instance, QStringLiteral("reading.generic"),
                              QStringLiteral("reading"), 1, 365, now, now, normalized, payload,
                              true, nullptr);
}

bool UserDatabase::appendMeasurement(const Measurement &measurement) {
    if (storageLow()) return false;
    if (!isOpen() || externalWritesBlocked_) return false;
    // 至少一个指标才值得存；空测量一律拒绝，不造记录。
    if (!measurement.hasSystolic && !measurement.hasDiastolic && !measurement.hasPulse)
        return false;

    // 方案 §3.4：measurements 已是只读兼容表，转写 module_records。
    // 缺失指标不写字段（不写 0）：0 会被误读为一次真实测量。
    QJsonObject payload;
    if (measurement.hasSystolic) payload.insert(QStringLiteral("systolic"), measurement.systolic);
    if (measurement.hasDiastolic) payload.insert(QStringLiteral("diastolic"), measurement.diastolic);
    if (measurement.hasPulse) payload.insert(QStringLiteral("pulse"), measurement.pulse);
    if (!measurement.unit.isEmpty()) payload.insert(QStringLiteral("unit"), measurement.unit);
    if (!measurement.deviceModel.isEmpty())
        payload.insert(QStringLiteral("device_model"), measurement.deviceModel);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 received = measurement.receivedAtMs > 0 ? measurement.receivedAtMs : now;
    const qint64 recorded = measurement.measuredAtMs > 0 ? measurement.measuredAtMs : received;
    payload.insert(QStringLiteral("measured_at"), static_cast<double>(recorded));
    const QString source = measurement.source.isEmpty()
        ? QStringLiteral("unknown") : measurement.source;
    const QString instance = measurement.deviceId.isEmpty()
        ? QStringLiteral("legacy") : measurement.deviceId;
    return appendModuleRecord(0, instance, QStringLiteral("measurement.blood_pressure"),
                              QStringLiteral("measurement"), 1, 365, recorded, received, source,
                              payload, measurement.valid, nullptr);
}

QVector<UserDatabase::Measurement> UserDatabase::queryMeasurements(int limit) const {
    QVector<Measurement> out;
    if (!isOpen() || limit <= 0) return out;
    const int bounded = limit > 200 ? 200 : limit;

    void *stmt = nullptr;
    // 旧表 30 天后会被 DROP：prepare 失败只表示"没有旧表"，不能当成"没有数据"
    // 直接 return，否则 DROP 之后历史全部消失。
    if (store_->prepare(QStringLiteral(
            "SELECT received_at_ms, measured_at_ms, source, device_id, device_model, unit,"
            " systolic, diastolic, pulse, valid, invalid_reason FROM measurements"
            " ORDER BY received_at_ms DESC LIMIT ?"), &stmt)) {
        store_->bindInt(stmt, 1, bounded);
        while (store_->step(stmt)) {
            Measurement m;
            m.receivedAtMs = store_->columnInt(stmt, 0);
            m.measuredAtMs = store_->columnInt(stmt, 1);
            m.source = store_->columnText(stmt, 2);
            m.deviceId = store_->columnText(stmt, 3);
            m.deviceModel = store_->columnText(stmt, 4);
            m.unit = store_->columnText(stmt, 5);
            // 每列单独判 NULL：缺失与"等于 0"是两件事。
            m.hasSystolic = !store_->columnIsNull(stmt, 6);
            if (m.hasSystolic) m.systolic = store_->columnDouble(stmt, 6);
            m.hasDiastolic = !store_->columnIsNull(stmt, 7);
            if (m.hasDiastolic) m.diastolic = store_->columnDouble(stmt, 7);
            m.hasPulse = !store_->columnIsNull(stmt, 8);
            if (m.hasPulse) m.pulse = store_->columnDouble(stmt, 8);
            m.valid = store_->columnInt(stmt, 9) != 0;
            m.invalidReason = store_->columnText(stmt, 10);
            out.append(m);
        }
        store_->finalize(stmt);
    }
    // 方案 §3.4：旧表 30 天后 DROP，而新写入走 module_records（appendMeasurement
    // 已转发），所以这里必须两边都读，否则 DROP 之后"历史全部消失"。
    for (const ModuleRecord &row : queryModuleRecords(
             0, {}, QStringLiteral("measurement.blood_pressure"), -1, 0, bounded)) {
        const QVariantMap data = row.payload.toVariantMap();
        Measurement m;
        m.receivedAtMs = row.receivedAt;
        m.measuredAtMs = data.value(QStringLiteral("measured_at"),
                                    double(row.recordedAt)).toLongLong();
        m.source = row.source;
        m.deviceId = row.instance;
        m.deviceModel = data.value(QStringLiteral("device_model")).toString();
        m.unit = data.value(QStringLiteral("unit")).toString();
        m.hasSystolic = data.contains(QStringLiteral("systolic"));
        if (m.hasSystolic) m.systolic = data.value(QStringLiteral("systolic")).toDouble();
        m.hasDiastolic = data.contains(QStringLiteral("diastolic"));
        if (m.hasDiastolic) m.diastolic = data.value(QStringLiteral("diastolic")).toDouble();
        m.hasPulse = data.contains(QStringLiteral("pulse"));
        if (m.hasPulse) m.pulse = data.value(QStringLiteral("pulse")).toDouble();
        m.valid = row.valid;
        out.append(m);
    }
    // 迁移行与旧表行是同一条数据的两个副本（DROP 之前共存），按
    // (receivedAt, systolic, diastolic, pulse) 去重，避免 UI/L0 导出双份。
    std::sort(out.begin(), out.end(), [](const Measurement &a, const Measurement &b) {
        return a.receivedAtMs > b.receivedAtMs;
    });
    QVector<Measurement> deduped;
    deduped.reserve(out.size());
    for (const Measurement &measurement : out) {
        bool duplicate = false;
        for (const Measurement &kept : deduped) {
            if (kept.receivedAtMs == measurement.receivedAtMs
                && kept.hasSystolic == measurement.hasSystolic
                && kept.hasDiastolic == measurement.hasDiastolic
                && kept.hasPulse == measurement.hasPulse
                && qFuzzyCompare(kept.systolic + 1.0, measurement.systolic + 1.0)
                && qFuzzyCompare(kept.diastolic + 1.0, measurement.diastolic + 1.0)
                && qFuzzyCompare(kept.pulse + 1.0, measurement.pulse + 1.0)) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) deduped.append(measurement);
    }
    if (deduped.size() > bounded) deduped.resize(bounded);
    return deduped;
}

QVector<UserDatabase::Reading> UserDatabase::queryReadings(int limit) const {
    QVector<Reading> out;
    if (!isOpen() || limit <= 0) return out;
    const int bounded = limit > 200 ? 200 : limit;

    void *stmt = nullptr;
    if (store_->prepare(QStringLiteral(
            "SELECT received_at_ms, measured_at_ms, source, device_id, device_model,"
            " metric, value, unit, valid, invalid_reason FROM readings"
            " ORDER BY received_at_ms DESC LIMIT ?"), &stmt)) {
    store_->bindInt(stmt, 1, bounded);
    while (store_->step(stmt)) {
        Reading reading;
        reading.receivedAtMs = store_->columnInt(stmt, 0);
        reading.measuredAtMs = store_->columnInt(stmt, 1);
        reading.source = store_->columnText(stmt, 2);
        reading.deviceId = store_->columnText(stmt, 3);
        reading.deviceModel = store_->columnText(stmt, 4);
        reading.metric = store_->columnText(stmt, 5);
        // 缺失值必须是 null，不能用 0 冒充一次真实测量。
        reading.hasValue = !store_->columnIsNull(stmt, 6);
        if (reading.hasValue) reading.value = store_->columnDouble(stmt, 6);
        reading.unit = store_->columnText(stmt, 7);
        reading.valid = store_->columnInt(stmt, 8) != 0;
        reading.invalidReason = store_->columnText(stmt, 9);
        out.append(reading);
    }
    store_->finalize(stmt);
    }
    // 手工录入与迁移行都只写通用记录表（旧表 30 天后 DROP），所以这里必须一起读。
    // 不传 instance：legacy 行的 instance 是旧 device_id（迁移）或 "manual"
    // （手工录入），两者不是同一个命名空间，按 instance 收窄会漏掉迁移数据。
    for (const ModuleRecord &row : queryModuleRecords(0, {},
                                                       QStringLiteral("reading.generic"),
                                                       -1, 0, bounded)) {
        const QVariantMap data = row.payload.toVariantMap();
        Reading reading;
        reading.receivedAtMs = row.receivedAt;
        reading.measuredAtMs = row.recordedAt;
        reading.source = row.source;
        reading.deviceId = row.instance.isEmpty() ? QStringLiteral("manual") : row.instance;
        reading.deviceModel = data.value(QStringLiteral("device_model")).toString();
        reading.metric = data.value(QStringLiteral("metric")).toString();
        reading.hasValue = data.contains(QStringLiteral("value"));
        reading.value = data.value(QStringLiteral("value")).toDouble();
        reading.unit = data.value(QStringLiteral("unit")).toString();
        reading.valid = row.valid;
        out.append(reading);
    }
    // 迁移出来的历史手工行可能同时在 readings 与通用表，按 (时间, 值) 去重。
    std::sort(out.begin(), out.end(), [](const Reading &a, const Reading &b) {
        return a.receivedAtMs > b.receivedAtMs;
    });
    QVector<Reading> deduped;
    deduped.reserve(out.size());
    for (const Reading &reading : out) {
        bool duplicate = false;
        for (const Reading &kept : deduped) {
            if (kept.receivedAtMs == reading.receivedAtMs
                && kept.metric == reading.metric
                && qFuzzyCompare(kept.value + 1.0, reading.value + 1.0)) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) deduped.append(reading);
    }
    if (deduped.size() > bounded) deduped.resize(bounded);
    return deduped;
}

bool UserDatabase::appendManualReading(double value, const QString &unit,
                                        const QString &deviceModel) {
    if (!isOpen() || externalWritesBlocked_) return false;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    // 方案 §3.4：手工录入首先写通用记录表，旧表 30 天后会被 DROP。
    QJsonObject payload;
    payload.insert(QStringLiteral("metric"), QStringLiteral("pressure"));
    payload.insert(QStringLiteral("value"), value);
    if (!unit.isEmpty()) payload.insert(QStringLiteral("unit"), unit);
    if (!deviceModel.isEmpty()) payload.insert(QStringLiteral("device_model"), deviceModel);
    payload.insert(QStringLiteral("measured_at"), static_cast<double>(now));
    const bool stored = appendModuleRecord(0, QStringLiteral("manual"),
                                           QStringLiteral("reading.generic"),
                                           QStringLiteral("reading"), 1, 365, now, now,
                                           QStringLiteral("user.entry"), payload, true, nullptr);
    if (!stored) return false;
    // 不再双写 readings：双写会被增量迁移再灌回通用表，导致同一条读数两份
    // （旧表 DROP 后 UI 显示两次、L0 导出双份）。
    return true;
}

QVector<UserDatabase::Record> UserDatabase::queryRecent(int limit) const {
    QVector<Record> records;
    if (!isOpen() || limit <= 0) return records;
    // 分页上限 100（f-day1 §5）。
    const int bounded = limit > 100 ? 100 : limit;
    // 方案 §3.4：旧 samples 只读兼容（30 天后 DROP），新写入在 module_records；
    // 旧表可能已经不存在，所以先探测再查，不能把一个必然失败的 prepare 当空结果。
    if (legacyTableExists(QStringLiteral("samples"))) {
        void *stmt = nullptr;
        if (store_->prepare(QStringLiteral(
                "SELECT received_at_ms, sample_seq, device_id, temperature_c, source, valid"
                " FROM samples ORDER BY received_at_ms DESC LIMIT ?"), &stmt)) {
            store_->bindInt(stmt, 1, bounded);
            while (store_->step(stmt)) {
                Record record;
                record.receivedAtMs = store_->columnInt(stmt, 0);
                record.sampleSeq = store_->columnInt(stmt, 1);
                record.deviceId = store_->columnText(stmt, 2);
                record.hasTemperature = !store_->columnIsNull(stmt, 3);
                if (record.hasTemperature) record.temperatureC = store_->columnDouble(stmt, 3);
                // 来源回读：界面据此区分设备读数与手工录入。
                const QString source = store_->columnText(stmt, 4);
                if (source == QLatin1String("device.auto")) record.source = SampleSource::DeviceAuto;
                else if (source == QLatin1String("device.manual")) record.source = SampleSource::DeviceManual;
                else if (source == QLatin1String("user.entry")) record.source = SampleSource::UserEntry;
                record.valid = store_->columnInt(stmt, 5) != 0;
                records.append(record);
            }
            store_->finalize(stmt);
        }
    }
    // appendSample 已转发到 module_records；迁移行也是同一张表。
    for (const ModuleRecord &row : queryModuleRecords(
             0, {}, QStringLiteral("sample.environment"), -1, 0, bounded)) {
        const QVariantMap data = row.payload.toVariantMap();
        Record record;
        record.receivedAtMs = row.receivedAt;
        record.sampleSeq = data.value(QStringLiteral("sample_seq"),
                                      double(row.recordedAt)).toLongLong();
        // device_id 不是 data_schema 字段，归属记在 instance 上。
        record.deviceId = row.instance;
        record.temperatureC = data.value(QStringLiteral("temperature_c")).toDouble();
        record.hasTemperature = data.contains(QStringLiteral("temperature_c"));
        if (row.source == QLatin1String("device.auto")) record.source = SampleSource::DeviceAuto;
        else if (row.source == QLatin1String("device.manual")) record.source = SampleSource::DeviceManual;
        else if (row.source == QLatin1String("user.entry")) record.source = SampleSource::UserEntry;
        record.valid = row.valid;
        records.append(record);
    }
    // 迁移行与旧表行在 DROP 前共存，按 (receivedAt, 温度) 去重。
    std::sort(records.begin(), records.end(), [](const Record &a, const Record &b) {
        return a.receivedAtMs > b.receivedAtMs;
    });
    QVector<Record> deduped;
    deduped.reserve(records.size());
    for (const Record &record : records) {
        bool duplicate = false;
        for (const Record &kept : deduped) {
            if (kept.receivedAtMs == record.receivedAtMs
                && kept.hasTemperature == record.hasTemperature
                && qFuzzyCompare(kept.temperatureC + 1.0, record.temperatureC + 1.0)) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) deduped.append(record);
    }
    if (deduped.size() > bounded) deduped.resize(bounded);
    return deduped;
}

AuditLog *UserDatabase::audit() {
    if (!isOpen()) return nullptr;
    if (!audit_) audit_ = new AuditLog(store_);
    return audit_;
}

bool UserDatabase::addHistorySample(qint64 observedAtMs, double value) {
    if (!isOpen() || externalWritesBlocked_ || observedAtMs <= 0) return false;
    // 与模块侧相同的物理合理区间；越界样本丢弃而不是写进历史。
    if (!std::isfinite(value) || value < -50.0 || value > 100.0) return false;

    const qint64 bucket = observedAtMs / 60000 * 60000;
    void *stmt = nullptr;
    // 一条 UPSERT 完成"并入当前分钟桶"。SQLCipher 3.4.1 基于 SQLite 3.15.2，
    // 不支持 ON CONFLICT DO UPDATE，因此走"先查后写"两步。
    if (!store_->prepare(QStringLiteral(
            "SELECT sum_value, low_value, high_value, sample_count FROM module_history"
            " WHERE bucket_ms = ?"), &stmt))
        return false;
    store_->bindInt(stmt, 1, bucket);
    bool exists = false;
    double sum = 0, low = value, high = value;
    int count = 0;
    if (store_->step(stmt)) {
        exists = true;
        sum = store_->columnDouble(stmt, 0);
        low = store_->columnDouble(stmt, 1);
        high = store_->columnDouble(stmt, 2);
        count = int(store_->columnInt(stmt, 3));
    }
    store_->finalize(stmt);

    sum += value;
    low = qMin(low, value);
    high = qMax(high, value);
    ++count;

    const QString sql = exists
        ? QStringLiteral("UPDATE module_history SET sum_value=?, low_value=?, high_value=?,"
                         " sample_count=? WHERE bucket_ms=?")
        : QStringLiteral("INSERT INTO module_history(bucket_ms, sum_value, low_value,"
                         " high_value, sample_count) VALUES(?,?,?,?,?)");
    if (!store_->prepare(sql, &stmt)) return false;

    const bool update = sql.startsWith(QLatin1String("UPDATE"));
    int index = 1;
    if (!update) store_->bindInt(stmt, index++, bucket);
    store_->bindDouble(stmt, index++, sum);
    store_->bindDouble(stmt, index++, low);
    store_->bindDouble(stmt, index++, high);
    store_->bindInt(stmt, index++, count);
    if (update) store_->bindInt(stmt, index, bucket);

    const bool ok = !store_->step(stmt) && store_->lastSqliteCode() == 101;   // SQLITE_DONE
    store_->finalize(stmt);
    return ok;
}

bool UserDatabase::restoreHistoryBucket(const HistoryBucket &bucket) {
    if (!isOpen() || bucket.bucketMs <= 0 || bucket.count <= 0) return false;
    // 恢复是幂等覆盖：同一个桶已存在就用备份里的值替换，不叠加。
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "INSERT OR REPLACE INTO module_history(bucket_ms, sum_value, low_value,"
            " high_value, sample_count) VALUES(?,?,?,?,?)"), &stmt))
        return false;
    store_->bindInt(stmt, 1, bucket.bucketMs);
    store_->bindDouble(stmt, 2, bucket.sum);
    store_->bindDouble(stmt, 3, bucket.low);
    store_->bindDouble(stmt, 4, bucket.high);
    store_->bindInt(stmt, 5, bucket.count);
    const bool ok = !store_->step(stmt) && store_->lastSqliteCode() == 101;
    store_->finalize(stmt);
    return ok;
}

int UserDatabase::historyBucketCount() const
{
    if (!isOpen()) return -1;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral("SELECT COUNT(*) FROM module_history"), &stmt))
        return -1;
    int count = 0;
    if (store_->step(stmt)) count = int(store_->columnInt(stmt, 0));
    store_->finalize(stmt);
    return count;
}

QVector<UserDatabase::HistoryBucket> UserDatabase::allHistoryBuckets() const
{
    return historyBuckets(0, -1);
}

QVector<UserDatabase::HistoryBucket> UserDatabase::historyBuckets(int offset, int limit) const
{
    QVector<HistoryBucket> out;
    if (!isOpen()) return out;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "SELECT bucket_ms, sum_value, low_value, high_value, sample_count"
            " FROM module_history ORDER BY bucket_ms LIMIT ? OFFSET ?"), &stmt)) {
        return out;
    }
    store_->bindInt(stmt, 1, limit <= 0 ? -1 : limit);
    store_->bindInt(stmt, 2, qMax(0, offset));
    while (store_->step(stmt)) {
        HistoryBucket bucket;
        bucket.bucketMs = store_->columnInt(stmt, 0);
        bucket.sum = store_->columnDouble(stmt, 1);
        bucket.low = store_->columnDouble(stmt, 2);
        bucket.high = store_->columnDouble(stmt, 3);
        bucket.count = int(store_->columnInt(stmt, 4));
        out.append(bucket);
    }
    store_->finalize(stmt);
    return out;
}

QVector<UserDatabase::HistoryBucket> UserDatabase::historySeries(
    qint64 nowMs, qint64 spanMs, qint64 stepMs) const {
    QVector<HistoryBucket> out;
    if (!isOpen() || stepMs <= 0 || spanMs <= 0) return out;

    const qint64 from = nowMs - spanMs;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "SELECT bucket_ms, sum_value, low_value, high_value, sample_count"
            " FROM module_history WHERE bucket_ms >= ? AND bucket_ms <= ?"
            " ORDER BY bucket_ms"), &stmt))
        return out;
    store_->bindInt(stmt, 1, from);
    store_->bindInt(stmt, 2, nowMs);

    // 按 stepMs 分组聚合，与模块侧 History::series 的语义保持一致。
    QMap<qint64, HistoryBucket> groups;
    while (store_->step(stmt)) {
        const qint64 bucket = store_->columnInt(stmt, 0);
        const qint64 groupKey = bucket / stepMs * stepMs;
        HistoryBucket &g = groups[groupKey];
        g.bucketMs = groupKey;
        g.sum += store_->columnDouble(stmt, 1);
        const double low = store_->columnDouble(stmt, 2);
        const double high = store_->columnDouble(stmt, 3);
        if (g.count == 0) { g.low = low; g.high = high; }
        else { g.low = qMin(g.low, low); g.high = qMax(g.high, high); }
        g.count += int(store_->columnInt(stmt, 4));
    }
    store_->finalize(stmt);

    out.reserve(groups.size());
    for (auto it = groups.cbegin(); it != groups.cend(); ++it) out.append(it.value());
    return out;
}

bool UserDatabase::checkpoint()
{
    if (!isOpen() || !store_) return false;
    return store_->exec(QStringLiteral("PRAGMA wal_checkpoint(TRUNCATE)"));
}

bool UserDatabase::setAutoCheckpoint(bool enabled)
{
    if (!isOpen() || !store_) return false;
    // 1000 页是 SQLite 默认；0 关闭自动 checkpoint。
    return store_->exec(QStringLiteral("PRAGMA wal_autocheckpoint = %1")
                            .arg(enabled ? 1000 : 0));
}

qint64 UserDatabase::storageMinimumBytes()
{
    // 用 toLongLong 而不是 qEnvironmentVariableIntValue：阈值可能大于 2 GiB。
    bool ok = false;
    const qint64 value = qgetenv("ORPI_STORAGE_MIN_BYTES").toLongLong(&ok);
    return ok && value >= 0 ? value : 100LL * 1024 * 1024;
}

bool UserDatabase::storageLow() const
{
    if (root_.isEmpty()) return false;
    const QStorageInfo info(root_);
    if (!info.isValid() || !info.isReady()) return false;
    return info.bytesAvailable() < storageMinimumBytes();
}

bool UserDatabase::appendModuleRecord(int moduleId, const QString &instance,
                                           const QString &record, const QString &kind,
                                           int schemaVersion, int retentionDays,
                                           qint64 recordedAt, qint64 receivedAt,
                                           const QString &source, const QJsonObject &payload,
                                           bool valid, qint64 *idOut)
{
    if (storageLow()) return false;
    // module_id=0 保留给"用户手工录入"这类不属于某个模块的记录；
    // -1 是"迁移行、无法还原模块归属"的哨兵（见 migrateLegacyRecords）。
    // 两个哨兵都不能由模块自己传：模块只能写自己的 moduleId>0。
    if (!isOpen() || externalWritesBlocked_ || moduleId < 0 || instance.isEmpty()
        || record.isEmpty() || kind.isEmpty() || payload.isEmpty()) {
        return false;
    }
    const qint64 received = receivedAt > 0 ? receivedAt : QDateTime::currentMSecsSinceEpoch();
    const qint64 recorded = recordedAt > 0 ? recordedAt : received;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "INSERT INTO module_records(module_id, instance, record, kind, schema_version,"
            " retention_days, recorded_at, received_at, source, payload, valid)"
            " VALUES(?,?,?,?,?,?,?,?,?,?,?)"), &stmt)) {
        return false;
    }
    store_->bindInt(stmt, 1, moduleId);
    store_->bindText(stmt, 2, instance);
    store_->bindText(stmt, 3, record);
    store_->bindText(stmt, 4, kind);
    store_->bindInt(stmt, 5, schemaVersion);
    store_->bindInt(stmt, 6, qBound(1, retentionDays, 3650));
    store_->bindInt(stmt, 7, recorded);
    store_->bindInt(stmt, 8, received);
    store_->bindText(stmt, 9, source.isEmpty() ? QStringLiteral("unknown") : source);
    store_->bindText(stmt, 10, QString::fromUtf8(
        QJsonDocument(payload).toJson(QJsonDocument::Compact)));
    store_->bindInt(stmt, 11, valid ? 1 : 0);
    const bool ok = !store_->step(stmt) && store_->lastSqliteCode() == 101;
    store_->finalize(stmt);
    if (ok) {
        if (idOut) *idOut = store_->lastInsertId();
        // 方案 §3.2（P1）：pruneModuleRecords 原来没有任何调用方 —— 模块持续写入时
        // 过期记录永远不清。这里按模块节流触发（每 100 次写或 10 min 一次），
        // 由 UserDatabase 自己保证"有写入就有清理"，不依赖 ModuleDataApi 记得调。
        if (userRetentionDays_ != 0) {
            PruneState &state = pruneState_[moduleId];
            state.instance = instance;
            if (state.lastPruneMs <= 0) state.lastPruneMs = received;
            const bool due = state.writes >= kPruneWriteBatch
                || received - state.lastPruneMs >= kPruneIntervalMs;
            if (due) {
                const int removed =
                    pruneModuleRecords(received, userRetentionDays_, moduleId, instance);
                state.writes = 0;
                state.lastPruneMs = received;
                if (removed > 0)
                    qInfo("module_records pruned (module=%d): %d rows", moduleId, removed);
            } else {
                ++state.writes;
            }
        }
    }
    return ok;
}

bool UserDatabase::appendAdvice(const AdviceRow &row, qint64 *idOut)
{
    if (!isOpen() || externalWritesBlocked_ || storageLow()) return false;
    if (row.text.isEmpty() || row.risk.isEmpty()) return false;
    const qint64 created = row.createdAt > 0 ? row.createdAt : QDateTime::currentMSecsSinceEpoch();
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "INSERT INTO advice(module_id, instance, text, risk, confidence, created_at,"
            " source, rule_id, metric) VALUES(?,?,?,?,?,?,?,?,?)"), &stmt)) {
        return false;
    }
    store_->bindInt(stmt, 1, row.moduleId);
    store_->bindText(stmt, 2, row.instance);
    store_->bindText(stmt, 3, row.text);
    store_->bindText(stmt, 4, row.risk);
    store_->bindDouble(stmt, 5, row.confidence);
    store_->bindInt(stmt, 6, created);
    store_->bindText(stmt, 7, row.source.isEmpty() ? QStringLiteral("rule") : row.source);
    store_->bindText(stmt, 8, row.ruleId);
    store_->bindText(stmt, 9, row.metric);
    const bool ok = !store_->step(stmt) && store_->lastSqliteCode() == 101;
    store_->finalize(stmt);
    if (ok && idOut) *idOut = store_->lastInsertId();
    return ok;
}

QVector<UserDatabase::AdviceRow> UserDatabase::queryRecentAdvice(int limit) const
{
    QVector<AdviceRow> rows;
    if (!isOpen()) return rows;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "SELECT id, module_id, instance, text, risk, confidence, created_at, source,"
            " rule_id, metric FROM advice ORDER BY created_at DESC LIMIT ?"), &stmt)) {
        return rows;
    }
    store_->bindInt(stmt, 1, qBound(1, limit, 500));
    while (store_->step(stmt)) {
        AdviceRow row;
        row.id = store_->columnInt(stmt, 0);
        row.moduleId = static_cast<int>(store_->columnInt(stmt, 1));
        row.instance = store_->columnText(stmt, 2);
        row.text = store_->columnText(stmt, 3);
        row.risk = store_->columnText(stmt, 4);
        row.confidence = store_->columnDouble(stmt, 5);
        row.createdAt = store_->columnInt(stmt, 6);
        row.source = store_->columnText(stmt, 7);
        row.ruleId = store_->columnText(stmt, 8);
        row.metric = store_->columnText(stmt, 9);
        rows.append(row);
    }
    store_->finalize(stmt);
    return rows;
}

QVector<UserDatabase::AdviceRow> UserDatabase::allAdvice() const
{
    QVector<AdviceRow> rows;
    if (!isOpen()) return rows;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "SELECT id, module_id, instance, text, risk, confidence, created_at, source,"
            " rule_id, metric FROM advice ORDER BY created_at ASC, id ASC"), &stmt)) {
        return rows;
    }
    while (store_->step(stmt)) {
        AdviceRow row;
        row.id = store_->columnInt(stmt, 0);
        row.moduleId = static_cast<int>(store_->columnInt(stmt, 1));
        row.instance = store_->columnText(stmt, 2);
        row.text = store_->columnText(stmt, 3);
        row.risk = store_->columnText(stmt, 4);
        row.confidence = store_->columnDouble(stmt, 5);
        row.createdAt = store_->columnInt(stmt, 6);
        row.source = store_->columnText(stmt, 7);
        row.ruleId = store_->columnText(stmt, 8);
        row.metric = store_->columnText(stmt, 9);
        rows.append(row);
    }
    store_->finalize(stmt);
    return rows;
}

bool UserDatabase::clearAdvice()
{
    if (!isOpen() || externalWritesBlocked_) return false;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral("DELETE FROM advice"), &stmt)) return false;
    const bool ok = !store_->step(stmt);
    store_->finalize(stmt);
    return ok;
}

bool UserDatabase::hasRecentAdvice(const QString &ruleId, const QString &metric,
                                   qint64 sinceMs) const
{
    if (!isOpen() || ruleId.isEmpty()) return false;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "SELECT 1 FROM advice WHERE rule_id = ? AND metric = ? AND created_at >= ?"
            " LIMIT 1"), &stmt)) {
        return false;
    }
    store_->bindText(stmt, 1, ruleId);
    store_->bindText(stmt, 2, metric);
    store_->bindInt(stmt, 3, sinceMs);
    const bool found = store_->step(stmt);
    store_->finalize(stmt);
    return found;
}

int UserDatabase::pruneAdvice(qint64 nowMs, int retentionDays) const
{
    if (!isOpen() || retentionDays <= 0) return 0;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral("DELETE FROM advice WHERE created_at < ?"), &stmt)) {
        return 0;
    }
    store_->bindInt(stmt, 1, nowMs - static_cast<qint64>(retentionDays) * 86400000LL);
    const bool ok = !store_->step(stmt);
    store_->finalize(stmt);
    return ok ? store_->changes() : 0;
}

QVector<UserDatabase::ModuleRecord> UserDatabase::queryModuleRecords(
    int moduleId, const QString &instance, const QString &record,
    qint64 fromMs, qint64 toMs, int limit) const
{
    QVector<ModuleRecord> out;
    if (!isOpen() || moduleId < 0) return out;
    const qint64 upper = toMs > 0 ? toMs : QDateTime::currentMSecsSinceEpoch();
    const int bounded = qBound(1, limit, 5000);

    // instance 是**模块自有行的收窄条件**，不是遗留数据的归属判定：
    // 迁移行的 instance 记的是旧 device_id（设备号命名空间），与模块会话实例名
    // 不同源，用 instance 收窄会把迁移数据全部过滤掉（= 迁移完谁也查不到）。
    // 所以 instance 只加在 module_id=? 这一支上；legacy 行按 module_id<=0 +
    // record 白名单命中，与 v3 之前旧 API「不按模块分区」的行为一致。
    QString moduleScope = QStringLiteral("module_id=?");
    if (!instance.isEmpty()) moduleScope += QStringLiteral(" AND instance=?");
    QString sql = QStringLiteral(
        "SELECT id, module_id, instance, record, kind, schema_version, retention_days,"
        " recorded_at, received_at, source, payload, valid FROM module_records"
        // 本模块自己的行，加上内置的三种 legacy record（迁移行 / 宿主手工录入）。
        //
        // 迁移行没有可还原的模块归属：旧三表只有 device_id / device_model，没有
        // module_id，也没有"device_id → module_id"的映射表（bound_devices 存的是
        // module_uid 指纹，与旧 device_id 不同源）。所以迁移行统一写
        // module_id=-1 哨兵（见 migrateLegacyRecords）。模块自有的行
        // （module_id>0）仍严格按 module_id(+instance) 隔离，跨模块访问照旧被拒
        // （§3.3）；record 白名单限制复制面，自定义 record 不会被当成 legacy 读出。
        " WHERE ((") + moduleScope + QStringLiteral(")"
        "        OR (module_id<=0"
        "            AND record IN ('sample.environment','measurement.blood_pressure','reading.generic')))"
        " AND recorded_at<=?");
    if (fromMs >= 0) sql += QStringLiteral(" AND recorded_at>=?");
    if (!record.isEmpty()) sql += QStringLiteral(" AND record=?");
    sql += QStringLiteral(" ORDER BY recorded_at DESC, id DESC LIMIT ?");

    void *stmt = nullptr;
    if (!store_->prepare(sql, &stmt)) return out;
    int index = 1;
    store_->bindInt(stmt, index++, moduleId);
    if (!instance.isEmpty()) store_->bindText(stmt, index++, instance);
    store_->bindInt(stmt, index++, upper);
    if (fromMs >= 0) store_->bindInt(stmt, index++, fromMs);
    if (!record.isEmpty()) store_->bindText(stmt, index++, record);
    store_->bindInt(stmt, index, bounded);

    while (store_->step(stmt)) {
        ModuleRecord entry;
        entry.id = store_->columnInt(stmt, 0);
        entry.moduleId = int(store_->columnInt(stmt, 1));
        entry.instance = store_->columnText(stmt, 2);
        entry.record = store_->columnText(stmt, 3);
        entry.kind = store_->columnText(stmt, 4);
        entry.schemaVersion = int(store_->columnInt(stmt, 5));
        entry.retentionDays = int(store_->columnInt(stmt, 6));
        entry.recordedAt = store_->columnInt(stmt, 7);
        entry.receivedAt = store_->columnInt(stmt, 8);
        entry.source = store_->columnText(stmt, 9);
        entry.payload = QJsonDocument::fromJson(store_->columnText(stmt, 10).toUtf8()).object();
        entry.valid = store_->columnInt(stmt, 11) != 0;
        out.append(entry);
    }
    store_->finalize(stmt);
    return out;
}

bool UserDatabase::appendModuleRecords(const QVector<ModuleRecord> &records)
{
    if (!isOpen() || externalWritesBlocked_ || records.isEmpty()) return false;
    if (!store_->exec(QStringLiteral("BEGIN IMMEDIATE"))) return false;
    for (const auto &record : records) {
        if (!restoreModuleRecord(record)) {
            store_->exec(QStringLiteral("ROLLBACK"));
            return false;
        }
    }
    if (!store_->exec(QStringLiteral("COMMIT"))) {
        store_->exec(QStringLiteral("ROLLBACK"));
        return false;
    }
    return true;
}

QVector<UserDatabase::ModuleRecord> UserDatabase::allModuleRecords() const
{
    return moduleRecords(0, -1);
}

int UserDatabase::moduleRecordCount() const
{
    if (!isOpen()) return -1;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral("SELECT COUNT(*) FROM module_records"), &stmt))
        return -1;
    int count = 0;
    if (store_->step(stmt)) count = int(store_->columnInt(stmt, 0));
    store_->finalize(stmt);
    return count;
}

QVector<UserDatabase::ModuleRecord> UserDatabase::moduleRecords(int offset, int limit) const
{
    QVector<ModuleRecord> out;
    if (!isOpen()) return out;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "SELECT id, module_id, instance, record, kind, schema_version, retention_days,"
            " recorded_at, received_at, source, payload, valid FROM module_records"
            " ORDER BY id LIMIT ? OFFSET ?"), &stmt)) {
        return out;
    }
    store_->bindInt(stmt, 1, limit <= 0 ? -1 : limit);
    store_->bindInt(stmt, 2, qMax(0, offset));
    while (store_->step(stmt)) {
        ModuleRecord entry;
        entry.id = store_->columnInt(stmt, 0);
        entry.moduleId = int(store_->columnInt(stmt, 1));
        entry.instance = store_->columnText(stmt, 2);
        entry.record = store_->columnText(stmt, 3);
        entry.kind = store_->columnText(stmt, 4);
        entry.schemaVersion = int(store_->columnInt(stmt, 5));
        entry.retentionDays = int(store_->columnInt(stmt, 6));
        entry.recordedAt = store_->columnInt(stmt, 7);
        entry.receivedAt = store_->columnInt(stmt, 8);
        entry.source = store_->columnText(stmt, 9);
        entry.payload = QJsonDocument::fromJson(store_->columnText(stmt, 10).toUtf8()).object();
        entry.valid = store_->columnInt(stmt, 11) != 0;
        out.append(entry);
    }
    store_->finalize(stmt);
    return out;
}

QVector<UserDatabase::ModuleRecord> UserDatabase::latestModuleRecords() const
{
    QVector<ModuleRecord> out;
    if (!isOpen()) return out;
    void *stmt = nullptr;
    // 每个 (module_id, instance, record) 只留 id 最大的那一行。id 自增，
    // 「最新落库」就是最新一条（同一毫秒内 received_at 可能相同，id 单调更可靠）。
    // record 进分组键：一个模块可以有多种记录（采样 + 事件），胶囊要分别取。
    if (!store_->prepare(QStringLiteral(
            "SELECT id, module_id, instance, record, kind, schema_version, retention_days,"
            " recorded_at, received_at, source, payload, valid FROM module_records"
            " WHERE id IN (SELECT MAX(id) FROM module_records"
            "              GROUP BY module_id, instance, record)"
            " ORDER BY module_id, instance, record"),
            &stmt)) {
        return out;
    }
    while (store_->step(stmt)) {
        ModuleRecord entry;
        entry.id = store_->columnInt(stmt, 0);
        entry.moduleId = int(store_->columnInt(stmt, 1));
        entry.instance = store_->columnText(stmt, 2);
        entry.record = store_->columnText(stmt, 3);
        entry.kind = store_->columnText(stmt, 4);
        entry.schemaVersion = int(store_->columnInt(stmt, 5));
        entry.retentionDays = int(store_->columnInt(stmt, 6));
        entry.recordedAt = store_->columnInt(stmt, 7);
        entry.receivedAt = store_->columnInt(stmt, 8);
        entry.source = store_->columnText(stmt, 9);
        entry.payload = QJsonDocument::fromJson(store_->columnText(stmt, 10).toUtf8()).object();
        entry.valid = store_->columnInt(stmt, 11) != 0;
        out.append(entry);
    }
    store_->finalize(stmt);
    return out;
}

bool UserDatabase::clearModuleRecords()
{
    return isOpen() && store_->exec(QStringLiteral("DELETE FROM module_records"));
}

bool UserDatabase::restoreModuleRecord(const ModuleRecord &record)
{
    if (!isOpen() || record.record.isEmpty() || record.kind.isEmpty()) return false;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "INSERT INTO module_records(module_id, instance, record, kind, schema_version,"
            " retention_days, recorded_at, received_at, source, payload, valid)"
            " VALUES(?,?,?,?,?,?,?,?,?,?,?)"), &stmt)) {
        return false;
    }
    store_->bindInt(stmt, 1, record.moduleId);
    store_->bindText(stmt, 2, record.instance);
    store_->bindText(stmt, 3, record.record);
    store_->bindText(stmt, 4, record.kind);
    store_->bindInt(stmt, 5, record.schemaVersion > 0 ? record.schemaVersion : 1);
    store_->bindInt(stmt, 6, qBound(1, record.retentionDays, 3650));
    store_->bindInt(stmt, 7, record.recordedAt > 0 ? record.recordedAt : record.receivedAt);
    store_->bindInt(stmt, 8, record.receivedAt);
    store_->bindText(stmt, 9, record.source.isEmpty() ? QStringLiteral("unknown") : record.source);
    store_->bindText(stmt, 10, QString::fromUtf8(
        QJsonDocument(record.payload).toJson(QJsonDocument::Compact)));
    store_->bindInt(stmt, 11, record.valid ? 1 : 0);
    const bool ok = !store_->step(stmt) && store_->lastSqliteCode() == 101;
    store_->finalize(stmt);
    return ok;
}

bool UserDatabase::replaceModuleRecords(const QVector<ModuleRecord> &records)
{
    if (!beginRestoreTransaction()) return false;
    if (!replaceModuleRecordsInTransaction(records) || !commitRestoreTransaction()) {
        rollbackRestoreTransaction();
        return false;
    }
    return true;
}

bool UserDatabase::beginRestoreTransaction()
{
    return isOpen() && store_->exec(QStringLiteral("BEGIN IMMEDIATE"));
}

bool UserDatabase::beginSnapshotRead()
{
    return isOpen() && store_->exec(QStringLiteral("BEGIN"));
}

bool UserDatabase::endSnapshotRead(bool commit)
{
    return isOpen() && store_->exec(commit ? QStringLiteral("COMMIT")
                                           : QStringLiteral("ROLLBACK"));
}

bool UserDatabase::commitRestoreTransaction()
{
    return isOpen() && store_->exec(QStringLiteral("COMMIT"));
}

bool UserDatabase::rollbackRestoreTransaction()
{
    return isOpen() && store_->exec(QStringLiteral("ROLLBACK"));
}

bool UserDatabase::replaceModuleRecordsInTransaction(const QVector<ModuleRecord> &records)
{
    if (!isOpen()) return false;
    if (!store_->exec(QStringLiteral("DELETE FROM module_records"))) return false;
    for (const auto &record : records) {
        if (!restoreModuleRecord(record)) return false;
    }
    return true;
}

bool UserDatabase::clearModuleRecordsInTransaction()
{
    return isOpen() && store_->exec(QStringLiteral("DELETE FROM module_records"));
}

bool UserDatabase::clearHistoryInTransaction()
{
    return isOpen() && store_->exec(QStringLiteral("DELETE FROM module_history"));
}

bool UserDatabase::clearAdviceInTransaction()
{
    return isOpen() && store_->exec(QStringLiteral("DELETE FROM advice"));
}

bool UserDatabase::clearBoundDevicesInTransaction()
{
    return isOpen() && store_->exec(QStringLiteral("DELETE FROM bound_devices"));
}

bool UserDatabase::restoreAdvice(const AdviceRow &row)
{
    // 事务已冻结外部写入，这里不做 storageLow/blocked 检查，只负责写。
    if (!isOpen() || row.text.isEmpty() || row.risk.isEmpty()) return false;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "INSERT INTO advice(module_id, instance, text, risk, confidence, created_at,"
            " source, rule_id, metric) VALUES(?,?,?,?,?,?,?,?,?)"), &stmt)) {
        return false;
    }
    store_->bindInt(stmt, 1, row.moduleId);
    store_->bindText(stmt, 2, row.instance);
    store_->bindText(stmt, 3, row.text);
    store_->bindText(stmt, 4, row.risk);
    store_->bindDouble(stmt, 5, row.confidence);
    store_->bindInt(stmt, 6, row.createdAt > 0 ? row.createdAt
                                               : QDateTime::currentMSecsSinceEpoch());
    store_->bindText(stmt, 7, row.source.isEmpty() ? QStringLiteral("rule") : row.source);
    store_->bindText(stmt, 8, row.ruleId);
    store_->bindText(stmt, 9, row.metric);
    const bool ok = !store_->step(stmt) && store_->lastSqliteCode() == 101;
    store_->finalize(stmt);
    return ok;
}

bool UserDatabase::restoreBoundDevice(const BoundDevice &device)
{
    if (!isOpen() || device.deviceUid.isEmpty()) return false;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "INSERT OR REPLACE INTO bound_devices(device_uid, module_id, module_instance, label,"
            " first_bound_by, bound_at_ms, last_seen_ms, auto_connect)"
            " VALUES(?,?,?,?,?,?,?,?)"), &stmt)) {
        return false;
    }
    store_->bindText(stmt, 1, device.deviceUid);
    store_->bindInt(stmt, 2, device.moduleId);
    store_->bindText(stmt, 3, device.moduleInstance);
    store_->bindText(stmt, 4, device.label);
    store_->bindText(stmt, 5, device.firstBoundBy);
    store_->bindInt(stmt, 6, device.boundAtMs);
    store_->bindInt(stmt, 7, device.lastSeenMs);
    store_->bindInt(stmt, 8, device.autoConnect ? 1 : 0);
    const bool ok = !store_->step(stmt);
    store_->finalize(stmt);
    return ok;
}

bool UserDatabase::purgeUserData()
{
    if (!isOpen()) return false;
    // 七张表必须一起清：任一张失败就回滚，避免“历史清了、模块记录还在”。
    // 账户、密钥与 module_kv（模块界面偏好）不在清理范围。
    // bound_devices 属用户数据（谁绑了哪台模块），清空数据时一并删。
    static const char *tables[] = {"module_history", "module_records", "samples",
                                   "measurements", "readings", "audit", "bound_devices"};
    if (!store_->exec(QStringLiteral("BEGIN IMMEDIATE"))) return false;
    // 方案 §3.4：旧三表有 BEFORE DELETE 触发器（只读兼容期），宿主自己的删除
    // 必须显式开维护窗口。授权行与本事务同生共死：提交后触发器恢复拒绝，
    // 回滚则授权行一起消失，不会留下"旧表永远可删"的后门。
    if (!setLegacyMaintenanceMode(true)) {
        store_->exec(QStringLiteral("ROLLBACK"));
        return false;
    }
    for (const char *table : tables) {
        // 30 天后旧表已被 DROP，DELETE 会整事务失败；不存在的表跳过。
        if (!legacyTableExists(QString::fromLatin1(table))) continue;
        if (!store_->exec(QStringLiteral("DELETE FROM %1").arg(QLatin1String(table)))) {
            store_->exec(QStringLiteral("ROLLBACK"));
            return false;
        }
    }
    if (!setLegacyMaintenanceMode(false)) {
        store_->exec(QStringLiteral("ROLLBACK"));
        return false;
    }
    // 方案 §8.3「可删除」：SQLCipher 的 DELETE 只把页标成 free，旧页仍在库里；
    // 持有库密钥的人（后续接手设备者）可以从中恢复被删记录。清空后必须做一次
    // VACUUM 把 free page 真正重写 —— 但 VACUUM 会把整库重写一遍（Pi 上数百 ms），
    // 不能放在「删除我的数据」的点击路径上冻住 GUI。
    // 因此这里只打标记（与删除同事务，提交成功才有效），真正的 VACUUM 由
    // vacuumIfPending() 在下次登录/空闲时执行（见 openForSession）。
    if (!store_->exec(QStringLiteral(
            "INSERT OR REPLACE INTO meta(key, value) VALUES('%1','1')")
            .arg(QLatin1String(kVacuumPendingKey)))) {
        store_->exec(QStringLiteral("ROLLBACK"));
        return false;
    }
    if (!store_->exec(QStringLiteral("COMMIT"))) {
        store_->exec(QStringLiteral("ROLLBACK"));
        return false;
    }
    // 同步删除语义不变：返回 true 时 7 表的 DELETE 已经提交完成，
    // 只有物理重写（VACUUM）被延后。
    return true;
}

// ---- 模块设备绑定（设备绑定功能 §2.1）----

bool UserDatabase::upsertBoundDevice(const BoundDevice &device)
{
    if (!isOpen() || externalWritesBlocked_ || device.deviceUid.isEmpty()) return false;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 boundAt = device.boundAtMs > 0 ? device.boundAtMs : now;
    const qint64 seenAt = device.lastSeenMs > 0 ? device.lastSeenMs : now;
    // 不用 ON CONFLICT DO UPDATE：bundled SQLCipher 的 SQLite 版本较老，
    // upsert 语法不可依赖。INSERT OR IGNORE 保住首次的 first_bound_by /
    // bound_at_ms，随后 UPDATE 只刷新可变列（last_seen 取较大值）。
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "INSERT OR IGNORE INTO bound_devices(device_uid, module_id, module_instance, label,"
            " first_bound_by, bound_at_ms, last_seen_ms, auto_connect)"
            " VALUES(?,?,?,?,?,?,?,?)"), &stmt))
        return false;
    store_->bindText(stmt, 1, device.deviceUid);
    store_->bindInt(stmt, 2, device.moduleId);
    store_->bindText(stmt, 3, device.moduleInstance);
    store_->bindText(stmt, 4, device.label);
    store_->bindText(stmt, 5, device.firstBoundBy);
    store_->bindInt(stmt, 6, boundAt);
    store_->bindInt(stmt, 7, seenAt);
    store_->bindInt(stmt, 8, device.autoConnect ? 1 : 0);
    // 只判断语句是否跑完，不能拿「插入成功」决定返回：OR IGNORE 命中冲突时
    // 不插入但也返回 SQLITE_DONE，把它当失败会让 upsert 退化成纯插入。
    const bool inserted = !store_->step(stmt);
    store_->finalize(stmt);
    if (!inserted) return false;

    if (!store_->prepare(QStringLiteral(
            "UPDATE bound_devices SET module_id=?, module_instance=?, label=?,"
            " last_seen_ms=MAX(last_seen_ms, ?), auto_connect=? WHERE device_uid=?"), &stmt))
        return false;
    store_->bindInt(stmt, 1, device.moduleId);
    store_->bindText(stmt, 2, device.moduleInstance);
    store_->bindText(stmt, 3, device.label);
    store_->bindInt(stmt, 4, seenAt);
    store_->bindInt(stmt, 5, device.autoConnect ? 1 : 0);
    store_->bindText(stmt, 6, device.deviceUid);
    const bool updated = !store_->step(stmt) && store_->lastSqliteCode() == 101;
    store_->finalize(stmt);
    return updated;
}

QVector<UserDatabase::BoundDevice> UserDatabase::boundDevices() const
{
    QVector<BoundDevice> out;
    if (!isOpen()) return out;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "SELECT device_uid, module_id, module_instance, label, first_bound_by, bound_at_ms,"
            " last_seen_ms, auto_connect FROM bound_devices"
            " ORDER BY last_seen_ms DESC, bound_at_ms DESC"), &stmt))
        return out;
    while (store_->step(stmt)) {
        BoundDevice device;
        device.deviceUid = store_->columnText(stmt, 0);
        device.moduleId = int(store_->columnInt(stmt, 1));
        device.moduleInstance = store_->columnText(stmt, 2);
        device.label = store_->columnText(stmt, 3);
        device.firstBoundBy = store_->columnText(stmt, 4);
        device.boundAtMs = store_->columnInt(stmt, 5);
        device.lastSeenMs = store_->columnInt(stmt, 6);
        device.autoConnect = store_->columnInt(stmt, 7) != 0;
        out.append(device);
    }
    store_->finalize(stmt);
    return out;
}

bool UserDatabase::boundDevice(const QString &deviceUid, BoundDevice *out) const
{
    if (!isOpen() || deviceUid.isEmpty()) return false;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "SELECT device_uid, module_id, module_instance, label, first_bound_by, bound_at_ms,"
            " last_seen_ms, auto_connect FROM bound_devices WHERE device_uid=?"), &stmt))
        return false;
    store_->bindText(stmt, 1, deviceUid);
    bool found = false;
    if (store_->step(stmt)) {
        found = true;
        if (out) {
            out->deviceUid = store_->columnText(stmt, 0);
            out->moduleId = int(store_->columnInt(stmt, 1));
            out->moduleInstance = store_->columnText(stmt, 2);
            out->label = store_->columnText(stmt, 3);
            out->firstBoundBy = store_->columnText(stmt, 4);
            out->boundAtMs = store_->columnInt(stmt, 5);
            out->lastSeenMs = store_->columnInt(stmt, 6);
            out->autoConnect = store_->columnInt(stmt, 7) != 0;
        }
    }
    store_->finalize(stmt);
    return found;
}

bool UserDatabase::removeBoundDevice(const QString &deviceUid)
{
    if (!isOpen() || externalWritesBlocked_ || deviceUid.isEmpty()) return false;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "DELETE FROM bound_devices WHERE device_uid=?"), &stmt))
        return false;
    store_->bindText(stmt, 1, deviceUid);
    const bool ok = !store_->step(stmt) && store_->lastSqliteCode() == 101;
    store_->finalize(stmt);
    return ok;
}

bool UserDatabase::touchBoundDevice(const QString &deviceUid, qint64 seenMs)
{
    if (!isOpen() || externalWritesBlocked_ || deviceUid.isEmpty() || seenMs <= 0) return false;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "UPDATE bound_devices SET last_seen_ms=MAX(last_seen_ms, ?)"
            " WHERE device_uid=?"), &stmt))
        return false;
    store_->bindInt(stmt, 1, seenMs);
    store_->bindText(stmt, 2, deviceUid);
    const bool ok = !store_->step(stmt) && store_->lastSqliteCode() == 101;
    const int changed = store_->changes();
    store_->finalize(stmt);
    return ok && changed > 0;
}

bool UserDatabase::setBoundDeviceAutoConnect(const QString &deviceUid, bool enabled)
{
    if (!isOpen() || externalWritesBlocked_ || deviceUid.isEmpty()) return false;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "UPDATE bound_devices SET auto_connect=? WHERE device_uid=?"), &stmt))
        return false;
    store_->bindInt(stmt, 1, enabled ? 1 : 0);
    store_->bindText(stmt, 2, deviceUid);
    const bool ok = !store_->step(stmt);
    const int changed = store_->changes();
    store_->finalize(stmt);
    return ok && changed > 0;
}

bool UserDatabase::setBoundDeviceLabel(const QString &deviceUid, const QString &label)
{
    if (!isOpen() || externalWritesBlocked_ || deviceUid.isEmpty()) return false;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "UPDATE bound_devices SET label=? WHERE device_uid=?"), &stmt))
        return false;
    store_->bindText(stmt, 1, label);
    store_->bindText(stmt, 2, deviceUid);
    const bool ok = !store_->step(stmt);
    const int changed = store_->changes();
    store_->finalize(stmt);
    return ok && changed > 0;
}

int UserDatabase::pruneModuleRecords(qint64 nowMs, int userRetentionDays, int moduleId,
                                     const QString &instance) const
{
    if (!isOpen() || externalWritesBlocked_ || nowMs <= 0) return 0;
    const qint64 day = 24LL * 60 * 60 * 1000;
    const bool scoped = moduleId > 0 && !instance.isEmpty();
    QString sql;
    if (userRetentionDays > 0) {
        // 实际保留 = min(用户设置, 记录自带的 schema retention)。
        sql = QStringLiteral(
            "DELETE FROM module_records WHERE recorded_at < ? - (MIN(?, retention_days) * ?)");
    } else {
        // 第 8 条：保留期口径**保持现状**（用户选择优先于模块声明），本分支
        // 因此当前无可达调用方：ModuleDataApi::pruneRecords 在
        // userRetentionDays<=0 时直接返回 0，SessionManager::applyRetention
        // 也只在 >0 时调用。保留给未来口径变更（例如改成「用户未设置时按
        // schema 的 retention_days」），不要因为看起来是死代码就删掉。
        sql = QStringLiteral(
            "DELETE FROM module_records WHERE recorded_at < ? - (retention_days * ?)");
    }
    if (scoped) sql += QStringLiteral(" AND module_id = ? AND instance = ?");
    void *stmt = nullptr;
    if (!store_->prepare(sql, &stmt)) return 0;
    int index = 1;
    store_->bindInt(stmt, index++, nowMs);
    if (userRetentionDays > 0) store_->bindInt(stmt, index++, userRetentionDays);
    store_->bindInt(stmt, index++, day);
    if (scoped) {
        store_->bindInt(stmt, index++, moduleId);
        store_->bindText(stmt, index, instance);
    }
    const bool ok = !store_->step(stmt) && store_->lastSqliteCode() == 101;
    const int removed = ok ? store_->changes() : 0;
    store_->finalize(stmt);
    return removed;
}

bool UserDatabase::migrateLegacyRecords()
{
    if (!isOpen() || externalWritesBlocked_) return false;

    const auto readMeta = [this](const QString &key) -> QString {
        void *stmt = nullptr;
        QString value;
        if (store_->prepare(QStringLiteral("SELECT value FROM meta WHERE key=?"), &stmt)) {
            store_->bindText(stmt, 1, key);
            if (store_->step(stmt)) value = store_->columnText(stmt, 0);
            store_->finalize(stmt);
        }
        return value;
    };
    const auto writeMeta = [this](const QString &key, const QString &value) -> bool {
        void *stmt = nullptr;
        if (!store_->prepare(QStringLiteral(
                "INSERT OR REPLACE INTO meta(key, value) VALUES(?, ?)"), &stmt))
            return false;
        store_->bindText(stmt, 1, key);
        store_->bindText(stmt, 2, value);
        const bool ok = !store_->step(stmt) && store_->lastSqliteCode() == 101;
        store_->finalize(stmt);
        return ok;
    };
    const auto tableExists = [this](const QString &name) {
        void *stmt = nullptr;
        if (!store_->prepare(QStringLiteral(
                "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?"), &stmt))
            return false;
        store_->bindText(stmt, 1, name);
        const bool exists = store_->step(stmt);
        store_->finalize(stmt);
        return exists;
    };

    // 旧版只做过一次全量迁移（legacy_module_records_migrated），之后手工录入仍写旧表；
    // 这里改成增量：每张表记 rowid 水位，旧库第一次升级时只补迁迁移时间之后的新行。
    const bool legacyDone = !readMeta(QStringLiteral("legacy_module_records_migrated")).isEmpty();
    const qint64 legacyMigratedAt = readMeta(QStringLiteral("legacy_migrated_at")).toLongLong();

    struct Plan {
        const char *table;
        const char *watermarkKey;
    };
    const Plan plans[] = {
        {"samples", "legacy_rowid_samples"},
        {"measurements", "legacy_rowid_measurements"},
        {"readings", "legacy_rowid_readings"},
    };
    // 返回 false 表示表不存在或库未打开；sql 为空表示全量迁移。
    const auto buildWhere = [&](const Plan &plan, QString *where) -> bool {
        if (!tableExists(QString::fromLatin1(plan.table))) return false;
        const QString wm = readMeta(QString::fromLatin1(plan.watermarkKey));
        if (!wm.isEmpty()) {
            *where = QStringLiteral(" WHERE rowid > %1").arg(wm.toLongLong());
        } else if (legacyDone && legacyMigratedAt > 0) {
            // 旧版迁移已覆盖迁移时间之前的行，只补迁移之后新写入的。
            *where = QStringLiteral(" WHERE received_at_ms > %1").arg(legacyMigratedAt);
        }
        return true;
    };

    // 统一失败出口：回滚并返回 false。注意探测阶段还没 BEGIN IMMEDIATE，
    // 此时的 ROLLBACK 是空操作（SQLite 报「没有活动事务」），不影响返回值。
    const auto fail = [this]() {
        store_->exec(QStringLiteral("ROLLBACK"));
        return false;
    };

    bool hasNew = false;
    for (const Plan &plan : plans) {
        QString where;
        // 表不存在是正常情况（新库 / 已 DROP 的旧库），continue 是对的。
        if (!buildWhere(plan, &where)) continue;
        void *stmt = nullptr;
        const QString sql = QStringLiteral("SELECT 1 FROM %1%2 LIMIT 1")
                                .arg(QString::fromLatin1(plan.table), where);
        if (!store_->prepare(sql, &stmt)) {
            // 第 4 条（P2）：prepare 失败 ≠「没有新数据」。
            // 原实现 continue，三张表都探测失败时 hasNew=false → 返回 true
            // （表现为迁移成功），30 天后 pruneLegacyTables 直接 DROP 旧表，
            // 而数据从未迁移，不可恢复。这里必须当失败处理：不写水位、
            // 不写完成标记，openForSession 会置 legacyMigrationFailed_ 并记审计。
            qWarning("legacy migration probe failed for %s: %s",
                     plan.table, qPrintable(store_->lastError()));
            return fail();
        }
        if (store_->step(stmt)) hasNew = true;
        store_->finalize(stmt);
        if (hasNew) break;
    }
    if (!hasNew) return true;

    if (!store_->exec(QStringLiteral("BEGIN IMMEDIATE"))) return false;

    const auto insert = [this](const QString &instance, const QString &record,
                               const QString &kind, qint64 recordedAt, qint64 receivedAt,
                               const QString &source, const QJsonObject &payload,
                               bool valid) -> bool {
        void *stmt = nullptr;
        // 方案 §3.4：迁移行的归属。旧三表里**没有** module_id，也没有
        // device_id→module_id 的可信映射（旧 device_id 是设备号，bound_devices
        // 存的是 module_uid 指纹，两者不同源），所以无法把历史行还原到某个模块。
        // 用 -1 作为"迁移行、无模块归属"的显式哨兵（区别于 0 = 宿主手工录入）：
        //   - instance 保留旧行的真实 device_id（能还原的信息不丢）;
        //   - 读取侧 queryModuleRecords 的 legacy 分支显式包含 module_id<=0 的
        //     内置三种 record，保证迁移后旧数据仍能读出来（§3.4「旧表适配」）。
        if (!store_->prepare(QStringLiteral(
                "INSERT INTO module_records(module_id, instance, record, kind, schema_version,"
                " retention_days, recorded_at, received_at, source, payload, valid)"
                " VALUES(-1,?,?,?,1,365,?,?,?,?,?)"), &stmt)) {
            return false;
        }
        store_->bindText(stmt, 1, instance.isEmpty() ? QStringLiteral("legacy") : instance);
        store_->bindText(stmt, 2, record);
        store_->bindText(stmt, 3, kind);
        store_->bindInt(stmt, 4, recordedAt);
        store_->bindInt(stmt, 5, receivedAt);
        store_->bindText(stmt, 6, source.isEmpty() ? QStringLiteral("unknown") : source);
        store_->bindText(stmt, 7, QString::fromUtf8(
            QJsonDocument(payload).toJson(QJsonDocument::Compact)));
        store_->bindInt(stmt, 8, valid ? 1 : 0);
        const bool ok = !store_->step(stmt) && store_->lastSqliteCode() == 101;
        store_->finalize(stmt);
        return ok;
    };
    // samples -> sample.environment（旧表未记录 module_id，迁为 -1=无模块归属）
    {
        QString where;
        if (buildWhere(plans[0], &where)) {
            void *stmt = nullptr;
            const QString sql = QStringLiteral(
                "SELECT rowid, received_at_ms, sample_seq, device_id, temperature_c, humidity_rh,"
                " pressure_hpa, light_lux, battery_v, battery_pct, source, valid FROM samples%1")
                .arg(where);
            if (!store_->prepare(sql, &stmt)) return fail();
            qint64 maxRowid = readMeta(QString::fromLatin1(plans[0].watermarkKey)).toLongLong();
            while (store_->step(stmt)) {
                const qint64 rowid = store_->columnInt(stmt, 0);
                QJsonObject payload;
                if (!store_->columnIsNull(stmt, 2)) payload.insert(QStringLiteral("sample_seq"), store_->columnInt(stmt, 2));
                if (!store_->columnIsNull(stmt, 3)) payload.insert(QStringLiteral("device_id"), store_->columnText(stmt, 3));
                if (!store_->columnIsNull(stmt, 4)) payload.insert(QStringLiteral("temperature_c"), store_->columnDouble(stmt, 4));
                if (!store_->columnIsNull(stmt, 5)) payload.insert(QStringLiteral("humidity_rh"), store_->columnDouble(stmt, 5));
                if (!store_->columnIsNull(stmt, 6)) payload.insert(QStringLiteral("pressure_hpa"), store_->columnDouble(stmt, 6));
                if (!store_->columnIsNull(stmt, 7)) payload.insert(QStringLiteral("light_lux"), store_->columnDouble(stmt, 7));
                if (!store_->columnIsNull(stmt, 8)) payload.insert(QStringLiteral("battery_v"), store_->columnDouble(stmt, 8));
                if (!store_->columnIsNull(stmt, 9)) payload.insert(QStringLiteral("battery_pct"), double(store_->columnInt(stmt, 9)));
                const QString source = store_->columnText(stmt, 10);
                const bool valid = store_->columnInt(stmt, 11) != 0;
                const qint64 at = store_->columnInt(stmt, 1);
                if (!insert(store_->columnText(stmt, 3), QStringLiteral("sample.environment"),
                            QStringLiteral("sample"), at, at, source, payload, valid)) {
                    store_->finalize(stmt);
                    return fail();
                }
                maxRowid = qMax(maxRowid, rowid);
            }
            store_->finalize(stmt);
            if (!writeMeta(QString::fromLatin1(plans[0].watermarkKey), QString::number(maxRowid)))
                return fail();
        }
    }

    // measurements -> measurement.blood_pressure
    {
        QString where;
        if (buildWhere(plans[1], &where)) {
            void *stmt = nullptr;
            const QString sql = QStringLiteral(
                "SELECT rowid, received_at_ms, measured_at_ms, source, device_id, device_model, unit,"
                " systolic, diastolic, pulse, valid FROM measurements%1").arg(where);
            if (!store_->prepare(sql, &stmt)) return fail();
            qint64 maxRowid = readMeta(QString::fromLatin1(plans[1].watermarkKey)).toLongLong();
            while (store_->step(stmt)) {
                const qint64 rowid = store_->columnInt(stmt, 0);
                QJsonObject payload;
                if (!store_->columnIsNull(stmt, 4)) payload.insert(QStringLiteral("device_id"), store_->columnText(stmt, 4));
                if (!store_->columnIsNull(stmt, 5)) payload.insert(QStringLiteral("device_model"), store_->columnText(stmt, 5));
                if (!store_->columnIsNull(stmt, 6)) payload.insert(QStringLiteral("unit"), store_->columnText(stmt, 6));
                if (!store_->columnIsNull(stmt, 7)) payload.insert(QStringLiteral("systolic"), store_->columnDouble(stmt, 7));
                if (!store_->columnIsNull(stmt, 8)) payload.insert(QStringLiteral("diastolic"), store_->columnDouble(stmt, 8));
                if (!store_->columnIsNull(stmt, 9)) payload.insert(QStringLiteral("pulse"), store_->columnDouble(stmt, 9));
                const qint64 received = store_->columnInt(stmt, 1);
                const qint64 recorded = store_->columnIsNull(stmt, 2) ? received : store_->columnInt(stmt, 2);
                if (!store_->columnIsNull(stmt, 2)) payload.insert(QStringLiteral("measured_at"), recorded);
                const QString source = store_->columnText(stmt, 3);
                const bool valid = store_->columnInt(stmt, 10) != 0;
                if (!insert(store_->columnText(stmt, 4), QStringLiteral("measurement.blood_pressure"),
                            QStringLiteral("measurement"), recorded, received, source, payload, valid)) {
                    store_->finalize(stmt);
                    return fail();
                }
                maxRowid = qMax(maxRowid, rowid);
            }
            store_->finalize(stmt);
            if (!writeMeta(QString::fromLatin1(plans[1].watermarkKey), QString::number(maxRowid)))
                return fail();
        }
    }

    // readings -> reading.generic
    {
        QString where;
        if (buildWhere(plans[2], &where)) {
            void *stmt = nullptr;
            const QString sql = QStringLiteral(
                "SELECT rowid, received_at_ms, measured_at_ms, source, device_id, device_model,"
                " metric, value, unit, valid FROM readings%1").arg(where);
            if (!store_->prepare(sql, &stmt)) return fail();
            qint64 maxRowid = readMeta(QString::fromLatin1(plans[2].watermarkKey)).toLongLong();
            while (store_->step(stmt)) {
                const qint64 rowid = store_->columnInt(stmt, 0);
                QJsonObject payload;
                if (!store_->columnIsNull(stmt, 4)) payload.insert(QStringLiteral("device_id"), store_->columnText(stmt, 4));
                if (!store_->columnIsNull(stmt, 5)) payload.insert(QStringLiteral("device_model"), store_->columnText(stmt, 5));
                if (!store_->columnIsNull(stmt, 6)) payload.insert(QStringLiteral("metric"), store_->columnText(stmt, 6));
                if (!store_->columnIsNull(stmt, 7)) payload.insert(QStringLiteral("value"), store_->columnDouble(stmt, 7));
                if (!store_->columnIsNull(stmt, 8)) payload.insert(QStringLiteral("unit"), store_->columnText(stmt, 8));
                const qint64 received = store_->columnInt(stmt, 1);
                const qint64 recorded = store_->columnIsNull(stmt, 2) ? received : store_->columnInt(stmt, 2);
                if (!store_->columnIsNull(stmt, 2)) payload.insert(QStringLiteral("measured_at"), recorded);
                const QString source = store_->columnText(stmt, 3);
                const bool valid = store_->columnInt(stmt, 9) != 0;
                if (!insert(store_->columnText(stmt, 4), QStringLiteral("reading.generic"),
                            QStringLiteral("reading"), recorded, received, source, payload, valid)) {
                    store_->finalize(stmt);
                    return fail();
                }
                maxRowid = qMax(maxRowid, rowid);
            }
            store_->finalize(stmt);
            if (!writeMeta(QString::fromLatin1(plans[2].watermarkKey), QString::number(maxRowid)))
                return fail();
        }
    }

    if (!writeMeta(QStringLiteral("legacy_module_records_migrated"), QStringLiteral("1")))
        return fail();
    // 30 天只读期从首次迁移算起，升级时不能重置。
    if (legacyMigratedAt <= 0
        && !writeMeta(QStringLiteral("legacy_migrated_at"),
                      QString::number(QDateTime::currentMSecsSinceEpoch()))) {
        return fail();
    }
    if (!store_->exec(QStringLiteral("COMMIT"))) return fail();
    return true;
}

int UserDatabase::pruneHistory(qint64 nowMs, qint64 retentionMs) {
    if (!isOpen() || externalWritesBlocked_ || retentionMs <= 0) return 0;
    const qint64 cutoff = nowMs - retentionMs;
    // 五张时间序列表在同一个事务里删；任何一张失败就整体回滚，
    // 避免出现"历史清了、读数没清"的半清理状态。
    static const struct TableCutoff {
        const char *table;
        const char *column;
    } tables[] = {
        {"module_history", "bucket_ms"},
        {"samples", "received_at_ms"},
        {"readings", "received_at_ms"},
        {"measurements", "received_at_ms"},
        {"audit", "at_ms"},
    };
    const auto tableExists = [this](const QString &name) {
        void *stmt = nullptr;
        if (!store_->prepare(QStringLiteral(
                "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?"), &stmt))
            return false;
        store_->bindText(stmt, 1, name);
        const bool exists = store_->step(stmt);
        store_->finalize(stmt);
        return exists;
    };
    if (!store_->exec(QStringLiteral("BEGIN IMMEDIATE"))) return 0;
    // 方案 §3.4：旧三表只读触发器会拒绝 DELETE；保留期清理属宿主维护动作，
    // 显式开维护窗口（授权行同事务，回滚/提交后即失效）。
    if (!setLegacyMaintenanceMode(true)) {
        store_->exec(QStringLiteral("ROLLBACK"));
        return 0;
    }
    int removed = 0;
    for (const auto &table : tables) {
        // 旧表 30 天后会被 DROP；清理时跳过不存在的表，避免整事务回滚。
        if (!tableExists(QString::fromLatin1(table.table))) continue;
        void *stmt = nullptr;
        const QString sql = QStringLiteral("DELETE FROM %1 WHERE %2 < ?")
                                .arg(QString::fromLatin1(table.table),
                                     QString::fromLatin1(table.column));
        if (!store_->prepare(sql, &stmt)) {
            store_->exec(QStringLiteral("ROLLBACK"));
            return 0;
        }
        store_->bindInt(stmt, 1, cutoff);
        const bool ok = !store_->step(stmt) && store_->lastSqliteCode() == 101;
        const int changes = ok ? store_->changes() : 0;
        store_->finalize(stmt);
        if (!ok) {
            store_->exec(QStringLiteral("ROLLBACK"));
            return 0;
        }
        removed += changes;
    }
    // 方案 §3.4：旧三表的内容现在（迁移后 / 新写入）都存在 module_records 里。
    // 只清"用户级"行（module_id<=0：迁移行、宿主机手工录入），模块自身行由
    // pruneModuleRecords 按 min(用户设置, 记录 retention_days) 单独清理 ——
    // 否则同一条旧数据在旧表被清、在通用表却留着，用户设置形同虚设。
    {
        void *stmt = nullptr;
        if (!store_->prepare(QStringLiteral(
                "DELETE FROM module_records WHERE recorded_at < ? AND module_id <= 0"), &stmt)) {
            store_->exec(QStringLiteral("ROLLBACK"));
            return 0;
        }
        store_->bindInt(stmt, 1, cutoff);
        const bool ok = !store_->step(stmt) && store_->lastSqliteCode() == 101;
        const int changes = ok ? store_->changes() : 0;
        store_->finalize(stmt);
        if (!ok) {
            store_->exec(QStringLiteral("ROLLBACK"));
            return 0;
        }
        removed += changes;
    }
    if (!setLegacyMaintenanceMode(false)) {
        store_->exec(QStringLiteral("ROLLBACK"));
        return 0;
    }
    if (!store_->exec(QStringLiteral("COMMIT"))) {
        store_->exec(QStringLiteral("ROLLBACK"));
        return 0;
    }
    return removed;
}

int UserDatabase::pruneLegacyTables(qint64 nowMs, int retentionDays) {
    if (!isOpen() || externalWritesBlocked_) return 0;
    qint64 migratedAt = 0;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "SELECT value FROM meta WHERE key='legacy_migrated_at'"), &stmt))
        return 0;
    if (store_->step(stmt)) migratedAt = store_->columnText(stmt, 0).toLongLong();
    store_->finalize(stmt);
    if (migratedAt <= 0) return 0;
    const qint64 day = 24LL * 60 * 60 * 1000;
    if (nowMs - migratedAt < qMax(1, retentionDays) * day) return 0;

    // 方案 §3.7：DROP 前必须把迁移之后新写入的旧表行补齐，否则用户会丢数据。
    if (!migrateLegacyRecords()) {
        qWarning("legacy prune skipped: incremental migration failed");
        return 0;
    }

    const auto tableExists = [this](const QString &name) {
        void *existsStmt = nullptr;
        if (!store_->prepare(QStringLiteral(
                "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?"), &existsStmt))
            return false;
        store_->bindText(existsStmt, 1, name);
        const bool exists = store_->step(existsStmt);
        store_->finalize(existsStmt);
        return exists;
    };
    // 第 4 条（P2）：DROP 不可恢复，必须确认源表的每一行都已经落到
    // module_records。原实现只看 exec 的返回值就 DROP：一旦迁移被跳过
    // （例如探测 prepare 失败被当成「没有新数据」），旧表是唯一副本，
    // DROP 之后数据永久丢失。
    // 只比行数（源 ≤ 已迁移），不比对内容：迁移是增量+幂等的，
    // 行数覆盖是「可以安全删除」的必要条件；行数不足一律拒绝。
    const auto countRows = [this](const QString &sql) -> qint64 {
        void *countStmt = nullptr;
        if (!store_->prepare(sql, &countStmt)) return -1;
        qint64 count = -1;
        if (store_->step(countStmt)) count = store_->columnInt(countStmt, 0);
        store_->finalize(countStmt);
        return count;
    };
    if (!store_->exec(QStringLiteral("BEGIN IMMEDIATE"))) return 0;
    static const struct LegacyTable {
        const char *table;
        const char *record;   // 迁移后落在 module_records 里的 record 名
    } legacyTables[] = {
        {"samples", "sample.environment"},
        {"measurements", "measurement.blood_pressure"},
        {"readings", "reading.generic"},
    };
    int dropped = 0;
    int refused = 0;
    for (const auto &legacy : legacyTables) {
        const QString name = QString::fromLatin1(legacy.table);
        if (!tableExists(name)) continue;
        const qint64 sourceRows = countRows(QStringLiteral("SELECT count(*) FROM %1").arg(name));
        // 迁移行用 module_id=-1（无模块归属），宿主手工录入用 0；两者都算"已迁移"。
        const qint64 migratedRows = countRows(
            QStringLiteral("SELECT count(*) FROM module_records"
                           " WHERE module_id<=0 AND record='%1'")
                .arg(QString::fromLatin1(legacy.record)));
        if (sourceRows < 0 || migratedRows < 0 || migratedRows < sourceRows) {
            // 源表里还有没迁走的行（或核验查询本身失败）：保留该表。
            qWarning("legacy prune refused for %s: source=%s migrated=%s",
                     legacy.table, qPrintable(QString::number(sourceRows)),
                     qPrintable(QString::number(migratedRows)));
            // 方案 §3.4：迁移/删除必须留审计痕迹（只记动作与结果，不记数据值）。
            if (audit_)
                audit_->record(openUserId_, security::AuditAction::MigrateData,
                               QStringLiteral("legacy.prune"),
                               security::AuditResult::Failed);
            ++refused;
            continue;
        }
        // 方案 §3.4 / 交付自检：先 DROP TRIGGER 再 DROP TABLE。SQLite 的
        // DROP TABLE 会连带删掉附着触发器，但显式先删有两个好处：
        //   1) 语义明确（"解除只读"先于"删表"），不依赖实现细节；
        //   2) 中途 DROP TABLE 失败时不会留下"表已删、触发器还在"的半状态。
        for (const char *event : {"insert", "update", "delete"}) {
            store_->exec(QStringLiteral("DROP TRIGGER IF EXISTS legacy_readonly_%1_%2")
                             .arg(name, QLatin1String(event)));
        }
        if (store_->exec(QStringLiteral("DROP TABLE %1").arg(name))) ++dropped;
        else ++refused;
    }
    // 有表被拒绝时保留 legacy_migrated_at：下次打开会重新核验，
    // 否则被跳过的表永远不再检查（migratedAt<=0 直接 return 0）。
    if (refused == 0)
        store_->exec(QStringLiteral("DELETE FROM meta WHERE key='legacy_migrated_at'"));
    if (!store_->exec(QStringLiteral("COMMIT"))) {
        store_->exec(QStringLiteral("ROLLBACK"));
        return 0;
    }
    return dropped;
}

bool UserDatabase::legacyHistoryMigrated() const {
    if (!isOpen()) return false;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "SELECT value FROM meta WHERE key='legacy_history_migrated'"), &stmt))
        return false;
    const bool migrated = store_->step(stmt) && store_->columnText(stmt, 0) == QLatin1String("1");
    store_->finalize(stmt);
    return migrated;
}

bool UserDatabase::markLegacyHistoryMigrated() {
    if (!isOpen()) return false;
    void *stmt = nullptr;
    if (!store_->prepare(QStringLiteral(
            "INSERT OR REPLACE INTO meta(key, value) VALUES('legacy_history_migrated','1')"), &stmt))
        return false;
    const bool ok = !store_->step(stmt) && store_->lastSqliteCode() == 101;
    store_->finalize(stmt);
    return ok;
}

bool UserDatabase::openForeign(const QString &userId, const QByteArray &dbKey) {
    // 已经打开 A 的会话时，不得切到 B —— 跨用户访问必须失败。
    if (isOpen() && openUserId_ != userId) return false;
    return openForSession(userId, dbKey);
}

QString UserDatabase::cipherVersion() const { return store_ ? store_->cipherVersion() : QString(); }


}  // namespace security
