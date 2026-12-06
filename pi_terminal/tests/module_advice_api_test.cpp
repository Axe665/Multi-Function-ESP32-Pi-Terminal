#include <QtTest>
#include <QSignalSpy>

#include "core/HypervisorClient.h"
#include "core/ModuleAdviceApi.h"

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
};

QTEST_GUILESS_MAIN(ModuleAdviceApiTest)
#include "module_advice_api_test.moc"
