#include <QtTest>

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include "hypervisor/HypervisorEngine.h"
#include "hypervisor/HypervisorIpc.h"

using namespace hypervisor;

namespace {
constexpr qint64 kNow = 1762693200000LL;

QJsonObject request(const QString &method, const QJsonObject &params)
{
    return ipc::request(ipc::newId(), method, params);
}

QJsonObject recordParams(int moduleId, qint64 ts, int systolic)
{
    return {{QStringLiteral("record"), QStringLiteral("measurement.blood_pressure")},
            {QStringLiteral("module_id"), moduleId},
            {QStringLiteral("module_instance"), QStringLiteral("bp-1")},
            {QStringLiteral("ts_ms"), static_cast<double>(ts)},
            {QStringLiteral("source"), QStringLiteral("device")},
            {QStringLiteral("payload"), QJsonObject{{QStringLiteral("systolic"), systolic},
                                                     {QStringLiteral("diastolic"), 95},
                                                     {QStringLiteral("pulse"), 105}}}};
}

qint64 p95(QVector<qint64> samples)
{
    if (samples.isEmpty()) return 0;
    std::sort(samples.begin(), samples.end());
    const int index = qBound(0, static_cast<int>(samples.size() * 0.95), samples.size() - 1);
    return samples.at(index);
}
}  // namespace

// 方案 §11.2 端侧预算。阈值按最低配 Pi 3B 给；宿主开发机只作回归护栏。
class HypervisorPerfTest : public QObject {
    Q_OBJECT
private slots:
    void recordProcessingP95()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        QTemporaryDir analyticsDir;
        engine.setAnalyticsPath(analyticsDir.filePath(QStringLiteral("analytics.db")));
        HypervisorEngine::Session session;
        QVERIFY(engine.handle(request(QStringLiteral("hello"),
                                      {{QStringLiteral("uid"), QStringLiteral("perf-user")}}),
                              &session, kNow).value(QStringLiteral("ok")).toBool());
        for (int i = 0; i < 20; ++i)
            engine.handle(request(QStringLiteral("record"), recordParams(83, kNow - i * 1000, 120)),
                          &session, kNow);
        QVector<qint64> samples;
        for (int i = 100; i < 300; ++i) {
            QElapsedTimer timer;
            timer.start();
            const QJsonObject response = engine.handle(
                request(QStringLiteral("record"), recordParams(83, kNow - i * 1000, 121)),
                &session, kNow);
            QVERIFY(response.value(QStringLiteral("ok")).toBool());
            samples.append(timer.nsecsElapsed() / 1000);
        }
        const qint64 value = p95(samples);
        qInfo() << "record p95 (us):" << value;
        QVERIFY2(value < 2000, qPrintable(QStringLiteral("p95=%1us").arg(value)));
    }

    void localAdviceP95()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        QTemporaryDir analyticsDir;
        engine.setAnalyticsPath(analyticsDir.filePath(QStringLiteral("analytics.db")));
        HypervisorEngine::Session session;
        QVERIFY(engine.handle(request(QStringLiteral("hello"),
                                      {{QStringLiteral("uid"), QStringLiteral("perf-advice")}}),
                              &session, kNow).value(QStringLiteral("ok")).toBool());
        for (int i = 0; i < 3; ++i)
            engine.handle(request(QStringLiteral("record"), recordParams(83, kNow - i * 60000, 150)),
                          &session, kNow);
        QVector<qint64> samples;
        for (int i = 0; i < 200; ++i) {
            QElapsedTimer timer;
            timer.start();
            const QJsonObject response = engine.handle(
                request(QStringLiteral("advice.req"),
                        {{QStringLiteral("module_id"), 83},
                         {QStringLiteral("window_ms"), 300000}}),
                &session, kNow);
            QVERIFY(response.value(QStringLiteral("ok")).toBool());
            samples.append(timer.nsecsElapsed() / 1000);
        }
        const qint64 value = p95(samples);
        qInfo() << "advice p95 (us):" << value;
        QVERIFY2(value < 50000, qPrintable(QStringLiteral("p95=%1us").arg(value)));
    }

    void batchBuildP95()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        QTemporaryDir analyticsDir;
        engine.setAnalyticsPath(analyticsDir.filePath(QStringLiteral("analytics.db")));
        QTemporaryDir outbox;
        engine.setServerSideOutbox(outbox.filePath(QStringLiteral("outbox.jsonl")));
        // 未开群体分析时 report.now 会跳过 flush，测到的只是 prune（空测）。
        engine.setGroupAnalyticsEnabled(true);
        HypervisorEngine::Session sessions[5];
        for (int i = 0; i < 5; ++i) {
            sessions[i].bound = true;
            sessions[i].userKey = QStringLiteral("%1").arg(i, 2, 16, QLatin1Char('0')).repeated(16);
            for (int j = 0; j < 3; ++j) {
                QVERIFY(engine.handle(request(QStringLiteral("record"),
                                              recordParams(83, kNow - j * 60000, 150)),
                                      &sessions[i], kNow)
                            .value(QStringLiteral("ok")).toBool());
            }
        }
        QVector<qint64> samples;
        for (int i = 0; i < 20; ++i) {
            QElapsedTimer timer;
            timer.start();
            const QJsonObject response = engine.handle(
                request(QStringLiteral("report.now"), {{QStringLiteral("reason"), QStringLiteral("manual")}}),
                &sessions[0], kNow);
            QVERIFY(response.value(QStringLiteral("ok")).toBool());
            samples.append(timer.nsecsElapsed() / 1000);
        }
        const qint64 value = p95(samples);
        qInfo() << "batch p95 (us):" << value;
        QVERIFY2(value < 100000, qPrintable(QStringLiteral("p95=%1us").arg(value)));
    }
};

QTEST_MAIN(HypervisorPerfTest)
#include "hypervisor_perf_test.moc"
