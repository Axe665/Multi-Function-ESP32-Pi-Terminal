#include "core/FileApiBroker.h"

#include "files/FileProtocol.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <QUuid>

namespace {
QString runtimeDir()
{
    QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (runtime.isEmpty()) runtime = QDir::tempPath();
    return runtime;
}
}  // namespace

FileApiBroker::FileApiBroker(QObject *parent) : QObject(parent)
{
    socketPath_ = qEnvironmentVariable("ORANGE_PI_FILE_SOCKET");
    if (socketPath_.isEmpty())
        socketPath_ = runtimeDir() + QStringLiteral("/orange-pi-file.sock");
    // 异步写的超时清扫：daemon 卡死/不回时不能让请求永远挂在 in-flight 里。
    asyncSweepTimer_ = new QTimer(this);
    asyncSweepTimer_->setInterval(1000);
    connect(asyncSweepTimer_, &QTimer::timeout, this, &FileApiBroker::sweepAsyncWrites);
    asyncSweepTimer_->start();
}

FileApiBroker::~FileApiBroker()
{
    if (socket_) socket_->abort();
    if (asyncSocket_) asyncSocket_->abort();
    if (daemonProcess_ && daemonProcess_->state() != QProcess::NotRunning) {
        daemonProcess_->terminate();
        daemonProcess_->waitForFinished(1000);
    }
}

QString FileApiBroker::tokenPath() const
{
    const QString override = qEnvironmentVariable("ORANGE_PI_FILE_TOKEN");
    if (!override.isEmpty()) return override;
    return runtimeDir() + QStringLiteral("/orange-pi-file.token");
}

QString FileApiBroker::defaultSocketPath() const
{
    return socketPath_;
}

void FileApiBroker::ensureToken()
{
    const QString path = tokenPath();
    QFile file(path);
    if (file.exists() && file.open(QIODevice::ReadOnly)) {
        token_ = QString::fromUtf8(file.readAll()).trimmed();
        if (!token_.isEmpty()) return;
    }
    QByteArray bytes(32, Qt::Uninitialized);
    for (int i = 0; i < bytes.size(); ++i)
        bytes[i] = char(QRandomGenerator::system()->bounded(256));
    token_ = QString::fromLatin1(bytes.toHex());
    QFile out(path);
    if (out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        out.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
        out.write(token_.toUtf8());
    }
}

bool FileApiBroker::connectSocket(int timeoutMs)
{
    if (!socket_) socket_ = new QLocalSocket(this);
    if (socket_->state() == QLocalSocket::ConnectedState) return true;
    if (socket_->state() != QLocalSocket::UnconnectedState) socket_->abort();
    socket_->connectToServer(socketPath_);
    if (socket_->waitForConnected(timeoutMs)) return true;
    socket_->abort();
    return false;
}

bool FileApiBroker::ensureStarted()
{
    if (ready()) return true;
    ensureToken();
    if (connectSocket(200)) return true;

    // 生产：systemd user service；测试/开发可指到构建目录的 daemon。
    QProcess service;
    service.start(QStringLiteral("systemctl"),
                  {QStringLiteral("--user"), QStringLiteral("start"),
                   QStringLiteral("orange-pi-file-daemon.service")});
    service.waitForFinished(800);
    for (int i = 0; i < 8 && !ready(); ++i) {
        QThread::msleep(50);
        connectSocket(100);
    }
    if (ready()) return true;

    QString binary = qEnvironmentVariable("ORANGE_PI_FILE_DAEMON");
    if (binary.isEmpty())
        binary = QCoreApplication::applicationDirPath() + QStringLiteral("/orange-pi-file-daemon");
    if (QFileInfo::exists(binary)) {
        daemonProcess_ = new QProcess(this);
        daemonProcess_->setProgram(binary);
        daemonProcess_->setArguments({QStringLiteral("--socket"), socketPath_,
                                      QStringLiteral("--token-file"), tokenPath()});
        daemonProcess_->setProcessChannelMode(QProcess::MergedChannels);
        daemonProcess_->start();
        for (int i = 0; i < 40 && !ready(); ++i) {
            QThread::msleep(50);
            connectSocket(100);
        }
    }
    if (ready()) return true;
    lastError_ = QStringLiteral("file daemon unavailable: %1").arg(socketPath_);
    return false;
}

QJsonObject FileApiBroker::sendAndWait(const QJsonObject &request, int timeoutMs)
{
    if (!socket_ || socket_->state() != QLocalSocket::ConnectedState) {
        lastError_ = QStringLiteral("file daemon not connected");
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    }
    socket_->write(FileProtocol::encode(request));
    if (!socket_->waitForBytesWritten(timeoutMs)) {
        lastError_ = QStringLiteral("file daemon write timeout");
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    }
    QByteArray buffer;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (socket_->bytesAvailable() == 0 && !socket_->waitForReadyRead(100))
            continue;
        buffer += socket_->readAll();
        while (buffer.size() >= 4) {
            const quint32 declared = quint32(quint8(buffer[0]))
                | (quint32(quint8(buffer[1])) << 8)
                | (quint32(quint8(buffer[2])) << 16)
                | (quint32(quint8(buffer[3])) << 24);
            if (declared > quint32(FileProtocol::kMaxFrameBytes)) {
                lastError_ = QStringLiteral("file daemon frame too large");
                return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
            }
            if (quint32(buffer.size()) < declared + 4) break;
            const QByteArray frame = buffer.left(int(declared) + 4);
            buffer.remove(0, int(declared) + 4);
            const QJsonObject response = FileProtocol::decode(frame);
            if (response.value(QStringLiteral("request_id")).toDouble()
                != request.value(QStringLiteral("request_id")).toDouble())
                continue;
            return response;
        }
    }
    lastError_ = QStringLiteral("file daemon timeout");
    return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
}

QJsonObject FileApiBroker::buildRequestBody(const QString &op, QJsonObject params,
                                            quint64 requestId)
{
    ensureToken();
    const QString appId = params.take(QStringLiteral("appId")).toString();
    const QString writeToken = params.take(QStringLiteral("writeToken")).toString();
    const bool writeOp = op == QLatin1String("write") || op == QLatin1String("mkdir")
        || op == QLatin1String("rename") || op == QLatin1String("remove");
    // readRoot 不能由模块自己指定：原实现把 params 里的 selectedRoot 直接签进
    // capability，模块传 {selectedRoot: "/etc"} 就能拿到任意目录的读根
    // （§4.4 的三类白名单应由宿主决定，不能由被授权方自填）。
    // 现在只认两种来源：宿主显式授权（writeGrant）或模块自己的 appRoot。
    params.remove(QStringLiteral("selectedRoot"));
    QString selectedRoot;
    QString writeRoot = params.take(QStringLiteral("writeRoot")).toString();
    qint64 expiresAt = QDateTime::currentSecsSinceEpoch() + 3600;
    if (!writeToken.isEmpty()) {
        const auto grant = writeGrants_.constFind(writeToken);
        if (grant == writeGrants_.constEnd() || grant->appId != appId
            || grant->expiresAt <= QDateTime::currentSecsSinceEpoch()) {
            lastError_ = QStringLiteral("invalid or expired write grant");
            return {};
        }
        // 用户确认过的目录既是 readRoot 也是 writeRoot。
        selectedRoot = grant->root;
        if (writeOp) writeRoot = grant->root;
        expiresAt = grant->expiresAt;
    }

    QJsonObject capability{
        {QStringLiteral("appId"), appId.isEmpty() ? QStringLiteral("internal") : appId},
        {QStringLiteral("appRoot"), params.value(QStringLiteral("appRoot")).toString()},
        {QStringLiteral("readRoot"), selectedRoot},
        {QStringLiteral("writeRoot"), writeRoot},
        {QStringLiteral("expires"), expiresAt}};
    QJsonObject body = params;
    body.remove(QStringLiteral("appRoot"));
    body.insert(QStringLiteral("op"), op);
    body.insert(QStringLiteral("token"), token_);
    body.insert(QStringLiteral("capability"), capability);
    body.insert(QStringLiteral("capability_sig"),
                QString::fromLatin1(FileProtocol::signCapability(token_, capability)));
    body.insert(QStringLiteral("request_id"), static_cast<double>(requestId));
    QJsonObject request = FileProtocol::request(requestId, op);
    for (auto it = body.begin(); it != body.end(); ++it) request.insert(it.key(), it.value());
    return request;
}

QJsonObject FileApiBroker::requestSync(const QString &op, const QJsonObject &input,
                                       int timeoutMs)
{
    const QJsonObject request = buildRequestBody(op, input, nextRequestId_++);
    if (request.isEmpty())
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    if (!ensureStarted())
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    return sendAndWait(request, timeoutMs);
}

QString FileApiBroker::writeAsync(const QString &appId, const QString &writeToken,
                                  const QString &path, const QString &appRoot,
                                  const QByteArray &data, bool truncate, int timeoutMs)
{
    if (data.size() > FileProtocol::kMaxChunkBytes) {
        // daemon 单帧写上限 1 MiB；超了在本地给明确原因，别把几 MB 的帧发过去再等拒绝。
        lastError_ = QStringLiteral("chunk too large");
        return {};
    }
    const quint64 id = nextRequestId_++;
    QJsonObject params{{QStringLiteral("appId"), appId},
                       {QStringLiteral("path"), path},
                       {QStringLiteral("appRoot"), appRoot},
                       {QStringLiteral("dataBase64"), QString::fromLatin1(data.toBase64())},
                       {QStringLiteral("truncate"), truncate}};
    if (!writeToken.isEmpty()) params.insert(QStringLiteral("writeToken"), writeToken);
    const QJsonObject request = buildRequestBody(QStringLiteral("write"), params, id);
    if (request.isEmpty()) return {};   // lastError_ 已设
    // daemon 通常常驻；已有连接（同步或异步）时不再探活，避免重复的 systemctl
    // 查询与 waitForConnected 把一次导出拖成几百毫秒。
    const bool alreadyReady = ready()
        || (asyncSocket_ && asyncSocket_->state() == QLocalSocket::ConnectedState);
    if (!alreadyReady && !ensureStarted()) return {};

    AsyncWrite write;
    write.id = id;
    write.externalId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    write.frame = FileProtocol::encode(request);
    write.deadlineMs = QDateTime::currentMSecsSinceEpoch()
        + (timeoutMs > 0 ? timeoutMs : 30000);
    asyncQueue_.append(write);
    // 独立连接：与在途的同步请求不共享读缓冲，避免一边的响应被另一边吞掉。
    ensureAsyncSocket();
    flushAsyncQueue();
    return write.externalId;
}

QLocalSocket *FileApiBroker::ensureAsyncSocket()
{
    if (!asyncSocket_) {
        asyncSocket_ = new QLocalSocket(this);
        connect(asyncSocket_, &QLocalSocket::readyRead, this, &FileApiBroker::onAsyncReadyRead);
        connect(asyncSocket_, &QLocalSocket::connected, this, &FileApiBroker::flushAsyncQueue);
        connect(asyncSocket_, &QLocalSocket::disconnected, this, [this] {
            // 连接断了：在途响应不会再来。立即失败，别让调用方等到超时。
            failPendingAsync(QStringLiteral("file daemon disconnected"));
        });
        connect(asyncSocket_, &QLocalSocket::errorOccurred, this,
                [this](QLocalSocket::LocalSocketError) {
            if (asyncQueue_.isEmpty()) return;
            const QString error = asyncSocket_ && !asyncSocket_->errorString().isEmpty()
                ? asyncSocket_->errorString() : QStringLiteral("file daemon unavailable");
            failPendingAsync(error);
        });
    }
    if (asyncSocket_->state() == QLocalSocket::UnconnectedState)
        asyncSocket_->connectToServer(socketPath_);
    return asyncSocket_;
}

void FileApiBroker::flushAsyncQueue()
{
    if (asyncQueue_.isEmpty()) return;
    if (!asyncSocket_ || asyncSocket_->state() != QLocalSocket::ConnectedState) return;
    const QVector<AsyncWrite> queue = asyncQueue_;
    asyncQueue_.clear();
    for (const AsyncWrite &write : queue) {
        asyncInFlight_.insert(write.id, write);
        asyncSocket_->write(write.frame);
    }
    asyncSocket_->flush();
}

void FileApiBroker::queueWriteFailure(const QString &externalId, const QString &error)
{
    QJsonObject result{{QStringLiteral("ok"), false}, {QStringLiteral("error"), error}};
    // queued 回发：调用方在 writeAsync() 返回后再 connect 也不会漏。
    QTimer::singleShot(0, this, [this, externalId, result] {
        emit writeFinished(externalId, result);
    });
}

void FileApiBroker::failPendingAsync(const QString &error)
{
    const QVector<AsyncWrite> queue = asyncQueue_;
    asyncQueue_.clear();
    for (const AsyncWrite &write : queue) queueWriteFailure(write.externalId, error);
    if (!asyncInFlight_.isEmpty()) {
        const auto inFlight = asyncInFlight_;
        asyncInFlight_.clear();
        for (const AsyncWrite &write : inFlight) queueWriteFailure(write.externalId, error);
    }
    asyncBuffer_.clear();
}

void FileApiBroker::onAsyncReadyRead()
{
    if (!asyncSocket_) return;
    asyncBuffer_ += asyncSocket_->readAll();
    while (asyncBuffer_.size() >= 4) {
        const quint32 declared = quint32(quint8(asyncBuffer_[0]))
            | (quint32(quint8(asyncBuffer_[1])) << 8)
            | (quint32(quint8(asyncBuffer_[2])) << 16)
            | (quint32(quint8(asyncBuffer_[3])) << 24);
        if (declared > quint32(FileProtocol::kMaxFrameBytes)) {
            asyncBuffer_.clear();
            failPendingAsync(QStringLiteral("file daemon frame too large"));
            return;
        }
        if (quint32(asyncBuffer_.size()) < declared + 4) break;
        const QByteArray frame = asyncBuffer_.left(int(declared) + 4);
        asyncBuffer_.remove(0, int(declared) + 4);
        QJsonObject result = FileProtocol::decode(frame);
        if (result.isEmpty()) continue;
        const quint64 id = static_cast<quint64>(
            result.value(QStringLiteral("request_id")).toDouble());
        const auto it = asyncInFlight_.constFind(id);
        if (it == asyncInFlight_.constEnd()) continue;   // 迟到响应：已超时摘掉
        const QString externalId = it->externalId;
        asyncInFlight_.remove(id);
        // 去掉协议字段，交给上层的只有业务结果（ok/written/error）。
        result.remove(QStringLiteral("schema"));
        result.remove(QStringLiteral("request_id"));
        QTimer::singleShot(0, this, [this, externalId, result] {
            emit writeFinished(externalId, result);
        });
    }
}

void FileApiBroker::sweepAsyncWrites()
{
    if (asyncInFlight_.isEmpty()) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QVector<quint64> expired;
    for (auto it = asyncInFlight_.cbegin(); it != asyncInFlight_.cend(); ++it) {
        if (it->deadlineMs > 0 && it->deadlineMs <= now) expired.append(it.key());
    }
    for (quint64 id : expired) {
        const auto it = asyncInFlight_.constFind(id);
        if (it == asyncInFlight_.constEnd()) continue;
        const QString externalId = it->externalId;
        asyncInFlight_.remove(id);
        queueWriteFailure(externalId, QStringLiteral("file daemon timeout"));
    }
}

QString FileApiBroker::grantKey(const QString &appId) const
{
    return QStringLiteral("files/grants/") + QString::fromLatin1(appId.toUtf8().toHex());
}

void FileApiBroker::persistGrant(const WriteGrant &grant)
{
    QSettings settings;
    settings.setValue(grantKey(grant.appId),
                      QJsonObject{{QStringLiteral("root"), grant.root},
                                  {QStringLiteral("expires"), grant.expiresAt}});
    settings.sync();
}

QString FileApiBroker::grantWrite(const QString &appId, const QString &path, int ttlSeconds)
{
    const QString root = QFileInfo(path).canonicalFilePath();
    if (appId.isEmpty() || root.isEmpty() || ttlSeconds <= 0) return {};
    QByteArray bytes(16, Qt::Uninitialized);
    for (int i = 0; i < bytes.size(); ++i)
        bytes[i] = char(QRandomGenerator::system()->bounded(256));
    const QString token = QString::fromLatin1(bytes.toHex());
    const WriteGrant grant{appId, root,
                           QDateTime::currentSecsSinceEpoch() + ttlSeconds};
    writeGrants_.insert(token, grant);
    persistGrant(grant);
    return token;
}

QString FileApiBroker::restoreWrite(const QString &appId)
{
    if (appId.isEmpty()) return {};
    QSettings settings;
    const QJsonObject stored = settings.value(grantKey(appId)).toJsonObject();
    const QString root = stored.value(QStringLiteral("root")).toString();
    const qint64 expiresAt = stored.value(QStringLiteral("expires")).toInteger();
    if (root.isEmpty() || expiresAt <= QDateTime::currentSecsSinceEpoch()) {
        settings.remove(grantKey(appId));
        return {};
    }
    if (!QFileInfo::exists(root)) {
        settings.remove(grantKey(appId));
        return {};
    }
    QByteArray bytes(16, Qt::Uninitialized);
    for (int i = 0; i < bytes.size(); ++i)
        bytes[i] = char(QRandomGenerator::system()->bounded(256));
    const QString token = QString::fromLatin1(bytes.toHex());
    writeGrants_.insert(token, WriteGrant{appId, root, expiresAt});
    return token;
}

void FileApiBroker::revokeWrites(const QString &appId, bool forget)
{
    for (auto it = writeGrants_.begin(); it != writeGrants_.end();) {
        if (it->appId == appId) it = writeGrants_.erase(it);
        else ++it;
    }
    if (!forget) return;
    QSettings settings;
    settings.remove(grantKey(appId));
}

qint64 FileApiBroker::grantExpiresAt(const QString &token) const
{
    const auto grant = writeGrants_.constFind(token);
    return grant == writeGrants_.constEnd() ? 0 : grant->expiresAt;
}

QString FileApiBroker::appDataRoot(const QString &packageId) const
{
    // 方案 §4.4：HyperVisor 导出报告走固定 app id，appRoot 固定为 /var/lib/.../exports，
    // 写授权只对该目录生效；系统目录不可写时回退用户数据目录（开发环境）。
    if (packageId == QLatin1String("mt-hypervisor")) {
        const QString exports = QStringLiteral("/var/lib/orange-pi-terminal/exports");
        if (QFileInfo(exports).isDir() && QFileInfo(exports).isWritable()) return exports;
        const QString fallback = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
            + QStringLiteral("/orange-pi-terminal/exports");
        QDir().mkpath(fallback);
        return fallback;
    }
    QString safe = packageId;
    for (int i = 0; i < safe.size(); ++i) {
        const QChar c = safe.at(i);
        if (!(c.isLetterOrNumber() || c == QLatin1Char('.') || c == QLatin1Char('-')
              || c == QLatin1Char('_')))
            safe[i] = QLatin1Char('_');
    }
    if (safe.isEmpty()) safe = QStringLiteral("unknown");
    const QString root = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
        + QStringLiteral("/orange-pi-terminal/apps/") + safe;
    QDir().mkpath(root);
    return root;
}
