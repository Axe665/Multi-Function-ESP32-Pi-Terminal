#include <QtTest>

#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>

#include "core/L1OutClient.h"

class L1OutClientTest : public QObject {
    Q_OBJECT
private slots:
    // 方案 §4.5：载荷只允许 L1-out 字段，min/max/subject 即使上游误传也不能出端。
    void buildPayloadKeepsOnlyL1OutFields()
    {
        const QJsonArray metrics{QJsonObject{
            {QStringLiteral("metric"), QStringLiteral("measurement.blood_pressure.systolic")},
            {QStringLiteral("window_ms"), 300000},
            {QStringLiteral("n"), 3},
            {QStringLiteral("mean"), 132.4},
            {QStringLiteral("slope"), 0.31},
            {QStringLiteral("z"), 1.8},
            {QStringLiteral("min"), 90},
            {QStringLiteral("max"), 190},
            {QStringLiteral("subject"), QStringLiteral("00112233445566778899aabbccddeeff")},
        }};
        const QJsonObject payload = L1OutClient::buildPayload(metrics, QStringLiteral("zh-CN"));
        QCOMPARE(payload.value(QStringLiteral("schema")).toString(),
                 QStringLiteral("orpi.model.request.v1"));
        QCOMPARE(payload.value(QStringLiteral("task")).toString(), QStringLiteral("trend_advice"));
        QCOMPARE(payload.value(QStringLiteral("data_class")).toString(), QStringLiteral("L1-out"));
        QCOMPARE(payload.value(QStringLiteral("locale")).toString(), QStringLiteral("zh-CN"));
        QCOMPARE(payload.value(QStringLiteral("max_tokens")).toInt(), 256);
        const QJsonObject metric = payload.value(QStringLiteral("metrics")).toArray()
                                       .first().toObject();
        QVERIFY(metric.contains(QStringLiteral("mean")));
        QVERIFY(metric.contains(QStringLiteral("slope")));
        QVERIFY(metric.contains(QStringLiteral("z")));
        QVERIFY(metric.contains(QStringLiteral("n")));
        QVERIFY(metric.contains(QStringLiteral("window_ms")));
        QVERIFY(!metric.contains(QStringLiteral("min")));
        QVERIFY(!metric.contains(QStringLiteral("max")));
        QVERIFY(!metric.contains(QStringLiteral("subject")));
    }

    void unconfiguredClientFallsBackToLocal()
    {
        L1OutClient client;
        QVERIFY(!client.configured());
        QSignalSpy spy(&client, &L1OutClient::completed);
        client.request({}, QStringLiteral("zh-CN"));
        QCOMPARE(spy.count(), 1);
        QVERIFY(spy.first().at(0).toList().isEmpty());
        QVERIFY(!spy.first().at(1).toString().isEmpty());
    }

    void configIsValidated()
    {
        L1OutClient client;
        L1OutClient::Config config;
        config.endpoint = QUrl(QStringLiteral("https://edge.example:8443/v1/model/trend"));
        client.setConfig(config);
        QVERIFY(client.configured());
        client.setConfig({});
        QVERIFY(!client.configured());
    }
};

QTEST_MAIN(L1OutClientTest)
#include "l1out_client_test.moc"
