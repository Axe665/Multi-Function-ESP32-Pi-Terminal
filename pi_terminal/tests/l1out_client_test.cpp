#include <QtTest>

#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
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

    void buildPayloadCarriesRequestId()
    {
        const QJsonArray metrics{QJsonObject{
            {QStringLiteral("metric"), QStringLiteral("measurement.blood_pressure.systolic")},
            {QStringLiteral("window_ms"), 300000},
            {QStringLiteral("n"), 3},
            {QStringLiteral("mean"), 132.4},
            {QStringLiteral("slope"), 0.31},
            {QStringLiteral("z"), 1.8},
        }};
        // 契约 request.v1 的 required 含 request_id，且必须是 UUID。
        const QJsonObject first = L1OutClient::buildPayload(metrics, QStringLiteral("zh-CN"));
        const QString id = first.value(QStringLiteral("request_id")).toString();
        QVERIFY2(QRegularExpression(
                     QStringLiteral("^[0-9a-f]{8}-[0-9a-f]{4}-[1-5][0-9a-f]{3}-"
                                    "[89ab][0-9a-f]{3}-[0-9a-f]{12}$"))
                     .match(id).hasMatch(),
                 qPrintable(id));
        // 每次请求一个新 id，避免边侧去重把新请求吞掉。
        const QJsonObject second = L1OutClient::buildPayload(metrics, QStringLiteral("zh-CN"));
        QVERIFY(second.value(QStringLiteral("request_id")).toString() != id);
        // 需要重放/测试时可指定固定 id。
        const QJsonObject fixed = L1OutClient::buildPayload(
            metrics, QStringLiteral("zh-CN"), QStringLiteral("3f6c1d2e-4b5a-4c7d-8e9f-0a1b2c3d4e5f"));
        QCOMPARE(fixed.value(QStringLiteral("request_id")).toString(),
                 QStringLiteral("3f6c1d2e-4b5a-4c7d-8e9f-0a1b2c3d4e5f"));
    }

    // 方案 §0.2/§4.5：个性化关闭后即使 L1-out 开关为开也不出端。
    void l1OutRequiresBothSwitches()
    {
        QVERIFY(L1OutClient::allowed(true, true, true));
        QVERIFY(!L1OutClient::allowed(false, true, true));
        QVERIFY(!L1OutClient::allowed(true, false, true));
        QVERIFY(!L1OutClient::allowed(true, true, false));
        QVERIFY(!L1OutClient::allowed(true, false, false));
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
