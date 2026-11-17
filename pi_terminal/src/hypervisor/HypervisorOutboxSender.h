#pragma once

#include "hypervisor/AdviceModel.h"
#include "hypervisor/MqttClient.h"
#include "hypervisor/HypervisorAnalyticsStore.h"

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <functional>
#include <QUrl>

class QNetworkAccessManager;

namespace hypervisor {

// 方案 §4.6：server-side 聚合包出端队列。端侧先做 HTTPS 过渡（边侧 ingest），
// MQTT TLS1.3 + mTLS 待边侧客户端库接入后替换；无 endpoint 时只留在本地 outbox。
class OutboxSender : public QObject {
    Q_OBJECT
public:
    // 重投上限：超过即放弃该批次（删行 + 计入 dropped）。
    // 退避链 2/4/8/16/32/60 min，到 12 次累计约 8.7 小时；
    // 与「7 天保留期兜底」相比，这条让边持续拒收的数据更早腾出队列。
    static constexpr int kMaxOutboxTries = 12;

    struct Config {
        QUrl endpoint;
        QString caFile;
        QString certFile;
        QString keyFile;
        // 方案 §4.6：配置了 broker 时优先 MQTT（TLS+mTLS），否则走 HTTPS。
        QString mqttHost;
        quint16 mqttPort = 8883;
        QString mqttTopic = QStringLiteral("orpi/v1/{deviceId}/telemetry");
        // 边/云返回建议的订阅主题。
        QString mqttAdviceTopic;
        // 方案 v2.3(1) §5.2：status 是端→边 retained；cmd / ack 是边→端。
        QString mqttStatusTopic;
        QString mqttCmdTopic;
        QString mqttAckTopic;
        QString mqttCaFile;
        QString mqttCertFile;
        QString mqttKeyFile;
        // 方案 §8.4：边证书 SHA256 固定（可带冒号）。
        QString mqttCertificatePin;
        // 方案 §4.7/§8.4：HTTPS 兜底出端（endpoint 直连边）同样要做证书固定。
        // 为空时回退 mqttCertificatePin（Engine 目前只透传一个 pin，见报告）。
        QString certificatePin;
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
    QString mqttStatusTopic() const { return config_.mqttStatusTopic; }
    QString mqttCmdTopic() const { return config_.mqttCmdTopic; }
    QString mqttAckTopic() const { return config_.mqttAckTopic; }
    int identityMismatch() const { return identityMismatch_; }
    // 与 ServerSideAggregator 的 device_id/edge_id 对齐；用于校验返回归属。
    void setIdentity(const QString &deviceId, const QString &edgeId);
    QString mqttLastError() const { return mqttLastError_; }

    // 方案 §5.2：status/cmd/ack 是设备级链路，与「群体分析开关」无关。
    // 每 tick 保证 MQTT 连着；没连上就发起连接（批次仍只在开关打开时发）。
    void tick(qint64 nowMs);
    // 取最多 10 条到期记录异步发送；返回本次发起的条数。
    int flush(AnalyticsStore &store, qint64 nowMs);
    int delivered() const { return delivered_; }
    int failed() const { return failed_; }
    int dropped() const { return dropped_; }
    int edgeAdvice() const { return edgeAdvice_; }
    // 方案 v2.3(1) §5.2：status/cmd/ack 三条主题的自证计数（进 health）。
    int statusPublished() const { return statusPublished_; }
    int commandsHandled() const { return commandsHandled_; }
    int ackAccepted() const { return ackAccepted_; }
    int ackRejected() const { return ackRejected_; }
    // status 载荷由 engine 组装（版本/模块/队列深度都在它手里）。
    using StatusProvider = std::function<QByteArray(bool online)>;
    void setStatusProvider(StatusProvider provider) { statusProvider_ = std::move(provider); }
    // 立即（保留位）发一次 status；未配置/未连接返回 false。
    bool publishStatus();
    // 停机时发一次 online=false 的 retained，边不会一直看到「在线」。
    bool publishOfflineStatus();

    // 方案 §5.2：batch_id = SHA256(deviceId + from + to) 前 16 hex，由边计算；
    // 端只是按同一算法把自己的批次对回去。纯函数，便于单测。
    static QString batchIdFor(const QString &deviceId, const QByteArray &payload);
    // 出端前剔除端内字段：根 _subjects 与 aggregates[]._subjects（删除权用）。
    // 边仓 Aggregate 模型 extra=forbid，残留会让整批被拒（§4.6/§8.3）。
    static QJsonObject stripInternalFields(const QJsonObject &batch);

    // 方案 §4.6-4：边/云返回的集体化建议只带 edge/device/module，不带 subject。
    // 纯函数，便于白名单单测；非法条目（空文本/未知 risk/越界 confidence）丢弃。
    static QVector<AdviceItem> parseAdviceResponse(const QByteArray &body, int *moduleId = nullptr,
                                                   QString *deviceId = nullptr,
                                                   QString *edgeId = nullptr);

signals:
    // 边下发的命令（cmd 主题）；engine 负责执行并把结果写回 status/日志。
    void commandReceived(const QJsonObject &command);
    // 边的批次回执（ack 主题）；accepted=false 时已自动重新入队。
    void batchAcknowledged(const QString &batchId, bool accepted, const QString &code);

private:
    // 统一的重投入口：未超上限就走退避重试，超了则丢弃并计入 dropped。
    // 返回 true 表示该批次已被放弃（调用方不需要再做别的处置）。
    bool retryOrDrop(AnalyticsStore &store, qint64 rowId, int nextTries, qint64 nowMs);
    void handleCommand(const QByteArray &payload);
    void handleAck(const QByteArray &payload, qint64 nowMs);
    void pruneAckWindow(qint64 nowMs);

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
    int dropped_ = 0;
    int edgeAdvice_ = 0;
    int identityMismatch_ = 0;
    QString mqttLastError_;
    StatusProvider statusProvider_;
    QTimer *statusTimer_ = nullptr;
    // batch_id → 该批次在 outbox 里的原始行（10 min 窗口）。
    // rowId 与 tries 必须一起记：暂时性 ACK 失败时要对**原行**做退避重投
    // （markOutboxFailed），不能凭空插入新行——原行不处置的话它仍然是
    // sent_at=NULL 且 next_at 已过期，下一 tick 会被 pendingOutbox 再次取到。
    struct AckWindowEntry {
        QByteArray payload;
        qint64 sentAtMs = 0;
        qint64 rowId = 0;
        int tries = 0;
    };
    QHash<QString, AckWindowEntry> ackWindow_;
    int statusPublished_ = 0;
    int commandsHandled_ = 0;
    int ackAccepted_ = 0;
    int ackRejected_ = 0;
};

}  // namespace hypervisor
