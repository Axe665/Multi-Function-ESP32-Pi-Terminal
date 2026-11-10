#include "core/DemoMode.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>

namespace {
constexpr auto kSchema = "orpi.demo.consent.v1";
constexpr int kDemoUsers = 10;  // 方案 §0.1-v2.1-9：每台 8–10 个模拟用户
}  // namespace

DemoMode::DemoMode(QObject *parent) : QObject(parent) {}

QString DemoMode::consentPath()
{
    const QString root = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    return root + QStringLiteral("/demo/consent.json");
}

void DemoMode::setActive(bool active)
{
    if (active_ == active) return;
    active_ = active;
    if (active_) {
        QString error;
        if (!ensureConsentRecords(&error))
            qWarning("demo mode: consent records unavailable: %s", qPrintable(error));
    }
    emit activeChanged();
}

QJsonObject DemoMode::consentRecord() const
{
    QFile file(consentPath());
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

bool DemoMode::ensureConsentRecords(QString *error)
{
    if (error) error->clear();
    const QString build = QCoreApplication::applicationVersion().isEmpty()
        ? QStringLiteral("dev")
        : QCoreApplication::applicationVersion();
    const QJsonObject existing = consentRecord();
    if (existing.value(QStringLiteral("schema")).toString() == QLatin1String(kSchema)
        && existing.value(QStringLiteral("build")).toString() == build
        && existing.value(QStringLiteral("users")).toArray().size() >= kDemoUsers) {
        consentUsers_ = existing.value(QStringLiteral("users")).toArray().size();
        emit activeChanged();
        return true;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QJsonArray users;
    for (int i = 1; i <= kDemoUsers; ++i) {
        users.append(QJsonObject{
            {QStringLiteral("user_id"), QStringLiteral("demo-%1").arg(i, 2, 10, QLatin1Char('0'))},
            {QStringLiteral("consent"), QStringLiteral("analytics")},
            {QStringLiteral("at"), static_cast<double>(now)},
            {QStringLiteral("operator"), QStringLiteral("demo-init")},
            {QStringLiteral("build"), build},
        });
    }
    const QJsonObject root{
        {QStringLiteral("schema"), QLatin1String(kSchema)},
        {QStringLiteral("generated_at"), static_cast<double>(now)},
        {QStringLiteral("operator"), QStringLiteral("demo-init")},
        {QStringLiteral("build"), build},
        {QStringLiteral("users"), users},
    };
    QDir().mkpath(QFileInfo(consentPath()).absolutePath());
    QSaveFile file(consentPath());
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = QStringLiteral("cannot write demo consent");
        return false;
    }
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (error) *error = QStringLiteral("cannot commit demo consent");
        return false;
    }
    consentUsers_ = users.size();
    emit activeChanged();
    return true;
}
