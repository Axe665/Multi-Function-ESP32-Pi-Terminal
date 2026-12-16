#include "BlueZModel.h"

#include <QDBusObjectPath>
#include <QRegularExpression>
#include <QVariant>

#include <algorithm>

namespace {

QString objectPathString(const QVariant &value)
{
    if (value.metaType() == QMetaType::fromType<QDBusObjectPath>())
        return value.value<QDBusObjectPath>().path();
    return value.toString();
}

QStringList variantToStringList(const QVariant &value)
{
    if (value.metaType() == QMetaType::fromType<QStringList>())
        return value.toStringList();
    QStringList out;
    const QVariantList list = value.toList();
    out.reserve(list.size());
    for (const QVariant &item : list)
        out.append(item.toString());
    return out;
}

// 常见 Bluetooth SIG profile UUID（16-bit 部分）。完整的 128 位形式是
// 0000xxxx-0000-1000-8000-00805f9b34fb。
const QHash<QString, QString> &profileNames()
{
    static const QHash<QString, QString> names = {
        {QStringLiteral("1101"), QStringLiteral("串口（SPP）")},
        {QStringLiteral("1102"), QStringLiteral("局域网接入（PPP）")},
        {QStringLiteral("1103"), QStringLiteral("拨号网络")},
        {QStringLiteral("1105"), QStringLiteral("对象推送")},
        {QStringLiteral("1106"), QStringLiteral("文件传输")},
        {QStringLiteral("1108"), QStringLiteral("耳机（HSP）")},
        {QStringLiteral("110a"), QStringLiteral("音频源（A2DP）")},
        {QStringLiteral("110b"), QStringLiteral("音频接收端（A2DP）")},
        {QStringLiteral("110c"), QStringLiteral("遥控目标（AVRCP）")},
        {QStringLiteral("110d"), QStringLiteral("高质量音频（A2DP）")},
        {QStringLiteral("110e"), QStringLiteral("媒体遥控（AVRCP）")},
        {QStringLiteral("110f"), QStringLiteral("视频会议")},
        {QStringLiteral("1112"), QStringLiteral("耳机音频网关（HSP）")},
        {QStringLiteral("1115"), QStringLiteral("个人局域网（PANU）")},
        {QStringLiteral("1116"), QStringLiteral("个人局域网（NAP）")},
        {QStringLiteral("1117"), QStringLiteral("个人局域网（GN）")},
        {QStringLiteral("111e"), QStringLiteral("免提（HFP）")},
        {QStringLiteral("111f"), QStringLiteral("免提音频网关（HFP）")},
        {QStringLiteral("1122"), QStringLiteral("基本打印")},
        {QStringLiteral("1123"), QStringLiteral("打印状态")},
        {QStringLiteral("1124"), QStringLiteral("人机接口设备（HID）")},
        {QStringLiteral("1125"), QStringLiteral("硬拷贝线缆替代")},
        {QStringLiteral("1126"), QStringLiteral("硬拷贝打印")},
        {QStringLiteral("1127"), QStringLiteral("硬拷贝扫描")},
        {QStringLiteral("1128"), QStringLiteral("公共 ISDN 访问")},
        {QStringLiteral("112d"), QStringLiteral("SIM 卡访问（SAP）")},
        {QStringLiteral("112e"), QStringLiteral("电话簿访问（PBAP 服务端）")},
        {QStringLiteral("112f"), QStringLiteral("电话簿访问（PBAP 客户端）")},
        {QStringLiteral("1132"), QStringLiteral("消息访问（MAP 服务端）")},
        {QStringLiteral("1133"), QStringLiteral("消息通知（MNS）")},
        {QStringLiteral("1200"), QStringLiteral("即插即用信息")},
    };
    return names;
}

} // namespace

QString BlueZAdapter::displayName() const
{
    if (!alias.isEmpty()) return alias;
    if (!name.isEmpty()) return name;
    if (!address.isEmpty()) return address;
    return path;
}

QString BlueZDevice::displayName() const
{
    if (!alias.isEmpty()) return alias;
    if (!name.isEmpty()) return name;
    return address;
}

QString normalizeBluetoothAddress(const QString &raw)
{
    QString value = raw.trimmed().toLower();
    value.remove(QLatin1Char(' '));
    value.replace(QLatin1Char('-'), QLatin1Char(':'));
    static const QRegularExpression bare(QStringLiteral("^[0-9a-f]{12}$"));
    if (bare.match(value).hasMatch()) {
        QString formatted;
        for (int i = 0; i < 12; i += 2) {
            if (!formatted.isEmpty()) formatted.append(QLatin1Char(':'));
            formatted.append(value.mid(i, 2));
        }
        value = formatted;
    }
    const QStringList parts = value.split(QLatin1Char(':'));
    if (parts.size() != 6) return {};
    static const QRegularExpression octet(QStringLiteral("^[0-9a-f]{2}$"));
    for (const QString &part : parts) {
        if (!octet.match(part).hasMatch()) return {};
    }
    return value;
}

bool isValidBluetoothAddress(const QString &normalized)
{
    if (normalized.isEmpty()) return false;
    return normalizeBluetoothAddress(normalized) == normalized;
}

QStringList normalizeBluetoothAddressList(const QStringList &raw)
{
    QStringList out;
    for (const QString &item : raw) {
        const QString address = normalizeBluetoothAddress(item);
        if (!address.isEmpty() && !out.contains(address)) out.append(address);
    }
    return out;
}

bool bluetoothAddressInList(const QString &address, const QStringList &normalizedList)
{
    const QString normalized = normalizeBluetoothAddress(address);
    return !normalized.isEmpty() && normalizedList.contains(normalized);
}

QString bluetoothProfileName(const QString &uuid)
{
    QString value = uuid.trimmed().toLower();
    if (value.isEmpty()) return {};
    QString key;
    static const QRegularExpression shortUuid(QStringLiteral("^[0-9a-f]{4}$"));
    if (shortUuid.match(value).hasMatch()) {
        key = value;
    } else {
        static const QRegularExpression fullUuid(
            QStringLiteral("^0000([0-9a-f]{4})-0000-1000-8000-00805f9b34fb$"));
        const QRegularExpressionMatch match = fullUuid.match(value);
        if (match.hasMatch()) key = match.captured(1);
    }
    if (key.isEmpty()) return {};
    return profileNames().value(key);
}

QString bluetoothErrorText(const QString &errorName, const QString &errorMessage,
                           const QString &fallback)
{
    const QString fallbackText = fallback.isEmpty()
        ? QStringLiteral("蓝牙操作失败") : fallback;
    if (errorName.isEmpty()) return fallbackText;

    if (errorName == QLatin1String("org.bluez.Error.AlreadyExists"))
        return QStringLiteral("设备已经配对");
    if (errorName == QLatin1String("org.bluez.Error.AuthenticationCanceled"))
        return QStringLiteral("配对已取消");
    if (errorName == QLatin1String("org.bluez.Error.AuthenticationFailed"))
        return QStringLiteral("配对认证失败");
    if (errorName == QLatin1String("org.bluez.Error.AuthenticationRejected"))
        return QStringLiteral("配对被拒绝");
    if (errorName == QLatin1String("org.bluez.Error.AuthenticationTimeout"))
        return QStringLiteral("配对超时");
    if (errorName == QLatin1String("org.bluez.Error.ConnectionAttemptFailed"))
        return QStringLiteral("无法连接设备");
    if (errorName == QLatin1String("org.bluez.Error.NotReady"))
        return QStringLiteral("蓝牙适配器未就绪");
    if (errorName == QLatin1String("org.bluez.Error.NotAvailable"))
        return QStringLiteral("蓝牙操作不可用");
    if (errorName == QLatin1String("org.bluez.Error.InProgress"))
        return QStringLiteral("操作正在进行中");
    if (errorName == QLatin1String("org.bluez.Error.NotSupported"))
        return QStringLiteral("设备不支持该操作");
    if (errorName == QLatin1String("org.bluez.Error.InvalidArguments"))
        return QStringLiteral("参数无效");
    if (errorName == QLatin1String("org.bluez.Error.DoesNotExist"))
        return QStringLiteral("未找到该蓝牙设备");
    if (errorName == QLatin1String("org.bluez.Error.NotAuthorized"))
        return QStringLiteral("没有蓝牙操作权限");
    if (errorName == QLatin1String("org.freedesktop.DBus.Error.AccessDenied")
        || errorName.endsWith(QLatin1String("AccessDenied"))
        || errorName.endsWith(QLatin1String("NotAuthorized")))
        return QStringLiteral("权限不足：当前用户无权执行该蓝牙操作");
    if (errorName == QLatin1String("org.freedesktop.DBus.Error.ServiceUnknown")
        || errorName == QLatin1String("org.freedesktop.DBus.Error.NameHasNoOwner"))
        return QStringLiteral("BlueZ 服务不可用");
    if (errorName == QLatin1String("org.freedesktop.DBus.Error.NoReply"))
        return QStringLiteral("蓝牙服务没有响应");
    if (errorName == QLatin1String("org.freedesktop.DBus.Error.TimedOut")
        || errorName == QLatin1String("org.freedesktop.DBus.Error.Timeout"))
        return QStringLiteral("蓝牙操作超时");
    if (errorName == QLatin1String("org.bluez.Error.Failed")) {
        if (errorMessage.contains(QStringLiteral("No agent"), Qt::CaseInsensitive))
            return QStringLiteral("配对助手不可用");
        if (errorMessage.contains(QStringLiteral("not available"), Qt::CaseInsensitive)
            || errorMessage.contains(QStringLiteral("not connected"), Qt::CaseInsensitive))
            return QStringLiteral("设备当前不可用");
        return QStringLiteral("蓝牙操作失败");
    }
    return fallbackText;
}

void BlueZModel::clear()
{
    adapters_.clear();
    devices_.clear();
}

void BlueZModel::applyManagedObjects(const QVariantMap &objects)
{
    adapters_.clear();
    devices_.clear();
    for (auto it = objects.cbegin(); it != objects.cend(); ++it)
        applyInterfaceMap(it.key(), it.value().toMap(), true);
}

void BlueZModel::applyInterfacesAdded(const QString &path, const QVariantMap &interfaces)
{
    applyInterfaceMap(path, interfaces, false);
}

void BlueZModel::applyInterfaceMap(const QString &path, const QVariantMap &interfaces,
                                   bool replace)
{
    const QVariant adapterProps = interfaces.value(QStringLiteral("org.bluez.Adapter1"));
    if (adapterProps.isValid()) {
        if (replace || !adapters_.contains(path)) {
            BlueZAdapter adapter;
            adapter.path = path;
            adapters_.insert(path, adapter);
        }
        applyAdapterProperties(adapters_[path], adapterProps.toMap());
    }
    const QVariant deviceProps = interfaces.value(QStringLiteral("org.bluez.Device1"));
    if (deviceProps.isValid()) {
        if (replace || !devices_.contains(path)) {
            BlueZDevice device;
            device.path = path;
            device.address = addressFromDevicePath(path);
            devices_.insert(path, device);
        }
        applyDeviceProperties(devices_[path], deviceProps.toMap());
    }
}

void BlueZModel::applyAdapterProperties(BlueZAdapter &adapter, const QVariantMap &props)
{
    if (props.contains(QStringLiteral("Address")))
        adapter.address = props.value(QStringLiteral("Address")).toString();
    if (props.contains(QStringLiteral("Name")))
        adapter.name = props.value(QStringLiteral("Name")).toString();
    if (props.contains(QStringLiteral("Alias")))
        adapter.alias = props.value(QStringLiteral("Alias")).toString();
    if (props.contains(QStringLiteral("Powered")))
        adapter.powered = props.value(QStringLiteral("Powered")).toBool();
    if (props.contains(QStringLiteral("Discovering")))
        adapter.discovering = props.value(QStringLiteral("Discovering")).toBool();
}

void BlueZModel::applyDeviceProperties(BlueZDevice &device, const QVariantMap &props)
{
    if (props.contains(QStringLiteral("Address"))) {
        const QString address = normalizeBluetoothAddress(
            props.value(QStringLiteral("Address")).toString());
        if (!address.isEmpty()) device.address = address;
    }
    if (props.contains(QStringLiteral("Adapter")))
        device.adapterPath = objectPathString(props.value(QStringLiteral("Adapter")));
    if (props.contains(QStringLiteral("Name")))
        device.name = props.value(QStringLiteral("Name")).toString();
    if (props.contains(QStringLiteral("Alias")))
        device.alias = props.value(QStringLiteral("Alias")).toString();
    if (props.contains(QStringLiteral("Icon")))
        device.icon = props.value(QStringLiteral("Icon")).toString();
    if (props.contains(QStringLiteral("Paired")))
        device.paired = props.value(QStringLiteral("Paired")).toBool();
    if (props.contains(QStringLiteral("Connected")))
        device.connected = props.value(QStringLiteral("Connected")).toBool();
    if (props.contains(QStringLiteral("Trusted")))
        device.trusted = props.value(QStringLiteral("Trusted")).toBool();
    if (props.contains(QStringLiteral("UUIDs")))
        device.uuids = variantToStringList(props.value(QStringLiteral("UUIDs")));
    if (props.contains(QStringLiteral("RSSI"))) {
        device.hasRssi = true;
        device.rssi = props.value(QStringLiteral("RSSI")).toInt();
    }
}

void BlueZModel::applyInterfacesRemoved(const QString &path, const QStringList &interfaces)
{
    if (interfaces.contains(QStringLiteral("org.bluez.Device1")))
        devices_.remove(path);
    if (interfaces.contains(QStringLiteral("org.bluez.Adapter1"))) {
        adapters_.remove(path);
        for (auto it = devices_.begin(); it != devices_.end();) {
            if (it->adapterPath == path || it->path.startsWith(path + QLatin1Char('/')))
                it = devices_.erase(it);
            else
                ++it;
        }
    }
}

void BlueZModel::applyPropertiesChanged(const QString &path, const QString &interfaceName,
                                        const QVariantMap &changed,
                                        const QStringList &invalidated)
{
    if (interfaceName == QLatin1String("org.bluez.Adapter1")) {
        if (!adapters_.contains(path)) {
            BlueZAdapter adapter;
            adapter.path = path;
            adapters_.insert(path, adapter);
        }
        applyAdapterProperties(adapters_[path], changed);
        if (!invalidated.isEmpty()) {
            if (invalidated.contains(QStringLiteral("Powered")))
                adapters_[path].powered = false;
            if (invalidated.contains(QStringLiteral("Discovering")))
                adapters_[path].discovering = false;
        }
        return;
    }
    if (interfaceName == QLatin1String("org.bluez.Device1")) {
        if (!devices_.contains(path)) {
            BlueZDevice device;
            device.path = path;
            device.address = addressFromDevicePath(path);
            devices_.insert(path, device);
        }
        applyDeviceProperties(devices_[path], changed);
        if (!invalidated.isEmpty()) {
            BlueZDevice &device = devices_[path];
            if (invalidated.contains(QStringLiteral("Paired"))) device.paired = false;
            if (invalidated.contains(QStringLiteral("Connected"))) device.connected = false;
            if (invalidated.contains(QStringLiteral("Trusted"))) device.trusted = false;
            if (invalidated.contains(QStringLiteral("UUIDs"))) device.uuids.clear();
            if (invalidated.contains(QStringLiteral("Alias"))) device.alias.clear();
            if (invalidated.contains(QStringLiteral("Name"))) device.name.clear();
        }
    }
}

QList<BlueZAdapter> BlueZModel::adapters() const
{
    QList<BlueZAdapter> list = adapters_.values();
    std::sort(list.begin(), list.end(), [](const BlueZAdapter &a, const BlueZAdapter &b) {
        return a.path < b.path;
    });
    return list;
}

QList<BlueZDevice> BlueZModel::devices() const
{
    QList<BlueZDevice> list = devices_.values();
    std::sort(list.begin(), list.end(), [](const BlueZDevice &a, const BlueZDevice &b) {
        if (a.connected != b.connected) return a.connected;
        if (a.paired != b.paired) return a.paired;
        const QString nameA = a.displayName().toLower();
        const QString nameB = b.displayName().toLower();
        if (nameA != nameB) return nameA < nameB;
        return a.address < b.address;
    });
    return list;
}

bool BlueZModel::anyAdapterPowered() const
{
    for (const BlueZAdapter &adapter : adapters_) {
        if (adapter.powered) return true;
    }
    return false;
}

bool BlueZModel::anyAdapterDiscovering() const
{
    for (const BlueZAdapter &adapter : adapters_) {
        if (adapter.discovering) return true;
    }
    return false;
}

QString BlueZModel::firstAdapterPath() const
{
    const QList<BlueZAdapter> list = adapters();
    return list.isEmpty() ? QString() : list.first().path;
}

QString BlueZModel::adapterPathForDevice(const QString &address) const
{
    bool found = false;
    const BlueZDevice device = deviceByAddress(address, &found);
    if (found && !device.adapterPath.isEmpty()) return device.adapterPath;
    return firstAdapterPath();
}

bool BlueZModel::isPaired(const QString &address) const
{
    bool found = false;
    const BlueZDevice device = deviceByAddress(address, &found);
    return found && device.paired;
}

bool BlueZModel::isKnown(const QString &address) const
{
    bool found = false;
    deviceByAddress(address, &found);
    return found;
}

BlueZDevice BlueZModel::deviceByAddress(const QString &address, bool *found) const
{
    if (found) *found = false;
    const QString normalized = normalizeBluetoothAddress(address);
    if (normalized.isEmpty()) return {};
    for (auto it = devices_.cbegin(); it != devices_.cend(); ++it) {
        if (it->address == normalized) {
            if (found) *found = true;
            return it.value();
        }
    }
    return {};
}

void BlueZModel::setDevicePaired(const QString &address, bool paired)
{
    const QString normalized = normalizeBluetoothAddress(address);
    if (normalized.isEmpty()) return;
    for (auto it = devices_.begin(); it != devices_.end(); ++it) {
        if (it->address == normalized) {
            it->paired = paired;
            return;
        }
    }
}

QString bluetoothAddressFromDevicePath(const QString &path)
{
    const int marker = path.lastIndexOf(QStringLiteral("dev_"));
    if (marker < 0) return {};
    QString suffix = path.mid(marker + 4);
    const int slash = suffix.indexOf(QLatin1Char('/'));
    if (slash >= 0) suffix = suffix.left(slash);
    suffix.replace(QLatin1Char('_'), QLatin1Char(':'));
    return normalizeBluetoothAddress(suffix);
}

QString BlueZModel::addressFromDevicePath(const QString &path)
{
    return bluetoothAddressFromDevicePath(path);
}
