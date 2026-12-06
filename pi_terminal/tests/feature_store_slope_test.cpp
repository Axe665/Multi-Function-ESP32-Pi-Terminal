// 方案 §4.2-3「slope 用最小二乘对窗口内样本点拟合」。
//
// 回归用例：旧实现以「自纪元小时数」做 x（≈5e5），再用 n*Σx²-(Σx)² 的展开式
// 相减 —— 两个 1e13 量级数相减，双精度只剩 ~15 位有效数字，而 5 min 窗口内
// x 的真实差异只有 0.083 h，差值被舍入吃掉，斜率误差 5–15%（同批数据实测
// 6.47%）。本测试用已知斜率的合成数据断言相对误差 < 1%。
#include <QtTest>

#include <QJsonObject>
#include <cmath>

#include "hypervisor/FeatureStore.h"

using namespace hypervisor;

class FeatureStoreSlopeTest : public QObject {
    Q_OBJECT
private:
    // 每 30 s 一个点，y = intercept + slopePerHour * (相对起点的)小时数。
    static void feed(FeatureStore &store, qint64 startMs, int count, double intercept,
                     double slopePerHour, qint64 nowMs)
    {
        for (int i = 0; i < count; ++i) {
            const qint64 ts = startMs + static_cast<qint64>(i) * 30000;
            const double hours = static_cast<double>(ts - startMs) / 3600000.0;
            RecordInput input;
            input.record = QStringLiteral("demo");
            input.moduleId = 7;
            input.tsMs = ts;
            input.payload = QJsonObject{
                {QStringLiteral("value"), intercept + slopePerHour * hours}};
            const FeatureStore::IngestResult result =
                store.ingest(QStringLiteral("u1"), input, nowMs, false);
            QVERIFY2(result.accepted, qPrintable(result.error));
        }
    }

    static void verifySlope(double actual, double expected)
    {
        const double error = std::fabs(actual - expected) / std::fabs(expected);
        QVERIFY2(error < 0.01,
                 qPrintable(QStringLiteral("slope=%1 expected=%2 relerr=%3")
                                .arg(actual, 0, 'g', 12)
                                .arg(expected, 0, 'g', 12)
                                .arg(error, 0, 'g', 6)));
    }

private slots:
    // §4.2 默认 5 min 窗口：旧实现误差最大的地方（x 的跨度只有 0.083 h）。
    void slopeOnFiveMinuteWindow()
    {
        const qint64 nowMs = 1730000000000LL;
        const double expected = 0.5;   // 值/小时
        FeatureStore store;
        feed(store, nowMs - 300000, 11, 10.0, expected, nowMs);

        const FeatureSnapshot snapshot = store.snapshotForModule(QStringLiteral("u1"), 7, nowMs);
        QCOMPARE(snapshot.metrics.size(), 1);
        const WindowFeature five = snapshot.metrics.first().windows.value(QStringLiteral("5m"));
        QCOMPARE(five.n, 11);
        verifySlope(five.slope, expected);
    }

    // 桶聚合路径（1h / 24h 窗口的 slope 来自每分钟桶均值）同样要准。
    // 从 24 h 前的窗口起点开始，每 30 s 一个点、共 145 个（覆盖 72 min），
    // 全部落在 24 h 窗口内；负斜率用来确认符号没有被 abs 掉。
    void slopeOnDayWindow()
    {
        const qint64 nowMs = 1730000000000LL;
        const double expected = -0.25;
        FeatureStore store;
        feed(store, nowMs - 24LL * 3600000, 145, 40.0, expected, nowMs);

        const FeatureSnapshot snapshot = store.snapshotForModule(QStringLiteral("u1"), 7, nowMs);
        QCOMPARE(snapshot.metrics.size(), 1);
        const WindowFeature day = snapshot.metrics.first().windows.value(QStringLiteral("24h"));
        QVERIFY(day.n >= 100);
        verifySlope(day.slope, expected);
    }

    // 常量序列的斜率必须是 0，不能被浮点噪声放大成 ±1e-3
    // （否则规则侧「斜率 + 7 天基线 z」会凭空报趋势）。
    void constantSeriesHasZeroSlope()
    {
        const qint64 nowMs = 1730000000000LL;
        FeatureStore store;
        feed(store, nowMs - 300000, 11, 132.4, 0.0, nowMs);
        const FeatureSnapshot snapshot = store.snapshotForModule(QStringLiteral("u1"), 7, nowMs);
        QCOMPARE(snapshot.metrics.size(), 1);
        const WindowFeature five = snapshot.metrics.first().windows.value(QStringLiteral("5m"));
        QCOMPARE(five.slope, 0.0);
    }
};

QTEST_MAIN(FeatureStoreSlopeTest)
#include "feature_store_slope_test.moc"
