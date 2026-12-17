#include "BlueZAgent.h"

#include <QDBusConnection>

BlueZAgent::BlueZAgent(QObject *parent)
    : QObject(parent)
{
}

BlueZAgent::~BlueZAgent()
{
    abortPendingRequest();
}

bool BlueZAgent::hasPendingRequest() const
{
    return pendingKind_ != PendingKind::None
           && pendingMessage_.type() != QDBusMessage::InvalidMessage;
}

bool BlueZAgent::beginDelayedRequest(PendingKind kind)
{
    if (!calledFromDBus()) return false;
    if (hasPendingRequest()) {
        // BlueZ 一般会串行调用；真遇到并发请求时立即报忙，不能让后一个请求被
        // 当成“空成功”回给 BlueZ（RequestConfirmation 空成功等于自动同意）。
        setDelayedReply(true);
        connection().send(message().createErrorReply(
            QStringLiteral("org.bluez.Error.InProgress"), QStringLiteral("Busy")));
        return false;
    }
    setDelayedReply(true);
    pendingKind_ = kind;
    pendingMessage_ = message();
    delete pendingConnection_;
    pendingConnection_ = new QDBusConnection(connection());
    return true;
}

void BlueZAgent::replyWithError(const QString &errorName, const QString &errorMessage)
{
    if (pendingMessage_.type() == QDBusMessage::InvalidMessage || !pendingConnection_) {
        abortPendingRequest();
        return;
    }
    const QDBusMessage message = pendingMessage_;
    QDBusConnection *connection = pendingConnection_;
    pendingMessage_ = QDBusMessage();
    pendingConnection_ = nullptr;
    pendingKind_ = PendingKind::None;
    connection->send(message.createErrorReply(errorName, errorMessage));
    delete connection;
}

void BlueZAgent::acceptPendingRequest(const QString &code)
{
    if (!hasPendingRequest() || !pendingConnection_) {
        abortPendingRequest();
        return;
    }
    const PendingKind kind = pendingKind_;
    const QDBusMessage message = pendingMessage_;
    QDBusConnection *connection = pendingConnection_;
    pendingMessage_ = QDBusMessage();
    pendingConnection_ = nullptr;
    pendingKind_ = PendingKind::None;

    if (kind == PendingKind::PinCode) {
        QDBusMessage reply = message.createReply();
        reply << code;
        connection->send(reply);
    } else if (kind == PendingKind::Passkey) {
        bool ok = false;
        const uint passkey = code.toUInt(&ok);
        if (!ok) {
            connection->send(message.createErrorReply(
                QStringLiteral("org.bluez.Error.Rejected"), QStringLiteral("Rejected")));
        } else {
            QDBusMessage reply = message.createReply();
            reply << passkey;
            connection->send(reply);
        }
    } else {
        connection->send(message.createReply());
    }
    delete connection;
}

void BlueZAgent::rejectPendingRequest()
{
    replyWithError(QStringLiteral("org.bluez.Error.Rejected"), QStringLiteral("Rejected"));
}

void BlueZAgent::abortPendingRequest()
{
    pendingKind_ = PendingKind::None;
    pendingMessage_ = QDBusMessage();
    delete pendingConnection_;
    pendingConnection_ = nullptr;
}

void BlueZAgent::Release()
{
    rejectPendingRequest();
    emit released();
}

QString BlueZAgent::RequestPinCode(const QDBusObjectPath &device)
{
    if (!beginDelayedRequest(PendingKind::PinCode))
        return {};
    emit pinCodeRequested(device.path());
    return {};
}

void BlueZAgent::DisplayPinCode(const QDBusObjectPath &device, const QString &pincode)
{
    emit pinCodeDisplayed(device.path(), pincode);
}

uint BlueZAgent::RequestPasskey(const QDBusObjectPath &device)
{
    if (!beginDelayedRequest(PendingKind::Passkey))
        return 0;
    emit passkeyRequested(device.path());
    return 0;
}

void BlueZAgent::DisplayPasskey(const QDBusObjectPath &device, uint passkey, ushort entered)
{
    emit passkeyDisplayed(device.path(), passkey, entered);
}

void BlueZAgent::RequestConfirmation(const QDBusObjectPath &device, uint passkey)
{
    if (!beginDelayedRequest(PendingKind::Confirmation))
        return;
    emit confirmationRequested(device.path(), passkey);
}

void BlueZAgent::RequestAuthorization(const QDBusObjectPath &device)
{
    if (!beginDelayedRequest(PendingKind::Authorization))
        return;
    emit authorizationRequested(device.path());
}

void BlueZAgent::AuthorizeService(const QDBusObjectPath &device, const QString &uuid)
{
    if (!beginDelayedRequest(PendingKind::ServiceAuthorization))
        return;
    emit serviceAuthorizationRequested(device.path(), uuid);
}

void BlueZAgent::Cancel()
{
    // BlueZ 取消当前请求时不应再回包；只清挂起状态，避免把错误回给已取消的调用。
    abortPendingRequest();
    emit cancelled();
}
