#include "hypervisor/HypervisorOutboxSender.h"

#include <QDateTime>
#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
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
    mqtt.caFile = config_.mqttCaFile;
    mqtt.certFile = config_.mqttCertFile;
    mqtt.keyFile = config_.mqttKeyFile;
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
        reply->deleteLater();
        if (ok) {
            store.markOutboxSent(row.id, now);
            ++delivered_;
        } else {
            store.markOutboxFailed(row.id, row.tries + 1, now + backoffMs(row.tries + 1));
            ++failed_;
        }
    });
}

}  // namespace hypervisor
