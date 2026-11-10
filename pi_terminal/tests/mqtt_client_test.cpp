#include <QtTest>

#include <QHostAddress>
#include <QSignalSpy>
#include <QTcpServer>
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
            } else if ((header & 0xF0) == 0x30) {
                publishFrame = body;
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

    // 未就绪时入队，连上后自动发出。
    // 方案 §4.6-4：订阅包占位（SUBSCRIBE QoS1），实际订阅等边侧契约。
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
};

QTEST_MAIN(MqttClientTest)
#include "mqtt_client_test.moc"
