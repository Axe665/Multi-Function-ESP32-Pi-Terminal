#pragma once

// BlueZ 信号接收器：把 D-Bus 线上类型（QDBusArgument）在槽里就地解析成普通
// QVariantMap，再以 Qt 信号发给 BluetoothManager。
//
// 不把 QDBusArgument 直接塞进 QVariantMap / 信号：QtDBus 不会自动展开嵌套
// 的 a{sa{sv}}，槽参数直接用 QVariantMap 会拿不到内层属性表。

#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QObject>
#include <QStringList>
#include <QVariantMap>

class BlueZSignalReceiver : public QObject {
    Q_OBJECT
public:
    explicit BlueZSignalReceiver(QObject *parent = nullptr);

public slots:
    // 槽只收一个 QDBusMessage：这是 QtDBus 的 catch-all 形式，能接收任意签名
    // 的信号（a{sa{sv}} / a{oa{sa{sv}}} 这类嵌套类型不会被自动展开）。参数在
    // 槽里用 BlueZWire 的辅助函数手工解析。
    void handleInterfacesAdded(const QDBusMessage &message);
    void handleInterfacesRemoved(const QDBusMessage &message);
    void handlePropertiesChanged(const QDBusMessage &message);

signals:
    void interfacesAdded(const QString &path, const QVariantMap &interfaces);
    void interfacesRemoved(const QString &path, const QStringList &interfaces);
    void propertiesChanged(const QString &path, const QString &interfaceName,
                           const QVariantMap &changed, const QStringList &invalidated);
};
