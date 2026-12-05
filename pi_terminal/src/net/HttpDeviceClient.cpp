#include "net/HttpDeviceClient.h"

#include "net/DevicePinPolicy.h"

#include <QSslCertificate>
#include <QSslError>

namespace {

// VerifyNone 下这几类错误是预期内的（自签证书没有可信链）；
// 其它错误（协议版本、算法、握手失败）必须失败关闭。
bool isSelfSignedFamily(const QSslError &error)
{
    switch (error.error()) {
    case QSslError::SelfSignedCertificate:
    case QSslError::SelfSignedCertificateInChain:
    case QSslError::UnableToGetLocalIssuerCertificate:
    case QSslError::UnableToVerifyFirstCertificate:
    case QSslError::HostNameMismatch:
        return true;
    default:
        return false;
    }
}

}  // namespace

HttpDeviceClient::HttpDeviceClient(QObject *parent) : QObject(parent)
{
    timeout_.setSingleShot(true);
    connect(&timeout_, &QTimer::timeout, this, &HttpDeviceClient::onTimeout);

    // VerifyNone：模块是自签证书，系统 CA 链必然验不过；信任由指纹钉扎承担。
    // 不用 VerifyPeer 的原因：每个设备的信任锚是一把独立指纹，与 CA 模型无关。
    socket_.setPeerVerifyMode(QSslSocket::VerifyNone);
    socket_.setProtocol(QSsl::TlsV1_2OrLater);

    connect(&socket_, &QSslSocket::encrypted, this, &HttpDeviceClient::onEncrypted);
    connect(&socket_, &QSslSocket::readyRead, this, &HttpDeviceClient::onReadyRead);
    connect(&socket_, &QSslSocket::errorOccurred, this, &HttpDeviceClient::onSocketError);
    connect(&socket_, &QSslSocket::disconnected, this, &HttpDeviceClient::onDisconnected);
    connect(&socket_, &QSslSocket::sslErrors, this, [this](const QList<QSslError> &errors) {
        for (const QSslError &error : errors) {
            if (isSelfSignedFamily(error)) continue;
            finish(Reply{false, 0, {}, QStringLiteral("TLS: ") + error.errorString()});
            return;
        }
    });
}

HttpDeviceClient::~HttpDeviceClient()
{
    abortJob();
}

void HttpDeviceClient::post(const QHostAddress &address, quint16 port, const QByteArray &pinSha256,
                            const QString &path, const QByteArray &body,
                            const QList<QPair<QByteArray, QByteArray>> &headers, int timeoutMs,
                            Handler handler)
{
    QByteArray request;
    request += "POST " + path.toUtf8() + " HTTP/1.1\r\n";
    request += "Host: " + address.toString().toUtf8() + ":" + QByteArray::number(port) + "\r\n";
    for (const auto &header : headers)
        request += header.first + ": " + header.second + "\r\n";
    request += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    request += "Connection: close\r\n\r\n";
    request += body;
    start(address, port, pinSha256, request, timeoutMs, std::move(handler));
}

void HttpDeviceClient::get(const QHostAddress &address, quint16 port, const QByteArray &pinSha256,
                           const QString &path,
                           const QList<QPair<QByteArray, QByteArray>> &headers, int timeoutMs,
                           Handler handler)
{
    QByteArray request;
    request += "GET " + path.toUtf8() + " HTTP/1.1\r\n";
    request += "Host: " + address.toString().toUtf8() + ":" + QByteArray::number(port) + "\r\n";
    for (const auto &header : headers)
        request += header.first + ": " + header.second + "\r\n";
    request += "Connection: close\r\n\r\n";
    start(address, port, pinSha256, request, timeoutMs, std::move(handler));
}

void HttpDeviceClient::start(const QHostAddress &address, quint16 port, const QByteArray &pin,
                             const QByteArray &request, int timeoutMs, Handler handler)
{
    // 同一时刻只允许一个请求：设备侧是单连接服务，并发只会互相抢。
    if (job_) {
        if (handler) handler(Reply{false, 0, {}, QStringLiteral("BUSY")});
        return;
    }
    if (address.isNull() || port == 0) {
        if (handler) handler(Reply{false, 0, {}, QStringLiteral("NETWORK")});
        return;
    }
    // 空指纹等于不校验，必须失败关闭（与 HotspotLanTransport 同一规则）。
    if (pin.size() != 32) {
        if (handler) handler(Reply{false, 0, {}, QStringLiteral("PIN_REQUIRED")});
        return;
    }

    job_ = new Job;
    job_->pin = pin;
    job_->request = request;
    job_->handler = std::move(handler);

    timeout_.start(timeoutMs > 0 ? timeoutMs : 5000);
    socket_.abort();
    socket_.connectToHostEncrypted(address.toString(), port);
}

void HttpDeviceClient::onEncrypted()
{
    if (!job_) return;
    // 关键顺序：指纹校验发生在**任何业务字节写出之前**。
    // 比对逻辑在 DevicePinPolicy::pinMatches（长度 32 + 逐字节 ==，与改造前同一实现）。
    const QSslCertificate peer = socket_.peerCertificate();
    if (peer.isNull()) {
        finish(Reply{false, 0, {}, QStringLiteral("PIN_MISMATCH")});
        return;
    }
    if (!DevicePinPolicy::pinMatches(peer, job_->pin)) {
        qWarning().noquote() << "device TLS pin mismatch; request withheld";
        finish(Reply{false, 0, {}, QStringLiteral("PIN_MISMATCH")});
        return;
    }
    // 空 expectedCn_ 表示不校验（老配对没有这个约束），这一判断仍留在调用方；
    // DevicePinPolicy::commonNameMatches 只回答"相等吗"。
    if (!expectedCn_.isEmpty() && !DevicePinPolicy::commonNameMatches(peer, expectedCn_)) {
        qWarning().noquote() << "device TLS CN mismatch:" << DevicePinPolicy::commonNameOf(peer)
                             << "expected" << expectedCn_;
        finish(Reply{false, 0, {}, QStringLiteral("CN_MISMATCH")});
        return;
    }
    if (socket_.write(job_->request) < 0) {
        finish(Reply{false, 0, {}, QStringLiteral("NETWORK")});
        return;
    }
    socket_.flush();
}

void HttpDeviceClient::onReadyRead()
{
    if (!job_) return;
    const QByteArray chunk = socket_.readAll();
    if (chunk.isEmpty()) return;
    // 分片直接喂给纯解析器：header/body 的边界、Content-Length、chunked、超限
    // 都在 HttpResponseParser 里，socket 回调这里不再维护任何解析状态。
    job_->parser.feed(chunk);
    handleParsedResponse();
}

// 判定顺序与改造前的 onReadyRead 逐条对齐：
//   1. 当前缓冲超上限            → "HTTP: response too large"（status 0、body 空）
//   2. 头部还没收全              → 继续等
//   3. Transfer-Encoding: chunked → "HTTP: chunked not supported"（status 已解析、body 空）
//   4. 非 2xx（含状态行畸形时的 0）→ "HTTP: <status>"，body 给已收到的部分
//   5. body 收齐                 → 成功
void HttpDeviceClient::handleParsedResponse()
{
    if (!job_) return;
    const HttpResponse &response = job_->parser.response();

    if (response.truncated) {
        finish(Reply{false, 0, {}, QStringLiteral("HTTP: response too large")});
        return;
    }
    if (!job_->parser.headersComplete()) return;

    // 模块响应很小且固定，只支持 Content-Length 与 EOF 两种结尾。解析器本身会
    // 解码 chunked（那是纯逻辑测试要覆盖的路径），但客户端这里保持改造前的
    // 拒绝行为——错误码字符串一个字都不能变。
    if (job_->parser.isChunked()) {
        finish(Reply{false, response.status, {}, QStringLiteral("HTTP: chunked not supported")});
        return;
    }

    // 解析器对非法状态行给出的 status 是 0：这里沿用改造前的
    // "HTTP: <status>" 文案（畸形行 → "HTTP: 0"），不透传解析器的内部 error。
    if (response.status < 200 || response.status >= 300) {
        finish(Reply{false, response.status, response.body,
                     QStringLiteral("HTTP: ") + QByteArray::number(response.status)});
        return;
    }

    if (!response.complete) return;
    finish(Reply{true, response.status, response.body, QString()});
}

void HttpDeviceClient::onDisconnected()
{
    if (!job_) return;

    // 连响应头都没收全就断开：改造前此处什么都不做，继续等超时兜底。
    // 这里也**不能**让解析器收尾——否则一个刚开始（甚至还没开始）的请求会被
    // 打上 "HTTP: malformed response" 并永久停住，行为就变了。
    if (!job_->parser.headersComplete()) return;

    // 头部收全之后对端关闭：让解析器收尾（EOF 结尾 → 补齐 body；定长体没收够 →
    // "HTTP: truncated body"；chunked 缺收尾 → "HTTP: truncated body"）。
    job_->parser.finish();

    const HttpResponse &response = job_->parser.response();
    if (!response.error.isEmpty()) {
        finish(Reply{false, response.status, response.body, response.error});
        return;
    }
    if (response.truncated) {
        finish(Reply{false, 0, {}, QStringLiteral("HTTP: response too large")});
        return;
    }
    finish(Reply{true, response.status, response.body, QString()});
}

void HttpDeviceClient::onSocketError()
{
    if (!job_) return;
    finish(Reply{false, 0, {}, QStringLiteral("NETWORK: ") + socket_.errorString()});
}

void HttpDeviceClient::onTimeout()
{
    if (!job_) return;
    finish(Reply{false, 0, {}, QStringLiteral("TIMEOUT")});
}

void HttpDeviceClient::finish(Reply reply)
{
    if (!job_) return;
    timeout_.stop();
    Handler handler = std::move(job_->handler);
    delete job_;
    job_ = nullptr;
    socket_.abort();
    if (handler) handler(reply);
}

void HttpDeviceClient::abortJob()
{
    timeout_.stop();
    if (job_) {
        delete job_;
        job_ = nullptr;
    }
    socket_.abort();
}
