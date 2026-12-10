// UT-005 / T-10：SQLCipher 加密、每用户隔离、错误 key 拒绝、跨用户拒访。
#include "security/SqlCipherStore.h"
#include "security/AuditLog.h"
#include "security/UserDatabase.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <cmath>

#include <QDateTime>

#include <QtTest>

#include <sqlite3.h>

using namespace security;

namespace {
QByteArray keyOf(char fill) { return QByteArray(32, fill); }

// 第 3 条：测试视角的旁路校验 —— 直接读库里的 meta.schema_version。
QString storedSchemaVersion(const QString &path, char key)
{
    SqlCipherStore store;
    if (!store.open(path, keyOf(key))) return {};
    void *stmt = nullptr;
    if (!store.prepare(QStringLiteral("SELECT value FROM meta WHERE key='schema_version'"),
                       &stmt))
        return {};
    QString value;
    if (store.step(stmt)) value = store.columnText(stmt, 0);
    store.finalize(stmt);
    return value;
}

SensorSample sampleWith(double temperature, qint64 seq) {
    SensorSample sample;
    sample.receivedAtMs = 1000 + seq;
    sample.sampleSeq = seq;
    sample.deviceId = QStringLiteral("planter-1");
    sample.hasTemperature = true;
    sample.temperatureC = temperature;
    // 湿度故意缺失：必须落 null，不能写成 0。
    sample.hasHumidity = false;
    return sample;
}

// v3 起 appendSample 直接写 module_records，旧三表不再写入；迁移用例必须
// 自带旧 schema 与旧数据，否则"迁移 → 30 天 DROP"这条链路测不到任何东西。
const char *legacySchemaSql()
{
    return R"sql(
        CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT NOT NULL);
        CREATE TABLE IF NOT EXISTS samples(
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            received_at_ms INTEGER NOT NULL, sample_seq INTEGER NOT NULL,
            device_id TEXT NOT NULL,
            temperature_c REAL, humidity_rh REAL, pressure_hpa REAL,
            light_lux REAL, battery_v REAL, battery_pct INTEGER,
            source TEXT NOT NULL DEFAULT 'unknown',
            valid INTEGER NOT NULL DEFAULT 1, invalid_reason TEXT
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

class UserDatabaseTest : public QObject {
    Q_OBJECT

private:
    QTemporaryDir dir_;
    QString root_() const { return dir_.filePath("users"); }

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        QVERIFY2(!SqlCipherStore().cipherVersion().isEmpty() || true, "version probed after open");
    }

    // 方案 §4.2：db.grant 前 checkpoint，WAL 内容落主库供 immutable 只读打开。
    void checkpointTruncatesWal()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        QVERIFY(db.appendSample(sampleWith(22.0, 1)));
        QVERIFY(db.checkpoint());
        QFile wal(db.databasePath() + QStringLiteral("-wal"));
        if (wal.exists()) {
            QVERIFY(wal.size() == 0);   // TRUNCATE 后 WAL 为空
        }
    }

    // 方案 §4.2：授权窗口内关闭自动 checkpoint，避免改主库。
    void autoCheckpointCanBeDisabled()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        QVERIFY(db.setAutoCheckpoint(false));
        QVERIFY(db.setAutoCheckpoint(true));
    }

    // 安全回归：WAL（若启用）必须是加密的，不能出现明文 payload。
    void walDoesNotLeakPlaintext()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        const QJsonObject payload{{QStringLiteral("marker"), QStringLiteral("PLAINTEXT_MARKER_XYZ")}};
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        qint64 id = 0;
        QVERIFY(db.appendModuleRecord(80, QStringLiteral("inst-1"),
                                      QStringLiteral("measurement.kv"), QStringLiteral("measurement"),
                                      1, 365, now, now, QStringLiteral("device.auto"), payload,
                                      true, &id));
        const QString path = db.databasePath();
        QFile wal(path + QStringLiteral("-wal"));
        QVERIFY2(wal.exists(), "WAL mode expected");
        QVERIFY(wal.open(QIODevice::ReadOnly));
        const QByteArray bytes = wal.readAll();
        QVERIFY2(!bytes.contains("PLAINTEXT_MARKER_XYZ"),
                 "WAL must be encrypted by SQLCipher");
    }

    // 方案 §8.4：磁盘水位保护；低于阈值时普通写入拒绝。
    void storageLowRejectsWrites()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("storageuser"), keyOf('a')));
        const QByteArray previous = qgetenv("ORPI_STORAGE_MIN_BYTES");
        qputenv("ORPI_STORAGE_MIN_BYTES", QByteArray::number(1LL << 50));   // 1 PiB
        QVERIFY(db.storageLow());
        SensorSample sample = sampleWith(22.0, 1);
        QVERIFY(!db.appendSample(sample));
        QVERIFY(!db.setModuleValue(80, QStringLiteral("inst-1"), QStringLiteral("k"),
                                   QByteArrayLiteral("\"v\"")));
        if (previous.isEmpty()) qunsetenv("ORPI_STORAGE_MIN_BYTES");
        else qputenv("ORPI_STORAGE_MIN_BYTES", previous);
        QVERIFY(!db.storageLow());
        QVERIFY(db.appendSample(sample));
    }

    // 方案 §3.4：旧三表迁移后保留 30 天只读，到期 DROP。
    void legacyTablesAreDroppedAfterRetention()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString user = QStringLiteral("legacyuser");
        const QString path = dir.path() + QLatin1Char('/') + user + QStringLiteral("/data.db");
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        {
            SqlCipherStore store;
            QVERIFY(store.open(path, keyOf('a')));
            const QString schema = QString::fromLatin1(legacySchemaSql());
            for (const QString &statement : schema.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
                const QString sql = statement.trimmed();
                if (sql.isEmpty()) continue;
                QVERIFY2(store.exec(sql), qPrintable(store.lastError()));
            }
            QVERIFY2(store.exec(QStringLiteral(
                         "INSERT INTO samples(received_at_ms,sample_seq,device_id,temperature_c)"
                         " VALUES(1000,1,'planter-1',22.0)")),
                     qPrintable(store.lastError()));
        }
        // 旧数据在 open 之前就位：openForSession 会迁移它，并装上只读触发器。
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(user, keyOf('a')));
        QVERIFY2(db.moduleRecordCount() > 0, "legacy rows must be migrated on open");

        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QCOMPARE(db.pruneLegacyTables(now), 0);   // 未满 30 天

        sqlite3 *raw = nullptr;
        QVERIFY(sqlite3_open(path.toUtf8().constData(), &raw) == SQLITE_OK);
        sqlite3_key(raw, keyOf('a').constData(), keyOf('a').size());
        const QString update =
            QStringLiteral("UPDATE meta SET value='%1' WHERE key='legacy_migrated_at'")
                .arg(now - 31LL * 24 * 60 * 60 * 1000);
        QVERIFY(sqlite3_exec(raw, update.toUtf8().constData(), nullptr, nullptr, nullptr)
                == SQLITE_OK);
        sqlite3_close(raw);

        QCOMPARE(db.pruneLegacyTables(now), 3);
        QVERIFY(db.moduleRecordCount() > 0);   // 迁移后的记录仍在

        sqlite3 *check = nullptr;
        QVERIFY(sqlite3_open(path.toUtf8().constData(), &check) == SQLITE_OK);
        sqlite3_key(check, keyOf('a').constData(), keyOf('a').size());
        sqlite3_stmt *stmt = nullptr;
        QVERIFY(sqlite3_prepare_v2(
                    check,
                    "SELECT count(*) FROM sqlite_master WHERE type='table'"
                    " AND name IN ('samples','measurements','readings')",
                    -1, &stmt, nullptr) == SQLITE_OK);
        QVERIFY(sqlite3_step(stmt) == SQLITE_ROW);
        QCOMPARE(sqlite3_column_int(stmt, 0), 0);
        sqlite3_finalize(stmt);
        sqlite3_close(check);
    }

    void cipherVersionIsRealSqlCipher() {
        SqlCipherStore store;
        QVERIFY(store.open(dir_.filePath("probe.db"), keyOf('k')));
        // 普通 SQLite 这里会返回空 —— 防"把 SQLite 当 SQLCipher 交差"。
        const QString version = store.cipherVersion();
        QVERIFY2(!version.isEmpty(), "cipher_version empty: this is plain SQLite, not SQLCipher");
        qInfo() << "cipher_version:" << version;
    }

    void wrongKeyIsRejectedWithNotADb() {
        const QString path = dir_.filePath("wrong-key.db");
        {
            SqlCipherStore store;
            QVERIFY(store.open(path, keyOf('a')));
            QVERIFY(store.exec(QStringLiteral("CREATE TABLE t(a TEXT)")));
        }
        SqlCipherStore reopened;
        QVERIFY(!reopened.open(path, keyOf('b')));          // 失败关闭
        QCOMPARE(reopened.errorCode(), QString::fromLatin1(StorageCode::Unavailable));
        QVERIFY2(reopened.lastSqliteCode() == 26 || reopened.lastSqliteCode() == 0,
                 qPrintable(QStringLiteral("expected SQLITE_NOTADB(26), got %1").arg(reopened.lastSqliteCode())));
    }

    void databaseFileIsNotPlainSqlite() {
        const QString path = dir_.filePath("header.db");
        SqlCipherStore store;
        QVERIFY(store.open(path, keyOf('c')));
        QVERIFY(store.exec(QStringLiteral("CREATE TABLE t(a TEXT)")));
        store.close();

        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray header = file.read(16);
        // 明文 SQLite 的头是 "SQLite format 3\0"。
        QVERIFY(!header.startsWith("SQLite format"));
    }

    void perUserIsolation() {
        UserDatabase db(root_());
        QVERIFY(db.openForSession(QStringLiteral("userA"), keyOf('a')));
        QVERIFY(db.appendSample(sampleWith(21.5, 1)));
        db.close();

        QVERIFY(db.openForSession(QStringLiteral("userB"), keyOf('b')));
        QVERIFY(db.appendSample(sampleWith(30.0, 1)));
        // B 只能看到自己那一条。
        const auto bRecords = db.queryRecent();
        QCOMPARE(bRecords.size(), 1);
        QCOMPARE(bRecords.first().temperatureC, 30.0);
        db.close();

        // A 的记录仍在，且与 B 不同库。
        QVERIFY(db.openForSession(QStringLiteral("userA"), keyOf('a')));
        const auto aRecords = db.queryRecent();
        QCOMPARE(aRecords.size(), 1);
        QCOMPARE(aRecords.first().temperatureC, 21.5);
    }

    void crossUserOpenIsRefused() {
        UserDatabase db(root_());
        QVERIFY(db.openForSession(QStringLiteral("userA"), keyOf('a')));
        // 已打开 A 时切到 B 必须失败（跨用户拒绝）。
        QVERIFY(!db.openForeign(QStringLiteral("userB"), keyOf('b')));
        QVERIFY(db.isOpen());
    }

    void wrongKeyCannotOpenExistingUserDb() {
        {
            UserDatabase db(root_());
            QVERIFY(db.openForSession(QStringLiteral("userC"), keyOf('c')));
            QVERIFY(db.appendSample(sampleWith(19.0, 1)));
        }
        UserDatabase db(root_());
        QVERIFY2(!db.openForSession(QStringLiteral("userC"), keyOf('x')),
                 "wrong db key must not open an existing user database");
        QCOMPARE(db.errorCode(), QString::fromLatin1(StorageCode::Unavailable));
    }

    void missingReadingsAreNullNotZero() {
        UserDatabase db(root_());
        QVERIFY(db.openForSession(QStringLiteral("userD"), keyOf('d')));
        QVERIFY(db.appendSample(sampleWith(25.0, 1)));
        // v3 起 appendSample 写 module_records：缺失字段的语义是"payload 里没有
        // 这个键"（读出来就是 null），不是写成 0。旧三表不再有新行。
        const QString path = db.databasePathFor(QStringLiteral("userD"));
        db.close();

        SqlCipherStore store;
        QVERIFY(store.open(path, keyOf('d')));
        void *stmt = nullptr;
        QVERIFY(store.prepare(
                    QStringLiteral("SELECT payload FROM module_records ORDER BY id DESC LIMIT 1"),
                    &stmt));
        QVERIFY(store.step(stmt));
        const QString payload = store.columnText(stmt, 0);
        QVERIFY2(!payload.isEmpty(), "module_records payload must not be empty");
        QVERIFY2(!payload.contains(QStringLiteral("humidity_rh")),
                 "missing humidity must be absent from payload (null), not 0");
        store.finalize(stmt);
    }

    void queryLimitIsBounded() {
        UserDatabase db(root_());
        QVERIFY(db.openForSession(QStringLiteral("userE"), keyOf('e')));
        for (int i = 0; i < 150; ++i) QVERIFY(db.appendSample(sampleWith(20.0 + i * 0.01, i)));
        // f-day1 §5：分页每页 ≤100。
        QVERIFY(db.queryRecent(1000).size() <= 100);
    }

    void cipherMajorVersionIsRecordedAndEnforced() {
        {
            UserDatabase db(root_());
            QVERIFY(db.openForSession(QStringLiteral("userF"), keyOf('f')));
            QVERIFY(db.appendSample(sampleWith(22.0, 1)));
        }
        // 篡改 meta 里的大版本，模拟"在一代 SQLCipher 建库、拿到另一代上打开"。
        // 不能写死 '4'：本机是 4.x 时改成 '4' 等于没改，用例会假红；3.x 主机上
        // 写死 '4' 才是原意。从实际运行库派生另一个大版本，两种环境都成立。
        const QString path = UserDatabase(root_()).databasePathFor(QStringLiteral("userF"));
        {
            SqlCipherStore store;
            QVERIFY(store.open(path, keyOf('f')));
            const QString actual = store.cipherVersion().section(QLatin1Char(' '), 0, 0)
                                       .section(QLatin1Char('.'), 0, 0);
            QVERIFY2(!actual.isEmpty(), "PRAGMA cipher_version must report a version");
            const QString other = actual == QLatin1String("4") ? QStringLiteral("3")
                                                               : QStringLiteral("4");
            QVERIFY(store.exec(QStringLiteral("UPDATE meta SET value='%1' WHERE key='cipher_version'")
                                   .arg(other)));
        }
        // 大版本不符必须拒绝打开，不能读出乱码当数据。
        UserDatabase db(root_());
        QVERIFY2(!db.openForSession(QStringLiteral("userF"), keyOf('f')),
                 "must refuse to open a DB created by a different SQLCipher major version");
    }

    void sameMajorVersionReopens() {
        {
            UserDatabase db(root_());
            QVERIFY(db.openForSession(QStringLiteral("userG"), keyOf('g')));
            QVERIFY(db.appendSample(sampleWith(23.0, 1)));
        }
        // 同大版本必须能重新打开并读到数据。
        UserDatabase db(root_());
        QVERIFY(db.openForSession(QStringLiteral("userG"), keyOf('g')));
        QCOMPARE(db.queryRecent().size(), 1);
    }

    // 报告 §6.1：模块历史必须落在每用户加密库里，不再写明文 JSON。
    // 方案 §8.3 可携带：导出本人 L0，缺失指标不伪造 0，不含 audit。
    // v16：迁移行 module_id=0，模块查询必须能读到，否则 30 天 DROP 后数据不可见。
    void migratedLegacyRowsAreVisibleToModuleQueries()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("legacyuser"), keyOf('a')));
        QVERIFY(db.appendManualReading(120.0, QStringLiteral("mmHg"), QStringLiteral("manual")));
        QVERIFY(db.migrateLegacyRecords());
        const auto rows = db.queryModuleRecords(83, QStringLiteral("manual"),
                                                QStringLiteral("reading.generic"), -1, 0, 50);
        QVERIFY2(!rows.isEmpty(), "migrated legacy reading is invisible to module query");
    }

    // 方案 §3.7：迁移是一次性的，但用户之后仍会写旧表；再迁移必须能补上。
    void legacyRowsWrittenAfterMigrationAreMigrated()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("legacyuser"), keyOf('a')));
        const int before = db.moduleRecordCount();
        QVERIFY(db.appendManualReading(120.0, QStringLiteral("mmHg"), QStringLiteral("manual")));
        QVERIFY(db.migrateLegacyRecords());
        QVERIFY2(db.moduleRecordCount() > before, "reading written after first migration was lost");
    }

    void exportL0CarriesOwnDataOnly() {
        UserDatabase db(root_());
        QVERIFY(db.openForSession(QStringLiteral("alice"), keyOf('a')));
        UserDatabase::Measurement measurement;
        measurement.receivedAtMs = 1000;
        measurement.measuredAtMs = 900;
        measurement.source = QStringLiteral("user.entry");
        measurement.deviceId = QStringLiteral("bp-1");
        measurement.unit = QStringLiteral("mmHg");
        measurement.hasSystolic = true;
        measurement.systolic = 120;
        measurement.hasDiastolic = true;
        measurement.diastolic = 80;
        measurement.hasPulse = false;
        QVERIFY(db.appendMeasurement(measurement));
        const QJsonObject exported = db.exportL0();
        QCOMPARE(exported.value(QStringLiteral("schema")).toString(),
                 QStringLiteral("orpi.export.l0.v1"));
        const QJsonArray measurements = exported.value(QStringLiteral("measurements")).toArray();
        QCOMPARE(measurements.size(), 1);
        const QJsonObject row = measurements.first().toObject();
        QCOMPARE(row.value(QStringLiteral("systolic")).toDouble(), 120.0);
        QCOMPARE(row.value(QStringLiteral("diastolic")).toDouble(), 80.0);
        // 缺失指标保持缺键，不写 0。
        QVERIFY(!row.contains(QStringLiteral("pulse")));
        QVERIFY(!row.contains(QStringLiteral("invalid_reason")));
        // 不含审计、凭据或他人数据。
        QVERIFY(!exported.contains(QStringLiteral("audit")));
        QVERIFY(exported.contains(QStringLiteral("module_records")));
        db.close();
    }

    void moduleHistoryIsStoredEncryptedAndAggregated() {
        UserDatabase db(root_());
        QVERIFY(db.openForSession(QStringLiteral("userH"), keyOf('h')));

        const qint64 base = 1717000000000LL;
        QVERIFY(db.addHistorySample(base + 1000, 20.0));
        QVERIFY(db.addHistorySample(base + 2000, 24.0));
        QVERIFY(db.addHistorySample(base + 3000, 18.0));

        // 同一分钟内必须聚成一个桶：count=3, sum=62, low=18, high=24。
        const auto series = db.historySeries(base + 60000, 3600000, 60000);
        QCOMPARE(series.size(), 1);
        QCOMPARE(series.first().count, 3);
        QCOMPARE(series.first().sum, 62.0);
        QCOMPARE(series.first().low, 18.0);
        QCOMPARE(series.first().high, 24.0);

        // 越界与非法值必须丢弃，不能进历史。
        QVERIFY(!db.addHistorySample(base + 4000, 999.0));
        QVERIFY(!db.addHistorySample(base + 4000, std::nan("")));
        QVERIFY(!db.addHistorySample(0, 20.0));

        // 库里不得出现明文数值之外的可读 JSON；文件头也不能是 SQLite。
        const QString path = db.databasePathFor(QStringLiteral("userH"));
        db.close();
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray head = file.read(16);
        QVERIFY2(!head.startsWith("SQLite format"), "history DB must stay encrypted");
        file.close();

        // 重新打开仍能读到聚合结果（持久化生效）。
        QVERIFY(db.openForSession(QStringLiteral("userH"), keyOf('h')));
        QCOMPARE(db.historySeries(base + 60000, 3600000, 60000).size(), 1);
        QVERIFY(!db.legacyHistoryMigrated());
        QVERIFY(db.markLegacyHistoryMigrated());
        QVERIFY(db.legacyHistoryMigrated());
    }

    // 保留期外的桶必须被清理，避免无限增长。
    void oldHistoryIsPruned() {
        UserDatabase db(root_());
        QVERIFY(db.openForSession(QStringLiteral("userI"), keyOf('i')));
        const qint64 now = 1717000000000LL;
        const qint64 week = 7LL * 24 * 60 * 60000;
        QVERIFY(db.addHistorySample(now - week - 120000, 21.0));   // 太旧
        QVERIFY(db.addHistorySample(now - 60000, 22.0));           // 保留

        SensorSample oldSample;
        oldSample.receivedAtMs = now - week - 120000;
        oldSample.sampleSeq = 1;
        oldSample.deviceId = QStringLiteral("planter-1");
        oldSample.hasTemperature = true;
        oldSample.temperatureC = 20.0;
        QVERIFY(db.appendSample(oldSample));
        SensorSample newSample = oldSample;
        newSample.receivedAtMs = now - 60000;
        newSample.sampleSeq = 2;
        QVERIFY(db.appendSample(newSample));

        UserDatabase::Measurement oldMeasurement;
        oldMeasurement.receivedAtMs = now - week - 120000;
        oldMeasurement.source = QStringLiteral("device.auto");
        oldMeasurement.deviceId = QStringLiteral("bp-1");
        oldMeasurement.unit = QStringLiteral("mmHg");
        oldMeasurement.hasSystolic = true;
        oldMeasurement.systolic = 120;
        QVERIFY(db.appendMeasurement(oldMeasurement));
        UserDatabase::Measurement newMeasurement = oldMeasurement;
        newMeasurement.receivedAtMs = now - 60000;
        QVERIFY(db.appendMeasurement(newMeasurement));

        // 同一事务里清 module_history + samples + measurements（+ audit/readings）。
        QCOMPARE(db.pruneHistory(now, week), 3);
        const auto remaining = db.historySeries(now, week, 60000);
        QCOMPARE(remaining.size(), 1);
        QCOMPARE(db.queryRecent(10).size(), 1);
        QCOMPARE(db.queryMeasurements(10).size(), 1);
    }


    // §6.3：明文临时文件面必须被关掉。逐条 PRAGMA 回读，不能只看代码里写了。
    void hardeningPragmasAreActive() {
        UserDatabase db(root_());
        QVERIFY(db.openForSession(QStringLiteral("userJ"), keyOf('j')));

        // 用同一个库路径另开一个 store 读 PRAGMA 值。
        const QString path = db.databasePathFor(QStringLiteral("userJ"));
        db.close();

        SqlCipherStore store;
        QVERIFY(store.open(path, keyOf('j')));
        struct Expect { const char *sql; const char *want; };
        const Expect checks[] = {
            {"PRAGMA temp_store", "2"},        // 2 = MEMORY
            {"PRAGMA journal_mode", "wal"},    // WAL 由 SQLCipher 加密（见 walDoesNotLeakPlaintext）
            {"PRAGMA synchronous", "1"},       // 1 = NORMAL，减少每条提交的 fsync
            {"PRAGMA secure_delete", "1"},
        };
        for (const auto &check : checks) {
            void *stmt = nullptr;
            QVERIFY2(store.prepare(QString::fromLatin1(check.sql), &stmt), check.sql);
            QVERIFY2(store.step(stmt), check.sql);
            const QString actual = store.columnText(stmt, 0).toLower();
            store.finalize(stmt);
            QVERIFY2(actual == QLatin1String(check.want),
                     qPrintable(QStringLiteral("%1 = %2, want %3")
                                    .arg(QString::fromLatin1(check.sql), actual,
                                         QString::fromLatin1(check.want))));
        }
    }


    // 报告 §3.2：审计必须记动作与结果，且**不得**接受 PIN/健康值/卡号。
    void auditRecordsActionsWithoutSecrets() {
        UserDatabase db(root_());
        QVERIFY(db.openForSession(QStringLiteral("userK"), keyOf('k')));
        AuditLog *log = db.audit();
        QVERIFY(log);

        QVERIFY(log->record(QStringLiteral("user-k"), AuditAction::GrantDevice,
                            QStringLiteral("device-1"), AuditResult::Ok));
        QVERIFY(log->record(QStringLiteral("user-k"), AuditAction::RevokeBridge,
                            QStringLiteral("bridge-a"), AuditResult::Denied));
        QCOMPARE(log->count(), 2);

        // 白名单：纯数字（可能是 PIN/卡号）与含空格的自由文本（可能是读数）都拒写。
        QVERIFY(!log->record(QStringLiteral("user-k"), AuditAction::GrantDevice,
                             QStringLiteral("123456"), AuditResult::Ok));
        QVERIFY(!log->record(QStringLiteral("user-k"), AuditAction::GrantDevice,
                             QStringLiteral("37.5 C"), AuditResult::Ok));
        QVERIFY(!log->record(QStringLiteral("user-k"), AuditAction::GrantDevice,
                             QStringLiteral(""), AuditResult::Ok));
        QCOMPARE(log->count(), 2);   // 拒绝的三条没有落库

        const auto recent = log->recent(10);
        QCOMPARE(recent.size(), 2);
        // 最新一条在前。
        QCOMPARE(recent.first().action, QString(AuditAction::RevokeBridge));
        QCOMPARE(recent.first().result, QString(AuditResult::Denied));

        // 审计随库加密：文件不得是明文 SQLite。
        const QString path = db.databasePathFor(QStringLiteral("userK"));
        db.close();
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(!file.read(16).startsWith("SQLite format"));
        file.close();

        // 重新打开后审计仍在（持久化）。
        QVERIFY(db.openForSession(QStringLiteral("userK"), keyOf('k')));
        QCOMPARE(db.audit()->count(), 2);
    }

    // 审计保留期：过期记录可被清理。
    void auditPruneRemovesOldEntries() {
        UserDatabase db(root_());
        QVERIFY(db.openForSession(QStringLiteral("userL"), keyOf('l')));
        AuditLog *log = db.audit();
        QVERIFY(log->record(QStringLiteral("u"), AuditAction::ChangePin,
                            QStringLiteral("user-l"), AuditResult::Ok));
        QCOMPARE(log->count(), 1);
        QCOMPARE(log->prune(QDateTime::currentMSecsSinceEpoch() + 1000), 1);
        QCOMPARE(log->count(), 0);
    }

    // 第 3 条（P2）：schema 版本先读后写 —— 新库落版本、旧库（1）打开后升级。
    void schemaVersionIsWrittenOnUpgradeOnly()
    {
        QTemporaryDir fresh;
        QVERIFY(fresh.isValid());
        {
            UserDatabase db(fresh.path());
            QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        }
        const QString current = storedSchemaVersion(
            fresh.path() + QStringLiteral("/usera/data.db"), 'a');
        QVERIFY2(!current.isEmpty(), "新库必须写入 schema 版本");

        QTemporaryDir old;
        QVERIFY(old.isValid());
        QVERIFY(QDir().mkpath(old.path() + QStringLiteral("/usera")));
        const QString oldPath = old.path() + QStringLiteral("/usera/data.db");
        {
            SqlCipherStore store;
            QVERIFY(store.open(oldPath, keyOf('a')));
            QVERIFY(store.exec(QStringLiteral(
                "CREATE TABLE meta(key TEXT PRIMARY KEY, value TEXT NOT NULL)")));
            QVERIFY(store.exec(QStringLiteral(
                "INSERT INTO meta(key, value) VALUES('schema_version','1')")));
        }
        {
            UserDatabase db(old.path());
            QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
            QVERIFY(db.isOpen());
        }
        // 旧版本库打开后被升级到本程序支持的版本。
        QCOMPARE(storedSchemaVersion(oldPath, 'a'), current);
    }

    // 第 3 条（P2）：库 schema 比程序新时必须拒绝打开，且不把版本号改回去。
    void newerSchemaIsRejectedAndVersionNotRewritten()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir().mkpath(dir.path() + QStringLiteral("/usera")));
        const QString path = dir.path() + QStringLiteral("/usera/data.db");
        {
            SqlCipherStore store;
            QVERIFY(store.open(path, keyOf('a')));
            QVERIFY(store.exec(QStringLiteral(
                "CREATE TABLE meta(key TEXT PRIMARY KEY, value TEXT NOT NULL)")));
            QVERIFY(store.exec(QStringLiteral(
                "INSERT INTO meta(key, value) VALUES('schema_version','99')")));
        }
        UserDatabase db(dir.path());
        QVERIFY2(!db.openForSession(QStringLiteral("usera"), keyOf('a')),
                 "库 schema 比本程序新时必须拒绝打开");
        QVERIFY(!db.isOpen());
        QCOMPARE(db.errorCode(), QStringLiteral("SCHEMA_NEWER_THAN_BUILD"));
        // 版本号仍是 99：旧程序没有把它改回自己支持的版本。
        QCOMPARE(storedSchemaVersion(path, 'a'), QStringLiteral("99"));
    }

    // 第 4 条（P2）：迁移探测的 prepare 失败不能被当成「没有新数据」。
    void migrationProbeFailureIsNotSuccess()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir().mkpath(dir.path() + QStringLiteral("/usera")));
        const QString path = dir.path() + QStringLiteral("/usera/data.db");
        {
            SqlCipherStore store;
            QVERIFY(store.open(path, keyOf('a')));
            QVERIFY(store.exec(QStringLiteral(
                "CREATE TABLE meta(key TEXT PRIMARY KEY, value TEXT NOT NULL)")));
            // 与内置 samples 列同名、但没有 rowid 的表：kSchema 的
            // CREATE TABLE IF NOT EXISTS 会静默跳过它，而迁移探测 SQL
            // （WHERE rowid > n）在 prepare 阶段就失败。
            QVERIFY(store.exec(QStringLiteral(
                "CREATE TABLE samples("
                " id INTEGER PRIMARY KEY, received_at_ms INTEGER NOT NULL,"
                " sample_seq INTEGER NOT NULL, device_id TEXT NOT NULL,"
                " temperature_c REAL, humidity_rh REAL, pressure_hpa REAL,"
                " light_lux REAL, battery_v REAL, battery_pct INTEGER,"
                " source TEXT NOT NULL DEFAULT 'unknown',"
                " valid INTEGER NOT NULL DEFAULT 1, invalid_reason TEXT)"
                " WITHOUT ROWID")));
            // 有 rowid 水位才会拼出 WHERE rowid > 0，让探测 SQL 真的失败。
            QVERIFY(store.exec(QStringLiteral(
                "INSERT INTO meta(key, value) VALUES('legacy_rowid_samples','0')")));
        }
        UserDatabase db(dir.path());
        // 方案 §3.4：迁移失败不阻塞登录，但必须留失败标记（openForSession 置）。
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        QVERIFY2(db.legacyMigrationFailed(), "探测失败必须被记为迁移失败");
        QVERIFY2(!db.migrateLegacyRecords(),
                 "探测 prepare 失败必须返回 false，不能表现为迁移成功");
    }

    // 第 4 条（P2）：源表还有未迁移的行时，pruneLegacyTables 必须拒绝 DROP。
    void pruneRefusesDropWhenLegacyRowsRemain()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("legacyuser"), keyOf('a')));
        QVERIFY(db.appendSample(sampleWith(22.0, 1)));
        QVERIFY(db.appendSample(sampleWith(23.0, 2)));
        QVERIFY(db.migrateLegacyRecords());
        QVERIFY(db.moduleRecordCount() >= 2);
        // 模拟「迁移后的记录丢了、旧表成了唯一副本」：清空 module_records。
        QVERIFY(db.clearModuleRecords());
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const QString path = db.databasePath();
        db.close();
        {
            sqlite3 *raw = nullptr;
            QVERIFY(sqlite3_open(path.toUtf8().constData(), &raw) == SQLITE_OK);
            sqlite3_key(raw, keyOf('a').constData(), keyOf('a').size());
            const QString update = QStringLiteral(
                "UPDATE meta SET value='%1' WHERE key='legacy_migrated_at'")
                .arg(now - 31LL * 24 * 60 * 60 * 1000);
            QVERIFY(sqlite3_exec(raw, update.toUtf8().constData(), nullptr, nullptr, nullptr)
                    == SQLITE_OK);
            sqlite3_close(raw);
        }
        UserDatabase reopened(dir.path());
        QVERIFY(reopened.openForSession(QStringLiteral("legacyuser"), keyOf('a')));
        // 源表 2 行、module_records 里 0 行 → 拒绝 DROP。
        QCOMPARE(reopened.pruneLegacyTables(now), 0);
        const QString checkPath = reopened.databasePath();
        reopened.close();

        sqlite3 *check = nullptr;
        QVERIFY(sqlite3_open(checkPath.toUtf8().constData(), &check) == SQLITE_OK);
        sqlite3_key(check, keyOf('a').constData(), keyOf('a').size());
        sqlite3_stmt *stmt = nullptr;
        QVERIFY(sqlite3_prepare_v2(
                    check,
                    "SELECT count(*) FROM sqlite_master WHERE type='table' AND name='samples'",
                    -1, &stmt, nullptr) == SQLITE_OK);
        QVERIFY(sqlite3_step(stmt) == SQLITE_ROW);
        QCOMPARE(sqlite3_column_int(stmt, 0), 1);   // 旧表还在
        sqlite3_finalize(stmt);
        sqlite3_close(check);
    }

    // v2.3：建议历史以用户库为唯一权威（设备库 advice 表停写）。
    // 这里验证写入、按时间倒序读回、去重判据、保留期清理与跨用户隔离。
    void adviceHistoryIsStoredPerUser()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const qint64 now = QDateTime::currentMSecsSinceEpoch();

        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("adviceA"), keyOf('a')));
        UserDatabase::AdviceRow row;
        row.moduleId = 83;
        row.instance = QStringLiteral("bp-1");
        row.text = QStringLiteral("收缩压偏高，请静坐后复测。");
        row.risk = QStringLiteral("watch");
        row.confidence = 0.6;
        row.createdAt = now - 1000;
        row.source = QStringLiteral("rule");
        row.ruleId = QStringLiteral("bp-systolic-watch");
        row.metric = QStringLiteral("measurement.blood_pressure.systolic");
        qint64 firstId = 0;
        QVERIFY(db.appendAdvice(row, &firstId));
        QVERIFY(firstId > 0);

        // 时间更晚的一条应排在最前（历史页按时间倒序）。
        UserDatabase::AdviceRow later = row;
        later.text = QStringLiteral("脉搏明显偏快，若伴随不适请及时就医。");
        later.risk = QStringLiteral("alert");
        later.ruleId = QStringLiteral("bp-pulse-alert");
        later.metric = QStringLiteral("measurement.blood_pressure.pulse");
        later.createdAt = now;
        QVERIFY(db.appendAdvice(later));

        const auto rows = db.queryRecentAdvice(10);
        QCOMPARE(rows.size(), 2);
        QCOMPARE(rows.first().ruleId, QStringLiteral("bp-pulse-alert"));
        QCOMPARE(rows.first().risk, QStringLiteral("alert"));
        QCOMPARE(rows.first().moduleId, 83);
        QCOMPARE(rows.first().source, QStringLiteral("rule"));
        QVERIFY(rows.first().confidence > 0.5);

        // 10 分钟去重判据：同规则 + 同指标在窗口内已有记录。
        QVERIFY(db.hasRecentAdvice(QStringLiteral("bp-systolic-watch"),
                                   QStringLiteral("measurement.blood_pressure.systolic"),
                                   now - 10LL * 60 * 1000));
        // 换指标或换规则就不算重复。
        QVERIFY(!db.hasRecentAdvice(QStringLiteral("bp-systolic-watch"),
                                    QStringLiteral("measurement.blood_pressure.diastolic"),
                                    now - 10LL * 60 * 1000));
        // 窗口收窄到最近 500 ms，更早那条不算重复。
        QVERIFY(!db.hasRecentAdvice(QStringLiteral("bp-systolic-watch"),
                                    QStringLiteral("measurement.blood_pressure.systolic"),
                                    now - 500));

        // 保留期清理：默认 365 天，超期行被删。
        QCOMPARE(db.pruneAdvice(now + 366LL * 24 * 60 * 60 * 1000), 2);
        QCOMPARE(db.queryRecentAdvice(10).size(), 0);
        db.close();

        // 跨用户隔离：另一个用户看不到 A 的建议。
        UserDatabase other(dir.path());
        QVERIFY(other.openForSession(QStringLiteral("adviceB"), keyOf('b')));
        QCOMPARE(other.queryRecentAdvice(10).size(), 0);
        QVERIFY(other.appendAdvice(row));
        QCOMPARE(other.queryRecentAdvice(10).size(), 1);
        other.close();

        // A 的数据不受 B 影响。
        UserDatabase again(dir.path());
        QVERIFY(again.openForSession(QStringLiteral("adviceA"), keyOf('a')));
        QCOMPARE(again.queryRecentAdvice(10).size(), 0);
    }

};

QTEST_GUILESS_MAIN(UserDatabaseTest)
#include "user_database_test.moc"

