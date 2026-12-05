#include "core/L1OutClient.h"
#include "hypervisor/TlsRevocation.h"

#include "hypervisor/HypervisorIdentity.h"
#include "hypervisor/HypervisorTextFilter.h"

#include "net/NetChannels.h"

#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QTimer>
#include <QUuid>

#include <cmath>

namespace {

// 边 CA 签发的客户端证书是 EC P-256（security.issue 里 generate_private_key(EC)），
// 而 QSslKey 默认按 RSA 解，拿到 EC 私钥会报 "expecting an rsa key"。
// 先按 RSA 试，失败再按 EC。
static QSslKey loadAnyPrivateKey(const QByteArray &pem)
{
    QSslKey key(pem, QSsl::Rsa, QSsl::Pem, QSsl::PrivateKey);
    if (key.isNull()) key = QSslKey(pem, QSsl::Ec, QSsl::Pem, QSsl::PrivateKey);
    return key;
}
// 方案 §4.3-3 给的口径是云端 p95 ≤30 s/份；这里取 35 s 留一次重试余量。
// 旧值 10 s 与文档冲突：云端是 CPU 推理，冷启动实测 13.6 s，10 s 必然 abort，
// 表现为「点了提建议但云端文案永远回不来」，日志里只有一次 net abort。
constexpr int kTimeoutMs = 35000;

// 方案 §0.2-13「建议文本按不可信数据处理…字段白名单」+ §4.3 本地文案 40 字上限。
// 边/云返回的是不可信自由文本，必须限长：本地 kMaxChars=40 是「模型只写一句
// 中文建议」的端侧规格，云端 Qwen 的文案允许略长，故这里放宽到 200 字；
// 超过 200 字仍按截断处理（不能把无限长文本塞进 QML/DB/网络）。
constexpr int kMaxApiTextChars = 200;
// 方案 §4.5/§0.2-13：一次响应最多采纳 10 条，避免边/云返回超长数组打爆 UI。
constexpr int kMaxApiItems = 10;

// 方案 §4.6-3「mean 取 1 位小数」：出端与签名必须用同一个舍入值，
// 否则签名覆盖的是未舍入的本地值，边侧对账/去重会与 payload 对不上。
double roundMean(double value)
{
    return std::round(value * 10.0) / 10.0;
}

QJsonObject itemOf(const QJsonValue &value, int moduleId)
{
    const QJsonObject object = value.toObject();
    // 方案 §4.5：api 来源的建议行在 QML 里和本地建议同构消费——
    // 忽略按钮按 (module_id, ruleId) 记忆，未读计数也按这两个字段算。
    // 原来只拷贝 text/risk/confidence/metric/generated_at，两个字段恒空，
    // 导致忽略无效、未读口径与本地建议不一致。
    const QString ruleId = object.value(QStringLiteral("rule_id")).toString().isEmpty()
        ? QStringLiteral("api.trend")
        : object.value(QStringLiteral("rule_id")).toString();
    return QJsonObject{
        {QStringLiteral("text"),
         object.value(QStringLiteral("text")).toString().left(kMaxApiTextChars)},
        {QStringLiteral("risk"), object.value(QStringLiteral("risk")).toString()},
        {QStringLiteral("confidence"), object.value(QStringLiteral("confidence")).toDouble(0.0)},
        {QStringLiteral("metric"), object.value(QStringLiteral("metric")).toString()},
        // 方案 §4.5：items 带 generated_at；边/云没回时用收到的时间兜底，
        // 否则 api 来源的建议在历史里没有时间戳。
        {QStringLiteral("generated_at"),
         object.contains(QStringLiteral("generated_at"))
             ? object.value(QStringLiteral("generated_at")).toDouble()
             : static_cast<double>(QDateTime::currentMSecsSinceEpoch())},
        // snake_case 是线上/审计口径；camelCase 是宿主 → QML 的既有键名
        // （本地建议行用的是 ruleId，QML/AdvicePage 读的也是 row.ruleId）。
        {QStringLiteral("module_id"), moduleId},
        {QStringLiteral("rule_id"), ruleId},
        {QStringLiteral("ruleId"), ruleId},
    };
}
}  // namespace

L1OutClient::L1OutClient(QObject *parent) : QObject(parent)
{
    manager_ = new QNetworkAccessManager(this);
    // 端不直连公网：固定走本机 advice 通道（34007），策略由 NetworkGate 控制。
    manager_->setProxy(QNetworkProxy(QNetworkProxy::HttpProxy, QStringLiteral("127.0.0.1"),
                                     NetChannels::AdvicePort));
}

QJsonObject L1OutClient::buildPayload(const QJsonArray &metrics, const QString &locale,
                                      const QString &requestId)
{
    QJsonArray sanitized;
    for (const QJsonValue &value : metrics) {
        const QJsonObject metric = value.toObject();
        // 字段白名单：即使上游误传 min/max/subject 也不会出端。
        sanitized.append(QJsonObject{
            {QStringLiteral("metric"), metric.value(QStringLiteral("metric")).toString()},
            {QStringLiteral("window_ms"), metric.value(QStringLiteral("window_ms")).toDouble()},
            {QStringLiteral("n"), metric.value(QStringLiteral("n")).toInt()},
            // 方案 §4.6-3「mean 取 1 位小数」：出端前统一舍入。
            {QStringLiteral("mean"),
             roundMean(metric.value(QStringLiteral("mean")).toDouble())},
            {QStringLiteral("slope"), metric.value(QStringLiteral("slope")).toDouble()},
            {QStringLiteral("z"), metric.value(QStringLiteral("z")).toDouble()},
        });
    }
    // contracts/model/request.v1.json 要求 request_id 是 dashed UUID。
    // 宿主为了把响应配回 generation，传进来的是序号（如 "42"），不能直接当契约
    // 字段发出去 —— 边按 schema 校验会直接 422（实测），请求到不了云，
    // 界面只能停在本地规则建议上，看起来像「云端没生效」。
    QString payloadRequestId = requestId;
    const bool looksUuid = requestId.size() == 36
                           && requestId.count(QLatin1Char('-')) == 4;
    if (requestId.isEmpty() || !looksUuid)
        payloadRequestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    return QJsonObject{
        {QStringLiteral("schema"), QStringLiteral("orpi.model.request.v1")},
        {QStringLiteral("request_id"), payloadRequestId},
        {QStringLiteral("task"), QStringLiteral("trend_advice")},
        {QStringLiteral("data_class"), QStringLiteral("L1-out")},
        {QStringLiteral("metrics"), sanitized},
        {QStringLiteral("locale"), locale},
        {QStringLiteral("max_tokens"), 256},
    };
}

QByteArray L1OutClient::payloadSignature(const QJsonArray &metrics)
{
    // 只对白名单字段做规范序列化；顺序按调用方给的 metrics 顺序。
    QJsonArray normalized;
    for (const QJsonValue &value : metrics) {
        const QJsonObject metric = value.toObject();
        normalized.append(QJsonObject{
            {QStringLiteral("metric"), metric.value(QStringLiteral("metric")).toString()},
            {QStringLiteral("window_ms"), metric.value(QStringLiteral("window_ms")).toDouble()},
            {QStringLiteral("n"), metric.value(QStringLiteral("n")).toInt()},
            // 与 buildPayload 用同一舍入，保证签名覆盖的正是实际发出去的 payload。
            {QStringLiteral("mean"),
             roundMean(metric.value(QStringLiteral("mean")).toDouble())},
            {QStringLiteral("slope"), metric.value(QStringLiteral("slope")).toDouble()},
            {QStringLiteral("z"), metric.value(QStringLiteral("z")).toDouble()},
        });
    }
    return QCryptographicHash::hash(QJsonDocument(normalized).toJson(QJsonDocument::Compact),
                                    QCryptographicHash::Sha256);
}

bool L1OutClient::throttled(qint64 nowMs, qint64 lastSentMs, const QByteArray &lastSignature,
                            const QByteArray &signature, qint64 minIntervalMs)
{
    if (!signature.isEmpty() && signature == lastSignature) return true;
    if (lastSentMs <= 0) return false;
    if (minIntervalMs <= 0) return false;
    return nowMs - lastSentMs < minIntervalMs;
}

QDateTime L1OutClient::certificateExpiry() const
{
    if (config_.certFile.isEmpty()) return {};
    QFile file(config_.certFile);
    if (!file.open(QIODevice::ReadOnly)) return {};
    const QList<QSslCertificate> chain = QSslCertificate::fromData(file.readAll(), QSsl::Pem);
    if (chain.isEmpty()) return {};
    return chain.first().expiryDate();
}

int L1OutClient::daysUntil(const QDateTime &expiry, const QDateTime &now)
{
    if (!expiry.isValid()) return -1;
    return static_cast<int>(now.date().daysTo(expiry.date()));
}

QSslConfiguration L1OutClient::sslConfiguration() const
{
    // 缓存键＝三个 PEM 的路径 + mtime/size。续期流程会**原地替换** certFile，
    // 只比路径会让换证后继续用旧链，所以必须带上 mtime 与大小。
    const auto stampOf = [](const QString &path) {
        if (path.isEmpty()) return QStringLiteral("-");
        const QFileInfo info(path);
        return QString::number(info.lastModified().toMSecsSinceEpoch()) + QLatin1Char(':')
               + QString::number(info.size());
    };
    const QString cacheKey = config_.caFile + QLatin1Char('|') + config_.certFile
                             + QLatin1Char('|') + config_.keyFile + QLatin1Char('|')
                             + stampOf(config_.caFile) + QLatin1Char('|')
                             + stampOf(config_.certFile) + QLatin1Char('|')
                             + stampOf(config_.keyFile);
    if (!cachedSsl_.isNull() && sslCacheKey_ == cacheKey) return cachedSsl_;

    QSslConfiguration ssl = QSslConfiguration::defaultConfiguration();
    // 与 mosquitto 协商 TLS 1.2+：强制 1.3 会在部分 broker/OpenSSL 组合上
    // 报 "tlsv1 alert decrypt error"（Pi 实测）。1.2OrLater 仍优先 1.3。
    ssl.setProtocol(QSsl::TlsV1_2OrLater);
    if (!config_.caFile.isEmpty()) {
        QFile file(config_.caFile);
        if (file.open(QIODevice::ReadOnly)) {
            const QList<QSslCertificate> cas =
                QSslCertificate::fromData(file.readAll(), QSsl::Pem);
            if (!cas.isEmpty()) ssl.setCaCertificates(cas);
        }
    }
    if (!config_.certFile.isEmpty() && !config_.keyFile.isEmpty()) {
        QFile certFile(config_.certFile);
        QFile keyFile(config_.keyFile);
        if (certFile.open(QIODevice::ReadOnly) && keyFile.open(QIODevice::ReadOnly)) {
            const QList<QSslCertificate> chain =
                QSslCertificate::fromData(certFile.readAll(), QSsl::Pem);
            const QSslKey key = loadAnyPrivateKey(keyFile.readAll());
            if (!chain.isEmpty()) ssl.setLocalCertificateChain(chain);
            if (!key.isNull()) ssl.setPrivateKey(key);
        }
    }
    cachedSsl_ = ssl;
    sslCacheKey_ = cacheKey;
    return cachedSsl_;
}

void L1OutClient::configureSsl(QNetworkRequest &request) const
{
    request.setSslConfiguration(sslConfiguration());
}

QJsonObject L1OutClient::buildRenewalPayload(const QByteArray &currentCertificateSha256)
{
    return QJsonObject{
        {QStringLiteral("schema"), QStringLiteral("orpi.edge.cert-renew.v1")},
        {QStringLiteral("current_certificate_sha256"),
         QString::fromLatin1(currentCertificateSha256.toHex())},
    };
}

QUrl L1OutClient::renewalUrl(const QUrl &endpoint)
{
    QUrl url;
    url.setScheme(endpoint.scheme());
    url.setHost(endpoint.host());
    url.setPort(endpoint.port());
    url.setPath(QStringLiteral("/v1/cert/renew"));
    return url;
}

bool L1OutClient::renewalDue(int daysLeft, const QString &lastAttemptIsoDate,
                             const QDate &today)
{
    if (daysLeft < 0 || daysLeft > 30) return false;
    return lastAttemptIsoDate != today.toString(Qt::ISODate);
}

bool L1OutClient::validateCertificatePem(const QByteArray &pem, QSslCertificate *out)
{
    if (pem.isEmpty()) return false;
    const QList<QSslCertificate> chain = QSslCertificate::fromData(pem, QSsl::Pem);
    if (chain.isEmpty() || chain.first().isNull()) return false;
    if (out) *out = chain.first();
    return true;
}

bool L1OutClient::requestCertificateRenewal()
{
    if (renewalPending_) {
        lastError_ = QStringLiteral("renewal_in_progress");
        emit renewalCompleted(false, lastError_, {});
        return false;
    }
    if (!configured() || config_.certFile.isEmpty()) {
        lastError_ = QStringLiteral("renewal_unavailable");
        emit renewalCompleted(false, lastError_, {});
        return false;
    }
    QFile certFile(config_.certFile);
    if (!certFile.open(QIODevice::ReadOnly)) {
        lastError_ = QStringLiteral("current_certificate_unreadable");
        emit renewalCompleted(false, lastError_, {});
        return false;
    }
    const QList<QSslCertificate> chain =
        QSslCertificate::fromData(certFile.readAll(), QSsl::Pem);
    if (chain.isEmpty() || chain.first().isNull()) {
        lastError_ = QStringLiteral("current_certificate_invalid");
        emit renewalCompleted(false, lastError_, {});
        return false;
    }
    const QByteArray sha =
        QCryptographicHash::hash(chain.first().toDer(), QCryptographicHash::Sha256);

    QNetworkRequest request(renewalUrl(config_.endpoint));
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    configureSsl(request);
    renewalPending_ = true;
    QNetworkReply *reply = manager_->post(
        request, QJsonDocument(buildRenewalPayload(sha)).toJson(QJsonDocument::Compact));
    QTimer::singleShot(kTimeoutMs, reply, [reply] {
        if (reply->isRunning()) reply->abort();
    });
    connect(reply, &QNetworkReply::encrypted, this, [this, reply] {
        // §8.4 证书固定的语义：**配了 pin 才固定**。
        // DeviceIdentity::certificateMatchesPin() 现在对空 pin 返回 false（fail-closed），
        // 直接套用会让「只配 CA / 走 mTLS」的部署出不了端 —— 而 §5.8 允许
        // HTTPS + mTLS 作为等效信任手段。所以这里显式区分：未配置 pin 时交给
        // sslConfiguration 里的 CA 校验（配置项在 requestL1Out 里已设）。
        if (config_.certificatePin.isEmpty()) return;
        if (hypervisor::DeviceIdentity::certificateMatchesPin(
                reply->sslConfiguration().peerCertificate(), config_.certificatePin))
            return;
        reply->setProperty("pinMismatch", true);
        reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        renewalPending_ = false;
        const QByteArray body = reply->readAll();
        const QNetworkReply::NetworkError error = reply->error();
        reply->deleteLater();
        if (reply->property("pinMismatch").toBool()) {
            lastError_ = QStringLiteral("certificate_pin_mismatch");
            emit renewalCompleted(false, lastError_, {});
            return;
        }
        if (error != QNetworkReply::NoError) {
            lastError_ = reply->errorString();
            emit renewalCompleted(false, lastError_, {});
            return;
        }
        const QJsonObject root = QJsonDocument::fromJson(body).object();
        const QByteArray pem =
            root.value(QStringLiteral("certificate_pem")).toString().toUtf8();
        QSslCertificate renewed;
        if (!validateCertificatePem(pem, &renewed)) {
            lastError_ = QStringLiteral("invalid_renewed_certificate");
            emit renewalCompleted(false, lastError_, {});
            return;
        }
        // 方案 §0.2-12：续期成功直接替换原证书（先备份 .bak）。
        // 旧实现写 .renewed 但启动时不读，重启会回退旧证书。
        const QString path = config_.certFile;
        if (path.isEmpty()) {
            lastError_ = QStringLiteral("cert_file_not_configured");
            emit renewalCompleted(false, lastError_, {});
            return;
        }
        if (QFile::exists(path))
            QFile::copy(path, path + QStringLiteral(".bak"));
        QSaveFile out(path);
        if (!out.open(QIODevice::WriteOnly)) {
            lastError_ = QStringLiteral("cannot_write_renewed_certificate");
            emit renewalCompleted(false, lastError_, {});
            return;
        }
        out.write(pem);
        out.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
        if (!out.commit()) {
            lastError_ = QStringLiteral("cannot_write_renewed_certificate");
            emit renewalCompleted(false, lastError_, {});
            return;
        }
        lastError_.clear();
        emit renewalCompleted(true, QString(), path);
    });
    return true;
}

void L1OutClient::request(const QJsonArray &metrics, const QString &locale,
                          const QString &requestId, int moduleId)
{
    if (!configured()) {
        emit completed({}, QStringLiteral("l1out not configured"), requestId);
        return;
    }
    // 回调必须能判断“这是哪次请求的响应”：切模块后旧响应要丢弃。
    const QString id = requestId.isEmpty() ? QUuid::createUuid().toString(QUuid::WithoutBraces)
                                           : requestId;
    // 按次指定的 moduleId 优先；否则用 Config 里的当前模块。
    const int effectiveModuleId = moduleId > 0 ? moduleId : config_.moduleId;
    QNetworkRequest request(config_.endpoint);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    configureSsl(request);

    QNetworkReply *reply =
        manager_->post(request, QJsonDocument(buildPayload(metrics, locale, id)).toJson(QJsonDocument::Compact));
    QTimer::singleShot(kTimeoutMs, reply, [reply] {
        if (reply->isRunning()) reply->abort();
    });
    connect(reply, &QNetworkReply::encrypted, this, [this, reply] {
        // §8.4 证书固定的语义：**配了 pin 才固定**。
        // DeviceIdentity::certificateMatchesPin() 现在对空 pin 返回 false（fail-closed），
        // 直接套用会让「只配 CA / 走 mTLS」的部署出不了端 —— 而 §5.8 允许
        // HTTPS + mTLS 作为等效信任手段。所以这里显式区分：未配置 pin 时交给
        // sslConfiguration 里的 CA 校验（配置项在 requestL1Out 里已设）。
        if (config_.certificatePin.isEmpty()) return;
        if (hypervisor::DeviceIdentity::certificateMatchesPin(
                reply->sslConfiguration().peerCertificate(), config_.certificatePin))
            return;
        reply->setProperty("pinMismatch", true);
        reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, id, effectiveModuleId] {
        const QByteArray body = reply->readAll();
        const QNetworkReply::NetworkError error = reply->error();
        reply->deleteLater();
        if (reply->property("pinMismatch").toBool()) {
            ++failures_;
            lastError_ = QStringLiteral("certificate_pin_mismatch");
            emit completed({}, lastError_, id);
            return;
        }
        if (error != QNetworkReply::NoError) {
            ++failures_;
            lastError_ = reply->errorString();
            emit completed({}, lastError_, id);
            return;
        }
        // 方案 §11.1：对端证书若已吊销，立刻按失败处理（请求结果作废）。
        if (security::TlsRevocation::isRevoked(reply->sslConfiguration().peerCertificate())) {
            ++failures_;
            lastError_ = QStringLiteral("certificate_revoked");
            emit completed({}, lastError_, id);
            return;
        }
        const QJsonObject root = QJsonDocument::fromJson(body).object();
        const QJsonArray items = root.value(QStringLiteral("items")).toArray();
        QVariantList out;
        for (const QJsonValue &value : items) {
            // 方案 §0.2-13「字段白名单」+ 不可信数组限条数：只采纳前 10 条，
            // 不让边/云返回一个超长数组把 UI/DB/未读计数打爆。
            if (out.size() >= kMaxApiItems) break;
            const QJsonObject item = itemOf(value, effectiveModuleId);
            const QString text = item.value(QStringLiteral("text")).toString();
            if (text.isEmpty()) continue;
            // 方案 §8.2/§8.4：边/云返回的是不可信自由文本，必须和本地建议一样过二次脱敏。
            QVariantMap row = item.toVariantMap();
            row.insert(QStringLiteral("text"), hypervisor::redactText(text));
            out.append(row);
        }
        if (out.isEmpty()) {
            ++failures_;
            lastError_ = QStringLiteral("empty advice");
            emit completed({}, lastError_, id);
            return;
        }
        failures_ = 0;
        lastError_.clear();
        emit completed(out, QString(), id);
    });
}
