#pragma once

#include "hypervisor/HypervisorEngine.h"
#include "hypervisor/HypervisorIpc.h"

#include <QHash>
#include <QObject>
#include <QString>

class QLocalServer;
class QLocalSocket;

namespace hypervisor {

class HypervisorServer : public QObject {
public:
    explicit HypervisorServer(HypervisorEngine *engine, QObject *parent = nullptr);
    ~HypervisorServer() override;

    bool listen(const QString &path, QString *error = nullptr);
    // systemd socket activation：fd 由 LISTEN_FDS 传入，权限由 socket unit 管。
    bool listenFd(int fd, QString *error = nullptr);
    void setPeerUidCheck(bool enabled) { peerUidCheck_ = enabled; }
    QString path() const { return path_; }
    int clientCount() const { return clients_.size(); }

private:
    struct Client {
        QByteArray buffer;
        // 方案 §4.1：单帧 >64 KiB 时按 frag 分片，收齐后再交给引擎。
        ipc::FragmentAssembler assembler;
        HypervisorEngine::Session session;
    };

    void acceptConnection();
    // 方案 §4.3：文案生成在 worker 线程完成后，daemon 用服务端主动帧回推给
    // 发起 advice.req 的会话（帧里带 result.request_id 供宿主匹配）。
    void pushAdvice(const QString &userKey, const QJsonObject &message);
    // 夜间/设备级建议：发给所有连接，不做会话绑定校验（登录页也要收到）。
    void broadcastAdvice(const QString &userKey, const QJsonObject &message);
    void readClient(QLocalSocket *socket);
    void send(QLocalSocket *socket, const QJsonObject &response);
    void drop(QLocalSocket *socket);

    HypervisorEngine *engine_ = nullptr;
    QLocalServer *server_ = nullptr;
    QString path_;
    QHash<QLocalSocket *, Client> clients_;
    bool peerUidCheck_ = true;
};

}  // namespace hypervisor
