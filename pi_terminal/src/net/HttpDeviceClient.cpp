#include "net/HttpDeviceClient.h"

#include <QCryptographicHash>
#include <QSslCertificate>
#include <QSslError>

namespace {

constexpr int kMaxBody = 512 * 1024;

QByteArray fingerprintOf(const QSslCertificate &certificate)
{
    return certificate.isNull() ? QByteArray()
                                : QCryptographicHash::hash(certificate.toDer(),
                                                           QCryptographicHash::Sha256);
}

// 证书 CN：优先 subjectInfo(CommonName)。
QString commonNameOf(const QSslCertificate &certificate)
{
    const QStringList names = certificate.subjectInfo(QSslCertificate::CommonName);
    return names.isEmpty() ? QString() : names.first().trimmed();
}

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
    connect(&socket_, &QSslSocket::disconnected, this, [this] {
        // 对端关了连接但还没凑够 Content-Length：模块可能用 EOF 结尾，按已有内容收。
        if (!job_ || !job_->headerDone) return;
        if (job_->contentLength >= 0 && job_->buffer.size() < job_->contentLength) {
            finish(Reply{false, status_, job_->buffer, QStringLiteral("HTTP: truncated body")});
            return;
        }
        finish(Reply{true, status_, job_->buffer, QString()});
    });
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
    status_ = 0;

    timeout_.start(timeoutMs > 0 ? timeoutMs : 5000);
    socket_.abort();
    socket_.connectToHostEncrypted(address.toString(), port);
}

void HttpDeviceClient::onEncrypted()
{
    if (!job_) return;
    // 关键顺序：指纹校验发生在**任何业务字节写出之前**。
    const QSslCertificate peer = socket_.peerCertificate();
    if (peer.isNull()) {
        finish(Reply{false, 0, {}, QStringLiteral("PIN_MISMATCH")});
        return;
    }
    const QByteArray actual = fingerprintOf(peer);
    if (actual.size() != 32 || actual != job_->pin) {
        qWarning().noquote() << "device TLS pin mismatch; request withheld";
        finish(Reply{false, 0, {}, QStringLiteral("PIN_MISMATCH")});
        return;
    }
    if (!expectedCn_.isEmpty() && commonNameOf(peer) != expectedCn_) {
        qWarning().noquote() << "device TLS CN mismatch:" << commonNameOf(peer) << "expected"
                             << expectedCn_;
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
    job_->buffer += socket_.readAll();
    if (job_->buffer.size() > kMaxBody) {
        finish(Reply{false, 0, {}, QStringLiteral("HTTP: response too large")});
        return;
    }

    if (!job_->headerDone) {
        const int split = job_->buffer.indexOf("\r\n\r\n");
        if (split < 0) return;
        const QByteArray head = job_->buffer.left(split);
        job_->buffer.remove(0, split + 4);
        job_->headerDone = true;

        const QList<QByteArray> lines = head.split('\n');
        if (lines.isEmpty()) {
            finish(Reply{false, 0, {}, QStringLiteral("HTTP: malformed response")});
            return;
        }
        const QList<QByteArray> statusLine = lines.first().trimmed().split(' ');
        status_ = statusLine.size() >= 2 ? statusLine.at(1).toInt() : 0;

        for (int i = 1; i < lines.size(); ++i) {
            const QByteArray line = lines.at(i).trimmed();
            const int colon = line.indexOf(':');
            if (colon <= 0) continue;
            const QByteArray name = line.left(colon).trimmed().toLower();
            const QByteArray value = line.mid(colon + 1).trimmed();
            if (name == "content-length") job_->contentLength = value.toLongLong();
            else if (name == "transfer-encoding"
                     && value.toLower().contains("chunked")) {
                // 模块响应很小且固定，只支持 Content-Length 与 EOF 两种结尾。
                // 分块明确拒绝，免得把分块长度当 JSON 解析（那种错很难查）。
                finish(Reply{false, status_, {}, QStringLiteral("HTTP: chunked not supported")});
                return;
            }
        }
        if (status_ < 200 || status_ >= 300) {
            finish(Reply{false, status_, job_->buffer, QStringLiteral("HTTP: ") + QByteArray::number(status_)});
            return;
        }
    }

    if (job_->contentLength >= 0 && job_->buffer.size() >= job_->contentLength)
        finish(Reply{true, status_, job_->buffer.left(int(job_->contentLength)), QString()});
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
