#include <QtTest>

#include <QSettings>
#include <QTemporaryDir>

#include "core/EdgePairing.h"

// 方案 §0.2-4：6 位配对码、10 min 窗口、5 次失败锁定 10 min、一次性会话。
class EdgePairingTest : public QObject {
    Q_OBJECT

private:
    QTemporaryDir dir_;

private slots:
    void initTestCase()
    {
        QVERIFY(dir_.isValid());
        QCoreApplication::setOrganizationName(QStringLiteral("orpi-test"));
        QCoreApplication::setApplicationName(QStringLiteral("edge-pairing-test"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir_.path());
    }

    void init() { QSettings().clear(); }

    void beginRequiresAddress()
    {
        EdgePairing pairing;
        QVERIFY(!pairing.begin(QString()));
        QVERIFY(!pairing.begin(QStringLiteral("  ")));
        QVERIFY(pairing.begin(QStringLiteral("edge-lab-01:8443")));
        QVERIFY(!pairing.paired());
    }

    void badCodeCountsAsFailure()
    {
        EdgePairing pairing;
        QVERIFY(pairing.begin(QStringLiteral("edge-lab-01:8443")));
        const QVariantMap result = pairing.submit(QStringLiteral("12345"));
        QCOMPARE(result.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(result.value(QStringLiteral("error")).toString(), QStringLiteral("INVALID_CODE"));
        QCOMPARE(result.value(QStringLiteral("attempts_left")).toInt(), 4);
    }

    void fiveFailuresLockForTenMinutes()
    {
        EdgePairing pairing;
        QVERIFY(pairing.begin(QStringLiteral("edge-lab-01:8443")));
        for (int i = 0; i < EdgePairing::kMaxAttempts; ++i)
            pairing.submit(QStringLiteral("abc"));
        const QVariantMap locked = pairing.submit(QStringLiteral("123456"));
        QCOMPARE(locked.value(QStringLiteral("error")).toString(), QStringLiteral("LOCKED"));
        QVERIFY(pairing.lockedUntilMs() > 0);
        QCOMPARE(pairing.attemptsLeft(), 0);
        // 锁定期间 begin 也失败。
        QVERIFY(!pairing.begin(QStringLiteral("edge-lab-01:8443")));
    }

    void acceptedConfirmationPairs()
    {
        EdgePairing pairing;
        QVERIFY(pairing.begin(QStringLiteral("edge-lab-01:8443")));
        QSignalSpy submitted(&pairing, &EdgePairing::codeSubmitted);
        const QVariantMap submittedResult = pairing.submit(QStringLiteral("123456"));
        QCOMPARE(submittedResult.value(QStringLiteral("status")).toString(),
                 QStringLiteral("waiting_confirmation"));
        QCOMPARE(submitted.count(), 1);
        QCOMPARE(submitted.first().at(1).toString(), QStringLiteral("123456"));

        const QVariantMap confirmed = pairing.confirm(true);
        QVERIFY(confirmed.value(QStringLiteral("ok")).toBool());
        QVERIFY(pairing.paired());
        QCOMPARE(pairing.edgeAddress(), QStringLiteral("edge-lab-01:8443"));
        QCOMPARE(pairing.attemptsLeft(), EdgePairing::kMaxAttempts);
    }

    void rejectedConfirmationCountsFailure()
    {
        EdgePairing pairing;
        QVERIFY(pairing.begin(QStringLiteral("edge-lab-01:8443")));
        pairing.submit(QStringLiteral("123456"));
        const QVariantMap rejected = pairing.confirm(false);
        QCOMPARE(rejected.value(QStringLiteral("error")).toString(), QStringLiteral("REJECTED"));
        QCOMPARE(rejected.value(QStringLiteral("attempts_left")).toInt(), 4);
        QVERIFY(!pairing.paired());
    }

    void pairedStateSurvivesRestart()
    {
        {
            EdgePairing pairing;
            QVERIFY(pairing.begin(QStringLiteral("edge-lab-01:8443")));
            pairing.submit(QStringLiteral("123456"));
            QVERIFY(pairing.confirm(true).value(QStringLiteral("ok")).toBool());
        }
        EdgePairing reloaded;
        QVERIFY(reloaded.paired());
        QCOMPARE(reloaded.edgeAddress(), QStringLiteral("edge-lab-01:8443"));
    }

    void submitWithoutBeginIsRejected()
    {
        EdgePairing pairing;
        const QVariantMap result = pairing.submit(QStringLiteral("123456"));
        QCOMPARE(result.value(QStringLiteral("error")).toString(), QStringLiteral("NOT_STARTED"));
    }

    void missingCertificateHasNoFingerprint()
    {
        EdgePairing pairing;
        pairing.setCertificateFile(dir_.filePath(QStringLiteral("missing.pem")));
        QVERIFY(pairing.deviceFingerprint().isEmpty());
    }
};

QTEST_GUILESS_MAIN(EdgePairingTest)
#include "edge_pairing_test.moc"
