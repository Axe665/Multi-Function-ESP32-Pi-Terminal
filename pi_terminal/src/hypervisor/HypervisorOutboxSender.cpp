#include "hypervisor/HypervisorOutboxSender.h"
#include "hypervisor/HypervisorTextFilter.h"

#include <QDateTime>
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
constexpr int kTimeoutMs = 15000;
constexpr int kBatch = 10;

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
    });
    connect(mqtt_, &MqttClient::published, this, [this](quint16 packetId) {
        if (!store_) return;
        const auto it = mqttInflight_.constFind(packetId);
        if (it == mqttInflight_.constEnd()) return;
        const qint64 rowId = it->rowId;
        mqttInflight_.remove(packetId);
        if (store_->markOutboxSent(rowId, QDateTime::currentMSecsSinceEpoch())) ++delivered_;
    });
    // 方案 §4.6-4：边/云返回的集体化建议（MQTT 订阅）。
    connect(mqtt_, &MqttClient::messageReceived, this,
            [this](const QString &topic, const QByteArray &payload) {
        if (!store_) return;
        if (!config_.mqttAdviceTopic.isEmpty() && topic != config_.mqttAdviceTopic) return;
        ingestAdvice(*store_, payload, QDateTime::currentMSecsSinceEpoch());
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
    mqtt.caFile = config_.mqttCaFile;
    mqtt.certFile = config_.mqttCertFile;
    mqtt.keyFile = config_.mqttKeyFile;
    mqtt.certificatePin = config_.mqttCertificatePin;
    mqtt.useTls = true;
    mqtt_->setConfig(mqtt);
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
            mqtt_->connectToBroker();
            return 0;
        }
        int sent = 0;
        for (const AnalyticsStore::OutboxRow &row : rows) {
            const quint16 packetId = mqtt_->publish(config_.mqttTopic, row.payload.toUtf8());
            if (packetId == 0) continue;
            mqttInflight_.insert(packetId, MqttInflight{row.id, nowMs, row.tries});
            ++sent;
        }
        return sent;
    }
    for (const AnalyticsStore::OutboxRow &row : rows) send(store, row);
    return rows.size();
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
    QNetworkRequest request(config_.endpoint);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    QSslConfiguration ssl = request.sslConfiguration();
    ssl.setProtocol(QSsl::TlsV1_3);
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
            const QSslKey key(keyFile.readAll(), QSsl::Rsa, QSsl::Pem);
            if (!chain.isEmpty()) ssl.setLocalCertificateChain(chain);
            if (!key.isNull()) ssl.setPrivateKey(key);
        }
    }
    request.setSslConfiguration(ssl);

    QNetworkReply *reply = manager_->post(request, row.payload.toUtf8());
    QTimer::singleShot(kTimeoutMs, reply, [reply] {
        if (reply->isRunning()) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, &store, row, reply] {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const bool ok = reply->error() == QNetworkReply::NoError;
        const QByteArray body = reply->readAll();
        reply->deleteLater();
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
