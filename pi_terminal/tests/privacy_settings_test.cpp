#include <QtTest>

#include <QSettings>
#include <QStandardPaths>

#include "core/PrivacySettings.h"

class PrivacySettingsTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QSettings settings;
        settings.clear();
    }

    // 方案 §8.3：个性化默认开、群体默认关、L1-out 默认开。
    void defaultsFollowPolicy()
    {
        QSettings().clear();
        PrivacySettings settings;
        QVERIFY(settings.personalizationEnabled());
        QVERIFY(!settings.groupAnalyticsEnabled());
        QVERIFY(settings.l1OutEnabled());
    }

    void changesPersistAcrossInstances()
    {
        QSettings().clear();
        {
            PrivacySettings settings;
            settings.setPersonalizationEnabled(false);
            settings.setGroupAnalyticsEnabled(true);
            settings.setL1OutEnabled(false);
        }
        PrivacySettings reloaded;
        QVERIFY(!reloaded.personalizationEnabled());
        QVERIFY(reloaded.groupAnalyticsEnabled());
        QVERIFY(!reloaded.l1OutEnabled());
        reloaded.resetToDefaults();
        QVERIFY(reloaded.personalizationEnabled());
        QVERIFY(!reloaded.groupAnalyticsEnabled());
        QVERIFY(reloaded.l1OutEnabled());
    }

    void demoGroupAnalyticsRequiresOperator()
    {
        QSettings().clear();
        PrivacySettings settings;
        QVERIFY(!settings.enableDemoGroupAnalytics(QStringLiteral("  ")));
        QVERIFY(!settings.groupAnalyticsEnabled());
        QSignalSpy spy(&settings, &PrivacySettings::auditRequested);
        QVERIFY(settings.enableDemoGroupAnalytics(QStringLiteral("demo-operator")));
        QVERIFY(settings.groupAnalyticsEnabled());
        QCOMPARE(spy.count(), 1);
        QVERIFY(spy.first().at(1).toString().contains(QStringLiteral("demo-operator")));
    }
};

QTEST_MAIN(PrivacySettingsTest)
#include "privacy_settings_test.moc"
