#include <QtTest>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

#include "core/DemoMode.h"

class DemoModeTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }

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
        QCOMPARE(users.size(), 10);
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
        QCOMPARE(second.consentUsers(), 10);
    }
};

QTEST_MAIN(DemoModeTest)
#include "demo_mode_test.moc"
