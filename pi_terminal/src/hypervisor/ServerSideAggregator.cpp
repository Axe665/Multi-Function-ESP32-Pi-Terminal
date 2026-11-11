#include "hypervisor/ServerSideAggregator.h"
#include "hypervisor/HypervisorTextFilter.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <cmath>

namespace hypervisor {

void ServerSideAggregator::eraseSubject(const QString &subject)
{
    if (subject.isEmpty()) return;
    for (auto it = buckets_.begin(); it != buckets_.end();) {
        HourBucket &bucket = it.value();
        bucket.subjects.remove(subject);
        bucket.emitted.remove(subject);
        // 桶里没有别的 subject 就整桶丢弃，避免空桶继续参与抑制统计。
        if (bucket.subjects.isEmpty()) it = buckets_.erase(it);
        else ++it;
    }
}

void ServerSideAggregator::setOutbox(const QString &path, const QString &deviceId,
                                     const QString &edgeId)
{
    path_ = path;
    deviceId_ = deviceId.isEmpty() ? QStringLiteral("orpi-terminal") : deviceId;
    edgeId_ = edgeId.isEmpty() ? QStringLiteral("local-edge") : edgeId;
    lastFlushMs_ = 0;
    lastPruneMs_ = 0;
}

void ServerSideAggregator::resetQualityStats()
{
    kHistogram_.clear();
    emittedBatches_ = 0;
    suppressedBuckets_ = 0;
    lastSuppressedReason_.clear();
}

double ServerSideAggregator::kGte5Ratio() const
{
    const int decisions = emittedBatches_ + suppressedBuckets_;
    if (decisions <= 0) return 1.0;
    return static_cast<double>(emittedBatches_) / static_cast<double>(decisions);
}

int ServerSideAggregator::flush(const FeatureStore &store, qint64 nowMs, bool force, QString *error)
{
    if (error) error->clear();
    if (path_.isEmpty()) return 0;

    // 方案 §4.2/§8.1：保留期 prune 与出队解耦，每小时跑一次。
    // 之前挂在 outbox 入队分支里，修掉双写后会彻底失效。
    if (analytics_ && analytics_->isOpen()
        && (lastPruneMs_ == 0 || nowMs - lastPruneMs_ >= 3600000LL)) {
        analytics_->prune(nowMs);
        lastPruneMs_ = nowMs;
    }
    if (!force && lastFlushMs_ > 0 && nowMs - lastFlushMs_ < flushIntervalMs_) return 0;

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
            bucket.subjects.insert(snapshot.userKey, feature);
        }
    }

    // 方案 §11.2：一次 flush 的 agg/outbox 写入合到一个事务，避免 SQLCipher 每行提交。
    const bool batching = analytics_ && analytics_->isOpen() && analytics_->beginBatch();
    QJsonArray aggregates;
    for (auto it = buckets_.begin(); it != buckets_.end(); ++it) {
        HourBucket &bucket = it.value();
        if (bucket.hourMs != hourBucket) continue;
        const int totalSubjects = bucket.subjects.size();
        if (totalSubjects < kAnonymity) {
            ++suppressedBuckets_;
            lastSuppressedReason_ = QStringLiteral("k_too_small");
            continue;
        }
        // 方案 §0.1-20：每 5 min 只要本 1h 桶里有新的 ≥k 个 subject，就再发一批；
        // 已出端的 subject 不再重复贡献（方案 §4.6）。
        QStringList pending;
        pending.reserve(totalSubjects);
        int samples = 0;
        double meanSum = 0.0;
        double slopeSum = 0.0;
        double zSum = 0.0;
        for (auto subject = bucket.subjects.constBegin(); subject != bucket.subjects.constEnd();
             ++subject) {
            if (bucket.emitted.contains(subject.key())) continue;
            pending.append(subject.key());
            samples += subject.value().n;
            meanSum += subject.value().mean;
            slopeSum += subject.value().slope;
            zSum += subject.value().z;
        }
        // 整桶够 k 但本批新增不足：等后续 subject，不能把已发过的再算一遍。
        if (pending.size() < kAnonymity || samples < kAnonymity) {
            lastSuppressedReason_ = samples < kAnonymity ? QStringLiteral("samples_too_small")
                                                         : QStringLiteral("pending_too_small");
            continue;
        }
        pending.sort();
        const int nSubjects = pending.size();
        for (const QString &subject : pending) {
            bucket.emitted.insert(subject);
            // 方案 §4.2 设备聚合库：逐 subject 落 agg；k<5 的桶不进入。
            if (analytics_ && analytics_->isOpen()) {
                analytics_->upsertAggregate(bucket.metric, bucket.hourMs, subject, bucket.moduleId,
                                            bucket.subjects.value(subject), nowMs);
            }
        }
        // 方案 §4.6：出端截断到前 8 hex（边内去重，不可还原）。
        QJsonArray subjectArray;
        for (const QString &subject : pending) subjectArray.append(subject.left(8));
        aggregates.append(QJsonObject{
            {QStringLiteral("metric"), bucket.metric},
            {QStringLiteral("module_id"), bucket.moduleId},
            {QStringLiteral("n_subjects"), nSubjects},
            {QStringLiteral("n_samples"), samples},
            // 出端前二次脱敏：均值保留 1 位小数（方案 §4.6）。
            {QStringLiteral("mean"), std::round((meanSum / nSubjects) * 10.0) / 10.0},
            {QStringLiteral("slope"), slopeSum / nSubjects},
            {QStringLiteral("z"), zSum / nSubjects},
            // 方案 §4.6 示例：k 是桶内实际匿名度，不是固定阈值。
            {QStringLiteral("k"), nSubjects},
            {QStringLiteral("subjects"), subjectArray},
        });
        // 方案 §11.4：记录本次出端批次的 k 值，供 health 报「k 值分布」。
        ++emittedBatches_;
        ++kHistogram_[nSubjects];
    }
    lastFlushMs_ = nowMs;
    if (aggregates.isEmpty()) {
        if (batching) analytics_->commitBatch();
        return 0;
    }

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

    // 方案 §4.6：窗口描述的是 1 h 聚合桶，不是固定 now-5min。
    const qint64 hourStart = nowMs - (nowMs % 3600000LL);
    int minK = kAnonymity;
    for (const QJsonValue &value : aggregates) {
        const int k = value.toObject().value(QStringLiteral("k")).toInt();
        if (k > 0 && k < minK) minK = k;
    }
    const QJsonObject batch{
        {QStringLiteral("schema"), QStringLiteral("orpi.telemetry.v1")},
        {QStringLiteral("device_id"), deviceId_},
        {QStringLiteral("edge_id"), edgeId_},
        {QStringLiteral("sent_at"), static_cast<double>(nowMs)},
        {QStringLiteral("window"), QJsonObject{{QStringLiteral("from"), static_cast<double>(hourStart)},
                                                {QStringLiteral("to"), static_cast<double>(hourStart + 3600000LL)},
                                                {QStringLiteral("step_ms"), 300000}}},
        {QStringLiteral("aggregates"), aggregates},
        {QStringLiteral("advice"), advice},
        {QStringLiteral("privacy"), QJsonObject{{QStringLiteral("k"), minK},
                                                 {QStringLiteral("pseudonym"), QStringLiteral("hmac16")},
                                                 {QStringLiteral("raw"), false}}},
    };

    // 方案 §4.6：outbox 表/内存队列是主路径；engine 存在时由它决定写表还是进内存。
    // 不能在这里再写一次表——旧实现 `!outboxQueue_(...)` 的条件会把成功路径写成双份。
    bool queued = false;
    if (outboxQueue_) {
        queued = outboxQueue_(batch, nowMs);
    } else if (analytics_ && analytics_->isOpen()) {
        queued = analytics_->enqueueOutbox(QStringLiteral("telemetry"), batch, nowMs);
    }
    if (!queued && !outboxQueue_) {
        qWarning("server-side outbox enqueue failed (no engine fallback)");
    }
    if (batching) analytics_->commitBatch();

    // JSONL 只是联调旁路：生产默认关闭（明文、无保留期、删除权覆盖不到）。
    if (!jsonlEnabled_) return aggregates.size();
    QDir().mkpath(QFileInfo(path_).absolutePath());
    QFile file(path_);
    if (file.open(QIODevice::WriteOnly | QIODevice::Append)) {
        QFile::setPermissions(path_, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        file.write(QJsonDocument(batch).toJson(QJsonDocument::Compact));
        file.write("\n");
        file.close();
    } else {
        qWarning("server-side outbox jsonl unavailable: %s", qPrintable(file.errorString()));
    }

    return aggregates.size();
}

}  // namespace hypervisor
