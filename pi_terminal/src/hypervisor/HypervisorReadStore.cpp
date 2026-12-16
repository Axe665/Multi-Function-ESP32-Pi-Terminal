#include "hypervisor/HypervisorReadStore.h"

#include <QFile>
#include <QUrl>
#include <QJsonDocument>

#include <sqlite3.h>

namespace hypervisor {

namespace {

QString columnText(sqlite3_stmt *statement, int index)
{
    const unsigned char *text = sqlite3_column_text(statement, index);
    return text ? QString::fromUtf8(reinterpret_cast<const char *>(text)) : QString();
}

}  // namespace

ReadOnlyDb::~ReadOnlyDb()
{
    close();
}

bool ReadOnlyDb::open(const QString &path, const QByteArray &key, QString *error)
{
    close();
    if (error) error->clear();
    if (path.isEmpty() || key.size() != 32) {
        if (error) *error = QStringLiteral("invalid path or key");
        return false;
    }
    sqlite3 *db = nullptr;
    // mode=ro + immutable=1：只读 bind mount 下无法创建 WAL 的 -shm；
    // 宿主在 db.grant 前已 checkpoint，immutable 读主库即可。
    const QString uri = QStringLiteral("file:") + QString::fromLatin1(
                            QUrl::toPercentEncoding(path)) + QStringLiteral("?immutable=1");
    if (sqlite3_open_v2(uri.toUtf8().constData(), &db,
                        SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, nullptr) != SQLITE_OK) {
        if (error) *error = db ? QString::fromUtf8(sqlite3_errmsg(db))
                               : QStringLiteral("open failed");
        if (db) sqlite3_close(db);
        return false;
    }
    sqlite3_key(db, key.constData(), key.size());
    sqlite3_busy_timeout(db, 2000);
    const auto run = [&](const char *sql) {
        char *message = nullptr;
        const bool ok = sqlite3_exec(db, sql, nullptr, nullptr, &message) == SQLITE_OK;
        if (!ok && error) *error = message ? QString::fromUtf8(message) : QStringLiteral("pragma failed");
        if (message) sqlite3_free(message);
        return ok;
    };
    if (!run("PRAGMA cipher_memory_security = ON") || !run("PRAGMA query_only = ON")) {
        sqlite3_close(db);
        return false;
    }
    // 必须真正读一页才知道 key 对不对：sqlite3_open 本身永远成功。
    if (!run("SELECT count(*) FROM sqlite_master")) {
        if (error) *error = QStringLiteral("unreadable database (bad key?)");
        sqlite3_close(db);
        return false;
    }
    db_ = db;
    path_ = path;
    return true;
}

void ReadOnlyDb::close()
{
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
    path_.clear();
}

ReadOnlyDb::QueryResult ReadOnlyDb::recordsSince(qint64 fromMs, qint64 toMs, int limit,
                                                int moduleId,
                                                const QString &moduleInstance) const
{
    QueryResult out;
    if (!db_) {
        out.error = QStringLiteral("database not open");
        return out;
    }
    static const char kSql[] =
        "SELECT module_id, instance, record, kind, schema_version, recorded_at, source, payload"
        " FROM module_records"
        " WHERE valid = 1 AND recorded_at >= ? AND recorded_at <= ?"
        "   AND (? = 0 OR module_id = ?)"
        "   AND (? = '' OR instance = ?)"
        " ORDER BY recorded_at DESC LIMIT ?";
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(db_, kSql, -1, &statement, nullptr) != SQLITE_OK) {
        out.error = QString::fromUtf8(sqlite3_errmsg(db_));
        return out;
    }
    sqlite3_bind_int64(statement, 1, fromMs);
    sqlite3_bind_int64(statement, 2, toMs);
    sqlite3_bind_int(statement, 3, moduleId);
    sqlite3_bind_int(statement, 4, moduleId);
    const QByteArray instanceUtf8 = moduleInstance.toUtf8();
    sqlite3_bind_text(statement, 5, instanceUtf8.constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 6, instanceUtf8.constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(statement, 7, qBound(1, limit, 5000));
    while (sqlite3_step(statement) == SQLITE_ROW) {
        RecordInput input;
        input.moduleId = sqlite3_column_int(statement, 0);
        input.moduleInstance = columnText(statement, 1);
        input.record = columnText(statement, 2);
        input.kind = columnText(statement, 3);
        input.schemaVersion = QString::number(sqlite3_column_int(statement, 4));
        input.tsMs = sqlite3_column_int64(statement, 5);
        input.source = columnText(statement, 6);
        input.payload = QJsonDocument::fromJson(columnText(statement, 7).toUtf8()).object();
        if (input.payload.isEmpty() || input.record.isEmpty()) continue;
        out.records.append(input);
    }
    sqlite3_finalize(statement);
    out.ok = true;
    return out;
}

}  // namespace hypervisor
