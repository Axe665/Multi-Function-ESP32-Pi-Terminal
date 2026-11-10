#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QVariantList>
#include <QUrl>

class QNetworkAccessManager;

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
    };

    explicit L1OutClient(QObject *parent = nullptr);

    void setConfig(const Config &config) { config_ = config; }
    bool configured() const { return config_.endpoint.isValid() && !config_.endpoint.isEmpty(); }
    Config config() const { return config_; }

    // 纯函数：便于断言载荷字段白名单。
    // requestId 为空时生成一个新的 UUIDv4；契约 required 含 request_id（§4.5）。
    static QJsonObject buildPayload(const QJsonArray &metrics, const QString &locale,
                                    const QString &requestId = {});

    // 方案 §0.2/§4.5：个性化关闭后只给本地建议，L1-out 也不出端。
    static bool allowed(bool configured, bool l1OutEnabled, bool personalizationEnabled)
    {
        return configured && l1OutEnabled && personalizationEnabled;
    }

    // 异步；无配置/网络失败都通过 completed(items=空, error) 回退到本地。
    void request(const QJsonArray &metrics, const QString &locale);

signals:
    void completed(const QVariantList &items, const QString &error);

private:
    QNetworkAccessManager *manager_ = nullptr;
    Config config_;
};
