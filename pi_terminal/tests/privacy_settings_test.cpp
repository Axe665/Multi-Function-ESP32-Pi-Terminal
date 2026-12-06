#include <QtTest>

#include <QDir>
#include <QFile>
#include <QSettings>
#include <QStandardPaths>

#include "core/L1OutClient.h"
#include "core/PrivacySettings.h"

class PrivacySettingsTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        // 旧实现把隐私开关写在设备级 QSettings 里；清掉它，避免"一次性继承"
        // 把本机开发时的历史值带进断言。
        QSettings settings;
        settings.clear();
    }

    void cleanup()
    {
        // 每个用例都从干净的用户目录开始，避免用例间顺序依赖。
        const QString root = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
            + QStringLiteral("/users");
        QDir(root).removeRecursively();
    }

    // 方案 §8.3：个性化默认开、群体默认关、L1-out 默认开。
    void defaultsFollowPolicy()
    {
        PrivacySettings settings;
        QVERIFY(settings.personalizationEnabled());
        QVERIFY(!settings.groupAnalyticsEnabled());
        QVERIFY(settings.l1OutEnabled());
    }

    // 未登录（没有 activeUserId）：只读默认值、写失败。
    // 隐私开关一旦落到设备级文件，下一个人登录就会继承上一个人的选择。
    void writesFailWithoutActiveUser()
    {
        PrivacySettings settings;
        QVERIFY(settings.activeUserId().isEmpty());
        QVERIFY(settings.settingsPath().isEmpty());
        settings.setL1OutEnabled(false);
        QVERIFY(!settings.l1OutEnabled());       // 内存值仍生效（QML 绑定不能断）
        QVERIFY(!QFile::exists(PrivacySettings::settingsPathFor(QStringLiteral("usera"))));

        // 非法 userId（路径穿越/超长）同样按"未登录"处理，不能拼进路径。
        settings.setActiveUserId(QStringLiteral("../etc"));
        QVERIFY(settings.activeUserId().isEmpty());
        QVERIFY(settings.settingsPath().isEmpty());
        QVERIFY(PrivacySettings::settingsPathFor(QStringLiteral("../etc")).isEmpty());
    }

    // 改为每用户文件后：值跟着 userId 走，切用户必须重读。
    void changesPersistPerUserAndReload()
    {
        {
            PrivacySettings settings;
            settings.setActiveUserId(QStringLiteral("usera"));
            QVERIFY(!settings.settingsPath().isEmpty());
            settings.setPersonalizationEnabled(false);
            settings.setGroupAnalyticsEnabled(true);
            settings.setL1OutEnabled(false);
        }
        PrivacySettings reloaded;
        // 未登录：永远是默认值，不能读到上一个用户的隐私选择。
        QVERIFY(reloaded.personalizationEnabled());
        QVERIFY(reloaded.l1OutEnabled());

        reloaded.setActiveUserId(QStringLiteral("usera"));
        QVERIFY(!reloaded.personalizationEnabled());
        QVERIFY(reloaded.groupAnalyticsEnabled());
        QVERIFY(!reloaded.l1OutEnabled());
        // 切到另一个用户：不受 usera 的选择影响。
        reloaded.setActiveUserId(QStringLiteral("userb"));
        QVERIFY(reloaded.personalizationEnabled());
        QVERIFY(!reloaded.groupAnalyticsEnabled());
        QVERIFY(reloaded.l1OutEnabled());

        // 文件只允许本人读写（隐私选择属个人信息）。
        const QFileDevice::Permissions perms =
            QFile::permissions(PrivacySettings::settingsPathFor(QStringLiteral("usera")));
        QVERIFY(perms.testFlag(QFileDevice::ReadOwner));
        QVERIFY(perms.testFlag(QFileDevice::WriteOwner));
        QVERIFY(!perms.testFlag(QFileDevice::ReadOther));
        QVERIFY(!perms.testFlag(QFileDevice::WriteOther));

        reloaded.setActiveUserId(QStringLiteral("usera"));
        reloaded.resetToDefaults();
        QVERIFY(reloaded.personalizationEnabled());
        QVERIFY(!reloaded.groupAnalyticsEnabled());
        QVERIFY(reloaded.l1OutEnabled());
    }

    void demoGroupAnalyticsRequiresOperator()
    {
        PrivacySettings settings;
        settings.setActiveUserId(QStringLiteral("usera"));
        QVERIFY(!settings.enableDemoGroupAnalytics(QStringLiteral("  ")));
        QVERIFY(!settings.groupAnalyticsEnabled());
        QSignalSpy spy(&settings, &PrivacySettings::auditRequested);
        QVERIFY(settings.enableDemoGroupAnalytics(QStringLiteral("demo-operator")));
        QVERIFY(settings.groupAnalyticsEnabled());
        QCOMPARE(spy.count(), 1);
        QVERIFY(spy.first().at(1).toString().contains(QStringLiteral("demo-operator")));
    }

    // 方案 §8.5 / §8.3「群体分析默认关」：演示开关只在本进程生效，
    // 不能写进用户的隐私文件，否则退出演示后真实用户仍在出端（L2 出端）。
    void demoGroupAnalyticsRevertsToDefaultOff()
    {
        PrivacySettings settings;
        settings.setActiveUserId(QStringLiteral("usera"));
        QVERIFY(!settings.groupAnalyticsEnabled());
        QVERIFY(settings.enableDemoGroupAnalytics(QStringLiteral("demo-init")));
        QVERIFY(settings.groupAnalyticsEnabled());

        // 同一用户重开（进程重启语义）：回到默认关。
        PrivacySettings reloaded;
        reloaded.setActiveUserId(QStringLiteral("usera"));
        QVERIFY(!reloaded.groupAnalyticsEnabled());

        // 配置文件里也不能出现"开启"的持久化记录。
        QFile ini(PrivacySettings::settingsPathFor(QStringLiteral("usera")));
        if (ini.open(QIODevice::ReadOnly)) {
            const QString text = QString::fromUtf8(ini.readAll());
            QVERIFY2(!text.contains(QStringLiteral("group_analytics=true"))
                         && !text.contains(QStringLiteral("group_analytics=1")),
                     qPrintable(text));
        }
    }

    // 方案 §4.5/§8.3：L1-out 开关（以及个性化总开关）关闭 → 客户端不许出端。
    // 直接用 PrivacySettings + L1OutClient::allowed() 断言，避免跨类依赖。
    void l1OutDisabledMakesClientDisallowed()
    {
        PrivacySettings privacy;
        privacy.setActiveUserId(QStringLiteral("usera"));
        QVERIFY(L1OutClient::allowed(true, privacy.l1OutEnabled(),
                                     privacy.personalizationEnabled()));
        privacy.setL1OutEnabled(false);
        QVERIFY(!L1OutClient::allowed(true, privacy.l1OutEnabled(),
                                      privacy.personalizationEnabled()));
        // 重新打开 L1-out，但个性化关闭：仍然不许出端。
        privacy.setL1OutEnabled(true);
        privacy.setPersonalizationEnabled(false);
        QVERIFY(!L1OutClient::allowed(true, privacy.l1OutEnabled(),
                                      privacy.personalizationEnabled()));
    }
};

QTEST_MAIN(PrivacySettingsTest)
#include "privacy_settings_test.moc"
