#pragma once

#include "hypervisor/HypervisorTypes.h"

#include <QHash>
#include <QSet>
#include <QStringList>
#include <QVector>

namespace hypervisor {

class FeatureStore {
public:
    struct IngestResult {
        bool accepted = false;
        QString error;
        QStringList metrics;
        int inserted = 0;
        int duplicates = 0;
    };

    // allowHistorical=true 用于 7 天基线回填：接受 7 天内的历史点；
    // 实时推送仍只接受 24h（方案 §4.2：实时转发 + 补读对账分开）。
    IngestResult ingest(const QString &userKey, const RecordInput &record, qint64 nowMs,
                        bool allowHistorical = false);
    FeatureSnapshot snapshot(const QString &userKey, qint64 nowMs) const;
    FeatureSnapshot snapshotForModule(const QString &userKey, int moduleId, qint64 nowMs) const;
    // 服务端匿名聚合用：当前进程内所有用户的快照（不含明文用户 ID）。
    QVector<FeatureSnapshot> allSnapshots(qint64 nowMs) const;

    int seriesCount() const { return series_.size(); }
    void clear() { series_.clear(); }
    // 方案 §8.3 删除权：按 subject 清掉该用户的 5m 桶，避免删除后仍被聚合成出端批次。
    // series_ 的 key 是 userKey|moduleId|moduleInstance|metric，必须按前缀删。
    // 实例进 key：访问门控按 deviceUid + module_instance 授权，同一 module_id 的
    // 不同实例（例：一台已批准、一台已撤销）不能把特征/自动建议混在一个序列里。
    void erase(const QString &userKey)
    {
        const QString prefix = userKey + QLatin1Char('|');
        for (auto it = series_.begin(); it != series_.end();) {
            if (it.key().startsWith(prefix)) it = series_.erase(it);
            else ++it;
        }
    }

private:
    struct Sample {
        qint64 tsMs = 0;
        double value = 0.0;
    };
    struct Bucket {
        qint64 minuteMs = 0;
        double sum = 0.0;
        int n = 0;
        double min = 0.0;
        double max = 0.0;
        double last = 0.0;
        qint64 lastTsMs = 0;
    };
    struct Series {
        QString metric;
        int moduleId = 0;
        QString moduleInstance;
        QVector<Sample> raw;
        QMap<qint64, Bucket> buckets;
        QSet<qint64> seen;
    };

    // 近 7 天同一日时段（±30 min）的基线；桶数不足时 n=0。
    struct BaselineStats {
        int n = 0;
        double mean = 0.0;
        double std = 0.0;
        // 方案 §4.3：中位数绝对偏差（已乘 1.4826 转成 std 尺度）。
        double mad = 0.0;
    };
    static BaselineStats baselineStats(const QMap<qint64, Bucket> &buckets, qint64 nowMs);

    static QString keyOf(const QString &userKey, int moduleId, const QString &moduleInstance,
                         const QString &metric);
    static WindowFeature computeRaw(const QVector<Sample> &samples, qint64 nowMs);
    static WindowFeature computeBuckets(const QMap<qint64, Bucket> &buckets, qint64 fromMs, qint64 nowMs);
    static bool sameModule(const Series &series, int moduleId) { return moduleId <= 0 || series.moduleId == moduleId; }

    QHash<QString, Series> series_;
};

QJsonObject featureSnapshotToJson(const FeatureSnapshot &snapshot);

}  // namespace hypervisor
