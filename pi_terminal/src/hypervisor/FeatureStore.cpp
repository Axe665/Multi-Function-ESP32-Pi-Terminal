#include "hypervisor/FeatureStore.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <limits>

namespace hypervisor {

namespace {
constexpr qint64 kRawWindowMs = 5LL * 60 * 1000;
constexpr qint64 kDayMs = 24LL * 60 * 60 * 1000;
// 7 天同时段基线的保留窗口（方案 §4.2 的 z 参照）。
constexpr qint64 kBucketWindowMs = 7LL * kDayMs;
// 基线取“与当前时刻同一日时段 ±30 min”的桶。
constexpr qint64 kBaselineToleranceMs = 30LL * 60 * 1000;
constexpr int kBaselineMinBuckets = 3;
constexpr int kMaxMetricsPerRecord = 32;
constexpr int kMaxNesting = 3;

// 记录里的时间戳字段不是指标：把 measured_at 当成 metric 会让边/云算出
// 「时间戳的均值」这种没有意义的数据（联调时真的在云上看到了）。
bool isTimestampField(const QString &key)
{
    static const QStringList kTimestampKeys{
        QStringLiteral("measured_at"), QStringLiteral("measuredAt"),
        QStringLiteral("recorded_at"), QStringLiteral("recordedAt"),
        QStringLiteral("ts_ms"), QStringLiteral("tsMs"),
        QStringLiteral("timestamp"), QStringLiteral("epoch_ms")};
    return kTimestampKeys.contains(key);
}

void flattenPayload(const QJsonObject &object, const QString &prefix,
                    QMap<QString, double> *out, int depth)
{
    if (!out || depth > kMaxNesting) return;
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
        if (prefix.isEmpty() && isTimestampField(it.key())) continue;
        const QString path = prefix.isEmpty() ? it.key() : prefix + QLatin1Char('.') + it.key();
        const QJsonValue value = it.value();
        if (value.isDouble()) {
            const double number = value.toDouble();
            if (std::isfinite(number)) out->insert(path, number);
        } else if (value.isObject()) {
            flattenPayload(value.toObject(), path, out, depth + 1);
        }
    }
}

struct Point {
    qint64 tsMs;
    double value;
};

WindowFeature statsFromPoints(const QVector<Point> &points)
{
    WindowFeature feature;
    if (points.isEmpty()) return feature;
    feature.n = points.size();
    // 方案 §4.2-3「slope 用最小二乘对窗口内样本点拟合」。
    // 原实现 x 取「自纪元小时数」（≈5e5 h），再用 n*Σx²-(Σx)² 展开式相减：
    // 两个 1e13 量级的数相减，双精度只剩 ~15 位有效数字，而 5 min 窗口内
    // x 的真实差异只有 0.083 h —— 差值被舍入吃掉，斜率达到 5–15% 误差。
    // 现在 x 取「相对窗口起点的小时数」，并用协方差形式
    // Σ(x-x̄)(y-ȳ)/Σ(x-x̄)²，不再出现大数相减。
    const double t0 = static_cast<double>(points.first().tsMs);
    double sum = 0.0;
    double sumX = 0.0;
    qint64 lastTs = std::numeric_limits<qint64>::min();
    for (const Point &point : points) {
        sum += point.value;
        sumX += (static_cast<double>(point.tsMs) - t0) / 3600000.0;
        if (point.tsMs > lastTs) {
            lastTs = point.tsMs;
            feature.last = point.value;
        }
    }
    feature.mean = sum / feature.n;
    double sumSq = 0.0;
    for (const Point &point : points) sumSq += point.value * point.value;
    if (feature.n > 1) {
        const double variance = (sumSq / feature.n) - feature.mean * feature.mean;
        // 样本标准差（n-1），与方案 §4.2 的 std 口径一致。
        feature.std = std::sqrt(std::max(0.0, variance * feature.n / (feature.n - 1)));
    }
    const double meanX = sumX / feature.n;
    double sxx = 0.0;
    double sxy = 0.0;
    for (const Point &point : points) {
        const double dx = (static_cast<double>(point.tsMs) - t0) / 3600000.0 - meanX;
        sxy += dx * (point.value - feature.mean);
        sxx += dx * dx;
    }
    feature.slope = sxx > 0.0 ? sxy / sxx : 0.0;
    feature.min = points.first().value;
    feature.max = points.first().value;
    for (const Point &point : points) {
        feature.min = std::min(feature.min, point.value);
        feature.max = std::max(feature.max, point.value);
    }
    return feature;
}

}  // namespace

QString FeatureStore::keyOf(const QString &userKey, int moduleId, const QString &moduleInstance,
                            const QString &metric)
{
    // 实例进入 key：同一 module_id 的不同 module_instance 各自独立成序列。
    return userKey + QLatin1Char('|') + QString::number(moduleId) + QLatin1Char('|')
           + moduleInstance + QLatin1Char('|') + metric;
}

FeatureStore::IngestResult FeatureStore::ingest(const QString &userKey, const RecordInput &record,
                                                 qint64 nowMs, bool allowHistorical)
{
    IngestResult result;
    if (userKey.isEmpty() || record.record.isEmpty() || record.moduleId <= 0) {
        result.error = QStringLiteral("invalid record");
        return result;
    }
    // 实时通道 24h；基线回填通道 7 天。两者分开，避免旧数据经实时路径注入。
    const qint64 windowStart = nowMs - (allowHistorical ? kBucketWindowMs : kDayMs);
    if (record.tsMs <= 0 || record.tsMs > nowMs + 5LL * 60 * 1000 || record.tsMs < windowStart) {
        result.error = allowHistorical ? QStringLiteral("timestamp outside 7d backfill window")
                                       : QStringLiteral("timestamp outside 24h window");
        return result;
    }
    QMap<QString, double> flat;
    flattenPayload(record.payload, QString(), &flat, 0);
    if (flat.isEmpty()) {
        result.error = QStringLiteral("payload has no finite numeric fields");
        return result;
    }
    if (flat.size() > kMaxMetricsPerRecord) {
        result.error = QStringLiteral("too many numeric fields");
        return result;
    }

    for (auto it = flat.constBegin(); it != flat.constEnd(); ++it) {
        const QString metric = record.record + QLatin1Char('.') + it.key();
        if (metric.size() > 128) {
            result.error = QStringLiteral("metric name too long");
            return result;
        }
        const QString key = keyOf(userKey, record.moduleId, record.moduleInstance, metric);
        Series &series = series_[key];
        series.metric = metric;
        series.moduleId = record.moduleId;
        series.moduleInstance = record.moduleInstance;
        result.metrics.append(metric);

        if (series.seen.contains(record.tsMs)) {
            ++result.duplicates;
            continue;
        }
        series.seen.insert(record.tsMs);
        Sample sample{record.tsMs, it.value()};
        series.raw.append(sample);

        const qint64 minute = record.tsMs - (record.tsMs % 60000);
        Bucket &bucket = series.buckets[minute];
        bucket.minuteMs = minute;
        if (bucket.n == 0) {
            bucket.min = sample.value;
            bucket.max = sample.value;
            bucket.last = sample.value;
            bucket.lastTsMs = record.tsMs;
        } else {
            bucket.min = std::min(bucket.min, sample.value);
            bucket.max = std::max(bucket.max, sample.value);
            if (record.tsMs >= bucket.lastTsMs) {
                bucket.last = sample.value;
                bucket.lastTsMs = record.tsMs;
            }
        }
        bucket.sum += sample.value;
        ++bucket.n;
        ++result.inserted;
    }

    // 只在需要时清理；skeleton 的数据量很小，线性扫描足够。
    const qint64 rawCutoff = nowMs - kRawWindowMs;
    const qint64 bucketCutoff = nowMs - kBucketWindowMs;
    // 去重表与桶同寿命（7 天）：回填会重复送同一批历史点。
    const qint64 seenCutoff = nowMs - kBucketWindowMs;
    for (auto &series : series_) {
        if (series.moduleId != record.moduleId) continue;
        if (series.moduleInstance != record.moduleInstance) continue;
        series.raw.erase(std::remove_if(series.raw.begin(), series.raw.end(),
                                       [rawCutoff](const Sample &s) { return s.tsMs < rawCutoff; }),
                         series.raw.end());
        for (auto it = series.buckets.begin(); it != series.buckets.end();) {
            if (it.key() < bucketCutoff) it = series.buckets.erase(it);
            else ++it;
        }
        for (auto it = series.seen.begin(); it != series.seen.end();) {
            if (*it < seenCutoff) it = series.seen.erase(it);
            else ++it;
        }
    }
    result.accepted = true;
    return result;
}

WindowFeature FeatureStore::computeRaw(const QVector<Sample> &samples, qint64 nowMs)
{
    QVector<Point> points;
    const qint64 cutoff = nowMs - kRawWindowMs;
    for (const auto &sample : samples)
        if (sample.tsMs >= cutoff) points.append({sample.tsMs, sample.value});
    WindowFeature feature = statsFromPoints(points);
    feature.windowStartMs = cutoff;
    feature.windowMs = kRawWindowMs;
    return feature;
}

WindowFeature FeatureStore::computeBuckets(const QMap<qint64, Bucket> &buckets, qint64 fromMs, qint64 nowMs)
{
    WindowFeature feature;
    QVector<Point> points;
    double weightedSum = 0.0;
    double weightedVariance = 0.0;
    qint64 lastMinute = std::numeric_limits<qint64>::min();
    for (auto it = buckets.constBegin(); it != buckets.constEnd(); ++it) {
        const Bucket &bucket = it.value();
        if (it.key() < fromMs || it.key() > nowMs) continue;
        const double mean = bucket.sum / bucket.n;
        points.append({it.key(), mean});
        feature.n += bucket.n;
        weightedSum += mean * bucket.n;
        feature.min = feature.n == bucket.n ? bucket.min : std::min(feature.min, bucket.min);
        feature.max = feature.n == bucket.n ? bucket.max : std::max(feature.max, bucket.max);
        if (it.key() > lastMinute) {
            lastMinute = it.key();
            feature.last = bucket.last;
        }
    }
    if (points.isEmpty() || feature.n == 0) {
        feature.windowStartMs = fromMs;
        feature.windowMs = nowMs - fromMs;
        return feature;
    }
    feature.mean = weightedSum / feature.n;
    const WindowFeature slopeSource = statsFromPoints(points);
    feature.slope = slopeSource.slope;
    if (points.size() >= 2) {
        double variance = 0.0;
        for (auto it = buckets.constBegin(); it != buckets.constEnd(); ++it) {
            const Bucket &bucket = it.value();
            if (it.key() < fromMs || it.key() > nowMs) continue;
            const double mean = bucket.sum / bucket.n;
            variance += bucket.n * (mean - feature.mean) * (mean - feature.mean);
        }
        weightedVariance = feature.n > 1 ? variance / (feature.n - 1) : 0.0;
    }
    feature.std = std::sqrt(std::max(0.0, weightedVariance));
    feature.windowStartMs = fromMs;
    feature.windowMs = nowMs - fromMs;
    return feature;
}

FeatureSnapshot FeatureStore::snapshot(const QString &userKey, qint64 nowMs) const
{
    return snapshotForModule(userKey, 0, nowMs);
}

FeatureStore::BaselineStats FeatureStore::baselineStats(const QMap<qint64, Bucket> &buckets,
                                                        qint64 nowMs)
{
    BaselineStats stats;
    const qint64 dayMs = kDayMs;
    const qint64 nowPhase = ((nowMs % dayMs) + dayMs) % dayMs;
    double weightedSum = 0.0;
    double weightedSq = 0.0;
    double weight = 0.0;
    int used = 0;
    QVector<double> means;
    for (auto it = buckets.constBegin(); it != buckets.constEnd(); ++it) {
        const qint64 ts = it.key();
        if (ts >= nowMs - kRawWindowMs) continue;          // 当前 5 min 窗口不参与基线
        if (ts < nowMs - kBucketWindowMs) continue;
        const qint64 phase = ((ts % dayMs) + dayMs) % dayMs;
        qint64 diff = qAbs(phase - nowPhase);
        diff = qMin(diff, dayMs - diff);
        if (diff > kBaselineToleranceMs) continue;
        const Bucket &bucket = it.value();
        if (bucket.n <= 0) continue;
        const double mean = bucket.sum / bucket.n;
        weightedSum += mean * bucket.n;
        weightedSq += mean * mean * bucket.n;
        weight += bucket.n;
        means.append(mean);
        ++used;
    }
    if (used < kBaselineMinBuckets || weight < kBaselineMinBuckets) return stats;
    stats.mean = weightedSum / weight;
    const double variance = weight > 1 ? (weightedSq / weight) - stats.mean * stats.mean : 0.0;
    stats.std = std::sqrt(std::max(0.0, variance));
    // 方案 §4.3「稳健 z」：中位数绝对偏差（MAD），乘以 1.4826 换算到 std 尺度。
    // 桶数少时 MAD 可能为 0，调用方会回退到普通 z。
    std::sort(means.begin(), means.end());
    const double median = means.at(means.size() / 2);
    QVector<double> deviations;
    deviations.reserve(means.size());
    for (double value : means) deviations.append(qAbs(value - median));
    std::sort(deviations.begin(), deviations.end());
    stats.mad = deviations.at(deviations.size() / 2) * 1.4826;
    stats.n = static_cast<int>(weight);
    return stats;
}

FeatureSnapshot FeatureStore::snapshotForModule(const QString &userKey, int moduleId, qint64 nowMs) const
{
    FeatureSnapshot snapshot;
    snapshot.userKey = userKey;
    snapshot.generatedAtMs = nowMs;
    const qint64 dayStart = nowMs - kDayMs;
    const qint64 hourStart = nowMs - 60LL * 60 * 1000;
    for (auto it = series_.constBegin(); it != series_.constEnd(); ++it) {
        const Series &series = it.value();
        if (!it.key().startsWith(userKey + QLatin1Char('|'))) continue;
        if (!sameModule(series, moduleId)) continue;

        MetricFeature metric;
        metric.metric = series.metric;
        metric.moduleId = series.moduleId;
        metric.moduleInstance = series.moduleInstance;
        const WindowFeature five = computeRaw(series.raw, nowMs);
        const WindowFeature hour = computeBuckets(series.buckets, hourStart, nowMs);
        const WindowFeature day = computeBuckets(series.buckets, dayStart, nowMs);
        // z 改用“近 7 天同时段基线”（方案 §4.2），不再拿 24h 自身当基线。
        const BaselineStats base = baselineStats(series.buckets, nowMs);
        WindowFeature fiveZ = five;
        WindowFeature hourZ = hour;
        WindowFeature dayZ = day;
        // 方案 §4.2-4：z = (mean - baseline) / max(std, ε)。
        // 原实现只判 std > 1e-9，没有下限：常量型指标（量化台阶、只抖动末位）
        // 的 std 会落在 1e-9~1e-3 之间，0.3 的偏差就能算成 z=300~300000，
        // 直接产出「偏离 300σ」的 alert —— 踩在医疗建议误报的红线上。
        constexpr double kZScaleEpsilon = 1e-3;
        if (base.n > 0) {
            const double scale = std::max(base.std, kZScaleEpsilon);
            if (fiveZ.n > 0) fiveZ.z = (five.mean - base.mean) / scale;
            if (hourZ.n > 0) hourZ.z = (hour.mean - base.mean) / scale;
            if (dayZ.n > 0) dayZ.z = (day.mean - base.mean) / scale;
        }
        // 方案 §4.3：稳健 z 用 MAD；MAD 太小（数据全同）时保持 0，规则侧回退到 z。
        if (base.n > 0 && base.mad > 1e-9) {
            if (fiveZ.n > 0) fiveZ.robustZ = (five.mean - base.mean) / base.mad;
            if (hourZ.n > 0) hourZ.robustZ = (hour.mean - base.mean) / base.mad;
            if (dayZ.n > 0) dayZ.robustZ = (day.mean - base.mean) / base.mad;
        }
        metric.windows.insert(QStringLiteral("5m"), fiveZ);
        metric.windows.insert(QStringLiteral("1h"), hourZ);
        metric.windows.insert(QStringLiteral("24h"), dayZ);
        snapshot.metrics.append(metric);
    }
    std::sort(snapshot.metrics.begin(), snapshot.metrics.end(),
              [](const MetricFeature &a, const MetricFeature &b) {
                  if (a.moduleId != b.moduleId) return a.moduleId < b.moduleId;
                  return a.metric < b.metric;
              });
    return snapshot;
}

QVector<FeatureSnapshot> FeatureStore::allSnapshots(qint64 nowMs) const
{
    QSet<QString> users;
    for (auto it = series_.constBegin(); it != series_.constEnd(); ++it) {
        const int separator = it.key().indexOf(QLatin1Char('|'));
        if (separator > 0) users.insert(it.key().left(separator));
    }
    QVector<FeatureSnapshot> snapshots;
    for (const QString &user : users) snapshots.append(snapshot(user, nowMs));
    return snapshots;
}

QJsonObject featureSnapshotToJson(const FeatureSnapshot &snapshot)
{
    QJsonArray metrics;
    for (const auto &metric : snapshot.metrics) {
        QJsonObject windows;
        for (auto it = metric.windows.constBegin(); it != metric.windows.constEnd(); ++it) {
            const WindowFeature &feature = it.value();
            windows.insert(it.key(), QJsonObject{
                {QStringLiteral("n"), feature.n},
                {QStringLiteral("mean"), feature.mean},
                {QStringLiteral("slope"), feature.slope},
                {QStringLiteral("z"), feature.z},
                {QStringLiteral("robust_z"), feature.robustZ},
                {QStringLiteral("std"), feature.std},
                {QStringLiteral("window_start_ms"), static_cast<double>(feature.windowStartMs)},
                {QStringLiteral("window_ms"), static_cast<double>(feature.windowMs)},
                {QStringLiteral("min"), feature.min},
                {QStringLiteral("max"), feature.max},
                {QStringLiteral("last"), feature.last},
            });
        }
        metrics.append(QJsonObject{{QStringLiteral("metric"), metric.metric},
                                   {QStringLiteral("module_id"), metric.moduleId},
                                   {QStringLiteral("module_instance"), metric.moduleInstance},
                                   {QStringLiteral("windows"), windows}});
    }
    return {{QStringLiteral("user_key"), snapshot.userKey},
            {QStringLiteral("generated_at_ms"), snapshot.generatedAtMs},
            {QStringLiteral("metrics"), metrics}};
}

}  // namespace hypervisor
