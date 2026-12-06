#pragma once

#include "security/Backup.h"

#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>

#include <atomic>

namespace security {

class UserDatabase;

// 备份/恢复的后台状态机。
//
// SQLCipher 连接始终留在主线程：按块查询/写入，PBKDF2、加解密和文件 IO
// 放到 worker。这样不复制数据库密钥，也不跨线程使用同一个连接。
class BackupJob : public QObject
{
    Q_OBJECT

public:
    enum class Mode { None, Backup, Restore };

    explicit BackupJob(QObject *parent = nullptr);
    ~BackupJob() override;

    void setDatabase(UserDatabase *database);

    bool startBackup(const QString &path, const QString &password);
    bool startRestore(const QString &path, const QString &password, const QString &userId);
    void cancel();

    bool busy() const { return mode_ != Mode::None; }
    Mode mode() const { return mode_; }
    int progress() const { return progress_; }
    QString stage() const { return stage_; }
    int version() const { return version_; }
    int historyCount() const { return historyCount_; }
    int recordCount() const { return recordCount_; }

    static constexpr int kCancelled = -1;

signals:
    void progressChanged(int percent, const QString &stage);
    void finished(int result, int version, int historyCount, int recordCount, bool restore);

private:
    struct PayloadResult {
        Backup::Result result = Backup::Result::StorageUnavailable;
        int version = 0;
        Backup::Snapshot snapshot;
    };

    void step();
    void finish(Backup::Result result);
    void finishResult(int resultCode);
    void finishCancelled();
    void releaseDatabase();
    void failAndFinish(Backup::Result result);
    void startWorkerSeal();
    void startWorkerOpen();
    void applyRestoreChunk();

    UserDatabase *database_ = nullptr;
    UserDatabase *pendingDatabase_ = nullptr;
    Mode mode_ = Mode::None;
    QString path_;
    QString tempPath_;
    QString password_;
    QString userId_;
    QString stage_;
    int progress_ = 0;
    int version_ = 0;
    int historyCount_ = 0;
    int recordCount_ = 0;

    QJsonObject body_;
    QJsonArray historyRows_;
    QJsonArray recordRows_;
    Backup::Snapshot snapshot_;
    int historyOffset_ = 0;
    int recordOffset_ = 0;
    int appliedHistory_ = 0;
    int appliedRecords_ = 0;
    int totalItems_ = 0;

    bool snapshotOpen_ = false;
    bool databaseBlocked_ = false;

    std::atomic_bool cancelled_{false};
    QFutureWatcher<Backup::Result> *sealWatcher_ = nullptr;
    QFutureWatcher<PayloadResult> *openWatcher_ = nullptr;
};

}  // namespace security
