#include "hypervisor/ServerSideAggregator.h"
#include "hypervisor/HypervisorTextFilter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace hypervisor {

void ServerSideAggregator::setOutbox(const QString &path, const QString &deviceId,
                                     const QString &edgeId)
{
    path_ = path;
    deviceId_ = deviceId.isEmpty() ? QStringLiteral("orpi-terminal") : deviceId;
    edgeId_ = edgeId.isEmpty() ? QStringLiteral("local-edge") : edgeId;
    lastFlushMs_ = 0;
}

int ServerSideAggregator::flush(const FeatureStore &store, qint64 nowMs, bool force, QString *error)
{
    if (error) error->clear();
    if (path_.isEmpty()) return 0;
    if (!force && lastFlushMs_ > 0 && nowMs - lastFlushMs_ < kMinIntervalMs) return 0;

    // 清理 2 小时前的桶，避免无界增长。
    const qint64 hourBucket = nowMs - (nowMs % 3600000LL);
    for (auto it = buckets_.begin(); it != buckets_.end();) {
        if (it.value().hourMs < hourBucket - 2 * 3600000LL) it = buckets_.erase(it);
        else ++it;
    }

    // 累计到小时桶：同一 subject × metric × 1h 只贡献一次。
    for (const FeatureSnapshot &snapshot : store.allSnapshots(nowMs)) {
        for (const MetricFeature &metric : snapshot.metrics) {
            const WindowFeature feature = metric.windows.value(QStringLiteral("5m"));
            if (feature.n <= 0) continue;
            const QString key = QString::number(metric.moduleId) + QLatin1Char('|')
                + metric.metric + QLatin1Char('|') + QString::number(hourBucket);
            HourBucket &bucket = buckets_[key];
            bucket.hourMs = hourBucket;
            bucket.metric = metric.metric;
            bucket.moduleId = metric.moduleId;
            if (bucket.subjects.contains(snapshot.userKey)) continue;
            bucket.subjects.insert(snapshot.userKey, feature);
        }
    }

    QJsonArray aggregates;
    for (auto it = buckets_.begin(); it != buckets_.end(); ++it) {
        HourBucket &bucket = it.value();
        if (bucket.emitted) continue;             // 1 h 内只写一次
        if (bucket.hourMs != hourBucket) continue; // 只写当前小时
        const int subjects = bucket.subjects.size();
        int samples = 0;
        double meanSum = 0.0;
        double slopeSum = 0.0;
        double zSum = 0.0;
        for (const WindowFeature &feature : bucket.subjects) {
            samples += feature.n;
            meanSum += feature.mean;
            slopeSum += feature.slope;
            zSum += feature.z;
        }
        if (subjects < kAnonymity || samples < kAnonymity) {
            ++suppressedBuckets_;
            lastSuppressedReason_ = samples < kAnonymity ? QStringLiteral("samples_too_small")
                                                         : QStringLiteral("k_too_small");
            continue;
        }
        // 方案 §4.6/§0.2-14：subject 只保留前 16 hex 用于边内去重（64-bit，不可还原）。
        QStringList prefixes;
        prefixes.reserve(bucket.subjects.size());
        for (auto subject = bucket.subjects.constBegin(); subject != bucket.subjects.constEnd();
             ++subject) {
            prefixes.append(subject.key().left(16));
        }
        prefixes.sort();
        QJsonArray subjectArray;
        for (const QString &prefix : prefixes) subjectArray.append(prefix);
        aggregates.append(QJsonObject{
            {QStringLiteral("metric"), bucket.metric},
            {QStringLiteral("module_id"), bucket.moduleId},
            {QStringLiteral("n_subjects"), subjects},
            {QStringLiteral("n_samples"), samples},
            // 出端前二次脱敏：均值保留 1 位小数（方案 §4.6）。
            {QStringLiteral("mean"), std::round((meanSum / subjects) * 10.0) / 10.0},
            {QStringLiteral("slope"), slopeSum / subjects},
            {QStringLiteral("z"), zSum / subjects},
            {QStringLiteral("k"), kAnonymity},
            {QStringLiteral("subjects"), subjectArray},
        });
        // 方案 §4.2 设备聚合库：逐 subject 落 agg；k<5 的桶不进入。
        if (analytics_ && analytics_->isOpen()) {
            for (auto subject = bucket.subjects.constBegin(); subject != bucket.subjects.constEnd();
                 ++subject) {
                analytics_->upsertAggregate(bucket.metric, bucket.hourMs, subject.key(),
                                            bucket.moduleId, subject.value(), nowMs);
            }
        }
        bucket.emitted = true;
    }
    if (aggregates.isEmpty()) return 0;

    // 方案 §4.6：云不可达时由本地规则给低精度建议（confidence=low），随 telemetry 一起入队。
    QJsonArray advice;
    for (const QJsonValue &value : aggregates) {
        const QJsonObject bucket = value.toObject();
        const double z = bucket.value(QStringLiteral("z")).toDouble();
        const double slope = bucket.value(QStringLiteral("slope")).toDouble();
        const QString metric = bucket.value(QStringLiteral("metric")).toString();
        QJsonObject item;
        if (std::fabs(z) >= 1.5) {
            item = QJsonObject{
                {QStringLiteral("text"), QStringLiteral("近 7 天同时段均值出现明显偏离，建议关注趋势并复测。")},
                {QStringLiteral("risk"), QStringLiteral("watch")},
                {QStringLiteral("confidence"), 0.35},
            };
        } else if (std::fabs(slope) >= 0.5) {
            item = QJsonObject{
                {QStringLiteral("text"), slope > 0
                     ? QStringLiteral("近 1 小时指标呈持续上升，建议复测并留意变化。")
                     : QStringLiteral("近 1 小时指标呈持续下降，建议复测并留意变化。")},
                {QStringLiteral("risk"), QStringLiteral("info")},
                {QStringLiteral("confidence"), 0.30},
            };
        } else {
            continue;
        }
        // 本地低精度建议：显式标 quality=low，边/云不得把 confidence 当高置信度用。
        item.insert(QStringLiteral("text"), redactText(item.value(QStringLiteral("text")).toString()));
        item.insert(QStringLiteral("metric"), metric);
        item.insert(QStringLiteral("generated_at"), static_cast<double>(nowMs));
        item.insert(QStringLiteral("source"), QStringLiteral("local"));
        item.insert(QStringLiteral("quality"), QStringLiteral("low"));
        advice.append(item);
        if (advice.size() >= 4) break;
    }

    QDir().mkpath(QFileInfo(path_).absolutePath());
    QFile file(path_);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) {
        if (error) *error = file.errorString();
        return 0;
    }
    QFile::setPermissions(path_, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    const QJsonObject batch{
        {QStringLiteral("schema"), QStringLiteral("orpi.telemetry.v1")},
        {QStringLiteral("device_id"), deviceId_},
        {QStringLiteral("edge_id"), edgeId_},
        {QStringLiteral("sent_at"), static_cast<double>(nowMs)},
        {QStringLiteral("window"), QJsonObject{{QStringLiteral("from"), static_cast<double>(nowMs - kMinIntervalMs)},
                                                {QStringLiteral("to"), static_cast<double>(nowMs)},
                                                {QStringLiteral("step_ms"), 300000}}},
        {QStringLiteral("aggregates"), aggregates},
        {QStringLiteral("advice"), advice},
        {QStringLiteral("privacy"), QJsonObject{{QStringLiteral("k"), kAnonymity},
                                                 {QStringLiteral("pseudonym"), QStringLiteral("hmac16")},
                                                 {QStringLiteral("raw"), false}}},
    };
    const QByteArray encoded = QJsonDocument(batch).toJson(QJsonDocument::Compact);
    file.write(encoded);
    file.write("\n");
    file.close();
    // outbox 表是后续 C4 出端的队列（JSONL 仍保留给现有联调）。
    if (outboxQueue_ && !outboxQueue_(batch, nowMs)) {
        // 引擎已把批次放进内存队列（磁盘满），这里不再重复写库。
    } else if (analytics_ && analytics_->isOpen()) {
        analytics_->enqueueOutbox(QStringLiteral("telemetry"), batch, nowMs);
        if (nowMs - lastPruneMs_ >= 3600000LL) {
            analytics_->prune(nowMs);
            lastPruneMs_ = nowMs;
        }
    }
    lastFlushMs_ = nowMs;
    return aggregates.size();
}

}  // namespace hypervisor
