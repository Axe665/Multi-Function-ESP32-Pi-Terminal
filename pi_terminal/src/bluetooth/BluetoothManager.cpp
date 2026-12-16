#include "BluetoothManager.h"

#include "BlueZAgent.h"
#include "BlueZModel.h"
#include "BlueZSignalReceiver.h"
#include "BlueZWire.h"

#include <QDBusConnection>
#include <QDBusError>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusServiceWatcher>
#include <QDBusVariant>
#include <QDebug>
#include <QMetaObject>
#include <QTimer>
#include <QVariant>

#include <utility>

namespace {

using PairCallback = std::function<void(bool, const QString &)>;

constexpr int kPairTimeoutMs = 60000;
constexpr int kLookupTimeoutMs = 15000;

QString bluezService() { return QStringLiteral("org.bluez"); }
QString bluezObjectPath() { return QStringLiteral("/org/bluez"); }
QString bluezManagerInterface() { return QStringLiteral("org.bluez.AgentManager1"); }
QString connectionName() { return QStringLiteral("orpi-bluez"); }
QString agentObjectPath() { return QStringLiteral("/org/orpi/terminal/agent"); }

bool isServiceUnavailableError(const QDBusError &error)
{
    const QString name = error.name();
    return name == QLatin1String("org.freedesktop.DBus.Error.ServiceUnknown")
           || name == QLatin1String("org.freedesktop.DBus.Error.NameHasNoOwner")
           || name == QLatin1String("org.freedesktop.DBus.Error.Disconnected");
}

bool isAccessDeniedError(const QDBusError &error)
{
    const QString name = error.name();
    return name == QLatin1String("org.freedesktop.DBus.Error.AccessDenied")
           || name == QLatin1String("org.freedesktop.DBus.Error.AuthFailed")
           || name.endsWith(QLatin1String("NotAuthorized"));
}

bool pairErrorMightNeedConnect(const QDBusError &error)
{
    const QString name = error.name();
    const QString message = error.message();
    if (name.contains(QLatin1String("Authentication"))
        || name.contains(QLatin1String("Authorized"))
        || isAccessDeniedError(error))
        return false;
    // 没有可用 agent 时先 Connect 再 Pair 只会把失败拖长。
    if (message.contains(QStringLiteral("agent"), Qt::CaseInsensitive))
        return false;
    return name == QLatin1String("org.bluez.Error.NotReady")
           || name == QLatin1String("org.bluez.Error.NotAvailable")
           || name == QLatin1String("org.bluez.Error.Failed")
           || name == QLatin1String("org.bluez.Error.ConnectionAttemptFailed");
}

QString sixDigitPasskey(quint32 passkey)
{
    return QStringLiteral("%1").arg(passkey, 6, 10, QLatin1Char('0'));
}

QString normalizedOrEmpty(const QString &raw)
{
    return normalizeBluetoothAddress(raw);
}

QDBusError replyError(const QDBusMessage &reply)
{
    return QDBusError(reply);
}

} // namespace

struct BluetoothManager::Private {
    explicit Private(BluetoothManager *owner);
    ~Private();

    BluetoothManager *q = nullptr;

    QDBusConnection conn{QStringLiteral("orpi-bluez-uninitialized")};
    bool busConnected = false;
    QDBusServiceWatcher *serviceWatcher = nullptr;
    BlueZSignalReceiver *receiver = nullptr;
    BlueZAgent *agent = nullptr;
    BlueZModel model;
    QStringList moduleAddresses;

    bool bluezReady = false;
    bool refreshInFlight = false;
    bool refreshQueued = false;
    QString bluezError = QStringLiteral("正在检测蓝牙…");
    bool available = false;
    QString unavailableReason = QStringLiteral("正在检测蓝牙…");
    bool powered = false;
    bool scanning = false;

    bool agentRegistered = false;
    bool agentDefault = false;
    bool agentRegistrationInFlight = false;
    bool agentAvailable = false;
    QString agentReason;

    // 当前 Pair() 事务（或由对端发起的、需要 agent 应答的配对）。
    QString pairAddress;
    QString pairDevicePath;
    QVector<PairCallback> pairWaiters;
    bool pairUi = false;
    bool pairConnectTried = false;
    quint64 pairSeq = 0;
    QTimer *pairTimer = nullptr;

    QString pairingCode;
    QString pairingHint;
    QString pairingDevice;
    bool pairingConfirmPending = false;
    bool pairingInputPending = false;
    bool pairingInputNumeric = false;

    // ensurePaired() 在设备尚未被 BlueZ 发现时短暂等待 StartDiscovery 的结果。
    QString lookupAddress;
    QVector<PairCallback> lookupWaiters;
    QTimer *lookupTimer = nullptr;
    bool lookupStartedScan = false;
    quint64 lookupSeq = 0;

    void initialize();
    void callBlueZ(const QString &path, const QString &interfaceName, const QString &method,
                   const QVariantList &arguments,
                   const std::function<void(const QDBusMessage &)> &done);
    void refreshFromBlueZ();
    void handleBlueZGone(const QString &reason);
    void handleRefreshError(const QDBusError &error);
    void onModelChanged();

    void updateState();
    QVariantList adapterRows() const;
    QVariantList deviceRows() const;
    QVariantMap deviceRow(const BlueZDevice &device) const;
    bool isModuleAddress(const QString &normalized) const;
    void notice(const QString &message);
    void deliver(const PairCallback &callback, bool ok, const QString &message);

    void maybeRegisterAgent();
    void requestDefaultAgent();
    void setAgentState(bool registered, bool availableState, const QString &reason);

    void ensurePairedFrom(const QString &rawAddress, const PairCallback &callback);
    void startPair(const QString &address, const BlueZDevice &device, bool ui,
                   const QVector<PairCallback> &callbacks);
    void requestPair(const QString &address, quint64 seq);
    void handlePairError(const QString &address, quint64 seq, const QDBusError &error);
    void finishPairSuccess(const QString &address);
    void failPairing(const QString &address, const QString &message, bool notify);
    void clearPairTimer();
    void clearPairingPrompts();
    void clearPairState(bool emitSignals);
    void rejectAgentPending();
    void cancelPairOperation(const QString &message, bool notify);
    void trackAgentPairing(const QString &devicePath);

    void beginLookup(const QString &address, const PairCallback &callback);
    void resolveLookup();
    void finishLookup(bool ok, const QString &message);
    void stopLookupScanIfNeeded();
    QString lookupFailureReason() const;
};

BluetoothManager::Private::Private(BluetoothManager *owner)
    : q(owner)
{
}

BluetoothManager::Private::~Private()
{
    // QObject 子对象（receiver/agent/timer）由 q 统一析构；这里不再向 BlueZ 发
    // 同步调用，避免退出阶段阻塞。BlueZ 会在连接断开后清理已注册的 agent。
}

void BluetoothManager::Private::initialize()
{
    conn = QDBusConnection::connectToBus(QDBusConnection::SystemBus, connectionName());
    busConnected = conn.isConnected();
    if (!busConnected) {
        bluezError = QStringLiteral("无法连接系统 D-Bus（BlueZ 不可用）");
        unavailableReason = bluezError;
        return;
    }

    receiver = new BlueZSignalReceiver(q);
    agent = new BlueZAgent(q);
    if (!conn.registerObject(agentObjectPath(), agent, QDBusConnection::ExportAllSlots))
        qWarning().noquote() << "bluetooth: cannot register org.bluez.Agent1 object";

    QObject::connect(receiver, &BlueZSignalReceiver::interfacesAdded, q,
                     [this](const QString &path, const QVariantMap &interfaces) {
        model.applyInterfacesAdded(path, interfaces);
        onModelChanged();
    });
    QObject::connect(receiver, &BlueZSignalReceiver::interfacesRemoved, q,
                     [this](const QString &path, const QStringList &interfaces) {
        model.applyInterfacesRemoved(path, interfaces);
        onModelChanged();
    });
    QObject::connect(receiver, &BlueZSignalReceiver::propertiesChanged, q,
                     [this](const QString &path, const QString &interfaceName,
                            const QVariantMap &changed, const QStringList &invalidated) {
        model.applyPropertiesChanged(path, interfaceName, changed, invalidated);
        onModelChanged();
    });

    QObject::connect(agent, &BlueZAgent::pinCodeRequested, q,
                     [this](const QString &devicePath) {
        trackAgentPairing(devicePath);
        pairingCode.clear();
        pairingConfirmPending = false;
        pairingInputPending = true;
        pairingInputNumeric = false;
        pairingHint = QStringLiteral("请输入另一台设备上显示的 PIN 码");
        emit q->pairingChanged();
    });
    QObject::connect(agent, &BlueZAgent::passkeyRequested, q,
                     [this](const QString &devicePath) {
        trackAgentPairing(devicePath);
        pairingCode.clear();
        pairingConfirmPending = false;
        pairingInputPending = true;
        pairingInputNumeric = true;
        pairingHint = QStringLiteral("请输入另一台设备上显示的 6 位配对码");
        emit q->pairingChanged();
    });
    QObject::connect(agent, &BlueZAgent::pinCodeDisplayed, q,
                     [this](const QString &devicePath, const QString &pincode) {
        trackAgentPairing(devicePath);
        pairingInputPending = false;
        pairingConfirmPending = false;
        pairingCode = pincode;
        pairingHint = QStringLiteral("在另一台设备上输入此配对码");
        emit q->pairingChanged();
    });
    QObject::connect(agent, &BlueZAgent::passkeyDisplayed, q,
                     [this](const QString &devicePath, quint32 passkey, quint16) {
        trackAgentPairing(devicePath);
        pairingInputPending = false;
        pairingConfirmPending = false;
        pairingCode = sixDigitPasskey(passkey);
        pairingHint = QStringLiteral("在另一台设备上输入此配对码");
        emit q->pairingChanged();
    });
    QObject::connect(agent, &BlueZAgent::confirmationRequested, q,
                     [this](const QString &devicePath, quint32 passkey) {
        // 传输层 ensurePaired() 的配对（pairUi=false）只是按 Just Works 建立链路加密，
        // 没有人在屏幕前点确认；模块地址已由宿主注入并在动作层过滤，这里对该事务
        // 自动确认。设置页发起的配对（pairUi=true）仍走人工确认。
        const QString address = bluetoothAddressFromDevicePath(devicePath);
        if (!pairUi && !pairAddress.isEmpty() && address == pairAddress) {
            emit q->pairingChanged();
            if (agent && agent->hasPendingRequest()) agent->acceptPendingRequest();
            pairingConfirmPending = false;
            pairingCode.clear();
            pairingHint = QStringLiteral("正在配对…");
            emit q->pairingChanged();
            return;
        }
        trackAgentPairing(devicePath);
        pairingInputPending = false;
        pairingConfirmPending = true;
        pairingCode = sixDigitPasskey(passkey);
        pairingHint = QStringLiteral("请确认另一台设备显示的配对码相同");
        emit q->pairingChanged();
    });
    QObject::connect(agent, &BlueZAgent::authorizationRequested, q,
                     [this](const QString &devicePath) {
        // AuthorizeService / RequestAuthorization 可能在“已连接设备重新请求服务”
        // 时出现，不一定属于一次 Pair 事务；不要凭空开启配对计时/配对中状态。
        const QString address = bluetoothAddressFromDevicePath(devicePath);
        if (!pairUi && !pairAddress.isEmpty() && address == pairAddress
            && agent && agent->hasPendingRequest()) {
            // 传输层发起、目标正是当前配对设备的 Just Works 授权：自动同意。
            agent->acceptPendingRequest();
            pairingConfirmPending = false;
            emit q->pairingChanged();
            return;
        }
        if (!address.isEmpty()) pairingDevice = address;
        pairingInputPending = false;
        pairingConfirmPending = true;
        pairingCode.clear();
        pairingHint = QStringLiteral("另一台设备请求配对");
        emit q->pairingChanged();
    });
    QObject::connect(agent, &BlueZAgent::serviceAuthorizationRequested, q,
                     [this](const QString &devicePath, const QString &) {
        const QString address = bluetoothAddressFromDevicePath(devicePath);
        if (!address.isEmpty()) pairingDevice = address;
        pairingInputPending = false;
        pairingConfirmPending = true;
        pairingCode.clear();
        pairingHint = QStringLiteral("另一台设备请求使用蓝牙服务");
        emit q->pairingChanged();
    });
    QObject::connect(agent, &BlueZAgent::cancelled, q, [this] {
        // 对端取消：清提示并结束当前配对事务（无论是不是我们发起的 Pair）。
        if (!pairAddress.isEmpty()) {
            failPairing(pairAddress, QStringLiteral("配对已取消"), false);
        } else {
            clearPairingPrompts();
            emit q->pairingChanged();
        }
    });
    QObject::connect(agent, &BlueZAgent::released, q, [this] {
        setAgentState(false, false, QStringLiteral("配对助手不可用：配对代理已被系统释放"));
        if (!pairAddress.isEmpty()) {
            failPairing(pairAddress,
                        QStringLiteral("配对助手不可用：配对代理已被系统释放"), true);
        }
    });

    serviceWatcher = new QDBusServiceWatcher(
        bluezService(), conn,
        QDBusServiceWatcher::WatchForRegistration | QDBusServiceWatcher::WatchForUnregistration,
        q);
    QObject::connect(serviceWatcher, &QDBusServiceWatcher::serviceRegistered, q,
                     [this](const QString &) {
        refreshFromBlueZ();
    });
    QObject::connect(serviceWatcher, &QDBusServiceWatcher::serviceUnregistered, q,
                     [this](const QString &) {
        handleBlueZGone(QStringLiteral("BlueZ 服务不可用（未安装或未启动 bluetoothd）"));
    });

    // 用单参数 QDBusMessage 的 catch-all 槽接收；带签名的重载会因为 QtDBus
    // 无法把 a{sa{sv}} 自动匹配到 QDBusArgument 槽而连接失败。
    conn.connect(bluezService(), QStringLiteral("/"), QStringLiteral("org.freedesktop.DBus.ObjectManager"),
                 QStringLiteral("InterfacesAdded"),
                 receiver, SLOT(handleInterfacesAdded(QDBusMessage)));
    conn.connect(bluezService(), QStringLiteral("/"), QStringLiteral("org.freedesktop.DBus.ObjectManager"),
                 QStringLiteral("InterfacesRemoved"),
                 receiver, SLOT(handleInterfacesRemoved(QDBusMessage)));
    conn.connect(bluezService(), QString(), QStringLiteral("org.freedesktop.DBus.Properties"),
                 QStringLiteral("PropertiesChanged"),
                 receiver, SLOT(handlePropertiesChanged(QDBusMessage)));

    refreshFromBlueZ();
}

void BluetoothManager::Private::callBlueZ(
    const QString &path, const QString &interfaceName, const QString &method,
    const QVariantList &arguments,
    const std::function<void(const QDBusMessage &)> &done)
{
    if (!busConnected) {
        if (done) {
            done(QDBusMessage::createError(
                QStringLiteral("org.freedesktop.DBus.Error.Disconnected"),
                QStringLiteral("system bus is not connected")));
        }
        return;
    }
    QDBusMessage message = QDBusMessage::createMethodCall(bluezService(), path,
                                                          interfaceName, method);
    for (const QVariant &argument : arguments) message << argument;
    const QDBusPendingCall pending = conn.asyncCall(message);
    QObject::connect(new QDBusPendingCallWatcher(pending, q),
                     &QDBusPendingCallWatcher::finished, q,
                     [done](QDBusPendingCallWatcher *watcher) {
        const QDBusMessage reply = watcher->reply();
        watcher->deleteLater();
        if (done) done(reply);
    });
}

void BluetoothManager::Private::refreshFromBlueZ()
{
    if (!busConnected) return;
    if (refreshInFlight) {
        // 服务在请求途中重启/重新注册时，等当前回包结束再补一次，否则会漏掉新服务。
        refreshQueued = true;
        return;
    }
    refreshInFlight = true;
    QDBusMessage message = QDBusMessage::createMethodCall(
        bluezService(), QStringLiteral("/"), QStringLiteral("org.freedesktop.DBus.ObjectManager"),
        QStringLiteral("GetManagedObjects"));
    QObject::connect(new QDBusPendingCallWatcher(conn.asyncCall(message), q),
                     &QDBusPendingCallWatcher::finished, q,
                     [this](QDBusPendingCallWatcher *watcher) {
        const QDBusMessage reply = watcher->reply();
        watcher->deleteLater();
        refreshInFlight = false;
        if (reply.type() == QDBusMessage::ErrorMessage) {
            handleRefreshError(replyError(reply));
        } else {
            const QVariantMap objects = bluezReadManagedObjectsReply(reply);
            model.applyManagedObjects(objects);
            bluezReady = true;
            bluezError.clear();
            onModelChanged();
            maybeRegisterAgent();
        }
        if (refreshQueued) {
            refreshQueued = false;
            refreshFromBlueZ();
        }
    });
}

void BluetoothManager::Private::handleRefreshError(const QDBusError &error)
{
    if (isServiceUnavailableError(error)) {
        handleBlueZGone(QStringLiteral("BlueZ 服务不可用（未安装或未启动 bluetoothd）"));
        return;
    }
    bluezReady = false;
    model.clear();
    bluezError = bluetoothErrorText(error.name(), error.message(),
                                    QStringLiteral("无法读取 BlueZ 设备信息"));
    updateState();
    finishLookup(false, bluezError);
    emit q->stateChanged();
}

void BluetoothManager::Private::handleBlueZGone(const QString &reason)
{
    bluezReady = false;
    model.clear();
    bluezError = reason;
    agentRegistered = false;
    agentDefault = false;
    agentRegistrationInFlight = false;
    agentAvailable = false;
    agentReason = reason;
    if (!pairAddress.isEmpty())
        failPairing(pairAddress, reason, pairUi);
    finishLookup(false, reason);
    updateState();
    emit q->stateChanged();
}

void BluetoothManager::Private::onModelChanged()
{
    if (!pairAddress.isEmpty()) {
        bool found = false;
        const BlueZDevice device = model.deviceByAddress(pairAddress, &found);
        if (found && device.paired) {
            finishPairSuccess(pairAddress);
        } else if (!found) {
            failPairing(pairAddress, QStringLiteral("蓝牙设备已移除"), pairUi);
        }
    }
    resolveLookup();
    updateState();
    emit q->stateChanged();
}

void BluetoothManager::Private::updateState()
{
    bool newPowered = model.anyAdapterPowered();
    bool newScanning = model.anyAdapterDiscovering();
    QString reason;
    if (!busConnected)
        reason = QStringLiteral("无法连接系统 D-Bus（BlueZ 不可用）");
    else if (!bluezReady)
        reason = bluezError.isEmpty()
            ? QStringLiteral("BlueZ 服务不可用（未安装或未启动 bluetoothd）") : bluezError;
    else if (!model.hasAdapter())
        reason = QStringLiteral("未检测到蓝牙适配器");
    const bool newAvailable = busConnected && bluezReady && model.hasAdapter();
    const bool changed = newAvailable != available || reason != unavailableReason
                         || newPowered != powered || newScanning != scanning;
    available = newAvailable;
    unavailableReason = reason;
    powered = newPowered;
    scanning = newScanning;
    if (changed) emit q->stateChanged();
}

QVariantList BluetoothManager::Private::adapterRows() const
{
    QVariantList rows;
    const QList<BlueZAdapter> adapters = model.adapters();
    rows.reserve(adapters.size());
    for (const BlueZAdapter &adapter : adapters) {
        rows.append(QVariantMap{
            {QStringLiteral("path"), adapter.path},
            {QStringLiteral("address"), adapter.address},
            {QStringLiteral("name"), adapter.displayName()},
            {QStringLiteral("alias"), adapter.alias},
            {QStringLiteral("powered"), adapter.powered},
            {QStringLiteral("discovering"), adapter.discovering},
        });
    }
    return rows;
}

QVariantMap BluetoothManager::Private::deviceRow(const BlueZDevice &device) const
{
    QVariantList profiles;
    QStringList seen;
    for (const QString &uuid : device.uuids) {
        const QString normalized = uuid.trimmed();
        if (normalized.isEmpty() || seen.contains(normalized)) continue;
        seen.append(normalized);
        profiles.append(QVariantMap{
            {QStringLiteral("uuid"), normalized},
            {QStringLiteral("name"), bluetoothProfileName(normalized)},
        });
    }
    QVariantMap row{
        {QStringLiteral("path"), device.path},
        {QStringLiteral("adapterPath"), device.adapterPath},
        {QStringLiteral("address"), device.address},
        {QStringLiteral("name"), device.displayName()},
        {QStringLiteral("alias"), device.alias},
        {QStringLiteral("icon"), device.icon},
        {QStringLiteral("paired"), device.paired},
        {QStringLiteral("connected"), device.connected},
        {QStringLiteral("trusted"), device.trusted},
        {QStringLiteral("uuids"), device.uuids},
        {QStringLiteral("profiles"), profiles},
    };
    if (device.hasRssi) row.insert(QStringLiteral("rssi"), device.rssi);
    return row;
}

QVariantList BluetoothManager::Private::deviceRows() const
{
    QVariantList rows;
    const QList<BlueZDevice> devices = model.devices();
    rows.reserve(devices.size());
    for (const BlueZDevice &device : devices) {
        if (device.address.isEmpty() || isModuleAddress(device.address)) continue;
        rows.append(deviceRow(device));
    }
    return rows;
}

bool BluetoothManager::Private::isModuleAddress(const QString &normalized) const
{
    return !normalized.isEmpty() && moduleAddresses.contains(normalized);
}

void BluetoothManager::Private::notice(const QString &message)
{
    if (!message.isEmpty()) emit q->notice(message);
}

void BluetoothManager::Private::deliver(const PairCallback &callback, bool ok,
                                        const QString &message)
{
    if (!callback) return;
    // 主线程排队投递，避免在 D-Bus 回调栈里重入调用方代码；也保证一次事务只回一次。
    QTimer::singleShot(0, q, [callback, ok, message] { callback(ok, message); });
}

void BluetoothManager::Private::setAgentState(bool registered, bool availableState,
                                              const QString &reason)
{
    if (agentRegistered == registered && agentAvailable == availableState
        && agentReason == reason)
        return;
    agentRegistered = registered;
    agentAvailable = availableState;
    agentReason = reason;
    emit q->stateChanged();
}

void BluetoothManager::Private::maybeRegisterAgent()
{
    if (!busConnected || !bluezReady || !agent || agentAvailable) return;
    if (agentRegistrationInFlight) return;
    if (agentRegistered) {
        requestDefaultAgent();
        return;
    }
    agentRegistrationInFlight = true;
    QDBusMessage message = QDBusMessage::createMethodCall(
        bluezService(), bluezObjectPath(), bluezManagerInterface(),
        QStringLiteral("RegisterAgent"));
    message << QVariant::fromValue(QDBusObjectPath(agentObjectPath()))
            << QStringLiteral("KeyboardDisplay");
    QObject::connect(new QDBusPendingCallWatcher(conn.asyncCall(message), q),
                     &QDBusPendingCallWatcher::finished, q,
                     [this](QDBusPendingCallWatcher *watcher) {
        const QDBusMessage reply = watcher->reply();
        watcher->deleteLater();
        agentRegistrationInFlight = false;
        if (reply.type() == QDBusMessage::ErrorMessage) {
            const QDBusError error = replyError(reply);
            if (error.name() == QLatin1String("org.bluez.Error.AlreadyExists")) {
                agentRegistered = true;
                requestDefaultAgent();
                return;
            }
            QString reason;
            if (isAccessDeniedError(error)) {
                reason = QStringLiteral(
                    "配对助手不可用：当前用户无权注册 BlueZ 配对代理（需要 D-Bus policy 允许 org.bluez.AgentManager1）");
            } else {
                qWarning().noquote() << "bluetooth: RegisterAgent failed:" << error.name()
                                     << error.message();
                reason = QStringLiteral("配对助手不可用：无法注册配对代理");
            }
            setAgentState(false, false, reason);
            return;
        }
        agentRegistered = true;
        requestDefaultAgent();
    });
}

void BluetoothManager::Private::requestDefaultAgent()
{
    if (!busConnected || !bluezReady || !agent || agentAvailable) return;
    if (agentRegistrationInFlight) return;
    agentRegistrationInFlight = true;
    QDBusMessage message = QDBusMessage::createMethodCall(
        bluezService(), bluezObjectPath(), bluezManagerInterface(),
        QStringLiteral("RequestDefaultAgent"));
    message << QVariant::fromValue(QDBusObjectPath(agentObjectPath()));
    QObject::connect(new QDBusPendingCallWatcher(conn.asyncCall(message), q),
                     &QDBusPendingCallWatcher::finished, q,
                     [this](QDBusPendingCallWatcher *watcher) {
        const QDBusMessage reply = watcher->reply();
        watcher->deleteLater();
        agentRegistrationInFlight = false;
        if (reply.type() == QDBusMessage::ErrorMessage) {
            const QDBusError error = replyError(reply);
            QString reason;
            if (isAccessDeniedError(error)) {
                reason = QStringLiteral(
                    "配对助手不可用：无法注册为默认配对代理（需要 D-Bus policy 允许 org.bluez.AgentManager1）");
            } else {
                qWarning().noquote() << "bluetooth: RequestDefaultAgent failed:"
                                     << error.name() << error.message();
                reason = QStringLiteral("配对助手不可用：无法设为默认配对代理");
            }
            setAgentState(agentRegistered, false, reason);
            return;
        }
        agentDefault = true;
        agentReason.clear();
        setAgentState(true, true, QString());
    });
}

void BluetoothManager::Private::ensurePairedFrom(const QString &rawAddress,
                                                 const PairCallback &callback)
{
    if (!callback) return;
    const QString address = normalizedOrEmpty(rawAddress);
    if (address.isEmpty()) {
        deliver(callback, false, QStringLiteral("蓝牙地址无效"));
        return;
    }
    if (model.isPaired(address)) {
        deliver(callback, true, QString());
        return;
    }
    if (!busConnected) {
        deliver(callback, false, QStringLiteral("无法连接系统 D-Bus（BlueZ 不可用）"));
        return;
    }
    if (pairAddress == address) {
        pairWaiters.append(callback);
        return;
    }
    if (!pairAddress.isEmpty()) {
        deliver(callback, false, QStringLiteral("另一台设备正在配对，请稍候"));
        return;
    }
    if (lookupAddress == address) {
        lookupWaiters.append(callback);
        return;
    }
    if (!lookupAddress.isEmpty()) {
        deliver(callback, false, QStringLiteral("正在查找另一台蓝牙设备，请稍候"));
        return;
    }
    if (!bluezReady && !refreshInFlight) {
        deliver(callback, false, unavailableReason.isEmpty()
                                     ? QStringLiteral("BlueZ 服务不可用")
                                     : unavailableReason);
        return;
    }
    bool found = false;
    const BlueZDevice device = model.deviceByAddress(address, &found);
    if (!found) {
        beginLookup(address, callback);
        return;
    }
    if (!model.anyAdapterPowered()) {
        deliver(callback, false, QStringLiteral("蓝牙适配器未开启，请先打开蓝牙"));
        return;
    }
    startPair(address, device, false, QVector<PairCallback>{callback});
}

void BluetoothManager::Private::startPair(const QString &address, const BlueZDevice &device,
                                          bool ui, const QVector<PairCallback> &callbacks)
{
    if (model.isPaired(address)) {
        for (const PairCallback &callback : callbacks)
            deliver(callback, true, QString());
        return;
    }
    if (!pairAddress.isEmpty() && pairAddress != address) {
        for (const PairCallback &callback : callbacks)
            deliver(callback, false, QStringLiteral("另一台设备正在配对，请稍候"));
        return;
    }
    if (!pairAddress.isEmpty()) {
        // 同一地址已经有 Pair 事务在跑：只追加等待者，不重复调 Pair。
        pairWaiters += callbacks;
        if (ui) pairUi = true;
        return;
    }
    ++pairSeq;
    pairAddress = address;
    pairDevicePath = device.path;
    pairUi = ui;
    pairConnectTried = false;
    pairWaiters = callbacks;
    pairingDevice = address;
    pairingCode.clear();
    pairingHint = QStringLiteral("正在配对…");
    pairingConfirmPending = false;
    pairingInputPending = false;
    pairingInputNumeric = false;
    if (!pairTimer) {
        pairTimer = new QTimer(q);
        pairTimer->setSingleShot(true);
        QObject::connect(pairTimer, &QTimer::timeout, q, [this] {
            if (pairAddress.isEmpty()) return;
            const QString address = pairAddress;
            const bool ui = pairUi;
            callBlueZ(pairDevicePath, QStringLiteral("org.bluez.Device1"),
                      QStringLiteral("CancelPairing"), {}, {});
            rejectAgentPending();
            failPairing(address, QStringLiteral("配对超时，请重试"), ui);
        });
    }
    pairTimer->start(kPairTimeoutMs);
    emit q->pairingChanged();
    maybeRegisterAgent();
    requestPair(address, pairSeq);
}

void BluetoothManager::Private::requestPair(const QString &address, quint64 seq)
{
    bool found = false;
    const BlueZDevice device = model.deviceByAddress(address, &found);
    if (!found) {
        failPairing(address, QStringLiteral("未找到蓝牙设备，请确认设备已上电并在附近"),
                    pairUi);
        return;
    }
    callBlueZ(device.path, QStringLiteral("org.bluez.Device1"), QStringLiteral("Pair"), {},
              [this, address, seq](const QDBusMessage &reply) {
        if (seq != pairSeq || pairAddress != address) return;
        if (reply.type() == QDBusMessage::ErrorMessage) {
            handlePairError(address, seq, replyError(reply));
            return;
        }
        finishPairSuccess(address);
    });
}

void BluetoothManager::Private::handlePairError(const QString &address, quint64 seq,
                                                const QDBusError &error)
{
    if (seq != pairSeq || pairAddress != address) return;
    if (error.name() == QLatin1String("org.bluez.Error.AlreadyExists")) {
        finishPairSuccess(address);
        return;
    }
    if (!pairConnectTried && pairErrorMightNeedConnect(error)) {
        pairConnectTried = true;
        bool found = false;
        const BlueZDevice device = model.deviceByAddress(address, &found);
        if (found) {
            pairingHint = QStringLiteral("正在连接设备…");
            emit q->pairingChanged();
            callBlueZ(device.path, QStringLiteral("org.bluez.Device1"),
                      QStringLiteral("Connect"), {},
                      [this, address, seq](const QDBusMessage &reply) {
                if (seq != pairSeq || pairAddress != address) return;
                if (reply.type() == QDBusMessage::ErrorMessage) {
                    failPairing(address,
                                bluetoothErrorText(replyError(reply).name(), replyError(reply).message()),
                                pairUi);
                    return;
                }
                requestPair(address, seq);
            });
            return;
        }
    }
    QString message = bluetoothErrorText(error.name(), error.message());
    if (message == QLatin1String("配对助手不可用") && !agentReason.isEmpty())
        message = agentReason;
    if (!agentAvailable && !agentReason.isEmpty()
        && (error.name() == QLatin1String("org.bluez.Error.NotAvailable")
            || error.name() == QLatin1String("org.bluez.Error.NotAuthorized")
            || error.message().contains(QStringLiteral("agent"), Qt::CaseInsensitive)))
        message = agentReason;
    failPairing(address, message, pairUi);
}

void BluetoothManager::Private::finishPairSuccess(const QString &address)
{
    if (pairAddress != address) return;
    model.setDevicePaired(address, true);
    const QVector<PairCallback> waiters = pairWaiters;
    clearPairState(true);
    for (const PairCallback &callback : waiters)
        deliver(callback, true, QString());
}

void BluetoothManager::Private::failPairing(const QString &address, const QString &message,
                                            bool notify)
{
    if (pairAddress != address) return;
    const QVector<PairCallback> waiters = pairWaiters;
    clearPairState(true);
    rejectAgentPending();
    for (const PairCallback &callback : waiters)
        deliver(callback, false, message);
    if (notify) notice(message);
}

void BluetoothManager::Private::clearPairTimer()
{
    if (pairTimer) pairTimer->stop();
}

void BluetoothManager::Private::clearPairingPrompts()
{
    pairingCode.clear();
    pairingHint.clear();
    pairingDevice.clear();
    pairingConfirmPending = false;
    pairingInputPending = false;
    pairingInputNumeric = false;
}

void BluetoothManager::Private::clearPairState(bool emitSignals)
{
    ++pairSeq;
    clearPairTimer();
    pairAddress.clear();
    pairDevicePath.clear();
    pairWaiters.clear();
    pairUi = false;
    pairConnectTried = false;
    clearPairingPrompts();
    if (emitSignals) {
        emit q->pairingChanged();
        emit q->stateChanged();
    }
}

void BluetoothManager::Private::rejectAgentPending()
{
    if (agent && agent->hasPendingRequest())
        agent->rejectPendingRequest();
}

void BluetoothManager::Private::cancelPairOperation(const QString &message, bool notify)
{
    if (pairAddress.isEmpty()) {
        rejectAgentPending();
        clearPairingPrompts();
        emit q->pairingChanged();
        return;
    }
    const QString address = pairAddress;
    const QString devicePath = pairDevicePath;
    if (!devicePath.isEmpty()) {
        callBlueZ(devicePath, QStringLiteral("org.bluez.Device1"),
                  QStringLiteral("CancelPairing"), {}, {});
    }
    failPairing(address, message, notify);
}

void BluetoothManager::Private::trackAgentPairing(const QString &devicePath)
{
    const QString address = bluetoothAddressFromDevicePath(devicePath);
    if (!address.isEmpty()) pairingDevice = address;
    if (pairAddress.isEmpty() && !address.isEmpty()) {
        // 对端发起 / 系统里其它配对入口复用本 agent：没有本进程的 Pair() 调用，
        // 但同样需要超时与“配对中”状态，Paired 属性变化时再收尾。
        ++pairSeq;
        pairAddress = address;
        pairDevicePath = devicePath;
        pairUi = true;
        pairConnectTried = true;
        if (!pairTimer) {
            pairTimer = new QTimer(q);
            pairTimer->setSingleShot(true);
            QObject::connect(pairTimer, &QTimer::timeout, q, [this] {
                if (pairAddress.isEmpty()) return;
                const QString current = pairAddress;
                if (!pairDevicePath.isEmpty()) {
                    callBlueZ(pairDevicePath, QStringLiteral("org.bluez.Device1"),
                              QStringLiteral("CancelPairing"), {}, {});
                }
                failPairing(current, QStringLiteral("配对超时，请重试"), pairUi);
            });
        }
        pairTimer->start(kPairTimeoutMs);
        emit q->pairingChanged();
    }
}

void BluetoothManager::Private::beginLookup(const QString &address, const PairCallback &callback)
{
    if (!callback) return;
    if (!busConnected) {
        deliver(callback, false, QStringLiteral("无法连接系统 D-Bus（BlueZ 不可用）"));
        return;
    }
    if (lookupAddress == address) {
        lookupWaiters.append(callback);
        return;
    }
    if (!lookupAddress.isEmpty()) {
        deliver(callback, false, QStringLiteral("正在查找另一台蓝牙设备，请稍候"));
        return;
    }
    bool found = false;
    const BlueZDevice device = model.deviceByAddress(address, &found);
    if (found) {
        if (!model.anyAdapterPowered()) {
            deliver(callback, false, QStringLiteral("蓝牙适配器未开启，请先打开蓝牙"));
            return;
        }
        startPair(address, device, false, QVector<PairCallback>{callback});
        return;
    }
    ++lookupSeq;
    lookupAddress = address;
    lookupWaiters = QVector<PairCallback>{callback};
    lookupStartedScan = false;
    if (!lookupTimer) {
        lookupTimer = new QTimer(q);
        lookupTimer->setSingleShot(true);
        QObject::connect(lookupTimer, &QTimer::timeout, q, [this] {
            if (lookupAddress.isEmpty()) return;
            finishLookup(false,
                         QStringLiteral("未找到蓝牙设备，请确认设备已上电并在附近"));
        });
    }
    lookupTimer->start(kLookupTimeoutMs);
    resolveLookup();
}

void BluetoothManager::Private::resolveLookup()
{
    if (lookupAddress.isEmpty()) return;
    bool found = false;
    const BlueZDevice device = model.deviceByAddress(lookupAddress, &found);
    if (found) {
        if (!model.anyAdapterPowered()) {
            finishLookup(false, QStringLiteral("蓝牙适配器未开启，请先打开蓝牙"));
            return;
        }
        const QString address = lookupAddress;
        const QVector<PairCallback> waiters = lookupWaiters;
        ++lookupSeq;
        if (lookupTimer) lookupTimer->stop();
        stopLookupScanIfNeeded();
        lookupAddress.clear();
        lookupWaiters.clear();
        if (device.paired) {
            for (const PairCallback &callback : waiters)
                deliver(callback, true, QString());
            return;
        }
        startPair(address, device, false, waiters);
        return;
    }
    if (!bluezReady && !refreshInFlight) {
        finishLookup(false, unavailableReason.isEmpty()
                               ? QStringLiteral("BlueZ 服务不可用") : unavailableReason);
        return;
    }
    if (!model.hasAdapter()) {
        if (bluezReady) {
            finishLookup(false, QStringLiteral("未检测到蓝牙适配器"));
            return;
        }
        return;
    }
    if (!model.anyAdapterPowered()) {
        finishLookup(false, QStringLiteral("蓝牙适配器未开启，请先打开蓝牙"));
        return;
    }
    if (lookupStartedScan) return;
    const QList<BlueZAdapter> adapters = model.adapters();
    for (const BlueZAdapter &adapter : adapters) {
        if (!adapter.powered) continue;
        lookupStartedScan = true;
        const quint64 seq = lookupSeq;
        callBlueZ(adapter.path, QStringLiteral("org.bluez.Adapter1"),
                  QStringLiteral("StartDiscovery"), {},
                  [this, seq](const QDBusMessage &reply) {
            if (lookupAddress.isEmpty() || seq != lookupSeq) return;
            if (reply.type() != QDBusMessage::ErrorMessage) return;
            const QDBusError error = replyError(reply);
            if (error.name() == QLatin1String("org.bluez.Error.InProgress")
                || error.name() == QLatin1String("org.bluez.Error.AlreadyExists")) {
                // 别人已经在扫描：继续等，但不负责停止它。
                lookupStartedScan = false;
                return;
            }
            lookupStartedScan = false;
            finishLookup(false, bluetoothErrorText(error.name(), error.message(),
                                                  QStringLiteral("无法开始扫描蓝牙设备")));
        });
        break;
    }
}

void BluetoothManager::Private::stopLookupScanIfNeeded()
{
    if (!lookupStartedScan) return;
    lookupStartedScan = false;
    // 不依赖 Discovering 属性是否已经更新：这是我们自己 StartDiscovery 的扫描，
    // 查找结束时无条件 StopDiscovery；已经停了的话 BlueZ 会回一个可忽略的错误。
    const QString adapterPath = model.firstAdapterPath();
    if (adapterPath.isEmpty()) return;
    callBlueZ(adapterPath, QStringLiteral("org.bluez.Adapter1"), QStringLiteral("StopDiscovery"),
              {}, {});
}

void BluetoothManager::Private::finishLookup(bool ok, const QString &message)
{
    if (lookupAddress.isEmpty()) return;
    ++lookupSeq;
    if (lookupTimer) lookupTimer->stop();
    stopLookupScanIfNeeded();
    const QVector<PairCallback> waiters = lookupWaiters;
    lookupAddress.clear();
    lookupWaiters.clear();
    for (const PairCallback &callback : waiters)
        deliver(callback, ok, ok ? QString() : message);
}

BluetoothManager &BluetoothManager::instance()
{
    static BluetoothManager manager;
    return manager;
}

BluetoothManager::BluetoothManager(QObject *parent)
    : QObject(parent)
    , d(new Private(this))
{
    d->initialize();
}

BluetoothManager::~BluetoothManager()
{
    delete d;
}

bool BluetoothManager::available() const { return d->available; }
QString BluetoothManager::unavailableReason() const { return d->unavailableReason; }
bool BluetoothManager::powered() const { return d->powered; }
QVariantList BluetoothManager::adapters() const { return d->adapterRows(); }
QVariantList BluetoothManager::devices() const { return d->deviceRows(); }
bool BluetoothManager::scanning() const { return d->scanning; }
QString BluetoothManager::pairingCode() const { return d->pairingCode; }
QString BluetoothManager::pairingHint() const { return d->pairingHint; }
bool BluetoothManager::pairingConfirmPending() const { return d->pairingConfirmPending; }
bool BluetoothManager::pairingInputPending() const { return d->pairingInputPending; }
bool BluetoothManager::pairingInputNumeric() const { return d->pairingInputNumeric; }
bool BluetoothManager::pairingBusy() const { return !d->pairAddress.isEmpty(); }
QString BluetoothManager::pairingDevice() const { return d->pairingDevice; }
bool BluetoothManager::pairingAgentAvailable() const { return d->agentAvailable; }
QString BluetoothManager::pairingAgentReason() const { return d->agentReason; }
QStringList BluetoothManager::moduleAddresses() const { return d->moduleAddresses; }

void BluetoothManager::setModuleAddresses(const QStringList &addresses)
{
    const QStringList normalized = normalizeBluetoothAddressList(addresses);
    if (normalized == d->moduleAddresses) return;
    d->moduleAddresses = normalized;
    emit stateChanged();
}

bool BluetoothManager::isModuleAddress(const QString &address) const
{
    return d->isModuleAddress(normalizedOrEmpty(address));
}

bool BluetoothManager::isPaired(const QString &address) const
{
    const QString normalized = normalizedOrEmpty(address);
    if (normalized.isEmpty()) return false;
    return d->model.isPaired(normalized);
}

void BluetoothManager::ensurePaired(const QString &address,
                                    std::function<void(bool, const QString &)> callback)
{
    d->ensurePairedFrom(address, callback);
}

void BluetoothManager::refresh()
{
    d->refreshFromBlueZ();
}

void BluetoothManager::startScan()
{
    if (!d->available) {
        d->notice(d->unavailableReason.isEmpty() ? QStringLiteral("蓝牙不可用")
                                                 : d->unavailableReason);
        return;
    }
    if (!d->model.anyAdapterPowered()) {
        d->notice(QStringLiteral("蓝牙适配器未开启，请先打开蓝牙"));
        return;
    }
    if (d->model.anyAdapterDiscovering()) return;
    const QString adapterPath = d->model.firstAdapterPath();
    if (adapterPath.isEmpty()) {
        d->notice(QStringLiteral("未检测到蓝牙适配器"));
        return;
    }
    d->callBlueZ(adapterPath, QStringLiteral("org.bluez.Adapter1"),
                 QStringLiteral("StartDiscovery"), {},
                 [this](const QDBusMessage &reply) {
        if (reply.type() != QDBusMessage::ErrorMessage) return;
        const QDBusError error = replyError(reply);
        if (error.name() == QLatin1String("org.bluez.Error.InProgress"))
            return;
        d->notice(bluetoothErrorText(error.name(), error.message(),
                                     QStringLiteral("无法开始扫描蓝牙设备")));
    });
}

void BluetoothManager::stopScan()
{
    if (!d->available) return;
    const QString adapterPath = d->model.firstAdapterPath();
    if (adapterPath.isEmpty()) return;
    d->callBlueZ(adapterPath, QStringLiteral("org.bluez.Adapter1"),
                 QStringLiteral("StopDiscovery"), {},
                 [this](const QDBusMessage &reply) {
        if (reply.type() != QDBusMessage::ErrorMessage) return;
        const QDBusError error = replyError(reply);
        if (error.name() == QLatin1String("org.bluez.Error.NotReady")
            || error.name() == QLatin1String("org.bluez.Error.InProgress"))
            return;
        d->notice(bluetoothErrorText(error.name(), error.message(),
                                     QStringLiteral("无法停止扫描蓝牙设备")));
    });
}

void BluetoothManager::setAdapterPowered(const QString &adapterPath, bool powered)
{
    QString path = adapterPath;
    if (path.isEmpty()) path = d->model.firstAdapterPath();
    if (path.isEmpty()) {
        d->notice(QStringLiteral("未检测到蓝牙适配器"));
        return;
    }
    QDBusMessage message = QDBusMessage::createMethodCall(
        bluezService(), path, QStringLiteral("org.freedesktop.DBus.Properties"),
        QStringLiteral("Set"));
    message << QStringLiteral("org.bluez.Adapter1") << QStringLiteral("Powered")
            << QVariant::fromValue(QDBusVariant(QVariant(powered)));
    QObject::connect(new QDBusPendingCallWatcher(d->conn.asyncCall(message), this),
                     &QDBusPendingCallWatcher::finished, this,
                     [this, powered](QDBusPendingCallWatcher *watcher) {
        const QDBusMessage reply = watcher->reply();
        watcher->deleteLater();
        if (reply.type() == QDBusMessage::ErrorMessage) {
            d->notice(bluetoothErrorText(replyError(reply).name(), replyError(reply).message(),
                                         QStringLiteral("无法切换蓝牙开关")));
            // 失败后重新同步一次，让页面 Switch 回到 BlueZ 的真实 Powered 状态。
            d->refreshFromBlueZ();
            return;
        }
        Q_UNUSED(powered);
        d->refreshFromBlueZ();
    });
}

void BluetoothManager::pairDevice(const QString &address)
{
    const QString normalized = normalizedOrEmpty(address);
    if (normalized.isEmpty()) {
        d->notice(QStringLiteral("蓝牙地址无效"));
        return;
    }
    if (d->isModuleAddress(normalized)) {
        d->notice(QStringLiteral("模块蓝牙地址由“设备与模块”页管理"));
        return;
    }
    if (!d->busConnected) {
        d->notice(d->unavailableReason.isEmpty() ? QStringLiteral("蓝牙不可用")
                                                 : d->unavailableReason);
        return;
    }
    if (d->model.isPaired(normalized)) return;
    if (!d->pairAddress.isEmpty()) {
        if (d->pairAddress == normalized) {
            d->pairUi = true;
        } else {
            d->notice(QStringLiteral("另一台设备正在配对，请稍候"));
        }
        return;
    }
    if (!d->available) {
        d->notice(d->unavailableReason.isEmpty() ? QStringLiteral("蓝牙不可用")
                                                 : d->unavailableReason);
        return;
    }
    if (!d->model.anyAdapterPowered()) {
        d->notice(QStringLiteral("蓝牙适配器未开启，请先打开蓝牙"));
        return;
    }
    bool found = false;
    const BlueZDevice device = d->model.deviceByAddress(normalized, &found);
    if (!found) {
        d->notice(QStringLiteral("未找到该蓝牙设备，请先扫描附近设备"));
        return;
    }
    d->startPair(normalized, device, true, {});
}

void BluetoothManager::confirmPairing(bool accept)
{
    if (accept) {
        if (d->pairingInputPending) {
            // 输入 PIN/Passkey 的请求必须走 submitPairingCode()。
            return;
        }
        if (!d->agent || !d->agent->hasPendingRequest()) return;
        d->agent->acceptPendingRequest();
        d->pairingConfirmPending = false;
        d->pairingCode.clear();
        d->pairingHint = QStringLiteral("正在配对…");
        emit pairingChanged();
        return;
    }
    const QString address = d->pairAddress;
    if (!address.isEmpty()) {
        d->cancelPairOperation(QStringLiteral("配对被拒绝"), false);
        return;
    }
    d->rejectAgentPending();
    d->clearPairingPrompts();
    emit pairingChanged();
}

void BluetoothManager::submitPairingCode(const QString &code)
{
    const QString value = code.trimmed();
    if (!d->pairingInputPending || !d->agent || !d->agent->hasPendingRequest()) {
        d->notice(QStringLiteral("当前没有等待输入的配对码"));
        return;
    }
    if (value.isEmpty()) {
        d->notice(QStringLiteral("请输入配对码"));
        return;
    }
    if (d->pairingInputNumeric) {
        bool allDigits = value.size() <= 6;
        for (const QChar ch : value) {
            if (!ch.isDigit()) {
                allDigits = false;
                break;
            }
        }
        if (!allDigits) {
            d->notice(QStringLiteral("请输入 6 位数字配对码"));
            return;
        }
    } else if (value.size() > 16) {
        d->notice(QStringLiteral("配对码过长"));
        return;
    }
    d->agent->acceptPendingRequest(value);
    d->pairingInputPending = false;
    d->pairingInputNumeric = false;
    d->pairingCode.clear();
    d->pairingHint = QStringLiteral("正在配对…");
    emit pairingChanged();
}

void BluetoothManager::cancelPairing()
{
    d->cancelPairOperation(QStringLiteral("配对已取消"), false);
}

void BluetoothManager::forgetDevice(const QString &address)
{
    const QString normalized = normalizedOrEmpty(address);
    if (normalized.isEmpty()) {
        d->notice(QStringLiteral("蓝牙地址无效"));
        return;
    }
    if (d->isModuleAddress(normalized)) {
        d->notice(QStringLiteral("模块蓝牙地址由“设备与模块”页管理"));
        return;
    }
    if (!d->available) {
        d->notice(d->unavailableReason.isEmpty() ? QStringLiteral("蓝牙不可用")
                                                 : d->unavailableReason);
        return;
    }
    if (!d->pairAddress.isEmpty() && d->pairAddress == normalized)
        d->cancelPairOperation(QStringLiteral("配对已取消"), false);
    bool found = false;
    const BlueZDevice device = d->model.deviceByAddress(normalized, &found);
    if (!found) {
        d->notice(QStringLiteral("未找到该蓝牙设备"));
        return;
    }
    const QString adapterPath = device.adapterPath.isEmpty() ? d->model.firstAdapterPath()
                                                             : device.adapterPath;
    d->callBlueZ(device.path, QStringLiteral("org.bluez.Device1"), QStringLiteral("Forget"), {},
                 [this, device, adapterPath](const QDBusMessage &reply) {
        if (reply.type() != QDBusMessage::ErrorMessage) {
            d->refreshFromBlueZ();
            return;
        }
        const QDBusError error = replyError(reply);
        if (error.name() == QLatin1String("org.freedesktop.DBus.Error.UnknownMethod")
            || error.name() == QLatin1String("org.bluez.Error.NotSupported")) {
            if (!adapterPath.isEmpty()) {
                QVariantList args;
                args << QVariant::fromValue(QDBusObjectPath(device.path));
                d->callBlueZ(adapterPath, QStringLiteral("org.bluez.Adapter1"),
                             QStringLiteral("RemoveDevice"), args,
                             [this](const QDBusMessage &fallback) {
                    if (fallback.type() == QDBusMessage::ErrorMessage) {
                        d->notice(bluetoothErrorText(replyError(fallback).name(),
                                                     replyError(fallback).message(),
                                                     QStringLiteral("无法忘记蓝牙设备")));
                        return;
                    }
                    d->refreshFromBlueZ();
                });
                return;
            }
        }
        d->notice(bluetoothErrorText(error.name(), error.message(),
                                     QStringLiteral("无法忘记蓝牙设备")));
    });
}

void BluetoothManager::connectProfile(const QString &address, const QString &uuid)
{
    const QString normalized = normalizedOrEmpty(address);
    const QString profile = uuid.trimmed();
    if (normalized.isEmpty() || profile.isEmpty()) {
        d->notice(QStringLiteral("蓝牙地址或配置 UUID 无效"));
        return;
    }
    if (d->isModuleAddress(normalized)) {
        d->notice(QStringLiteral("模块蓝牙地址由“设备与模块”页管理"));
        return;
    }
    if (!d->available) {
        d->notice(d->unavailableReason.isEmpty() ? QStringLiteral("蓝牙不可用")
                                                 : d->unavailableReason);
        return;
    }
    bool found = false;
    const BlueZDevice device = d->model.deviceByAddress(normalized, &found);
    if (!found) {
        d->notice(QStringLiteral("未找到该蓝牙设备"));
        return;
    }
    if (!device.paired) {
        d->notice(QStringLiteral("设备尚未配对，请先配对"));
        return;
    }
    d->callBlueZ(device.path, QStringLiteral("org.bluez.Device1"),
                 QStringLiteral("ConnectProfile"), QVariantList{profile},
                 [this](const QDBusMessage &reply) {
        if (reply.type() != QDBusMessage::ErrorMessage) return;
        d->notice(bluetoothErrorText(replyError(reply).name(), replyError(reply).message(),
                                     QStringLiteral("无法连接该蓝牙配置")));
    });
}

void BluetoothManager::disconnectProfile(const QString &address, const QString &uuid)
{
    const QString normalized = normalizedOrEmpty(address);
    const QString profile = uuid.trimmed();
    if (normalized.isEmpty() || profile.isEmpty()) {
        d->notice(QStringLiteral("蓝牙地址或配置 UUID 无效"));
        return;
    }
    if (d->isModuleAddress(normalized)) {
        d->notice(QStringLiteral("模块蓝牙地址由“设备与模块”页管理"));
        return;
    }
    if (!d->available) {
        d->notice(d->unavailableReason.isEmpty() ? QStringLiteral("蓝牙不可用")
                                                 : d->unavailableReason);
        return;
    }
    bool found = false;
    const BlueZDevice device = d->model.deviceByAddress(normalized, &found);
    if (!found) {
        d->notice(QStringLiteral("未找到该蓝牙设备"));
        return;
    }
    d->callBlueZ(device.path, QStringLiteral("org.bluez.Device1"),
                 QStringLiteral("DisconnectProfile"), QVariantList{profile},
                 [this](const QDBusMessage &reply) {
        if (reply.type() != QDBusMessage::ErrorMessage) return;
        d->notice(bluetoothErrorText(replyError(reply).name(), replyError(reply).message(),
                                     QStringLiteral("无法断开该蓝牙配置")));
    });
}

QString BluetoothManager::profileName(const QString &uuid) const
{
    return bluetoothProfileName(uuid);
}
