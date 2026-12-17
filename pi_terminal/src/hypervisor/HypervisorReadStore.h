#pragma once

#include "hypervisor/HypervisorTypes.h"

#include <QByteArray>
#include <QString>
#include <QVector>

struct sqlite3;

namespace hypervisor {

// 方案 §4.2：宿主下发短时只读密钥后，HyperVisor 以 mode=ro 打开用户库。
// 只允许本类内置的 SELECT；没有写/DDL/ATTACH 入口，连接本身也带 query_only。
class ReadOnlyDb {
public:
    ReadOnlyDb() = default;
    ~ReadOnlyDb();
    ReadOnlyDb(const ReadOnlyDb &) = delete;
    ReadOnlyDb &operator=(const ReadOnlyDb &) = delete;

    bool open(const QString &path, const QByteArray &key, QString *error = nullptr);
    void close();
    bool isOpen() const { return db_ != nullptr; }
    QString path() const { return path_; }

    struct QueryResult {
        bool ok = false;
        QString error;
        QVector<RecordInput> records;
    };
    // 按时间窗补读 module_records；limit 上限 5000。
    // moduleId=0 表示该用户全部模块（db.grant 未指定时）。
    // moduleInstance 非空时只读该模块实例（按 deviceUid + module_instance 授权，
    // 不只按 module_id）；空表示不限定实例。
    QueryResult recordsSince(qint64 fromMs, qint64 toMs, int limit,
                             int moduleId = 0, const QString &moduleInstance = {}) const;

private:
    sqlite3 *db_ = nullptr;
    QString path_;
};

}  // namespace hypervisor
