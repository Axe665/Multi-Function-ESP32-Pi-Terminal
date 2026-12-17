#include "BlueZSignalReceiver.h"

#include "BlueZWire.h"

#include <QDBusObjectPath>

namespace {

QString objectPathOf(const QVariant &value)
{
    if (value.metaType() == QMetaType::fromType<QDBusObjectPath>())
        return value.value<QDBusObjectPath>().path();
    return value.toString();
}

QStringList stringListOf(const QVariant &value)
{
    if (value.metaType() == QMetaType::fromType<QStringList>())
        return value.toStringList();
    QStringList out;
    const QVariantList list = value.toList();
    out.reserve(list.size());
    for (const QVariant &item : list) out.append(item.toString());
    return out;
}

} // namespace

BlueZSignalReceiver::BlueZSignalReceiver(QObject *parent)
    : QObject(parent)
{
}

void BlueZSignalReceiver::handleInterfacesAdded(const QDBusMessage &message)
{
    const QList<QVariant> args = message.arguments();
    if (args.size() < 2) return;
    const QString path = objectPathOf(args.at(0));
    emit interfacesAdded(path, bluezReadInterfaceMap(args.at(1)));
}

void BlueZSignalReceiver::handleInterfacesRemoved(const QDBusMessage &message)
{
    const QList<QVariant> args = message.arguments();
    if (args.size() < 2) return;
    const QString path = objectPathOf(args.at(0));
    emit interfacesRemoved(path, stringListOf(args.at(1)));
}

void BlueZSignalReceiver::handlePropertiesChanged(const QDBusMessage &message)
{
    const QList<QVariant> args = message.arguments();
    if (args.size() < 3) return;
    emit propertiesChanged(message.path(), args.at(0).toString(),
                           bluezReadVariantMap(args.at(1)), stringListOf(args.at(2)));
}
