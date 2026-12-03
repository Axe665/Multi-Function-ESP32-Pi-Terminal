#include "core/DemoMode.h"

#include "security/AuditLog.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>

namespace {
constexpr auto kSchema = "orpi.demo.consent.v1";
// 方案 §8.5：演示环境固定 5 个演示用户（早期实现按 §0.1-v2.1-9 的 8–10 个
// 模拟用户写成 10，与 §8.5「初始化脚本为 5 个演示用户写入同意记录」不一致）。
constexpr int kDemoUsers = 5;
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

bool DemoMode::writeAuditConsent(int userCount)
{
    if (!auditLog_) return false;
    // 方案 §8.3：授权变更/同意必须留审计。只记动作与结果，不记任何用户内容；
    // target 用固定串表达"演示环境同意记录"，条数写进 result 之外的日志，
    // 避免把可枚举信息塞进审计字段（AuditLog 的白名单也会拒）。
    return auditLog_->record(QStringLiteral("demo-init"), QStringLiteral("data.consent"),
                             QStringLiteral("demo-analytics-consent"),
                             userCount > 0 ? QStringLiteral("ok") : QStringLiteral("failed"));
}

bool DemoMode::ensureConsentRecords(QString *error)
{
    if (error) error->clear();
    const QString build = QCoreApplication::applicationVersion().isEmpty()
        ? QStringLiteral("dev")
        : QCoreApplication::applicationVersion();
    const QJsonObject existing = consentRecord();
    // §8.5 是 5 个演示用户。旧构建按 §0.1-v2.1-9 的 8–10 人写过 10 条，
    // 那种文件必须重写成 5 条，不能用 >= 判成"已满足"而把旧口径留在盘上。
    if (existing.value(QStringLiteral("schema")).toString() == QLatin1String(kSchema)
        && existing.value(QStringLiteral("build")).toString() == build
        && existing.value(QStringLiteral("users")).toArray().size() == kDemoUsers) {
        consentUsers_ = existing.value(QStringLiteral("users")).toArray().size();
        // 同意记录已存在（同构建号）：审计仍要补一次，否则"重装后文件还在、
        // 审计表里却没有"的情况会被当成没写过同意。
        if (!writeAuditConsent(consentUsers_)) {
            qInfo("demo mode: consent audit unavailable, file-only fallback (%s)",
                  qPrintable(consentPath()));
        }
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
    // 方案 §8.5 / §8.3：同意记录是个人信息处理凭证，只允许本人（宿主进程）
    // 读写。QSaveFile 的提交是 rename，权限跟着临时文件走，所以提交前先设一次，
    // 提交后再补一次，避免"0644 窗口期"和跨文件系统 rename 丢权限。
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (error) *error = QStringLiteral("cannot commit demo consent");
        return false;
    }
    QFile::setPermissions(consentPath(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    consentUsers_ = users.size();
    if (!writeAuditConsent(consentUsers_)) {
        // 拿不到用户库（未登录/库未打开/测试环境）：退回文件 + 运行日志。
        // consent.json 里已有时间戳、操作者、构建号，属于降级但仍可追溯；
        // 上层登录后应调用 setAuditLog() 并重跑 ensureConsentRecords() 补齐审计。
        qInfo("demo mode: consent audit unavailable, file-only fallback (%s)",
              qPrintable(consentPath()));
    }
    emit activeChanged();
    return true;
}
