// IT-014 的 Z 侧门控部分（§0.8.5 / §0.8.4）+ 双模 lane 回退判定（§1.1）。
// 传输层（BleTransport/HotspotLanTransport）归 D，这里只测会话门控与纯策略判定。
#include "core/LaneGate.h"
#include "core/TransportPolicy.h"

#include <QSignalSpy>
#include <QtTest>

class LaneGateTest : public QObject {
    Q_OBJECT

private:
    static QJsonObject bleModuleFields()
    {
        return QJsonObject{
            {"boot_id", "0123456789abcdef0123456789abcdef"},
            {"ble_name", "MODULE_EXAMPLE"},
            {"ble_address", "aa:bb:cc:dd:ee:ff"},
            {"ble_key_ready", true},
        };
    }

    static QJsonObject moduleConfig(const QString &mode, const QString &package)
    {
        QJsonObject config{{"schema", "module-transport-v1"},
                           {"transport_mode", mode},
                           {"package_transport", package}};
        if (mode != "fixed_hotspot_lan") {
            const QJsonObject fields = bleModuleFields();
            for (auto it = fields.begin(); it != fields.end(); ++it) config.insert(it.key(), it.value());
        }
        return config;
    }

private slots:
    void noSessionRejectsBusinessData() {
        LaneGate gate;
        QCOMPARE(gate.requestSwitch(LaneGate::Lane::Lan), LaneGate::Verdict::RejectedNoSession);
    }

    void switchRequiresReAuthentication() {
        LaneGate gate;
        gate.beginAttach(QStringLiteral("u1"), QStringLiteral("m-1"));
        // 未认证的 lane 不能接业务数据。
        QCOMPARE(gate.requestSwitch(LaneGate::Lane::Lan), LaneGate::Verdict::RejectedNotAuthed);

        gate.markAuthenticated(LaneGate::Lane::Lan);
        QCOMPARE(gate.requestSwitch(LaneGate::Lane::Lan), LaneGate::Verdict::Accepted);

        // LAN 断开后切 BLE：BLE 还没认证，必须拒绝。
        gate.dropLane(LaneGate::Lane::Lan);
        QCOMPARE(gate.requestSwitch(LaneGate::Lane::Ble), LaneGate::Verdict::RejectedNotAuthed);
        gate.markAuthenticated(LaneGate::Lane::Ble);
        QCOMPARE(gate.requestSwitch(LaneGate::Lane::Ble), LaneGate::Verdict::Accepted);
    }

    void staleAuthenticationIsDroppedOnDisconnect() {
        LaneGate gate;
        gate.beginAttach(QStringLiteral("u1"), QStringLiteral("m-1"));
        gate.markAuthenticated(LaneGate::Lane::Ble);
        QCOMPARE(gate.requestSwitch(LaneGate::Lane::Ble), LaneGate::Verdict::Accepted);
        gate.dropLane(LaneGate::Lane::Ble);
        // 断线后不得搬用旧认证直接切回。
        QCOMPARE(gate.requestSwitch(LaneGate::Lane::Ble), LaneGate::Verdict::RejectedNotAuthed);
    }

    // 首次选中某条 lane 不算切换：切换预算只用于真正的 lane 变更（§1.1）。
    void firstLaneSelectionDoesNotConsumeBudget() {
        LaneGate gate;
        gate.beginAttach(QStringLiteral("u1"), QStringLiteral("m-1"));
        gate.markAuthenticated(LaneGate::Lane::Lan);
        QCOMPARE(gate.requestSwitch(LaneGate::Lane::Lan), LaneGate::Verdict::Accepted);
        QCOMPARE(gate.switchCount(), 0);
        // 同 lane 重复请求也不算切换。
        QCOMPARE(gate.requestSwitch(LaneGate::Lane::Lan), LaneGate::Verdict::Accepted);
        QCOMPARE(gate.switchCount(), 0);
    }

    void atMostThreeSwitchesPerAttach() {
        LaneGate gate;
        gate.beginAttach(QStringLiteral("u1"), QStringLiteral("m-1"));
        auto switchTo = [&](LaneGate::Lane lane) {
            gate.markAuthenticated(lane);
            return gate.requestSwitch(lane);
        };
        QCOMPARE(switchTo(LaneGate::Lane::Lan), LaneGate::Verdict::Accepted);   // 首次：不计
        QCOMPARE(gate.switchCount(), 0);
        QCOMPARE(switchTo(LaneGate::Lane::Ble), LaneGate::Verdict::Accepted);   // 1
        QCOMPARE(switchTo(LaneGate::Lane::Lan), LaneGate::Verdict::Accepted);   // 2
        QCOMPARE(switchTo(LaneGate::Lane::Ble), LaneGate::Verdict::Accepted);   // 3
        QCOMPARE(gate.switchCount(), 3);
        // 第 4 次 lane 变更必须失败。
        QCOMPARE(switchTo(LaneGate::Lane::Lan), LaneGate::Verdict::RejectedTooMany);
        QCOMPARE(gate.switchCount(), 3);
    }

    void newAttachResetsSwitchCount() {
        LaneGate gate;
        gate.beginAttach(QStringLiteral("u1"), QStringLiteral("m-1"));
        for (int i = 0; i < 4; ++i) {
            const auto lane = i % 2 ? LaneGate::Lane::Ble : LaneGate::Lane::Lan;
            gate.markAuthenticated(lane);
            gate.requestSwitch(lane);
        }
        QCOMPARE(gate.switchCount(), 3);
        // 重新 attach 后计数与认证都重置。
        gate.beginAttach(QStringLiteral("u1"), QStringLiteral("m-1"));
        QCOMPARE(gate.switchCount(), 0);
        QCOMPARE(gate.current(), LaneGate::Lane::None);
    }

    // 用户手动“重试/连接”开启新周期：计数归零，但当前 lane 的认证保留。
    void resetSwitchBudgetKeepsAuthentication() {
        LaneGate gate;
        gate.beginAttach(QStringLiteral("u1"), QStringLiteral("m-1"));
        gate.markAuthenticated(LaneGate::Lane::Lan);
        gate.requestSwitch(LaneGate::Lane::Lan);
        gate.markAuthenticated(LaneGate::Lane::Ble);
        gate.requestSwitch(LaneGate::Lane::Ble);
        gate.markAuthenticated(LaneGate::Lane::Lan);
        gate.requestSwitch(LaneGate::Lane::Lan);
        gate.markAuthenticated(LaneGate::Lane::Ble);
        gate.requestSwitch(LaneGate::Lane::Ble);
        QCOMPARE(gate.switchCount(), 3);
        gate.resetSwitchBudget();
        QCOMPARE(gate.switchCount(), 0);
        QCOMPARE(gate.current(), LaneGate::Lane::Ble);
        // 认证仍在：同一 lane 继续收数据，无需重新认证。
        QCOMPARE(gate.requestSwitch(LaneGate::Lane::Ble), LaneGate::Verdict::Accepted);
        // 新预算允许再切一次。
        gate.markAuthenticated(LaneGate::Lane::Lan);
        QCOMPARE(gate.requestSwitch(LaneGate::Lane::Lan), LaneGate::Verdict::Accepted);
        QCOMPARE(gate.switchCount(), 1);
    }

    void invalidateBlocksFurtherSwitching() {
        LaneGate gate;
        gate.beginAttach(QStringLiteral("u1"), QStringLiteral("m-1"));
        gate.markAuthenticated(LaneGate::Lane::Lan);
        QCOMPARE(gate.requestSwitch(LaneGate::Lane::Lan), LaneGate::Verdict::Accepted);

        QSignalSpy invalidated(&gate, &LaneGate::invalidated);
        gate.invalidateAll(QStringLiteral("user switched"));
        QCOMPARE(invalidated.count(), 1);
        // 撤权后旧认证作废，下一条业务数据进不来。
        QCOMPARE(gate.requestSwitch(LaneGate::Lane::Lan), LaneGate::Verdict::RejectedNotAuthed);
    }

    void payloadLimitIs512Bytes() {
        QVERIFY(LaneGate::payloadAcceptable(0));
        QVERIFY(LaneGate::payloadAcceptable(512));
        // 超出返回 INVALID_MESSAGE（由调用方映射）。
        QVERIFY(!LaneGate::payloadAcceptable(513));
        QVERIFY(!LaneGate::payloadAcceptable(-1));
    }

    // ── TransportPolicy：四种传输模式（§1）──
    void transportPolicySupportsFourModes() {
        const auto lan = TransportPolicy::fromProfile({{"transport_mode", "fixed_hotspot_lan"}});
        QVERIFY(lan.valid());
        QVERIFY(lan.allowsLan()); QVERIFY(!lan.allowsBle()); QVERIFY(!lan.isDual());
        QVERIFY(lan.sessionNeedsHotspot());
        QCOMPARE(lan.initialTransport(), quint8(2));

        const auto ble = TransportPolicy::fromProfile({{"transport_mode", "fixed_ble"}});
        QVERIFY(ble.valid());
        QVERIFY(ble.allowsBle()); QVERIFY(!ble.allowsLan()); QVERIFY(!ble.isDual());
        QVERIFY(!ble.sessionNeedsHotspot());   // BLE-only 配对入口/热点包按需，不常开
        QCOMPARE(ble.initialTransport(), quint8(1));

        const auto bleFirst = TransportPolicy::fromProfile({{"transport_mode", "dual_ble_first"}});
        QVERIFY(bleFirst.valid());
        QVERIFY(bleFirst.allowsBle()); QVERIFY(bleFirst.allowsLan()); QVERIFY(bleFirst.isDual());
        QCOMPARE(bleFirst.initialTransport(), quint8(1));
        // dual_ble_first 热点只在尝试 LAN 时才申请（策略本身不要求常开）。
        QVERIFY(!bleFirst.sessionNeedsHotspot());
        QVERIFY(bleFirst.laneNeedsHotspot(2));

        const auto lanFirst = TransportPolicy::fromProfile({{"transport_mode", "dual_lan_first"}});
        QVERIFY(lanFirst.valid());
        QVERIFY(lanFirst.allowsLan()); QVERIFY(lanFirst.allowsBle()); QVERIFY(lanFirst.isDual());
        QCOMPARE(lanFirst.initialTransport(), quint8(2));
        QVERIFY(lanFirst.sessionNeedsHotspot());
        QVERIFY(lanFirst.laneNeedsHotspot(2));

        QVERIFY(!TransportPolicy::fromProfile({{"transport_mode", "fixed_ble_and_hotspot_lan"}}).valid());
    }

    // ── 回退判定：只有双模 + 链路故障才换 lane；安全失败永不换；3 次为止 ──
    void fallbackDecisionOnlyForDualLinkFailure() {
        const auto bleFirst = TransportPolicy::fromProfile({{"transport_mode", "dual_ble_first"}});
        auto decision = bleFirst.fallbackDecision(1, TransportPolicy::FailureClass::Link, 0);
        QVERIFY(decision.switchLane);
        QCOMPARE(decision.nextTransport, quint8(2));
        QVERIFY(!decision.exhausted);
        // 安全失败：不换 lane。
        decision = bleFirst.fallbackDecision(1, TransportPolicy::FailureClass::Security, 0);
        QVERIFY(!decision.switchLane); QVERIFY(!decision.exhausted);
        QCOMPARE(decision.nextTransport, quint8(0));

        const auto lanFirst = TransportPolicy::fromProfile({{"transport_mode", "dual_lan_first"}});
        decision = lanFirst.fallbackDecision(2, TransportPolicy::FailureClass::Link, 0);
        QVERIFY(decision.switchLane);
        QCOMPARE(decision.nextTransport, quint8(1));

        // 单模：链路故障不换 lane（保持 data_lost 重试逻辑）。
        for (const auto *mode : {"fixed_ble", "fixed_hotspot_lan"}) {
            const auto single = TransportPolicy::fromProfile({{"transport_mode", mode}});
            const quint8 attempted = QLatin1String(mode) == QLatin1String("fixed_ble") ? 1 : 2;
            decision = single.fallbackDecision(attempted, TransportPolicy::FailureClass::Link, 0);
            QVERIFY(!decision.switchLane); QVERIFY(!decision.exhausted);
            QCOMPARE(decision.nextTransport, quint8(0));
        }
    }

    void fallbackBudgetAllowsThreeSwitches() {
        const auto policy = TransportPolicy::fromProfile({{"transport_mode", "dual_lan_first"}});
        // switchesUsed = 0/1/2 时继续切换；3 次用尽后 exhausted、不再切换。
        for (int used = 0; used < TransportPolicy::kMaxLaneSwitches; ++used) {
            const auto decision = policy.fallbackDecision(
                quint8(used % 2 ? 2 : 1), TransportPolicy::FailureClass::Link, used);
            QVERIFY2(decision.switchLane, qPrintable(QString::number(used)));
            QVERIFY(!decision.exhausted);
        }
        const auto exhausted = policy.fallbackDecision(
            1, TransportPolicy::FailureClass::Link, TransportPolicy::kMaxLaneSwitches);
        QVERIFY(!exhausted.switchLane);
        QVERIFY(exhausted.exhausted);
        QCOMPARE(exhausted.nextTransport, quint8(0));
    }

    // 配对成功后的主动切回（如 dual_ble_first LAN→BLE）同样计入 3 次上限。
    void explicitSwitchOnlyForDualAndBudgeted() {
        const auto bleFirst = TransportPolicy::fromProfile({{"transport_mode", "dual_ble_first"}});
        auto decision = bleFirst.explicitSwitch(2, 0);
        QVERIFY(decision.switchLane);
        QCOMPARE(decision.nextTransport, quint8(1));
        decision = bleFirst.explicitSwitch(2, 3);
        QVERIFY(!decision.switchLane);
        QVERIFY(decision.exhausted);
        // 单模不支持主动换 lane。
        const auto lanOnly = TransportPolicy::fromProfile({{"transport_mode", "fixed_hotspot_lan"}});
        QVERIFY(!lanOnly.explicitSwitch(2, 0).switchLane);
        QVERIFY(!lanOnly.explicitSwitch(2, 0).exhausted);
    }

    // LAN 目标：模块上报 lan_address/lan_port 优先，缺失回退 profile address/port。
    void lanTargetPrefersModuleReport() {
        QString address;
        quint16 port = 0;
        QString error;
        const QJsonObject both{{"address", "192.168.50.2"}, {"port", 4580},
                               {"lan_address", "192.168.4.10"}, {"lan_port", 4581}};
        QVERIFY(TransportPolicy::resolveLanTarget(both, &address, &port, &error));
        QCOMPARE(address, QStringLiteral("192.168.4.10"));
        QCOMPARE(port, quint16(4581));

        const QJsonObject profileOnly{{"address", "192.168.50.2"}, {"port", 4580}};
        QVERIFY(TransportPolicy::resolveLanTarget(profileOnly, &address, &port, &error));
        QCOMPARE(address, QStringLiteral("192.168.50.2"));
        QCOMPARE(port, quint16(4580));

        // 两者都没有：缺少 LAN 目标地址（配置缺失，不是链路故障）。
        error.clear();
        QVERIFY(!TransportPolicy::resolveLanTarget(QJsonObject{}, &address, &port, &error));
        QCOMPARE(error, QStringLiteral("缺少 LAN 目标地址"));
        // 模块上报但不成对/格式非法：fail closed，不静默回退旧 profile。
        QVERIFY(!TransportPolicy::resolveLanTarget(
            {{"address", "192.168.50.2"}, {"port", 4580}, {"lan_address", "192.168.4.10"}},
            &address, &port, &error));
        QVERIFY(!TransportPolicy::resolveLanTarget(
            {{"lan_address", "192.168.4.10"}, {"lan_port", 70000}}, &address, &port, &error));
    }

    // 2×3 种业务 lane/包通道组合全部合法，且 applyModuleConfig/fromProfile 判定一致。
    void fourModesTimesThreePackagesAreValid() {
        for (const auto *mode : {"fixed_ble", "fixed_hotspot_lan", "dual_ble_first", "dual_lan_first"}) {
            for (const auto *package : {"data", "http", "hotspot_lan"}) {
                const QJsonObject config = moduleConfig(QLatin1String(mode), QLatin1String(package));
                QJsonObject host;
                QVERIFY2(TransportPolicy::applyModuleConfig(&host, config),
                         qPrintable(QStringLiteral("%1/%2").arg(mode, package)));
                QVERIFY2(TransportPolicy::fromProfile(config).valid(),
                         qPrintable(QStringLiteral("%1/%2").arg(mode, package)));
                QCOMPARE(host.value("transport_mode").toString(), QString::fromLatin1(mode));
                QCOMPARE(host.value("package_transport").toString(), QString::fromLatin1(package));
            }
        }
    }
};

QTEST_GUILESS_MAIN(LaneGateTest)
#include "lane_gate_test.moc"
