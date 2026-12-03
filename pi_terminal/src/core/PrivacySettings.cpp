#include "core/PrivacySettings.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>

namespace {
constexpr auto kPersonalizationKey = "privacy/personalization";
constexpr auto kGroupAnalyticsKey = "privacy/group_analytics";
constexpr auto kL1OutKey = "privacy/l1_out";

// userId 会拼进路径：与 SystemTools 用同一套白名单，挡住路径穿越。
// 这里不能直接复用 SystemTools 的实现（本类不依赖 UI 层），所以复制一份最小规则。
bool validUserIdSegment(const QString &userId)
{
    if (userId.isEmpty() || userId.size() > 64) return false;
    for (const QChar c : userId) {
        if (!(c.isLetterOrNumber() && c.unicode() < 128) && c != QLatin1Char('-')
            && c != QLatin1Char('_'))
            return false;
    }
    return true;
}
}  // namespace

PrivacySettings::PrivacySettings(QObject *parent) : QObject(parent)
{
    // 构造时还没有 activeUserId：只取默认值，不读设备级文件。
    reloadFromStorage();
}

QString PrivacySettings::settingsPathFor(const QString &userId)
{
    if (!validUserIdSegment(userId)) return {};
    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
        + QStringLiteral("/users/") + userId + QStringLiteral("/privacy.ini");
}

QString PrivacySettings::settingsPath() const
{
    return settingsPathFor(activeUserId_);
}

void PrivacySettings::reloadFromStorage()
{
    personalization_ = read(QString::fromLatin1(kPersonalizationKey), true);
    groupAnalytics_ = read(QString::fromLatin1(kGroupAnalyticsKey), false);
    l1Out_ = read(QString::fromLatin1(kL1OutKey), true);
}

void PrivacySettings::setActiveUserId(const QString &userId)
{
    const QString normalized = validUserIdSegment(userId) ? userId : QString();
    if (normalized == activeUserId_) return;
    activeUserId_ = normalized;
    // 换人必须重读：否则切到 B 之后 QML 仍显示 A 的开关状态，B 一进设置页
    // 就可能把自己的出端开关改成 A 的选择。
    reloadFromStorage();
    emit changed();
}

bool PrivacySettings::read(const QString &key, bool fallback) const
{
    const QString path = settingsPath();
    if (path.isEmpty()) {
        // 未登录：不读设备级 QSettings（那是上一版实现的进程级共享开关）。
        return fallback;
    }
    if (!QFileInfo::exists(path)) {
        // 一次性继承：旧版本把三个开关写在设备级 QSettings 里。直接回默认值等于
        // 把用户关掉过的 L1-out 重新打开（隐私回归），所以第一次读到旧值时沿用，
        // 之后由 write() 落到每用户文件。
        const bool hasAppIdentity = !QCoreApplication::organizationName().isEmpty()
            || !QCoreApplication::applicationName().isEmpty();
        if (hasAppIdentity) {
            QSettings legacy;
            if (legacy.contains(key)) return legacy.value(key, fallback).toBool();
        }
        return fallback;
    }
    QSettings settings(path, QSettings::IniFormat);
    return settings.value(key, fallback).toBool();
}

bool PrivacySettings::write(const QString &key, bool value)
{
    const QString path = settingsPath();
    if (path.isEmpty()) {
        // 未登录写失败：隐私开关不能落设备级文件，否则会影响下一个人。
        qWarning("privacy settings: no active user, '%s' not persisted", qPrintable(key));
        return false;
    }
    const QString dir = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(dir)) {
        qWarning("privacy settings: cannot create %s", qPrintable(dir));
        return false;
    }
    // 先以 0600 建占位文件再交给 QSettings：否则 ini 会按 umask 先以 0644 落盘，
    // 再被下面的 chmod 收窄 —— 中间存在"同机其他用户可读"的窗口。
    if (!QFileInfo::exists(path)) {
        QFile placeholder(path);
        if (!placeholder.open(QIODevice::WriteOnly)) {
            qWarning("privacy settings: cannot create %s", qPrintable(path));
            return false;
        }
        QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
        placeholder.close();
    }
    QSettings settings(path, QSettings::IniFormat);
    settings.setValue(key, value);
    settings.sync();
    // 隐私选择属个人信息：只允许本人可读写。
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    if (settings.status() != QSettings::NoError) {
        qWarning("privacy settings: write failed for %s", qPrintable(path));
        return false;
    }
    return true;
}

bool PrivacySettings::personalizationEnabled() const
{
    return personalization_;
}

bool PrivacySettings::groupAnalyticsEnabled() const
{
    return groupAnalytics_;
}

bool PrivacySettings::l1OutEnabled() const
{
    return l1Out_;
}

void PrivacySettings::setPersonalizationEnabled(bool enabled)
{
    if (personalization_ == enabled) return;
    personalization_ = enabled;
    write(QString::fromLatin1(kPersonalizationKey), enabled);
    emit changed();
}

void PrivacySettings::setGroupAnalyticsEnabled(bool enabled)
{
    if (groupAnalytics_ == enabled) return;
    groupAnalytics_ = enabled;
    write(QString::fromLatin1(kGroupAnalyticsKey), enabled);
    emit changed();
}

void PrivacySettings::setL1OutEnabled(bool enabled)
{
    if (l1Out_ == enabled) return;
    l1Out_ = enabled;
    write(QString::fromLatin1(kL1OutKey), enabled);
    emit changed();
}

void PrivacySettings::resetToDefaults()
{
    setPersonalizationEnabled(true);
    setGroupAnalyticsEnabled(false);
    setL1OutEnabled(true);
}

void PrivacySettings::setGroupAnalyticsEnabledForSession(bool enabled)
{
    if (groupAnalytics_ == enabled) return;
    groupAnalytics_ = enabled;
    emit changed();
}

bool PrivacySettings::enableDemoGroupAnalytics(const QString &operatorId)
{
    // 只允许显式调用；默认值不动，审计由上层写（包含时间、操作者、构建号）。
    if (operatorId.trimmed().isEmpty()) return false;
    // v16：演示模式不能把群体分析永久写进配置，否则退出演示后真实用户仍在出端。
    setGroupAnalyticsEnabledForSession(true);
    // 第二参数只放操作者；时间由审计表自己记，避免 detail 拼串后无法解析。
    emit auditRequested(QStringLiteral("privacy.group_analytics.enable"), operatorId.trimmed());
    return true;
}
