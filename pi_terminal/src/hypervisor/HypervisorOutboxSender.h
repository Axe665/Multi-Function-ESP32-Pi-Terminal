#pragma once

#include "hypervisor/AdviceModel.h"
#include "hypervisor/MqttClient.h"
#include "hypervisor/HypervisorAnalyticsStore.h"

#include <QObject>
#include <QString>
#include <QUrl>

class QNetworkAccessManager;

namespace hypervisor {

// 方案 §4.6：server-side 聚合包出端队列。端侧先做 HTTPS 过渡（边侧 ingest），
// MQTT TLS1.3 + mTLS 待边侧客户端库接入后替换；无 endpoint 时只留在本地 outbox。
class OutboxSender : public QObject {
    Q_OBJECT
public:
    struct Config {
        QUrl endpoint;
        QString caFile;
        QString certFile;
        QString keyFile;
        // 方案 §4.6：配置了 broker 时优先 MQTT（TLS+mTLS），否则走 HTTPS。
        QString mqttHost;
        quint16 mqttPort = 8883;
        QString mqttTopic = QStringLiteral("orpi/v1/{deviceId}/telemetry");
        // 边/云返回建议的订阅主题（契约未定，先占位）。
        QString mqttAdviceTopic;
        QString mqttCaFile;
        QString mqttCertFile;
        QString mqttKeyFile;
        // 方案 §8.4：边证书 SHA256 固定（可带冒号）。
        QString mqttCertificatePin;
        // 方案 §4.6-4：返回建议只带 edge_id/device_id；端侧校验防串路。
        QString deviceId = QStringLiteral("orpi-terminal");
        QString edgeId = QStringLiteral("local-edge");
    };

    explicit OutboxSender(QObject *parent = nullptr);
    void setConfig(const Config &config);
    bool configured() const
    {
        return !config_.mqttHost.isEmpty()
            || (config_.endpoint.isValid() && !config_.endpoint.isEmpty());
    }
    Config config() const { return config_; }
    // 方案 §4.6/§4.8：health 暴露 MQTT 通道状态，便于部署排查“为什么不出端”。
    bool mqttConfigured() const { return !config_.mqttHost.isEmpty(); }
    bool mqttReady() const { return mqtt_ && mqtt_->isReady(); }
    bool mqttSubscribed() const { return mqtt_ && mqtt_->subscribed(); }
    int mqttKeepAliveMisses() const { return mqtt_ ? mqtt_->keepAliveMisses() : 0; }
    QString mqttAdviceTopic() const { return config_.mqttAdviceTopic; }
    int identityMismatch() const { return identityMismatch_; }
    // 与 ServerSideAggregator 的 device_id/edge_id 对齐；用于校验返回归属。
    void setIdentity(const QString &deviceId, const QString &edgeId);
    QString mqttLastError() const { return mqttLastError_; }

    // 取最多 10 条到期记录异步发送；返回本次发起的条数。
    int flush(AnalyticsStore &store, qint64 nowMs);
    int delivered() const { return delivered_; }
    int failed() const { return failed_; }
    int edgeAdvice() const { return edgeAdvice_; }

    // 方案 §4.6-4：边/云返回的集体化建议只带 edge/device/module，不带 subject。
    // 纯函数，便于白名单单测；非法条目（空文本/未知 risk/越界 confidence）丢弃。
    static QVector<AdviceItem> parseAdviceResponse(const QByteArray &body, int *moduleId = nullptr,
                                                   QString *deviceId = nullptr,
                                                   QString *edgeId = nullptr);

private:
    // QoS1 的 PUBACK 还没回来的行：断线/超时要回退重试，不能一直挂着。
    struct MqttInflight {
        qint64 rowId = 0;
        qint64 sentAtMs = 0;
        int tries = 0;
    };
    void send(AnalyticsStore &store, const AnalyticsStore::OutboxRow &row);
    void ingestAdvice(AnalyticsStore &store, const QByteArray &body, qint64 nowMs);
    void failAllInflight(qint64 nowMs);
    void expireInflight(qint64 nowMs);
    QNetworkAccessManager *manager_ = nullptr;
    MqttClient *mqtt_ = nullptr;
    AnalyticsStore *store_ = nullptr;
    QHash<quint16, MqttInflight> mqttInflight_;
    static constexpr qint64 kPubackTimeoutMs = 60000;
    Config config_;
    int delivered_ = 0;
    int failed_ = 0;
    int edgeAdvice_ = 0;
    int identityMismatch_ = 0;
    QString mqttLastError_;
};

}  // namespace hypervisor
