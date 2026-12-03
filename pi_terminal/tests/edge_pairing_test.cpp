#include <QtTest>

#include <QDir>
#include <QFile>
#include <QHostAddress>
#include <QSettings>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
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

    // 方案 §0.2：格式错误的输入根本不会发到边，不能消耗「5 次失败锁定」的
    // 次数，否则攻击者可以用垃圾输入把合法用户锁死。
    void badCodeDoesNotConsumeAttempts()
    {
        EdgePairing pairing;
        QVERIFY(pairing.begin(QStringLiteral("edge-lab-01:8443")));
        const QVariantMap result = pairing.submit(QStringLiteral("12345"));
        QCOMPARE(result.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(result.value(QStringLiteral("error")).toString(), QStringLiteral("INVALID_CODE"));
        QCOMPARE(result.value(QStringLiteral("attempts_left")).toInt(), EdgePairing::kMaxAttempts);
        // 不扣次数，合法格式仍可正常提交。
        QCOMPARE(pairing.submit(QStringLiteral("123456"))
                     .value(QStringLiteral("status")).toString(),
                 QStringLiteral("waiting_confirmation"));
    }

    // 方案 §0.2：锁定由「边的拒绝/确认超时」累计；5 次后锁定 10 min。
    void fiveFailuresLockForTenMinutes()
    {
        EdgePairing pairing;
        QVERIFY(pairing.begin(QStringLiteral("edge-lab-01:8443")));
        for (int i = 0; i < EdgePairing::kMaxAttempts; ++i) {
            QCOMPARE(pairing.submit(QStringLiteral("123456"))
                         .value(QStringLiteral("status")).toString(),
                     QStringLiteral("waiting_confirmation"));
            QCOMPARE(pairing.confirm(false).value(QStringLiteral("error")).toString(),
                     QStringLiteral("REJECTED"));
        }
        const QVariantMap locked = pairing.submit(QStringLiteral("123456"));
        QCOMPARE(locked.value(QStringLiteral("error")).toString(), QStringLiteral("LOCKED"));
        QVERIFY(pairing.lockedUntilMs() > 0);
        QCOMPARE(pairing.attemptsLeft(), 0);
        // 锁定期间 begin 也失败。
        QVERIFY(!pairing.begin(QStringLiteral("edge-lab-01:8443")));
    }

    // 方案 §0.2：10 min 窗口是一次性的，重复 begin 不能续期。
    void windowCannotBeExtendedByRepeatedBegin()
    {
        EdgePairing pairing;
        pairing.setClockForTest(1000000);
        QVERIFY(pairing.begin(QStringLiteral("edge-lab-01:8443"), 60));
        // 窗口内重开（同一目标）可以，但绝不能把 deadline 往后推。
        pairing.setClockForTest(1000000 + 59000);
        QVERIFY(pairing.begin(QStringLiteral("edge-lab-01:8443"), 600));
        // 窗口内也不能换目标。
        QVERIFY(!pairing.begin(QStringLiteral("edge-lab-02:8443"), 600));
        // 仍按第一次 begin 的 60 s 到期（若 begin 真的续期，这里不会是 EXPIRED）。
        pairing.setClockForTest(1000000 + 61000);
        QCOMPARE(pairing.submit(QStringLiteral("123456")).value(QStringLiteral("error")).toString(),
                 QStringLiteral("EXPIRED"));
        // 到期后才允许换目标开始新一次配对。
        QVERIFY(pairing.begin(QStringLiteral("edge-lab-02:8443"), 60));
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

    // 方案 §8.4「Information disclosure：密钥不落盘」：redeemWithEdge 失败时
    // 不能把配对私钥留在 /tmp。旧实现固定写 /tmp/orpi-edge-pair.key（可预测、
    // 无口令），且只在成功路径删除；waitForFinished 失败或文件打不开时直接
    // return，私钥残留。现在改为 0700 随机临时目录 + RAII，这里用本地假边
    // 分别回 500 和「200 但没有证书」，验证这两条失败分支结束后私钥目录
    // 已被清理，旧的固定路径也不再出现。
    void failedRedeemLeavesNoPrivateKey()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("openssl")).isEmpty())
            QSKIP("本机没有 openssl，无法生成 CSR");

        QByteArray response = QByteArrayLiteral(
            "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n"
            "Connection: close\r\n\r\n");
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        QObject::connect(&server, &QTcpServer::newConnection, &server,
                         [&server, &response] {
            while (QTcpSocket *socket = server.nextPendingConnection()) {
                auto respond = [socket, &response] {
                    if (socket->property("responded").toBool()) return;
                    socket->setProperty("responded", true);
                    socket->readAll();
                    socket->write(response);
                    socket->disconnectFromHost();
                };
                QObject::connect(socket, &QTcpSocket::readyRead, socket, respond);
                if (socket->bytesAvailable() > 0) respond();
                QObject::connect(socket, &QTcpSocket::disconnected, socket,
                                 &QObject::deleteLater);
            }
        });

        const auto pairTempDirs = [] {
            return QDir(QDir::tempPath())
                .entryList({QStringLiteral("orpi-pair-*")},
                           QDir::Dirs | QDir::Hidden, QDir::Name);
        };
        const QStringList before = pairTempDirs();
        EdgePairing pairing;
        QString error;
        const QString url =
            QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());

        // redeemWithEdge 已改成异步：返回值只表示「请求已发起」，结果走 completed。
        QSignalSpy redeemSpy(&pairing, &EdgePairing::completed);
        QVERIFY(pairing.redeemWithEdge(url, QString(), QStringLiteral("123456")));
        QVERIFY2(redeemSpy.wait(15000), "pairing did not complete");
        QCOMPARE(redeemSpy.first().at(0).toBool(), false);
        error = redeemSpy.first().at(1).toString();
        QVERIFY(!error.isEmpty());
        QCOMPARE(pairTempDirs(), before);
        QVERIFY(!QFile::exists(QDir::tempPath() + QStringLiteral("/orpi-edge-pair.key")));
        QVERIFY(!QFile::exists(QDir::tempPath() + QStringLiteral("/orpi-edge-pair.csr")));

        // 「200 但没有 cert_pem」同样在生成私钥/CSR 之后失败，也必须清理。
        response = QByteArrayLiteral(
            "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
            "Content-Length: 2\r\nConnection: close\r\n\r\n{}");
        error.clear();
        QSignalSpy redeemSpy2(&pairing, &EdgePairing::completed);
        QVERIFY(pairing.redeemWithEdge(url, QString(), QStringLiteral("123456")));
        QVERIFY2(redeemSpy2.wait(15000), "pairing did not complete");
        QCOMPARE(redeemSpy2.first().at(0).toBool(), false);
        QCOMPARE(redeemSpy2.first().at(1).toString(), QStringLiteral("边没有返回证书"));
        QCOMPARE(pairTempDirs(), before);
    }
};

QTEST_GUILESS_MAIN(EdgePairingTest)
#include "edge_pairing_test.moc"
