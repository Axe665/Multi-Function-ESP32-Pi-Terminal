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
constexpr int kMaxMetricsPerRecord = 32;
constexpr int kMaxNesting = 3;

void flattenPayload(const QJsonObject &object, const QString &prefix,
                    QMap<QString, double> *out, int depth)
{
    if (!out || depth > kMaxNesting) return;
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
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
    double sum = 0.0;
    double sumX = 0.0;
    double sumY = 0.0;
    double sumXX = 0.0;
    double sumXY = 0.0;
    qint64 lastTs = std::numeric_limits<qint64>::min();
    for (const Point &point : points) {
        sum += point.value;
        const double x = static_cast<double>(point.tsMs) / 3600000.0;
        sumX += x;
        sumY += point.value;
        sumXX += x * x;
        sumXY += x * point.value;
        if (point.tsMs > lastTs) {
            lastTs = point.tsMs;
            feature.last = point.value;
        }
    }
    feature.mean = sum / feature.n;
    const double denominator = feature.n * sumXX - sumX * sumX;
    feature.slope = std::abs(denominator) > 1e-12
        ? (feature.n * sumXY - sumX * sumY) / denominator : 0.0;
    feature.min = points.first().value;
    feature.max = points.first().value;
    for (const Point &point : points) {
        feature.min = std::min(feature.min, point.value);
        feature.max = std::max(feature.max, point.value);
    }
    return feature;
}

}  // namespace

QString FeatureStore::keyOf(const QString &userKey, int moduleId, const QString &metric)
{
    return userKey + QLatin1Char('|') + QString::number(moduleId) + QLatin1Char('|') + metric;
}

FeatureStore::IngestResult FeatureStore::ingest(const QString &userKey, const RecordInput &record, qint64 nowMs)
{
    IngestResult result;
    if (userKey.isEmpty() || record.record.isEmpty() || record.moduleId <= 0) {
        result.error = QStringLiteral("invalid record");
        return result;
    }
    if (record.tsMs <= 0 || record.tsMs > nowMs + 5LL * 60 * 1000 || record.tsMs < nowMs - kDayMs) {
        result.error = QStringLiteral("timestamp outside 24h window");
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
        const QString key = keyOf(userKey, record.moduleId, metric);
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
    const qint64 bucketCutoff = nowMs - kDayMs;
    const qint64 seenCutoff = nowMs - kDayMs;
    for (auto &series : series_) {
        if (series.moduleId != record.moduleId) continue;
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
    return statsFromPoints(points);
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
    if (points.isEmpty() || feature.n == 0) return feature;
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
    feature.stddev = std::sqrt(std::max(0.0, weightedVariance));
    return feature;
}

FeatureSnapshot FeatureStore::snapshot(const QString &userKey, qint64 nowMs) const
{
    return snapshotForModule(userKey, 0, nowMs);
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
        const double dayStd = day.stddev;
        WindowFeature fiveZ = five;
        WindowFeature hourZ = hour;
        WindowFeature dayZ = day;
        if (fiveZ.n > 0 && dayStd > 1e-12) fiveZ.z = (fiveZ.last - day.mean) / dayStd;
        if (hourZ.n > 0 && dayStd > 1e-12) hourZ.z = (hourZ.last - day.mean) / dayStd;
        if (dayZ.n > 0 && dayStd > 1e-12) dayZ.z = (dayZ.last - day.mean) / dayStd;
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
