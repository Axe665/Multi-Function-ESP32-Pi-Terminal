#pragma once

#include "hypervisor/HypervisorTypes.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>

struct sqlite3;

namespace hypervisor {

// 方案 §4.2 设备聚合库：/var/lib/orange-pi-terminal/analytics.db（SQLCipher，
// 密钥派生自 device_salt）。三张表：agg / advice / outbox。
// 只由 daemon 写入；用户库与它不共享密钥。
class AnalyticsStore {
public:
    AnalyticsStore() = default;
    ~AnalyticsStore();
    AnalyticsStore(const AnalyticsStore &) = delete;
    AnalyticsStore &operator=(const AnalyticsStore &) = delete;

    bool open(const QString &path, const QByteArray &key, QString *error = nullptr);
    void close();
    bool isOpen() const { return db_ != nullptr; }
    QString path() const { return path_; }
    QString lastError() const { return lastError_; }

    // 主键 (metric,bucket_ms,subject,module_id)；k<5 的桶由调用方拦下。
    bool upsertAggregate(const QString &metric, qint64 bucketMs, const QString &subject,
                         int moduleId, const WindowFeature &feature, qint64 nowMs);
    bool insertAdvice(const QString &subject, int moduleId, const AdviceItem &item,
                      const QString &source, qint64 nowMs);
    // v2.3：设备库 advice 表停写，建议历史迁用户库。夜间未登录时暂存到这里，
    // 宿主登录后取走写入用户库并调用 clearStagingAdvice() 清空。
    bool insertStagingAdvice(const QString &subject, int moduleId, const AdviceItem &item,
                             const QString &source, qint64 nowMs);
    QVector<QVariantMap> stagingAdvice(const QString &subject, int limit = 50) const;
    int clearStagingAdvice(const QString &subject);
    // §4.5：打开建议页时回显该用户历史上已产生的建议（最多 limit 条）。
    QVector<QVariantMap> recentAdvice(const QString &subject, int limit = 50) const;
    bool enqueueOutbox(const QString &kind, const QJsonObject &payload, qint64 nowMs);
    // 方案 §11.2：5 min 批次 <100 ms。把一次 flush 的多行写入并到一个事务，
    // 避免 SQLCipher 每行一次提交。
    bool beginBatch();
    bool commitBatch();
    // 方案 §8.1/§8.2：L1 聚合 90 天、L3 建议文本 365 天、L2 批次（已发送 outbox）30 天；
    // 方案 §0.1-20：断网 outbox 只保留 7 天，未发送的超期行同样丢弃（计数）。
    int prune(qint64 nowMs, int aggRetentionDays = 90, int adviceRetentionDays = 365,
              int outboxRetentionDays = 30, int outboxUnsentRetentionDays = 7);
    // 方案 §8.3 删除权：按 per-subject 贡献删除；剩余 subject <k 的桶整桶丢弃。
    int deleteSubject(const QString &subject, int kAnonymity = 5);
    // 方案 §8.3：删除权也要覆盖还没出端的 outbox 批次，否则 7 天内仍会带假名出端。
    int deleteSubjectOutbox(const QString &subject, int kAnonymity = 5);

    int count(const QString &table) const;

    // 方案 §4.6 outbox：未发送、到期的队列行。
    struct OutboxRow {
        qint64 id = 0;
        QString kind;
        QString payload;
        int tries = 0;
    };
    QVector<OutboxRow> pendingOutbox(qint64 nowMs, int limit) const;
    int pendingOutboxCount(qint64 nowMs) const;
    bool markOutboxSent(qint64 id, qint64 nowMs);
    bool markOutboxFailed(qint64 id, int tries, qint64 nextAtMs);
    // 重投次数超过上限时放弃该批次：删行（不是标记），并把数据计入
    // outbox_dropped 统计。7 天保留期是兜底，这条路径让「边持续拒收」
    // 的数据更早停止占用队列。
    bool dropOutbox(qint64 id);

private:
    bool exec(const QString &sql);
    sqlite3 *db_ = nullptr;
    QString path_;
    QString lastError_;
};

}  // namespace hypervisor
