#include <QtTest>

#include "net/PublicNetwork.h"

// 方案 §4.7：advice 通道只允许局域网（私网/链路本地/回环），公有 API 由云端出网。
// 这条边界之前反了：advice 也走 isPublicHost，端→局域网边必被拒。
class PublicNetworkTest : public QObject {
    Q_OBJECT
private slots:
    void privateHostsAreRecognized()
    {
        QVERIFY(PublicNetwork::isPrivateHost(QStringLiteral("127.0.0.1")));
        QVERIFY(PublicNetwork::isPrivateHost(QStringLiteral("192.168.1.10")));
        QVERIFY(PublicNetwork::isPrivateHost(QStringLiteral("10.0.0.5")));
        QVERIFY(PublicNetwork::isPrivateHost(QStringLiteral("172.16.3.4")));
        QVERIFY(PublicNetwork::isPrivateHost(QStringLiteral("localhost")));
        QVERIFY(PublicNetwork::isPrivateHost(QStringLiteral("fe80::1")));
    }

    void publicHostsAreNotPrivate()
    {
        QVERIFY(!PublicNetwork::isPrivateHost(QStringLiteral("8.8.8.8")));
        QVERIFY(!PublicNetwork::isPrivateHost(QStringLiteral("1.1.1.1")));
        QVERIFY(!PublicNetwork::isPrivateHost(QStringLiteral("")));
    }

    void publicAndPrivateAreExclusiveForLiterals()
    {
        QVERIFY(PublicNetwork::isPublicHost(QStringLiteral("8.8.8.8")));
        QVERIFY(!PublicNetwork::isPublicHost(QStringLiteral("192.168.1.10")));
        QVERIFY(!PublicNetwork::isPublicHost(QStringLiteral("127.0.0.1")));
        QVERIFY(PublicNetwork::isPrivateAddress(QHostAddress(QStringLiteral("192.168.1.1"))));
        QVERIFY(!PublicNetwork::isPrivateAddress(QHostAddress(QStringLiteral("8.8.8.8"))));
    }

    // 审计缺陷 2：CGNAT 100.64/10 是 4G/5G 边/云的常见地址，必须按私网处理；
    // 双栈的 IPv4-mapped 地址（::ffff:a.b.c.d）同样复用 IPv4 判定，不能漏。
    void cgnatAndMappedAddressesArePrivate()
    {
        QVERIFY(PublicNetwork::isPrivateAddress(QHostAddress(QStringLiteral("100.64.0.1"))));
        QVERIFY(PublicNetwork::isPrivateAddress(QHostAddress(QStringLiteral("100.127.255.254"))));
        QVERIFY(!PublicNetwork::isPrivateAddress(QHostAddress(QStringLiteral("100.128.0.1"))));
        QVERIFY(PublicNetwork::isLanAddress(QHostAddress(QStringLiteral("100.64.0.1"))));
        QVERIFY(!PublicNetwork::isPublicAddress(QHostAddress(QStringLiteral("100.64.0.1"))));
        QVERIFY(PublicNetwork::isPublicAddress(QHostAddress(QStringLiteral("100.128.0.1"))));

        QVERIFY(PublicNetwork::isPrivateAddress(QHostAddress(QStringLiteral("::ffff:192.168.1.1"))));
        QVERIFY(PublicNetwork::isPrivateAddress(QHostAddress(QStringLiteral("::ffff:100.64.0.1"))));
        QVERIFY(PublicNetwork::isLanAddress(QHostAddress(QStringLiteral("::ffff:10.1.2.3"))));
        QVERIFY(!PublicNetwork::isPublicAddress(QHostAddress(QStringLiteral("::ffff:192.168.1.1"))));
        QVERIFY(PublicNetwork::isPublicAddress(QHostAddress(QStringLiteral("::ffff:8.8.8.8"))));
    }

    // 审计缺陷 1：advice 只允许 RFC1918 + CGNAT；回环/localhost 能证明「不是公网」，
    // 但证明不了「发往边/云」，必须与私网区分，否则 34007 能代理到本机 HTTPS 服务。
    void loopbackIsNotLan()
    {
        QVERIFY(!PublicNetwork::isLanAddress(QHostAddress(QStringLiteral("127.0.0.1"))));
        QVERIFY(!PublicNetwork::isLanAddress(QHostAddress(QStringLiteral("::1"))));
        QVERIFY(!PublicNetwork::isLanAddress(QHostAddress(QStringLiteral("::ffff:127.0.0.1"))));
        QVERIFY(!PublicNetwork::isLanAddress(QHostAddress(QStringLiteral("8.8.8.8"))));
        QVERIFY(PublicNetwork::isLanAddress(QHostAddress(QStringLiteral("192.168.1.10"))));
        QVERIFY(PublicNetwork::isLanAddress(QHostAddress(QStringLiteral("10.0.0.5"))));
        QVERIFY(PublicNetwork::isLanAddress(QHostAddress(QStringLiteral("172.16.3.4"))));
        QVERIFY(!PublicNetwork::isLanAddressList(QList<QHostAddress>()));
        QVERIFY(!PublicNetwork::isLanAddressList({QHostAddress(QStringLiteral("192.168.1.10")),
                                                  QHostAddress(QStringLiteral("127.0.0.1"))}));
        QVERIFY(PublicNetwork::isLanAddressList(
            {QHostAddress(QStringLiteral("192.168.1.10"))}));

        QVERIFY(PublicNetwork::isLoopbackHost(QStringLiteral("localhost")));
        QVERIFY(PublicNetwork::isLoopbackHost(QStringLiteral("127.0.0.1")));
        QVERIFY(PublicNetwork::isLoopbackHost(QStringLiteral("::1")));
        QVERIFY(PublicNetwork::isLoopbackHost(QStringLiteral("::ffff:127.0.0.1")));
        QVERIFY(!PublicNetwork::isLoopbackHost(QStringLiteral("192.168.1.10")));
        QVERIFY(!PublicNetwork::isLoopbackHost(QString()));
    }
};

QTEST_MAIN(PublicNetworkTest)
#include "public_network_test.moc"
