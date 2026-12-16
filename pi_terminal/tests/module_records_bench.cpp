// Host-only microbenchmark for module_records (P1). Not a CTest: Pi 3B numbers
// must be collected separately; this prints a reproducible host baseline.
//
// 方案 §11.2 的写入预算「DB API 单条写入（含 schema 校验）p95 < 5 ms」在这里
// **真的做门禁**：本文件是独立 main（只链接 Qt6::Core，没有 QTest 框架），
// QVERIFY/QCOMPARE 用不了（它们的 return 语句与 int main 不兼容），所以断言
// 用「退出码 + 带实测值的诊断」表达。query/series 的 p95 只打印不设门禁：
// 这两个值强依赖页缓存与磁盘，换台机器就翻倍，做成门禁只会得到 flaky 结果。
#include "core/DataSchema.h"
#include "core/ModuleDataApi.h"
#include "security/DeviceBinding.h"
#include "security/SessionManager.h"
#include "security/UserDatabase.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTextStream>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

using namespace security;

namespace {

QJsonObject manifest()
{
    const QByteArray json = R"json({
        "data_schema": {"version": 1, "records": {
            "measurement.blood_pressure": {"kind": "measurement", "retention_days": 365,
                "fields": {
                    "systolic": {"type": "int", "required": true},
                    "diastolic": {"type": "int", "required": true},
                    "measured_at": {"type": "int"}}}}}
    )json";
    return QJsonDocument::fromJson(json).object();
}

// nearest-rank p95：升序后取第 ceil(0.95*n) 个样本（1 起）。
double p95Of(std::vector<double> samples)
{
    if (samples.empty()) return 0.0;
    std::sort(samples.begin(), samples.end());
    const size_t rank = std::max<size_t>(
        size_t(1), size_t(std::ceil(0.95 * double(samples.size()))));
    return samples[std::min(rank, samples.size()) - 1];
}

}  // namespace

int main(int argc, char **argv)
{
    constexpr int kCount = 1000;
    constexpr int kQueryRepeats = 20;
    constexpr int kSeriesRepeats = 20;
    // 方案 §11.2：DB API 单条写入（含校验）p95 < 5 ms。
    constexpr double kInsertP95BudgetMs = 5.0;
    const QString kRecord = QStringLiteral("measurement.blood_pressure");

    QCoreApplication app(argc, argv);
    QTextStream out(stdout);
    QTemporaryDir dir;
    if (!dir.isValid()) return 2;

    UserDatabase db(dir.path());
    if (!db.openForSession(QStringLiteral("benchuser"), QByteArray(32, 'b'))) return 3;

    // 走 ModuleDataApi::append（含 DataSchema::validateRecord）而不是直接写库：
    // §11.2 的预算口径是「DB API 单条写入含校验」。
    ModuleDataApi api(83, QStringLiteral("bench-1"));
    // 门控上下文（§4）：基准同样经过 ModuleUseGate 的批准检查。
    SessionManager session(nullptr, nullptr);
    if (session.begin(QStringLiteral("benchuser"), QByteArray(32, 'b'), false).isEmpty()) return 3;
    DeviceBindingManager binding(dir.filePath("device-registry.db"));
    binding.setUserDatabase(&db);
    const QString deviceUid = QStringLiteral("0123456789abcdef0123456789abcdef");
    QString bindError;
    if (!binding.bindFirst(deviceUid, 83, QStringLiteral("benchuser"), QStringLiteral("Bench"),
                           false, &bindError, QStringLiteral("bench-1"))) return 3;
    api.setSessionManager(&session);
    api.setDeviceBinding(&binding);
    api.setDeviceUid(deviceUid);
    api.setDatabase(&db);
    api.setDataSchema(DataSchema::parseManifest(manifest()));
    if (!api.schemaReady()) return 3;

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QElapsedTimer timer;
    std::vector<double> insertSamples;
    insertSamples.reserve(kCount);
    for (int i = 0; i < kCount; ++i) {
        // 100 条/秒/模块是协议层保护（§3.3），不是这里要测的写入成本：
        // 每满 100 条清一次窗口，避免 1000 条突发被限流拒掉而测不到真实写入。
        if (i > 0 && i % 100 == 0) ModuleDataApi::resetRateLimitsForTest();
        const QVariantMap payload{
            {QStringLiteral("systolic"), 120 + (i % 10)},
            {QStringLiteral("diastolic"), 80},
            {QStringLiteral("measured_at"), double(now - (kCount - i) * 1000)}};
        timer.restart();
        const QVariantMap result = api.append(kRecord, payload);
        insertSamples.push_back(timer.nsecsElapsed() / 1e6);
        if (!result.value(QStringLiteral("ok")).toBool()) {
            out << QStringLiteral("insert failed at %1: %2\n")
                       .arg(i).arg(result.value(QStringLiteral("error")).toString());
            return 4;
        }
    }
    // insert_ms 沿用旧基线的口径：1000 条写入的总耗时，不是单条均值。
    const double insertMs =
        std::accumulate(insertSamples.begin(), insertSamples.end(), 0.0);

    // 多轮采样只为一件事：让 p95 有意义。第一轮值仍作为 query_ms/series_ms
    // 输出，保持与旧基线字段的口径一致（旧实现就是单次计时）。
    std::vector<double> querySamples;
    querySamples.reserve(kQueryRepeats);
    QVariantList rows;
    for (int i = 0; i < kQueryRepeats; ++i) {
        timer.restart();
        rows = api.query(kRecord, {{QStringLiteral("limit"), 1000}});
        querySamples.push_back(timer.nsecsElapsed() / 1e6);
    }
    const double queryMs = querySamples.front();

    std::vector<double> seriesSamples;
    seriesSamples.reserve(kSeriesRepeats);
    QVariantList buckets;
    for (int i = 0; i < kSeriesRepeats; ++i) {
        timer.restart();
        buckets = api.series(kRecord, QStringLiteral("systolic"),
                             {{QStringLiteral("spanMs"), 6LL * 3600 * 1000},
                              {QStringLiteral("stepMs"), 3600LL * 1000}});
        seriesSamples.push_back(timer.nsecsElapsed() / 1e6);
    }
    const double seriesMs = seriesSamples.front();

    const double insertP95 = p95Of(insertSamples);
    const double queryP95 = p95Of(querySamples);
    const double seriesP95 = p95Of(seriesSamples);

    out << QStringLiteral("{\"rows\":%1,\"query_rows\":%2,\"series_buckets\":%3,"
                          "\"insert_ms\":%4,\"query_ms\":%5,\"series_ms\":%6,"
                          "\"insert_p95_ms\":%7,\"query_p95_ms\":%8,"
                          "\"series_p95_ms\":%9,\"insert_p95_budget_ms\":%10}\n")
               .arg(kCount).arg(rows.size()).arg(buckets.size())
               .arg(insertMs, 0, 'f', 2).arg(queryMs, 0, 'f', 2)
               .arg(seriesMs, 0, 'f', 2).arg(insertP95, 0, 'f', 3)
               .arg(queryP95, 0, 'f', 3).arg(seriesP95, 0, 'f', 3)
               .arg(kInsertP95BudgetMs, 0, 'f', 1);

    // §11.2 门禁：单条写入（含校验）p95 必须 < 5 ms。失败信息带实测值，
    // 便于直接判断是「机器慢」还是「写入路径回归」。
    if (insertP95 >= kInsertP95BudgetMs) {
        out << QStringLiteral("[FAIL] insert p95 %1 ms >= %2 ms budget "
                              "(v2.3 §11.2: single write incl. schema validation; "
                              "measured over %3 samples)\n")
                   .arg(insertP95, 0, 'f', 3)
                   .arg(kInsertP95BudgetMs, 0, 'f', 1)
                   .arg(kCount);
        return 5;
    }
    return 0;
}
