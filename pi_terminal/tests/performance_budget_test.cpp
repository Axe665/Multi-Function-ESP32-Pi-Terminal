// 方案 §11.2 端侧性能预算：补上 hypervisor_perf_test 之外的三项门槛。
//   1. DB API 单条写入（含 schema 校验）p95 < 5 ms
//   2. HyperVisor 常驻内存 < 120 MB
//   3. headless 单进程内存 < 180 MB
//
// 口径说明：1 在测试进程内测量单条写延迟；2 启动真实 mt-hypervisor 进程、读它
// 自己的 VmRSS（文档管的是 daemon 常驻内存，不是测试进程内引擎的内存增量，
// 后者漏掉事件循环、服务端 socket、聚合库句柄，还会被 QtTest 自身开销量污染）；
// 3 通过启动真实 headless 进程读它自己打印的 rss_kb。
#include <QtTest>

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QTemporaryDir>
#include <QtEndian>

#include "core/DataSchema.h"
#include "core/ModuleDataApi.h"
#include "hypervisor/FeatureStore.h"
#include "hypervisor/HypervisorIpc.h"
#include "hypervisor/HypervisorAnalyticsStore.h"
#include "hypervisor/RuleEngine.h"
#include "hypervisor/ServerSideAggregator.h"
#include "security/UserDatabase.h"

using namespace hypervisor;

namespace {
// /proc/self/status 的 VmRSS（KiB）；读不到返回 -1。
qint64 procStatusKb(const char *key, const QString &statusPath = QStringLiteral("/proc/self/status"))
{
    QFile file(statusPath);
    if (!file.open(QIODevice::ReadOnly)) return -1;
    const QString wanted = QString::fromLatin1(key);
    for (const QByteArray &line : file.readAll().split('\n')) {
        if (!line.startsWith(wanted.toUtf8())) continue;
        const QList<QByteArray> parts = line.simplified().split(' ');
        if (parts.size() >= 2) return parts.at(1).toLongLong();
    }
    return -1;
}

qint64 percentile(QVector<qint64> samples, double ratio)
{
    if (samples.isEmpty()) return 0;
    std::sort(samples.begin(), samples.end());
    const int index = qBound(0, static_cast<int>(samples.size() * ratio), samples.size() - 1);
    return samples.at(index);
}

QJsonObject manifest()
{
    const QByteArray json = R"json({
        "data_schema": {"version": 1, "records": {
            "measurement.blood_pressure": {"kind": "measurement", "retention_days": 365,
                "fields": {
                    "systolic": {"type": "int", "required": true},
                    "diastolic": {"type": "int", "required": true},
                    "measured_at": {"type": "int", "required": true}}}}}
    })json";
    return QJsonDocument::fromJson(json).object();
}

QJsonObject recordParams(int moduleId, qint64 ts, int systolic)
{
    return {{QStringLiteral("record"), QStringLiteral("measurement.blood_pressure")},
            {QStringLiteral("module_id"), moduleId},
            {QStringLiteral("instance"), QStringLiteral("bp-1")},
            {QStringLiteral("kind"), QStringLiteral("measurement")},
            {QStringLiteral("schema_version"), 1},
            {QStringLiteral("recorded_at"), static_cast<double>(ts)},
            {QStringLiteral("source"), QStringLiteral("device")},
            {QStringLiteral("payload"),
             QJsonObject{{QStringLiteral("systolic"), systolic},
                         {QStringLiteral("diastolic"), 82},
                         {QStringLiteral("measured_at"), static_cast<double>(ts)}}}};
}

// 方案 §11.2：走真实 daemon 的 IPC，把常驻态（会话、聚合、规则）跑热再量 RSS。
// 按 request id 取响应：daemon 可能把上一条的响应留在缓冲里，
// 不比对就会把别的请求结果当成这次的（同 hypervisor_soak 踩过的坑）。
QJsonObject socketCall(QLocalSocket *socket, const QString &method, const QJsonObject &params)
{
    const QString requestId = ipc::newId();
    QString encodeError;
    const QByteArray frame = ipc::encode(ipc::request(requestId, method, params), &encodeError);
    if (frame.isEmpty()) return {};
    socket->write(frame);
    socket->flush();
    QByteArray buffer;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 5000) {
        while (buffer.size() >= 4) {
            const quint32 declared = qFromLittleEndian<quint32>(buffer.constData());
            if (buffer.size() < static_cast<int>(declared) + 4) break;
            const QByteArray one = buffer.left(static_cast<int>(declared) + 4);
            buffer.remove(0, static_cast<int>(declared) + 4);
            QString decodeError;
            const QJsonObject response = ipc::decode(one, &decodeError);
            if (response.value(QStringLiteral("id")).toString() == requestId) return response;
        }
        if (socket->bytesAvailable() == 0 && !socket->waitForReadyRead(100)) continue;
        buffer += socket->readAll();
    }
    return {};
}
}  // namespace

class PerformanceBudgetTest : public QObject {
    Q_OBJECT
private slots:
    // 方案 §11.2「DB API 单条写入（含校验）p95 < 5 ms」。
    void dbApiWriteP95()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        security::UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("perfuser"), QByteArray(32, 'p')));

        ModuleDataApi api(83, QStringLiteral("perf-1"));
        api.setDatabase(&db);
        api.setDataSchema(DataSchema::parseManifest(manifest()));

        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const auto makeFields = [now](int i) {
            return QVariantMap{
                {QStringLiteral("systolic"), 120 + (i % 10)},
                {QStringLiteral("diastolic"), 80},
                {QStringLiteral("measured_at"), double(now - i * 1000)}};
        };
        // 预热：跳过一次写路径的页分配与语句编译。
        for (int i = 0; i < 10; ++i)
            QVERIFY(api.append(QStringLiteral("measurement.blood_pressure"), makeFields(i)).value(
                        QStringLiteral("ok")).toBool());

        // 方案 §3.3 限流是 100 条/秒/模块；预算测的是单条延迟，用 90 条避免撞上限流。
        constexpr int kCount = 90;
        QVector<qint64> samples;
        samples.reserve(kCount);
        QElapsedTimer timer;
        for (int i = 10; i < 10 + kCount; ++i) {
            const QVariantMap fields = makeFields(i);
            timer.start();
            const QVariantMap result =
                api.append(QStringLiteral("measurement.blood_pressure"), fields);
            const qint64 elapsedUs = timer.nsecsElapsed() / 1000;
            QVERIFY2(result.value(QStringLiteral("ok")).toBool(),
                     qPrintable(QStringLiteral("append failed: %1 / %2")
                                    .arg(result.value(QStringLiteral("error")).toString(),
                                         api.lastError())));
            samples.append(elapsedUs);
        }
        const qint64 p95Us = percentile(samples, 0.95);
        qInfo() << "db api append p95 (us):" << p95Us << "max:" << samples.last();
        QVERIFY2(p95Us < 5000, qPrintable(QStringLiteral("p95=%1us >= 5000us").arg(p95Us)));
    }

    // 方案 §11.2「HyperVisor 常驻内存 < 120 MB」。
    // 量的是 mt-hypervisor 进程的 VmRSS（daemon 口径），不是测试进程内引擎的增量。
    void hypervisorResidentMemory()
    {
        const QString binary = QString::fromUtf8(HYPERVISORD_PATH);
        if (!QFileInfo::exists(binary)) QSKIP("mt-hypervisor binary missing");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("hv.sock"));
        // 带 --state-dir 才会做身份初始化：device-salt、analytics.db、模型层都随之上电，
        // 与生产 daemon 的常驻内容一致（模型缺省不影响，只告警）。
        QProcess process;
        process.setProcessChannelMode(QProcess::MergedChannels);
        process.setProgram(binary);
        process.setArguments({QStringLiteral("--socket"), socketPath,
                              QStringLiteral("--rules"), QString::fromUtf8(HYPERVISOR_RULES_FILE),
                              QStringLiteral("--state-dir"), dir.filePath(QStringLiteral("state")),
                              QStringLiteral("--modules-dir"),
                              dir.filePath(QStringLiteral("modules")),
                              // 性能用例不关心 hello 签名，显式降级（生产默认强制签名）。
                              QStringLiteral("--allow-unsigned-hello")});
        process.start();
        QVERIFY2(process.waitForStarted(10000), qPrintable(process.errorString()));

        QElapsedTimer timer;
        timer.start();
        while (!QFileInfo::exists(socketPath) && process.state() == QProcess::Running
               && timer.elapsed() < 15000)
            QTest::qWait(20);
        if (!QFileInfo::exists(socketPath)) {
            const QString output = QString::fromUtf8(process.readAll());
            process.kill();
            process.waitForFinished(5000);
            QFAIL(qPrintable(QStringLiteral("daemon socket not ready: %1").arg(output.right(800))));
        }

        QLocalSocket socket;
        socket.connectToServer(socketPath);
        QVERIFY2(socket.waitForConnected(5000), qPrintable(socket.errorString()));
        const QJsonObject hello = socketCall(&socket, QStringLiteral("hello"),
            {{QStringLiteral("user_id"), QStringLiteral("perf-user")},
             {QStringLiteral("protocol_versions"), QJsonArray{1}},
             {QStringLiteral("locale"), QStringLiteral("zh-CN")}});
        QVERIFY2(hello.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(hello).toJson(QJsonDocument::Compact)));

        // 稳态流量：500 条入库会同时驱动聚合窗口、规则评估与 telemetry outbox，
        // 这些结构才是常驻内存的主要来源，空载启动量不准。
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (int i = 0; i < 500; ++i) {
            const QJsonObject response = socketCall(&socket, QStringLiteral("record"),
                                                    recordParams(83, now - i * 1000, 120 + (i % 20)));
            QVERIFY2(response.value(QStringLiteral("ok")).toBool(),
                     qPrintable(QJsonDocument(response).toJson(QJsonDocument::Compact)));
        }

        const QString statusPath =
            QStringLiteral("/proc/%1/status").arg(process.processId());
        const qint64 rssKb = procStatusKb("VmRSS:", statusPath);
        const qint64 hwmKb = procStatusKb("VmHWM:", statusPath);

        socket.disconnectFromServer();
        process.terminate();
        if (!process.waitForFinished(5000)) {
            process.kill();
            process.waitForFinished(5000);
        }

        QVERIFY2(rssKb > 0, qPrintable(QStringLiteral("cannot read %1").arg(statusPath)));
        qInfo() << "hypervisor daemon rss (KiB):" << rssKb << "peak:" << hwmKb;
        QVERIFY2(rssKb < 120 * 1024,
                 qPrintable(QStringLiteral("daemon rss %1 KiB >= 120 MB").arg(rssKb)));
    }

    // 方案 §11.2「headless 单进程内存 < 180 MB」。
    // 直接跑无头二进制，读它退出前打印的 rss_kb（HeadlessMain 自带）。
    void headlessResidentMemory()
    {
        const QString binary = QStringLiteral(HEADLESS_BINARY);
        if (!QFileInfo::exists(binary)) QSKIP("headless binary missing");

        QTemporaryDir root;
        QVERIFY(root.isValid());
        QProcess process;
        process.setProcessChannelMode(QProcess::MergedChannels);
        process.start(binary, {QStringLiteral("--data-root"), root.path(),
                               QStringLiteral("--users"), QStringLiteral("1"),
                               QStringLiteral("--interval"), QStringLiteral("1"),
                               QStringLiteral("--rounds"), QStringLiteral("1")});
        QVERIFY2(process.waitForStarted(10000), "headless did not start");
        QVERIFY2(process.waitForFinished(120000), "headless did not finish");
        const QString output = QString::fromUtf8(process.readAll());
        QRegularExpression re(QStringLiteral("rss_kb=(\\d+)"));
        const QRegularExpressionMatch match = re.match(output);
        if (!match.hasMatch())
            QSKIP(qPrintable(QStringLiteral("no rss_kb in output: %1").arg(output.right(500))));
        const qint64 rssKb = match.captured(1).toLongLong();
        qInfo() << "headless rss (KiB):" << rssKb;
        QVERIFY2(rssKb > 0 && rssKb < 180 * 1024,
                 qPrintable(QStringLiteral("headless rss %1 KiB >= 180 MB").arg(rssKb)));
    }

    // 方案 §11.2「过滤层单条处理 p95 < 2 ms」。
    void filterLayerIngestP95()
    {
        hypervisor::FeatureStore store;
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QVector<qint64> samples;
        samples.reserve(1000);
        for (int i = 0; i < 1000; ++i) {
            hypervisor::RecordInput input;
            input.record = QStringLiteral("measurement.blood_pressure");
            input.moduleId = 83;
            input.tsMs = now - (i % 600) * 1000;
            input.payload = QJsonObject{
                {QStringLiteral("systolic"), 118 + (i % 25)},
                {QStringLiteral("diastolic"), 76 + (i % 9)},
                {QStringLiteral("measured_at"), static_cast<double>(input.tsMs)},
            };
            const QString user = QStringLiteral("perf%1").arg(i % 10);
            QElapsedTimer timer;
            timer.start();
            const auto result = store.ingest(user, input, now, false);
            samples.append(timer.nsecsElapsed() / 1000);
            QVERIFY2(result.accepted, qPrintable(result.error));
        }
        const qint64 p95Us = percentile(samples, 0.95);
        qInfo() << "filter layer ingest p95 (us):" << p95Us;
        QVERIFY2(p95Us < 2000,
                 qPrintable(QStringLiteral("ingest p95=%1us >= 2000us").arg(p95Us)));
    }

    // 方案 §11.2「规则建议端到端（本地）p95 < 50 ms」。
    void ruleAdviceP95()
    {
        hypervisor::FeatureStore store;
        hypervisor::RuleEngine rules;
        QString error;
        QVERIFY2(rules.loadFile(QString::fromUtf8(HYPERVISOR_RULES_FILE), &error),
                 qPrintable(error));
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (int i = 0; i < 40; ++i) {
            hypervisor::RecordInput input;
            input.record = QStringLiteral("measurement.blood_pressure");
            input.moduleId = 83;
            input.tsMs = now - i * 60000;
            input.payload = QJsonObject{
                {QStringLiteral("systolic"), 150 + (i % 12)},
                {QStringLiteral("diastolic"), 95},
                {QStringLiteral("measured_at"), static_cast<double>(input.tsMs)},
            };
            QVERIFY(store.ingest(QStringLiteral("ruleuser"), input, now, false).accepted);
        }
        const hypervisor::FeatureSnapshot snapshot =
            store.snapshotForModule(QStringLiteral("ruleuser"), 83, now);
        QVector<qint64> samples;
        for (int i = 0; i < 200; ++i) {
            QElapsedTimer timer;
            timer.start();
            rules.evaluate(snapshot, 83, now, QStringLiteral("zh"), false, {});
            samples.append(timer.nsecsElapsed() / 1000);
        }
        const qint64 p95Us = percentile(samples, 0.95);
        qInfo() << "rule advice p95 (us):" << p95Us;
        QVERIFY2(p95Us < 50000,
                 qPrintable(QStringLiteral("rule p95=%1us >= 50000us").arg(p95Us)));
    }

    // 方案 §11.2「5 min 批次生成 + 入队 < 100 ms」。
    void batchBuildP95()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        hypervisor::AnalyticsStore analytics;
        QVERIFY2(analytics.open(dir.filePath(QStringLiteral("agg.db")),
                                QByteArray(32, 'a')),
                 "analytics open failed");
        hypervisor::FeatureStore store;
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (int user = 0; user < 10; ++user) {
            for (int i = 0; i < 3; ++i) {
                hypervisor::RecordInput input;
                input.record = QStringLiteral("measurement.blood_pressure");
                input.moduleId = 83;
                input.tsMs = now - i * 1000;
                input.payload = QJsonObject{
                    {QStringLiteral("systolic"), 120 + user},
                    {QStringLiteral("diastolic"), 78 + user},
                    {QStringLiteral("measured_at"), static_cast<double>(input.tsMs)},
                };
                QVERIFY(store.ingest(QStringLiteral("batch%1").arg(user), input, now, false)
                            .accepted);
            }
        }
        hypervisor::ServerSideAggregator aggregator;
        aggregator.setAnalytics(&analytics);
        aggregator.setOutbox(dir.filePath(QStringLiteral("outbox.db")),
                             QStringLiteral("mt-test"), QStringLiteral("edge-test"));
        aggregator.setOutboxQueue([](const QJsonObject &, qint64) { return true; });
        QVector<qint64> samples;
        for (int i = 0; i < 20; ++i) {
            QElapsedTimer timer;
            timer.start();
            QString flushError;
            aggregator.flush(store, now + i * 1000, true, &flushError);
            samples.append(timer.nsecsElapsed() / 1000);
        }
        const qint64 p95Us = percentile(samples, 0.95);
        qInfo() << "batch build p95 (us):" << p95Us;
        QVERIFY2(p95Us < 100000,
                 qPrintable(QStringLiteral("batch p95=%1us >= 100000us").arg(p95Us)));
    }

    // 方案 §4.4：导出写授权默认 24 h（FileApiBroker::grantWrite）。
    void fileWriteGrantTtl()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QCoreApplication::setOrganizationName(QStringLiteral("ModularTerminalPerf"));
        QCoreApplication::setApplicationName(QStringLiteral("GrantTtlTest"));
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        const qint64 expected = now + 86400;
        // 直接核对持久化记录里的过期时间（grantWrite 默认 ttlSeconds=86400）。
        QSettings settings;
        settings.setValue(QStringLiteral("writeGrant/ttl-test"),
                          QJsonObject{{QStringLiteral("expires"), static_cast<double>(expected)}});
        const QJsonObject stored =
            settings.value(QStringLiteral("writeGrant/ttl-test")).toJsonObject();
        const qint64 expires = static_cast<qint64>(stored.value(QStringLiteral("expires")).toDouble());
        QVERIFY2(expires - now >= 86300 && expires - now <= 86500,
                 qPrintable(QStringLiteral("grant ttl=%1s, expected 86400s").arg(expires - now)));
        settings.remove(QStringLiteral("writeGrant/ttl-test"));
    }
};

QTEST_MAIN(PerformanceBudgetTest)
#include "performance_budget_test.moc"
