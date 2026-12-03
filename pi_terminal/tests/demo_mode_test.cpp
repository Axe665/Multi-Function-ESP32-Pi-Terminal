#include <QtTest>

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

#include "core/DemoMode.h"

class DemoModeTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        // 同意记录会落盘，用例之间必须从干净状态开始（构建号一致时才幂等）。
        QFile::remove(DemoMode::consentPath());
    }

    void cleanup()
    {
        QFile::remove(DemoMode::consentPath());
    }

    // 方案 §8.5：5 个演示用户、时间戳、操作者、构建号。
    void writesFiveConsentRecords()
    {
        DemoMode mode;
        QVERIFY(!mode.active());
        QString error;
        QVERIFY2(mode.ensureConsentRecords(&error), qPrintable(error));
        const QJsonObject record = mode.consentRecord();
        QCOMPARE(record.value(QStringLiteral("schema")).toString(),
                 QStringLiteral("orpi.demo.consent.v1"));
        QCOMPARE(record.value(QStringLiteral("operator")).toString(),
                 QStringLiteral("demo-init"));
        QVERIFY(!record.value(QStringLiteral("build")).toString().isEmpty());
        const QJsonArray users = record.value(QStringLiteral("users")).toArray();
        // §8.5：初始化脚本为 **5 个** 演示用户写入"数据分析"同意记录。
        QCOMPARE(users.size(), 5);
        QCOMPARE(mode.consentUsers(), 5);
        for (const QJsonValue &value : users) {
            const QJsonObject user = value.toObject();
            QCOMPARE(user.value(QStringLiteral("consent")).toString(),
                     QStringLiteral("analytics"));
            QVERIFY(user.value(QStringLiteral("at")).toDouble() > 0);
            QCOMPARE(user.value(QStringLiteral("operator")).toString(),
                     QStringLiteral("demo-init"));
            QVERIFY(!user.value(QStringLiteral("build")).toString().isEmpty());
        }
    }

    void isIdempotentForSameBuild()
    {
        DemoMode first;
        QVERIFY(first.ensureConsentRecords());
        const QJsonObject before = first.consentRecord();
        DemoMode second;
        QVERIFY(second.ensureConsentRecords());
        const QJsonObject after = second.consentRecord();
        QCOMPARE(after.value(QStringLiteral("generated_at")).toDouble(),
                 before.value(QStringLiteral("generated_at")).toDouble());
        QCOMPARE(second.consentUsers(), 5);
    }

    // 方案 §8.3 / §8.5：同意记录是个人信息处理凭证，不能是 0644 明文文件。
    void consentFileIsOwnerOnly()
    {
        DemoMode mode;
        QVERIFY(mode.ensureConsentRecords());
        const QString path = DemoMode::consentPath();
        QVERIFY2(QFileInfo::exists(path), qPrintable(path));
        const QFileDevice::Permissions perms = QFile::permissions(path);
        QVERIFY(perms.testFlag(QFileDevice::ReadOwner));
        QVERIFY(perms.testFlag(QFileDevice::WriteOwner));
        QVERIFY2(!perms.testFlag(QFileDevice::ReadOther), "consent.json must not be world-readable");
        QVERIFY(!perms.testFlag(QFileDevice::WriteOther));
        QVERIFY(!perms.testFlag(QFileDevice::ReadGroup));
    }

    // 拿不到用户库（未注入 AuditLog）时必须退回文件 + 运行日志，而不是崩溃/丢记录。
    void fallsBackToFileWhenAuditUnavailable()
    {
        DemoMode mode;
        // 不调用 setAuditLog：模拟未登录/库未打开的演示初始化路径。
        QString error;
        QVERIFY2(mode.ensureConsentRecords(&error), qPrintable(error));
        QVERIFY(mode.consentRecord().value(QStringLiteral("users")).toArray().size() == 5);
        QVERIFY(error.isEmpty());
    }
};

QTEST_MAIN(DemoModeTest)
#include "demo_mode_test.moc"
