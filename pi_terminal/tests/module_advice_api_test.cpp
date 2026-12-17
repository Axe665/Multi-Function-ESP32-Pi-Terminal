#include <QtTest>
#include <QSignalSpy>

#include <QDir>
#include <QTemporaryDir>

#include "core/HypervisorClient.h"
#include "core/ModuleAdviceApi.h"
#include "security/DeviceBinding.h"
#include "security/SessionManager.h"
#include "security/UserDatabase.h"

// user-side appAdvice（方案 §4.5）的降级语义：
// 没有客户端 / 未登录 / 未连接时一律失败，不伪造建议。
class ModuleAdviceApiTest : public QObject {
    Q_OBJECT

private slots:
    void unavailableWithoutClient()
    {
        ModuleAdviceApi api(nullptr);
        QVERIFY(!api.ready());
        QSignalSpy failed(&api, &ModuleAdviceApi::adviceFailed);
        api.request({{QStringLiteral("record"), QStringLiteral("measurement.blood_pressure")}});
        QCOMPARE(failed.count(), 1);
        QCOMPARE(failed.first().at(1).toString(), QStringLiteral("UNAVAILABLE"));
    }

    void unavailableWhenDisconnected()
    {
        HypervisorClient client;
        ModuleAdviceApi api(&client);
        api.setModuleId(83);
        api.setSessionReady(true);
        QVERIFY(!api.ready());   // client 未连接
        QSignalSpy failed(&api, &ModuleAdviceApi::adviceFailed);
        api.request({{QStringLiteral("record"), QStringLiteral("measurement.blood_pressure")}});
        QCOMPARE(failed.count(), 1);
        QCOMPARE(failed.first().at(1).toString(), QStringLiteral("UNAVAILABLE"));
    }

    void readyNeedsSessionAndModule()
    {
        HypervisorClient client;
        ModuleAdviceApi api(&client);
        QVERIFY(!api.ready());
        api.setModuleId(83);
        QVERIFY(!api.ready());
        api.setSessionReady(true);
        QVERIFY(!api.ready());   // 仍缺连接
        api.clear();
        QVERIFY(!api.ready());
    }

    // 访问门控上下文（§4）：没有 deviceUid/绑定管理器默认拒绝；有效所有者可用；
    // 未批准用户被拒；撤销后立即变为 REVOKED（ModuleAdviceApi 的门控由
    // ModuleUseGate 统一判定，不靠 QML 隐藏）。
    void accessGateUsesBindingAndSession()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString uid = QStringLiteral("0123456789abcdef0123456789abcdef");
        security::UserDatabase db(dir.path() + QStringLiteral("/db"));
        QVERIFY(db.openForSession(QStringLiteral("usera"), QByteArray(32, 'a')));
        security::DeviceBindingManager binding(
            QDir(dir.path()).filePath(QStringLiteral("device-registry.db")));
        binding.setUserDatabase(&db);
        QVERIFY(binding.bindFirst(uid, 83, QStringLiteral("usera"),
                                  QStringLiteral("Owner"), false, nullptr,
                                  QStringLiteral("inst-1")));
        security::SessionManager owner(nullptr, nullptr);
        QVERIFY(!owner.begin(QStringLiteral("usera"), QByteArray(32, 'a'), false).isEmpty());

        HypervisorClient client;
        ModuleAdviceApi api(&client);
        api.setModuleId(83);
        api.setModuleInstance(QStringLiteral("inst-1"));
        api.setDeviceUid(uid);
        // 未注入 session/binding：默认拒绝（mtcli 等无批准上下文）。
        QCOMPARE(api.accessDecision().state, security::ModuleUseGate::State::Unbound);
        api.setSessionManager(&owner);
        api.setDeviceBinding(&binding);
        QVERIFY(api.accessDecision().allowed());

        // 未批准用户：NOT_APPROVED；待审批：PENDING。
        security::SessionManager stranger(nullptr, nullptr);
        QVERIFY(!stranger.begin(QStringLiteral("userb"), QByteArray(32, 'b'), false).isEmpty());
        api.setSessionManager(&stranger);
        QCOMPARE(api.accessDecision().state, security::ModuleUseGate::State::NotApproved);
        QString error;
        QVERIFY2(binding.requestAccess(uid, 83, QStringLiteral("userb"),
                                       QStringLiteral("Bob"), &error), qPrintable(error));
        QCOMPARE(api.accessDecision().state, security::ModuleUseGate::State::Pending);
        const auto pending = binding.pendingFor(QStringLiteral("usera"));
        QCOMPARE(pending.size(), 1);
        QVERIFY2(binding.approve(pending.first().id, QStringLiteral("usera"), &error),
                 qPrintable(error));
        QVERIFY(api.accessDecision().allowed());
        QVERIFY2(binding.revoke(pending.first().id, QStringLiteral("usera"), &error),
                 qPrintable(error));
        QCOMPARE(api.accessDecision().state, security::ModuleUseGate::State::Revoked);

        // 实例授权：另一个 module_instance 不能借用同一 deviceUid 的授权。
        api.setModuleInstance(QStringLiteral("inst-2"));
        QCOMPARE(api.accessDecision().state, security::ModuleUseGate::State::Unbound);
    }

    // 锁屏：已批准用户的前台建议请求被拒（SESSION_LOCKED），后台自动建议门控仍放行；
    // 访客前后台都拒绝；门控由 ModuleUseGate 统一判定。
    void lockAndGuestGateStatesForAdvice()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString uid = QStringLiteral("0123456789abcdef0123456789abcdef");
        security::UserDatabase db(dir.path() + QStringLiteral("/db"));
        QVERIFY(db.openForSession(QStringLiteral("usera"), QByteArray(32, 'a')));
        security::DeviceBindingManager binding(
            QDir(dir.path()).filePath(QStringLiteral("device-registry.db")));
        binding.setUserDatabase(&db);
        QVERIFY(binding.bindFirst(uid, 83, QStringLiteral("usera"),
                                  QStringLiteral("Owner"), false, nullptr,
                                  QStringLiteral("inst-1")));
        security::SessionManager owner(nullptr, nullptr);
        QVERIFY(!owner.begin(QStringLiteral("usera"), QByteArray(32, 'a'), false).isEmpty());

        HypervisorClient client;
        ModuleAdviceApi api(&client);
        api.setModuleId(83);
        api.setModuleInstance(QStringLiteral("inst-1"));
        api.setDeviceUid(uid);
        api.setSessionManager(&owner);
        api.setDeviceBinding(&binding);
        QVERIFY(api.accessDecision().allowed());

        owner.lock();
        QCOMPARE(api.accessDecision().state, security::ModuleUseGate::State::Locked);
        QCOMPARE(api.accessDecision().errorCode, QStringLiteral("SESSION_LOCKED"));
        QCOMPARE(api.accessDecision(security::ModuleUseGate::Purpose::Background).state,
                 security::ModuleUseGate::State::Allowed);

        security::SessionManager guest(nullptr, nullptr);
        QVERIFY(!guest.begin(QStringLiteral("guest-x"), QByteArray(32, 'g'), false, true).isEmpty());
        api.setSessionManager(&guest);
        QCOMPARE(api.accessDecision().state, security::ModuleUseGate::State::Guest);
        QCOMPARE(api.accessDecision(security::ModuleUseGate::Purpose::Background).state,
                 security::ModuleUseGate::State::Guest);
        QCOMPARE(api.accessDecision().errorCode, QStringLiteral("MODULE_ACCESS_GUEST"));
    }

};

QTEST_GUILESS_MAIN(ModuleAdviceApiTest)
#include "module_advice_api_test.moc"
