#include "BleTransport.h"
#include "bluetooth/BluetoothManager.h"
#include <QCryptographicHash>
#include <QMessageAuthenticationCode>
#include <QPointer>
#include <QRandomGenerator>
#include <QtEndian>
#include "protocol/data_checksum.h"

namespace {

QString normalizedBleUuid(const QBluetoothUuid &uuid)
{
    QString text = uuid.toString();
    if (text.startsWith(QLatin1Char('{')) && text.endsWith(QLatin1Char('}')))
        text = text.mid(1, text.size() - 2);
    return text.toLower();
}

// Qt 6.5 的 BlueZ D-Bus 后端上，QLowEnergyService::characteristic() 对部分
// 128 位厂商特征会返回无效对象，即使 characteristics() 已列出同样的 UUID。
// 先走正常 API，失败时按规范化 UUID 在已发现列表里查找，避免把可用的 GATT
// 服务误判成 characteristics invalid。
QLowEnergyCharacteristic findBleCharacteristic(QLowEnergyService *service, const QString &uuidText)
{
    if (!service) return {};
    const QBluetoothUuid wanted(uuidText);
    if (wanted.isNull()) return {};
    const QLowEnergyCharacteristic direct = service->characteristic(wanted);
    if (direct.isValid()) return direct;
    const QString wantedText = normalizedBleUuid(wanted);
    for (const QLowEnergyCharacteristic &characteristic : service->characteristics()) {
        if (normalizedBleUuid(characteristic.uuid()) == wantedText)
            return characteristic;
    }
    return {};
}

QLowEnergyDescriptor findBleCccd(const QLowEnergyCharacteristic &characteristic)
{
    if (!characteristic.isValid()) return {};
    const QLowEnergyDescriptor direct =
        characteristic.descriptor(QBluetoothUuid::DescriptorType::ClientCharacteristicConfiguration);
    if (direct.isValid()) return direct;
    const QString wantedText = normalizedBleUuid(
        QBluetoothUuid(QBluetoothUuid::DescriptorType::ClientCharacteristicConfiguration));
    for (const QLowEnergyDescriptor &descriptor : characteristic.descriptors()) {
        if (normalizedBleUuid(descriptor.uuid()) == wantedText)
            return descriptor;
    }
    return {};
}

} // namespace

BleTransport::~BleTransport() { close(); }

BleTransport::BleTransport(QObject *parent) : TransportBase(parent), discovery_(this) {
    timer_.setSingleShot(true); timer_.setInterval(10000);
    connect(&timer_, &QTimer::timeout, this, [this] { assembling_.clear(); next_ = count_ = 0; });
    discoveryTimeout_.setSingleShot(true); discoveryTimeout_.setInterval(10000);
    connect(&discoveryTimeout_, &QTimer::timeout, this, [this] {
        // 发现超时属于链路故障（§1.1）：宿主可回退。
        if (discovery_.isActive()) discovery_.stop();
        failLink(QStringLiteral("BLE device discovery timeout"));
    });
    connect(&discovery_, &QBluetoothDeviceDiscoveryAgent::deviceDiscovered, this, &BleTransport::found);
    connect(&discovery_, &QBluetoothDeviceDiscoveryAgent::errorOccurred, this, [this](auto) {
        if (!controller_) failLink(QStringLiteral("BLE discovery failed: ") + discovery_.errorString());
    });
    // 应用层挑战-响应超时：模块没有密钥时不回应挑战；fail closed（安全失败，
    // 不回退，避免把“模块未配对”误当成 LAN 链路故障）。
    authTimeout_.setSingleShot(true); authTimeout_.setInterval(kAuthTimeoutMs);
    connect(&authTimeout_, &QTimer::timeout, this, [this] {
        if (authenticated_) return;
        failAuth(QStringLiteral("BLE challenge response timeout"),
                 QStringLiteral("TRANSPORT_SECURITY_REQUIRED"));
        close();
    });
    pump_.setInterval(20);
    writeTimeout_.setSingleShot(true); writeTimeout_.setInterval(3000);
    connect(&writeTimeout_, &QTimer::timeout, this, [this] {
        writeInFlight_ = false;
        // 写超时是明确的链路故障（§1.1）；失败关闭后由宿主决定是否回退。
        failLink(QStringLiteral("BLE write acknowledgement timeout"));
        close();
    });
    connect(&pump_, &QTimer::timeout, this, [this] {
        if (!ready_ || pending_.isEmpty() || writeInFlight_) return;
        const auto fragment = pending_.first();
        // The ESP module exposes both Write and Write Without Response. Prefer
        // no-response writes so bidirectional notification bursts (especially
        // BLE package_get/package_chunk) cannot stall the ATT write-ack timer.
        // The pump still sends fragments in order with a 20 ms inter-fragment
        // gap; peers that lack this property retain Write With Response.
        const bool response = !tx_.properties().testFlag(QLowEnergyCharacteristic::WriteNoResponse);
        if (!service_) return;
        service_->writeCharacteristic(tx_, fragment, response ? QLowEnergyService::WriteWithResponse : QLowEnergyService::WriteWithoutResponse);
        if (!response) { pending_.removeFirst(); pump_.start(); }
        else { writeInFlight_ = true; writeTimeout_.start(); pump_.stop(); }
    });
}

void BleTransport::beginDiscovery() {
    if (discoveryStarterForTest_) {
        // 测试钩子：无蓝牙硬件的 x86 上停在“配对成功 → 进入发现”这一步。
        discoveryStarterForTest_();
        return;
    }
    discoveryTimeout_.start();
    discovery_.start(QBluetoothDeviceDiscoveryAgent::LowEnergyMethod);
}

void BleTransport::start(const QJsonObject &config) {
    close(); config_ = config;
    const quint64 token = ++startToken_;
    for (const auto &key : {"service_uuid", "write_uuid", "notify_uuid"})
        if (QBluetoothUuid(config.value(key).toString()).isNull()) { emit error("BLE UUID missing"); return; }
    if (config.value("device_name").toString().isEmpty()) { emit error("BLE name missing"); return; }
    const QString address = config.value("address").toString();
    if (address.isEmpty()) { emit error("BLE address binding missing"); return; }

    // §0.8.2 应用层认证参数。密钥由宿主经 LAN TLS 配对（ble_pair）下发、模块写 NVS；
    // 这里只从调用方传入的配置读 base64，不落盘、不记录。
    authenticated_ = false;
    authAttempts_ = 0;
    lastAuthError_.clear();
    moduleId_ = QString::number(config.value("module_id").toInt(-1));
    bootId_ = config.value("boot_id").toString();
    sessionKey_ = QByteArray::fromBase64(config.value("session_key").toString().toLatin1());
    if (sessionKey_.size() != 32) {
        // 没有 32 字节会话密钥 = 无法做应用层认证 → 失败关闭，不进业务状态。
        // 这是安全失败（TRANSPORT_SECURITY_REQUIRED），不允许回退。
        sessionKey_.clear();
        lastAuthError_ = QStringLiteral("TRANSPORT_SECURITY_REQUIRED");
        emit error("BLE session key missing (32 bytes required)");
        emit authenticationFailed(lastAuthError_);
        emit securityFailure(QStringLiteral("BLE session key missing (32 bytes required)"),
                             lastAuthError_);
        return;
    }

    // §3 链路层：先确保 BlueZ 已配对（Just Works 可接受），再发现/连接。
    // 配对失败/超时属于链路故障；回调可能异步或在本函数内同步触发一次。
    pairing_ = true;
    emit pairingStarted();
    QPointer<BleTransport> self(this);
    auto callback = [self, token](bool ok, const QString &reason) {
        if (!self || self->startToken_ != token || !self->pairing_) return;
        self->pairing_ = false;
        emit self->pairingFinished(ok, reason);
        if (!ok) {
            self->failLink(QStringLiteral("BLE link pairing failed: ") + reason);
            return;
        }
        self->beginDiscovery();
    };
    if (pairingHandler_) {
        pairingHandler_(address, callback);
    } else {
        BluetoothManager::instance().ensurePaired(address, callback);
    }
}

void BleTransport::found(const QBluetoothDeviceInfo &info) {
    if (controller_ || info.name() != config_.value("device_name").toString()) return;
    const QString address = config_.value("address").toString();
    if (!address.isEmpty() && info.address().toString().compare(address, Qt::CaseInsensitive)) return;
    discovery_.stop(); discoveryTimeout_.stop(); controller_ = QLowEnergyController::createCentral(info, this);
    // ESP32 模块的 BLE 地址来自 ESP_MAC_BT，是公共地址。没有 CAP_NET_ADMIN 时
    // Qt BlueZ 后端无法从发现结果判断随机/公共类型，默认按 RandomAddress 连接，
    // 会得到 "BLE connection failed: Unknown Error"（同时日志提示 Missing
    // CAP_NET_ADMIN）。显式声明公共地址后，普通桌面用户无需提权即可连接。
    controller_->setRemoteAddressType(QLowEnergyController::PublicAddress);
    connect(controller_, &QLowEnergyController::connected, controller_, &QLowEnergyController::discoverServices);
    connect(controller_, &QLowEnergyController::errorOccurred, this, [this](auto) {
        // 连接/服务发现失败属于链路故障。
        failLink(QStringLiteral("BLE connection failed: ") + controller_->errorString());
        close();
    });
    connect(controller_, &QLowEnergyController::disconnected, this, [this] {
        ready_ = false; pump_.stop();
        // 对端断开属于链路故障；认证失败路径在 close() 前先断开 controller 信号，
        // 不会把安全失败误报成链路故障。
        failLink(QStringLiteral("BLE disconnected"));
    });
    connect(controller_, &QLowEnergyController::discoveryFinished, this, [this] {
        service_ = controller_->createServiceObject(QBluetoothUuid(config_.value("service_uuid").toString()), this);
        if (!service_) {
            failLink(QStringLiteral("BLE service not found"));
            close();
            return;
        }
        connect(service_, &QLowEnergyService::errorOccurred, this, [this](auto) {
            writeTimeout_.stop(); writeInFlight_ = false;
            failLink(QStringLiteral("BLE service operation failed"));
            close();
        });
        connect(service_, &QLowEnergyService::characteristicWritten, this, [this](auto c, auto) {
            if (c != tx_) return;
            writeTimeout_.stop(); writeInFlight_ = false; writeFailures_ = 0;
            if (!pending_.isEmpty()) pending_.removeFirst();
            pump_.start();
        });
        connect(service_, &QLowEnergyService::characteristicChanged, this, [this](const auto &c, const auto &value) { if (c == rx_) receive(value); });
        connect(service_, &QLowEnergyService::descriptorWritten, this, [this](const auto &descriptor, const QByteArray &v) {
            const auto cccd = findBleCccd(rx_);
            if (!ready_ && descriptor == cccd && (v == QByteArray::fromHex("0100") || v == QByteArray::fromHex("0200"))) {
                ready_ = true;
                // 链路就绪后先做应用层挑战-响应；通过前不 emit connected()
                // 也不发任何业务数据（§0.8.2）。
                beginChallenge();
            }
        });
        connect(service_, &QLowEnergyService::stateChanged, this, [this](auto state) {
            if (state != QLowEnergyService::RemoteServiceDiscovered) return;
            tx_ = findBleCharacteristic(service_, config_.value("write_uuid").toString());
            rx_ = findBleCharacteristic(service_, config_.value("notify_uuid").toString());
            const auto cccd = findBleCccd(rx_);
            if (!tx_.isValid() || !rx_.isValid() || !cccd.isValid() ||
                !(rx_.properties() & (QLowEnergyCharacteristic::Notify | QLowEnergyCharacteristic::Indicate)) ||
                !(tx_.properties() & (QLowEnergyCharacteristic::Write | QLowEnergyCharacteristic::WriteNoResponse))) {
                qWarning().noquote() << "BLE characteristics invalid: service="
                                     << service_->serviceUuid().toString()
                                     << "txValid=" << tx_.isValid()
                                     << "rxValid=" << rx_.isValid()
                                     << "cccdValid=" << cccd.isValid()
                                     << "txProps=" << int(tx_.properties())
                                     << "rxProps=" << int(rx_.properties());
                for (const auto &characteristic : service_->characteristics())
                    qWarning().noquote() << "  char" << characteristic.uuid().toString()
                                         << "props=" << int(characteristic.properties());
                failLink(QStringLiteral("BLE characteristics invalid"));
                close();
                return;
            }
            service_->writeDescriptor(cccd, rx_.properties().testFlag(QLowEnergyCharacteristic::Notify) ? QByteArray::fromHex("0100") : QByteArray::fromHex("0200"));
        });
        service_->discoverDetails();
    });
    controller_->connectToDevice();
}

QByteArray BleTransport::hmacResponse(const QByteArray &key, const QByteArray &challenge,
                                      const QString &moduleId, const QString &bootId) {
    // response = HMAC-SHA256(k, challenge || module_id || boot_id)
    QByteArray message = challenge;
    message += moduleId.toUtf8();
    message += bootId.toUtf8();
    return QMessageAuthenticationCode::hash(message, key, QCryptographicHash::Sha256);
}

void BleTransport::setChallengeForTest(const QByteArray &challenge) {
    challenge_ = challenge;
}

void BleTransport::failAuth(const QString &reason, const QString &code) {
    lastAuthError_ = reason;
    authenticated_ = false;
    authTimeout_.stop();
    qWarning().noquote() << "BLE security failure:" << reason << "code=" << code;
    emit authenticationFailed(reason);
    // 安全失败：宿主不得回退；与 linkFailure 互斥。
    emit securityFailure(reason, code);
    // 3 次即断开；不得降级明文或跳过认证。
    if (++authAttempts_ >= kMaxAuthAttempts) {
        close();
        emit disconnected("BLE application authentication failed");
    }
}

void BleTransport::failLink(const QString &reason) {
    // 链路故障：ready 立即失效，但不动应用层会话状态（由宿主决定回退）。
    ready_ = false;
    pump_.stop();
    qWarning().noquote() << "BLE link failure:" << reason;
    emit error(reason);
    emit linkFailure(reason);
    emit disconnected(reason);
}

void BleTransport::beginChallenge() {
    authenticated_ = false;
    if (sessionKey_.size() != 32) {
        failAuth(QStringLiteral("BLE session key missing"), QStringLiteral("TRANSPORT_SECURITY_REQUIRED"));
        return;
    }
    if (challenge_.size() != 32) {
        challenge_ = QByteArray(32, Qt::Uninitialized);
        for (int i = 0; i < challenge_.size(); ++i)
            challenge_[i] = static_cast<char>(QRandomGenerator::system()->bounded(256));
    }
    // 首帧就是用 challenge 作为业务载荷发给模块；模块用 NVS 密钥回 HMAC。
    // 这一段走同一个分片通道，但 payload 以 0xB1 前缀标记为认证帧。
    QByteArray frame;
    frame.append(char(0xB1));
    frame.append(challenge_);
    authTimeout_.start();
    if (!sendRaw(frame)) {
        // 发送失败是链路问题，不是密钥/身份失败。
        authTimeout_.stop();
        failLink(QStringLiteral("BLE challenge send failed"));
        close();
    }
}

bool BleTransport::sendRaw(const QByteArray &payload) {
    if (!ready_ || pending_.size() + (payload.size() + 17) / 14 > 6000) return false;
    const QByteArray data = payload + dataChecksum(payload);
    const quint16 chunks = quint16((data.size() + 13) / 14); ++sendId_;
    for (quint16 i = 0; i < chunks; ++i) {
        QByteArray f(6, '\0'); auto *p = reinterpret_cast<uchar *>(f.data());
        qToLittleEndian(sendId_, p); qToLittleEndian(i, p + 2); qToLittleEndian(chunks, p + 4);
        pending_.append(f + data.mid(i * 14, 14));
    }
    pump_.start();
    return true;
}

bool BleTransport::send(const QByteArray &payload) {
    // §0.8.4：单条业务 payload ≤512 字节；超出返回失败，交给上层 INVALID_MESSAGE。
    if (payload.size() > kMaxBusinessBytes) return false;
    // §0.8.2：应用层认证未通过前不得发送任何业务数据。
    if (!authenticated_) return false;
    const QByteArray data = payload + dataChecksum(payload);
    const quint16 chunks = quint16((data.size() + 13) / 14); ++sendId_;
    for (quint16 i = 0; i < chunks; ++i) {
        QByteArray f(6, '\0'); auto *p = reinterpret_cast<uchar *>(f.data());
        qToLittleEndian(sendId_, p); qToLittleEndian(i, p + 2); qToLittleEndian(chunks, p + 4);
        pending_.append(f + data.mid(i * 14, 14));
    }
    return true;
}

void BleTransport::receive(const QByteArray &f) {
    if (f.size() < 6 || f.size() > 20) return;
    const auto *p = reinterpret_cast<const uchar *>(f.constData());
    const auto id = qFromLittleEndian<quint16>(p), index = qFromLittleEndian<quint16>(p + 2), n = qFromLittleEndian<quint16>(p + 4);
    if (n == 0 || n > 4682 || index >= n) return;
    if (index == 0) { assembling_.clear(); receiveId_ = id; next_ = 0; count_ = n; }
    if (id != receiveId_ || index != next_ || n != count_) { assembling_.clear(); next_ = count_ = 0; return; }
    assembling_ += f.mid(6); ++next_; timer_.start();
    if (assembling_.size() > 65536) { assembling_.clear(); next_ = count_ = 0; timer_.stop(); return; }
    if (next_ == count_) {
        auto data = assembling_.chopped(4);
        if (assembling_.size() >= 4 && dataChecksum(data) == assembling_.right(4)) {
            // 认证帧：0xB1 前缀 + 32 字节 HMAC。通过后才允许业务数据。
            if (data.size() == 33 && quint8(data.at(0)) == 0xB1) {
                const QByteArray expected = hmacResponse(sessionKey_, challenge_, moduleId_, bootId_);
                const QByteArray actual = data.mid(1);
                unsigned char diff = 0;
                for (int i = 0; i < 32; ++i) diff |= static_cast<unsigned char>(expected[i] ^ actual[i]);
                if (diff != 0) {
                    failAuth(QStringLiteral("challenge response mismatch"),
                             QStringLiteral("CHALLENGE_RESPONSE_MISMATCH"));
                } else {
                    authenticated_ = true;
                    authAttempts_ = 0;
                    lastAuthError_.clear();
                    authTimeout_.stop();
                    emit authenticationSucceeded();
                    emit connected();
                    pump_.start();
                }
            } else if (!authenticated_) {
                // 认证未通过时收到业务数据：丢弃并计一次安全失败。
                failAuth(QStringLiteral("business data before authentication"),
                         QStringLiteral("TRANSPORT_SECURITY_REQUIRED"));
            } else {
                emit payloadReceived(1, data);
            }
        }
        timer_.stop(); assembling_.clear(); next_ = count_ = 0;
    }
}

void BleTransport::close() {
    ++startToken_;
    discovery_.stop(); discoveryTimeout_.stop(); timer_.stop(); pump_.stop(); writeTimeout_.stop();
    authTimeout_.stop();
    pending_.clear(); assembling_.clear(); writeInFlight_ = false; writeFailures_ = 0; ready_ = false;
    pairing_ = false;
    if (service_) { disconnect(service_, nullptr, this, nullptr); delete service_; service_ = nullptr; }
    if (controller_) {
        // QLowEnergyController 的 BlueZ 后端在 ClosingState 直接 delete 会触发
        // Qt 内部生命周期错误（实机表现：日志出现 "Low Energy Controller is not
        // Unconnected when deleted"，随后进程 SIGBUS，系统服务反复重启）。
        // 这里先摘下旧控制器，断开与 BleTransport 的信号，等它真正到
        // UnconnectedState 再 deleteLater；新连接可立即创建新控制器。
        QLowEnergyController *retired = controller_;
        controller_ = nullptr;
        disconnect(retired, nullptr, this, nullptr);
        retired->setParent(nullptr);
        auto release = [retired] {
            if (retired->state() == QLowEnergyController::UnconnectedState)
                retired->deleteLater();
        };
        if (retired->state() == QLowEnergyController::UnconnectedState) {
            retired->deleteLater();
        } else {
            connect(retired, &QLowEnergyController::stateChanged, retired,
                    [release](QLowEnergyController::ControllerState) { release(); });
            connect(retired, &QLowEnergyController::disconnected, retired, release);
            if (retired->state() != QLowEnergyController::ClosingState)
                retired->disconnectFromDevice();
        }
    }
    authenticated_ = false;
    authAttempts_ = 0;
    challenge_.clear();
    sessionKey_.fill('\0');
    sessionKey_.clear();
}
