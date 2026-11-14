#include "core/DataSchema.h"
#include "core/ModuleDataApi.h"
#include "security/Backup.h"
#include "security/SqlCipherStore.h"
#include "security/UserDatabase.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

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

class ModuleRecordsTest final : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir dir_;

private slots:
    void initTestCase() { QVERIFY(dir_.isValid()); }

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
};

QTEST_GUILESS_MAIN(ModuleRecordsTest)
#include "module_records_test.moc"
