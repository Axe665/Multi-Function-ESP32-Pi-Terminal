#pragma once

// BlueZ D-Bus 线上类型的解析辅助。
//
// QtDBus 不会自动把嵌套的 a{sa{sv}} / a{oa{sa{sv}}} 展开成 QVariantMap（内层会
// 留成 QDBusArgument），所以 ObjectManager 回包和信号都在这里按具体 map 类型
// 手工反序列化。槽函数统一收 QDBusArgument，避免依赖 QtDBus 的自动转换。

#include <QDBusArgument>
#include <QDBusMessage>
#include <QString>
#include <QVariantMap>

// a{sv} → QVariantMap。
QVariantMap bluezReadVariantMap(const QDBusArgument &argument);
QVariantMap bluezReadVariantMap(const QVariant &value);
// a{sa{sv}} → interface → 属性表。
QVariantMap bluezReadInterfaceMap(const QDBusArgument &argument);
QVariantMap bluezReadInterfaceMap(const QVariant &value);
// GetManagedObjects 的第一个返回值（a{oa{sa{sv}}}）。
QVariantMap bluezReadManagedObjects(const QVariant &argument);
// 从 GetManagedObjects 的 QDBusMessage 取出 objectPath → interfaces 映射；
// 失败时 error 非空。返回值与 BlueZModel::applyManagedObjects 的输入同形。
QVariantMap bluezReadManagedObjectsReply(const QDBusMessage &reply, QString *error = nullptr);
