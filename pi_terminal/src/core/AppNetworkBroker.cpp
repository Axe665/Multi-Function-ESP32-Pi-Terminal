#include "core/AppNetworkBroker.h"

#include <QCryptographicHash>
#include <QHostAddress>
#include <QSslConfiguration>
#include <QSslError>

#include "net/NetChannels.h"
#include "net/PublicNetwork.h"

#include <QEventLoop>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSharedPointer>
#include <QSet>
#include <QTimer>

namespace {
constexpr int kMaxBodyBytes = 16 * 1024 * 1024;
constexpr int kTimeoutMs = 30000;
// requestSync 的本地硬预算：同步封装跑在 GUI 线程上，不能跟着 30 s 的
// 单请求超时一起冻住界面。可被 request.timeoutMs 覆盖（见 requestSync）。
constexpr int kSyncBudgetMs = 3000;
constexpr int kMaxSyncBudgetMs = 30000;
constexpr int kMaxRedirects = 5;
const QSet<QByteArray> kForbiddenHeaders{
    QByteArrayLiteral("host"), QByteArrayLiteral("proxy-authorization"),
    QByteArrayLiteral("connection"), QByteArrayLiteral("content-length"),
    QByteArrayLiteral("transfer-encoding")};

QJsonObject errorResponse(const QString &error)
{
    return {{QStringLiteral("ok"), false},
            {QStringLiteral("status"), 0},
            {QStringLiteral("headers"), QJsonObject{}},
            {QStringLiteral("bodyBase64"), QString()},
            {QStringLiteral("error"), error}};
}
}  // namespace

AppNetworkBroker::AppNetworkBroker(Permission permission, QObject *parent)
    : QObject(parent), permission_(std::move(permission))
{
}

bool AppNetworkBroker::isAllowedDevice(const QString &appId, const QUrl &url) const
{
    return !devicePin(appId, url).isEmpty();
}

QString AppNetworkBroker::devicePin(const QString &appId, const QUrl &url) const
{
    const auto allowed = deviceHosts_.value(appId);
    if (allowed.isEmpty()) return {};
    const QString key = url.host().toLower() + QLatin1Char(':')
        + QString::number(url.port(url.scheme() == QLatin1String("https") ? 443 : 80));
    return allowed.value(key);
}

QNetworkAccessManager *AppNetworkBroker::managerFor(const QString &appId, bool directToDevice)
{
    if (directToDevice) {
        // 设备直连：不设代理。目标已在 permits() 里按 (appId, host, port) 精确授权，
        // 而代理的通道开关与出口白名单服务的是「公网访问」这一类风险，对局域网
        // 里的那台已配对设备没有意义（代理反而会因为「目标不是公网」直接拒连）。
        auto *direct = deviceManagers_.value(appId);
        if (direct) return direct;
        direct = new QNetworkAccessManager(this);
        deviceManagers_.insert(appId, direct);
        return direct;
    }
    auto *manager = managers_.value(appId);
    if (manager) return manager;
    manager = new QNetworkAccessManager(this);
    // P1-7：模块网络栈也必须经过本地代理。
    //
    // 原来这个 QNAM 没有 setProxy，模块请求是**直连**出网的：代理里的通道开关
    // 与 targetAllowed() 校验对它完全不生效，模块只要拿到公网 URL 就能绕过
    // 「关闭模块联网」直接出网。
    //
    // 指向 qml 通道（34004）与 QML 侧 XHR（TerminalApplication 的
    // ProxiedNamFactory）走同一条出口：策略里的 qml 通道就是「应用层 HTTP(S)
    // 请求」这一类的统一开关，模块 XHR 与模块 C++ 请求语义相同。
    //
    // 把「解析一次、校验、用同一份地址连接」的一致性交给代理（ProxyServer::
    // onClientReady 里 resolveHost 一次并复用），从而消掉本类 permits() 里
    // 「校验时解析一次、QNAM 连接时再解析一次」的 DNS rebinding 窗口（TOCTOU）。
    // permits() 仍然保留：它挡掉明显的非公网目标，省一次代理往返，属纵深防御。
    manager->setProxy(QNetworkProxy(QNetworkProxy::HttpProxy, QStringLiteral("127.0.0.1"),
                                    NetChannels::QmlPort));
    // 独立 cookie jar（每个 QNAM 自带一个）；不跨 app 共享。
    managers_.insert(appId, manager);
    return manager;
}

void AppNetworkBroker::allowDeviceHost(const QString &appId, const QString &host, quint16 port,
                                       const QString &pinSha256)
{
    if (appId.isEmpty() || host.isEmpty() || port == 0) return;
    if (pinSha256.size() != 64) {
        qWarning().noquote() << "network broker: device pin must be 64 hex chars; refusing"
                             << host << port;
        return;
    }
    // 只接受 IP 字面量：主机名会在解析时被替换，白名单就失去意义。
    const QHostAddress address(host);
    if (address.isNull()) {
        qWarning().noquote() << "network broker: device host must be an IP literal:" << host;
        return;
    }
    deviceHosts_[appId].insert(address.toString().toLower() + QLatin1Char(':')
                               + QString::number(port), pinSha256.toLower());
    qInfo().noquote() << "network broker: allowed device" << address.toString() << port
                      << "for" << appId;
}

void AppNetworkBroker::revokeDeviceHosts(const QString &appId)
{
    deviceHosts_.remove(appId);
}

bool AppNetworkBroker::appAllowed(const QString &appId) const
{
    return permission_ && permission_(appId);
}

bool AppNetworkBroker::permits(const QString &appId, const QUrl &url, QString *why) const
{
    if (!appAllowed(appId)) {
        if (why) *why = QStringLiteral("application network access denied");
        return false;
    }
    const QString scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https")) {
        if (why) *why = QStringLiteral("only http(s) is supported");
        return false;
    }
    if (!url.isValid() || url.host().isEmpty() || url.port(0) < 0) {
        if (why) *why = QStringLiteral("invalid url");
        return false;
    }
    // 模块自有设备：精确匹配 (appId, host, port)。命中后跳过公网判定——目标本来
    // 就只可能是那台设备，而白名单只能由宿主装配模块时写入。
    if (!devicePin(appId, url).isEmpty()) return true;
    // 第一道闸：就地解析并拒绝非公网目标（宿主级快速失败，省一次代理往返）。
    // 真正决定「能不能连」的是代理侧：它把解析结果固定下来，用同一份地址列表
    // 校验并连接（见 ProxyServer::onClientReady），因此本函数里「解析一次」与
    // QNAM 实际连接之间不存在可利用的 DNS rebinding 窗口——连接不是本进程做的。
    if (!PublicNetwork::isPublicHost(url.host())) {
        if (why) *why = QStringLiteral("destination is not public");
        return false;
    }
    return true;
}

QJsonObject AppNetworkBroker::requestSync(const QString &appId, const QJsonObject &request)
{
    QEventLoop loop;
    // result/done 用 shared_ptr：超时返回后 HTTP 响应仍可能迟到，
    // 旧实现把两个栈变量按引用捕获，迟到回调会写已销毁的栈内存。
    auto result = QSharedPointer<QJsonObject>::create();
    auto done = QSharedPointer<bool>::create(false);
    // 单独标「预算耗尽」：正常响应本身可以是空对象 {}，不能用 result.isEmpty()
    // 当超时判据（旧实现就有这个歧义）。
    auto timedOut = QSharedPointer<bool>::create(false);
    // 总预算：调用点（ModuleManager / HypervisorClient）在 GUI 线程上同步等，
    // 一个挂住的目标会让界面整段冻住（旧实现最坏 30 s）。这里加本地硬上限，
    // 超时就放弃等待并返回空错误，绝不无限挂起；单请求的 timeoutMs 仍然生效。
    // 3000 ms 是「可感知但不刺眼」的上限，可由 request.timeoutMs 调小/调大。
    const int budgetMs = qBound(500, request.value(QStringLiteral("timeoutMs"))
                                       .toInt(kSyncBudgetMs), kMaxSyncBudgetMs);
    QTimer budget;
    budget.setSingleShot(true);
    QObject::connect(&budget, &QTimer::timeout, &loop, [&loop, done, timedOut] {
        if (*done) return;
        *timedOut = true;
        *done = true;
        loop.quit();
    });
    budget.start(budgetMs);

    this->request(appId, request, [result, done, &loop](const QJsonObject &response) {
        // 已超时/已收尾：迟到响应直接丢弃，不能再碰已销毁的 loop。
        if (*done) return;
        *result = response;
        *done = true;
        loop.quit();
    });
    // 回调可能同步执行（权限拒绝/参数非法）：那时不必进事件循环。
    if (!*done) loop.exec();
    budget.stop();
    if (*timedOut) {
        // 预算耗尽：给调用方一个和普通失败同构的响应。
        qWarning().noquote() << "network broker: sync request timed out after"
                             << budgetMs << "ms";
        return errorResponse(QStringLiteral("request timed out"));
    }
    return *result;
}

void AppNetworkBroker::request(const QString &appId, const QJsonObject &request,
                               Completion done)
{
        // 目标命中设备白名单时直连（见 managerFor 的说明）。
    const QUrl requestUrl(request.value(QStringLiteral("url")).toString());
    const bool directToDevice = isAllowedDevice(appId, requestUrl);
const QUrl url(request.value(QStringLiteral("url")).toString());
    QString why;
    if (!permits(appId, url, &why)) {
        done(errorResponse(why));
        return;
    }

    const QString method = request.value(QStringLiteral("method")).toString(QStringLiteral("GET"))
                               .trimmed().toUpper();
    if (method.isEmpty() || method.size() > 16) {
        done(errorResponse(QStringLiteral("invalid method")));
        return;
    }
    const QByteArray body = QByteArray::fromBase64(
        request.value(QStringLiteral("bodyBase64")).toString().toLatin1());
    if (body.size() > kMaxBodyBytes) {
        done(errorResponse(QStringLiteral("request body too large")));
        return;
    }

    QNetworkRequest networkRequest(url);
    // 审计缺陷 3：自动重定向只校验了初始 URL，302 到内网就能绕过 permits()（SSRF）。
    // Qt 6.5.3 实测：ManualRedirectPolicy 下 redirected() 不会发射（reply 直接以 3xx
    // 结束），所以要保留自动跟随、但在每一跳的 redirected() 里重跑 permits()，
    // 不合规立即 abort；abort 发生在向目标建连之前，内网目标收不到请求。
    networkRequest.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                               QNetworkRequest::NoLessSafeRedirectPolicy);
    networkRequest.setMaximumRedirectsAllowed(kMaxRedirects);
    const int timeout = qBound(1000, request.value(QStringLiteral("timeoutMs")).toInt(kTimeoutMs),
                               kTimeoutMs);
    networkRequest.setTransferTimeout(timeout);

    const QJsonObject headers = request.value(QStringLiteral("headers")).toObject();
    for (auto it = headers.begin(); it != headers.end(); ++it) {
        const QByteArray name = it.key().toLatin1().toLower();
        if (kForbiddenHeaders.contains(name) || !it.value().isString()) continue;
        networkRequest.setRawHeader(it.key().toLatin1(), it.value().toString().toUtf8());
    }

    // 设备直连：模块是自签证书，系统 CA 链必然验不过；信任锚是配对文件里
    // 登记的指纹。这里放行自签类错误，但**必须在 sslErrors 里比对指纹**，
    // 不匹配立即 abort——那一个字节都不会发出去。
    if (directToDevice) {
        QSslConfiguration ssl = networkRequest.sslConfiguration();
        ssl.setPeerVerifyMode(QSslSocket::VerifyNone);
        networkRequest.setSslConfiguration(ssl);
    }

    QNetworkReply *reply = nullptr;
    if (method == QLatin1String("GET") || method == QLatin1String("HEAD"))
        reply = managerFor(appId, directToDevice)->sendCustomRequest(networkRequest, method.toUtf8());
    else
        reply = managerFor(appId, directToDevice)->sendCustomRequest(networkRequest, method.toUtf8(), body);
    if (!reply) {
        done(errorResponse(QStringLiteral("cannot create request")));
        return;
    }
    if (directToDevice) {
        const QString pin = devicePin(appId, url);
        connect(reply, &QNetworkReply::sslErrors, reply,
                [reply, pin](const QList<QSslError> &errors) {
                    const auto chain = reply->sslConfiguration().peerCertificateChain();
                    if (chain.isEmpty() || pin.isEmpty()) {
                        reply->abort();
                        return;
                    }
                    const QByteArray actual =
                        QCryptographicHash::hash(chain.first().toDer(), QCryptographicHash::Sha256)
                            .toHex();
                    if (QString::fromLatin1(actual) != pin) {
                        qWarning().noquote() << "network broker: device cert pin mismatch; aborted";
                        reply->abort();
                        return;
                    }
                    reply->ignoreSslErrors(errors);
                });
    }

    // 用 shared_ptr 捕获请求缓冲：reply 若在 finished 之前被销毁，
    // 裸指针会泄漏；shared_ptr 随两个 lambda 的销毁自动释放。
    auto buffer = QSharedPointer<QByteArray>::create();
    auto tooLarge = QSharedPointer<bool>::create(false);
    // 非空 = 某一跳重定向的目标没通过 permits()，finished 里按这个原因上报。
    auto redirectDenied = QSharedPointer<QString>::create();
    QObject::connect(reply, &QNetworkReply::redirected, reply,
                     [this, appId = QString(appId), reply, redirectDenied](const QUrl &target) {
        QString why;
        if (permits(appId, target, &why)) return;
        *redirectDenied = why.isEmpty()
            ? QStringLiteral("redirect target is not public") : why;
        reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::readyRead, reply, [reply, buffer, tooLarge] {
        if (*tooLarge) return;
        *buffer += reply->readAll();
        if (buffer->size() > kMaxBodyBytes) {
            *tooLarge = true;
            reply->abort();
        }
    });
    QObject::connect(reply, &QNetworkReply::finished, reply,
                     [reply, buffer, tooLarge, redirectDenied, done = std::move(done)]() mutable {
        *buffer += reply->readAll();
        QJsonObject out;
        if (!redirectDenied->isEmpty()) {
            out = errorResponse(*redirectDenied);
        } else if (*tooLarge) {
            out = errorResponse(QStringLiteral("response too large"));
        } else if (reply->error() != QNetworkReply::NoError) {
            out = errorResponse(reply->errorString());
        } else {
            QJsonObject headers;
            for (const auto &pair : reply->rawHeaderPairs())
                headers.insert(QString::fromLatin1(pair.first),
                               QString::fromLatin1(pair.second));
            out = {{QStringLiteral("ok"), true},
                   {QStringLiteral("status"),
                    reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()},
                   {QStringLiteral("headers"), headers},
                   {QStringLiteral("bodyBase64"), QString::fromLatin1(buffer->toBase64())},
                   {QStringLiteral("error"), QString()}};
        }
        reply->deleteLater();
        if (done) done(out);
    });
}
