#include <QtTest>

#include "core/EdgeDiscovery.h"

class EdgeDiscoveryTest : public QObject {
    Q_OBJECT
private slots:
    // 方案 §4.7：解析 avahi-browse 的 = 行（含 TXT）。
    void parsesResolvedLine()
    {
        const auto service = EdgeDiscovery::parseResolvedLine(QStringLiteral(
            "=;eth0;IPv4;edge-1;_orpi-edge._tcp;local;host.local;192.168.1.2;8443;"
            "\"ca=aa:bb:cc,path=/v1\";"));
        QVERIFY(service.has_value());
        QCOMPARE(service->name, QStringLiteral("edge-1"));
        QCOMPARE(service->host, QStringLiteral("host.local"));
        QCOMPARE(service->address, QStringLiteral("192.168.1.2"));
        QCOMPARE(service->port, quint16(8443));
        QCOMPARE(service->caFingerprint, QStringLiteral("aa:bb:cc"));
        QCOMPARE(service->txt.value(QStringLiteral("path")), QStringLiteral("/v1"));
    }

    // 方案附录 C：TXT 字段是 ca_fp；历史固件用 ca，两种都要认。
    void acceptsCaFpTxtRecord()
    {
        const auto service = EdgeDiscovery::parseResolvedLine(QStringLiteral(
            "=;eth0;IPv4;edge-1;_orpi-edge._tcp;local;host.local;192.168.1.2;8443;"
            "\"v=1,id=edge-1,port=8443,ca_fp=aa:bb:cc\";"));
        QVERIFY(service.has_value());
        QCOMPARE(service->caFingerprint, QStringLiteral("aa:bb:cc"));
        QVERIFY(EdgeDiscovery::fingerprintMatches(QStringLiteral("aabbcc"),
                                                  service->caFingerprint));
    }

    void rejectsMalformedLines()
    {
        QVERIFY(!EdgeDiscovery::parseResolvedLine(QStringLiteral("+;eth0;IPv4;edge")).has_value());
        QVERIFY(!EdgeDiscovery::parseResolvedLine(QStringLiteral("garbage")).has_value());
        // 端口为 0 的行不完整。
        QVERIFY(!EdgeDiscovery::parseResolvedLine(QStringLiteral(
            "=;eth0;IPv4;edge-1;_orpi-edge._tcp;local;host;10.0.0.1;0;\"ca=x\";")).has_value());
    }

    // 审计缺陷 6：TXT 的 port 与 SRV 记录是 MQTT 端口（默认 8883），不能拿去拼
    // https://<ip>:<port>/v1/model/trend；API 端口只认 TXT 的 api_port，缺省 443。
    void apiPortDefaultsToHttps()
    {
        QMap<QString, QString> txt;
        QCOMPARE(EdgeDiscovery::apiPortFromTxt(txt), quint16(443));
        txt.insert(QStringLiteral("api_port"), QStringLiteral("8443"));
        QCOMPARE(EdgeDiscovery::apiPortFromTxt(txt), quint16(8443));
        txt.insert(QStringLiteral("api_port"), QStringLiteral("0"));
        QCOMPARE(EdgeDiscovery::apiPortFromTxt(txt), quint16(443));
        txt.insert(QStringLiteral("api_port"), QStringLiteral("not-a-port"));
        QCOMPARE(EdgeDiscovery::apiPortFromTxt(txt), quint16(443));
        txt.insert(QStringLiteral("api_port"), QStringLiteral("70000"));
        QCOMPARE(EdgeDiscovery::apiPortFromTxt(txt), quint16(443));
    }

    void fingerprintsAreNormalized()
    {
        QVERIFY(EdgeDiscovery::fingerprintMatches(
            QStringLiteral("AA:BB:CC"), QStringLiteral("aa:bb:cc")));
        QVERIFY(EdgeDiscovery::fingerprintMatches(
            QStringLiteral("aabbcc"), QStringLiteral("AA BB CC")));
        QVERIFY(!EdgeDiscovery::fingerprintMatches(
            QStringLiteral("aabbcc"), QStringLiteral("aabbcd")));
        // 空信任根不信任任何边。
        QVERIFY(!EdgeDiscovery::fingerprintMatches(QString(), QStringLiteral("aabbcc")));
    }

    void availabilityFollowsToolPresence()
    {
        // 开发机装了 avahi-utils；未装环境返回 false，两者都接受，只要求不崩溃。
        const EdgeDiscovery discovery;
        Q_UNUSED(discovery.available());
        QVERIFY(discovery.edges().isEmpty());
    }
};

QTEST_MAIN(EdgeDiscoveryTest)
#include "edge_discovery_test.moc"
