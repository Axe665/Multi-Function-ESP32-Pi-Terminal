// 锁屏服务端边界 + 恢复码登录/强制改 PIN。
#include "core/ModuleDataApi.h"
#include "core/SecurityService.h"
#include "security/AuthService.h"
#include "security/DeviceBinding.h"
#include "security/RecoveryCode.h"
#include "security/SessionManager.h"
#include "security/UserService.h"

#include <QDir>
#include <QTemporaryDir>
#include <QtTest>

using namespace security;

class SecurityLockTest : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QString registry_() const { return dir_.filePath("users.json"); }
    QString locks_() const { return dir_.filePath("locks.json"); }

private slots:
    void lockedSessionDeniesDataApisAndRecoveryForcesPinChange()
    {
        qputenv("XDG_CONFIG_HOME", dir_.filePath("config").toUtf8());
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        const QString code = RecoveryCode::generate();
        QVERIFY(!code.isEmpty());
        const QString id = users.createInitialAdmin(QStringLiteral("Owner"),
                                                    QStringLiteral("246810"), code);
        QVERIFY(!id.isEmpty());
        session.refreshUsers();
        QCOMPARE(session.login(id, QStringLiteral("246810")), QString());
        QVERIFY(session.database() != nullptr);
        SecurityService service;
        service.setSessionManager(&session);
        service.setUserDatabase(session.database());

        QVERIFY(service.addManualReading(120, QStringLiteral("mmHg"), QStringLiteral("test")));
        // 访问门控（§4）：ModuleDataApi 需要设备批准上下文；本用例把设备首绑给
        // 当前管理员，验证锁屏时“已批准用户后台采集继续、前台读/服务拒绝”。
        const QString deviceUid = QStringLiteral("0123456789abcdef0123456789abcdef");
        DeviceBindingManager binding(dir_.filePath("device-registry.db"));
        binding.setUserService(&users);
        binding.setUserDatabase(session.database());
        QString bindError;
        QVERIFY2(binding.bindFirst(deviceUid, 80, id, QStringLiteral("Owner"), false, &bindError,
                                   QStringLiteral("m-1")), qPrintable(bindError));
        ModuleDataApi moduleData(80, QStringLiteral("m-1"));
        moduleData.setSessionManager(&session);
        moduleData.setDeviceBinding(&binding);
        moduleData.setDeviceUid(deviceUid);
        moduleData.setDatabase(session.database());
        QVERIFY(moduleData.ready());
        session.lock();
        QVERIFY(!moduleData.ready());
        // 已批准用户的模块后台采集在锁屏时继续（供自动建议/播报链路）。
        QVERIFY2(moduleData.appendSample({{QStringLiteral("temperature_c"), 22.0}}),
                 qPrintable(moduleData.lastError()));
        // 前台读仍被门控拒绝，错误码稳定。
        QVERIFY(moduleData.recentSamples(10).isEmpty());
        QCOMPARE(moduleData.lastError(), QStringLiteral("SESSION_LOCKED"));
        QVERIFY(!service.addManualReading(121, QStringLiteral("mmHg"), QStringLiteral("test")));
        QCOMPARE(service.lastMessage(), QString::fromLatin1(AuthResult::SessionLocked));

        QTest::qWait(1100);   // 终端级 1 次/秒
        QCOMPARE(session.unlockWithPin(QStringLiteral("246810")), QString());
        QVERIFY(service.addManualReading(122, QStringLiteral("mmHg"), QStringLiteral("test")));

        // 撤销身份必须发信号，宿主据此断 PBR 会话。
        QByteArray publicKey(65, '\x11');
        publicKey[0] = '\x04';
        QVERIFY(service.pairBridge(QStringLiteral("bridge-1"), QString::fromLatin1(publicKey.toHex())));
        const QVariantList trusted = service.trustedBridges();
        QVERIFY(!trusted.isEmpty());
        const QString fingerprint = trusted.first().toMap().value(QStringLiteral("fingerprint")).toString();
        QVERIFY(!fingerprint.isEmpty());
        QSignalSpy revoked(&service, &SecurityService::bridgeRevoked);
        QVERIFY(service.revokeBridge(fingerprint));
        QCOMPARE(revoked.count(), 1);
        QCOMPARE(revoked.at(0).at(0).toString(), QStringLiteral("bridge-1"));

        session.signOut();
        QTest::qWait(1100);
        QCOMPARE(session.loginWithRecoveryCode(id, code), QString());
        QVERIFY(session.mustChangePin());
        service.setUserDatabase(session.database());
        // mustChangePin：即使是已批准用户也不采集（新会话的数据库要重新注入）。
        ModuleDataApi recoveryData(80, QStringLiteral("m-1"));
        recoveryData.setSessionManager(&session);
        recoveryData.setDeviceBinding(&binding);
        recoveryData.setDeviceUid(deviceUid);
        recoveryData.setDatabase(session.database());
        QVERIFY(!recoveryData.appendSample({{QStringLiteral("temperature_c"), 23.0}}));
        QCOMPARE(recoveryData.lastError(), QStringLiteral("SESSION_PIN_CHANGE_REQUIRED"));
        QVERIFY(!service.addManualReading(123, QStringLiteral("mmHg"), QStringLiteral("test")));
        QCOMPARE(service.lastMessage(),
                 QString::fromLatin1(AuthResult::PinChangeRequired));

        QVERIFY(!session.setRecoveryPin(QStringLiteral("123")));   // 太短
        QVERIFY(session.setRecoveryPin(QStringLiteral("654321")));
        QVERIFY(!session.mustChangePin());
        QVERIFY(service.addManualReading(124, QStringLiteral("mmHg"), QStringLiteral("test")));

        const QString newCode = session.beginRecoveryRotation();
        QCOMPARE(newCode.size(), 29);   // 24 位 + 5 个分隔符
        QVERIFY(session.commitRecoveryRotation());
        session.cancelRecoveryRotation();
    }
};

QTEST_GUILESS_MAIN(SecurityLockTest)
#include "security_lock_test.moc"
