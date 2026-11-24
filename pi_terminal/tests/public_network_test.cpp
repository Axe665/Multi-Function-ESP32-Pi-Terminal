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
    // 本机开着 fake-IP 代理（Clash/Mihomo 默认 198.18.0.1/16）时，系统 DNS
    // 把所有域名都解析到这个段。按「非公网」拒绝会让天气/校时/音乐/浏览器
    // 全线 403，用户被迫关代理才能用。默认放行，可用环境变量收紧。
    // 见 docs/known-issues.md 第 5 条。
    void proxyFakeIpIsAllowedByDefault()
    {
        QVERIFY(PublicNetwork::isPublicAddress(QHostAddress(QStringLiteral("198.18.0.20"))));
        QVERIFY(PublicNetwork::isPublicAddress(QHostAddress(QStringLiteral("198.18.0.1"))));
        QVERIFY(PublicNetwork::isPublicAddress(QHostAddress(QStringLiteral("198.19.255.254"))));
        // IPv4-mapped 走同一判定，不能从这里绕过。
        QVERIFY(PublicNetwork::isPublicAddress(
            QHostAddress(QStringLiteral("::ffff:198.18.0.20"))));
        // 真正的内网/回环仍然拒绝：fake-IP 放行不等于把边界整体放开。
        QVERIFY(!PublicNetwork::isPublicAddress(QHostAddress(QStringLiteral("192.168.1.10"))));
        QVERIFY(!PublicNetwork::isPublicAddress(QHostAddress(QStringLiteral("10.0.0.5"))));
        QVERIFY(!PublicNetwork::isPublicAddress(QHostAddress(QStringLiteral("127.0.0.1"))));
        QVERIFY(!PublicNetwork::isPublicAddress(QHostAddress(QStringLiteral("169.254.1.1"))));
    }

    void strictModeRejectsProxyFakeIp()
    {
        qputenv("ORANGE_PI_STRICT_PUBLIC_NETWORK", QByteArrayLiteral("1"));
        QVERIFY(!PublicNetwork::isPublicAddress(QHostAddress(QStringLiteral("198.18.0.20"))));
        QVERIFY(!PublicNetwork::isPublicAddress(
            QHostAddress(QStringLiteral("::ffff:198.18.0.20"))));
        // 收紧只影响 fake-IP 段，正常公网地址不受牵连。
        QVERIFY(PublicNetwork::isPublicAddress(QHostAddress(QStringLiteral("8.8.8.8"))));
        qunsetenv("ORANGE_PI_STRICT_PUBLIC_NETWORK");
        QVERIFY(PublicNetwork::isPublicAddress(QHostAddress(QStringLiteral("198.18.0.20"))));
    }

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
