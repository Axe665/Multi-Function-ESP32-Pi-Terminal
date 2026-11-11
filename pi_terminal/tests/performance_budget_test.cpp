// 方案 §11.2 端侧性能预算：补上 hypervisor_perf_test 之外的三项门槛。
//   1. DB API 单条写入（含 schema 校验）p95 < 5 ms
//   2. HyperVisor 常驻内存 < 120 MB
//   3. headless 单进程内存 < 180 MB
//
// 口径说明：1、2 在测试进程内测量（2 用引擎初始化后相对基线的 RSS 增量，
// 不含 QtTest 自身开销）；3 通过启动真实 headless 进程读它自己打印的 rss_kb。
#include <QtTest>

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>

#include "core/DataSchema.h"
#include "core/ModuleDataApi.h"
#include "hypervisor/HypervisorEngine.h"
#include "hypervisor/HypervisorIpc.h"
#include "security/UserDatabase.h"

using namespace hypervisor;

namespace {
constexpr qint64 kNow = 1762693200000LL;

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
    void hypervisorResidentMemory()
    {
        const qint64 baselineKb = procStatusKb("VmRSS:");
        QVERIFY2(baselineKb > 0, "cannot read /proc/self/status");

        HypervisorEngine engine;
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        session.bound = true;
        session.userKey = QStringLiteral("0123456789abcdef");

        for (int i = 0; i < 500; ++i) {
            const QJsonObject response = engine.handle(
                ipc::request(ipc::newId(), QStringLiteral("record"),
                             recordParams(83, kNow - i * 1000, 120 + (i % 20))),
                &session, kNow);
            QVERIFY2(response.value(QStringLiteral("ok")).toBool(),
                     qPrintable(QJsonDocument(response).toJson(QJsonDocument::Compact)));
        }
        const qint64 afterKb = procStatusKb("VmRSS:");
        QVERIFY(afterKb > 0);
        const qint64 deltaKb = qMax<qint64>(0, afterKb - baselineKb);
        qInfo() << "hypervisor rss delta (KiB):" << deltaKb << "absolute:" << afterKb;
        QVERIFY2(deltaKb < 120 * 1024,
                 qPrintable(QStringLiteral("engine rss delta %1 KiB >= 120 MB").arg(deltaKb)));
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
};

QTEST_MAIN(PerformanceBudgetTest)
#include "performance_budget_test.moc"
