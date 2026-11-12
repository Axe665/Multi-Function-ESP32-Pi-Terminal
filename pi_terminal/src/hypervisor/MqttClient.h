#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <tuple>
#include <QObject>
#include <QQueue>
#include <QString>

class QSslSocket;
class QTimer;

// 方案 §4.6/§8.2：最小 MQTT 3.1.1 客户端（QoS1 PUBLISH）。
// 只为端侧 outbox 上报服务：CONNECT / PUBLISH / PUBACK / PINGREQ / DISCONNECT。
// TLS1.3 + mTLS；未配置 broker 时由调用方回退 HTTPS。
class MqttClient : public QObject {
    Q_OBJECT
public:
    struct Config {
        QString host;
        quint16 port = 8883;
        QString topic = QStringLiteral("orpi/v1/{deviceId}/telemetry");
        QString clientId;
        QString caFile;
        QString certFile;
        QString keyFile;
        // 方案 §4.6-4：边/云返回建议的订阅主题。
        QString adviceTopic;
        // 方案 v2.3(1) §5.2：边→端的两条下行主题。
        QString cmdTopic;    // report_now / set_cadence / ping
        QString ackTopic;    // {batch_id, accepted, code}
        // 方案 §8.4：证书固定（SHA256 hex，可带冒号）；空表示只校 CA。
        QString certificatePin;
        bool useTls = true;
        int keepAliveSeconds = 60;
    };

    explicit MqttClient(QObject *parent = nullptr);
    ~MqttClient() override;

    // 新配置视为重新配对/换证书：清掉吊销熔断。
    void setConfig(const Config &config) { config_ = config; revoked_ = false; }
    bool configured() const { return !config_.host.isEmpty(); }
    bool isReady() const { return ready_; }
    // 正在握手/已连上（用于避免每个 tick 都重建连接）。
    bool connecting() const;
    bool subscribed() const { return subscribed_; }
    QString adviceTopic() const { return config_.adviceTopic; }
    QString cmdTopic() const { return config_.cmdTopic; }
    QString ackTopic() const { return config_.ackTopic; }
    int keepAliveMisses() const { return keepAliveMisses_; }

    // 纯函数：便于协议单测。
    static QByteArray encodeConnect(const QString &clientId, int keepAliveSeconds,
                                    bool cleanSession = true);
    // retain 对应固定头的 RETAIN 位（方案 §5.2：status 主题要 retained）。
    static QByteArray encodePublish(const QString &topic, const QByteArray &payload,
                                    quint16 packetId, int qos = 1, bool retain = false);
    static QByteArray encodePing();
    // 方案 §4.6-4：订阅占位（MQTT 3.1.1 SUBSCRIBE，QoS 1）。实际订阅等边侧契约。
    static QByteArray encodeSubscribe(const QString &topic, quint16 packetId);
    static QByteArray encodePuback(quint16 packetId);
    // 解码 PUBLISH 的 body（固定头之后的部分）；返回 topic/payload/qos/packetId。
    static bool decodePublishFrame(const QByteArray &body, quint8 header, QString *topic,
                                   QByteArray *payload, quint16 *packetId, int *qos);
    static QByteArray encodeDisconnect();
    static QByteArray encodeRemainingLength(int length);
    static int decodeRemainingLength(const QByteArray &data, int *offset);

    void connectToBroker();
    void disconnectFromBroker();
    // 返回 packetId；0 表示未配置/队列满/尚未就绪（未就绪时入队）。
    quint16 publish(const QString &topic, const QByteArray &payload, bool retain = false);

signals:
    void ready();
    void closed();
    void errorOccurred(const QString &message);
    void published(quint16 packetId);
    // 方案 §4.6-4：边/云返回的集体化建议（topic + payload）。
    void messageReceived(const QString &topic, const QByteArray &payload);

private:
    void sendConnect();
    void onConnected();
    void startKeepAlive();
    void stopKeepAlive();
    void onKeepAlive();
    void onReadyRead();
    quint16 sendPublish(const QString &topic, const QByteArray &payload, bool retain = false);
    void flushQueue();
    void writeFrame(const QByteArray &frame);

    QSslSocket *socket_ = nullptr;
    Config config_;
    bool ready_ = false;
    // 方案 §5.7.6：证书被吊销后停止重连，等待重新配对。
    bool revoked_ = false;
    QByteArray readBuffer_;
    quint16 nextPacketId_ = 1;
    // (topic, payload, retain)：未就绪时的发送队列。
    QQueue<std::tuple<QString, QByteArray, bool>> queue_;
    QHash<quint16, QByteArray> inflight_;
    QList<quint16> subscriptionIds_;
    bool subscribed_ = false;
    QTimer *keepAliveTimer_ = nullptr;
    bool pingPending_ = false;
    int keepAliveMisses_ = 0;
};
