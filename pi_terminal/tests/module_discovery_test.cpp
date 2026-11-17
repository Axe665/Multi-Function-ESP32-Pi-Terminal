// 设备绑定 §4.5 / §5：ModuleDiscovery 的「设备发现」逻辑。
//
// 只覆盖**纯逻辑**、可确定性复现的部分：
//   · 没有要等的设备（空集合 / 全是非法 uid）时立即 finished()，不启动扫描；
//   · wantedUids 的输入过滤（只接受 32 位小写 hex，其它一律丢弃）；
//   · start()/stop() 的状态机与幂等（stop() 不是「发现结束」，不发 finished()）。
//
// **不覆盖**：真实 BLE 广播与 mDNS 报文的匹配/去重（report() 是私有、无注入点），
// 那部分需要真机或给 ModuleDiscovery 加一个可注入的发现源，见 tests-uncertain.md。
#include "net/ModuleDiscovery.h"

#include <QSet>
#include <QSignalSpy>
#include <QString>
#include <QtTest>

namespace {
const QString kValidUid = QStringLiteral("0123456789abcdef0123456789abcdef");
}  // namespace

class ModuleDiscoveryTest final : public QObject
{
    Q_OBJECT
private slots:
    // §4.5 + 实现注释：没有要等的设备时立刻结束，不启动 BLE/mDNS 扫描（省电、
    // 也避免不必要的蓝牙权限提示）。这条路径完全不碰任何真实设备/网络。
    void emptyWantedSetFinishesImmediatelyWithoutScanning()
    {
        ModuleDiscovery discovery;
        QSignalSpy finished(&discovery, &ModuleDiscovery::finished);
        QSignalSpy found(&discovery, &ModuleDiscovery::found);

        discovery.start({});
        QCOMPARE(finished.count(), 1);
        QVERIFY(!discovery.running());
        QCOMPARE(found.count(), 0);

        // stop() 已经结束的会话：幂等，不重复发 finished()。
        discovery.stop();
        QCOMPARE(finished.count(), 1);
        QVERIFY(!discovery.running());

        // 再来一次是新会话：每个会话各自发一次 finished()。
        discovery.start({});
        QCOMPARE(finished.count(), 2);
        QVERIFY(!discovery.running());
    }

    // wantedUids 过滤：只接受 32 位**小写** hex，其它一律丢弃；全被丢弃时
    // 等价于空集合 → 立即 finished()，不进入扫描。这是「只上报关心的 uid」
    // 的输入侧保证（匹配侧的 report() 过滤无法在单测里触达）。
    void invalidUidsAreFilteredOutBeforeAnyScan_data()
    {
        QTest::addColumn<QString>("uid");
        QTest::newRow("empty") << QString();
        QTest::newRow("31hex") << QStringLiteral("0123456789abcdef0123456789abcde");
        QTest::newRow("33hex") << QStringLiteral("0123456789abcdef0123456789abcdef0");
        QTest::newRow("uppercase") << QStringLiteral("0123456789ABCDEF0123456789ABCDEF");
        QTest::newRow("non-hex") << QStringLiteral("0123456789abcdef0123456789abcdeZ");
        QTest::newRow("not-a-uid") << QStringLiteral("orpi-desk");
    }

    void invalidUidsAreFilteredOutBeforeAnyScan()
    {
        QFETCH(QString, uid);
        ModuleDiscovery discovery;
        QSignalSpy finished(&discovery, &ModuleDiscovery::finished);
        QSignalSpy found(&discovery, &ModuleDiscovery::found);

        discovery.start({uid});
        QCOMPARE(finished.count(), 1);
        QVERIFY(!discovery.running());
        QCOMPARE(found.count(), 0);
    }

    // start(合法 uid) 进入扫描态；stop() 结束扫描但**不**发 finished()
    // （finished() 的语义是「两条发现路径都自然结束」，见实现 finishIfDone）。
    // 本用例只创建 BLE agent 与 UDP socket，不等任何真实广播，因此不依赖
    // 真蓝牙/真 mDNS；无适配器时 BLE 走 error 分支（只告警），不影响断言。
    void validUidEntersScanningAndStopEndsWithoutFinished()
    {
        ModuleDiscovery discovery;
        QSignalSpy finished(&discovery, &ModuleDiscovery::finished);
        QSignalSpy found(&discovery, &ModuleDiscovery::found);

        discovery.start({kValidUid});
        // 极端环境（无蓝牙后端 + mDNS 端口不可用）下两条路径可能在 start() 内
        // 就同时结束，此时无从验证「扫描态」；退化为只验证「结束态一致」。
        if (!discovery.running()) {
            QCOMPARE(finished.count(), 1);
            QCOMPARE(found.count(), 0);
            QSKIP("BLE 与 mDNS 在本环境都不可用，无法验证扫描态");
        }
        QVERIFY2(discovery.running(), "合法 wanted uid 必须进入扫描态");
        QCOMPARE(finished.count(), 0);
        QCOMPARE(found.count(), 0);

        discovery.stop();
        QVERIFY(!discovery.running());
        QCOMPARE(finished.count(), 0);  // stop() 不是「发现自然结束」
        QCOMPARE(found.count(), 0);

        // 幂等：重复 stop() 不崩、不额外发信号。
        discovery.stop();
        QVERIFY(!discovery.running());
        QCOMPARE(finished.count(), 0);
    }
};

QTEST_GUILESS_MAIN(ModuleDiscoveryTest)
#include "module_discovery_test.moc"
