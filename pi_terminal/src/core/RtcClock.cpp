#include "core/RtcClock.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QStringList>

namespace {

// Bookworm 上 /sys/class/rtc/rtc0/since_epoch 是标准只读入口；
// 少数板子只有 rtc1（外部 RTC 挂在 I2C 上）。都没有时返回首选路径以便报错可读。
QString defaultPath()
{
    static const QStringList candidates{
        QStringLiteral("/sys/class/rtc/rtc0/since_epoch"),
        QStringLiteral("/sys/class/rtc/rtc1/since_epoch"),
    };
    for (const QString &path : candidates) {
        if (QFileInfo::exists(path)) return path;
    }
    return candidates.first();
}

}  // namespace

RtcClock::RtcClock(QObject *parent) : QObject(parent) {}

QString RtcClock::resolvePath()
{
    const QString overridden = qEnvironmentVariable("ORPI_RTC_PATH").trimmed();
    return overridden.isEmpty() ? defaultPath() : overridden;
}

RtcClock::Reading RtcClock::readAt(qint64 systemNowMs)
{
    Reading reading;
    reading.path = resolvePath();
    QFile file(reading.path);
    if (!file.open(QIODevice::ReadOnly)) {
        reading.error = QStringLiteral("rtc unreadable: %1").arg(file.errorString());
        return reading;
    }
    bool ok = false;
    const qint64 seconds = file.readAll().trimmed().toLongLong(&ok);
    // since_epoch 在未初始化的 RTC 上可能是 0；当作不可用，避免给出 1970 年。
    if (!ok || seconds <= 0) {
        reading.error = QStringLiteral("rtc value invalid");
        return reading;
    }
    reading.available = true;
    reading.epochMs = seconds * 1000;
    reading.skewMs = reading.epochMs - systemNowMs;
    return reading;
}

QVariantMap RtcClock::read() const
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const Reading reading = readAt(now);
    return QVariantMap{
        {QStringLiteral("available"), reading.available},
        {QStringLiteral("epochMs"), static_cast<double>(reading.epochMs)},
        {QStringLiteral("skewMs"), static_cast<double>(reading.skewMs)},
        {QStringLiteral("path"), reading.path},
        {QStringLiteral("error"), reading.error},
    };
}
