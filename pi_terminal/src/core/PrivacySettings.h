#pragma once

#include <QObject>
#include <QString>

// 方案 §8.3 的默认口径：
//   - 个性化分析（user-side）默认开、可关；关闭后只本地建议，不出端；
//   - 群体分析（server-side / L2）默认关，只有演示环境显式开启并写审计；
//   - L1-out 脱敏趋势默认开、可关。
// 设置落**每用户**文件 <AppConfig>/users/<userId>/privacy.ini（0600），
// 不落用户库，避免影响 L0 保留期；未登录（没有 activeUserId）时只读默认值、
// 写失败 —— 否则「A 用户关掉 L1-out」会变成设备级全局开关，或反之把别的用户
// 的选择继承过来。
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

    // 登录/切换用户后由宿主调用。传空串表示已登出：回到默认值且不再落盘。
    // 切换用户时**必须**重读，否则下一个用户看到的是上一个用户的隐私选择。
    Q_INVOKABLE void setActiveUserId(const QString &userId);
    QString activeUserId() const { return activeUserId_; }

    // 当前用户的隐私设置文件；未登录返回空。
    QString settingsPath() const;
    // 指定用户的隐私设置文件（测试/运维清理用）。userId 非法返回空。
    static QString settingsPathFor(const QString &userId);

    Q_INVOKABLE void resetToDefaults();

    // 方案 §8.5：演示环境由初始化脚本显式开启群体分析并写审计；
    // 这里只提供可审计的显式入口，不改变默认值。
    Q_INVOKABLE bool enableDemoGroupAnalytics(const QString &operatorId);
    // 仅本次进程生效、不落盘：演示模式用这个，退出演示后回到默认关（方案 §8.5）。
    void setGroupAnalyticsEnabledForSession(bool enabled);

signals:
    void changed();
    void auditRequested(const QString &action, const QString &result);

private:
    bool read(const QString &key, bool fallback) const;
    // 失败（未登录/目录不可写）返回 false：隐私开关写不进去时必须让调用方知道。
    bool write(const QString &key, bool value);
    void reloadFromStorage();

    bool personalization_ = true;
    bool groupAnalytics_ = false;
    bool l1Out_ = true;
    QString activeUserId_;
};
