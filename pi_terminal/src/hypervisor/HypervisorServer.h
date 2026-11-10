#pragma once

#include "hypervisor/HypervisorEngine.h"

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
        HypervisorEngine::Session session;
    };

    void acceptConnection();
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
