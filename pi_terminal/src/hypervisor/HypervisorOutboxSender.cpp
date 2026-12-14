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
#include <QStringList>
#include <QTimer>
#include <cmath>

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

// ---- telemetry.v1 白名单（与 contracts/wire/telemetry.v1.json 一一对应）----
// 出端载荷只允许出现这些键。新增端内字段不需要再来这里"补黑名单"：
// 白名单没声明过的东西一律不会出端（fail-closed）。

bool isFiniteNumber(const QJsonValue &value)
{
    return value.isDouble() && std::isfinite(value.toDouble());
}

// 契约里 type=integer 的字段：QJsonValue 只有 double，要求"整数值"。
bool isIntegerValue(const QJsonValue &value)
{
    if (!isFiniteNumber(value)) return false;
    const double number = value.toDouble();
    return number == std::floor(number);
}

QStringList aggregateFieldNames()
{
    return {QStringLiteral("metric"), QStringLiteral("module_id"),
            QStringLiteral("n_subjects"), QStringLiteral("n_samples"),
            QStringLiteral("mean"), QStringLiteral("slope"), QStringLiteral("z"),
            QStringLiteral("k")};
}

// 单条 aggregate：白名单重建 + 必填/类型校验。不合法返回空对象（整行丢弃）。
QJsonObject rebuildAggregate(const QJsonObject &source)
{
    if (!source.value(QStringLiteral("metric")).isString()) return {};
    if (!isIntegerValue(source.value(QStringLiteral("module_id")))) return {};
    if (!isIntegerValue(source.value(QStringLiteral("n_subjects")))) return {};
    if (!isIntegerValue(source.value(QStringLiteral("n_samples")))) return {};
    if (!isFiniteNumber(source.value(QStringLiteral("mean")))) return {};
    if (!isFiniteNumber(source.value(QStringLiteral("slope")))) return {};
    if (!isFiniteNumber(source.value(QStringLiteral("z")))) return {};
    if (!isIntegerValue(source.value(QStringLiteral("k")))) return {};
    QJsonObject out;
    for (const QString &name : aggregateFieldNames())
        out.insert(name, source.value(name));
    return out;
}

QJsonObject rebuildAdviceItem(const QJsonObject &source)
{
    if (!source.value(QStringLiteral("text")).isString()) return {};
    const QString risk = source.value(QStringLiteral("risk")).toString();
    if (risk != QLatin1String("info") && risk != QLatin1String("watch")
        && risk != QLatin1String("alert"))
        return {};
    if (!isFiniteNumber(source.value(QStringLiteral("confidence")))) return {};
    QJsonObject out{
        {QStringLiteral("text"), source.value(QStringLiteral("text"))},
        {QStringLiteral("risk"), risk},
        {QStringLiteral("confidence"), source.value(QStringLiteral("confidence"))},
    };
    // source 是可选字段，但只能是 local/api；端内其它值（或缺失）不入包。
    const QString adviceSource = source.value(QStringLiteral("source")).toString();
    if (adviceSource == QLatin1String("local") || adviceSource == QLatin1String("api"))
        out.insert(QStringLiteral("source"), adviceSource);
    return out;
}

QJsonObject rebuildWindow(const QJsonObject &source)
{
    if (!isIntegerValue(source.value(QStringLiteral("from")))) return {};
    if (!isIntegerValue(source.value(QStringLiteral("to")))) return {};
    if (!isIntegerValue(source.value(QStringLiteral("step_ms")))) return {};
    return QJsonObject{
        {QStringLiteral("from"), source.value(QStringLiteral("from"))},
        {QStringLiteral("to"), source.value(QStringLiteral("to"))},
        {QStringLiteral("step_ms"), source.value(QStringLiteral("step_ms"))},
    };
}

QJsonObject rebuildPrivacy(const QJsonObject &source)
{
    // privacy 是出端最小的隐私声明：缺了它宁可不发（不能发"没写隐私元数据"的包）。
    if (!isIntegerValue(source.value(QStringLiteral("k")))) return {};
    if (source.value(QStringLiteral("pseudonym")).toString() != QLatin1String("hmac16")) return {};
    const QJsonValue raw = source.value(QStringLiteral("raw"));
    if (!raw.isBool() || raw.toBool()) return {};
    return QJsonObject{
        {QStringLiteral("k"), source.value(QStringLiteral("k"))},
        {QStringLiteral("pseudonym"), QStringLiteral("hmac16")},
        {QStringLiteral("raw"), false},
    };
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
        // v2.3 §5.2：下行只有 cmd / ack；advice 是端→边方向，端侧不再订阅。
    });
    // 断线时未收到 PUBACK 的行不能永远留在 inflight：按可重试失败交还 outbox。
    connect(mqtt_, &MqttClient::closed, this, [this] {
        failAllInflight(QDateTime::currentMSecsSinceEpoch());
    });
}

void OutboxSender::reconnectMqtt()
{
    if (config_.mqttHost.isEmpty()) return;
    // setConfig 会重下配置并清 revoked_；connectToBroker 每次都会重新读 CA/证书/
    // 私钥文件，所以这里走一遍就能让新配对证书生效。连接 ready 时会自动发 status。
    const Config saved = config_;
    qInfo("outbox: reconnecting mqtt after pairing (cert=%s)",
          qPrintable(saved.mqttCertFile));
    setConfig(saved);
    mqtt_->disconnectFromBroker();
    mqtt_->connectToBroker();
}

void OutboxSender::setConfig(const Config &config)
{
    config_ = config;
    if (config_.mqttHost.isEmpty()) return;
    MqttClient::Config mqtt;
    mqtt.host = config_.mqttHost;
    mqtt.port = config_.mqttPort == 0 ? 8883 : config_.mqttPort;
    mqtt.topic = config_.mqttTopic;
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

bool OutboxSender::retryOrDrop(AnalyticsStore &store, qint64 rowId,
                                int nextTries, qint64 nowMs)
{
    if (rowId <= 0) return false;
    if (nextTries > kMaxOutboxTries) {
        // 达到重投上限：删行，而不是继续等 7 天保留期兜底。边持续拒收时
        // 这条数据已没有成功机会，早放弃能止住队列占用。
        store.dropOutbox(rowId);
        ++dropped_;
        qWarning("hypervisor outbox: dropped row %lld after %d retries (max %d)",
                 static_cast<long long>(rowId), nextTries, kMaxOutboxTries);
        return true;
    }
    store.markOutboxFailed(rowId, nextTries, nowMs + backoffMs(nextTries));
    return false;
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
            // 第 8 条：改成「按 telemetry.v1 白名单重建」（fail-closed），
            // 只认契约里声明过的字段，端内字段无论叫什么、在哪一层都不会出端。
            const QByteArray stored = row.payload.toUtf8();
            const QJsonObject stored_batch = QJsonDocument::fromJson(stored).object();
            const QJsonObject rebuilt = rebuildContractPayload(stored_batch);
            const QJsonObject batch = rebuilt.isEmpty() ? rebuilt
                                                        : stripInternalFields(rebuilt);
            if (batch.isEmpty()) {
                // 重建不出合法批次（或剔不掉内部字段）：宁可不发，也不能
                // 把端内字段随批次带出端。原实现在这里回退成原始 payload，
                // 等于把「剔除失败」直接变成「泄漏出端」。
                qWarning("outbox: refusing to publish batch %lld (unclean payload)",
                         static_cast<long long>(row.id));
                ++failed_;
                continue;
            }
            const QByteArray payload = QJsonDocument(batch).toJson(QJsonDocument::Compact);
            const QByteArray batchId = batchIdFor(config_.deviceId, payload).toUtf8();
            const quint16 packetId = mqtt_->publish(config_.mqttTopic, payload);
            if (packetId == 0) continue;
            mqttInflight_.insert(packetId, MqttInflight{row.id, nowMs, row.tries});
            // 保留 payload 10 min：边回 accepted=false 时用它重投。
            if (!batchId.isEmpty())
                ackWindow_.insert(QString::fromUtf8(batchId),
                                  AckWindowEntry{payload, nowMs, row.id, row.tries});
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
    // 暂时性失败：对**原 outbox 行**做退避重投，而不是插一条新行。
    //
    // 原实现（两步都错）：
    //   1. 新插一条 next_at=nowMs 的行 —— 下一次 flush（默认 60 s tick）立刻
    //      重投，边持续返回 DISK_LOW 时形成重投风暴；
    //   2. 原行从不处置 —— 它仍是 sent_at=NULL、next_at 早已过期，下一 tick
    //      会被 pendingOutbox 再取到一次。于是每轮「原行 + 新行」双份重投，
    //      且两行的 tries 都停在 0，退避永远不生效 → 行数指数增长。
    //
    // 现在改为 markOutboxFailed(rowId, tries+1, now+backoffMs(tries+1))：
    //   · 退避与既有的发送失败路径完全同一条公式（2/4/8/16/32/60 min 封顶）；
    //   · tries 继承原行并 +1，退避逐档递进；
    //   · 不新增行 → outbox 不堆积；created_at 保持首次入队时间，所以既有
    //     的「未发送行保留 7 天」prune（§0.1-20）仍然生效，重试有终点。
    // 边按 batch_id 幂等去重，所以重投不会写两份。
    ++ackRejected_;
    if (it != ackWindow_.end() && store_) {
        const int nextTries = it->tries + 1;
        if (it->rowId > 0) {
            // 注意 markOutboxFailed 是 UPDATE，对「已被 7 天保留期 prune 删掉的
            // 行」影响 0 行但仍返回 true —— 那意味着这条数据已经过期，丢弃即可，
            // 不需要额外分支。
            retryOrDrop(*store_, it->rowId, nextTries, nowMs);
            qInfo("hypervisor mqtt ack rejected (%s), row %lld retry #%d in %lld s",
                  qPrintable(code.isEmpty() ? batchId : code),
                  static_cast<long long>(it->rowId), nextTries,
                  static_cast<long long>(backoffMs(nextTries) / 1000));
        } else {
            // 兜底：窗口条目没记到 rowId 时无处重投（正常路径不会出现，
            // flush 的每个写入点都带 row.id）。
            qInfo("hypervisor mqtt ack rejected (%s), no outbox row to retry",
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
        if (nowMs - it->sentAtMs > kAckWindowMs) it = ackWindow_.erase(it);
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
        retryOrDrop(*store_, entry.rowId, tries, nowMs);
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
        retryOrDrop(*store_, it->rowId, tries, nowMs);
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
        retryOrDrop(store, row.id, tries, QDateTime::currentMSecsSinceEpoch());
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
    // 第 8 条：两条分支都先按 telemetry.v1 白名单重建，再跑一次剔除做二道防线。
    const QJsonObject storedBatch = QJsonDocument::fromJson(row.payload.toUtf8()).object();
    const QJsonObject rebuilt = rebuildContractPayload(storedBatch);
    const QJsonObject stripped = rebuilt.isEmpty() ? rebuilt : stripInternalFields(rebuilt);
    if (stripped.isEmpty()) {
        // 同 MQTT 分支：重建不出合法批次即放弃本次发送（fail-closed），
        // 不回退原始 payload。
        qWarning("outbox: refusing to POST batch %lld (unclean payload)",
                 static_cast<long long>(row.id));
        ++failed_;
        return;
    }
    const QByteArray outbound = QJsonDocument(stripped).toJson(QJsonDocument::Compact);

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
        // v2.3 §5.2：响应体里不再承载建议，读掉即可（否则连接不能复用）。
        reply->readAll();
        const bool pinMismatch = reply->property("pinMismatch").toBool();
        reply->deleteLater();
        if (pinMismatch) {
            qWarning("hypervisor outbox https: certificate pin mismatch");
            retryOrDrop(store, row.id, row.tries + 1, now);
            ++failed_;
            return;
        }
        if (ok) {
            store.markOutboxSent(row.id, now);
            ++delivered_;
        } else {
            retryOrDrop(store, row.id, row.tries + 1, now);
            ++failed_;
        }
    });
}

void OutboxSender::setIdentity(const QString &deviceId)
{
    config_.deviceId = deviceId.isEmpty() ? QStringLiteral("orpi-terminal") : deviceId;
}

}  // namespace hypervisor

namespace {

// 方案 §4.6/§8.3：出端前递归剔除所有端内字段（`_` 前缀）。
// 原实现只认两处固定的 `_subjects`：一旦将来新增内部字段（或它在别的层级），
// 就会随 batch 一起出端，泄漏「假名 + 该 subject 的分量」。改为「凡是 `_` 开头
// 一律不出端」，并用 hasInternalFields 做发出前断言（fail-closed）。
QJsonValue stripInternalRecursive(const QJsonValue &value);

QJsonObject stripObject(const QJsonObject &object)
{
    QJsonObject out;
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
        if (it.key().startsWith(QLatin1Char('_'))) continue;
        out.insert(it.key(), stripInternalRecursive(it.value()));
    }
    return out;
}

QJsonArray stripArray(const QJsonArray &array)
{
    QJsonArray out;
    for (const QJsonValue &entry : array) out.append(stripInternalRecursive(entry));
    return out;
}

QJsonValue stripInternalRecursive(const QJsonValue &value)
{
    if (value.isObject()) return stripObject(value.toObject());
    if (value.isArray()) return stripArray(value.toArray());
    return value;
}

bool hasInternalFields(const QJsonValue &value)
{
    if (value.isObject()) {
        const QJsonObject object = value.toObject();
        for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
            if (it.key().startsWith(QLatin1Char('_'))) return true;
            if (hasInternalFields(it.value())) return true;
        }
        return false;
    }
    if (value.isArray()) {
        for (const QJsonValue &entry : value.toArray())
            if (hasInternalFields(entry)) return true;
    }
    return false;
}

}  // namespace

QJsonObject hypervisor::OutboxSender::rebuildContractPayload(const QJsonObject &batch)
{
    // 根骨架先过关：schema 不是 telemetry.v1 就不知道边该按哪份契约解析，
    // 宁可整批不发（fail-closed），而不是"看起来像就发"。
    if (batch.value(QStringLiteral("schema")).toString() != QLatin1String("orpi.telemetry.v1"))
        return {};
    const QJsonValue deviceId = batch.value(QStringLiteral("device_id"));
    const QJsonValue edgeId = batch.value(QStringLiteral("edge_id"));
    if (!deviceId.isString() || !edgeId.isString()) return {};
    if (!isIntegerValue(batch.value(QStringLiteral("sent_at")))) return {};

    const QJsonObject window = rebuildWindow(batch.value(QStringLiteral("window")).toObject());
    if (window.isEmpty()) return {};
    const QJsonObject privacy = rebuildPrivacy(batch.value(QStringLiteral("privacy")).toObject());
    if (privacy.isEmpty()) return {};

    QJsonArray aggregates;
    const QJsonArray sourceAggregates = batch.value(QStringLiteral("aggregates")).toArray();
    for (const QJsonValue &value : sourceAggregates) {
        if (!value.isObject()) continue;
        const QJsonObject row = rebuildAggregate(value.toObject());
        if (row.isEmpty()) {
            qWarning("outbox: dropping aggregate row not matching telemetry.v1");
            continue;
        }
        aggregates.append(row);
    }
    if (aggregates.isEmpty()) {
        qWarning("outbox: no contract-valid aggregates left, refusing batch");
        return {};
    }

    QJsonObject out{
        {QStringLiteral("schema"), QStringLiteral("orpi.telemetry.v1")},
        {QStringLiteral("device_id"), deviceId},
        {QStringLiteral("edge_id"), edgeId},
        {QStringLiteral("sent_at"), batch.value(QStringLiteral("sent_at"))},
        {QStringLiteral("window"), window},
        {QStringLiteral("aggregates"), aggregates},
        {QStringLiteral("privacy"), privacy},
    };
    // advice 是可选数组：只保留契约允许的字段，行不合规就丢该行（不影响主数据）。
    const QJsonArray sourceAdvice = batch.value(QStringLiteral("advice")).toArray();
    if (!sourceAdvice.isEmpty()) {
        QJsonArray advice;
        for (const QJsonValue &value : sourceAdvice) {
            if (!value.isObject()) continue;
            const QJsonObject item = rebuildAdviceItem(value.toObject());
            if (item.isEmpty()) {
                qWarning("outbox: dropping advice item not matching telemetry.v1");
                continue;
            }
            advice.append(item);
        }
        if (!advice.isEmpty()) out.insert(QStringLiteral("advice"), advice);
    }
    return out;
}

QJsonObject hypervisor::OutboxSender::stripInternalFields(const QJsonObject &batch)
{
    // 深拷贝重建：不复用原对象的任何分支，避免共享引用把端内字段带出去。
    const QJsonObject out = stripObject(batch);
    if (hasInternalFields(out)) {
        // 理论上不可达（上面已递归剔除）；真发生时宁可整批不发也不泄漏。
        qWarning("outbox: internal fields survived stripping, dropping batch");
        return {};
    }
    return out;
}
