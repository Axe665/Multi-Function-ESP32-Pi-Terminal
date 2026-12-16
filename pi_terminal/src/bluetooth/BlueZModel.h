#pragma once

// BlueZ ObjectManager 的纯数据镜像。
//
// 这里刻意不依赖 QDBusConnection：ObjectManager 的 GetManagedObjects 结果、
// InterfacesAdded/Removed、PropertiesChanged 都先解析成普通 QVariantMap 再交给
// 本模型。BlueZ 是已知设备与配对状态的唯一事实来源；本模型只是它在当前进程中
// 的只读投影（含未配对设备，但不做任何“稍后再去连”的应用级缓存）。
//
// 这样拆分的目的是让地址过滤、profile 名称映射、Manager 变更语义可以用纯
// 单元测试覆盖，x86 开发机上不需要 BlueZ/系统总线。

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

struct BlueZAdapter {
    QString path;
    QString address;
    QString name;
    QString alias;
    bool powered = false;
    bool discovering = false;

    QString displayName() const;
};

struct BlueZDevice {
    QString path;
    QString adapterPath;
    QString address;
    QString name;
    QString alias;
    QString icon;
    bool paired = false;
    bool connected = false;
    bool trusted = false;
    bool hasRssi = false;
    int rssi = 0;
    QStringList uuids;

    QString displayName() const;
};

// 把 "AA:BB:CC:DD:EE:FF" / "aa-bb-cc-dd-ee-ff" / "aabbccddeeff" 归一化为
// 小写冒号格式；格式不对返回空串。
QString normalizeBluetoothAddress(const QString &raw);
// 输入必须是 normalizeBluetoothAddress() 的结果。
bool isValidBluetoothAddress(const QString &normalized);
QStringList normalizeBluetoothAddressList(const QStringList &raw);
bool bluetoothAddressInList(const QString &address, const QStringList &normalizedList);
// /org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF → aa:bb:cc:dd:ee:ff；解析失败返回空串。
QString bluetoothAddressFromDevicePath(const QString &path);

// 常见 Bluetooth SIG profile UUID → 中文名；未知 UUID 返回空串（QML 原样显示
// UUID）。支持完整 128 位 UUID 和 4 位 16-bit 简写，大小写不敏感。
// 这里只负责显示名：音频 codec/路由、RFCOMM/SPP 数据通道、BLE GATT 数据都
// 不在这里管理。
QString bluetoothProfileName(const QString &uuid);

// BlueZ / D-Bus 错误 → 可直接上屏的中文原因。name 为空时返回 fallback。
QString bluetoothErrorText(const QString &errorName, const QString &errorMessage,
                           const QString &fallback = QString());

class BlueZModel {
public:
    void clear();

    // objectPath → { interfaceName → { property → value } }
    void applyManagedObjects(const QVariantMap &objects);
    void applyInterfacesAdded(const QString &path, const QVariantMap &interfaces);
    void applyInterfacesRemoved(const QString &path, const QStringList &interfaces);
    void applyPropertiesChanged(const QString &path, const QString &interfaceName,
                                const QVariantMap &changed, const QStringList &invalidated);

    QList<BlueZAdapter> adapters() const;
    QList<BlueZDevice> devices() const;
    bool hasAdapter() const { return !adapters_.isEmpty(); }
    bool anyAdapterPowered() const;
    bool anyAdapterDiscovering() const;
    QString firstAdapterPath() const;
    QString adapterPathForDevice(const QString &address) const;

    bool isPaired(const QString &address) const;
    bool isKnown(const QString &address) const;
    // 未找到时 found 为 false，返回默认构造的设备。
    BlueZDevice deviceByAddress(const QString &address, bool *found = nullptr) const;
    void setDevicePaired(const QString &address, bool paired);

private:
    void applyInterfaceMap(const QString &path, const QVariantMap &interfaces, bool replace);
    void applyAdapterProperties(BlueZAdapter &adapter, const QVariantMap &props);
    void applyDeviceProperties(BlueZDevice &device, const QVariantMap &props);
    static QString addressFromDevicePath(const QString &path);

    QHash<QString, BlueZAdapter> adapters_;
    QHash<QString, BlueZDevice> devices_;
};
