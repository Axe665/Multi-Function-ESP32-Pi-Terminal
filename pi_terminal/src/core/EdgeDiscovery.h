#pragma once

#include <QMap>
#include <QObject>
#include <QString>
#include <QVariantList>

#include <optional>

class QProcess;

// 方案 §4.7：mDNS 只负责发现，不替代 NetworkGate。
// 发现后仍走 mTLS；TXT 的 CA 指纹必须与预置信任根比对，假边被拒。
class EdgeDiscovery : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available CONSTANT)
    Q_PROPERTY(bool scanning READ scanning NOTIFY changed)
    Q_PROPERTY(QVariantList edges READ edges NOTIFY changed)
    Q_PROPERTY(int rejected READ rejected NOTIFY changed)
    // 方案 §4.8：mDNS 不可用时发现页要能提示（而不是只显示"未发现"）。
    Q_PROPERTY(QString lastError READ lastError NOTIFY changed)
    // 方案 §4.8：mDNS 不可用时靠静态地址兜底；UI 要能看到文件是否存在。
    Q_PROPERTY(QString staticConfigPath READ staticConfigPath NOTIFY changed)
    Q_PROPERTY(bool staticConfigExists READ staticConfigExists NOTIFY changed)

public:
    struct EdgeService {
        QString name;
        QString host;
        QString address;
        // avahi-browse 解析出的 SRV 端口，即 MQTT 端口（默认 8883）。
        // 它不是模型 API 的 HTTPS 端口；对外条目另存 api_port（见下）。
        quint16 port = 0;
        QString caFingerprint;
        QMap<QString, QString> txt;
    };

    explicit EdgeDiscovery(QObject *parent = nullptr);
    ~EdgeDiscovery() override;

    bool available() const;
    bool scanning() const { return process_ != nullptr; }
    QVariantList edges() const { return edges_; }
    int rejected() const { return rejected_; }
    QString lastError() const { return lastError_; }
    QString staticConfigPath() const { return QStringLiteral("/etc/orange-pi-terminal/edge.json"); }
    bool staticConfigExists() const;

    // 预置信任根（sha256 hex，可带冒号）。空表示不信任任何边。
    void setTrustedFingerprint(const QString &fingerprint);
    QString trustedFingerprint() const { return trusted_; }

    Q_INVOKABLE void start();
    Q_INVOKABLE void stop();

    // 方案 §5.9：静态地址兜底。读 /etc/orange-pi-terminal/edge.json
    // （可用 ORPI_EDGE_STATIC_FILE 覆盖）；mDNS 不可用时仍能列出已配置的边。
    // 静态条目同样过 CA 指纹校验，不绕过信任根。
    void loadStaticEndpoints();

    // 纯函数：解析 `avahi-browse -rpt` 的 `=` 行；TXT 为逗号分隔的 k=v。
    static std::optional<EdgeService> parseResolvedLine(const QString &line);
    // 方案 §4.7/§5.9：发现条目同时暴露两个端口语义——
    //   port / mqtt_port = SRV 记录的 MQTT 端口（配对、MQTT 重连用）；
    //   api_port         = 模型 API 的 HTTPS 端口，TXT 提供 api_port 时优先，
    //                      否则回退 443。不能用 8883 拼 https://.../v1/model/trend：
    //                      advice 通道只放行 443/8443（见 docs §4.7）。
    static quint16 apiPortFromTxt(const QMap<QString, QString> &txt);
    // 规范化（去冒号/空白、小写）后比较。
    static bool fingerprintMatches(const QString &trusted, const QString &advertised);

signals:
    void changed();
    void discoveryFailed(const QString &reason);

private:
    void consumeLine(const QString &line);
    void addEdge(const QVariantMap &entry);
    void finish();

    QProcess *process_ = nullptr;
    QString trusted_;
    QVariantList edges_;
    int rejected_ = 0;
    QString lastError_;
};
