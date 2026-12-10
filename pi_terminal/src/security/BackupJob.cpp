#include "security/BackupJob.h"

#include "security/UserDatabase.h"

#include <QDateTime>
#include <QDebug>
#include <QFile>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QTimer>
#include <QThread>
#include <QtConcurrent>

namespace security {

namespace {
constexpr int kPageSize = 256;
constexpr int kApplyChunk = 128;

// Qt 6.5 的 QFutureWatcher 只有无参 waitForFinished()，没有带超时的重载；
// 退出路径必须要有上限，否则加密写盘卡在 I/O 上会永久挂住。这里用短轮询实现。
bool waitFinishedBounded(QFutureWatcherBase *watcher, int ms)
{
    if (!watcher)
        return true;
    QElapsedTimer timer;
    timer.start();
    while (!watcher->isFinished() && timer.elapsed() < ms)
        QThread::msleep(10);
    return watcher->isFinished();
}
}

BackupJob::BackupJob(QObject *parent)
    : QObject(parent)
{
    sealWatcher_ = new QFutureWatcher<Backup::Result>(this);
    openWatcher_ = new QFutureWatcher<PayloadResult>(this);
    connect(sealWatcher_, &QFutureWatcher<Backup::Result>::finished, this, [this] {
        const Backup::Result result = sealWatcher_->result();
        if (cancelled_.load()) {
            QFile::remove(tempPath_);
            finishCancelled();
            return;
        }
        if (result != Backup::Result::Ok) {
            QFile::remove(tempPath_);
            finish(result);
            return;
        }
        // seal() 先写临时文件；这里最后一步才替换正式文件，取消不会覆盖旧备份。
        if (!QFile::rename(tempPath_, path_)) {
            QFile::remove(tempPath_);
            finish(Backup::Result::StorageUnavailable);
            return;
        }
        finish(result);
    });
    connect(openWatcher_, &QFutureWatcher<PayloadResult>::finished, this, [this] {
        const PayloadResult payload = openWatcher_->result();
        if (cancelled_.load()) { finishCancelled(); return; }
        if (payload.result != Backup::Result::Ok) { failAndFinish(payload.result); return; }

        version_ = payload.version;
        snapshot_ = payload.snapshot;
        if (snapshot_.userId != userId_) { failAndFinish(Backup::Result::WrongUser); return; }
        if (!database_ || !database_->isOpen()) {
            failAndFinish(Backup::Result::StorageUnavailable);
            return;
        }
        historyCount_ = snapshot_.history.size();
        recordCount_ = snapshot_.records.size();
        adviceCount_ = snapshot_.advice.size();
        boundCount_ = snapshot_.boundDevices.size();
        totalItems_ = historyCount_ + recordCount_ + adviceCount_ + boundCount_;
        if (!database_->beginRestoreTransaction()) {
            failAndFinish(Backup::Result::StorageUnavailable);
            return;
        }
        // v3 完整快照：history 和 records 都先清空；v2 只替换 records。
        if (snapshot_.version >= 3 && !database_->clearHistoryInTransaction()) {
            database_->rollbackRestoreTransaction();
            failAndFinish(Backup::Result::StorageUnavailable);
            return;
        }
        if (snapshot_.version >= 4
            && !database_->clearAdviceInTransaction()) {
            database_->rollbackRestoreTransaction();
            failAndFinish(Backup::Result::StorageUnavailable);
            return;
        }
        if (snapshot_.version >= 4
            && !database_->clearBoundDevicesInTransaction()) {
            database_->rollbackRestoreTransaction();
            failAndFinish(Backup::Result::StorageUnavailable);
            return;
        }
        if (snapshot_.version >= 2 && !database_->clearModuleRecordsInTransaction()) {
            database_->rollbackRestoreTransaction();
            failAndFinish(Backup::Result::StorageUnavailable);
            return;
        }
        stage_ = QStringLiteral("apply_history");
        progress_ = totalItems_ == 0 ? 100 : 0;
        emit progressChanged(progress_, stage_);
        QTimer::singleShot(0, this, &BackupJob::step);
    });
}

BackupJob::~BackupJob()
{
    cancel();
    // 析构里不能无限等：旧实现 waitForFinished() 没有上限，加密写盘卡在 I/O 上
    // 时退出路径会永久挂住（用户看到的是「退不出去」，只能强杀）。
    // 3 s 是任务本身的合理收尾时间；超时就放弃等待并留日志，让进程能退出。
    if (!waitFinishedBounded(sealWatcher_, 3000))
        qWarning("backup: seal task did not finish within 3s during shutdown");
    if (!waitFinishedBounded(openWatcher_, 3000))
        qWarning("backup: open/restore task did not finish within 3s during shutdown");
    // 不在析构里碰 database_：SecurityService 可能晚于 SessionManager 销毁，
    // 此时指针已经悬空。数据库关闭本身会回滚未提交事务。
}

void BackupJob::setDatabase(UserDatabase *database)
{
    if (busy()) {
        // 旧任务还在跑：先取消，等 finished 后再换指针，避免状态机中途
        // 用新库继续写旧快照。
        cancel();
        pendingDatabase_ = database;
        return;
    }
    database_ = database;
}

bool BackupJob::startBackup(const QString &path, const QString &password,
                            const QMap<QString, QString> &files)
{
    if (busy() || !database_ || !database_->isOpen() || path.isEmpty()
        || password.size() < Backup::kMinPassword) {
        return false;
    }

    mode_ = Mode::Backup;
    path_ = path;
    tempPath_ = path + QStringLiteral(".part");
    QFile::remove(tempPath_);
    password_ = password;
    userId_.clear();
    version_ = Backup::kFormatVersion;
    progress_ = 0;
    stage_ = QStringLiteral("export_history");
    historyRows_ = QJsonArray{};
    recordRows_ = QJsonArray{};
    adviceRows_ = QJsonArray{};
    boundRows_ = QJsonArray{};
    adviceCount_ = 0;
    boundCount_ = 0;
    extrasExported_ = false;
    filesForExport_ = files;
    historyOffset_ = 0;
    recordOffset_ = 0;
    cancelled_.store(false);
    database_->setExternalWritesBlocked(true);
    databaseBlocked_ = true;

    if (!database_->beginSnapshotRead()) {
        releaseDatabase();
        mode_ = Mode::None;
        return false;
    }
    snapshotOpen_ = true;
    historyCount_ = database_->historyBucketCount();
    recordCount_ = database_->moduleRecordCount();
    if (historyCount_ < 0 || recordCount_ < 0) {
        releaseDatabase();
        mode_ = Mode::None;
        return false;
    }
    body_ = QJsonObject{
        {QStringLiteral("schema"), Backup::schemaFor(Backup::kFormatVersion)},
        {QStringLiteral("user_id"), database_->openUserId()},
        {QStringLiteral("exported_at"), double(QDateTime::currentMSecsSinceEpoch())}};
    emit progressChanged(progress_, stage_);
    QTimer::singleShot(0, this, &BackupJob::step);
    return true;
}

bool BackupJob::startRestore(const QString &path, const QString &password,
                             const QString &userId)
{
    if (busy() || !database_ || !database_->isOpen() || path.isEmpty()
        || userId.isEmpty() || password.size() < Backup::kMinPassword) {
        return false;
    }

    mode_ = Mode::Restore;
    path_ = path;
    password_ = password;
    userId_ = userId;
    version_ = 0;
    progress_ = -1;
    stage_ = QStringLiteral("decrypt");
    historyCount_ = 0;
    recordCount_ = 0;
    totalItems_ = 0;
    appliedHistory_ = 0;
    appliedRecords_ = 0;
    snapshot_ = Backup::Snapshot{};
    cancelled_.store(false);
    database_->setExternalWritesBlocked(true);
    databaseBlocked_ = true;
    emit progressChanged(progress_, stage_);

    openWatcher_->setFuture(QtConcurrent::run([path, password] {
        PayloadResult payload;
        QJsonObject body;
        payload.result = Backup::open(path, password, &payload.version, &body);
        if (payload.result == Backup::Result::Ok)
            payload.result = Backup::parse(body, payload.version, &payload.snapshot);
        return payload;
    }));
    return true;
}

void BackupJob::cancel()
{
    if (!busy()) return;
    cancelled_.store(true);
    if (!sealWatcher_->isRunning() && !openWatcher_->isRunning())
        QTimer::singleShot(0, this, &BackupJob::step);
}

void BackupJob::step()
{
    if (!busy()) return;
    if (cancelled_.load()) {
        if (mode_ == Mode::Restore && database_ && database_->isOpen())
            database_->rollbackRestoreTransaction();
        finishCancelled();
        return;
    }
    if (!database_ || !database_->isOpen()) {
        failAndFinish(Backup::Result::StorageUnavailable);
        return;
    }

    if (mode_ == Mode::Restore) {
        applyRestoreChunk();
        return;
    }

    // Backup: 先按页导出 history，再按页导出 records，最后交给 worker 加密写盘。
    if (historyOffset_ < historyCount_) {
        const auto rows = database_->historyBuckets(historyOffset_, kPageSize);
        if (rows.isEmpty()) { failAndFinish(Backup::Result::StorageUnavailable); return; }
        for (const auto &row : rows) historyRows_.append(Backup::historyToJson(row));
        historyOffset_ += rows.size();
        progress_ = historyCount_ <= 0 ? 40
                                       : qMin(40, historyOffset_ * 40 / historyCount_);
        emit progressChanged(progress_, stage_);
        QTimer::singleShot(0, this, &BackupJob::step);
        return;
    }
    if (recordOffset_ < recordCount_) {
        stage_ = QStringLiteral("export_records");
        const auto rows = database_->moduleRecords(recordOffset_, kPageSize);
        if (rows.isEmpty()) { failAndFinish(Backup::Result::StorageUnavailable); return; }
        for (const auto &row : rows) recordRows_.append(Backup::recordToJson(row));
        recordOffset_ += rows.size();
        const int total = historyCount_ + recordCount_;
        const int done = historyCount_ + recordOffset_;
        progress_ = total <= 0 ? 80 : 40 + done * 40 / total;
        emit progressChanged(progress_, stage_);
        QTimer::singleShot(0, this, &BackupJob::step);
        return;
    }

    if (!extrasExported_) {
        stage_ = QStringLiteral("export_extras");
        adviceRows_ = QJsonArray{};
        for (const auto &row : database_->allAdvice())
            adviceRows_.append(Backup::adviceToJson(row));
        boundRows_ = QJsonArray{};
        for (const auto &device : database_->boundDevices())
            boundRows_.append(Backup::boundDeviceToJson(device));
        adviceCount_ = adviceRows_.size();
        boundCount_ = boundRows_.size();
        extrasExported_ = true;
        progress_ = 80;
        emit progressChanged(progress_, stage_);
        QTimer::singleShot(0, this, &BackupJob::step);
        return;
    }

    if (snapshotOpen_) {
        if (!database_->endSnapshotRead(true)) {
            snapshotOpen_ = false;
            failAndFinish(Backup::Result::StorageUnavailable);
            return;
        }
        snapshotOpen_ = false;
    }
    body_.insert(QStringLiteral("history"), historyRows_);
    body_.insert(QStringLiteral("records"), recordRows_);
    body_.insert(QStringLiteral("advice"), adviceRows_);
    body_.insert(QStringLiteral("bound_devices"), boundRows_);
    QJsonObject fileObject;
    for (auto it = filesForExport_.constBegin(); it != filesForExport_.constEnd(); ++it)
        fileObject.insert(it.key(), it.value());
    body_.insert(QStringLiteral("files"), fileObject);
    startWorkerSeal();
}

void BackupJob::startWorkerSeal()
{
    stage_ = QStringLiteral("seal");
    progress_ = -1;  // PBKDF2/加密不可分，UI 用不确定进度
    emit progressChanged(progress_, stage_);
    sealWatcher_->setFuture(QtConcurrent::run(
        [body = body_, path = tempPath_, password = password_] {
        return Backup::seal(body, path, password);
    }));
}

void BackupJob::applyRestoreChunk()
{
    if (cancelled_.load()) {
        database_->rollbackRestoreTransaction();
        finishCancelled();
        return;
    }

    if (appliedHistory_ < snapshot_.history.size()) {
        const int end = qMin(appliedHistory_ + kApplyChunk, snapshot_.history.size());
        for (; appliedHistory_ < end; ++appliedHistory_) {
            if (!database_->restoreHistoryBucket(snapshot_.history.at(appliedHistory_))) {
                database_->rollbackRestoreTransaction();
                failAndFinish(Backup::Result::StorageUnavailable);
                return;
            }
        }
        progress_ = totalItems_ <= 0 ? 100 : appliedHistory_ * 100 / totalItems_;
        emit progressChanged(progress_, stage_);
        QTimer::singleShot(0, this, &BackupJob::step);
        return;
    }

    if (snapshot_.version >= 2 && appliedRecords_ < snapshot_.records.size()) {
        stage_ = QStringLiteral("apply_records");
        const int end = qMin(appliedRecords_ + kApplyChunk, snapshot_.records.size());
        for (; appliedRecords_ < end; ++appliedRecords_) {
            if (!database_->restoreModuleRecord(snapshot_.records.at(appliedRecords_))) {
                database_->rollbackRestoreTransaction();
                failAndFinish(Backup::Result::StorageUnavailable);
                return;
            }
        }
        progress_ = totalItems_ <= 0
                        ? 100
                        : (appliedHistory_ + appliedRecords_) * 100 / totalItems_;
        emit progressChanged(progress_, stage_);
        QTimer::singleShot(0, this, &BackupJob::step);
        return;
    }

    if (snapshot_.version >= 4 && appliedAdvice_ < snapshot_.advice.size()) {
        stage_ = QStringLiteral("apply_advice");
        const int end = qMin(appliedAdvice_ + kApplyChunk, snapshot_.advice.size());
        for (; appliedAdvice_ < end; ++appliedAdvice_) {
            if (!database_->restoreAdvice(snapshot_.advice.at(appliedAdvice_))) {
                database_->rollbackRestoreTransaction();
                failAndFinish(Backup::Result::StorageUnavailable);
                return;
            }
        }
        progress_ = totalItems_ <= 0
                        ? 100
                        : (appliedHistory_ + appliedRecords_ + appliedAdvice_) * 100 / totalItems_;
        emit progressChanged(progress_, stage_);
        QTimer::singleShot(0, this, &BackupJob::step);
        return;
    }

    if (snapshot_.version >= 4 && appliedBoundDevices_ < snapshot_.boundDevices.size()) {
        stage_ = QStringLiteral("apply_bound_devices");
        const int end = qMin(appliedBoundDevices_ + kApplyChunk, snapshot_.boundDevices.size());
        for (; appliedBoundDevices_ < end; ++appliedBoundDevices_) {
            if (!database_->restoreBoundDevice(snapshot_.boundDevices.at(appliedBoundDevices_))) {
                database_->rollbackRestoreTransaction();
                failAndFinish(Backup::Result::StorageUnavailable);
                return;
            }
        }
        progress_ = totalItems_ <= 0
                        ? 100
                        : (appliedHistory_ + appliedRecords_ + appliedAdvice_
                           + appliedBoundDevices_) * 100 / totalItems_;
        emit progressChanged(progress_, stage_);
        QTimer::singleShot(0, this, &BackupJob::step);
        return;
    }

    stage_ = QStringLiteral("commit");
    if (!database_->commitRestoreTransaction()) {
        database_->rollbackRestoreTransaction();
        failAndFinish(Backup::Result::StorageUnavailable);
        return;
    }
    progress_ = 100;
    emit progressChanged(progress_, stage_);
    finish(Backup::Result::Ok);
}

void BackupJob::failAndFinish(Backup::Result result)
{
    finish(result);
}

void BackupJob::finishCancelled()
{
    finishResult(kCancelled);
}

void BackupJob::finish(Backup::Result result)
{
    finishResult(static_cast<int>(result));
}

void BackupJob::finishResult(int resultCode)
{
    const bool restore = mode_ == Mode::Restore;
    const int history = restore ? snapshot_.history.size() : historyRows_.size();
    const int records = restore ? snapshot_.records.size() : recordRows_.size();
    const int extras = restore ? (snapshot_.advice.size() + snapshot_.boundDevices.size())
                               : (adviceRows_.size() + boundRows_.size());
    releaseDatabase();
    mode_ = Mode::None;
    if (pendingDatabase_) {
        database_ = pendingDatabase_;
        pendingDatabase_ = nullptr;
    }
    progress_ = resultCode == static_cast<int>(Backup::Result::Ok) ? 100 : 0;
    stage_.clear();
    password_.clear();
    tempPath_.clear();
    body_ = QJsonObject{};
    historyRows_ = QJsonArray{};
    recordRows_ = QJsonArray{};
    adviceRows_ = QJsonArray{};
    boundRows_ = QJsonArray{};
    emit finished(resultCode, version_, history, records + extras, restore);
}

void BackupJob::releaseDatabase()
{
    if (snapshotOpen_ && database_ && database_->isOpen()) {
        database_->endSnapshotRead(false);
        snapshotOpen_ = false;
    }
    if (database_ && databaseBlocked_) {
        database_->setExternalWritesBlocked(false);
        databaseBlocked_ = false;
    }
}

}  // namespace security
