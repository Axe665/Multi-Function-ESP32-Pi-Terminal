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

QVector<QVariantMap> AnalyticsStore::collectiveAdvice(int limit) const
{
    QVector<QVariantMap> out;
    if (!db_ || limit <= 0) return out;
    static const char kSql[] =
        "SELECT module_id, text, risk, confidence, created_at, source FROM advice"
        " WHERE subject = '' ORDER BY created_at DESC LIMIT ?";
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &statement, nullptr) != SQLITE_OK) return out;
    sqlite3_bind_int(statement, 1, limit > 50 ? 50 : limit);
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

    // 方案 §8.3：出端 payload 只有聚合值，删掉一个 subject 无法精确重算
    // mean/slope/z/n_samples，含它的未发批次只能整批丢弃。
    int removed = 0;
    for (const Row &row : rows) {
        // 方案 §8.3：批次里的 _subjects 是端内内部字段（出端前剔除），
        // 实际写在 aggregates[]；根字段兼容旧批次。
        // 没有该字段的旧批次无法判断是否含该 subject —— 宁可不删也不误删。
        bool hit = false;
        for (const QJsonValue &candidate : row.payload.value(QStringLiteral("_subjects")).toArray()) {
            if (candidate.toString() == prefix) {
                hit = true;
                break;
            }
        }
        if (!hit) {
            for (const QJsonValue &aggregateValue :
                 row.payload.value(QStringLiteral("aggregates")).toArray()) {
                for (const QJsonValue &candidate :
                     aggregateValue.toObject().value(QStringLiteral("_subjects")).toArray()) {
                    if (candidate.toString() == prefix) {
                        hit = true;
                        break;
                    }
                }
                if (hit) break;
            }
        }
        if (!hit) continue;
        sqlite3_stmt *del = nullptr;
        if (sqlite3_prepare_v2(db_, "DELETE FROM outbox WHERE id = ?", -1, &del, nullptr)
            != SQLITE_OK)
            continue;
        sqlite3_bind_int64(del, 1, row.id);
        if (sqlite3_step(del) == SQLITE_DONE) removed += sqlite3_changes(db_);
        sqlite3_finalize(del);
    }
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
