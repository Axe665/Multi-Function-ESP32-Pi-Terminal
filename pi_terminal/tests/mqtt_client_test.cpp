#include <QtTest>

#include <QHostAddress>
#include <QSignalSpy>
#include <QTcpServer>
#include <QStringList>
#include <QTcpSocket>

#include "hypervisor/MqttClient.h"

namespace {
// 最小假 broker：只处理 CONNECT → CONNACK、PUBLISH → PUBACK。
class FakeBroker : public QObject {
public:
    FakeBroker()
    {
        server.listen(QHostAddress::LocalHost, 0);
        connect(&server, &QTcpServer::newConnection, this, [this] {
            peer = server.nextPendingConnection();
            connect(peer, &QTcpSocket::readyRead, this, [this] { onData(); });
        });
    }
    quint16 port() const { return server.serverPort(); }

    QByteArray connectFrame;
    QByteArray publishFrame;
    quint16 publishedId = 0;
    quint8 lastPublishHeader = 0;
    QStringList subscribedTopics;

private:
    void onData()
    {
        buffer += peer->readAll();
        while (buffer.size() >= 2) {
            const quint8 header = static_cast<quint8>(buffer.at(0));
            int offset = 1;
            const int remaining = MqttClient::decodeRemainingLength(buffer, &offset);
            if (remaining < 0 || buffer.size() < offset + remaining) return;
            const QByteArray body = buffer.mid(offset, remaining);
            buffer.remove(0, offset + remaining);
            if ((header & 0xF0) == 0x10) {
                connectFrame = body;
                peer->write(QByteArrayLiteral("\x20\x02\x00\x00"));
            } else if ((header & 0xF0) == 0x80) {  // SUBSCRIBE → 回 SUBACK
                if (body.size() < 2) continue;
                const quint16 id = static_cast<quint16>(
                    (static_cast<quint8>(body.at(0)) << 8) | static_cast<quint8>(body.at(1)));
                if (body.size() >= 4) {
                    const int topicLength = (static_cast<quint8>(body.at(2)) << 8)
                        | static_cast<quint8>(body.at(3));
                    if (body.size() >= 4 + topicLength)
                        subscribedTopics.append(QString::fromUtf8(body.mid(4, topicLength)));
                }
                QByteArray ack;
                ack.append(static_cast<char>(0x90));
                ack.append(static_cast<char>(0x03));
                ack.append(static_cast<char>((id >> 8) & 0xFF));
                ack.append(static_cast<char>(id & 0xFF));
                ack.append(static_cast<char>(0x01));
                peer->write(ack);
            } else if ((header & 0xF0) == 0x30) {
                publishFrame = body;
                lastPublishHeader = header;
                if (body.size() >= 4) {
                    const int topicLength = (static_cast<quint8>(body.at(0)) << 8)
                        | static_cast<quint8>(body.at(1));
                    if (body.size() >= topicLength + 4) {
                        const quint16 id = static_cast<quint16>(
                            (static_cast<quint8>(body.at(topicLength + 2)) << 8)
                            | static_cast<quint8>(body.at(topicLength + 3)));
                        publishedId = id;
                        QByteArray ack;
                        ack.append(static_cast<char>(0x40));
                        ack.append(static_cast<char>(0x02));
                        ack.append(static_cast<char>((id >> 8) & 0xFF));
                        ack.append(static_cast<char>(id & 0xFF));
                        peer->write(ack);
                    }
                }
            }
        }
    }

    QTcpServer server;
    QTcpSocket *peer = nullptr;
    QByteArray buffer;
};
}  // namespace

class MqttClientTest : public QObject {
    Q_OBJECT
private slots:
    void encodesConnect()
    {
        const QByteArray frame = MqttClient::encodeConnect(QStringLiteral("orpi-test"), 60);
        QVERIFY(frame.startsWith(QByteArrayLiteral("\x10")));
        int offset = 1;
        const int remaining = MqttClient::decodeRemainingLength(frame, &offset);
        QCOMPARE(remaining, frame.size() - offset);
        QVERIFY(frame.mid(offset, 6) == QByteArrayLiteral("\x00\x04MQTT"));
        QCOMPARE(static_cast<quint8>(frame.at(offset + 6)), quint8(4));  // 3.1.1
        QCOMPARE(static_cast<quint8>(frame.at(offset + 7)), quint8(0x02));  // clean
        QVERIFY(frame.endsWith(QByteArrayLiteral("\x00\x09orpi-test")));
    }

    void encodesPublishQos1()
    {
        const QByteArray frame =
            MqttClient::encodePublish(QStringLiteral("orpi/ingest"), QByteArrayLiteral("{}"), 7);
        QCOMPARE(static_cast<quint8>(frame.at(0)), quint8(0x32));
        int offset = 1;
        const int remaining = MqttClient::decodeRemainingLength(frame, &offset);
        QCOMPARE(remaining, frame.size() - offset);
        QVERIFY(frame.mid(offset + 2, 11) == QByteArrayLiteral("orpi/ingest"));
        QCOMPARE(static_cast<quint8>(frame.at(frame.size() - 4)), quint8(0));
        QCOMPARE(static_cast<quint8>(frame.at(frame.size() - 3)), quint8(7));
    }

    void remainingLengthRoundTrip()
    {
        for (const int value : {0, 127, 128, 16383, 16384, 2097151}) {
            const QByteArray encoded = MqttClient::encodeRemainingLength(value);
            int offset = 0;
            QCOMPARE(MqttClient::decodeRemainingLength(encoded, &offset), value);
            QCOMPARE(offset, encoded.size());
        }
    }

    // 端到端（明文）：CONNECT → CONNACK → PUBLISH(QoS1) → PUBACK。
    void publishesToBroker()
    {
        FakeBroker broker;
        MqttClient client;
        MqttClient::Config config;
        config.host = QStringLiteral("127.0.0.1");
        config.port = broker.port();
        config.clientId = QStringLiteral("orpi-test");
        config.useTls = false;
        client.setConfig(config);

        QSignalSpy readySpy(&client, &MqttClient::ready);
        QSignalSpy publishedSpy(&client, &MqttClient::published);
        client.connectToBroker();
        QVERIFY(readySpy.wait(3000) || readySpy.count() > 0);
        QTRY_VERIFY(!broker.connectFrame.isEmpty());

        QVERIFY(client.publish(QStringLiteral("orpi/ingest"), QByteArrayLiteral("{\"k\":1}")) > 0);
        QTRY_VERIFY(!broker.publishFrame.isEmpty());
        QTRY_VERIFY(publishedSpy.count() > 0);
        QCOMPARE(publishedSpy.first().at(0).toInt(), int(broker.publishedId));
        QVERIFY(broker.publishFrame.endsWith(QByteArrayLiteral("{\"k\":1}")));
    }

    // 方案 v2.3(1) §5.2：status 主题要 RETAIN 位（固定头 0x30|qos<<1|retain）。
    void encodesRetainedPublish()
    {
        const QByteArray frame = MqttClient::encodePublish(
            QStringLiteral("orpi/v1/dev-1/status"), QByteArrayLiteral("{}"), 3, 1, true);
        QCOMPARE(static_cast<quint8>(frame.at(0)), quint8(0x33));
        const QByteArray plain = MqttClient::encodePublish(
            QStringLiteral("orpi/v1/dev-1/status"), QByteArrayLiteral("{}"), 3, 1, false);
        QCOMPARE(static_cast<quint8>(plain.at(0)), quint8(0x32));
    }

    // 真发一次 retained：假 broker 记录固定头，确认 RETAIN 位真的发出去了。
    void publishesRetainedToBroker()
    {
        FakeBroker broker;
        MqttClient client;
        MqttClient::Config config;
        config.host = QStringLiteral("127.0.0.1");
        config.port = broker.port();
        config.clientId = QStringLiteral("orpi-status");
        config.useTls = false;
        client.setConfig(config);
        QSignalSpy readySpy(&client, &MqttClient::ready);
        client.connectToBroker();
        QVERIFY(readySpy.wait(3000) || readySpy.count() > 0);
        QVERIFY(client.publish(QStringLiteral("orpi/v1/dev-1/status"),
                               QByteArrayLiteral("{\"schema\":\"orpi.status.v1\"}"),
                               true) > 0);
        QTRY_VERIFY(!broker.publishFrame.isEmpty());
        QCOMPARE(broker.lastPublishHeader & 0x01, quint8(0x01));
    }

    // 方案 v2.3(1) §5.2：advice / cmd / ack 三条下行主题都要订阅。
    void subscribesAllDownlinkTopics()
    {
        FakeBroker broker;
        MqttClient client;
        MqttClient::Config config;
        config.host = QStringLiteral("127.0.0.1");
        config.port = broker.port();
        config.clientId = QStringLiteral("orpi-subs");
        config.useTls = false;
        config.adviceTopic = QStringLiteral("orpi/v1/dev-1/advice");
        config.cmdTopic = QStringLiteral("orpi/v1/dev-1/cmd");
        config.ackTopic = QStringLiteral("orpi/v1/dev-1/ack");
        client.setConfig(config);
        QSignalSpy readySpy(&client, &MqttClient::ready);
        client.connectToBroker();
        QVERIFY(readySpy.wait(3000) || readySpy.count() > 0);
        QTRY_COMPARE(broker.subscribedTopics.size(), 3);
        QVERIFY(broker.subscribedTopics.contains(QStringLiteral("orpi/v1/dev-1/advice")));
        QVERIFY(broker.subscribedTopics.contains(QStringLiteral("orpi/v1/dev-1/cmd")));
        QVERIFY(broker.subscribedTopics.contains(QStringLiteral("orpi/v1/dev-1/ack")));
        QTRY_VERIFY(client.subscribed());
    }

    // 未就绪时入队，连上后自动发出。
    // 方案 §4.6-4：订阅包（SUBSCRIBE QoS1）。
    void encodesSubscribe()
    {
        const QByteArray frame = MqttClient::encodeSubscribe(QStringLiteral("orpi/advice"), 7);
        QVERIFY(frame.size() > 4);
        QCOMPARE(static_cast<quint8>(frame.at(0)), quint8(0x82));
        int offset = 1;
        const int remaining = MqttClient::decodeRemainingLength(frame, &offset);
        // packetId(2) + topicLen(2) + topic(11) + qos(1)
        QCOMPARE(remaining, 2 + 2 + 11 + 1);
        QCOMPARE(static_cast<quint8>(frame.at(offset)), quint8(0));
        QCOMPARE(static_cast<quint8>(frame.at(offset + 1)), quint8(7));
        QCOMPARE(static_cast<quint8>(frame.at(offset + 2)), quint8(0));
        QCOMPARE(static_cast<quint8>(frame.at(offset + 3)), quint8(11));
        QCOMPARE(frame.mid(offset + 4, 11), QByteArray("orpi/advice"));
        QCOMPARE(static_cast<quint8>(frame.at(offset + 15)), quint8(1));
    }

    // 方案 §4.6-4：解码 PUBLISH（QoS1）并回 PUBACK。
    void decodesPublishFrame()
    {
        const QByteArray frame =
            MqttClient::encodePublish(QStringLiteral("orpi/advice/dev-1"),
                                      QByteArrayLiteral("{\"advice\":[]}"), 9, 1);
        int offset = 1;
        const int remaining = MqttClient::decodeRemainingLength(frame, &offset);
        const quint8 header = static_cast<quint8>(frame.at(0));
        const QByteArray body = frame.mid(offset, remaining);
        QString topic;
        QByteArray payload;
        quint16 packetId = 0;
        int qos = -1;
        QVERIFY(MqttClient::decodePublishFrame(body, header, &topic, &payload, &packetId, &qos));
        QCOMPARE(topic, QStringLiteral("orpi/advice/dev-1"));
        QCOMPARE(payload, QByteArrayLiteral("{\"advice\":[]}"));
        QCOMPARE(packetId, quint16(9));
        QCOMPARE(qos, 1);
        QCOMPARE(MqttClient::encodePuback(9), QByteArray::fromHex("40020009"));
    }

    void encodesPing()
    {
        QCOMPARE(MqttClient::encodePing(), QByteArray::fromHex("c000"));
        QCOMPARE(MqttClient::encodeDisconnect(), QByteArray::fromHex("e000"));
    }

    void queuesBeforeReady()
    {
        FakeBroker broker;
        MqttClient client;
        MqttClient::Config config;
        config.host = QStringLiteral("127.0.0.1");
        config.port = broker.port();
        config.clientId = QStringLiteral("orpi-queue");
        config.useTls = false;
        client.setConfig(config);
        QVERIFY(client.publish(QStringLiteral("orpi/ingest"), QByteArrayLiteral("{}")) == 0); // 就绪前入队
        QSignalSpy publishedSpy(&client, &MqttClient::published);
        client.connectToBroker();
        QTRY_VERIFY(publishedSpy.count() > 0);
    }

    // 方案 §5.8：明文只允许本机假 broker；非回环 host 一律拒绝降级，
    // 环境变量/配置注入不能把远端遥测链路变成明文。
    void refusesPlaintextToRemoteBroker()
    {
        MqttClient client;
        MqttClient::Config config;
        config.host = QStringLiteral("192.0.2.10");  // TEST-NET-1，不可路由
        config.useTls = false;
        client.setConfig(config);
        QSignalSpy errorSpy(&client, &MqttClient::errorOccurred);
        client.connectToBroker();
        QCOMPARE(errorSpy.count(), 1);
        QCOMPARE(errorSpy.first().at(0).toString(), QStringLiteral("mqtt_plaintext_refused"));
        QVERIFY(!client.connecting());
    }

    // 方案 §8.4：pin 与显式 CA 都缺时不再静默退回系统 CA，直接拒绝连接。
    void refusesTlsWithoutPinOrCa()
    {
        MqttClient client;
        MqttClient::Config config;
        config.host = QStringLiteral("127.0.0.1");
        config.useTls = true;
        client.setConfig(config);
        QSignalSpy errorSpy(&client, &MqttClient::errorOccurred);
        client.connectToBroker();
        QCOMPARE(errorSpy.count(), 1);
        QCOMPARE(errorSpy.first().at(0).toString(),
                 QStringLiteral("certificate_trust_not_configured"));
        QVERIFY(!client.connecting());
    }
};

QTEST_MAIN(MqttClientTest)
#include "mqtt_client_test.moc"
