#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QLocalSocket>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QVector>

class QTimer;

// 宿主侧文件 API：唯一能连接 file daemon 的客户端。
// 模块不能直连 daemon（daemon socket 0600，worker 是 DynamicUser）。
class FileApiBroker : public QObject {
    Q_OBJECT
public:
    explicit FileApiBroker(QObject *parent = nullptr);
    ~FileApiBroker() override;

    // 同步请求（C 模块回调使用）。op: stat/list/read/write/mkdir/rename/remove/ping。
    // params 含 path/appRoot/writeRoot 等；调用方负责权限与 app 数据根。
    // 默认超时从 5000 降到 3000：这是**阻塞调用方线程**的硬上限，导出链路曾因
    // 5000 ms 与前面的 DB 查询叠加到 ≈8 s 界面无响应（§4.4 的导出已改走
    // writeAsync，这里只服务模块 API；再拖满 5 s 没有正当理由）。
    QJsonObject requestSync(const QString &op, const QJsonObject &params, int timeoutMs = 3000);

    // 方案 §4.4：异步写（宿主导出报告用）。返回请求 id；完成时发
    // writeFinished(requestId, result)，成功时 result.ok=true。
    // 返回空串 = 参数/授权校验当场失败（lastError() 给原因），此时不发信号。
    // 用独立连接，不与在途的同步请求抢 socket；失败/成功都是以 queued 方式回发，
    // 调用方在 writeAsync() 返回后再 connect 也不会漏。
    QString writeAsync(const QString &appId, const QString &writeToken, const QString &path,
                       const QString &appRoot, const QByteArray &data,
                       bool truncate = true, int timeoutMs = 30000);

    bool ready() const { return socket_ && socket_->state() == QLocalSocket::ConnectedState; }
    QString lastError() const { return lastError_; }

    // 每包独立可写目录；不存在时创建。
    QString appDataRoot(const QString &packageId) const;

    // 用户选择路径后签发会话级写能力 token；host 不暴露给模块 QML，
    // 模块只能经 FileApi 的 requestWriteAccess 触发用户选择。
    QString grantWrite(const QString &appId, const QString &path, int ttlSeconds = 86400);
    // 跨会话恢复未过期的用户选择；返回新的会话 token。
    QString restoreWrite(const QString &appId);
    void revokeWrites(const QString &appId, bool forget = true);
    qint64 grantExpiresAt(const QString &token) const;

signals:
    // 异步写完成：requestId 与 writeAsync() 的返回值一致；result 含 ok/error，
    // 成功时由调用方自己知道落盘路径（daemon 只回 written 字节数）。
    void writeFinished(const QString &requestId, const QJsonObject &result);

private:
    struct WriteGrant {
        QString appId;
        QString root;
        qint64 expiresAt = 0;
    };

    // 异步写的排队/在途条目。frame 已经编码好，连接就绪后直接 write。
    struct AsyncWrite {
        quint64 id = 0;
        QString externalId;
        QByteArray frame;
        qint64 deadlineMs = 0;
    };

    bool ensureStarted();
    bool connectSocket(int timeoutMs);
    QJsonObject sendAndWait(const QJsonObject &request, int timeoutMs);
    // 把 op/params 变成带 token/capability/签名的完整请求（同步与异步共用）。
    // 失败时返回空对象并设 lastError_。
    QJsonObject buildRequestBody(const QString &op, QJsonObject params, quint64 requestId);
    void ensureToken();
    void persistGrant(const WriteGrant &grant);
    QString grantKey(const QString &appId) const;
    QString defaultSocketPath() const;
    QString tokenPath() const;

    // ---- 异步写的独立连接与生命周期 ----
    QLocalSocket *ensureAsyncSocket();
    void flushAsyncQueue();
    void onAsyncReadyRead();
    void sweepAsyncWrites();
    void queueWriteFailure(const QString &externalId, const QString &error);
    void failPendingAsync(const QString &error);

    QLocalSocket *socket_ = nullptr;
    QProcess *daemonProcess_ = nullptr;
    QString socketPath_;
    QString token_;
    QString lastError_;
    quint64 nextRequestId_ = 1;
    QHash<QString, WriteGrant> writeGrants_;

    QLocalSocket *asyncSocket_ = nullptr;
    QByteArray asyncBuffer_;
    QVector<AsyncWrite> asyncQueue_;
    QHash<quint64, AsyncWrite> asyncInFlight_;
    QTimer *asyncSweepTimer_ = nullptr;
};
