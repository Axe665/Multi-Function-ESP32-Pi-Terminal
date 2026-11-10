#pragma once

#include <QObject>
#include <QString>

// 方案 §8.3 的默认口径：
//   - 个性化分析（user-side）默认开、可关；关闭后只本地建议，不出端；
//   - 群体分析（server-side / L2）默认关，只有演示环境显式开启并写审计；
//   - L1-out 脱敏趋势默认开、可关。
// 设置落 QSettings（每用户 profile），不落用户库，避免影响 L0 保留期。
class PrivacySettings : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool personalizationEnabled READ personalizationEnabled
                   WRITE setPersonalizationEnabled NOTIFY changed)
    Q_PROPERTY(bool groupAnalyticsEnabled READ groupAnalyticsEnabled
                   WRITE setGroupAnalyticsEnabled NOTIFY changed)
    Q_PROPERTY(bool l1OutEnabled READ l1OutEnabled WRITE setL1OutEnabled NOTIFY changed)

public:
    explicit PrivacySettings(QObject *parent = nullptr);

    bool personalizationEnabled() const;
    bool groupAnalyticsEnabled() const;
    bool l1OutEnabled() const;

    void setPersonalizationEnabled(bool enabled);
    void setGroupAnalyticsEnabled(bool enabled);
    void setL1OutEnabled(bool enabled);

    Q_INVOKABLE void resetToDefaults();

    // 方案 §8.5：演示环境由初始化脚本显式开启群体分析并写审计；
    // 这里只提供可审计的显式入口，不改变默认值。
    Q_INVOKABLE bool enableDemoGroupAnalytics(const QString &operatorId);

signals:
    void changed();
    void auditRequested(const QString &action, const QString &result);

private:
    static bool read(const QString &key, bool fallback);
    void write(const QString &key, bool value);

    bool personalization_ = true;
    bool groupAnalytics_ = false;
    bool l1Out_ = true;
};
