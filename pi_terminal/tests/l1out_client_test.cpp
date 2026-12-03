#include <QtTest>

#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QStringList>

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

    // 方案 §4.5：断网/未配置时回退本地，completed 要带回调用方的 requestId。
    void completedEchoesRequestId()
    {
        L1OutClient client;
        QSignalSpy spy(&client, &L1OutClient::completed);
        client.request({}, QStringLiteral("zh-CN"), QStringLiteral("42"));
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.first().at(2).toString(), QStringLiteral("42"));
    }

    // 方案 §4.5：相同指标不重复出端；否则至少间隔 5 min。
    void payloadThrottlesRepeatedMetrics()
    {
        const QJsonArray metrics{QJsonObject{
            {QStringLiteral("metric"), QStringLiteral("measurement.blood_pressure.systolic")},
            {QStringLiteral("window_ms"), 300000},
            {QStringLiteral("n"), 3},
            {QStringLiteral("mean"), 132.4},
            {QStringLiteral("slope"), 0.31},
            {QStringLiteral("z"), 1.8},
        }};
        const QByteArray first = L1OutClient::payloadSignature(metrics);
        QVERIFY(!first.isEmpty());
        QCOMPARE(L1OutClient::payloadSignature(metrics), first);
        // 完全相同的指标：即使过了 5 min 也不重复出端。
        QVERIFY(L1OutClient::throttled(1000000, 0, first, first));
        // 指标变化：距上次不足 5 min 仍节流。
        QJsonArray changed = metrics;
        QJsonObject metric = metrics.first().toObject();
        metric.insert(QStringLiteral("mean"), 140.0);
        changed.replace(0, metric);
        const QByteArray second = L1OutClient::payloadSignature(changed);
        QVERIFY(second != first);
        QVERIFY(L1OutClient::throttled(1000000, 999999 - 60000, first, second));
        // 超过 5 min：放行。
        QVERIFY(!L1OutClient::throttled(2000000, 2000000 - L1OutClient::kMinIntervalMs - 1,
                                        first, second));
        QVERIFY(!L1OutClient::throttled(2000000, 0, {}, second));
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

    // 方案 §0.2-12：续期请求的端侧契约与失败路径。
    void certificateRenewalContract()
    {
        L1OutClient client;
        QSignalSpy renewals(&client, &L1OutClient::renewalCompleted);
        QVERIFY(!client.requestCertificateRenewal());
        QCOMPARE(client.lastError(), QStringLiteral("renewal_unavailable"));
        QCOMPARE(renewals.count(), 1);
        QCOMPARE(renewals.first().at(1).toString(), QStringLiteral("renewal_unavailable"));

        L1OutClient::Config config;
        config.endpoint = QUrl(QStringLiteral("https://edge.example:8443/v1/model/trend"));
        config.certFile = QStringLiteral("/nonexistent/cert.pem");
        client.setConfig(config);
        QVERIFY(!client.requestCertificateRenewal());
        QCOMPARE(client.lastError(), QStringLiteral("current_certificate_unreadable"));

        // 纯函数：URL/载荷/PEM 校验。
        // 落盘路径不再有「<certFile>.renewed」这回事：续期成功直接替换原 certFile
        // （先备份 .bak），renewedCertificatePath() 已随之删除。
        QCOMPARE(L1OutClient::renewalUrl(config.endpoint).toString(),
                 QStringLiteral("https://edge.example:8443/v1/cert/renew"));
        const QJsonObject payload =
            L1OutClient::buildRenewalPayload(QByteArray::fromHex("00112233"));
        QCOMPARE(payload.value(QStringLiteral("schema")).toString(),
                 QStringLiteral("orpi.edge.cert-renew.v1"));
        QCOMPARE(payload.value(QStringLiteral("current_certificate_sha256")).toString(),
                 QStringLiteral("00112233"));
        QVERIFY(!L1OutClient::validateCertificatePem(QByteArrayLiteral("not a cert")));
        QVERIFY(!L1OutClient::validateCertificatePem(QByteArray()));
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

    // 方案 §4.5/§8.2：L1-out 载荷**只**允许 metric/window_ms/n/mean/slope/z，
    // 不得出现 subject/userId/min/max/std 等可识别字段或原始分布。
    // §8.1 硬规则：出端载荷出现 userId/userName/原始值序列即事故。
    void payloadHasNoIdentifyingFields()
    {
        const QJsonArray metrics{QJsonObject{
            {QStringLiteral("metric"), QStringLiteral("measurement.blood_pressure.systolic")},
            {QStringLiteral("window_ms"), 300000},
            {QStringLiteral("n"), 12},
            {QStringLiteral("mean"), 131.6},
            {QStringLiteral("slope"), 0.2},
            {QStringLiteral("z"), 1.4},
            // 以下即使上游误传，也不允许出端。
            {QStringLiteral("min"), 90},
            {QStringLiteral("max"), 190},
            {QStringLiteral("std"), 9.5},
            {QStringLiteral("subject"), QStringLiteral("0011223344556677")},
            {QStringLiteral("userId"), QStringLiteral("demo-01")},
            {QStringLiteral("user_name"), QStringLiteral("张三")},
        }};
        const QJsonObject payload = L1OutClient::buildPayload(metrics, QStringLiteral("zh-CN"));
        const QJsonArray sanitized = payload.value(QStringLiteral("metrics")).toArray();
        QCOMPARE(sanitized.size(), 1);
        const QJsonObject metric = sanitized.first().toObject();
        QStringList keys = metric.keys();
        keys.sort();
        QCOMPARE(keys, (QStringList{QStringLiteral("mean"), QStringLiteral("metric"),
                                    QStringLiteral("n"), QStringLiteral("slope"),
                                    QStringLiteral("window_ms"), QStringLiteral("z")}));
        for (const QString &forbidden :
             {QStringLiteral("subject"), QStringLiteral("userId"), QStringLiteral("user_name"),
              QStringLiteral("min"), QStringLiteral("max"), QStringLiteral("std")}) {
            QVERIFY2(!metric.contains(forbidden), qPrintable(forbidden));
        }
        // 顶层也不允许带身份/原始序列字段。
        for (const QString &forbidden :
             {QStringLiteral("subject"), QStringLiteral("userId"), QStringLiteral("raw")}) {
            QVERIFY2(!payload.contains(forbidden), qPrintable(forbidden));
        }
        QCOMPARE(payload.value(QStringLiteral("data_class")).toString(),
                 QStringLiteral("L1-out"));
    }

    // 方案 §4.5/§8.3：出端闸门 = configured && l1Out && personalization。
    // 任何一个关闭都必须在发 IPC 之前返回（宿主 HypervisorClient::
    // maybeRequestL1Out 的判定）。这里断言闸门纯函数与"未放行时本地兜底"：
    // 真正的"没有发出 IPC"需要 HypervisorClient 的 IPC 夹具（不在本文件范围）。
    void allowedFalseBlocksRequest()
    {
        QVERIFY(!L1OutClient::allowed(false, true, true));   // 未配置边
        QVERIFY(!L1OutClient::allowed(true, false, true));   // L1-out 关闭
        QVERIFY(!L1OutClient::allowed(true, true, false));   // 个性化关闭
        QVERIFY(L1OutClient::allowed(true, true, true));     // 三者全开才放行

        // 闸门为 false 时调用方走本地兜底：未配置的 client 只会同步回
        // completed(空, error)，不会尝试任何网络请求。
        L1OutClient client;
        QVERIFY(!L1OutClient::allowed(client.configured(), true, true));
        QSignalSpy spy(&client, &L1OutClient::completed);
        client.request({}, QStringLiteral("zh-CN"));
        QCOMPARE(spy.count(), 1);
        QVERIFY(spy.first().at(0).toList().isEmpty());
        QVERIFY(!spy.first().at(1).toString().isEmpty());
    }
};

QTEST_MAIN(L1OutClientTest)
#include "l1out_client_test.moc"
