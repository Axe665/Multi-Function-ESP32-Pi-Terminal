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
    // 没有决策时返回 0 而不是 1.0：空态给满分会让「没数据」看起来像「全部达标」。
    if (decisions <= 0) return 0.0;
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
    // 方案 §4.6：5 min 一批。注意这里的门限只看时间（flushDue），不看
    // store 里有没有新 record —— 新 record 决定桶里有几个 subject，
    // 到没到点决定能不能结算。flushDue 保证首次调用立即放行、
    // 之后每满 flushIntervalMs_ 放行一次；未满 k 的桶会保留到下一次
    // （pending 每次重算，emitted 只排除已出端的 subject），不会漏。
    if (!flushDue(nowMs, force)) return 0;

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
    const int suppressedAtStart = suppressedBuckets_;
    QString pendingReason;
    for (auto it = buckets_.begin(); it != buckets_.end(); ++it) {
        HourBucket &bucket = it.value();
        if (bucket.hourMs != hourBucket) continue;
        const int totalSubjects = bucket.subjects.size();
        if (totalSubjects < anonymityK_) {
            ++suppressedBuckets_;
            pendingReason = QStringLiteral("k_too_small");
            continue;
        }
        // 方案 §0.1-20：每 5 min 只要本 1h 桶里有新的 ≥k 个 subject，就再发一批；
        // 已出端的 subject 不再重复贡献（方案 §4.6）。
        QStringList pending;
        pending.reserve(totalSubjects);
        int samples = 0;
        // 方案 §4.6/§8.2：出端批次里的 mean 是「群体均值」，必须按每个 subject
        // 的样本数 n 加权（Σ(mean_i·n_i) / Σn_i）；直接对 subject 取算术平均
        // 会让「1 个样本的用户」和「100 个样本的用户」权重相同，5 人桶里
        // 一个高频用户就能把均值拖走，与边/云侧的群体口径对不上。
        double meanWeightedSum = 0.0;
        double slopeSum = 0.0;
        double zSum = 0.0;
        for (auto subject = bucket.subjects.constBegin(); subject != bucket.subjects.constEnd();
             ++subject) {
            if (bucket.emitted.contains(subject.key())) continue;
            pending.append(subject.key());
            samples += subject.value().n;
            meanWeightedSum += subject.value().mean * subject.value().n;
            slopeSum += subject.value().slope;
            zSum += subject.value().z;
        }
        // 整桶够 k 但本批新增不足：等后续 subject，不能把已发过的再算一遍。
        if (pending.size() < anonymityK_ || samples < anonymityK_) {
            pendingReason = samples < anonymityK_ ? QStringLiteral("samples_too_small")
                                                  : QStringLiteral("pending_too_small");
            continue;
        }
        pending.sort();
        QStringList truncatedSubjects;
        truncatedSubjects.reserve(pending.size());
        for (const QString &subject : pending) truncatedSubjects.append(subject.left(16));
        const int nSubjects = pending.size();
        for (const QString &subject : pending) {
            bucket.emitted.insert(subject);
            // 方案 §4.2 设备聚合库：逐 subject 落 agg；k<5 的桶不进入。
            if (analytics_ && analytics_->isOpen()) {
                // 方案 §4.2「窗口聚合」：bucket_ms 记的是窗口起点（5 min），
                // 不是出端用的 1 h 桶起点 —— 行内 n/mean/std/slope/z 都来自这个窗口。
                const qint64 windowStart = bucket.subjects.value(subject).windowStartMs;
                analytics_->upsertAggregate(bucket.metric,
                                            windowStart > 0 ? windowStart : bucket.hourMs,
                                            subject, bucket.moduleId,
                                            bucket.subjects.value(subject), nowMs);
            }
        }
        // 方案 §0.2-3：per-subject contribution token，可删除/重算。
        // 每个 subject 连同它的 n/mean/slope/z 一起记进端内字段，删除某个
        // subject 时才能从批次里剔除它并重算均值，而不是整批丢弃（连带毁掉
        // 同批其他用户的贡献）。
        QJsonArray contributions;
        for (const QString &subject : pending) {
            const auto &feature = bucket.subjects.value(subject);
            contributions.append(QJsonObject{
                {QStringLiteral("s"), subject.left(16)},
                {QStringLiteral("n"), feature.n},
                {QStringLiteral("mean"), feature.mean},
                {QStringLiteral("slope"), feature.slope},
                {QStringLiteral("z"), feature.z},
            });
        }
        // 方案 §4.6 的示例载荷里 aggregates 只有 8 个字段，不带 subject 前缀列表；
        // 边仓的 Aggregate 模型是 extra="forbid"，发 subjects 会让整批被拒。
        // subject 的前缀在 agg 表里保留（端内去重与删除权用），不出端。
        aggregates.append(QJsonObject{
            {QStringLiteral("metric"), bucket.metric},
            {QStringLiteral("module_id"), bucket.moduleId},
            {QStringLiteral("n_subjects"), nSubjects},
            {QStringLiteral("n_samples"), samples},
            // 出端前二次脱敏：均值保留 1 位小数（方案 §4.6），且按样本数加权
            // （方案 §4.6「输入 agg 多 subject 桶」—— 桶内每个 subject 的 n
            // 可能不同，群体均值必须用加权口径，否则等于把 subject 当等权样本）。
            {QStringLiteral("mean"),
             std::round((meanWeightedSum / samples) * 10.0) / 10.0},
            {QStringLiteral("slope"), slopeSum / nSubjects},
            {QStringLiteral("z"), zSum / nSubjects},
            // 方案 §4.6 示例：k 是桶内实际匿名度，不是固定阈值。
            {QStringLiteral("k"), nSubjects},
            // 端内内部字段：删除权据此撤回未出端批次里的该 subject 贡献。
            // 存的是 contribution token（假名前 16 hex + 该 subject 的分量），
            // 出端前由 OutboxSender 剔除，不会出现在线上 payload 里。
            {QStringLiteral("_subjects"), contributions},
        });
        // 方案 §11.4：记录本次出端批次的 k 值，供 health 报「k 值分布」。
        ++emittedBatches_;
        ++kHistogram_[nSubjects];
    }
    // 最近一次结算的结论：status 的 agg.reason 给边解释「暂无数据」。
    // 有出端批次 = ok；无批次但被抑制 = 抑制原因；完全没有数据 = no_samples。
    if (aggregates.isEmpty()) {
        if (pendingReason.isEmpty() && suppressedBuckets_ == suppressedAtStart)
            pendingReason = QStringLiteral("no_samples");
        if (!pendingReason.isEmpty()) lastSuppressedReason_ = pendingReason;
    } else {
        lastSuppressedReason_ = QStringLiteral("ok");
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
        // 本地低精度建议：只发边仓 orpi.telemetry.v1 接受的字段
        // （text/risk/confidence/source）。端侧 telemetry.v1 允许的可选字段
        // metric / generated_at / quality 边侧模型是 extra="forbid" 的，发了整批会被拒，
        // 所以这里不发；低精度信息靠 confidence=0.30/0.35 体现。
        item.insert(QStringLiteral("text"), redactText(item.value(QStringLiteral("text")).toString()));
        item.insert(QStringLiteral("source"), QStringLiteral("local"));
        advice.append(item);
        if (advice.size() >= 4) break;
    }

    // 上报窗口取「最近一个 5 min 桶」，不是 1 h。
    //
    // 依据 §0.1-20「端→边 5 min 聚合批次」——决策章与正文冲突时以决策章为准。
    // §5.2 的 batch_id = deviceId + window.from + window.to，若窗口恒为整点 1 h，
    // 同一小时内每次 flush 的 from/to 完全相同 → batch_id 完全相同 → 边侧按
    // (device_id, batch_id) 唯一约束把第 2 批起全部判 duplicate（端侧还把
    // duplicate 记成成功），数据永久丢失。
    // 1 h 仍作为去重桶使用（§4.6-2「同一 subject × metric × 1h 桶最多贡献 1 次」）。
    const qint64 windowMs = flushIntervalMs_ > 0 ? flushIntervalMs_ : kMinIntervalMs;
    const qint64 windowTo = nowMs - (nowMs % windowMs);
    const qint64 windowFrom = windowTo - windowMs;
    // §4.6-2 的 1 h 去重桶由 batch_id（device+window.from+to）承担，这里不再单独
    // 计算小时起点；保留注释说明口径，避免后来人误以为去重粒度是 flushInterval。
    int minK = anonymityK_;
    for (const QJsonValue &value : aggregates) {
        const int k = value.toObject().value(QStringLiteral("k")).toInt();
        if (k > 0 && k < minK) minK = k;
    }
    const QJsonObject batch{
        {QStringLiteral("schema"), QStringLiteral("orpi.telemetry.v1")},
        {QStringLiteral("device_id"), deviceId_},
        {QStringLiteral("edge_id"), edgeId_},
        {QStringLiteral("sent_at"), static_cast<double>(nowMs)},
        {QStringLiteral("window"), QJsonObject{{QStringLiteral("from"), static_cast<double>(windowFrom)},
                                                {QStringLiteral("to"), static_cast<double>(windowTo)},
                                                {QStringLiteral("step_ms"), static_cast<double>(windowMs)}}},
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
