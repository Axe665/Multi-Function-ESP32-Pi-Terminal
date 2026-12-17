#include "BlueZWire.h"

#include <QDBusError>
#include <QDBusObjectPath>
#include <QMap>
#include <QMetaType>

QVariantMap bluezReadVariantMap(const QDBusArgument &argument)
{
    QVariantMap out;
    argument >> out;
    return out;
}

QVariantMap bluezReadVariantMap(const QVariant &value)
{
    if (value.metaType() == QMetaType::fromType<QDBusArgument>())
        return bluezReadVariantMap(qvariant_cast<QDBusArgument>(value));
    if (value.canConvert<QVariantMap>())
        return value.toMap();
    return {};
}

QVariantMap bluezReadInterfaceMap(const QDBusArgument &argument)
{
    QMap<QString, QVariantMap> interfaces;
    argument >> interfaces;
    QVariantMap out;
    for (auto it = interfaces.cbegin(); it != interfaces.cend(); ++it)
        out.insert(it.key(), it.value());
    return out;
}

QVariantMap bluezReadInterfaceMap(const QVariant &value)
{
    if (value.metaType() == QMetaType::fromType<QDBusArgument>())
        return bluezReadInterfaceMap(qvariant_cast<QDBusArgument>(value));
    if (!value.canConvert<QVariantMap>())
        return {};
    const QVariantMap raw = value.toMap();
    QVariantMap out;
    for (auto it = raw.cbegin(); it != raw.cend(); ++it)
        out.insert(it.key(), bluezReadVariantMap(it.value()));
    return out;
}

QVariantMap bluezReadManagedObjects(const QVariant &argument)
{
    if (argument.metaType() == QMetaType::fromType<QDBusArgument>()) {
        const QDBusArgument raw = qvariant_cast<QDBusArgument>(argument);
        QMap<QDBusObjectPath, QMap<QString, QVariantMap>> objects;
        raw >> objects;
        QVariantMap out;
        for (auto it = objects.cbegin(); it != objects.cend(); ++it) {
            QVariantMap interfaces;
            for (auto jt = it.value().cbegin(); jt != it.value().cend(); ++jt)
                interfaces.insert(jt.key(), jt.value());
            out.insert(it.key().path(), interfaces);
        }
        return out;
    }
    if (argument.canConvert<QVariantMap>()) {
        // 某些 Qt 版本会把外层 a{oa{sa{sv}}} 转成 QVariantMap，但内层仍可能
        // 是 QDBusArgument；逐层走同样的解析，别直接返回半成品。
        const QVariantMap raw = argument.toMap();
        QVariantMap out;
        for (auto it = raw.cbegin(); it != raw.cend(); ++it)
            out.insert(it.key(), bluezReadInterfaceMap(it.value()));
        return out;
    }
    return {};
}

QVariantMap bluezReadManagedObjectsReply(const QDBusMessage &reply, QString *error)
{
    if (reply.type() != QDBusMessage::ReplyMessage) {
        const QDBusError err(reply);
        if (error) {
            *error = QStringLiteral("%1: %2")
                         .arg(err.name(), err.message());
        }
        return {};
    }
    const QList<QVariant> args = reply.arguments();
    if (args.isEmpty()) {
        if (error) *error = QStringLiteral("empty reply");
        return {};
    }
    return bluezReadManagedObjects(args.first());
}
