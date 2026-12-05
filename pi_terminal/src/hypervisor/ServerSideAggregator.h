#pragma once

#include "hypervisor/FeatureStore.h"
#include "hypervisor/HypervisorAnalyticsStore.h"

#include <functional>

#include <QHash>
#include <QSet>
#include <QString>

namespace hypervisor {

// server-side 匿名聚合：只写 L2 聚合到 outbox，不写 userId/原始序列。
// 本轮不联网；outbox 是后续边侧拉取/推送的交接点。
class ServerSideAggregator {
public:
    ServerSideAggregator() = default;

    void setOutbox(const QString &path, const QString &deviceId, const QString &edgeId);
    // 方案 §4.2：k≥5 的桶同时写入设备聚合库；未接时不写。
    void setAnalytics(AnalyticsStore *store) { analytics_ = store; }
    // 方案 §8.1：outbox.jsonl 只是联调旁路，生产默认不写（明文旁路无保留期）。
    void setJsonlEnabled(bool enabled) { jsonlEnabled_ = enabled; }
    // 方案 §4.8：磁盘满时由引擎接管内存队列；返回 false 表示已转内存。
    using OutboxQueue = std::function<bool(const QJsonObject &, qint64)>;
    void setOutboxQueue(OutboxQueue queue) { outboxQueue_ = std::move(queue); }
    // 方案 §0.2：群体分析关闭时丢弃未满 k 的中间态（不保留跨关闭期的收集结果）。
    void reset() { buckets_.clear(); }
    // 方案 §8.3：删除某个 subject 后，未出端的桶里也不能再留它的贡献。
    void eraseSubject(const QString &subject);
    bool enabled() const { return !path_.isEmpty(); }
    QString outboxPath() const { return path_; }
    // 方案 §12：监控 k 抑制原因（k<5 / 无数据），health 暴露。
    int suppressedBuckets() const { return suppressedBuckets_; }
    QString lastSuppressedReason() const { return lastSuppressedReason_; }

    // 方案 §11.4 数据质量「k 值分布」：出端批次的 k 直方图与「凑够 k 的比例」。
    // 分母 = 出端批次 + 被抑制的桶判定次数；两者都只在一次 flush 里各计一次。
    QHash<int, int> kHistogram() const { return kHistogram_; }
    int emittedBatches() const { return emittedBatches_; }
    // 没有任何判定时返回 1.0（"尚无违例"），有判定时返回到 k≥5 的比例。
    double kGte5Ratio() const;
    // 测试用：只清统计，不动跨 flush 的小时桶。
    void resetQualityStats();

    // 每次最多写一条 telemetry.v1；k<5 或没有数据时返回 0。
    // force=true 供测试/手动刷新使用；默认按 5min 节流。
    int flush(const FeatureStore &store, qint64 nowMs, bool force = false, QString *error = nullptr);

    // 方案 §4.6「端→边 5 min 聚合批次」：结算节奏只由时间决定，与
    // 「本周期有没有新 record」无关。record 只决定桶里有没有新贡献；
    // 到点就必须允许结算，否则最后一批贡献会一直压在内存里等下一个 record，
    // 断流场景（用户停用模块）会永远出不了端。
    // 首次调用（lastFlushMs_==0）立即放行，避免启动后干等一个间隔。
    bool flushDue(qint64 nowMs, bool force = false) const
    {
        if (force) return true;
        return lastFlushMs_ <= 0 || nowMs - lastFlushMs_ >= flushIntervalMs_;
    }

    static constexpr int kAnonymity = 5;
    // 验证用口子：单机单用户时桶里永远只有 1 个 subject，k=5 会让 telemetry
    // 一条都出不去（lastSuppressedReason_ 恒为 pending_too_small），端到端
    // 链路根本没机会被验证。这里允许把 k 调低，但**只由显式环境变量驱动**，
    // 默认仍是 5——生产行为不变。
    static constexpr int kDefaultAnonymity = kAnonymity;
    static constexpr int kMinAnonymity = 1;
    static constexpr int kMaxAnonymity = 1000;
    int anonymityK() const { return anonymityK_; }
    void setAnonymityK(int k)
    {
        anonymityK_ = qBound(kMinAnonymity, k, kMaxAnonymity);
    }
    static constexpr qint64 kMinIntervalMs = 5LL * 60 * 1000;

    // 方案 §5.2：边可以通过 cmd 主题下发 set_cadence 调整出端节奏。
    // 端点内仍限幅 60 s–3600 s，避免被边设成 0 把批次打爆。
    qint64 flushIntervalMs() const { return flushIntervalMs_; }
    void setFlushIntervalMs(qint64 intervalMs)
    {
        flushIntervalMs_ = qBound(kMinIntervalMs, intervalMs, 3600000LL);
    }

private:
    QString path_;
    QString deviceId_ = QStringLiteral("orpi-terminal");
    QString edgeId_ = QStringLiteral("local-edge");
    qint64 lastFlushMs_ = 0;
    qint64 flushIntervalMs_ = kMinIntervalMs;
    // 跨 flush 累计的小时桶：同一 subject × metric × 1h 最多贡献一次（方案 §4.6）。
    // 必须跨 flush 保留，否则逐个到达的用户会被互相挤掉，k 永远凑不齐。
    // 方案 §0.1-20：端→边 5 min 批次，所以 emitted 是 per-subject 集合，
    // 不是整个桶的布尔；每 5 min 只要有新的 ≥k 个 subject 就再发一批。
    struct HourBucket {
        qint64 hourMs = 0;
        QString metric;
        int moduleId = 0;
        // subject → 5m 特征；k 抑制按 subject 数判断，写 agg 时逐 subject 一行。
        QHash<QString, WindowFeature> subjects;
        // 本 1h 桶里已经出端过的 subject，避免重复贡献。
        QSet<QString> emitted;
    };
    QHash<QString, HourBucket> buckets_;
    int suppressedBuckets_ = 0;
    QString lastSuppressedReason_;
    int anonymityK_ = kDefaultAnonymity;
    // 方案 §11.4：k 值分布（k → 出端批次次数）与出端批次总数。
    QHash<int, int> kHistogram_;
    int emittedBatches_ = 0;
    AnalyticsStore *analytics_ = nullptr;
    OutboxQueue outboxQueue_;
    qint64 lastPruneMs_ = 0;
    bool jsonlEnabled_ = false;
};

}  // namespace hypervisor
