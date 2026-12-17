#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <functional>

// BlueZ D-Bus 后端（蓝牙设置页 + 模块 BLE 链路层配对共用）。
//
// 设计约束（docs/design/module-ble-transport.md §5）：
//   - BlueZ 是配对与已知设备的唯一事实来源，不做应用级未配对设备缓存；
//   - 使用独立的 QDBusConnection，避免 Qt 蓝牙发现过滤器互相干扰；
//   - 应用内处理 PIN/Passkey/数字比较（自定义 org.bluez.Agent1）；
//   - BlueZ/适配器/权限不可用时快速降级（available()==false + 原因）。
//
// 传输层只依赖 instance()、ensurePaired()、isPaired()；其余 Q_INVOKABLE 供
// “蓝牙连接”设置页使用。QML 侧通过 src/ui/TerminalUi.cpp 注册的
// Terminal.Native.BluetoothLink 单例（或宿主注入的 bluetoothManager）访问同一
// 个 instance()。实现见 BluetoothManager.cpp。
class BluetoothManager : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY stateChanged)
    Q_PROPERTY(QString unavailableReason READ unavailableReason NOTIFY stateChanged)
    Q_PROPERTY(bool powered READ powered NOTIFY stateChanged)
    Q_PROPERTY(QVariantList adapters READ adapters NOTIFY stateChanged)
    Q_PROPERTY(QVariantList devices READ devices NOTIFY stateChanged)
    Q_PROPERTY(bool scanning READ scanning NOTIFY stateChanged)
    Q_PROPERTY(QString pairingCode READ pairingCode NOTIFY pairingChanged)
    Q_PROPERTY(QString pairingHint READ pairingHint NOTIFY pairingChanged)
    Q_PROPERTY(bool pairingConfirmPending READ pairingConfirmPending NOTIFY pairingChanged)
    Q_PROPERTY(bool pairingInputPending READ pairingInputPending NOTIFY pairingChanged)
    Q_PROPERTY(bool pairingInputNumeric READ pairingInputNumeric NOTIFY pairingChanged)
    Q_PROPERTY(bool pairingBusy READ pairingBusy NOTIFY pairingChanged)
    // 当前配对交互对应的设备（地址）；没有配对交互时为空。
    Q_PROPERTY(QString pairingDevice READ pairingDevice NOTIFY pairingChanged)
    Q_PROPERTY(bool pairingAgentAvailable READ pairingAgentAvailable NOTIFY stateChanged)
    Q_PROPERTY(QString pairingAgentReason READ pairingAgentReason NOTIFY stateChanged)
    Q_PROPERTY(QStringList moduleAddresses READ moduleAddresses WRITE setModuleAddresses NOTIFY stateChanged)
public:
    static BluetoothManager &instance();
    ~BluetoothManager() override;

    bool available() const;
    QString unavailableReason() const;
    bool powered() const;
    QVariantList adapters() const;
    QVariantList devices() const;
    bool scanning() const;
    QString pairingCode() const;
    QString pairingHint() const;
    bool pairingConfirmPending() const;
    bool pairingInputPending() const;
    bool pairingInputNumeric() const;
    bool pairingBusy() const;
    QString pairingDevice() const;
    bool pairingAgentAvailable() const;
    QString pairingAgentReason() const;
    QStringList moduleAddresses() const;
    void setModuleAddresses(const QStringList &addresses);

    // 确保 address 已完成链路层配对（Just Works 可接受）。已在 BlueZ 配对时
    // 立即成功；失败的 error 文本为中文。callback 在主线程调用一次。
    void ensurePaired(const QString &address, std::function<void(bool, const QString &)> callback);
    bool isPaired(const QString &address) const;

    Q_INVOKABLE void refresh();
    Q_INVOKABLE void startScan();
    Q_INVOKABLE void stopScan();
    Q_INVOKABLE void setAdapterPowered(const QString &adapterPath, bool powered);
    Q_INVOKABLE void pairDevice(const QString &address);
    Q_INVOKABLE void confirmPairing(bool accept);
    // 回答 RequestPinCode / RequestPasskey；RequestPinCode 允许字母数字 PIN，
    // RequestPasskey 只接受 1–6 位数字。
    Q_INVOKABLE void submitPairingCode(const QString &code);
    Q_INVOKABLE void cancelPairing();
    Q_INVOKABLE void forgetDevice(const QString &address);
    Q_INVOKABLE void connectProfile(const QString &address, const QString &uuid);
    Q_INVOKABLE void disconnectProfile(const QString &address, const QString &uuid);
    // 供 QML 文案：常见 profile UUID → 中文名；未知返回空串由 QML 展示原始 UUID。
    Q_INVOKABLE QString profileName(const QString &uuid) const;
    // 设置页/动作层双保险：模块 BLE 地址由“设备与模块”页管理，蓝牙设置页不操作。
    Q_INVOKABLE bool isModuleAddress(const QString &address) const;

signals:
    void stateChanged();
    void pairingChanged();
    void notice(const QString &message);

private:
    explicit BluetoothManager(QObject *parent = nullptr);
    struct Private;
    Private *d = nullptr;
};
