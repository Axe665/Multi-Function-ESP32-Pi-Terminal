#pragma once

// 应用内 BlueZ 配对助手（org.bluez.Agent1）。
//
// 注册在独立 QDBusConnection 上；键盘/显示/确认类请求通过 QDBusContext 延迟应答，
// 由 BluetoothManager 把配对码/确认状态暴露给 QML，用户操作后再回包。
//
// 所需 D-Bus 权限：普通用户通常只能调用 Adapter1/Device1，AgentManager1 往往只对
// root / bluetooth 组开放。注册失败（AccessDenied）时上层降级为“配对助手不可用”；
// 所需 policy 与特权助手方案见 docs/design/bluetooth-settings.md。

#include <QDBusContext>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QObject>
#include <QString>

class BlueZAgent : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.bluez.Agent1")

public:
    explicit BlueZAgent(QObject *parent = nullptr);
    ~BlueZAgent() override;

    bool hasPendingRequest() const;
    // 对当前挂起的请求回复成功。code 仅用于 RequestPinCode / RequestPasskey。
    void acceptPendingRequest(const QString &code = QString());
    // 对当前挂起的请求回复 org.bluez.Error.Rejected。
    void rejectPendingRequest();
    // 不回复，只丢弃挂起请求（BlueZ 已经 Cancel/Release 时用）。
    void abortPendingRequest();

public slots:
    void Release();
    QString RequestPinCode(const QDBusObjectPath &device);
    void DisplayPinCode(const QDBusObjectPath &device, const QString &pincode);
    uint RequestPasskey(const QDBusObjectPath &device);
    void DisplayPasskey(const QDBusObjectPath &device, uint passkey, ushort entered);
    void RequestConfirmation(const QDBusObjectPath &device, uint passkey);
    void RequestAuthorization(const QDBusObjectPath &device);
    void AuthorizeService(const QDBusObjectPath &device, const QString &uuid);
    void Cancel();

signals:
    void pinCodeRequested(const QString &devicePath);
    void passkeyRequested(const QString &devicePath);
    void pinCodeDisplayed(const QString &devicePath, const QString &pincode);
    void passkeyDisplayed(const QString &devicePath, quint32 passkey, quint16 entered);
    void confirmationRequested(const QString &devicePath, quint32 passkey);
    void authorizationRequested(const QString &devicePath);
    void serviceAuthorizationRequested(const QString &devicePath, const QString &uuid);
    void cancelled();
    void released();

private:
    enum class PendingKind { None, PinCode, Passkey, Confirmation, Authorization, ServiceAuthorization };

    bool beginDelayedRequest(PendingKind kind);
    void replyWithError(const QString &errorName, const QString &errorMessage);

    PendingKind pendingKind_ = PendingKind::None;
    QDBusMessage pendingMessage_;
    QDBusConnection *pendingConnection_ = nullptr;
};
