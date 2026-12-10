// 报告 §7.1 / §7.2：个人备份必须能真正恢复，且不得跨用户。
#include "security/Backup.h"
#include "security/UserDatabase.h"

#include <QDateTime>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

using namespace security;

class BackupTest : public QObject {
    Q_OBJECT

private:
    static QByteArray keyOf(char c) { return QByteArray(32, c); }
    static constexpr qint64 kDay = 24LL * 60 * 60 * 1000;

private slots:
    // 备份再恢复：数据回来，且备份文件本身是密文。
    void createAndRestoreRoundTrips()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString backupPath = dir.filePath("backup.optbk");
        const QString password = QStringLiteral("correct horse battery");

        // 用当前时间：备份导出按「最近 365 天」筛选，固定旧的 2024 年时间戳
        // 会被合法地过滤掉，导致恢复后为空（那是正确行为，不是 bug）。
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        {
            UserDatabase db(dir.filePath("users"));
            QVERIFY(db.openForSession(QStringLiteral("userA"), keyOf('a')));
            QVERIFY(db.addHistorySample(now - kDay, 21.5));
            QVERIFY(db.addHistorySample(now - 60000, 23.0));
            QCOMPARE(Backup::create(db, backupPath, password), Backup::Result::Ok);
            db.close();
        }

        // 备份文件必须是密文：不含明文数值，也不是 SQLite 头。
        QFile file(backupPath);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray raw = file.readAll();
        file.close();
        QVERIFY2(raw.startsWith(QByteArray("OPTBK001", 8)), "backup must carry the magic");
        QVERIFY2(!raw.contains("21.5"), "backup must not contain plaintext values");
        QVERIFY(!raw.contains("SQLite format"));

        // 恢复进一个新的空库。
        {
            UserDatabase db(dir.filePath("restore"));
            QVERIFY(db.openForSession(QStringLiteral("userA"), keyOf('a')));
            QCOMPARE(Backup::restore(&db, backupPath, password, QStringLiteral("userA")),
                     Backup::Result::Ok);
            const auto series = db.historySeries(now, 7 * kDay, 60000);
            QCOMPARE(series.size(), 2);
        }
    }

    // 错误密码必须失败，且不能写进库里。
    void wrongPasswordIsRejected()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString backupPath = dir.filePath("backup.optbk");

        {
            UserDatabase db(dir.filePath("users"));
            QVERIFY(db.openForSession(QStringLiteral("userA"), keyOf('a')));
            QVERIFY(db.addHistorySample(QDateTime::currentMSecsSinceEpoch() - 60000, 20.0));
            QCOMPARE(Backup::create(db, backupPath, QStringLiteral("right password")),
                     Backup::Result::Ok);
        }

        UserDatabase db(dir.filePath("restore"));
        QVERIFY(db.openForSession(QStringLiteral("userA"), keyOf('a')));
        QCOMPARE(Backup::restore(&db, backupPath, QStringLiteral("wrong password"),
                                 QStringLiteral("userA")),
                 Backup::Result::BadPassword);
        QVERIFY(db.historySeries(QDateTime::currentMSecsSinceEpoch(), 7 * kDay, 60000).isEmpty());
    }

    // §7.2：A 的备份不得恢复进 B 的库。
    void backupCannotBeRestoredIntoAnotherUser()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString backupPath = dir.filePath("backup.optbk");
        const QString password = QStringLiteral("shared password");

        {
            UserDatabase db(dir.filePath("users"));
            QVERIFY(db.openForSession(QStringLiteral("userA"), keyOf('a')));
            QVERIFY(db.addHistorySample(QDateTime::currentMSecsSinceEpoch() - 60000, 25.0));
            QCOMPARE(Backup::create(db, backupPath, password), Backup::Result::Ok);
        }

        UserDatabase other(dir.filePath("other"));
        QVERIFY(other.openForSession(QStringLiteral("userB"), keyOf('b')));
        QCOMPARE(Backup::restore(&other, backupPath, password, QStringLiteral("userB")),
                 Backup::Result::WrongUser);
        QVERIFY(other.historySeries(QDateTime::currentMSecsSinceEpoch(), 7 * kDay, 60000).isEmpty());
    }

    // 冻结的 v1 fixture：文件格式、PBKDF2 参数、GCM 布局都按 P1 之前的版本生成。
    // 这条测试防止后续改 Backup 时把 v1 恢复路径写坏。
    void restoresV1Fixture()
    {
        const QString path = QStringLiteral(TEST_FIXTURE_DIR "/backup-v1.optbk");
        QVERIFY2(QFile::exists(path), qPrintable(path));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.filePath("v1-fixture"));
        QVERIFY(db.openForSession(QStringLiteral("userA"), keyOf('v')));
        QCOMPARE(Backup::restore(&db, path, QStringLiteral("v1 fixture password"),
                                 QStringLiteral("userA")),
                 Backup::Result::Ok);

        const qint64 bucket = 4102444800000LL;  // fixture 固定 2100-01-01
        const auto series = db.historySeries(bucket + 60000, 2 * kDay, 60000);
        QCOMPARE(series.size(), 1);
        QCOMPARE(series.first().count, 2);
        QCOMPARE(series.first().sum, 42.0);
        QCOMPARE(series.first().low, 20.0);
        QCOMPARE(series.first().high, 23.5);
        // v1 没有 module_records，恢复不得凭空造记录。
        QVERIFY(db.allModuleRecords().isEmpty());
    }

    // v1 fixture 的归属校验同样生效。
    void v1FixtureCannotCrossUsers()
    {
        const QString path = QStringLiteral(TEST_FIXTURE_DIR "/backup-v1.optbk");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.filePath("v1-owner"));
        QVERIFY(db.openForSession(QStringLiteral("userB"), keyOf('w')));
        QCOMPARE(Backup::restore(&db, path, QStringLiteral("v1 fixture password"),
                                 QStringLiteral("userB")),
                 Backup::Result::WrongUser);
        QVERIFY(db.allModuleRecords().isEmpty());
        QVERIFY(db.historySeries(4102444800000LL + 60000, 2 * kDay, 60000).isEmpty());
    }

    // v2 缺 records[] 必须在写入 history 之前拒绝，不能半恢复。
    void v2MissingRecordsIsRejectedBeforeWriting()
    {
        const QString path = QStringLiteral(TEST_FIXTURE_DIR "/backup-v2-missing-records.optbk");
        QVERIFY2(QFile::exists(path), qPrintable(path));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.filePath("v2-broken"));
        QVERIFY(db.openForSession(QStringLiteral("userA"), keyOf('x')));
        QCOMPARE(Backup::restore(&db, path, QStringLiteral("v1 fixture password"),
                                 QStringLiteral("userA")),
                 Backup::Result::CorruptFile);
        const qint64 bucket = 4102444800000LL;
        QVERIFY(db.historySeries(bucket + 60000, 2 * kDay, 60000).isEmpty());
    }

    // v1：history 合并，module_records 原样保留。
    void v1MergesHistoryAndKeepsRecords()
    {
        const QString path = QStringLiteral(TEST_FIXTURE_DIR "/backup-v1.optbk");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.filePath("v1-merge"));
        QVERIFY(db.openForSession(QStringLiteral("userA"), keyOf('m')));
        const qint64 bucket = 4102444800000LL;
        QVERIFY(db.addHistorySample(bucket + 60000, 23.0));
        QVERIFY(db.appendModuleRecord(
            83, QStringLiteral("kept"), QStringLiteral("measurement.blood_pressure"),
            QStringLiteral("measurement"), 1, 365, bucket, bucket,
            QStringLiteral("device.manual"),
            QJsonObject{{QStringLiteral("systolic"), 118},
                        {QStringLiteral("diastolic"), 78}},
            true));

        QCOMPARE(Backup::restore(&db, path, QStringLiteral("v1 fixture password"),
                                 QStringLiteral("userA")),
                 Backup::Result::Ok);
        const auto history = db.allHistoryBuckets();
        QCOMPARE(history.size(), 2);
        QCOMPARE(db.allModuleRecords().size(), 1);
        QCOMPARE(db.allModuleRecords().first().instance, QStringLiteral("kept"));
    }

    // v2：history 合并，module_records 整体替换。
    void v2MergesHistoryAndReplacesRecords()
    {
        const QString path = QStringLiteral(TEST_FIXTURE_DIR "/backup-v2.optbk");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.filePath("v2-matrix"));
        QVERIFY(db.openForSession(QStringLiteral("userA"), keyOf('n')));
        const qint64 bucket = 4102444800000LL;
        QVERIFY(db.addHistorySample(bucket + 60000, 23.0));
        QVERIFY(db.appendModuleRecord(
            83, QStringLiteral("old"), QStringLiteral("measurement.blood_pressure"),
            QStringLiteral("measurement"), 1, 365, bucket, bucket,
            QStringLiteral("device.manual"),
            QJsonObject{{QStringLiteral("systolic"), 118},
                        {QStringLiteral("diastolic"), 78}},
            true));

        QCOMPARE(Backup::restore(&db, path, QStringLiteral("v1 fixture password"),
                                 QStringLiteral("userA")),
                 Backup::Result::Ok);
        QCOMPARE(db.allHistoryBuckets().size(), 2);
        const auto records = db.allModuleRecords();
        QCOMPARE(records.size(), 1);
        QCOMPARE(records.first().instance, QStringLiteral("bp-1"));
    }

    // v3：完整快照，history 不再限制 365 天，恢复时清空旧数据。
    void v3ExportsAllHistoryAndReplacesEverything()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("v3-full.optbk");
        const qint64 old = QDateTime::currentMSecsSinceEpoch() - 400LL * kDay;
        {
            UserDatabase source(dir.filePath("v3-source"));
            QVERIFY(source.openForSession(QStringLiteral("userA"), keyOf('o')));
            QVERIFY(source.addHistorySample(old, 20.0));
            QVERIFY(source.appendModuleRecord(
                83, QStringLiteral("bp-1"), QStringLiteral("measurement.blood_pressure"),
                QStringLiteral("measurement"), 1, 365, old, old,
                QStringLiteral("device.auto"),
                QJsonObject{{QStringLiteral("systolic"), 120},
                            {QStringLiteral("diastolic"), 80}},
                true));
            QCOMPARE(Backup::create(source, path, QStringLiteral("backup password")),
                     Backup::Result::Ok);
        }
        QCOMPARE(Backup::peekVersion(path), Backup::kFormatVersion);

        UserDatabase target(dir.filePath("v3-target"));
        QVERIFY(target.openForSession(QStringLiteral("userA"), keyOf('o')));
        QVERIFY(target.addHistorySample(QDateTime::currentMSecsSinceEpoch(), 30.0));
        QVERIFY(target.appendModuleRecord(
            83, QStringLiteral("old"), QStringLiteral("measurement.blood_pressure"),
            QStringLiteral("measurement"), 1, 365, QDateTime::currentMSecsSinceEpoch(),
            QDateTime::currentMSecsSinceEpoch(), QStringLiteral("device.auto"),
            QJsonObject{{QStringLiteral("systolic"), 90},
                        {QStringLiteral("diastolic"), 60}},
            true));

        QCOMPARE(Backup::restore(&target, path, QStringLiteral("backup password"),
                                 QStringLiteral("userA")),
                 Backup::Result::Ok);
        const auto history = target.allHistoryBuckets();
        QCOMPARE(history.size(), 1);
        QCOMPARE(history.first().bucketMs, old / 60000 * 60000);
        QCOMPARE(target.allModuleRecords().size(), 1);
        QCOMPARE(target.allModuleRecords().first().instance, QStringLiteral("bp-1"));
    }

    // v3 空快照合法：恢复结果就是空库。
    void v3EmptySnapshotClearsEverything()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("v3-empty.optbk");
        {
            UserDatabase source(dir.filePath("empty-source"));
            QVERIFY(source.openForSession(QStringLiteral("userA"), keyOf('q')));
            QCOMPARE(Backup::create(source, path, QStringLiteral("backup password")),
                     Backup::Result::Ok);
        }
        UserDatabase target(dir.filePath("empty-target"));
        QVERIFY(target.openForSession(QStringLiteral("userA"), keyOf('q')));
        QVERIFY(target.addHistorySample(QDateTime::currentMSecsSinceEpoch(), 20.0));
        QCOMPARE(Backup::restore(&target, path, QStringLiteral("backup password"),
                                 QStringLiteral("userA")),
                 Backup::Result::Ok);
        QVERIFY(target.allHistoryBuckets().isEmpty());
        QVERIFY(target.allModuleRecords().isEmpty());
    }

    // 版本高于当前程序：读文件头就能识别，恢复阶段拒绝且不写库。
    void newerBackupVersionIsRejected()
    {
        const QString path = QStringLiteral(TEST_FIXTURE_DIR "/backup-v6.optbk");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.filePath("v6"));
        QVERIFY(db.openForSession(QStringLiteral("userA"), keyOf('r')));
        QCOMPARE(Backup::peekVersion(path), Backup::kFormatVersion + 1);
        QCOMPARE(Backup::restore(&db, path, QStringLiteral("v1 fixture password"),
                                 QStringLiteral("userA")),
                 Backup::Result::UnsupportedVersion);
        QVERIFY(db.allHistoryBuckets().isEmpty());
        QVERIFY(db.allModuleRecords().isEmpty());
    }

    void errorCodesAreStable()
    {
        QCOMPARE(Backup::code(Backup::Result::BadPassword),
                 QStringLiteral("BAD_PASSWORD_OR_CORRUPT"));
        QCOMPARE(Backup::code(Backup::Result::CorruptFile),
                 QStringLiteral("BAD_PASSWORD_OR_CORRUPT"));
        QCOMPARE(Backup::code(Backup::Result::UnsupportedVersion),
                 QStringLiteral("UNSUPPORTED_VERSION"));
    }

    // 损坏文件与截断文件必须拒绝，不能部分恢复。
    void corruptFileIsRejected()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString bad = dir.filePath("bad.optbk");
        QFile file(bad);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("OPTBK001\x01\x00 not really a backup");
        file.close();

        UserDatabase db(dir.filePath("users"));
        QVERIFY(db.openForSession(QStringLiteral("userA"), keyOf('a')));
        const auto result = Backup::restore(&db, bad, QStringLiteral("password long enough"),
                                            QStringLiteral("userA"));
        QVERIFY(result == Backup::Result::BadPassword || result == Backup::Result::CorruptFile);
    }

    // 参数校验：短密码 / 空路径一律拒绝。
    void invalidArgumentsAreRejected()
    {
        QTemporaryDir dir;
        UserDatabase db(dir.filePath("users"));
        QVERIFY(db.openForSession(QStringLiteral("userA"), keyOf('a')));
        QCOMPARE(Backup::create(db, dir.filePath("x.optbk"), QStringLiteral("short")),
                 Backup::Result::InvalidArgument);
        QCOMPARE(Backup::create(db, QString(), QStringLiteral("long enough password")),
                 Backup::Result::InvalidArgument);
        QCOMPARE(Backup::restore(&db, dir.filePath("missing.optbk"),
                                 QStringLiteral("long enough password"), QStringLiteral("userA")),
                 Backup::Result::StorageUnavailable);
    }
};

QTEST_GUILESS_MAIN(BackupTest)
#include "backup_test.moc"
