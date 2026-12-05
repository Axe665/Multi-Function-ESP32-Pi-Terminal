// 方案 §11.1：证书吊销。端侧用「吊销序列号清单」实现，边侧以后决定 CRL
// 下发格式时只换生成方式，客户端不变。这里只测清单解析与比对语义。
#include "hypervisor/TlsRevocation.h"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

namespace {
void writeList(const QString &path, const QByteArray &body)
{
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(body);
    file.close();
}
}  // namespace

class TlsRevocationTest : public QObject {
    Q_OBJECT
private slots:
    void storesNormalizedSerials();
    void matchesEquivalentSerialFormats();
    void missingOrEmptyListNeverRevokes();
    void directoryAsListDoesNotCrash();
};

void TlsRevocationTest::storesNormalizedSerials()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath("revoked-serials");
    writeList(path, "# revoked by edge CA\n0a1b2c\n\n00:DE:AD:BE:EF\n");
    qputenv("ORPI_TLS_REVOCATION_LIST", path.toUtf8());
    const QStringList serials = security::TlsRevocation::revokedSerials();
    QCOMPARE(serials.size(), 2);
    QVERIFY(serials.contains(QStringLiteral("A1B2C")));
    QVERIFY(serials.contains(QStringLiteral("DEADBEEF")));
    qunsetenv("ORPI_TLS_REVOCATION_LIST");
}

void TlsRevocationTest::matchesEquivalentSerialFormats()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath("revoked-serials");
    writeList(path, "A1B2C\n");
    qputenv("ORPI_TLS_REVOCATION_LIST", path.toUtf8());
    QVERIFY(security::TlsRevocation::isRevokedSerial(QStringLiteral("a1b2c")));
    QVERIFY(security::TlsRevocation::isRevokedSerial(QStringLiteral("0A1B2C")));
    QVERIFY(security::TlsRevocation::isRevokedSerial(QStringLiteral("00:A1:B2:C")));
    QVERIFY(!security::TlsRevocation::isRevokedSerial(QStringLiteral("A1B2D")));
    QVERIFY(!security::TlsRevocation::isRevokedSerial(QString()));
    qunsetenv("ORPI_TLS_REVOCATION_LIST");
}

void TlsRevocationTest::missingOrEmptyListNeverRevokes()
{
    qputenv("ORPI_TLS_REVOCATION_LIST", "/nonexistent/revoked-serials");
    QVERIFY(security::TlsRevocation::revokedSerials().isEmpty());
    QVERIFY(!security::TlsRevocation::isRevokedSerial(QStringLiteral("A1B2C")));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath("empty");
    writeList(path, "");
    qputenv("ORPI_TLS_REVOCATION_LIST", path.toUtf8());
    QVERIFY(!security::TlsRevocation::isRevokedSerial(QStringLiteral("A1B2C")));
    qunsetenv("ORPI_TLS_REVOCATION_LIST");
}

void TlsRevocationTest::directoryAsListDoesNotCrash()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    qputenv("ORPI_TLS_REVOCATION_LIST", dir.path().toUtf8());
    QVERIFY(security::TlsRevocation::revokedSerials().isEmpty());
    qunsetenv("ORPI_TLS_REVOCATION_LIST");
}

QTEST_MAIN(TlsRevocationTest)
#include "tls_revocation_test.moc"
