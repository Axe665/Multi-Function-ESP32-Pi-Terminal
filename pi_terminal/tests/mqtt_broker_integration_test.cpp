#include <QtTest>

#include <QFileInfo>
#include <QSignalSpy>

#include "hypervisor/MqttClient.h"

// 真实 mosquitto（TLS/mTLS）联调。默认 QSKIP；本机验证时：
//   ORPI_MQTT_TEST=1 ORPI_MQTT_CA=/tmp/mqtt-tls/ca.crt ...
class MqttBrokerIntegrationTest : public QObject {
    Q_OBJECT
private slots:
    void publishesOverMutualTls()
    {
        if (qEnvironmentVariableIsEmpty("ORPI_MQTT_TEST"))
            QSKIP("ORPI_MQTT_TEST 未设置；需要本地 TLS mosquitto");
        const QString ca = qEnvironmentVariable("ORPI_MQTT_CA", "/tmp/mqtt-tls/ca.crt");
        const QString cert = qEnvironmentVariable("ORPI_MQTT_CERT", "/tmp/mqtt-tls/client.crt");
        const QString key = qEnvironmentVariable("ORPI_MQTT_KEY", "/tmp/mqtt-tls/client.key");
        if (!QFileInfo::exists(ca) || !QFileInfo::exists(cert) || !QFileInfo::exists(key))
            QSKIP("证书文件不存在");

        MqttClient client;
        MqttClient::Config config;
        config.host = qEnvironmentVariable("ORPI_MQTT_HOST", "127.0.0.1");
        config.port = static_cast<quint16>(
            qEnvironmentVariable("ORPI_MQTT_PORT", "8883").toUShort());
        config.topic = QStringLiteral("orpi/ingest");
        config.clientId = QStringLiteral("orpi-it-%1").arg(
            QString::number(QCoreApplication::applicationPid()));
        config.caFile = ca;
        config.certFile = cert;
        config.keyFile = key;
        config.useTls = true;
        client.setConfig(config);

        QSignalSpy readySpy(&client, &MqttClient::ready);
        QSignalSpy publishedSpy(&client, &MqttClient::published);
        QSignalSpy errorSpy(&client, &MqttClient::errorOccurred);
        client.connectToBroker();
        QVERIFY2(readySpy.wait(8000) || readySpy.count() > 0,
                 qPrintable(errorSpy.isEmpty() ? QStringLiteral("no CONNACK")
                                               : errorSpy.last().at(0).toString()));
        QVERIFY(client.publish(QStringLiteral("orpi/ingest"),
                               QByteArrayLiteral("{\"schema\":\"orpi.telemetry.v1\"}")) > 0);
        QVERIFY2(publishedSpy.wait(5000) || publishedSpy.count() > 0,
                 qPrintable(errorSpy.isEmpty() ? QStringLiteral("no PUBACK")
                                               : errorSpy.last().at(0).toString()));
    }
};

QTEST_MAIN(MqttBrokerIntegrationTest)
#include "mqtt_broker_integration_test.moc"
