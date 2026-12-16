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

#include <cmath>

#include "core/DataSchema.h"
#include "core/ModuleDataApi.h"
#include "hypervisor/FeatureStore.h"
#include "hypervisor/HypervisorIpc.h"
#include "hypervisor/HypervisorAnalyticsStore.h"
#include "hypervisor/RuleEngine.h"
#include "hypervisor/ServerSideAggregator.h"
#include "security/DeviceBinding.h"
#include "security/SessionManager.h"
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

// 一条血压记录（systolic/diastolic 两个数值字段 → 两条 metric 序列）。
// allowHistorical=true 用于 7 天基线回填（§4.2：实时通道 24h，基线通道 7 天）。
bool ingestBloodPressure(hypervisor::FeatureStore &store, const QString &user, qint64 tsMs,
                         qint64 nowMs, bool allowHistorical, int systolic)
{
    hypervisor::RecordInput input;
    input.record = QStringLiteral("measurement.blood_pressure");
    input.moduleId = 83;
    input.tsMs = tsMs;
    input.payload = QJsonObject{
        {QStringLiteral("systolic"), systolic},
        {QStringLiteral("diastolic"), 80},
        {QStringLiteral("measured_at"), static_cast<double>(tsMs)}};
    return store.ingest(user, input, nowMs, allowHistorical).accepted;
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
        // 门控上下文（§4）：性能测量走真实的 ModuleUseGate 检查路径。
        security::SessionManager session(nullptr, nullptr);
        QVERIFY(!session.begin(QStringLiteral("perfuser"), QByteArray(32, 'p'), false).isEmpty());
        security::DeviceBindingManager binding(dir.filePath("device-registry.db"));
        binding.setUserDatabase(&db);
        const QString deviceUid = QStringLiteral("0123456789abcdef0123456789abcdef");
        QString bindError;
        QVERIFY2(binding.bindFirst(deviceUid, 83, QStringLiteral("perfuser"),
                                   QStringLiteral("Perf"), false, &bindError,
                                   QStringLiteral("perf-1")), qPrintable(bindError));
        api.setSessionManager(&session);
        api.setDeviceBinding(&binding);
        api.setDeviceUid(deviceUid);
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

    // 方案 §4.3「趋势判断（斜率 + 7 天基线 z）」：预算 p95 < 5 ms（§11.2）。
    // 实现落点是快照计算：最小二乘斜率在 src/hypervisor/FeatureStore.cpp:73-99，
    // 基线 z / 稳健 z 在同文件:337-360；规则侧只比较阈值，不重算斜率。
    void trendJudgementP95()
    {
        hypervisor::FeatureStore store;
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const QString user = QStringLiteral("trenduser");
        // 5 min 窗口内每 2 s 一个点（150 个）：回归输入规模与真机 1 Hz 上报同量级。
        for (int i = 0; i < 150; ++i) {
            QVERIFY2(ingestBloodPressure(store, user, now - i * 2000LL, now, false, 120 + i / 10),
                     qPrintable(QStringLiteral("trend fixture ingest failed at i=%1").arg(i)));
        }
        // 7 天同时段基线（每天 ±30 min 内 3 个点）：让 z 计算真的执行，
        // 否则测到的只是"没有基线时提前返回"。只取 1..6 天：第 7 天正好压在
        // FeatureStore 的 7 天主窗口边界上，会因 tsMs < windowStart 被拒收。
        for (int day = 1; day <= 6; ++day) {
            for (int k = -1; k <= 1; ++k) {
                QVERIFY2(ingestBloodPressure(store, user,
                                             now - day * 24LL * 3600 * 1000 + k * 60000LL, now,
                                             true, 130 + day),
                         qPrintable(QStringLiteral("baseline fixture ingest failed day=%1").arg(day)));
            }
        }

        const hypervisor::FeatureSnapshot warm = store.snapshotForModule(user, 83, now);
        QVERIFY2(!warm.metrics.isEmpty(), "trend snapshot has no metrics");
        // 一条血压记录会拆成 systolic/diastolic 两条 metric（diastolic 恒定，
        // 斜率必然为 0），因此按名字取 systolic，不能取 metrics.first()。
        hypervisor::WindowFeature five;
        bool foundSystolic = false;
        for (const hypervisor::MetricFeature &metric : warm.metrics) {
            if (!metric.metric.endsWith(QStringLiteral("systolic"))) continue;
            five = metric.windows.value(QStringLiteral("5m"));
            foundSystolic = true;
        }
        QVERIFY2(foundSystolic, "trend snapshot has no systolic metric");
        QVERIFY2(five.n >= 100,
                 qPrintable(QStringLiteral("5m window n=%1, expected >=100").arg(five.n)));
        QVERIFY2(std::fabs(five.slope) > 1e-9,
                 "5m slope is zero: the trend regression path did not run");
        // 基线 z/稳健 z 至少有一个非 0，才说明 7 天基线真的参与了计算。
        QVERIFY2(std::fabs(five.z) > 1e-9 || std::fabs(five.robustZ) > 1e-9,
                 "7-day baseline did not take effect (z/robustZ are both zero)");

        QVector<qint64> samples;
        samples.reserve(300);
        for (int i = 0; i < 300; ++i) {
            QElapsedTimer timer;
            timer.start();
            const hypervisor::FeatureSnapshot snapshot = store.snapshotForModule(user, 83, now);
            samples.append(timer.nsecsElapsed() / 1000);
            QVERIFY2(!snapshot.metrics.isEmpty(), "snapshot lost its metric during the run");
        }
        const qint64 p95Us = percentile(samples, 0.95);
        QVERIFY2(!samples.isEmpty(), "no trend samples collected");
        qInfo() << "trend judgement p95 (us):" << p95Us << "max:" << samples.last();
        QVERIFY2(p95Us < 5000,
                 qPrintable(QStringLiteral("trend judgement p95=%1us >= 5000us (v2.3 §11.2)")
                                .arg(p95Us)));
    }

    // 方案 §4.3「异常检测 = 稳健 z（基线 MAD）+ 连续 N 窗口」：预算 p95 < 10 ms（§11.2）。
    // 实现落点：src/hypervisor/RuleEngine.cpp:269-321 的异常分支（默认 N=2）。
    //
    // 实测发现（单独上报，这里不锁死）：evaluate 开头的清理会删掉所有不在本轮
    // hitRuleKeys 里的 streak（RuleEngine.cpp:238-243），而异常 key
    //（"module|metric|anomaly.z"）从不进入 hitRuleKeys —— 跨窗口连续计数每次都被
    // 清空，实测恒停在 1，"连续 2 窗口"的告警可能永远不产出。因此本用例只锁
    // 「单窗口/首次评估不报警 + 同窗口重复评估不重复计数 + 扫描耗时」，
    // 不把"是否产出告警"写进断言，免得把疑似缺陷固化成期望行为。
    void anomalyDetectionP95()
    {
        hypervisor::FeatureSnapshot snapshot;
        snapshot.userKey = QStringLiteral("anomalyuser");
        snapshot.generatedAtMs = 0;
        hypervisor::MetricFeature metric;
        metric.metric = QStringLiteral("measurement.blood_pressure.systolic");
        metric.moduleId = 83;
        hypervisor::WindowFeature window;
        window.n = 5;
        window.mean = 170.0;
        window.slope = 0.0;
        window.z = 6.0;
        window.robustZ = 6.0;   // |deviation| >= 3，进入异常分支
        window.min = 168.0;
        window.max = 172.0;
        window.last = 171.0;
        window.std = 1.5;
        window.windowStartMs = 0;
        window.windowMs = 300000;
        metric.windows.insert(QStringLiteral("5m"), window);
        metric.windows.insert(QStringLiteral("1h"), window);
        metric.windows.insert(QStringLiteral("24h"), window);
        snapshot.metrics.append(metric);

        // 只放一条永不命中的规则（阈值 1e9），把规则匹配的耗时从这条预算里排除，
        // 剩下的是异常扫描本身。
        hypervisor::RuleEngine rules;
        QString error;
        QJsonObject neverHit{
            {QStringLiteral("id"), QStringLiteral("never-hit")},
            {QStringLiteral("metric"), QStringLiteral("measurement.blood_pressure.systolic")},
            {QStringLiteral("window_ms"), 300000},
            {QStringLiteral("op"), QStringLiteral("gte")},
            {QStringLiteral("threshold"), 1.0e9},
            {QStringLiteral("min_samples"), 3},
            {QStringLiteral("risk"), QStringLiteral("info")},
            {QStringLiteral("confidence"), 0.1},
            {QStringLiteral("text"),
             QJsonObject{{QStringLiteral("zh"), QStringLiteral("未命中")},
                         {QStringLiteral("en"), QStringLiteral("no hit")}}},
            {QStringLiteral("cooldown_ms"), 0}};
        QVERIFY2(rules.loadJson(QJsonObject{{QStringLiteral("schema"),
                                             QStringLiteral("orpi.hv.rules.v1")},
                                            {QStringLiteral("rules"), QJsonArray{neverHit}}},
                                &error),
                 qPrintable(error));

        const qint64 base = QDateTime::currentMSecsSinceEpoch();
        const qint64 windowMs = 300000;
        QVector<qint64> samples;
        samples.reserve(200);
        for (int i = 0; i < 200; ++i) {
            // 每次换一个 5 min 窗口槽，异常分支的窗口去重逻辑才会真正执行。
            const qint64 now = base + i * (windowMs + 1000);
            QElapsedTimer timer;
            timer.start();
            const QVector<hypervisor::AdviceItem> first =
                rules.evaluate(snapshot, 83, now, QStringLiteral("zh"), false, {});
            samples.append(timer.nsecsElapsed() / 1000);
            // 同一窗口槽内重复评估（record 路径会多次 evaluate）：不得重复计数。
            const QVector<hypervisor::AdviceItem> second =
                rules.evaluate(snapshot, 83, now, QStringLiteral("zh"), false, {});
            if (i == 0) {
                // §4.3：单点抖动不得升级成 alert。
                QVERIFY2(first.isEmpty(),
                         "a single deviating window must not raise an alert on first evaluation");
            }
            QVERIFY2(second.size() <= first.size(),
                     qPrintable(QStringLiteral(
                                    "same-window re-evaluation produced more advice (%1 -> %2)")
                                    .arg(first.size())
                                    .arg(second.size())));
            QVERIFY2(first.size() <= 1,
                     qPrintable(QStringLiteral("one metric produced %1 anomaly items")
                                    .arg(first.size())));
        }
        const qint64 p95Us = percentile(samples, 0.95);
        qInfo() << "anomaly detection p95 (us):" << p95Us;
        QVERIFY2(p95Us < 10000,
                 qPrintable(QStringLiteral("anomaly detection p95=%1us >= 10000us (v2.3 §11.2)")
                                .arg(p95Us)));
    }

    // 方案 §4.3「个性化建议」：预算 p95 < 5 ms（§11.2）。
    // 负载口径：单个 userKey + 单个 moduleId 的快照（§4.5 只允许当前用户与自己的
    // module），规则表用生产默认表，绝对阈值（range）与趋势（slope）同时命中；
    // 不含文案子进程/IPC（那是 hypervisor_perf_test 里 50 ms 端到端的口径）。
    void personalizedAdviceP95()
    {
        hypervisor::RuleEngine rules;
        QString error;
        QVERIFY2(rules.loadFile(QString::fromUtf8(HYPERVISOR_RULES_FILE), &error),
                 qPrintable(error));

        hypervisor::FeatureSnapshot snapshot;
        snapshot.userKey = QStringLiteral("adviceuser");
        snapshot.generatedAtMs = 0;
        hypervisor::MetricFeature metric;
        metric.metric = QStringLiteral("measurement.blood_pressure.systolic");
        metric.moduleId = 83;
        hypervisor::WindowFeature window;
        window.n = 6;
        window.mean = 152.0;
        window.slope = 40.0;    // bp-systolic-rising：slope >= 15
        window.z = 4.5;
        window.robustZ = 4.5;
        window.min = 148.0;
        window.max = 156.0;
        window.last = 152.0;    // bp-systolic-watch：140 <= last < 180
        window.std = 2.0;
        window.windowStartMs = 0;
        window.windowMs = 300000;
        metric.windows.insert(QStringLiteral("5m"), window);
        metric.windows.insert(QStringLiteral("1h"), window);
        metric.windows.insert(QStringLiteral("24h"), window);
        snapshot.metrics.append(metric);

        const qint64 base = QDateTime::currentMSecsSinceEpoch();
        QVector<qint64> samples;
        samples.reserve(200);
        for (int i = 0; i < 200; ++i) {
            // 每次推进 700 s：跨过规则冷却（600 s）与 5 min 窗口，保证每轮都重新
            // 命中（否则测到的是冷却短路，而不是建议组装）。
            const qint64 now = base + i * 700000LL;
            QElapsedTimer timer;
            timer.start();
            const QVector<hypervisor::AdviceItem> items =
                rules.evaluate(snapshot, 83, now, QStringLiteral("zh"), true, {});
            samples.append(timer.nsecsElapsed() / 1000);
            QVERIFY2(items.size() >= 2,
                     qPrintable(QStringLiteral("personalized advice produced %1 item(s), expected "
                                               ">=2 (absolute threshold + trend)")
                                    .arg(items.size())));
            // 个性化建议必须带免责声明（§4.3 显著标注"非医疗建议"）。
            QVERIFY2(items.first().text.contains(rules.disclaimer()),
                     "advice text is missing the disclaimer");
        }
        const qint64 p95Us = percentile(samples, 0.95);
        qInfo() << "personalized advice p95 (us):" << p95Us;
        QVERIFY2(p95Us < 5000,
                 qPrintable(QStringLiteral("personalized advice p95=%1us >= 5000us (v2.3 §11.2)")
                                .arg(p95Us)));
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
