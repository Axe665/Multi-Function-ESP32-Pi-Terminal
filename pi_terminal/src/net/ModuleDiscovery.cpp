#include "net/ModuleDiscovery.h"

#include <QBluetoothDeviceDiscoveryAgent>
#include <QBluetoothDeviceInfo>
#include <QDebug>
#include <QHostAddress>
#include <QRegularExpression>
#include <QTimer>
#include <QUdpSocket>

#include <QtEndian>

namespace {

constexpr int kBleTimeoutMs = 10000;
constexpr int kMdnsTimeoutMs = 3000;
constexpr int kMdnsQueryIntervalMs = 900;
constexpr int kMdnsMaxQueries = 3;
constexpr quint16 kMdnsPort = 5353;
constexpr auto kMdnsGroup = "224.0.0.251";
constexpr auto kServiceName = "_orpi-module._tcp.local";

QString uidFromText(const QString &text)
{
    static const QRegularExpression pattern(QStringLiteral("([0-9a-fA-F]{32})"));
    const auto match = pattern.match(text);
    return match.hasMatch() ? match.captured(1).toLower() : QString();
}

// DNS 名字解码：处理压缩指针（0xC0）与普通 label。失败返回空串。
QString readDnsName(const QByteArray &packet, int *offset)
{
    if (!offset) return {};
    int position = *offset;
    QStringList labels;
    int jumps = 0;
    while (position >= 0 && position < packet.size()) {
        const quint8 length = quint8(packet.at(position));
        if (length == 0) {
            position += 1;
            break;
        }
        if ((length & 0xC0) == 0xC0) {
            if (position + 1 >= packet.size()) return {};
            if (++jumps > 8) return {};
            const int target = ((length & 0x3F) << 8) | quint8(packet.at(position + 1));
            if (jumps == 1) *offset = position + 2;
            position = target;
            continue;
        }
        if (position + 1 + length > packet.size()) return {};
        labels.append(QString::fromUtf8(packet.mid(position + 1, length)));
        position += 1 + length;
    }
    if (jumps == 0) *offset = position;
    return labels.join(QLatin1Char('.'));
}

// TXT rdata：若干 length-prefixed 字符串，形如 key=value。
QStringList parseTxt(const QByteArray &rdata)
{
    QStringList out;
    int position = 0;
    while (position < rdata.size()) {
        const quint8 length = quint8(rdata.at(position++));
        if (length == 0) continue;
        if (position + length > rdata.size()) break;
        out.append(QString::fromUtf8(rdata.mid(position, length)));
        position += length;
    }
    return out;
}

QString txtValue(const QStringList &entries, const QString &key)
{
    for (const QString &entry : entries) {
        const int separator = entry.indexOf(QLatin1Char('='));
        if (separator <= 0) continue;
        if (entry.left(separator).trimmed().toLower() == key)
            return entry.mid(separator + 1).trimmed();
    }
    return {};
}

}  // namespace

ModuleDiscovery::ModuleDiscovery(QObject *parent) : QObject(parent) {}

ModuleDiscovery::~ModuleDiscovery() { stop(); }

void ModuleDiscovery::reset()
{
    wanted_.clear();
    reported_.clear();
    txtByInstance_.clear();
    addressByInstance_.clear();
    mdnsQueryCount_ = 0;
    bleDone_ = false;
    mdnsDone_ = false;
    finishedEmitted_ = false;
    running_ = false;
    delete ble_;
    ble_ = nullptr;
    if (mdns_) {
        mdns_->close();
        delete mdns_;
        mdns_ = nullptr;
    }
    delete bleTimeout_;
    bleTimeout_ = nullptr;
    delete mdnsTimeout_;
    mdnsTimeout_ = nullptr;
    delete mdnsQueryTimer_;
    mdnsQueryTimer_ = nullptr;
}

void ModuleDiscovery::start(const QSet<QString> &wantedUids)
{
    stop();
    reset();
    running_ = true;
    // 只保留格式合法的 32 hex，避免把空/坏 uid 带进匹配。
    for (const QString &uid : wantedUids) {
        static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{32}$"));
        if (pattern.match(uid).hasMatch()) wanted_.insert(uid);
    }
    if (wanted_.isEmpty()) {
        // 没有要等的设备：立刻结束，不启动扫描（省电，也避免无谓的 BLE 权限提示）。
        running_ = false;
        emit finished();
        return;
    }
    startBle();
    startMdns();
}

void ModuleDiscovery::stop()
{
    running_ = false;
    if (ble_) {
        if (ble_->isActive()) ble_->stop();
        delete ble_;
        ble_ = nullptr;
    }
    if (mdns_) {
        mdns_->close();
        delete mdns_;
        mdns_ = nullptr;
    }
    delete bleTimeout_;
    bleTimeout_ = nullptr;
    delete mdnsTimeout_;
    mdnsTimeout_ = nullptr;
    delete mdnsQueryTimer_;
    mdnsQueryTimer_ = nullptr;
    txtByInstance_.clear();
    addressByInstance_.clear();
}

void ModuleDiscovery::startBle()
{
    ble_ = new QBluetoothDeviceDiscoveryAgent(this);
    ble_->setLowEnergyDiscoveryTimeout(kBleTimeoutMs);
    connect(ble_, &QBluetoothDeviceDiscoveryAgent::deviceDiscovered, this,
            [this](const QBluetoothDeviceInfo &info) { onBleDevice(info); });
    // errorOccurred 不让整次发现失败：蓝牙不可用（无适配器/权限）时 mDNS 仍可工作。
    connect(ble_, &QBluetoothDeviceDiscoveryAgent::errorOccurred, this,
            [this](QBluetoothDeviceDiscoveryAgent::Error) {
                qWarning("module discovery: BLE unavailable: %s", qPrintable(ble_->errorString()));
            });
    connect(ble_, &QBluetoothDeviceDiscoveryAgent::finished, this, [this] {
        bleDone_ = true;
        finishIfDone();
    });
    bleTimeout_ = new QTimer(this);
    bleTimeout_->setSingleShot(true);
    bleTimeout_->setInterval(kBleTimeoutMs + 1000);  // 兜底：agent 不结束也要收尾
    connect(bleTimeout_, &QTimer::timeout, this, [this] {
        if (!bleDone_) {
            if (ble_ && ble_->isActive()) ble_->stop();
            bleDone_ = true;
            finishIfDone();
        }
    });
    ble_->start(QBluetoothDeviceDiscoveryAgent::LowEnergyMethod);
    bleTimeout_->start();
}

void ModuleDiscovery::onBleDevice(const QBluetoothDeviceInfo &info)
{
    if (!running_) return;
    QString uid;
    // 1) 广播名里带 uid 前缀（`orpi-<uid>` / 任意含 32 hex 的名字）。
    uid = uidFromText(info.name());
    // 2) 厂商数据：取所有 manufacturer id 的原始字节，转小写 hex 后找 32 hex。
    if (uid.isEmpty()) {
        for (quint16 id : info.manufacturerIds()) {
            const QByteArray data = info.manufacturerData(id);
            if (data.size() >= 16) {
                uid = uidFromText(QString::fromLatin1(data.toHex()));
                if (!uid.isEmpty()) break;
            }
        }
    }
    if (uid.isEmpty() || !wanted_.contains(uid)) return;
    // BLE 广播没有 module_id（设计 §3.2 的 mid 在 mDNS TXT 里）：传 0 表示未知，
    // 调用方按 uid 匹配已绑定记录里的 module_id。
    report(uid, 0, info.address().toString(), QStringLiteral("ble"));
}

void ModuleDiscovery::startMdns()
{
    // 先试 5353（能收到组播响应）；被 avahi 占用时用临时端口发查询，
    // 对端仍可能单播回包；两种都失败就静默等超时。
    mdns_ = new QUdpSocket(this);
    bool bound = mdns_->bind(QHostAddress::AnyIPv4, kMdnsPort,
                             QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint);
    if (!bound) bound = mdns_->bind(QHostAddress::AnyIPv4, 0);
    if (!bound) {
        qInfo("module discovery: mDNS socket unavailable; LAN scan skipped");
        mdnsDone_ = true;
        finishIfDone();
        return;
    }
    if (mdns_->localPort() == kMdnsPort)
        mdns_->joinMulticastGroup(QHostAddress(QString::fromLatin1(kMdnsGroup)));
    connect(mdns_, &QUdpSocket::readyRead, this, &ModuleDiscovery::onMdnsReadyRead);

    mdnsQueryTimer_ = new QTimer(this);
    mdnsQueryTimer_->setInterval(kMdnsQueryIntervalMs);
    connect(mdnsQueryTimer_, &QTimer::timeout, this, [this] {
        if (mdnsQueryCount_ >= kMdnsMaxQueries) {
            mdnsQueryTimer_->stop();
            return;
        }
        sendMdnsQuery();
    });
    mdnsTimeout_ = new QTimer(this);
    mdnsTimeout_->setSingleShot(true);
    mdnsTimeout_->setInterval(kMdnsTimeoutMs);
    connect(mdnsTimeout_, &QTimer::timeout, this, [this] {
        if (mdnsQueryTimer_) mdnsQueryTimer_->stop();
        mdnsDone_ = true;
        finishIfDone();
    });
    sendMdnsQuery();
    mdnsQueryTimer_->start();
    mdnsTimeout_->start();
}

void ModuleDiscovery::sendMdnsQuery()
{
    if (!mdns_ || mdnsQueryCount_ >= kMdnsMaxQueries) return;
    ++mdnsQueryCount_;
    QByteArray packet(12, '\0');
    // flags=0（标准查询）、QDCOUNT=1，其余计数 0。
    packet[5] = 0x01;
    packet.append(char(10));
    packet.append("_orpi-module");
    packet.append(char(4));
    packet.append("_tcp");
    packet.append(char(5));
    packet.append("local");
    packet.append(char(0));
    const quint16 type = qToBigEndian<quint16>(12);   // PTR
    const quint16 qclass = qToBigEndian<quint16>(1);  // IN
    packet.append(reinterpret_cast<const char *>(&type), 2);
    packet.append(reinterpret_cast<const char *>(&qclass), 2);
    mdns_->writeDatagram(packet, QHostAddress(QString::fromLatin1(kMdnsGroup)), kMdnsPort);
}

void ModuleDiscovery::onMdnsReadyRead()
{
    while (mdns_ && mdns_->hasPendingDatagrams()) {
        QByteArray buffer;
        buffer.resize(int(mdns_->pendingDatagramSize()));
        if (buffer.isEmpty()) break;
        mdns_->readDatagram(buffer.data(), buffer.size());
        handleMdnsPacket(buffer);
    }
}

void ModuleDiscovery::handleMdnsPacket(const QByteArray &packet)
{
    if (packet.size() < 12 || !running_) return;
    const quint16 questions = qFromBigEndian<quint16>(
        reinterpret_cast<const uchar *>(packet.constData() + 4));
    const quint16 answers = qFromBigEndian<quint16>(
        reinterpret_cast<const uchar *>(packet.constData() + 6));
    const quint16 authorities = qFromBigEndian<quint16>(
        reinterpret_cast<const uchar *>(packet.constData() + 8));
    const quint16 additionals = qFromBigEndian<quint16>(
        reinterpret_cast<const uchar *>(packet.constData() + 10));
    int offset = 12;
    for (int index = 0; index < questions; ++index) {
        if (offset >= packet.size()) return;
        readDnsName(packet, &offset);  // question name
        offset += 4;                   // type + class
    }
    const int records = answers + authorities + additionals;
    for (int index = 0; index < records; ++index) {
        if (offset >= packet.size()) return;
        const QString name = readDnsName(packet, &offset);
        if (name.isEmpty() || offset + 10 > packet.size()) return;
        const quint16 type = qFromBigEndian<quint16>(
            reinterpret_cast<const uchar *>(packet.constData() + offset));
        const quint16 length = qFromBigEndian<quint16>(
            reinterpret_cast<const uchar *>(packet.constData() + offset + 8));
        offset += 10;
        if (length > packet.size() - offset) return;
        const QByteArray rdata = packet.mid(offset, length);
        offset += length;
        if (type == 33 && rdata.size() >= 7) {  // SRV: prio, weight, port, target
            const quint16 port = qFromBigEndian<quint16>(
                reinterpret_cast<const uchar *>(rdata.constData() + 4));
            int nameOffset = 6;
            const QString target = readDnsName(rdata, &nameOffset);
            if (!target.isEmpty())
                addressByInstance_.insert(name, QStringLiteral("%1:%2").arg(target).arg(port));
        } else if (type == 16) {  // TXT
            const QStringList entries = parseTxt(rdata);
            if (!entries.isEmpty()) txtByInstance_.insert(name, entries);
        }
    }
    // 汇总：TXT 里有 uid 且属于 wanted 的实例才上报。
    for (auto it = txtByInstance_.constBegin(); it != txtByInstance_.constEnd(); ++it) {
        const QString uid = txtValue(it.value(), QStringLiteral("uid")).toLower();
        if (uid.isEmpty() || !wanted_.contains(uid)) continue;
        const int moduleId = txtValue(it.value(), QStringLiteral("mid")).toInt();
        const QString address = addressByInstance_.value(it.key());
        report(uid, moduleId, address, QStringLiteral("mdns"));
    }
}

void ModuleDiscovery::report(const QString &deviceUid, int moduleId, const QString &address,
                             const QString &transport)
{
    if (!running_ || reported_.contains(deviceUid)) return;
    reported_.insert(deviceUid);
    emit found(deviceUid, moduleId, address, transport);
}

void ModuleDiscovery::finishIfDone()
{
    if (!running_ || finishedEmitted_ || !bleDone_ || !mdnsDone_) return;
    finishedEmitted_ = true;
    running_ = false;
    if (bleTimeout_) bleTimeout_->stop();
    if (mdnsTimeout_) mdnsTimeout_->stop();
    if (mdnsQueryTimer_) mdnsQueryTimer_->stop();
    emit finished();
}
