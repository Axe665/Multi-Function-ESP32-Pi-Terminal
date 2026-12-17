#include "core/DataSchema.h"
#include "core/ModuleDataApi.h"
#include "security/AuditLog.h"
#include "security/Backup.h"
#include "security/DeviceBinding.h"
#include "security/SessionManager.h"
#include "security/SqlCipherStore.h"
#include "security/UserDatabase.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

using namespace security;

namespace {

QByteArray keyOf(char c) { return QByteArray(32, c); }

QJsonObject manifest()
{
    const QByteArray json = R"json({
        "data_schema": {
            "version": 1,
            "records": {
                "measurement.blood_pressure": {
                    "kind": "measurement",
                    "retention_days": 365,
                    "fields": {
                        "systolic": {"type": "int", "min": 40, "max": 260, "required": true},
                        "diastolic": {"type": "int", "min": 20, "max": 200, "required": true},
                        "measured_at": {"type": "int"}
                    }
                }
            }
        }
    })json";
    return QJsonDocument::fromJson(json).object();
}

// 方案 §3.3：kv 只允许 data_schema.kv_keys 声明内的键。
// 在基础 manifest 上补一份 kv_keys，用来覆盖「未声明 / 超长键 / 超大值」三条拒绝规则。
QJsonObject manifestWithKvKeys()
{
    QJsonObject root = manifest();
    QJsonObject schema = root.value(QStringLiteral("data_schema")).toObject();
    // 注意：kv_keys 的键名口径是 ^[a-z][a-z0-9_]*$（DataSchema.cpp:20-24），
    // 不接受点号/大写 —— 与 ModuleDataApi::keyIsValid 的允许集合不一致。
    schema.insert(QStringLiteral("kv_keys"),
                  QJsonArray{QStringLiteral("ui_theme"), QStringLiteral("queue_name"),
                             QStringLiteral("blob")});
    root.insert(QStringLiteral("data_schema"), schema);
    return root;
}

const char *legacySampleSql()
{
    return R"sql(
        CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT NOT NULL);
        CREATE TABLE IF NOT EXISTS samples(
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            received_at_ms INTEGER NOT NULL,
            sample_seq INTEGER NOT NULL,
            device_id TEXT NOT NULL,
            temperature_c REAL, humidity_rh REAL, pressure_hpa REAL,
            light_lux REAL, battery_v REAL, battery_pct INTEGER,
            source TEXT NOT NULL DEFAULT 'unknown',
            valid INTEGER NOT NULL DEFAULT 1,
            invalid_reason TEXT
        );
        CREATE TABLE IF NOT EXISTS measurements(
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            received_at_ms INTEGER NOT NULL, measured_at_ms INTEGER,
            source TEXT NOT NULL DEFAULT 'unknown', device_id TEXT NOT NULL,
            device_model TEXT, unit TEXT,
            systolic REAL, diastolic REAL, pulse REAL,
            valid INTEGER NOT NULL DEFAULT 1, invalid_reason TEXT
        );
        CREATE TABLE IF NOT EXISTS readings(
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            received_at_ms INTEGER NOT NULL, measured_at_ms INTEGER,
            source TEXT NOT NULL DEFAULT 'unknown', device_id TEXT NOT NULL,
            device_model TEXT, metric TEXT NOT NULL, value REAL, unit TEXT,
            valid INTEGER NOT NULL DEFAULT 1, invalid_reason TEXT
        );
    )sql";
}

}  // namespace

namespace {
// 访问门控夹具（§4）：ModuleDataApi 全部读写都要过 ModuleUseGate；本测试只
// 验证记录/限流/迁移逻辑，因此给 "usera" 一个已批准的设备上下文（实例留空
// 表示旧调用方不限定实例）。
struct RecordsAccess {
    QTemporaryDir dir;
    UserDatabase db;
    SessionManager session{nullptr, nullptr};
    DeviceBindingManager binding;
    QString deviceUid = QStringLiteral("0123456789abcdef0123456789abcdef");
    RecordsAccess()
        : db(dir.path() + QStringLiteral("/access-db")),
          binding(QDir(dir.path()).filePath(QStringLiteral("device-registry.db")))
    {
        db.openForSession(QStringLiteral("usera"), keyOf('a'));
        session.begin(QStringLiteral("usera"), keyOf('a'), false);
        binding.setUserDatabase(&db);
        binding.bindFirst(deviceUid, 83, QStringLiteral("usera"), QStringLiteral("Owner"), false);
    }
};
}  // namespace

class ModuleRecordsTest final : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir dir_;
    std::unique_ptr<RecordsAccess> access_;
    void grantApi(ModuleDataApi *api)
    {
        api->setSessionManager(&access_->session);
        api->setDeviceBinding(&access_->binding);
        api->setDeviceUid(access_->deviceUid);
    }

private slots:
    void initTestCase()
    {
        QVERIFY(dir_.isValid());
        access_ = std::make_unique<RecordsAccess>();
    }
    void cleanupTestCase() { access_.reset(); }

    void queryModuleRecordsAcceptsAllRecords()
    {
        const QString root = dir_.filePath("all-records");
        UserDatabase db(root);
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QVERIFY(db.appendModuleRecord(83, QStringLiteral("bp-1"),
            QStringLiteral("measurement.blood_pressure"), QStringLiteral("measurement"),
            1, 365, now, now, QStringLiteral("device.auto"),
            QJsonObject{{QStringLiteral("systolic"), 120}, {QStringLiteral("diastolic"), 80}},
            true));
        QVERIFY(db.appendModuleRecord(83, QStringLiteral("bp-1"),
            QStringLiteral("measurement.blood_pressure"), QStringLiteral("measurement"),
            1, 365, now + 1, now + 1, QStringLiteral("device.auto"),
            QJsonObject{{QStringLiteral("systolic"), 130}, {QStringLiteral("diastolic"), 85}},
            true));
        const auto rows = db.queryModuleRecords(83, {}, {}, now - 1000, now + 1000, 10);
        QCOMPARE(rows.size(), 2);
    }

    void appDataAppendQuerySeries()
    {
        const QString root = dir_.filePath("appdata");
        UserDatabase db(root);
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));

        ModuleDataApi api(83, QStringLiteral("bp-1"));
        api.setDatabase(&db);
        grantApi(&api);
        api.setDataSchema(DataSchema::parseManifest(manifest()));

        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (int i = 0; i < 3; ++i) {
            const QVariantMap result = api.append(QStringLiteral("measurement.blood_pressure"),
                                                  {{QStringLiteral("systolic"), 120 + i},
                                                   {QStringLiteral("diastolic"), 80},
                                                   {QStringLiteral("measured_at"), now - (2 - i) * 3600LL * 1000}});
            QVERIFY2(result.value(QStringLiteral("ok")).toBool(),
                     qPrintable(result.value(QStringLiteral("error")).toString()));
            QVERIFY(result.value(QStringLiteral("id")).toLongLong() > 0);
        }

        const QVariantList rows = api.query(QStringLiteral("measurement.blood_pressure"),
                                            {{QStringLiteral("limit"), 10}});
        QCOMPARE(rows.size(), 3);
        const QVariantMap newest = rows.first().toMap();
        QCOMPARE(newest.value(QStringLiteral("systolic")).toInt(), 122);
        // 第 5 条：v3 写接口的 source 由宿主赋值（module.append），模块自填无效。
        QCOMPARE(newest.value(QStringLiteral("source")).toString(), QStringLiteral("module.append"));
        QVERIFY(newest.value(QStringLiteral("valid")).toBool());

        const QVariantList buckets = api.series(QStringLiteral("measurement.blood_pressure"),
                                                QStringLiteral("systolic"),
                                                {{QStringLiteral("spanMs"), 6LL * 3600 * 1000},
                                                 {QStringLiteral("stepMs"), 3600LL * 1000}});
        QCOMPARE(buckets.size(), 3);
        for (const QVariant &bucket : buckets) {
            const QVariantMap item = bucket.toMap();
            QCOMPARE(item.value(QStringLiteral("n")).toInt(), 1);
            QCOMPARE(item.value(QStringLiteral("mean")).toDouble(),
                     item.value(QStringLiteral("min")).toDouble());
        }
    }

    void appDataBatchIsAtomicAndBounded()
    {
        UserDatabase db(dir_.filePath("batch"));
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('g')));
        ModuleDataApi api(83, QStringLiteral("bp-1"));
        api.setDatabase(&db);
        grantApi(&api);
        api.setDataSchema(DataSchema::parseManifest(manifest()));

        const QVariantList good{
            QVariantMap{{QStringLiteral("systolic"), 120}, {QStringLiteral("diastolic"), 80}},
            QVariantMap{{QStringLiteral("systolic"), 121}, {QStringLiteral("diastolic"), 81}}};
        const QVariantMap added = api.appendBatch(QStringLiteral("measurement.blood_pressure"), good);
        QVERIFY(added.value(QStringLiteral("ok")).toBool());
        QCOMPARE(api.query(QStringLiteral("measurement.blood_pressure")).size(), 2);

        const QVariantList bad{
            QVariantMap{{QStringLiteral("systolic"), 122}, {QStringLiteral("diastolic"), 82}},
            QVariantMap{{QStringLiteral("systolic"), 123}}};
        const QVariantMap refused = api.appendBatch(QStringLiteral("measurement.blood_pressure"), bad);
        QVERIFY(!refused.value(QStringLiteral("ok")).toBool());
        QCOMPARE(refused.value(QStringLiteral("index")).toInt(), 1);
        QCOMPARE(api.query(QStringLiteral("measurement.blood_pressure")).size(), 2);

        QVariantList tooMany;
        for (int i = 0; i < 65; ++i)
            tooMany.append(QVariantMap{{QStringLiteral("systolic"), 120}, {QStringLiteral("diastolic"), 80}});
        QCOMPARE(api.appendBatch(QStringLiteral("measurement.blood_pressure"), tooMany)
                     .value(QStringLiteral("error")).toString(),
                 QStringLiteral("BATCH_LIMIT"));
    }

    void appDataRejectsUnknownAndMissingFields()
    {
        UserDatabase db(dir_.filePath("invalid"));
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('b')));
        ModuleDataApi api(83, QStringLiteral("bp-1"));
        api.setDatabase(&db);
        grantApi(&api);
        api.setDataSchema(DataSchema::parseManifest(manifest()));

        const QVariantMap unknown = api.append(QStringLiteral("measurement.blood_pressure"),
                                               {{QStringLiteral("systolic"), 120},
                                                {QStringLiteral("diastolic"), 80},
                                                {QStringLiteral("oops"), 1}});
        QVERIFY(!unknown.value(QStringLiteral("ok")).toBool());
        QVERIFY(unknown.value(QStringLiteral("error")).toString().startsWith(
            QStringLiteral("SCHEMA_UNKNOWN_FIELD")));

        const QVariantMap missing = api.append(QStringLiteral("measurement.blood_pressure"),
                                               {{QStringLiteral("systolic"), 120}});
        QVERIFY(!missing.value(QStringLiteral("ok")).toBool());
        QVERIFY(missing.value(QStringLiteral("error")).toString().startsWith(
            QStringLiteral("SCHEMA_REQUIRED_MISSING")));
    }

    void legacyApisWriteModuleRecords()
    {
        UserDatabase db(dir_.filePath("legacy-write"));
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('c')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        grantApi(&api);

        QVERIFY(api.appendSample({{QStringLiteral("temperature_c"), 22.5},
                                  {QStringLiteral("source"), QStringLiteral("device.auto")}}));
        QVERIFY(api.appendMeasurement({{QStringLiteral("systolic"), 120},
                                       {QStringLiteral("diastolic"), 80},
                                       {QStringLiteral("source"), QStringLiteral("device.manual")}}));
        QVERIFY(api.appendReading({{QStringLiteral("value"), 97.0},
                                   {QStringLiteral("unit"), QStringLiteral("%")},
                                   {QStringLiteral("source"), QStringLiteral("device.auto")}}));

        const auto samples = db.queryModuleRecords(80, QStringLiteral("inst-1"),
                                                   QStringLiteral("sample.environment"),
                                                   -1, QDateTime::currentMSecsSinceEpoch());
        QCOMPARE(samples.size(), 1);
        QCOMPARE(samples.first().payload.value(QStringLiteral("temperature_c")).toDouble(), 22.5);
        // 第 5 条：legacy 写入口的 source 由宿主赋值（module.legacy），不再透传模块值。
        QCOMPARE(samples.first().source, QStringLiteral("module.legacy"));

        const auto measurements = db.queryModuleRecords(80, QStringLiteral("inst-1"),
                                                        QStringLiteral("measurement.blood_pressure"),
                                                        -1, QDateTime::currentMSecsSinceEpoch());
        QCOMPARE(measurements.size(), 1);
        QCOMPARE(measurements.first().payload.value(QStringLiteral("systolic")).toInt(), 120);

        const auto readings = db.queryModuleRecords(80, QStringLiteral("inst-1"),
                                                    QStringLiteral("reading.generic"),
                                                    -1, QDateTime::currentMSecsSinceEpoch());
        QCOMPARE(readings.size(), 1);
        QCOMPARE(readings.first().payload.value(QStringLiteral("value")).toDouble(), 97.0);
    }

    void migrationCopiesLegacyRowsOnce()
    {
        const QString root = dir_.filePath("migration");
        const QString user = QStringLiteral("usermigrate");
        const QString path = root + QLatin1Char('/') + user + QStringLiteral("/data.db");
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));

        {
            SqlCipherStore store;
            QVERIFY(store.open(path, keyOf('d')));
            const QString schema = QString::fromLatin1(legacySampleSql());
            for (const QString &statement : schema.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
                const QString sql = statement.trimmed();
                if (sql.isEmpty()) continue;
                QVERIFY2(store.exec(sql), qPrintable(store.lastError()));
            }
            QVERIFY(store.exec(QStringLiteral(
                "INSERT INTO samples(received_at_ms, sample_seq, device_id, temperature_c, source, valid)"
                " VALUES(1000, 7, 'planter-1', 21.5, 'device.auto', 1)")));
            QVERIFY(store.exec(QStringLiteral(
                "INSERT INTO measurements(received_at_ms, measured_at_ms, source, device_id, unit,"
                " systolic, diastolic, valid) VALUES(2000, 1900, 'device.manual', 'bp-1', 'mmHg',"
                " 120, 80, 1)")));
            QVERIFY(store.exec(QStringLiteral(
                "INSERT INTO readings(received_at_ms, measured_at_ms, source, device_id, metric,"
                " value, unit, valid) VALUES(3000, 2900, 'device.auto', 'bp-1', 'spo2', 97, '%', 1)")));
        }

        UserDatabase db(root);
        QVERIFY(db.openForSession(user, keyOf('d')));
        const auto samples = db.queryModuleRecords(0, QStringLiteral("planter-1"),
                                                   QStringLiteral("sample.environment"),
                                                   -1, 10000);
        QCOMPARE(samples.size(), 1);
        QCOMPARE(samples.first().payload.value(QStringLiteral("temperature_c")).toDouble(), 21.5);
        QCOMPARE(samples.first().recordedAt, 1000);

        const auto measurements = db.queryModuleRecords(0, QStringLiteral("bp-1"),
                                                        QStringLiteral("measurement.blood_pressure"),
                                                        -1, 10000);
        QCOMPARE(measurements.size(), 1);
        QCOMPARE(measurements.first().payload.value(QStringLiteral("systolic")).toInt(), 120);

        const auto readings = db.queryModuleRecords(0, QStringLiteral("bp-1"),
                                                    QStringLiteral("reading.generic"),
                                                    -1, 10000);
        QCOMPARE(readings.size(), 1);
        QCOMPARE(readings.first().payload.value(QStringLiteral("value")).toDouble(), 97.0);

        // 幂等：再次调用/再次打开不应重复复制。
        QVERIFY(db.migrateLegacyRecords());
        const auto again = db.queryModuleRecords(0, QStringLiteral("planter-1"),
                                                 QStringLiteral("sample.environment"),
                                                 -1, 10000);
        QCOMPARE(again.size(), 1);
    }

    void backupRoundTripsModuleRecords()
    {
        const QString sourceRoot = dir_.filePath("backup-source");
        const QString backupPath = dir_.filePath("module-records.optbk");
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        {
            UserDatabase db(sourceRoot);
            QVERIFY(db.openForSession(QStringLiteral("userb"), keyOf('f')));
            ModuleDataApi api(83, QStringLiteral("bp-1"));
            api.setDatabase(&db);
            grantApi(&api);
            api.setDataSchema(DataSchema::parseManifest(manifest()));
            QVERIFY(api.append(QStringLiteral("measurement.blood_pressure"),
                               {{QStringLiteral("systolic"), 130},
                                {QStringLiteral("diastolic"), 85},
                                {QStringLiteral("measured_at"), now - 60000}})
                        .value(QStringLiteral("ok")).toBool());
            QCOMPARE(Backup::create(db, backupPath, QStringLiteral("backup password")),
                     Backup::Result::Ok);
        }

        UserDatabase restored(dir_.filePath("backup-restore"));
        QVERIFY(restored.openForSession(QStringLiteral("userb"), keyOf('f')));
        QCOMPARE(Backup::restore(&restored, backupPath, QStringLiteral("backup password"),
                                 QStringLiteral("userb")),
                 Backup::Result::Ok);
        const auto rows = restored.queryModuleRecords(83, QStringLiteral("bp-1"),
                                                      QStringLiteral("measurement.blood_pressure"),
                                                      -1, now + 1000);
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first().payload.value(QStringLiteral("systolic")).toInt(), 130);
        // 第 5 条：v3 写接口的 source 由宿主赋值，备份恢复后仍是 module.append。
        QCOMPARE(rows.first().source, QStringLiteral("module.append"));
    }

    void purgeClearsModuleRecordsAndHistory()
    {
        UserDatabase db(dir_.filePath("purge"));
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('p')));
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QVERIFY(db.addHistorySample(now - 60000, 21.5));

        ModuleDataApi api(83, QStringLiteral("bp-1"));
        api.setDatabase(&db);
        grantApi(&api);
        api.setDataSchema(DataSchema::parseManifest(manifest()));
        QVERIFY(api.append(QStringLiteral("measurement.blood_pressure"),
                           {{QStringLiteral("systolic"), 120},
                            {QStringLiteral("diastolic"), 80},
                            {QStringLiteral("measured_at"), now - 60000}})
                    .value(QStringLiteral("ok")).toBool());

        QVERIFY(db.purgeUserData());
        QVERIFY(db.allModuleRecords().isEmpty());
        QVERIFY(db.historySeries(now, 7 * 24 * 3600 * 1000, 60000).isEmpty());
        QVERIFY(db.queryRecent(10).isEmpty());

        // 清空后库仍可使用，不是“清完就坏”的一次性状态。
        QVERIFY(api.append(QStringLiteral("measurement.blood_pressure"),
                           {{QStringLiteral("systolic"), 121},
                            {QStringLiteral("diastolic"), 81},
                            {QStringLiteral("measured_at"), now}})
                    .value(QStringLiteral("ok")).toBool());
        QCOMPARE(db.allModuleRecords().size(), 1);
    }

    void backupFreezeRejectsModuleWrites()
    {
        UserDatabase db(dir_.filePath("freeze"));
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('z')));
        ModuleDataApi api(83, QStringLiteral("bp-1"));
        api.setDatabase(&db);
        grantApi(&api);
        api.setDataSchema(DataSchema::parseManifest(manifest()));

        db.setExternalWritesBlocked(true);
        const QVariantMap blocked = api.append(
            QStringLiteral("measurement.blood_pressure"),
            {{QStringLiteral("systolic"), 120}, {QStringLiteral("diastolic"), 80}});
        QVERIFY(!blocked.value(QStringLiteral("ok")).toBool());
        QCOMPARE(blocked.value(QStringLiteral("error")).toString(),
                 QStringLiteral("BUSY_BACKUP"));
        QCOMPARE(api.lastError(), QStringLiteral("BUSY_BACKUP"));
        QVERIFY(db.allModuleRecords().isEmpty());

        db.setExternalWritesBlocked(false);
        QVERIFY(api.append(QStringLiteral("measurement.blood_pressure"),
                           {{QStringLiteral("systolic"), 120},
                            {QStringLiteral("diastolic"), 80}})
                    .value(QStringLiteral("ok")).toBool());
    }

    void retentionUsesShorterOfRecordAndUser()
    {
        UserDatabase db(dir_.filePath("retention"));
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('e')));
        ModuleDataApi api(83, QStringLiteral("bp-1"));
        api.setDatabase(&db);
        grantApi(&api);
        api.setDataSchema(DataSchema::parseManifest(manifest()));

        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const qint64 day = 24LL * 3600 * 1000;
        // record retention=365，用户=30：60 天前必须被删。
        QVERIFY(api.append(QStringLiteral("measurement.blood_pressure"),
                           {{QStringLiteral("systolic"), 120},
                            {QStringLiteral("diastolic"), 80},
                            {QStringLiteral("measured_at"), now - 60 * day}})
                    .value(QStringLiteral("ok")).toBool());
        // 10 天前保留。
        QVERIFY(api.append(QStringLiteral("measurement.blood_pressure"),
                           {{QStringLiteral("systolic"), 121},
                            {QStringLiteral("diastolic"), 81},
                            {QStringLiteral("measured_at"), now - 10 * day}})
                    .value(QStringLiteral("ok")).toBool());

        QCOMPARE(api.pruneRecords(30), 1);
        const QVariantList left = api.query(QStringLiteral("measurement.blood_pressure"),
                                            {{QStringLiteral("limit"), 10}});
        QCOMPARE(left.size(), 1);
        QCOMPARE(left.first().toMap().value(QStringLiteral("systolic")).toInt(), 121);
    }

    // 方案 §3.2：retention_days 是"端内原始数据保留期"，必须有调用方真正清理。
    // 用户显式保留期 >0 时取下限 min(用户, 记录)；用户选"永久保留"时一条不删。
    void pruneRespectsRetentionDays()
    {
        UserDatabase db(dir_.filePath("prune-retention"));
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('r')));
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const qint64 day = 24LL * 60 * 60 * 1000;
        const QJsonObject payload{{QStringLiteral("systolic"), 120},
                                 {QStringLiteral("diastolic"), 80}};
        // 用户保留期先设成 365 天（显式设置才会在"登录一次性清理"里生效）。
        db.setUserRetentionDays(365);
        // 记录自带 30 天保留期：60 天前的那条必须被清，10 天前的保留。
        // received_at 用 now，避免写入路径的节流清理提前触发（这里要断言显式清理）。
        QVERIFY(db.appendModuleRecord(83, QStringLiteral("bp-1"),
                                      QStringLiteral("measurement.blood_pressure"),
                                      QStringLiteral("measurement"), 1, 30,
                                      now - 60 * day, now,
                                      QStringLiteral("module.append"), payload, true));
        QVERIFY(db.appendModuleRecord(83, QStringLiteral("bp-1"),
                                      QStringLiteral("measurement.blood_pressure"),
                                      QStringLiteral("measurement"), 1, 30,
                                      now - 10 * day, now,
                                      QStringLiteral("module.append"), payload, true));

        QCOMPARE(db.pruneModuleRecordsIfDue(true), 1);
        QCOMPARE(db.queryModuleRecords(83, QStringLiteral("bp-1"),
                                       QStringLiteral("measurement.blood_pressure"),
                                       -1, now + 1000, 10)
                     .size(),
                 1);

        // 用户选「永久保留」：自动清理必须一条都不删（用户选择优先于模块声明）。
        db.setUserRetentionDays(0);
        QVERIFY(db.appendModuleRecord(83, QStringLiteral("bp-1"),
                                      QStringLiteral("measurement.blood_pressure"),
                                      QStringLiteral("measurement"), 1, 1,
                                      now - 400 * day, now,
                                      QStringLiteral("module.append"), payload, true));
        QCOMPARE(db.pruneModuleRecordsIfDue(true), 0);
        QCOMPARE(db.queryModuleRecords(83, QStringLiteral("bp-1"),
                                       QStringLiteral("measurement.blood_pressure"),
                                       -1, now + 1000, 10)
                     .size(),
                 2);
    }

    // 方案 §3.4「旧表保留 30 天只读」：触发器必须真的拒绝写入，而不是只写在文档里。
    void legacyTablesRejectWrites()
    {
        const QString root = dir_.filePath("legacy-readonly");
        const QString user = QStringLiteral("usera");
        const QString path = root + QLatin1Char('/') + user + QStringLiteral("/data.db");
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        {
            // 先用旧 schema 建库并写一行旧数据（此时触发器还不存在）。
            // UPDATE/DELETE 触发器是 per-row 的，表里没有行就永远不会触发，
            // 所以必须先有真实数据，否则用例会假绿。
            SqlCipherStore store;
            QVERIFY(store.open(path, keyOf('g')));
            const QString schema = QString::fromLatin1(legacySampleSql());
            for (const QString &statement : schema.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
                const QString sql = statement.trimmed();
                if (sql.isEmpty()) continue;
                QVERIFY2(store.exec(sql), qPrintable(store.lastError()));
            }
            QVERIFY(store.exec(QStringLiteral(
                "INSERT INTO samples(received_at_ms, sample_seq, device_id, temperature_c, source, valid)"
                " VALUES(1000, 7, 'planter-1', 21.5, 'device.auto', 1)")));
            store.close();
        }
        {
            UserDatabase db(root);
            QVERIFY(db.openForSession(user, keyOf('g')));
            QVERIFY(db.legacyTablesPresent());
            // appendSample 已转发到 module_records：旧表不再被写。
            SensorSample sample;
            sample.receivedAtMs = QDateTime::currentMSecsSinceEpoch();
            sample.sampleSeq = 1;
            sample.deviceId = QStringLiteral("sensor-2");
            sample.hasTemperature = true;
            sample.temperatureC = 22.5;
            // 有意识地调用已弃用 API：v3 起 appendSample 必须转发到 module_records
            // （旧三表不再写入），这是兼容层要保住的行为，不是遗留误用。
            QT_WARNING_PUSH
            QT_WARNING_DISABLE_DEPRECATED
            QVERIFY(db.appendSample(sample));
            QT_WARNING_POP
        }

        SqlCipherStore store;
        QVERIFY(store.open(path, keyOf('g')));
        const auto scalar = [&store](const QString &sql) -> qint64 {
            void *stmt = nullptr;
            if (!store.prepare(sql, &stmt)) return -1;
            qint64 value = -1;
            if (store.step(stmt)) value = store.columnInt(stmt, 0);
            store.finalize(stmt);
            return value;
        };
        // 三个事件各有一个触发器（登录时幂等创建）。
        QCOMPARE(scalar(QStringLiteral(
                     "SELECT count(*) FROM sqlite_master WHERE type='trigger'"
                     " AND name LIKE 'legacy_readonly_samples_%'")),
                 qint64(3));
        // 旧表内容仍原样保留（只读 ≠ 不可读、≠ 被删）；新写入全部落在通用表。
        QCOMPARE(scalar(QStringLiteral("SELECT count(*) FROM samples")), qint64(1));
        QVERIFY(scalar(QStringLiteral("SELECT count(*) FROM module_records"
                                      " WHERE record='sample.environment'")) >= qint64(2));
        // 缺失读数不能伪造 0（0 是有效读数）：payload 里根本不该出现该键。
        {
            void *stmt = nullptr;
            QVERIFY(store.prepare(QStringLiteral(
                "SELECT payload FROM module_records WHERE instance='sensor-2' LIMIT 1"), &stmt));
            QVERIFY(store.step(stmt));
            const QString payload = store.columnText(stmt, 0);
            store.finalize(stmt);
            QVERIFY2(!payload.contains(QStringLiteral("humidity_rh")), qPrintable(payload));
            QVERIFY2(payload.contains(QStringLiteral("temperature_c")), qPrintable(payload));
        }

        QVERIFY(!store.exec(QStringLiteral(
            "INSERT INTO samples(received_at_ms, sample_seq, device_id) VALUES(2,2,'x')")));
        QVERIFY2(store.lastError().contains(QStringLiteral("legacy_table_readonly")),
                 qPrintable(store.lastError()));
        QVERIFY(!store.exec(QStringLiteral("UPDATE samples SET sample_seq=8")));
        QVERIFY2(store.lastError().contains(QStringLiteral("legacy_table_readonly")),
                 qPrintable(store.lastError()));
        QVERIFY(!store.exec(QStringLiteral("DELETE FROM samples")));
        QVERIFY2(store.lastError().contains(QStringLiteral("legacy_table_readonly")),
                 qPrintable(store.lastError()));
        // 只读 ≠ 不可读：SELECT 仍然可用，行数也没变。
        QVERIFY(store.exec(QStringLiteral("SELECT count(*) FROM samples")));
        QCOMPARE(scalar(QStringLiteral("SELECT count(*) FROM samples")), qint64(1));
    }

    // 方案 §3.4：迁移后的旧数据必须仍能通过 legacy 读接口查出来。
    // 迁移行没有可还原的模块归属 → module_id=-1 哨兵 + 保留旧 instance(device_id)，
    // 模块查询（自己的 module_id + 自己的 instance）必须命中内置 legacy record。
    void migratedRecordsRemainQueryable()
    {
        const QString root = dir_.filePath("migrated-queryable");
        const QString user = QStringLiteral("usermigrate2");
        const QString path = root + QLatin1Char('/') + user + QStringLiteral("/data.db");
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        {
            SqlCipherStore store;
            QVERIFY(store.open(path, keyOf('m')));
            const QString schema = QString::fromLatin1(legacySampleSql());
            for (const QString &statement : schema.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
                const QString sql = statement.trimmed();
                if (sql.isEmpty()) continue;
                QVERIFY2(store.exec(sql), qPrintable(store.lastError()));
            }
            QVERIFY(store.exec(QStringLiteral(
                "INSERT INTO samples(received_at_ms, sample_seq, device_id, temperature_c, source, valid)"
                " VALUES(1000, 7, 'planter-1', 21.5, 'device.auto', 1)")));
        }

        UserDatabase db(root);
        QVERIFY(db.openForSession(user, keyOf('m')));
        // 模块自己的实例名是 bp-1，与旧 device_id('planter-1') 不同 —— 旧实现按
        // instance 过滤，这里会是空结果（迁移完谁也查不到）。
        const auto rows = db.queryModuleRecords(83, QStringLiteral("bp-1"),
                                                QStringLiteral("sample.environment"),
                                                -1, 10000, 10);
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first().moduleId, -1);                       // 无模块归属哨兵
        QCOMPARE(rows.first().instance, QStringLiteral("planter-1"));  // 旧 device_id 保留
        QCOMPARE(rows.first().payload.value(QStringLiteral("temperature_c")).toDouble(), 21.5);

        // 白名单之外的自定义 record 不会被当成 legacy 数据读出（§3.3 跨模块）。
        QVERIFY(db.queryModuleRecords(83, QStringLiteral("bp-1"),
                                      QStringLiteral("measurement.custom"), -1, 10000, 10)
                    .isEmpty());
    }

    // 方案 §3.3：≤100 条/秒/模块，且按 module_id 共享（同模块多实例共用配额，
    // 见 src/core/ModuleDataApi.cpp:158-166 的 rateWindows() 与 allowWrite()）。
    // 断言的是"配额"而不是"时钟"：把窗口放大到 10 分钟，避免慢机上窗口在
    // 100 次写库途中自然滚动，把第 101 条放进新窗口而偶发假绿。
    void appendRateLimitedPerModule()
    {
        ModuleDataApi::resetRateLimitsForTest();
        const QByteArray previousWindow = qgetenv("ORPI_RATE_WINDOW_MS");
        qputenv("ORPI_RATE_WINDOW_MS", "600000");
        const auto restore = qScopeGuard([previousWindow] {
            if (previousWindow.isEmpty()) qunsetenv("ORPI_RATE_WINDOW_MS");
            else qputenv("ORPI_RATE_WINDOW_MS", previousWindow);
            // 限流计数是进程级静态表：用完必须清掉，否则污染后面的用例。
            ModuleDataApi::resetRateLimitsForTest();
        });

        UserDatabase db(dir_.filePath("rate-limit"));
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('h')));
        ModuleDataApi api(83, QStringLiteral("bp-1"));
        api.setDatabase(&db);
        grantApi(&api);
        api.setDataSchema(DataSchema::parseManifest(manifest()));
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const auto fields = [now](int i) {
            return QVariantMap{{QStringLiteral("systolic"), 120 + (i % 10)},
                               {QStringLiteral("diastolic"), 80},
                               {QStringLiteral("measured_at"), now - i * 1000LL}};
        };

        for (int i = 0; i < 100; ++i) {
            const QVariantMap result = api.append(QStringLiteral("measurement.blood_pressure"),
                                                  fields(i));
            QVERIFY2(result.value(QStringLiteral("ok")).toBool(),
                     qPrintable(QStringLiteral("append %1 rejected by quota: %2")
                                    .arg(i)
                                    .arg(result.value(QStringLiteral("error")).toString())));
        }

        // 第 101 条：超出配额必须明确拒，且错误码是 RATE_LIMITED（不是笼统的 false）。
        const QVariantMap limited = api.append(QStringLiteral("measurement.blood_pressure"),
                                               fields(100));
        QVERIFY(!limited.value(QStringLiteral("ok")).toBool());
        QCOMPARE(limited.value(QStringLiteral("error")).toString(), QStringLiteral("RATE_LIMITED"));
        QCOMPARE(api.lastError(), QStringLiteral("RATE_LIMITED"));
        // 被拒的写入不能落库：库里恰好 100 条。
        QCOMPARE(api.query(QStringLiteral("measurement.blood_pressure"),
                           {{QStringLiteral("limit"), 200}})
                     .size(),
                 100);

        // 同 module_id 的另一个实例共用配额（这是"按模块计"而不是"按实例计"）。
        ModuleDataApi sameModule(83, QStringLiteral("bp-2"));
        sameModule.setDatabase(&db);
        grantApi(&sameModule);
        sameModule.setDataSchema(DataSchema::parseManifest(manifest()));
        const QVariantMap shared = sameModule.append(QStringLiteral("measurement.blood_pressure"),
                                                     fields(101));
        QVERIFY(!shared.value(QStringLiteral("ok")).toBool());
        QCOMPARE(shared.value(QStringLiteral("error")).toString(), QStringLiteral("RATE_LIMITED"));

        // 另一个模块不受牵连：限流 scope 必须是 module_id。
        ModuleDataApi otherModule(84, QStringLiteral("bp-1"));
        otherModule.setDatabase(&db);
        grantApi(&otherModule);
        otherModule.setDataSchema(DataSchema::parseManifest(manifest()));
        const QVariantMap allowed = otherModule.append(QStringLiteral("measurement.blood_pressure"),
                                                       fields(102));
        QVERIFY2(allowed.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QStringLiteral("module 84 was throttled by module 83: %1")
                                .arg(allowed.value(QStringLiteral("error")).toString())));
    }

    // 方案 §3.3：kv 只允许 data_schema.kv_keys 声明内的键、键长 ≤64、值 ≤64 KiB。
    // 三个门槛各自的错误码必须可区分（src/core/ModuleDataApi.cpp:855-890）：
    //   KV_INVALID_KEY（名字非法/超长，先于声明检查）→ KV_UNDECLARED（未声明）
    //   → KV_TOO_LARGE（JSON 编码后 > 64 KiB）。
    void kvRejectsUndeclaredAndOversized()
    {
        UserDatabase db(dir_.filePath("kv-contract"));
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('k')));
        ModuleDataApi api(83, QStringLiteral("bp-1"));
        api.setDatabase(&db);
        grantApi(&api);
        const DataSchema schema = DataSchema::parseManifest(manifestWithKvKeys());
        QVERIFY2(schema.isValid(), qPrintable(schema.errorString()));
        api.setDataSchema(schema);

        // 声明层与写入层的键名口径已统一（DataSchema 的 kvKeyIsValid 与
        // ModuleDataApi::keyIsValid 逐字一致）：点号/连字符/大写都可声明。
        // 之前两套口径不一致，"ui.theme" 声明不出来、KV_INVALID_KEY 永远不可达。
        {
            QJsonObject root = manifest();
            QJsonObject dataSchema = root.value(QStringLiteral("data_schema")).toObject();
            dataSchema.insert(QStringLiteral("kv_keys"),
                              QJsonArray{QStringLiteral("ui.theme"),
                                         QStringLiteral("last-device-model")});
            root.insert(QStringLiteral("data_schema"), dataSchema);
            const DataSchema dotted = DataSchema::parseManifest(root);
            QVERIFY2(dotted.isValid(), qPrintable(dotted.errorString()));
            QVERIFY(dotted.kvKeys().contains(QStringLiteral("ui.theme")));
            QVERIFY(dotted.kvKeys().contains(QStringLiteral("last-device-model")));
        }
        {
            // 两端都仍拒绝真正非法的键名（空格/斜杠/中文），声明层先拦。
            QJsonObject root = manifest();
            QJsonObject dataSchema = root.value(QStringLiteral("data_schema")).toObject();
            for (const QString &bad : {QStringLiteral("ui theme"), QStringLiteral("a/b"),
                                       QStringLiteral("主题")}) {
                dataSchema.insert(QStringLiteral("kv_keys"), QJsonArray{bad});
                root.insert(QStringLiteral("data_schema"), dataSchema);
                const DataSchema reject = DataSchema::parseManifest(root);
                QVERIFY2(!reject.isValid(), qPrintable(bad));
                QVERIFY2(reject.errorString().contains(QStringLiteral("kv_keys")),
                         qPrintable(reject.errorString()));
            }
        }

        // 基线：声明内的键能正常读写，避免后面几条因为"全都拒"而假绿。
        QVERIFY2(api.setValue(QStringLiteral("ui_theme"), QStringLiteral("dark")),
                 qPrintable(api.lastError()));
        QCOMPARE(api.value(QStringLiteral("ui_theme")).toString(), QStringLiteral("dark"));
        QVERIFY(api.keys().contains(QStringLiteral("ui_theme")));

        // 未声明 → KV_UNDECLARED，且读侧不可见（返回 fallback）。
        QVERIFY(!api.setValue(QStringLiteral("ui_unknown"), 1));
        QCOMPARE(api.lastError(), QStringLiteral("KV_UNDECLARED"));
        QCOMPARE(api.value(QStringLiteral("ui_unknown"), QStringLiteral("fallback")).toString(),
                 QStringLiteral("fallback"));
        QVERIFY(!api.keys().contains(QStringLiteral("ui_unknown")));

        // 键长 > 64 → KV_INVALID_KEY（keyIsValid 在声明检查之前）。
        QVERIFY(!api.setValue(QString(65, QLatin1Char('k')), 1));
        QCOMPARE(api.lastError(), QStringLiteral("KV_INVALID_KEY"));
        // 恰好 64 字符不越界：进入的是"未声明"分支（锁住没有把上限写成 63）。
        QVERIFY(!api.setValue(QString(64, QLatin1Char('k')), 1));
        QCOMPARE(api.lastError(), QStringLiteral("KV_UNDECLARED"));
        // 非法字符（空格/斜杠/中文）同样在 keyIsValid 被拒。
        QVERIFY(!api.setValue(QStringLiteral("ui theme"), 1));
        QCOMPARE(api.lastError(), QStringLiteral("KV_INVALID_KEY"));
        QVERIFY(!api.setValue(QStringLiteral("../etc/shadow"), 1));
        QCOMPARE(api.lastError(), QStringLiteral("KV_INVALID_KEY"));
        QVERIFY(!api.setValue(QStringLiteral("主题"), 1));
        QCOMPARE(api.lastError(), QStringLiteral("KV_INVALID_KEY"));

        // 值 > 64 KiB（按 JSON 编码后计）→ KV_TOO_LARGE，且不能落库。
        QVERIFY(!api.setValue(QStringLiteral("blob"), QString(70 * 1024, QLatin1Char('x'))));
        QCOMPARE(api.lastError(), QStringLiteral("KV_TOO_LARGE"));
        QVERIFY(api.value(QStringLiteral("blob")).isNull());
        // 上限内的大值仍可写：上限是 64 KiB 而不是更小。
        const QString bigValue(48 * 1024, QLatin1Char('y'));
        QVERIFY2(api.setValue(QStringLiteral("blob"), bigValue), qPrintable(api.lastError()));
        QCOMPARE(api.value(QStringLiteral("blob")).toString().size(), bigValue.size());
    }

    // 方案 §3.4：`migrate_legacy_records()` 失败不阻塞登录，但要留下
    // legacyMigrationFailed() 状态，并由会话层记一条 data.migrate/failed 审计。
    // 造数方式：旧表存在且有行（探测阶段的 SELECT 1 会通过），但缺少迁移 SELECT
    // 需要的列 → 迁移在 prepare 阶段失败，走的正是"迁移失败但不挡登录"这条路径。
    void legacyMigrationFailureKeepsLogin()
    {
        const QString root = dir_.filePath("migration-failure");
        const QString user = QStringLiteral("userbroken");
        const QString path = root + QLatin1Char('/') + user + QStringLiteral("/data.db");
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        {
            SqlCipherStore store;
            QVERIFY(store.open(path, keyOf('n')));
            // 缺 temperature_c/humidity_rh/... ：迁移的 SELECT 列表在 prepare 阶段
            // 就会失败（src/security/UserDatabase.cpp:1874-1880），不会被当成"没有新数据"。
            QVERIFY2(store.exec(QStringLiteral(
                         "CREATE TABLE samples(received_at_ms INTEGER, sample_seq INTEGER,"
                         " device_id TEXT)")),
                     qPrintable(store.lastError()));
            QVERIFY(store.exec(QStringLiteral(
                "INSERT INTO samples(received_at_ms, sample_seq, device_id)"
                " VALUES(1000, 1, 'planter-1')")));
            store.close();
        }

        UserDatabase db(root);
        // 登录必须成功：迁移失败只降级，不能把用户挡在门外。
        QVERIFY2(db.openForSession(user, keyOf('n')), "migration failure blocked login");
        QVERIFY(db.isOpen());
        QVERIFY2(db.legacyMigrationFailed(), "legacyMigrationFailed() was not set");

        // 迁移失败不能让用户库变成不可用：新写入仍落在 module_records。
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QVERIFY(db.appendModuleRecord(83, QStringLiteral("bp-1"),
                                      QStringLiteral("measurement.blood_pressure"),
                                      QStringLiteral("measurement"), 1, 365, now, now,
                                      QStringLiteral("module.append"),
                                      QJsonObject{{QStringLiteral("systolic"), 120},
                                                  {QStringLiteral("diastolic"), 80}},
                                      true));
        QCOMPARE(db.queryModuleRecords(83, QStringLiteral("bp-1"),
                                       QStringLiteral("measurement.blood_pressure"), -1,
                                       now + 1000, 10)
                     .size(),
                 1);

        // 审计归属（这是本用例唯一"测不到端到端"的地方，写清楚免得误判）：
        // UserDatabase::openForSession 里那行迁移失败审计（UserDatabase.cpp:382-385）
        // 在"直接开库"路径上不会触发 —— 方法开头 close() 把 audit_ 清成 nullptr，
        // 而 audit_ 只有 audit() 被调用时才懒创建（同文件:1026-1030）。
        // 真正落审计的是会话层 SessionManager::openDatabase
        // （src/security/SessionManager.cpp:1460-1466），它拿 audit() 之后的句柄再记一条。
        // 因此这里断言：
        //   1. 库层不重复记录（避免上层已经记了、下层又记一次的重复审计）；
        //   2. 会话层用的那组 (action, target, result) 能通过审计白名单并落库，
        //      即上层那条审计在数据层是可行的。若 1 变红，说明审计已下沉到库层
        //      （更正确），把断言与注释一起改掉即可。
        AuditLog *log = db.audit();
        QVERIFY(log != nullptr);
        const auto entries = log->recent(50);
        bool databaseLayerAudited = false;
        for (const AuditEntry &entry : entries) {
            if (entry.action == QString::fromLatin1(AuditAction::MigrateData)
                && entry.result == QString::fromLatin1(AuditResult::Failed)) {
                databaseLayerAudited = true;
            }
        }
        // 库层现在自己记审计（openForSession 里显式调 audit() 而不是读空成员），
        // 所以这里断言「有」——之前断言「没有」是把死代码当成了契约。
        QVERIFY2(databaseLayerAudited,
                 "UserDatabase must record the migration failure in its own audit log");

        QVERIFY2(log->record(user, QString::fromLatin1(AuditAction::MigrateData),
                             QStringLiteral("legacy.module_records"),
                             QString::fromLatin1(AuditResult::Failed)),
                 "audit layer rejected the migrate/failed record used by the session layer");
        bool audited = false;
        for (const AuditEntry &entry : log->recent(50)) {
            if (entry.action == QString::fromLatin1(AuditAction::MigrateData)
                && entry.result == QString::fromLatin1(AuditResult::Failed)
                && entry.actor == user
                && entry.target == QStringLiteral("legacy.module_records")) {
                audited = true;
            }
        }
        QVERIFY2(audited, "migrate/failed audit entry was not persisted");
    }
};

QTEST_GUILESS_MAIN(ModuleRecordsTest)
#include "module_records_test.moc"
