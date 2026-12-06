#include "hypervisor/DeviceAdvertiser.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QSysInfo>

namespace hypervisor {

namespace {

// avahi-publish-service 的服务名不能带逗号/反斜杠；device_id 里通常没有，
// 这里做最小净化，避免把边端双方都弄坏。
QString sanitize(const QString &value)
{
    QString out = value;
    out.replace(QLatin1Char(','), QLatin1Char('-'));
    out.replace(QLatin1Char('\\'), QLatin1Char('-'));
    return out.trimmed();
}

}  // namespace

DeviceAdvertiser::DeviceAdvertiser(QObject *parent) : QObject(parent) {}

DeviceAdvertiser::~DeviceAdvertiser()
{
    stop();
}

QString DeviceAdvertiser::detectModel()
{
    // 树莓派/Armbian 的 device tree 里有板型；x86 开发机没有这个文件。
    QFile file(QStringLiteral("/sys/firmware/devicetree/base/model"));
    if (file.open(QIODevice::ReadOnly)) {
        const QString model = QString::fromUtf8(file.readAll()).remove(QChar('\0')).trimmed();
        if (!model.isEmpty()) return model;
    }
    const QString pretty = QSysInfo::prettyProductName().trimmed();
    if (!pretty.isEmpty()) return pretty;
    return QStringLiteral("terminal");
}

QStringList DeviceAdvertiser::arguments(const Config &config)
{
    // avahi-publish-service <name> <type> <port> [TXT...]
    // 方案 §5.9：TXT 只放 v/id/model/fw/port，不放用户、数据与健康指标。
    const QString port = QString::number(config.port == 0 ? 8883 : config.port);
    return {
        QStringLiteral("--no-fail"),
        sanitize(config.deviceId.isEmpty() ? QStringLiteral("orpi-terminal") : config.deviceId),
        serviceType(),
        port,
        QStringLiteral("v=1"),
        QStringLiteral("id=%1").arg(sanitize(config.deviceId)),
        QStringLiteral("model=%1").arg(sanitize(config.model)),
        QStringLiteral("fw=%1").arg(sanitize(config.firmware)),
        QStringLiteral("port=%1").arg(port),
    };
}

QStringList DeviceAdvertiser::start(const Config &config)
{
    stop();
    config_ = config;
    lastError_.clear();
    if (!config.enabled) {
        lastError_ = QStringLiteral("disabled");
        return {};
    }
    const QString binary = QStandardPaths::findExecutable(QStringLiteral("avahi-publish-service"));
    if (binary.isEmpty()) {
        lastError_ = QStringLiteral("avahi-publish-service not installed (avahi-utils)");
        return {};
    }
    process_ = new QProcess(this);
    process_->setProgram(binary);
    process_->setArguments(arguments(config));
    process_->setProcessChannelMode(QProcess::MergedChannels);
    QObject::connect(process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) {
        lastError_ = process_ ? process_->errorString() : QStringLiteral("publish failed");
    });
    QObject::connect(process_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
                     [this](int code, QProcess::ExitStatus) {
        if (!process_) return;
        const QString output = QString::fromLocal8Bit(process_->readAll()).trimmed();
        lastError_ = code == 0
            ? QString()
            : QStringLiteral("avahi-publish-service exit %1: %2").arg(code).arg(output);
        process_->deleteLater();
        process_ = nullptr;
    });
    process_->start();
    if (!process_->waitForStarted(3000)) {
        lastError_ = QStringLiteral("avahi-publish-service failed to start: %1")
                         .arg(process_->errorString());
        process_->deleteLater();
        process_ = nullptr;
        return {};
    }
    return arguments(config);
}

void DeviceAdvertiser::stop()
{
    if (!process_) return;
    process_->disconnect(this);
    process_->terminate();
    if (!process_->waitForFinished(1500)) {
        process_->kill();
        process_->waitForFinished(1000);
    }
    process_->deleteLater();
    process_ = nullptr;
}

}  // namespace hypervisor
