#pragma once

#include "net/HttpResponseParser.h"

#include <QByteArray>
#include <QHash>
#include <QHostAddress>
#include <QObject>
#include <QSslSocket>
#include <QString>
#include <QTimer>

#include <functional>

// 历史遗留：设备直连时代的模块设备 HTTPS 客户端。当前终端生产不再加载，
// 只保留给旧测试与历史参考；标准模块不通过它拉数据。
//
// 单个 HTTPS 请求到「模块自有设备」（例如红外护栏的 8443）的客户端。
//
// 和 HotspotLanTransport 共用同一套信任模型，只是应用层换成 HTTP：
//   1. 用 VerifyNone 完成 TLS 握手（模块是自签证书，系统 CA 链验不过）；
//   2. **握手成功、业务数据发出之前**，比对对端证书的 SHA-256(DER) 与钉扎指纹，
//      不一致立刻断开——请求体一个字节都不出去；
//   3. 可选校验证书 CN 等于期望值（模块号），防止同网段内换了设备冒充；
//   4. 校验通过才发请求，读完整响应（Content-Length 或读到 EOF）。
//
// 每次请求一条连接（模块侧 Connection: close）。不做连接复用：一次配对可能
// 只发几十个请求，复用的收益抵不上状态机复杂度和半关闭竞态。
class HttpDeviceClient : public QObject {
    Q_OBJECT
public:
    struct Reply {
        bool ok = false;
        int status = 0;           // HTTP 状态码；0 表示没拿到响应
        QByteArray body;
        // 失败原因分类，便于上层区分「指纹不对」与「网络不通」：
        //   PIN_REQUIRED / PIN_MISMATCH / CN_MISMATCH / TLS / TIMEOUT / NETWORK / HTTP
        QString error;
    };
    using Handler = std::function<void(const Reply &)>;

    explicit HttpDeviceClient(QObject *parent = nullptr);
    ~HttpDeviceClient() override;

    // 发一个 POST。handler 一定被调用一次（成功、失败、超时都算），
    // 且在本对象活着的时候调用；对象析构时未完成的请求会被丢弃。
    void post(const QHostAddress &address, quint16 port, const QByteArray &pinSha256,
              const QString &path, const QByteArray &body,
              const QList<QPair<QByteArray, QByteArray>> &headers,
              int timeoutMs, Handler handler);

    // GET，参数同上（body 忽略）。设备可能用 GET 返回状态，保留对称入口。
    void get(const QHostAddress &address, quint16 port, const QByteArray &pinSha256,
             const QString &path, const QList<QPair<QByteArray, QByteArray>> &headers,
             int timeoutMs, Handler handler);

    // 期望的证书 CN；空表示不校验（老配对没有这个约束）。
    void setExpectedCommonName(const QString &commonName) { expectedCn_ = commonName; }

    bool busy() const { return job_ != nullptr; }

private:
    struct Job {
        QByteArray pin;
        QByteArray request;
        // HTTP 响应解析全部交给纯逻辑类（src/net/HttpResponseParser.h）：
        // 分片、Content-Length、chunked、EOF 收尾都在那里，socket 回调只负责喂。
        HttpResponseParser parser;
        Handler handler;
    };

    void start(const QHostAddress &address, quint16 port, const QByteArray &pin,
               const QByteArray &request, int timeoutMs, Handler handler);
    void onEncrypted();
    void onReadyRead();
    void onDisconnected();
    // 每次喂完分片后把解析结果翻译成 Reply 的判定（顺序与改造前的 onReadyRead 一致）。
    void handleParsedResponse();
    void onSocketError();
    void onTimeout();
    void finish(Reply reply);
    void abortJob();

    QSslSocket socket_;
    QTimer timeout_;
    Job *job_ = nullptr;
    QString expectedCn_;
};
