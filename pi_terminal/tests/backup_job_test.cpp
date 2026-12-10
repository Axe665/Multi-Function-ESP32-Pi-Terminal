#include "security/Backup.h"
#include "security/BackupJob.h"
#include "security/UserDatabase.h"

#include <QDateTime>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace security;

class BackupJobTest : public QObject
{
    Q_OBJECT

private:
    static QByteArray keyOf(char c) { return QByteArray(32, c); }

private slots:
    void backupThenRestoreV3IsFullSnapshot()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("snapshot.optbk");
        const QString password = QStringLiteral("backup password");

        UserDatabase source(dir.filePath("source"));
        QVERIFY(source.openForSession(QStringLiteral("userA"), keyOf('a')));
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QVERIFY(source.addHistorySample(now - 120000, 21.5));
        QVERIFY(source.addHistorySample(now - 60000, 22.5));
        QVERIFY(source.appendModuleRecord(
            83, QStringLiteral("bp-1"), QStringLiteral("measurement.blood_pressure"),
            QStringLiteral("measurement"), 1, 365, now - 60000, now,
            QStringLiteral("device.auto"),
            QJsonObject{{QStringLiteral("systolic"), 120},
                        {QStringLiteral("diastolic"), 80}},
            true));

        BackupJob backup;
        backup.setDatabase(&source);
        QSignalSpy backupSpy(&backup, &BackupJob::finished);
        QVERIFY(backup.startBackup(path, password));
        QVERIFY(backup.busy());
        // 导出期间外部写入必须失败；读仍可用。
        QVERIFY(!source.addHistorySample(now, 23.0));
        QTRY_VERIFY_WITH_TIMEOUT(backupSpy.count() == 1, 15000);
        QCOMPARE(backupSpy.takeFirst().at(0).toInt(),
                 static_cast<int>(Backup::Result::Ok));
        QVERIFY(QFile::exists(path));
        QCOMPARE(Backup::peekVersion(path), Backup::kFormatVersion);
        QVERIFY(source.addHistorySample(now, 23.0));

        // 目标库先放旧数据，v3 恢复后必须被完整替换。
        UserDatabase target(dir.filePath("target"));
        QVERIFY(target.openForSession(QStringLiteral("userA"), keyOf('a')));
        QVERIFY(target.addHistorySample(now - 999999, 19.0));
        QVERIFY(target.appendModuleRecord(
            83, QStringLiteral("old"), QStringLiteral("measurement.blood_pressure"),
            QStringLiteral("measurement"), 1, 365, now - 999999, now,
            QStringLiteral("device.auto"),
            QJsonObject{{QStringLiteral("systolic"), 90},
                        {QStringLiteral("diastolic"), 60}},
            true));

        BackupJob restore;
        restore.setDatabase(&target);
        QSignalSpy restoreSpy(&restore, &BackupJob::finished);
        QVERIFY(restore.startRestore(path, password, QStringLiteral("userA")));
        QTRY_VERIFY_WITH_TIMEOUT(restoreSpy.count() == 1, 15000);
        const QList<QVariant> finished = restoreSpy.takeFirst();
        QCOMPARE(finished.at(0).toInt(), static_cast<int>(Backup::Result::Ok));
        QCOMPARE(finished.at(1).toInt(), Backup::kFormatVersion);
        QCOMPARE(finished.at(2).toInt(), 2);
        QCOMPARE(finished.at(3).toInt(), 1);
        QVERIFY(finished.at(4).toBool());

        const auto history = target.allHistoryBuckets();
        QCOMPARE(history.size(), 2);
        const auto records = target.allModuleRecords();
        QCOMPARE(records.size(), 1);
        QCOMPARE(records.first().instance, QStringLiteral("bp-1"));
        QVERIFY(history.first().bucketMs != now - 999999);
    }

    void cancelLeavesNoFileAndUnblocksWrites()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("cancel.optbk");
        UserDatabase db(dir.filePath("cancel"));
        QVERIFY(db.openForSession(QStringLiteral("userA"), keyOf('c')));
        QVERIFY(db.addHistorySample(QDateTime::currentMSecsSinceEpoch() - 60000, 21.0));

        BackupJob job;
        job.setDatabase(&db);
        QSignalSpy spy(&job, &BackupJob::finished);
        QVERIFY(job.startBackup(path, QStringLiteral("backup password")));
        job.cancel();
        QTRY_VERIFY_WITH_TIMEOUT(spy.count() == 1, 15000);
        QCOMPARE(spy.takeFirst().at(0).toInt(), BackupJob::kCancelled);
        QVERIFY(!QFile::exists(path));
        QVERIFY(!db.externalWritesBlocked());
        QVERIFY(db.addHistorySample(QDateTime::currentMSecsSinceEpoch(), 22.0));
    }
};

QTEST_GUILESS_MAIN(BackupJobTest)
#include "backup_job_test.moc"
