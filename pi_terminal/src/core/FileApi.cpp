#include "core/FileApi.h"

#include "core/FileApiBroker.h"
#include "core/NetworkGate.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>

FileApi::FileApi(FileApiBroker *broker, NetworkGate *gate, QString instance,
                 QString packageId, bool attachments, QObject *parent)
    : QObject(parent), broker_(broker), gate_(gate), instance_(std::move(instance)),
      packageId_(std::move(packageId)), attachments_(attachments)
{
    if (broker_) {
        appRoot_ = broker_->appDataRoot(packageId_);
        const QString restored = broker_->restoreWrite(packageId_);
        if (!restored.isEmpty()) writeToken_ = restored;
    }
}

bool FileApi::allowed() const
{
    return gate_ && gate_->moduleFileAllowed(instance_);
}

void FileApi::setAttachments(bool attachments)
{
    if (attachments_ == attachments) return;
    attachments_ = attachments;
    emit attachmentsChanged();
}

QVariantMap FileApi::denied(const QString &why) const
{
    return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), why}};
}

QVariantMap FileApi::request(const QString &op, const QVariantMap &args)
{
    if (!allowed()) return denied(QStringLiteral("file access denied"));
    if (!broker_) return denied(QStringLiteral("file service unavailable"));
    if (appRoot_.isEmpty()) return denied(QStringLiteral("app data root unavailable"));

    QJsonObject body = QJsonObject::fromVariantMap(args);
    // 模块不能指定自己的读根：readRoot 只能来自宿主授权的 writeGrant 或 appRoot。
    // 这里主动丢掉，避免调用方把 selectedRoot 塞进 args。
    body.remove(QStringLiteral("selectedRoot"));
    body.insert(QStringLiteral("appRoot"), appRoot_);
    body.insert(QStringLiteral("appId"), packageId_);
    const QString path = args.value(QStringLiteral("path")).toString();
    // 方案 §4.4：附件目录只在 data_schema.attachments=true 时放开。
    // 必须先把路径规范化再比对：原实现按原始字符串判断前缀，模块传
    // "appRoot/x/../attachments/foo" 时不匹配前缀、绕过声明检查，而 daemon
    // canonical 后路径仍落在 appRoot 内，照样能读。QDir::cleanPath 不要求
    // 路径已存在，write 场景同样适用。
    const QString normalizedPath = QDir::cleanPath(path);
    const QString normalizedRoot = QDir::cleanPath(appRoot_);
    if (args.contains(QStringLiteral("path")))
        body.insert(QStringLiteral("path"), normalizedPath);
    if (!attachments_) {
        const QString attachmentsRoot =
            QDir::cleanPath(normalizedRoot + QStringLiteral("/attachments"));
        if (normalizedPath == attachmentsRoot
            || normalizedPath.startsWith(attachmentsRoot + QLatin1Char('/')))
            return denied(QStringLiteral("attachments not declared"));
    }
    const bool insideApp = normalizedPath == normalizedRoot
        || normalizedPath.startsWith(normalizedRoot + QLatin1Char('/'));
    const bool useGrant = !writeToken_.isEmpty() && !insideApp;
    if (useGrant) body.insert(QStringLiteral("writeToken"), writeToken_);
    const bool write = op == QLatin1String("write") || op == QLatin1String("mkdir")
        || op == QLatin1String("rename") || op == QLatin1String("remove");
    if (write && !useGrant) body.insert(QStringLiteral("writeRoot"), appRoot_);
    return broker_->requestSync(op, body).toVariantMap();
}

void FileApi::requestWriteAccess()
{
    if (!allowed()) return;
    emit writeAccessRequested(instance_, packageId_);
}

void FileApi::setWriteGrant(const QString &root, const QString &token)
{
    writeRoot_ = root;
    writeToken_ = token;
    emit writeGrantChanged();
}

void FileApi::clearWriteGrant()
{
    writeRoot_.clear();
    writeToken_.clear();
    emit writeGrantChanged();
}

qint64 FileApi::writeGrantExpiresAt() const
{
    return broker_ && !writeToken_.isEmpty() ? broker_->grantExpiresAt(writeToken_) : 0;
}
