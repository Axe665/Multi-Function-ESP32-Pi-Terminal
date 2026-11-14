#include "hypervisor/HypervisorOutboxSender.h"
#include "hypervisor/HypervisorIdentity.h"
#include "hypervisor/HypervisorTextFilter.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QHostAddress>
#include <QJsonParseError>
#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkRequest>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QTimer>

namespace hypervisor {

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
constexpr int kTimeoutMs = 15000;
constexpr int kBatch = 10;

// 方案 §5.8：明文 MQTT 只允许本机假 broker（单测/联调）；回环地址之外的
// broker 永远不降级，环境变量不能把生产遥测链路变成明文。
bool isLoopbackHost(const QString &host)
{
    if (host.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0) return true;
    QHostAddress address;
    return address.setAddress(host) && address.isLoopback();
}

qint64 backoffMs(int tries)
{
    return qMin(3600000LL, 60000LL << qMin(qMax(tries, 1), 6));
}
}  // namespace

OutboxSender::OutboxSender(QObject *parent) : QObject(parent)
{
    manager_ = new QNetworkAccessManager(this);
    mqtt_ = new MqttClient(this);
    connect(mqtt_, &MqttClient::errorOccurred, this, [this](const QString &message) {
        mqttLastError_ = message;
        qWarning("hypervisor outbox mqtt: %s", qPrintable(message));
    });
    connect(mqtt_, &MqttClient::ready, this, [this] {
        mqttLastError_.clear();
        qInfo("hypervisor outbox mqtt: ready");
        // 上线立刻广播一次在线状态（retained），边一订阅就能看到。
        publishStatus();
    });
    connect(mqtt_, &MqttClient::published, this, [this](quint16 packetId) {
        if (!store_) return;
        const auto it = mqttInflight_.constFind(packetId);
        if (it == mqttInflight_.constEnd()) return;
        const qint64 rowId = it->rowId;
        mqttInflight_.remove(packetId);
        if (store_->markOutboxSent(rowId, QDateTime::currentMSecsSinceEpoch())) ++delivered_;
    });
    // 方案 §4.6-4 + v2.3(1) §5.2：三条下行主题分别处理。
    connect(mqtt_, &MqttClient::messageReceived, this,
            [this](const QString &topic, const QByteArray &payload) {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (!config_.mqttCmdTopic.isEmpty() && topic == config_.mqttCmdTopic) {
            handleCommand(payload);
            return;
        }
        if (!config_.mqttAckTopic.isEmpty() && topic == config_.mqttAckTopic) {
            handleAck(payload, now);
            return;
        }
        if (!store_) return;
        if (!config_.mqttAdviceTopic.isEmpty() && topic != config_.mqttAdviceTopic) return;
        ingestAdvice(*store_, payload, now);
    });
    // 断线时未收到 PUBACK 的行不能永远留在 inflight：按可重试失败交还 outbox。
    connect(mqtt_, &MqttClient::closed, this, [this] {
        failAllInflight(QDateTime::currentMSecsSinceEpoch());
    });
}

void OutboxSender::setConfig(const Config &config)
{
    config_ = config;
    if (config_.mqttHost.isEmpty()) return;
    MqttClient::Config mqtt;
    mqtt.host = config_.mqttHost;
    mqtt.port = config_.mqttPort == 0 ? 8883 : config_.mqttPort;
    mqtt.topic = config_.mqttTopic;
    mqtt.adviceTopic = config_.mqttAdviceTopic;
    mqtt.cmdTopic = config_.mqttCmdTopic;
    mqtt.ackTopic = config_.mqttAckTopic;
    mqtt.caFile = config_.mqttCaFile;
    mqtt.certFile = config_.mqttCertFile;
    mqtt.keyFile = config_.mqttKeyFile;
    mqtt.certificatePin = config_.mqttCertificatePin;
    // 方案 §5.8「HTTPS + mTLS」：原实现只要注入 ORPI_HV_MQTT_PLAINTEXT 就能把
    // 遥测/建议链路整体降级为明文。现在只对本机假 broker（测试用）保留这个开关，
    // 非回环地址一律忽略并告警，生产构建无法靠环境变量关闭 TLS。
    bool plaintext = qEnvironmentVariableIsSet("ORPI_HV_MQTT_PLAINTEXT");
    if (plaintext && !isLoopbackHost(config_.mqttHost)) {
        qWarning("hypervisor: ignoring ORPI_HV_MQTT_PLAINTEXT for non-loopback broker %s",
                 qPrintable(config_.mqttHost));
        plaintext = false;
    }
    mqtt.useTls = !plaintext;
    mqtt_->setConfig(mqtt);
    // 方案 §5.2：status 是 retained 的"在线状态"，每 60 s 刷一次。
    if (!statusTimer_) {
        statusTimer_ = new QTimer(this);
        statusTimer_->setInterval(60000);
        connect(statusTimer_, &QTimer::timeout, this, [this] { publishStatus(); });
    }
    statusTimer_->start();
}

void OutboxSender::tick(qint64 nowMs)
{
    Q_UNUSED(nowMs);
    if (config_.mqttHost.isEmpty()) return;
    if (!mqtt_->isReady() && !mqtt_->connecting()) mqtt_->connectToBroker();
}

int OutboxSender::flush(AnalyticsStore &store, qint64 nowMs)
{
    if (!configured() || !store.isOpen()) return 0;
    store_ = &store;
    expireInflight(nowMs);
    const QVector<AnalyticsStore::OutboxRow> rows = store.pendingOutbox(nowMs, kBatch);
    if (!rows.isEmpty() && !config_.mqttHost.isEmpty()) {
        store_ = &store;
        if (!mqtt_->isReady()) {
            // 连接由下一次 tick 重试；QoS1 的 PUBACK 回来才 markSent。
            // 正在握手时不要重建（否则每个 tick 都会把半开的连接掐掉重来）。
            if (!mqtt_->connecting()) mqtt_->connectToBroker();
            return 0;
        }
        int sent = 0;
        pruneAckWindow(nowMs);
        for (const AnalyticsStore::OutboxRow &row : rows) {
            // 方案 §8.3：payload 里的 _subjects 是端内「删除权」用的内部字段，
            // 出端前必须剔除 —— 边/云的 Aggregate 契约不允许额外字段。
            const QByteArray stored = row.payload.toUtf8();
            const QJsonObject stored_batch = QJsonDocument::fromJson(stored).object();
            const QJsonObject batch = stripInternalFields(stored_batch);
            const QByteArray payload = batch.isEmpty()
                ? stored : QJsonDocument(batch).toJson(QJsonDocument::Compact);
            const QByteArray batchId = batchIdFor(config_.deviceId, payload).toUtf8();
            const quint16 packetId = mqtt_->publish(config_.mqttTopic, payload);
            if (packetId == 0) continue;
            mqttInflight_.insert(packetId, MqttInflight{row.id, nowMs, row.tries});
            // 保留 payload 10 min：边回 accepted=false 时用它重投。
            if (!batchId.isEmpty()) ackWindow_.insert(QString::fromUtf8(batchId), {payload, nowMs});
            ++sent;
        }
        return sent;
    }
    for (const AnalyticsStore::OutboxRow &row : rows) send(store, row);
    return rows.size();
}

QString OutboxSender::batchIdFor(const QString &deviceId, const QByteArray &payload)
{
    const QJsonObject batch = QJsonDocument::fromJson(payload).object();
    const QJsonObject window = batch.value(QStringLiteral("window")).toObject();
    const QString from = QString::number(window.value(QStringLiteral("from")).toDouble(), 'f', 0);
    const QString to = QString::number(window.value(QStringLiteral("to")).toDouble(), 'f', 0);
    const QByteArray seed = deviceId.toUtf8() + from.toUtf8() + to.toUtf8();
    return QString::fromUtf8(
        QCryptographicHash::hash(seed, QCryptographicHash::Sha256).toHex().left(16));
}

bool OutboxSender::publishStatus()
{
    if (config_.mqttHost.isEmpty() || !mqtt_ || !mqtt_->isReady()) return false;
    if (config_.mqttStatusTopic.isEmpty() || !statusProvider_) return false;
    const QByteArray payload = statusProvider_(true);
    if (payload.isEmpty()) return false;
    // retained：边任何时候订阅都能立刻拿到在线状态。
    mqtt_->publish(config_.mqttStatusTopic, payload, true);
    ++statusPublished_;
    return true;
}

bool OutboxSender::publishOfflineStatus()
{
    if (config_.mqttHost.isEmpty() || !mqtt_ || !mqtt_->isReady()) return false;
    if (config_.mqttStatusTopic.isEmpty() || !statusProvider_) return false;
    const QByteArray payload = statusProvider_(false);
    if (payload.isEmpty()) return false;
    mqtt_->publish(config_.mqttStatusTopic, payload, true);
    return true;
}

void OutboxSender::handleCommand(const QByteArray &payload)
{
    QJsonParseError error{};
    const QJsonObject command = QJsonDocument::fromJson(payload, &error).object();
    if (error.error != QJsonParseError::NoError || command.isEmpty()) {
        mqttLastError_ = QStringLiteral("bad cmd payload: %1").arg(error.errorString());
        qWarning("hypervisor mqtt cmd: %s", qPrintable(mqttLastError_));
        return;
    }
    ++commandsHandled_;
    if (command.value(QStringLiteral("cmd")).toString() == QLatin1String("ping")) {
        // ping 的应答就是一次最新 status（retained），边收到即知在线。
        publishStatus();
    }
    emit commandReceived(command);
}

void OutboxSender::handleAck(const QByteArray &payload, qint64 nowMs)
{
    QJsonParseError error{};
    const QJsonObject ack = QJsonDocument::fromJson(payload, &error).object();
    if (error.error != QJsonParseError::NoError || ack.isEmpty()) {
        mqttLastError_ = QStringLiteral("bad ack payload: %1").arg(error.errorString());
        qWarning("hypervisor mqtt ack: %s", qPrintable(mqttLastError_));
        return;
    }
    const QString batchId = ack.value(QStringLiteral("batch_id")).toString();
    const bool accepted = ack.value(QStringLiteral("accepted")).toBool(true);
    const QString code = ack.value(QStringLiteral("code")).toString();
    // 边仓语义：accepted=false 不等于「丢了」——
    //   duplicate  = 边已经有这一批（幂等去重命中），算成功；
    //   suppressed = k<5，数据永远不达标，重投也不会变；
    //   SCHEMA_INVALID / RAW_PAYLOAD_REJECTED = 载荷本身不合规，重投无用；
    //   DISK_LOW / 其它 = 暂时性，按退避重投。
    const bool duplicate = code == QLatin1String("duplicate");
    const bool permanent = code == QLatin1String("suppressed")
        || code == QLatin1String("SCHEMA_INVALID")
        || code == QLatin1String("RAW_PAYLOAD_REJECTED");
    if (accepted || duplicate) {
        ++ackAccepted_;
        ackWindow_.remove(batchId);
        emit batchAcknowledged(batchId, true, code);
        return;
    }
    const auto it = ackWindow_.find(batchId);
    if (permanent) {
        ++ackRejected_;
        // 注意：窗口里可能已经没有这条（例如没发过批次、或 10 min 已过）——
        // 对 end() 调 erase 是 UB，会把 daemon 直接搞挂。
        if (it != ackWindow_.end()) ackWindow_.erase(it);
        qWarning("hypervisor mqtt ack: batch %s dropped (%s)", qPrintable(batchId),
                 qPrintable(code));
        emit batchAcknowledged(batchId, false, code);
        return;
    }
    // 暂时性失败：把同一批次重新排进 outbox，下一次 flush 按退避取到它。
    // 边按 batch_id 幂等去重，所以重投不会写两份。
    ++ackRejected_;
    if (it != ackWindow_.end() && store_) {
        const QJsonObject batch = QJsonDocument::fromJson(it->first).object();
        if (!batch.isEmpty()) {
            store_->enqueueOutbox(QStringLiteral("telemetry"), batch, nowMs);
            qInfo("hypervisor mqtt ack rejected (%s), batch re-queued",
                  qPrintable(code.isEmpty() ? batchId : code));
        }
        ackWindow_.erase(it);
    }
    emit batchAcknowledged(batchId, false, code);
}

void OutboxSender::pruneAckWindow(qint64 nowMs)
{
    static constexpr qint64 kAckWindowMs = 10LL * 60 * 1000;
    for (auto it = ackWindow_.begin(); it != ackWindow_.end();) {
        if (nowMs - it->second > kAckWindowMs) it = ackWindow_.erase(it);
        else ++it;
    }
}

void OutboxSender::failAllInflight(qint64 nowMs)
{
    if (!store_) {
        mqttInflight_.clear();
        return;
    }
    for (const MqttInflight &entry : std::as_const(mqttInflight_)) {
        const int tries = entry.tries + 1;
        store_->markOutboxFailed(entry.rowId, tries, nowMs + backoffMs(tries));
        ++failed_;
    }
    mqttInflight_.clear();
}

void OutboxSender::expireInflight(qint64 nowMs)
{
    if (mqttInflight_.isEmpty() || !store_) return;
    for (auto it = mqttInflight_.begin(); it != mqttInflight_.end();) {
        if (nowMs - it->sentAtMs < kPubackTimeoutMs) {
            ++it;
            continue;
        }
        const int tries = it->tries + 1;
        store_->markOutboxFailed(it->rowId, tries, nowMs + backoffMs(tries));
        ++failed_;
        it = mqttInflight_.erase(it);
    }
}

void OutboxSender::send(AnalyticsStore &store, const AnalyticsStore::OutboxRow &row)
{
    // 方案 §4.7「端不直连」+ §8.4「证书固定」：HTTPS 兜底分支原来只做 CA 校验，
    // 没有 pin，等于放弃了对边的证书固定。这里与 MQTT 分支同一策略：
    //   有 pin → 必须匹配；无 pin → 只在显式配置了 CA 时允许退回 CA 校验；
    //   两者都缺 → 拒发（不再静默用系统 CA 把批次发出去）。
    // pin 优先取 HTTPS 专用字段，兼容 Engine 只透传 mqttCertificatePin 的现状。
    const QString pin = config_.certificatePin.trimmed().isEmpty()
                            ? config_.mqttCertificatePin.trimmed()
                            : config_.certificatePin.trimmed();
    if (pin.isEmpty() && config_.caFile.isEmpty()) {
        qWarning("hypervisor outbox https: certificate pin and ca both missing, refusing send");
        const int tries = row.tries + 1;
        store.markOutboxFailed(row.id, tries,
                               QDateTime::currentMSecsSinceEpoch() + backoffMs(tries));
        ++failed_;
        return;
    }

    QNetworkRequest request(config_.endpoint);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    QSslConfiguration ssl = request.sslConfiguration();
    // 与 mosquitto 协商 TLS 1.2+：强制 1.3 会在部分 broker/OpenSSL 组合上
    // 报 "tlsv1 alert decrypt error"（Pi 实测）。1.2OrLater 仍优先 1.3。
    ssl.setProtocol(QSsl::TlsV1_2OrLater);
    if (!config_.caFile.isEmpty()) {
        QFile file(config_.caFile);
        if (file.open(QIODevice::ReadOnly)) {
            const QList<QSslCertificate> cas = QSslCertificate::fromData(file.readAll(), QSsl::Pem);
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
    request.setSslConfiguration(ssl);

    // 与 MQTT 分支保持同一条出端前处理：payload 里的 _subjects 是端内
    // 「删除权」用的内部字段，边/云的 Aggregate 契约 additionalProperties=false，
    // 带上它整批会被拒收，同时把假名前缀泄漏出端。原实现只有 MQTT 分支做了
    // stripInternalFields，HTTPS 兜底分支直接发原始 payload。
    const QJsonObject storedBatch = QJsonDocument::fromJson(row.payload.toUtf8()).object();
    const QJsonObject stripped = stripInternalFields(storedBatch);
    const QByteArray outbound =
        stripped.isEmpty() ? row.payload.toUtf8()
                           : QJsonDocument(stripped).toJson(QJsonDocument::Compact);

    QNetworkReply *reply = manager_->post(request, outbound);
    if (!pin.isEmpty()) {
        // 方案 §8.4：握手完成即比对边证书 SHA256；不匹配立刻中止，连请求体
        // 都不等回包（payload 已在 post 时写出，但连接被掐断，边不会落库）。
        connect(reply, &QNetworkReply::encrypted, this, [reply, pin] {
            if (!hypervisor::DeviceIdentity::certificateMatchesPin(
                    reply->sslConfiguration().peerCertificate(), pin)) {
                reply->setProperty("pinMismatch", true);
                reply->abort();
            }
        });
    }
    QTimer::singleShot(kTimeoutMs, reply, [reply] {
        if (reply->isRunning()) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, &store, row, reply] {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const bool ok = reply->error() == QNetworkReply::NoError;
        const QByteArray body = reply->readAll();
        const bool pinMismatch = reply->property("pinMismatch").toBool();
        reply->deleteLater();
        if (pinMismatch) {
            qWarning("hypervisor outbox https: certificate pin mismatch");
            store.markOutboxFailed(row.id, row.tries + 1, now + backoffMs(row.tries + 1));
            ++failed_;
            return;
        }
        if (ok) {
            store.markOutboxSent(row.id, now);
            ++delivered_;
            ingestAdvice(store, body, now);
        } else {
            store.markOutboxFailed(row.id, row.tries + 1, now + backoffMs(row.tries + 1));
            ++failed_;
        }
    });
}

void OutboxSender::setIdentity(const QString &deviceId, const QString &edgeId)
{
    config_.deviceId = deviceId.isEmpty() ? QStringLiteral("orpi-terminal") : deviceId;
    config_.edgeId = edgeId.isEmpty() ? QStringLiteral("local-edge") : edgeId;
}

QVector<AdviceItem> OutboxSender::parseAdviceResponse(const QByteArray &body, int *moduleId,
                                                      QString *deviceId, QString *edgeId)
{
    QVector<AdviceItem> out;
    const QJsonObject root = QJsonDocument::fromJson(body).object();
    if (moduleId) *moduleId = root.value(QStringLiteral("module_id")).toInt(0);
    if (deviceId) *deviceId = root.value(QStringLiteral("device_id")).toString();
    if (edgeId) *edgeId = root.value(QStringLiteral("edge_id")).toString();
    const QJsonArray advice = root.value(QStringLiteral("advice")).toArray();
    for (const QJsonValue &value : advice) {
        const QJsonObject object = value.toObject();
        AdviceItem item;
        item.text = object.value(QStringLiteral("text")).toString().trimmed();
        item.risk = object.value(QStringLiteral("risk")).toString();
        item.confidence = object.value(QStringLiteral("confidence")).toDouble();
        item.metric = object.value(QStringLiteral("metric")).toString();
        // 输出 schema 白名单（方案 §11.1 提示注入）：只接受契约字段与取值域。
        if (item.text.isEmpty() || item.text.size() > 512) continue;
        if (item.risk != QLatin1String("info") && item.risk != QLatin1String("watch")
            && item.risk != QLatin1String("alert"))
            continue;
        if (item.confidence < 0.0 || item.confidence > 1.0) continue;
        out.append(item);
    }
    return out;
}

void OutboxSender::ingestAdvice(AnalyticsStore &store, const QByteArray &body, qint64 nowMs)
{
    int moduleId = 0;
    QString deviceId;
    QString edgeId;
    const QVector<AdviceItem> items =
        parseAdviceResponse(body, &moduleId, &deviceId, &edgeId);
    // 方案 §4.6-4：返回必须属于本设备/本边；空字段按旧行为放行。
    if ((!deviceId.isEmpty() && !config_.deviceId.isEmpty() && deviceId != config_.deviceId)
        || (!edgeId.isEmpty() && !config_.edgeId.isEmpty() && edgeId != config_.edgeId)) {
        ++identityMismatch_;
        return;
    }
    for (AdviceItem item : items) {
        // 方案 §8.2：边/云返回的是不可信自由文本，与本地路径一样过二次脱敏。
        item.text = redactText(item.text);
        // 边/云返回的是设备级建议：subject 为空，source=edge。
        if (store.insertAdvice(QString(), moduleId, item, QStringLiteral("edge"), nowMs))
            ++edgeAdvice_;
    }
}

}  // namespace hypervisor

QJsonObject hypervisor::OutboxSender::stripInternalFields(const QJsonObject &batch)
{
    QJsonObject out = batch;
    out.remove(QStringLiteral("_subjects"));
    // _subjects 实际写在每个 aggregate 里（端内删除权用），出端前逐条剔除。
    QJsonArray aggregates = out.value(QStringLiteral("aggregates")).toArray();
    for (int i = 0; i < aggregates.size(); ++i) {
        QJsonObject aggregate = aggregates.at(i).toObject();
        aggregate.remove(QStringLiteral("_subjects"));
        aggregates.replace(i, aggregate);
    }
    if (!aggregates.isEmpty()) out.insert(QStringLiteral("aggregates"), aggregates);
    return out;
}
