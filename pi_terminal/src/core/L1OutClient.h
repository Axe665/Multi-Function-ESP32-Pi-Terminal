#pragma once

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSslConfiguration>
#include <QString>
#include <QVariantList>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkRequest;
class QSslCertificate;

// 方案 §4.5 user-side 出端：只发 L1-out 脱敏趋势（mean/slope/z/n/window），
// 经本机 34007 advice 通道 → 边/云模型；不带 userId/subject/min/max。
// 未配置 endpoint 或调用方开关关闭时不出端，本地规则照常给建议。
class L1OutClient : public QObject {
    Q_OBJECT
public:
    struct Config {
        QUrl endpoint;
        QString caFile;
        QString certFile;
        QString keyFile;
        // 方案 §8.4：边证书 SHA256 固定（可带冒号）；空表示只校 CA。
        QString certificatePin;
        // api 来源的建议行要和本地建议一样带 module_id（QML 用它算未读/忽略）。
        // 调用方在 setConfig 时填入当前模块；request() 也可以按次覆盖。
        int moduleId = 0;
    };

    explicit L1OutClient(QObject *parent = nullptr);

    void setConfig(const Config &config) {
        config_ = config;
        invalidateSslCache();
        // 立刻装配一次 TLS 配置：把 QSslKey/QSslCertificate 的 OpenSSL
        // 初始化放在「还没有活跃模块连接」的时刻完成。放到第一次真正出端时
        // 才做，就会和模块数据链路的 SSL_read 撞在一起（见下方私有成员的注释）。
        if (configured()) (void)sslConfiguration();
    }
    bool configured() const { return config_.endpoint.isValid() && !config_.endpoint.isEmpty(); }
    QString certificatePin() const { return config_.certificatePin; }
    Config config() const { return config_; }

    // 纯函数：便于断言载荷字段白名单。
    // requestId 为空时生成一个新的 UUIDv4；契约 required 含 request_id（§4.5）。
    static QJsonObject buildPayload(const QJsonArray &metrics, const QString &locale,
                                    const QString &requestId = {});

    // v2.3：出网授权收敛成一个开关（安全 →「脱敏趋势上报」）。
    // 原实现还要求 personalizationEnabled，它与本开关是同一扇门上的两把锁——
    // 关任一个效果完全一样，只多了一层说不清的置灰。个性化概念对 daemon
    // 也不产生行为（HypervisorEngine::setPrivacy 只对 group_analytics 生效），
    // 所以这里不再看它。
    static bool allowed(bool configured, bool l1OutEnabled)
    {
        return configured && l1OutEnabled;
    }

    // 方案 §4.5 出端节流：相同指标不重复出端；否则至少间隔 minIntervalMs。
    static constexpr qint64 kMinIntervalMs = 5LL * 60 * 1000;
    static QByteArray payloadSignature(const QJsonArray &metrics);
    static bool throttled(qint64 nowMs, qint64 lastSentMs, const QByteArray &lastSignature,
                          const QByteArray &signature, qint64 minIntervalMs = kMinIntervalMs);

    // 方案 §0.2-12：设备证书到期检查。续期接口见下面 requestCertificateRenewal()，
    // 边侧契约已定（POST /v1/cert/renew），不再是「待边侧契约」。
    QDateTime certificateExpiry() const;
    // 方案 §11.1：证书吊销/握手失败可观测（端侧靠握手失败回退）。
    int consecutiveFailures() const { return failures_; }
    QString lastError() const { return lastError_; }

    // 方案 §0.2-12：证书续期。端侧契约（边侧按 mTLS 身份签发）：
    //   POST <endpoint>/v1/cert/renew
    //   {"schema":"orpi.edge.cert-renew.v1","current_certificate_sha256":"<hex>"}
    //   → {"certificate_pem":"-----BEGIN CERTIFICATE-----..."}
    // 成功时**直接替换** config_.certFile（0600），原文件先备份成 <certFile>.bak；
    // 旧实现的「写 <certFile>.renewed 等部署脚本加载」已废弃（启动时没人读它，
    // 重启会回退旧证书），对应的 renewedCertificatePath() 一并删除。
    // 返回 false 表示立即不可用（未配置/已在续期/当前证书不可读）。
    bool requestCertificateRenewal();
    static QJsonObject buildRenewalPayload(const QByteArray &currentCertificateSha256);
    static QUrl renewalUrl(const QUrl &endpoint);
    static bool validateCertificatePem(const QByteArray &pem, QSslCertificate *out = nullptr);
    // 自动续期调度：到期前 30 天内、当天未尝试过。
    static bool renewalDue(int daysLeft, const QString &lastAttemptIsoDate,
                           const QDate &today);
    static int daysUntil(const QDateTime &expiry, const QDateTime &now);

    // 异步；无配置/网络失败都通过 completed(items=空, error) 回退到本地。
    // requestId 由调用方指定时回显到 completed，用于丢弃过期响应（切模块）。
    // moduleId < 0 表示用 Config::moduleId，用于给 api 建议行补 module_id。
    void request(const QJsonArray &metrics, const QString &locale,
                 const QString &requestId = {}, int moduleId = -1);

signals:
    void completed(const QVariantList &items, const QString &error,
                   const QString &requestId);
    // 续期结果：ok 时 path 是**被替换的那个 certFile**（不是另存的新文件）；
    // 失败时 error 为原因码/网络错误。
    void renewalCompleted(bool ok, const QString &error, const QString &path);

private:
    void configureSsl(QNetworkRequest &request) const;
    // 缓存组装好的 QSslConfiguration（含 mTLS 客户端证书链与私钥）。
    // 为什么必须缓存：每次请求都重新读 PEM 并构造 QSslKey，会走
    // PEM_read_bio_PrivateKey → OpenSSL 3 的 decoder/provider 初始化路径；
    // 此时模块数据链路的 QSslSocket 往往正处在 SSL_read 里，两条连接在同一个
    // OpenSSL 运行时上互相踩状态，模块侧下一次读取直接抛
    // 0x0300007F "expecting an rsa key"（Pi 上 3/3 复现，见 term.log）。
    // 装配一次后复用，OpenSSL 只在首次请求时初始化一遍。
    QSslConfiguration sslConfiguration() const;
    void invalidateSslCache() { sslCacheKey_.clear(); cachedSsl_ = QSslConfiguration(); }

    QNetworkAccessManager *manager_ = nullptr;
    bool renewalPending_ = false;
    Config config_;
    int failures_ = 0;
    QString lastError_;
    mutable QSslConfiguration cachedSsl_;
    mutable QString sslCacheKey_;
};
