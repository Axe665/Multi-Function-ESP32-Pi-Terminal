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
};

QTEST_MAIN(PublicNetworkTest)
#include "public_network_test.moc"
