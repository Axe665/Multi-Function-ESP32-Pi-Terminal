#include "files/FileDaemonServer.h"

#include "files/FileProtocol.h"

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPointer>
#include <QSaveFile>
#include <QStandardPaths>

#include <sys/socket.h>
#include <unistd.h>

namespace {

QString canonicalFor(const QString &path)
{
    if (path.isEmpty() || !QDir::isAbsolutePath(path)) return {};
    const QFileInfo info(path);
    if (info.exists()) return info.canonicalFilePath();
    const QFileInfo parent(info.absolutePath());
    if (!parent.exists() || parent.canonicalFilePath().isEmpty()) return {};
    return parent.canonicalFilePath() + QLatin1Char('/') + info.fileName();
}

bool within(const QString &path, const QString &root)
{
    if (path.isEmpty() || root.isEmpty()) return false;
    return path == root || path.startsWith(root + QLatin1Char('/'));
}

// 方案 §8.4：会话 token 与 capability 签名属于安全值，必须常量时间比较。
// 原来用 QString/QByteArray 的 operator!=，字符串比较按首字节差异提前返回，
// 同机进程可以靠响应时间逐字节试出 token / 签名前缀。
bool constantTimeEquals(const QByteArray &left, const QByteArray &right)
{
    if (left.size() != right.size()) return false;
    unsigned char diff = 0;
    for (int i = 0; i < left.size(); ++i) {
        diff = static_cast<unsigned char>(
            diff | static_cast<unsigned char>(left.at(i) ^ right.at(i)));
    }
    return diff == 0;
}

// 路径的目录段里是否出现过 dir（按段匹配，避免 "foo/.config/ModularTerminal-backup"
// 之外的子串误判，也避免 "x/orange-pi-terminal" 被 ".config/orange-pi-terminal" 漏掉）。
bool hasDirSegment(const QStringList &parts, const QString &dir)
{
    const QStringList dirParts = dir.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (dirParts.isEmpty() || parts.size() < dirParts.size()) return false;
    for (int i = 0; i + dirParts.size() <= parts.size(); ++i) {
        bool match = true;
        for (int j = 0; j < dirParts.size(); ++j) {
            if (parts[i + j] != dirParts[j]) { match = false; break; }
        }
        if (match) return true;
    }
    return false;
}

bool sensitivePath(const QString &path, const QString &appRoot)
{
    if (within(path, appRoot)) return false;
    const QStringList parts = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (parts.contains(QStringLiteral(".ssh")) || parts.contains(QStringLiteral(".gnupg"))
        || parts.contains(QStringLiteral(".pki")) || parts.contains(QStringLiteral(".password-store")))
        return true;

    // 本应用自己的配置 / 数据 / 状态目录全部拒绝。这些目录里有：
    //   .config/ModularTerminal      users.json（verifier + wrapped DB key）、
    //                                host_identity.pem、uid_index.key、auth_locks.json
    //   .local/state/orange-pi-terminal  device-salt、device-key（假名与 analytics 密钥之源）
    //   .local/share/...             模块数据与缓存
    // 原先只按 ".config/orange-pi-terminal" 等字符串匹配，而宿主真实的
    // AppConfigLocation 是 ".config/ModularTerminal"（main.cpp 里 organizationName+
    // applicationName），一条都没命中 —— 模块可直接读走 users.json。
    static const QStringList kSensitiveDirs{
        QStringLiteral(".config/ModularTerminal"),
        QStringLiteral(".config/orange-pi-terminal"),
        QStringLiteral(".local/share/ModularTerminal"),
        QStringLiteral(".local/share/orange-pi-terminal"),
        QStringLiteral(".local/state/ModularTerminal"),
        QStringLiteral(".local/state/orange-pi-terminal"),
        QStringLiteral(".local/share/keyrings"),
    };
    for (const QString &dir : kSensitiveDirs) {
        if (hasDirSegment(parts, dir)) return true;
    }

    const QString name = parts.isEmpty() ? QString() : parts.last();
    return name == QLatin1String(".netrc") || name == QLatin1String(".git-credentials");
}

QJsonObject fileInfoJson(const QFileInfo &info)
{
    return {{QStringLiteral("name"), info.fileName()},
            {QStringLiteral("path"), info.absoluteFilePath()},
            {QStringLiteral("isDir"), info.isDir()},
            {QStringLiteral("size"), static_cast<double>(info.size())},
            {QStringLiteral("modified"), static_cast<double>(info.lastModified().toMSecsSinceEpoch())}};
}

// 目录列表单次返回上限：与 exportL0 的 5000 上限 + truncated 标记同风格
// （方案 §8.3/§4.4）。broker 是同步调用，无上限的大目录会把宿主主线程卡在
// 编码/解析上，条目多到一定程度还会超过 24 MiB 帧上限。单条约 200 字节，
// 4096 条约 800 KiB，留足余量。
constexpr int kMaxListEntries = 4096;

// 文档 §4.4 要求按 1 MiB 分块，历史默认块 256 KiB 与之不符。宿主 FileApi::request
// 原样透传 args，调用方仍可显式传 length，因此对齐到 1 MiB 只影响未指定 length
// 的调用（响应帧 base64 后约 1.4 MiB，远低于 kMaxFrameBytes；宿主默认 5 s 同步
// 超时足够本地读取），不会破坏既有宿主侧读取逻辑。
constexpr qint64 kDefaultChunkBytes = FileProtocol::kMaxChunkBytes;

}  // namespace

FileDaemonServer::FileDaemonServer(QString socketPath, QString token, QObject *parent)
    : QObject(parent), socketPath_(std::move(socketPath)), token_(std::move(token)),
      home_(QFileInfo(QDir::homePath()).canonicalFilePath())
{
}

bool FileDaemonServer::start()
{
    if (token_.isEmpty()) {
        error_ = QStringLiteral("empty token");
        return false;
    }
    QFile::remove(socketPath_);
    server_ = new QLocalServer(this);
    server_->setSocketOptions(QLocalServer::UserAccessOption);
    if (!server_->listen(socketPath_)) {
        error_ = server_->errorString();
        return false;
    }
    connect(server_, &QLocalServer::newConnection, this, &FileDaemonServer::onNewConnection);
    return true;
}

void FileDaemonServer::onNewConnection()
{
    while (server_->hasPendingConnections()) {
        auto *socket = server_->nextPendingConnection();
        ucred credentials{};
        socklen_t size = sizeof(credentials);
        // 文档 §4.4：敏感操作必须 fail-closed。getsockopt(SO_PEERCRED) 失败意味着
        // 无法确认对端 uid（例如对端在本进程 socket 关闭后残留、或内核拒绝提供
        // 凭据），此时不能按“同用户”放行，必须拒绝并记录日志；只有成功取到
        // 凭据且与当前 uid 不同时才拒绝。两条拒绝路径都走 deleteLater()，
        // 不能在 QLocalServer::newConnection 回调栈里同步 delete。
        if (getsockopt(socket->socketDescriptor(), SOL_SOCKET, SO_PEERCRED,
                       &credentials, &size)
            != 0) {
            qWarning("file-daemon: SO_PEERCRED failed, rejecting connection");
            socket->disconnectFromServer();
            socket->deleteLater();
            continue;
        }
        if (credentials.uid != getuid()) {
            socket->disconnectFromServer();
            socket->deleteLater();
            continue;
        }
        connect(socket, &QLocalSocket::readyRead, this,
                [this, socket] { onReadyRead(socket); });
        connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
    }
}

void FileDaemonServer::onReadyRead(QLocalSocket *socket)
{
    QByteArray buffer = socket->property("buffer").toByteArray();
    buffer += socket->readAll();
    while (buffer.size() >= 4) {
        const quint32 declared = quint32(quint8(buffer[0]))
            | (quint32(quint8(buffer[1])) << 8)
            | (quint32(quint8(buffer[2])) << 16)
            | (quint32(quint8(buffer[3])) << 24);
        if (declared > quint32(FileProtocol::kMaxFrameBytes)) {
            // 文档 §4.4：单帧上限 24 MiB，超限帧不是合法请求，直接断开该连接。
            // 不能在 readyRead 回调里 delete socket：disconnectFromServer() 已经
            // 同步 emit 了 disconnected，而信号发射栈仍持有这个 QLocalSocket，
            // 回调返回后 Qt 会继续访问已释放对象（UAF；只要发 4 字节帧头
            // 0x02000000 就能走到这里，可被用来长期打挂文件服务）。
            // 与上方拒绝连接路径一致改用 deleteLater()，删除请求已排队后立即
            // return，不再访问 socket（因此函数末尾的 setProperty 不会执行）。
            socket->disconnectFromServer();
            socket->deleteLater();
            return;
        }
        if (quint32(buffer.size()) < declared + 4) break;
        const QByteArray frame = buffer.left(int(declared) + 4);
        buffer.remove(0, int(declared) + 4);
        dispatch(socket, frame);
    }
    socket->setProperty("buffer", buffer);
}

void FileDaemonServer::dispatch(QLocalSocket *socket, const QByteArray &frame)
{
    const QJsonObject request = FileProtocol::decode(frame);
    const quint64 id = static_cast<quint64>(request.value(QStringLiteral("request_id")).toDouble());
    QJsonObject response;
    if (request.isEmpty()) {
        response = FileProtocol::response(id, false, {}, QStringLiteral("bad frame"));
    } else if (!constantTimeEquals(request.value(QStringLiteral("token")).toString().toUtf8(),
                                   token_.toUtf8())) {
        response = FileProtocol::response(id, false, {}, QStringLiteral("auth failed"));
    } else {
        response = FileProtocol::response(id, true, handle(request));
        if (!response.value(QStringLiteral("ok")).toBool(true))
            response = FileProtocol::response(id, false, response,
                                              response.value(QStringLiteral("error")).toString());
    }
    socket->write(FileProtocol::encode(response));
}

QJsonObject FileDaemonServer::handle(const QJsonObject &request)
{
    const QString op = request.value(QStringLiteral("op")).toString();
    if (op == QLatin1String("ping")) return {};
    const QString path = canonicalFor(request.value(QStringLiteral("path")).toString());
    auto error = [](const QString &text) { return QJsonObject{{QStringLiteral("ok"), false},
                                                              {QStringLiteral("error"), text}}; };

    // 能力令牌由宿主用 daemon 会话 token 做 HMAC；模块无法伪造 appRoot/
    // writeRoot/readRoot。root 只从签名后的 capability 读取。
    const QJsonObject capability = request.value(QStringLiteral("capability")).toObject();
    const QString signature = request.value(QStringLiteral("capability_sig")).toString();
    if (op != QLatin1String("ping")) {
        if (capability.isEmpty()) return error(QStringLiteral("capability required"));
        if (!constantTimeEquals(signature.toLatin1(),
                                FileProtocol::signCapability(token_, capability)))
            return error(QStringLiteral("capability signature invalid"));
        if (capability.value(QStringLiteral("expires")).toInteger()
            <= QDateTime::currentSecsSinceEpoch())
            return error(QStringLiteral("capability expired"));
        if (capability.value(QStringLiteral("appId")).toString().isEmpty())
            return error(QStringLiteral("capability appId missing"));
    }

    const QString appRoot = canonicalFor(
        capability.value(QStringLiteral("appRoot")).toString());
    const QString selectedRoot = canonicalFor(
        capability.value(QStringLiteral("readRoot")).toString());
    const QString writeRoot = canonicalFor(
        capability.value(QStringLiteral("writeRoot")).toString());

    if (path.isEmpty()) return error(QStringLiteral("invalid path"));
    const bool inHome = within(path, home_);
    const bool inSelected = !selectedRoot.isEmpty() && within(path, selectedRoot);
    if (!inHome && !inSelected) return error(QStringLiteral("path outside allowed roots"));
    if (inHome && sensitivePath(path, appRoot))
        return error(QStringLiteral("sensitive path denied"));
    const bool write = op == QLatin1String("write") || op == QLatin1String("mkdir")
        || op == QLatin1String("rename") || op == QLatin1String("remove");
    if (write && (writeRoot.isEmpty() || !within(path, writeRoot))) {
        return error(QStringLiteral("write root denied"));
    }

    if (op == QLatin1String("stat")) {
        const QFileInfo info(path);
        if (!info.exists()) return error(QStringLiteral("not found"));
        return fileInfoJson(info);
    }
    if (op == QLatin1String("list")) {
        QDir dir(path);
        if (!dir.exists()) return error(QStringLiteral("not found"));
        // 缺陷 3：原实现把整个目录塞进一个响应，既可能撑爆 24 MiB 帧上限，
        // 也会让同步的 broker 长时间阻塞宿主主线程。这里用 QDirIterator 惰性
        // 遍历（不预先全量 stat），取满 4096 条即停，并在响应里明确声明
        // truncated —— 与 exportL0 的「上限 + truncated」风格保持一致，
        // 调用方不会把不完整列表误当全量。
        QJsonArray entries;
        bool truncated = false;
        QDirIterator it(path, QDir::AllEntries | QDir::NoDotAndDotDot);
        while (it.hasNext()) {
            it.next();
            if (entries.size() >= kMaxListEntries) {
                truncated = true;
                break;
            }
            entries.append(fileInfoJson(it.fileInfo()));
        }
        return {{QStringLiteral("entries"), entries},
                {QStringLiteral("truncated"), truncated}};
    }
    if (op == QLatin1String("read")) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) return error(file.errorString());
        const qint64 offset = qMax<qint64>(0, request.value(QStringLiteral("offset")).toInteger());
        // 文档 §4.4：读写单块上限 1 MiB。原实现用 qBound 把超限 length 静默
        // 截成 1 MiB 并返回 ok=true，调用方无从得知只拿到部分数据；write 侧对
        // 超限是明确报错的，这里对齐 write 的语义，显式返回 TOO_LARGE。
        // 未传 length 时使用 kDefaultChunkBytes（1 MiB，与文档分块一致）。
        const qint64 requested = request.value(QStringLiteral("length"))
                                     .toInteger(kDefaultChunkBytes);
        if (requested > qint64(FileProtocol::kMaxChunkBytes))
            return error(QStringLiteral("TOO_LARGE"));
        const qint64 length = qBound<qint64>(qint64(1), requested,
                                             qint64(FileProtocol::kMaxChunkBytes));
        if (!file.seek(offset)) return error(QStringLiteral("seek failed"));
        const QByteArray data = file.read(length);
        return {{QStringLiteral("dataBase64"), QString::fromLatin1(data.toBase64())},
                {QStringLiteral("eof"), file.atEnd()}};
    }
    if (op == QLatin1String("write")) {
        const QByteArray data = QByteArray::fromBase64(
            request.value(QStringLiteral("dataBase64")).toString().toLatin1());
        if (data.size() > FileProtocol::kMaxChunkBytes) return error(QStringLiteral("chunk too large"));
        QFile file(path);
        QIODevice::OpenMode mode = QIODevice::ReadWrite;
        if (request.value(QStringLiteral("truncate")).toBool()) mode |= QIODevice::Truncate;
        if (!file.open(mode)) return error(file.errorString());
        qint64 offset = request.value(QStringLiteral("offset")).toInteger(-1);
        if (offset < 0) offset = file.size();
        if (!file.seek(offset)) return error(QStringLiteral("seek failed"));
        if (file.write(data) != data.size()) return error(file.errorString());
        file.flush();
        return {{QStringLiteral("written"), data.size()}};
    }
    if (op == QLatin1String("mkdir")) {
        if (!QDir().mkpath(path)) return error(QStringLiteral("mkdir failed"));
        return {};
    }
    if (op == QLatin1String("rename")) {
        const QString target = canonicalFor(request.value(QStringLiteral("target")).toString());
        if (target.isEmpty() || !within(target, writeRoot))
            return error(QStringLiteral("rename target denied"));
        if (!QFile::rename(path, target)) return error(QStringLiteral("rename failed"));
        return {};
    }
    if (op == QLatin1String("remove")) {
        if (path == writeRoot || path == home_) return error(QStringLiteral("refuse root removal"));
        const bool recursive = request.value(QStringLiteral("recursive")).toBool();
        QFileInfo info(path);
        bool ok = false;
        if (info.isDir()) ok = recursive ? QDir(path).removeRecursively() : QDir().rmdir(path);
        else ok = QFile::remove(path);
        if (!ok) return error(QStringLiteral("remove failed"));
        return {};
    }
    if (op == QLatin1String("ping")) return {};
    return error(QStringLiteral("unknown op"));
}
