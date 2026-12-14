#include "hypervisor/HypervisorServer.h"

#include "hypervisor/HypervisorIpc.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QtEndian>

#include <unistd.h>
#ifdef Q_OS_LINUX
#include <grp.h>
#include <pwd.h>
#include <sys/socket.h>
#endif

namespace hypervisor {

namespace {
bool uidInGroup(uid_t uid, gid_t gid)
{
    struct passwd pw {};
    struct passwd *result = nullptr;
    char buffer[4096];
    if (::getpwuid_r(uid, &pw, buffer, sizeof(buffer), &result) != 0 || !result) return false;
    gid_t groups[64];
    int count = 64;
    if (::getgrouplist(result->pw_name, result->pw_gid, groups, &count) < 0) return false;
    for (int i = 0; i < count; ++i) {
        if (groups[i] == gid) return true;
    }
    return false;
}

bool peerIsCurrentUser(QLocalSocket *socket)
{
#ifdef Q_OS_LINUX
    struct ucred credential {};
    socklen_t length = sizeof(credential);
    const int fd = static_cast<int>(socket->socketDescriptor());
    if (fd < 0) return false;
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credential, &length) != 0) return false;
    if (credential.uid == 0 || credential.uid == ::getuid()) return true;
    // 方案 §4.1：socket 是 root:mt-hypervisor 0660，daemon 以 root 运行，
    // 宿主不在 root 下；按组成员放行，而不是一律 --no-peer-uid-check。
    const struct group *hvGroup = ::getgrnam("mt-hypervisor");
    if (!hvGroup) return false;
    return uidInGroup(credential.uid, hvGroup->gr_gid);
#else
    Q_UNUSED(socket);
    return true;
#endif
}
}  // namespace

HypervisorServer::HypervisorServer(HypervisorEngine *engine, QObject *parent)
    : QObject(parent), engine_(engine)
{
    // 主线程发出（queued 回调），server 在主线程，直接写 socket 安全。
    connect(engine_, &HypervisorEngine::adviceResultReady, this,
            &HypervisorServer::pushAdvice, Qt::QueuedConnection);
    connect(engine_, &HypervisorEngine::adviceBroadcast, this,
            &HypervisorServer::broadcastAdvice, Qt::QueuedConnection);

    server_ = new QLocalServer(this);
    server_->setSocketOptions(QLocalServer::UserAccessOption);
    connect(server_, &QLocalServer::newConnection, this, [this] { acceptConnection(); });
}

HypervisorServer::~HypervisorServer()
{
    for (auto it = clients_.begin(); it != clients_.end(); ++it) {
        it.key()->disconnectFromServer();
        it.key()->deleteLater();
    }
    clients_.clear();
    if (server_) {
        server_->close();
        if (path_.startsWith(QLatin1Char('/'))) QLocalServer::removeServer(path_);
    }
}

bool HypervisorServer::listenFd(int fd, QString *error)
{
    if (error) error->clear();
    if (!engine_ || fd < 3) {
        if (error) *error = QStringLiteral("invalid systemd socket");
        return false;
    }
    if (!server_->listen(fd)) {
        if (error) *error = server_->errorString();
        return false;
    }
    path_ = QStringLiteral("systemd-fd:%1").arg(fd);
    return true;
}

bool HypervisorServer::listen(const QString &path, QString *error)
{
    if (error) error->clear();
    if (!engine_) {
        if (error) *error = QStringLiteral("engine missing");
        return false;
    }
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        if (error) *error = QStringLiteral("cannot create socket directory");
        return false;
    }
    QLocalServer::removeServer(path);
    if (!server_->listen(path)) {
        if (error) *error = server_->errorString();
        return false;
    }
    // UserAccessOption 已把 socket 设为 0600；再显式设置一次，避免旧文件权限残留。
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    path_ = path;
    return true;
}

void HypervisorServer::acceptConnection()
{
    while (server_->hasPendingConnections()) {
        QLocalSocket *socket = server_->nextPendingConnection();
        if (!socket) continue;
        if (peerUidCheck_ && !peerIsCurrentUser(socket)) {
            socket->disconnectFromServer();
            socket->deleteLater();
            continue;
        }
        clients_.insert(socket, Client{});
        connect(socket, &QLocalSocket::readyRead, this, [this, socket] { readClient(socket); });
        // 队列连接：errorOccurred 常常在 send()/write() 内部同步发出。若在
        // readClient 栈内直接 drop，Client 节点会被 QHash::remove 释放，
        // 而 readClient 还持有它的引用，随后读写 client.buffer 就是 UAF
        //（aarch64 + glibc 上表现为 malloc(): corrupted double-linked list）。
        connect(socket, &QLocalSocket::disconnected, this, [this, socket] { drop(socket); },
                Qt::QueuedConnection);
        connect(socket, &QLocalSocket::errorOccurred, this, [this, socket](auto) { drop(socket); },
                Qt::QueuedConnection);
    }
}

void HypervisorServer::readClient(QLocalSocket *socket)
{
    auto it = clients_.find(socket);
    if (it == clients_.end()) return;
    Client &client = it.value();
    client.buffer += socket->readAll();
    // 一次 readAll 可能带回多帧（含分片），这里只按帧头逐片消费；
    // 单帧超限由循环内的 declared 检查负责断开。
    while (client.buffer.size() >= 4) {
        const quint32 declared = qFromLittleEndian<quint32>(client.buffer.constData());
        if (declared == 0 || declared > static_cast<quint32>(ipc::kMaxFrameBytes)) {
            drop(socket);
            return;
        }
        if (client.buffer.size() < static_cast<int>(declared) + 4) break;
        const QByteArray frame = client.buffer.left(static_cast<int>(declared) + 4);
        client.buffer.remove(0, static_cast<int>(declared) + 4);
        QString error;
        const QJsonObject decoded = ipc::decode(frame, &error);
        if (decoded.isEmpty()) {
            send(socket, ipc::failure(ipc::newId(), QStringLiteral("INVALID_ARGUMENT"),
                                      error.isEmpty() ? QStringLiteral("invalid frame") : error));
            continue;
        }
        bool complete = false;
        const QJsonObject request = client.assembler.feed(decoded, &complete, &error);
        if (!error.isEmpty()) {
            send(socket, ipc::failure(ipc::newId(), QStringLiteral("INVALID_ARGUMENT"), error));
            continue;
        }
        if (!complete) continue;
        const QJsonObject response = engine_->handle(request, &client.session,
                                                      engine_->currentTimeMs());
        send(socket, response);
        // send 可能同步触发 errorOccurred（已改为队列连接，但这里再兜一层）；
        // socket 已不在表里时立刻停止，避免访问已释放的 client 引用。
        if (!clients_.contains(socket))
            return;
    }
}

void HypervisorServer::pushAdvice(const QString &userKey, const QJsonObject &message)
{
    if (userKey.isEmpty()) return;
    for (auto it = clients_.begin(); it != clients_.end(); ++it) {
        if (!it.value().session.bound) continue;
        if (it.value().session.userKey != userKey) continue;
        send(it.key(), message);
    }
}

void HypervisorServer::broadcastAdvice(const QString &userKey, const QJsonObject &message)
{
    // 只发给绑定了同一 subject 的会话。没有匹配会话就不发——
    // 夜间建议含个人健康趋势，未登录页与其他用户都不该看到。
    if (userKey.isEmpty()) return;
    for (auto it = clients_.begin(); it != clients_.end(); ++it) {
        if (!it->session.bound || it->session.userKey != userKey) continue;
        send(it.key(), message);
    }
}

void HypervisorServer::send(QLocalSocket *socket, const QJsonObject &response)
{
    if (!socket || socket->state() != QLocalSocket::ConnectedState) return;
    QString error;
    const QVector<QByteArray> frames = ipc::encodeFragments(response, &error);
    if (frames.isEmpty()) return;
    for (const QByteArray &frame : frames) socket->write(frame);
    socket->flush();
}

void HypervisorServer::drop(QLocalSocket *socket)
{
    if (!socket) return;
    if (!clients_.contains(socket)) return;
    clients_.remove(socket);
    socket->disconnect(this);
    socket->deleteLater();
}

}  // namespace hypervisor
