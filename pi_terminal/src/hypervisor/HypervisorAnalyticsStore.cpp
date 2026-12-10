#include "hypervisor/HypervisorAnalyticsStore.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <sqlite3.h>

namespace hypervisor {

namespace {

const char kSchema[] =
    "CREATE TABLE IF NOT EXISTS agg("
    " metric TEXT NOT NULL, bucket_ms INTEGER NOT NULL, subject TEXT NOT NULL,"
    " module_id INTEGER NOT NULL, n INTEGER NOT NULL, mean REAL, min REAL, max REAL,"
    " std REAL, slope REAL, z REAL, updated_at INTEGER NOT NULL,"
    " PRIMARY KEY(metric, bucket_ms, subject, module_id));"
    "CREATE INDEX IF NOT EXISTS agg_by_bucket ON agg(bucket_ms);"
    "CREATE TABLE IF NOT EXISTS advice("
    " id INTEGER PRIMARY KEY, subject TEXT, module_id INTEGER, text TEXT, risk TEXT,"
    " confidence REAL, created_at INTEGER, source TEXT);"
    "CREATE INDEX IF NOT EXISTS advice_by_time ON advice(created_at);"
    // v2.3：建议历史迁用户库后，advice 表停写（保留给旧版本回滚兼容）。
    // 夜间推理在未登录时无法访问用户库，先把结果暂存在设备侧；宿主登录后
    // 取走写进该用户的库并清空。只存假名 subject，不存明文用户身份。
    "CREATE TABLE IF NOT EXISTS advice_staging("
    " id INTEGER PRIMARY KEY AUTOINCREMENT, subject TEXT NOT NULL, module_id INTEGER NOT NULL,"
    " text TEXT NOT NULL, risk TEXT NOT NULL, confidence REAL NOT NULL,"
    " created_at INTEGER NOT NULL, source TEXT NOT NULL DEFAULT 'rule',"
    " rule_id TEXT NOT NULL DEFAULT '', metric TEXT NOT NULL DEFAULT '');"
    "CREATE INDEX IF NOT EXISTS advice_staging_subject ON advice_staging(subject, created_at);"
    "CREATE TABLE IF NOT EXISTS outbox("
    " id INTEGER PRIMARY KEY, kind TEXT, payload TEXT, created_at INTEGER,"
    " tries INTEGER DEFAULT 0, next_at INTEGER, sent_at INTEGER);"
    "CREATE INDEX IF NOT EXISTS outbox_pending ON outbox(sent_at, next_at);";

}  // namespace

AnalyticsStore::~AnalyticsStore()
{
    close();
}

bool AnalyticsStore::open(const QString &path, const QByteArray &key, QString *error)
{
    close();
    if (error) error->clear();
    if (path.isEmpty() || key.size() != 32) {
        lastError_ = QStringLiteral("invalid path or key");
        if (error) *error = lastError_;
        return false;
    }
    QDir().mkpath(QFileInfo(path).absolutePath());
    sqlite3 *db = nullptr;
    if (sqlite3_open(QFile::encodeName(path).constData(), &db) != SQLITE_OK) {
        lastError_ = db ? QString::fromUtf8(sqlite3_errmsg(db)) : QStringLiteral("open failed");
        if (db) sqlite3_close(db);
        if (error) *error = lastError_;
        return false;
    }
    sqlite3_key(db, key.constData(), key.size());
    const auto run = [&](const char *sql) {
        char *message = nullptr;
        const bool ok = sqlite3_exec(db, sql, nullptr, nullptr, &message) == SQLITE_OK;
        if (!ok) {
            lastError_ = message ? QString::fromUtf8(message) : QStringLiteral("exec failed");
        }
        if (message) sqlite3_free(message);
        return ok;
    };
    // 与用户库同一套硬化：密钥/临时表不落明文，删除页清零。
    const bool hardened = run("PRAGMA cipher_memory_security = ON")
        && run("PRAGMA temp_store = MEMORY") && run("PRAGMA journal_mode = DELETE")
        && run("PRAGMA secure_delete = ON");
    if (!hardened || !run(kSchema)) {
        if (error) *error = lastError_;
        sqlite3_close(db);
        return false;
    }
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    db_ = db;
    path_ = path;
    return true;
}

void AnalyticsStore::close()
{
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
    path_.clear();
}

bool AnalyticsStore::exec(const QString &sql)
{
    if (!db_) return false;
    char *message = nullptr;
    const bool ok = sqlite3_exec(db_, sql.toUtf8().constData(), nullptr, nullptr, &message)
        == SQLITE_OK;
    if (!ok) lastError_ = message ? QString::fromUtf8(message) : QStringLiteral("exec failed");
    if (message) sqlite3_free(message);
    return ok;
}

bool AnalyticsStore::upsertAggregate(const QString &metric, qint64 bucketMs,
                                     const QString &subject, int moduleId,
                                     const WindowFeature &feature, qint64 nowMs)
{
    if (!db_) return false;
    static const char kSql[] =
        "INSERT OR REPLACE INTO agg(metric, bucket_ms, subject, module_id, n, mean, min, max,"
        " std, slope, z, updated_at) VALUES(?,?,?,?,?,?,?,?,?,?,?,?)";
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &statement, nullptr) != SQLITE_OK) {
        lastError_ = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    sqlite3_bind_text(statement, 1, metric.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(statement, 2, bucketMs);
    sqlite3_bind_text(statement, 3, subject.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(statement, 4, moduleId);
    sqlite3_bind_int(statement, 5, feature.n);
    sqlite3_bind_double(statement, 6, feature.mean);
    sqlite3_bind_double(statement, 7, feature.min);
    sqlite3_bind_double(statement, 8, feature.max);
    sqlite3_bind_double(statement, 9, feature.std);
    sqlite3_bind_double(statement, 10, feature.slope);
    sqlite3_bind_double(statement, 11, feature.z);
    sqlite3_bind_int64(statement, 12, nowMs);
    const bool ok = sqlite3_step(statement) == SQLITE_DONE;
    if (!ok) lastError_ = QString::fromUtf8(sqlite3_errmsg(db_));
    sqlite3_finalize(statement);
    return ok;
}

QVector<QVariantMap> AnalyticsStore::recentAdvice(const QString &subject, int limit) const
{
    QVector<QVariantMap> out;
    if (!db_ || limit <= 0) return out;
    static const char kSql[] =
        "SELECT module_id, text, risk, confidence, created_at, source FROM advice"
        " WHERE subject = ? ORDER BY created_at DESC LIMIT ?";
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &statement, nullptr) != SQLITE_OK) return out;
    sqlite3_bind_text(statement, 1, subject.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(statement, 2, limit > 200 ? 200 : limit);
    while (sqlite3_step(statement) == SQLITE_ROW) {
        QVariantMap row;
        row.insert(QStringLiteral("module_id"), sqlite3_column_int(statement, 0));
        row.insert(QStringLiteral("text"), QString::fromUtf8(reinterpret_cast<const char *>(
                                                sqlite3_column_text(statement, 1))));
        row.insert(QStringLiteral("risk"), QString::fromUtf8(reinterpret_cast<const char *>(
                                                sqlite3_column_text(statement, 2))));
        row.insert(QStringLiteral("confidence"), sqlite3_column_double(statement, 3));
        row.insert(QStringLiteral("generated_at"),
                   static_cast<double>(sqlite3_column_int64(statement, 4)));
        row.insert(QStringLiteral("source"), QString::fromUtf8(reinterpret_cast<const char *>(
                                                sqlite3_column_text(statement, 5))));
        out.append(row);
    }
    sqlite3_finalize(statement);
    return out;
}

bool AnalyticsStore::insertAdvice(const QString &subject, int moduleId, const AdviceItem &item,
                                  const QString &source, qint64 nowMs)
{
    if (!db_) return false;
    static const char kSql[] =
        "INSERT INTO advice(subject, module_id, text, risk, confidence, created_at, source)"
        " VALUES(?,?,?,?,?,?,?)";
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &statement, nullptr) != SQLITE_OK) {
        lastError_ = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    sqlite3_bind_text(statement, 1, subject.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(statement, 2, moduleId);
    sqlite3_bind_text(statement, 3, item.text.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 4, item.risk.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_double(statement, 5, item.confidence);
    sqlite3_bind_int64(statement, 6, nowMs);
    sqlite3_bind_text(statement, 7, source.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(statement) == SQLITE_DONE;
    if (!ok) lastError_ = QString::fromUtf8(sqlite3_errmsg(db_));
    sqlite3_finalize(statement);
    return ok;
}

bool AnalyticsStore::beginBatch()
{
    if (!db_) return false;
    return sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK;
}

bool AnalyticsStore::commitBatch()
{
    if (!db_) return false;
    return sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK;
}

bool AnalyticsStore::insertStagingAdvice(const QString &subject, int moduleId,
                                         const AdviceItem &item, const QString &source,
                                         qint64 nowMs)
{
    if (!db_ || subject.isEmpty() || item.text.isEmpty()) return false;
    static const char kSql[] =
        "INSERT INTO advice_staging(subject, module_id, text, risk, confidence,"
        " created_at, source, rule_id, metric) VALUES(?,?,?,?,?,?,?,?,?)";
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &statement, nullptr) != SQLITE_OK) {
        lastError_ = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    sqlite3_bind_text(statement, 1, subject.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(statement, 2, moduleId);
    sqlite3_bind_text(statement, 3, item.text.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 4, item.risk.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_double(statement, 5, item.confidence);
    sqlite3_bind_int64(statement, 6, nowMs);
    sqlite3_bind_text(statement, 7, source.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 8, item.ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 9, item.metric.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(statement) == SQLITE_DONE;
    if (!ok) lastError_ = QString::fromUtf8(sqlite3_errmsg(db_));
    sqlite3_finalize(statement);
    return ok;
}

QVector<QVariantMap> AnalyticsStore::stagingAdvice(const QString &subject, int limit) const
{
    QVector<QVariantMap> out;
    if (!db_ || subject.isEmpty() || limit <= 0) return out;
    static const char kSql[] =
        "SELECT module_id, text, risk, confidence, created_at, source, rule_id, metric"
        " FROM advice_staging WHERE subject = ? ORDER BY created_at DESC LIMIT ?";
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &statement, nullptr) != SQLITE_OK) return out;
    sqlite3_bind_text(statement, 1, subject.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(statement, 2, limit > 200 ? 200 : limit);
    while (sqlite3_step(statement) == SQLITE_ROW) {
        QVariantMap row;
        row.insert(QStringLiteral("module_id"), sqlite3_column_int(statement, 0));
        row.insert(QStringLiteral("text"), QString::fromUtf8(reinterpret_cast<const char *>(
                                                sqlite3_column_text(statement, 1))));
        row.insert(QStringLiteral("risk"), QString::fromUtf8(reinterpret_cast<const char *>(
                                                sqlite3_column_text(statement, 2))));
        row.insert(QStringLiteral("confidence"), sqlite3_column_double(statement, 3));
        row.insert(QStringLiteral("generated_at"),
                   static_cast<double>(sqlite3_column_int64(statement, 4)));
        row.insert(QStringLiteral("source"), QString::fromUtf8(reinterpret_cast<const char *>(
                                                sqlite3_column_text(statement, 5))));
        row.insert(QStringLiteral("rule_id"), QString::fromUtf8(reinterpret_cast<const char *>(
                                                sqlite3_column_text(statement, 6))));
        row.insert(QStringLiteral("metric"), QString::fromUtf8(reinterpret_cast<const char *>(
                                                sqlite3_column_text(statement, 7))));
        out.append(row);
    }
    sqlite3_finalize(statement);
    return out;
}

int AnalyticsStore::clearStagingAdvice(const QString &subject)
{
    if (!db_ || subject.isEmpty()) return 0;
    static const char kSql[] = "DELETE FROM advice_staging WHERE subject = ?";
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &statement, nullptr) != SQLITE_OK) return 0;
    sqlite3_bind_text(statement, 1, subject.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(statement) == SQLITE_DONE;
    sqlite3_finalize(statement);
    return ok ? sqlite3_changes(db_) : 0;
}

bool AnalyticsStore::enqueueOutbox(const QString &kind, const QJsonObject &payload, qint64 nowMs)
{
    if (!db_) return false;
    static const char kSql[] =
        "INSERT INTO outbox(kind, payload, created_at, tries, next_at, sent_at)"
        " VALUES(?,?,?,0,?,NULL)";
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &statement, nullptr) != SQLITE_OK) {
        lastError_ = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    const QByteArray json = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    sqlite3_bind_text(statement, 1, kind.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 2, json.constData(), json.size(), SQLITE_TRANSIENT);
    sqlite3_bind_int64(statement, 3, nowMs);
    sqlite3_bind_int64(statement, 4, nowMs);
    const bool ok = sqlite3_step(statement) == SQLITE_DONE;
    if (!ok) lastError_ = QString::fromUtf8(sqlite3_errmsg(db_));
    sqlite3_finalize(statement);
    return ok;
}

int AnalyticsStore::prune(qint64 nowMs, int aggRetentionDays, int adviceRetentionDays,
                          int outboxRetentionDays, int outboxUnsentRetentionDays)
{
    if (!db_) return 0;
    const qint64 day = 24LL * 60 * 60 * 1000;
    const qint64 aggCutoff = nowMs - qMax(1, aggRetentionDays) * day;
    const qint64 adviceCutoff = nowMs - qMax(1, adviceRetentionDays) * day;
    const qint64 outboxCutoff = nowMs - qMax(1, outboxRetentionDays) * day;
    int removed = 0;
    const auto remove = [&](const char *sql, qint64 cutoff) {
        sqlite3_stmt *statement = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &statement, nullptr) != SQLITE_OK) return;
        sqlite3_bind_int64(statement, 1, cutoff);
        if (sqlite3_step(statement) == SQLITE_DONE) removed += sqlite3_changes(db_);
        sqlite3_finalize(statement);
    };
    remove("DELETE FROM agg WHERE bucket_ms < ?", aggCutoff);
    remove("DELETE FROM advice WHERE created_at < ?", adviceCutoff);
    remove("DELETE FROM outbox WHERE sent_at IS NOT NULL AND sent_at < ?", outboxCutoff);
    // 未发送且超过断网保留期：丢弃并计数（health 的 outbox_dropped 由引擎另计）。
    const qint64 unsentCutoff = nowMs - qMax(1, outboxUnsentRetentionDays) * day;
    remove("DELETE FROM outbox WHERE sent_at IS NULL AND created_at < ?", unsentCutoff);
    return removed;
}

QVector<AnalyticsStore::OutboxRow> AnalyticsStore::pendingOutbox(qint64 nowMs, int limit) const
{
    QVector<OutboxRow> out;
    if (!db_) return out;
    static const char kSql[] =
        "SELECT id, kind, payload, tries FROM outbox"
        " WHERE sent_at IS NULL AND next_at <= ? ORDER BY id LIMIT ?";
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &statement, nullptr) != SQLITE_OK) return out;
    sqlite3_bind_int64(statement, 1, nowMs);
    sqlite3_bind_int(statement, 2, qBound(1, limit, 100));
    while (sqlite3_step(statement) == SQLITE_ROW) {
        OutboxRow row;
        row.id = sqlite3_column_int64(statement, 0);
        row.kind = QString::fromUtf8(
            reinterpret_cast<const char *>(sqlite3_column_text(statement, 1)));
        row.payload = QString::fromUtf8(
            reinterpret_cast<const char *>(sqlite3_column_text(statement, 2)));
        row.tries = sqlite3_column_int(statement, 3);
        out.append(row);
    }
    sqlite3_finalize(statement);
    return out;
}

int AnalyticsStore::pendingOutboxCount(qint64 nowMs) const
{
    if (!db_) return 0;
    static const char kSql[] =
        "SELECT COUNT(*) FROM outbox WHERE sent_at IS NULL AND next_at <= ?";
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &statement, nullptr) != SQLITE_OK) return 0;
    sqlite3_bind_int64(statement, 1, nowMs);
    int rows = 0;
    if (sqlite3_step(statement) == SQLITE_ROW) rows = sqlite3_column_int(statement, 0);
    sqlite3_finalize(statement);
    return rows;
}

bool AnalyticsStore::markOutboxSent(qint64 id, qint64 nowMs)
{
    if (!db_) return false;
    static const char kSql[] = "UPDATE outbox SET sent_at = ?, tries = tries + 1 WHERE id = ?";
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &statement, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(statement, 1, nowMs);
    sqlite3_bind_int64(statement, 2, id);
    const bool ok = sqlite3_step(statement) == SQLITE_DONE && sqlite3_changes(db_) == 1;
    sqlite3_finalize(statement);
    return ok;
}

bool AnalyticsStore::dropOutbox(qint64 id)
{
    if (!db_) return false;
    static const char kSql[] = "DELETE FROM outbox WHERE id = ?";
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &statement, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(statement, 1, id);
    const bool ok = sqlite3_step(statement) == SQLITE_DONE;
    sqlite3_finalize(statement);
    return ok;
}

bool AnalyticsStore::markOutboxFailed(qint64 id, int tries, qint64 nextAtMs)
{
    if (!db_) return false;
    static const char kSql[] = "UPDATE outbox SET tries = ?, next_at = ? WHERE id = ?";
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &statement, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int(statement, 1, qMax(1, tries));
    sqlite3_bind_int64(statement, 2, nextAtMs);
    sqlite3_bind_int64(statement, 3, id);
    const bool ok = sqlite3_step(statement) == SQLITE_DONE;
    sqlite3_finalize(statement);
    return ok;
}

int AnalyticsStore::deleteSubject(const QString &subject, int kAnonymity)
{
    if (!db_ || subject.isEmpty()) return 0;
    int removed = 0;
    const auto removeBySubject = [&](const char *sql) {
        sqlite3_stmt *statement = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &statement, nullptr) != SQLITE_OK) return;
        sqlite3_bind_text(statement, 1, subject.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(statement) == SQLITE_DONE) removed += sqlite3_changes(db_);
        sqlite3_finalize(statement);
    };
    removeBySubject("DELETE FROM agg WHERE subject = ?");
    removeBySubject("DELETE FROM advice WHERE subject = ?");

    // 重算：同一 (metric,bucket,module) 桶内剩余 subject 数 <k 时整桶丢弃，
    // 避免"删掉一个人但桶还在"导致 k 匿名失效。
    struct BucketKey {
        QString metric;
        qint64 bucketMs = 0;
        int moduleId = 0;
    };
    QVector<BucketKey> buckets;
    sqlite3_stmt *statement = nullptr;
    static const char kSmallBuckets[] =
        "SELECT metric, bucket_ms, module_id FROM agg GROUP BY metric, bucket_ms, module_id"
        " HAVING COUNT(DISTINCT subject) < ?";
    if (sqlite3_prepare_v2(db_, kSmallBuckets, -1, &statement, nullptr) == SQLITE_OK) {
        sqlite3_bind_int(statement, 1, qMax(2, kAnonymity));
        while (sqlite3_step(statement) == SQLITE_ROW) {
            BucketKey key;
            key.metric = QString::fromUtf8(
                reinterpret_cast<const char *>(sqlite3_column_text(statement, 0)));
            key.bucketMs = sqlite3_column_int64(statement, 1);
            key.moduleId = sqlite3_column_int(statement, 2);
            buckets.append(key);
        }
        sqlite3_finalize(statement);
    }
    for (const BucketKey &key : buckets) {
        sqlite3_stmt *drop = nullptr;
        if (sqlite3_prepare_v2(db_,
                "DELETE FROM agg WHERE metric = ? AND bucket_ms = ? AND module_id = ?",
                -1, &drop, nullptr) != SQLITE_OK)
            continue;
        sqlite3_bind_text(drop, 1, key.metric.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(drop, 2, key.bucketMs);
        sqlite3_bind_int(drop, 3, key.moduleId);
        if (sqlite3_step(drop) == SQLITE_DONE) removed += sqlite3_changes(db_);
        sqlite3_finalize(drop);
    }
    // 方案 §8.3：未出端的 outbox 批次也要撤回该 subject 的贡献。
    removed += deleteSubjectOutbox(subject, kAnonymity);
    return removed;
}

int AnalyticsStore::deleteSubjectOutbox(const QString &subject, int kAnonymity)
{
    Q_UNUSED(kAnonymity);
    if (!db_ || subject.isEmpty()) return 0;
    const QString prefix = subject.left(16);
    struct Row {
        qint64 id = 0;
        QJsonObject payload;
    };
    QVector<Row> rows;
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT id, payload FROM outbox WHERE sent_at IS NULL",
                           -1, &statement, nullptr) != SQLITE_OK)
        return 0;
    while (sqlite3_step(statement) == SQLITE_ROW) {
        Row row;
        row.id = sqlite3_column_int64(statement, 0);
        const char *text = reinterpret_cast<const char *>(sqlite3_column_text(statement, 1));
        row.payload = QJsonDocument::fromJson(QByteArray(text ? text : "")).object();
        rows.append(row);
    }
    sqlite3_finalize(statement);

    // 方案 §0.2-3 / §8.3：per-subject contribution token，可删除/重算。
    // 批次的 aggregates[]._subjects 里带每个 subject 的分量（n/mean/slope/z），
    // 因此删除某个 subject 时可以从批次里剔除它并重算，而不是把整批丢掉
    // （整批丢弃会连带销毁同批其他用户的贡献，与界面承诺「其他用户不受影响」矛盾）。
    int removed = 0;
    int recomputed = 0;
    for (const Row &row : rows) {
        QJsonArray aggregates = row.payload.value(QStringLiteral("aggregates")).toArray();
        bool touched = false;
        bool legacyHit = false;
        QJsonArray keptAggregates;
        for (const QJsonValue &aggregateValue : aggregates) {
            QJsonObject aggregate = aggregateValue.toObject();
            const QJsonArray tokens = aggregate.value(QStringLiteral("_subjects")).toArray();
            QJsonArray keptTokens;
            bool dropped = false;
            for (const QJsonValue &tokenValue : tokens) {
                if (tokenValue.isObject()) {
                    // 新格式：contribution token，按假名前缀匹配后剔除。
                    const QJsonObject token = tokenValue.toObject();
                    if (token.value(QStringLiteral("s")).toString() == prefix) {
                        dropped = true;
                        continue;
                    }
                    keptTokens.append(token);
                } else {
                    // 旧格式（纯字符串数组）：没有分量，无法重算。
                    if (tokenValue.toString() == prefix) legacyHit = true;
                    keptTokens.append(tokenValue);
                }
            }
            if (!dropped) {
                // 根字段兼容：旧批次把 _subjects 放在 payload 根上。
                keptAggregates.append(aggregate);
                continue;
            }
            touched = true;
            if (keptTokens.isEmpty()) continue;  // 该 aggregate 只剩被删的 subject

            // 重算聚合值：按剩余 token 的分量重新求和。
            int nSubjects = 0;
            int samples = 0;
            double meanSum = 0.0;
            double slopeSum = 0.0;
            double zSum = 0.0;
            for (const QJsonValue &tokenValue : keptTokens) {
                const QJsonObject token = tokenValue.toObject();
                ++nSubjects;
                samples += token.value(QStringLiteral("n")).toInt();
                meanSum += token.value(QStringLiteral("mean")).toDouble();
                slopeSum += token.value(QStringLiteral("slope")).toDouble();
                zSum += token.value(QStringLiteral("z")).toDouble();
            }
            aggregate.insert(QStringLiteral("n_subjects"), nSubjects);
            aggregate.insert(QStringLiteral("n_samples"), samples);
            aggregate.insert(QStringLiteral("mean"),
                             std::round((meanSum / nSubjects) * 10.0) / 10.0);
            aggregate.insert(QStringLiteral("slope"), slopeSum / nSubjects);
            aggregate.insert(QStringLiteral("z"), zSum / nSubjects);
            aggregate.insert(QStringLiteral("k"), nSubjects);
            aggregate.insert(QStringLiteral("_subjects"), keptTokens);
            keptAggregates.append(aggregate);
        }

        if (!touched) {
            // 旧格式批次命中：没有分量可用于重算，只能整批作废（保留原行为）。
            if (!legacyHit) continue;
            sqlite3_stmt *del = nullptr;
            if (sqlite3_prepare_v2(db_, "DELETE FROM outbox WHERE id = ?", -1, &del, nullptr)
                != SQLITE_OK)
                continue;
            sqlite3_bind_int64(del, 1, row.id);
            if (sqlite3_step(del) == SQLITE_DONE) removed += sqlite3_changes(db_);
            sqlite3_finalize(del);
            continue;
        }

        if (keptAggregates.isEmpty()) {
            // 该批次只剩被删 subject 的贡献：整行删除。
            sqlite3_stmt *del = nullptr;
            if (sqlite3_prepare_v2(db_, "DELETE FROM outbox WHERE id = ?", -1, &del, nullptr)
                != SQLITE_OK)
                continue;
            sqlite3_bind_int64(del, 1, row.id);
            if (sqlite3_step(del) == SQLITE_DONE) removed += sqlite3_changes(db_);
            sqlite3_finalize(del);
            continue;
        }

        // 仍有其他用户的贡献：就地重写 payload，批次继续有效。
        QJsonObject updated = row.payload;
        updated.insert(QStringLiteral("aggregates"), keptAggregates);
        updated.remove(QStringLiteral("_subjects"));
        const QByteArray json = QJsonDocument(updated).toJson(QJsonDocument::Compact);
        sqlite3_stmt *upd = nullptr;
        if (sqlite3_prepare_v2(db_, "UPDATE outbox SET payload = ? WHERE id = ?", -1, &upd, nullptr)
            != SQLITE_OK)
            continue;
        sqlite3_bind_text(upd, 1, json.constData(), json.size(), SQLITE_TRANSIENT);
        sqlite3_bind_int64(upd, 2, row.id);
        if (sqlite3_step(upd) == SQLITE_DONE) ++recomputed;
        sqlite3_finalize(upd);
    }
    if (recomputed > 0)
        qInfo("analytics: %d pending batches recomputed after subject deletion", recomputed);
    return removed;
}

int AnalyticsStore::count(const QString &table) const
{
    if (!db_) return -1;
    // 表名只来自本类内部常量，不接受外部输入。
    const QString sql = QStringLiteral("SELECT COUNT(*) FROM ") + table;
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(db_, sql.toUtf8().constData(), -1, &statement, nullptr) != SQLITE_OK)
        return -1;
    int rows = 0;
    if (sqlite3_step(statement) == SQLITE_ROW) rows = sqlite3_column_int(statement, 0);
    sqlite3_finalize(statement);
    return rows;
}

}  // namespace hypervisor
