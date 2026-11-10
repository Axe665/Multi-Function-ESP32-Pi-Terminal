#include "core/PrivacySettings.h"

#include <QDateTime>
#include <QSettings>

namespace {
constexpr auto kPersonalizationKey = "privacy/personalization";
constexpr auto kGroupAnalyticsKey = "privacy/group_analytics";
constexpr auto kL1OutKey = "privacy/l1_out";
}  // namespace

PrivacySettings::PrivacySettings(QObject *parent) : QObject(parent)
{
    personalization_ = read(QString::fromLatin1(kPersonalizationKey), true);
    groupAnalytics_ = read(QString::fromLatin1(kGroupAnalyticsKey), false);
    l1Out_ = read(QString::fromLatin1(kL1OutKey), true);
}

bool PrivacySettings::read(const QString &key, bool fallback)
{
    QSettings settings;
    return settings.value(key, fallback).toBool();
}

void PrivacySettings::write(const QString &key, bool value)
{
    QSettings settings;
    settings.setValue(key, value);
    settings.sync();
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

bool PrivacySettings::enableDemoGroupAnalytics(const QString &operatorId)
{
    // 只允许显式调用；默认值不动，审计由上层写（包含时间、操作者、构建号）。
    if (operatorId.trimmed().isEmpty()) return false;
    setGroupAnalyticsEnabled(true);
    emit auditRequested(QStringLiteral("privacy.group_analytics.enable"),
                        QStringLiteral("operator=%1 at=%2")
                            .arg(operatorId)
                            .arg(QDateTime::currentDateTimeUtc().toString(Qt::ISODate)));
    return true;
}
