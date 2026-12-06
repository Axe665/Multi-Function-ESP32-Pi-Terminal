#include "hypervisor/MqttClient.h"
#include "hypervisor/TlsRevocation.h"

#include "hypervisor/HypervisorIdentity.h"

#include <QDir>
#include <QFile>
#include <QHostAddress>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslSocket>
#include <QTimer>
#include <QUuid>

namespace {

// 边 CA 签发的客户端证书是 EC P-256（security.issue 里 generate_private_key(EC)），
// 而 QSslKey 默认按 RSA 解，拿到 EC 私钥会报 "expecting an rsa key"。
// 先按 RSA 试，失败再按 EC。
static QSslKey loadAnyPrivateKey(const QByteArray &pem)
{
    QSslKey key(pem, QSsl::Rsa, QSsl::Pem, QSsl::PrivateKey);
    if (key.isNull()) key = QSslKey(pem, QSsl::Ec, QSsl::Pem, QSsl::PrivateKey);
    return key;
}
constexpr int kMaxQueue = 200;

// 方案 §5.8：明文只允许连本机（单测/本机联调用假 broker）；回环地址之外的
// host 一律不降级，避免环境变量/配置注入把遥测链路变成明文。
bool isLoopbackHost(const QString &host)
{
    if (host.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0) return true;
    QHostAddress address;
    return address.setAddress(host) && address.isLoopback();
}
}

MqttClient::MqttClient(QObject *parent) : QObject(parent)
{
    keepAliveTimer_ = new QTimer(this);
    keepAliveTimer_->setSingleShot(false);
    connect(keepAliveTimer_, &QTimer::timeout, this, &MqttClient::onKeepAlive);
}

MqttClient::~MqttClient()
{
    disconnectFromBroker();
}

QByteArray MqttClient::encodeRemainingLength(int length)
{
    QByteArray out;
    do {
        quint8 byte = static_cast<quint8>(length % 128);
        length /= 128;
        if (length > 0) byte |= 0x80;
        out.append(static_cast<char>(byte));
    } while (length > 0);
    return out;
}

int MqttClient::decodeRemainingLength(const QByteArray &data, int *offset)
{
    int value = 0;
    int multiplier = 1;
    int index = offset ? *offset : 0;
    for (int i = 0; i < 4 && index < data.size(); ++i) {
        const quint8 byte = static_cast<quint8>(data.at(index++));
        value += (byte & 0x7F) * multiplier;
        if ((byte & 0x80) == 0) {
            if (offset) *offset = index;
            return value;
        }
        multiplier *= 128;
    }
    return -1;
}

QByteArray MqttClient::encodeConnect(const QString &clientId, int keepAliveSeconds,
                                     bool cleanSession)
{
    const QByteArray id = clientId.toUtf8();
    QByteArray payload;
    payload.append(static_cast<char>((id.size() >> 8) & 0xFF));
    payload.append(static_cast<char>(id.size() & 0xFF));
    payload.append(id);
    QByteArray variable;
    variable.append(QByteArrayLiteral("\x00\x04MQTT"));
    variable.append(static_cast<char>(0x04));  // protocol level 3.1.1
    variable.append(static_cast<char>(cleanSession ? 0x02 : 0x00));
    variable.append(static_cast<char>((keepAliveSeconds >> 8) & 0xFF));
    variable.append(static_cast<char>(keepAliveSeconds & 0xFF));
    const QByteArray body = variable + payload;
    QByteArray frame;
    frame.append(static_cast<char>(0x10));
    frame.append(encodeRemainingLength(body.size()));
    frame.append(body);
    return frame;
}

QByteArray MqttClient::encodePublish(const QString &topic, const QByteArray &payload,
                                     quint16 packetId, int qos, bool retain)
{
    const QByteArray name = topic.toUtf8();
    QByteArray body;
    body.append(static_cast<char>((name.size() >> 8) & 0xFF));
    body.append(static_cast<char>(name.size() & 0xFF));
    body.append(name);
    if (qos > 0) {
        body.append(static_cast<char>((packetId >> 8) & 0xFF));
        body.append(static_cast<char>(packetId & 0xFF));
    }
    body.append(payload);
    QByteArray frame;
    frame.append(static_cast<char>(0x30 | (qos << 1) | (retain ? 0x01 : 0x00)));
    frame.append(encodeRemainingLength(body.size()));
    frame.append(body);
    return frame;
}

QByteArray MqttClient::encodeSubscribe(const QString &topic, quint16 packetId)
{
    const QByteArray name = topic.toUtf8();
    QByteArray body;
    body.append(static_cast<char>((packetId >> 8) & 0xFF));
    body.append(static_cast<char>(packetId & 0xFF));
    body.append(static_cast<char>((name.size() >> 8) & 0xFF));
    body.append(static_cast<char>(name.size() & 0xFF));
    body.append(name);
    body.append(static_cast<char>(0x01));   // requested QoS 1
    QByteArray frame;
    frame.append(static_cast<char>(0x82));  // SUBSCRIBE
    frame.append(encodeRemainingLength(body.size()));
    frame.append(body);
    return frame;
}

QByteArray MqttClient::encodePuback(quint16 packetId)
{
    QByteArray frame;
    frame.append(static_cast<char>(0x40));
    frame.append(static_cast<char>(0x02));
    frame.append(static_cast<char>((packetId >> 8) & 0xFF));
    frame.append(static_cast<char>(packetId & 0xFF));
    return frame;
}

bool MqttClient::decodePublishFrame(const QByteArray &body, quint8 header, QString *topic,
                                    QByteArray *payload, quint16 *packetId, int *qos)
{
    if (body.size() < 2) return false;
    const int topicLen = (static_cast<quint8>(body.at(0)) << 8)
                         | static_cast<quint8>(body.at(1));
    if (topicLen <= 0 || body.size() < 2 + topicLen) return false;
    int offset = 2 + topicLen;
    const int level = (header >> 1) & 0x03;
    quint16 id = 0;
    if (level > 0) {
        if (body.size() < offset + 2) return false;
        id = static_cast<quint16>((static_cast<quint8>(body.at(offset)) << 8)
                                  | static_cast<quint8>(body.at(offset + 1)));
        offset += 2;
    }
    if (topic) *topic = QString::fromUtf8(body.mid(2, topicLen));
    if (payload) *payload = body.mid(offset);
    if (packetId) *packetId = id;
    if (qos) *qos = level;
    return true;
}

QByteArray MqttClient::encodePing()
{
    return QByteArrayLiteral("\xC0\x00");
}

QByteArray MqttClient::encodeDisconnect()
{
    return QByteArrayLiteral("\xE0\x00");
}

bool MqttClient::connecting() const
{
    return socket_ != nullptr && socket_->state() != QAbstractSocket::UnconnectedState;
}

void MqttClient::connectToBroker()
{
    // 排查边链路时必须能看到「到底连的是谁」：systemd 单元、环境变量、
    // 命令行三处都可能改 host，只凭 errorString 无法区分。
    qInfo("mqtt connect: host=%s port=%u tls=%d ca=%s cert=%s key=%s",
          qPrintable(config_.host), unsigned(config_.port), int(config_.useTls),
          qPrintable(config_.caFile), qPrintable(config_.certFile), qPrintable(config_.keyFile));
    if (!configured()) {
        emit errorOccurred(QStringLiteral("mqtt broker not configured"));
        return;
    }
    // 方案 §8.4/§5.8：TLS 链路要么有证书 pin，要么有显式配置的边 CA；
    // 两者都没有时拒绝连接（不再静默退回系统 CA —— 那等于没有固定信任根）。
    if (config_.useTls && config_.certificatePin.trimmed().isEmpty()
        && config_.caFile.isEmpty()) {
        emit errorOccurred(QStringLiteral("certificate_trust_not_configured"));
        return;
    }
    // 方案 §5.8：明文只允许本机 broker。远程地址即便调用方把 useTls 设为
    // false（例如环境变量误用）也拒绝，避免遥测/建议链路被降级为明文。
    if (!config_.useTls && !isLoopbackHost(config_.host)) {
        emit errorOccurred(QStringLiteral("mqtt_plaintext_refused"));
        return;
    }
    // 证书已吊销：不再无限重连，先让用户重新配对（setConfig 会清掉这个标记）。
    if (revoked_) {
        emit errorOccurred(QStringLiteral("certificate_revoked"));
        return;
    }
    disconnectFromBroker();
    socket_ = new QSslSocket(this);
    connect(socket_, &QSslSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
        emit errorOccurred(socket_ ? socket_->errorString() : QStringLiteral("mqtt error"));
    });
    connect(socket_, &QSslSocket::disconnected, this, [this] {
        ready_ = false;
        emit closed();
    });
    connect(socket_, &QSslSocket::readyRead, this, &MqttClient::onReadyRead);
    // 握手失败时 socket 的 errorString 往往只有 "Connection refused" 之类，
    // 看不到真实原因（证书没发出去 / 协议版本被拒 / CA 不匹配）。
    // 把 sslErrors 原样打出来，否则只能在 broker 侧看 "unexpected eof"。
    connect(socket_, &QSslSocket::sslErrors, this, [](const QList<QSslError> &errors) {
        for (const QSslError &error : errors)
            qWarning("mqtt tls error: %s", qPrintable(error.errorString()));
    });
    if (config_.useTls) {
        QSslConfiguration ssl = socket_->sslConfiguration();
        // 与 mosquitto 协商 TLS 1.2+：强制 1.3 会在部分 broker/OpenSSL 组合上
    // 报 "tlsv1 alert decrypt error"（Pi 实测）。1.2OrLater 仍优先 1.3。
    ssl.setProtocol(QSsl::TlsV1_2OrLater);
        if (!config_.caFile.isEmpty()) {
            QFile file(config_.caFile);
            if (file.open(QIODevice::ReadOnly)) {
                const QList<QSslCertificate> cas =
                    QSslCertificate::fromData(file.readAll(), QSsl::Pem);
                if (!cas.isEmpty()) ssl.setCaCertificates(cas);
            }
        }
        if (!config_.certFile.isEmpty() && !config_.keyFile.isEmpty()) {
            QFile certFile(config_.certFile);
            QFile keyFile(config_.keyFile);
            if (certFile.open(QIODevice::ReadOnly) && keyFile.open(QIODevice::ReadOnly)) {
                const QList<QSslCertificate> chain =
                    QSslCertificate::fromData(certFile.readAll(), QSsl::Pem);
                const QSslKey key = loadAnyPrivateKey(keyFile.readAll());
                if (!chain.isEmpty()) ssl.setLocalCertificateChain(chain);
                if (!key.isNull()) ssl.setPrivateKey(key);
            }
        }
        socket_->setSslConfiguration(ssl);
        connect(socket_, &QSslSocket::encrypted, this, [this] {
            qInfo("mqtt tls established: %s %s",
                  qPrintable(socket_->sessionProtocol() == QSsl::TlsV1_3 ? "TLS1.3" : "TLS1.2"),
                  qPrintable(socket_->peerCertificate().subjectInfo(QSslCertificate::CommonName).value(0)));
            // 方案 §8.4：证书固定；配置了 pin 就必须匹配，不匹配直接断开。
            // pin 为空时仅当显式配置了 caFile 才允许退回 CA 校验（connectToBroker
            // 已拒绝「pin 与 CA 都缺」的配置）。
            const QString pin = config_.certificatePin.trimmed();
            if (!pin.isEmpty()
                && !hypervisor::DeviceIdentity::certificateMatchesPin(
                       socket_->peerCertificate(), pin)) {
                emit errorOccurred(QStringLiteral("certificate_pin_mismatch"));
                socket_->abort();
                return;
            }
            // 方案 §11.1：吊销检查（序号清单；见 core/TlsRevocation.h）。
            if (security::TlsRevocation::isRevoked(socket_->peerCertificate())) {
                emit errorOccurred(QStringLiteral("certificate_revoked"));
                socket_->abort();
                return;
            }
            onConnected();
        });
        socket_->connectToHostEncrypted(config_.host, config_.port);
    } else {
        connect(socket_, &QSslSocket::connected, this, &MqttClient::onConnected);
        socket_->connectToHost(config_.host, config_.port);
    }
}

void MqttClient::onConnected()
{
    sendConnect();
}

void MqttClient::startKeepAlive()
{
    if (!keepAliveTimer_) return;
    pingPending_ = false;
    // 方案 §4.6/§12：keepalive 用于区分“链路劣化”与“无数据”。
    const int interval = qMax(5000, config_.keepAliveSeconds * 750);
    keepAliveTimer_->start(interval);
}

void MqttClient::stopKeepAlive()
{
    if (keepAliveTimer_) keepAliveTimer_->stop();
    pingPending_ = false;
}

void MqttClient::onKeepAlive()
{
    if (!socket_ || !ready_) return;
    // 方案 §5.7.6：吊销要在 1 min 内让「已建立」的连接断开，不能只在握手时查。
    // keepalive 周期（默认 60 s）正好满足这个上限。
    if (socket_->isEncrypted()
        && security::TlsRevocation::isRevoked(socket_->peerCertificate())) {
        revoked_ = true;
        emit errorOccurred(QStringLiteral("certificate_revoked"));
        stopKeepAlive();
        socket_->abort();
        return;
    }
    if (pingPending_) {
        // 上一次 PINGREQ 没有 PINGRESP：判定链路失效，主动断开触发重连。
        ++keepAliveMisses_;
        // 方案 §0.2-8：MQTT keepalive/连续丢包要能触发 30 s 内切有线，
        // 不能只依赖 link down。这里落一个标记文件，由 orpi-wifi-failover 消费。
        QDir().mkpath(QStringLiteral("/run/orpi-wifi-failover"));
        QFile marker(QStringLiteral("/run/orpi-wifi-failover/mqtt-miss"));
        if (marker.open(QIODevice::WriteOnly | QIODevice::Truncate))
            marker.write(QByteArray::number(keepAliveMisses_));
        stopKeepAlive();
        socket_->abort();
        return;
    }
    writeFrame(encodePing());
    pingPending_ = true;
}

void MqttClient::sendConnect()
{
    const QString clientId = config_.clientId.isEmpty()
        ? QStringLiteral("orpi-%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces).left(8))
        : config_.clientId;
    writeFrame(encodeConnect(clientId, config_.keepAliveSeconds));
}

void MqttClient::onReadyRead()
{
    if (!socket_) return;
    readBuffer_ += socket_->readAll();
    QByteArray &buffer = readBuffer_;
    while (buffer.size() >= 2) {
        const quint8 header = static_cast<quint8>(buffer.at(0));
        int offset = 1;
        const int remaining = decodeRemainingLength(buffer, &offset);
        if (remaining < 0) break;
        if (buffer.size() < offset + remaining) break;
        const QByteArray frame = buffer.mid(offset, remaining);
        buffer.remove(0, offset + remaining);
        const quint8 type = header & 0xF0;
        if (type == 0x20) {  // CONNACK
            const quint8 code = frame.size() >= 2 ? static_cast<quint8>(frame.at(1)) : 1;
            if (code == 0) {
                ready_ = true;
                emit ready();
                flushQueue();
                startKeepAlive();
                // v2.3 §5.2：cmd / ack 两条下行主题（advice 是端→边，端不订阅）。
                const QStringList topics = {config_.cmdTopic, config_.ackTopic};
                subscriptionIds_.clear();
                for (const QString &topic : topics) {
                    if (topic.isEmpty()) continue;
                    const quint16 id = nextPacketId_++;
                    if (nextPacketId_ == 0) nextPacketId_ = 1;
                    subscriptionIds_.append(id);
                    writeFrame(encodeSubscribe(topic, id));
                }
            } else {
                emit errorOccurred(QStringLiteral("mqtt connack refused: %1").arg(code));
            }
        } else if (type == 0x40) {  // PUBACK
            if (frame.size() >= 2) {
                const quint16 id = static_cast<quint16>((static_cast<quint8>(frame.at(0)) << 8)
                                                        | static_cast<quint8>(frame.at(1)));
                if (inflight_.remove(id) > 0) emit published(id);
            }
        } else if (type == 0xD0) {  // PINGRESP
            pingPending_ = false;
        } else if (type == 0x90) {  // SUBACK
            if (frame.size() >= 2) {
                const quint16 id = static_cast<quint16>((static_cast<quint8>(frame.at(0)) << 8)
                                                        | static_cast<quint8>(frame.at(1)));
                const quint8 code = frame.size() >= 3 ? static_cast<quint8>(frame.at(2)) : 0x80;
                if (subscriptionIds_.contains(id) && code != 0x80) {
                    subscriptionIds_.removeAll(id);
                    // 全部下行主题都订阅成功才算「订阅就绪」。
                    if (subscriptionIds_.isEmpty()) subscribed_ = true;
                }
            }
        } else if (type == 0x30) {  // PUBLISH（QoS0/1/2）
            QString topic;
            QByteArray payload;
            quint16 id = 0;
            int level = 0;
            if (decodePublishFrame(frame, header, &topic, &payload, &id, &level)) {
                if (level == 1) writeFrame(encodePuback(id));
                emit messageReceived(topic, payload);
            }
        }
    }
}

quint16 MqttClient::publish(const QString &topic, const QByteArray &payload, bool retain)
{
    if (!configured()) return 0;
    if (!ready_) {
        if (queue_.size() >= kMaxQueue) return 0;
        queue_.enqueue({topic, payload, retain});
        return 0;
    }
    const quint16 id = sendPublish(topic, payload, retain);
    // 「数据有没有真的发到边」必须能从日志里看出来：之前只有 ready/error，
    // 发没发、发到哪个 topic、多大，全不可见。
    qInfo("mqtt publish topic=%s bytes=%d packet_id=%u retain=%d",
          qPrintable(topic), int(payload.size()), unsigned(id), int(retain));
    return id;
}

quint16 MqttClient::sendPublish(const QString &topic, const QByteArray &payload, bool retain)
{
    const quint16 id = nextPacketId_++;
    if (nextPacketId_ == 0) nextPacketId_ = 1;
    const QByteArray frame = encodePublish(topic, payload, id, 1, retain);
    inflight_.insert(id, frame);
    writeFrame(frame);
    return id;
}

void MqttClient::flushQueue()
{
    while (ready_ && !queue_.isEmpty()) {
        const auto item = queue_.dequeue();
        sendPublish(std::get<0>(item), std::get<1>(item), std::get<2>(item));
    }
}

void MqttClient::writeFrame(const QByteArray &frame)
{
    if (socket_ && socket_->state() == QAbstractSocket::ConnectedState) socket_->write(frame);
}

void MqttClient::disconnectFromBroker()
{
    if (!socket_) return;
    if (socket_->state() == QAbstractSocket::ConnectedState) socket_->write(encodeDisconnect());
    socket_->disconnect(this);
    socket_->abort();
    socket_->deleteLater();
    socket_ = nullptr;
    ready_ = false;
    subscribed_ = false;
    subscriptionIds_.clear();
    stopKeepAlive();
    // 连接级状态必须清：packetId 重连后从 1 重新分配，旧 inflight 会张冠李戴。
    readBuffer_.clear();
    inflight_.clear();
}
