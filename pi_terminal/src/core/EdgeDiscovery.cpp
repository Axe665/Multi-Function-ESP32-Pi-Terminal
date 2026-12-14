#include "core/EdgeDiscovery.h"

#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QProcess>
#include <QStandardPaths>
#include <QTimer>

namespace {
QString unescape(const QString &value)
{
    QString out = value;
    out.replace(QStringLiteral("\\\\"), QStringLiteral("\\"));
    out.replace(QStringLiteral("\\032"), QStringLiteral(" "));
    return out;
}
}  // namespace

EdgeDiscovery::EdgeDiscovery(QObject *parent) : QObject(parent) {}

EdgeDiscovery::~EdgeDiscovery()
{
    stop();
}

bool EdgeDiscovery::available() const
{
    return !QStandardPaths::findExecutable(QStringLiteral("avahi-browse")).isEmpty();
}

void EdgeDiscovery::setTrustedFingerprint(const QString &fingerprint)
{
    trusted_ = fingerprint;
}

bool EdgeDiscovery::fingerprintMatches(const QString &trusted, const QString &advertised)
{
    const auto normalize = [](const QString &value) {
        QString out;
        for (const QChar c : value) {
            if (c.isLetterOrNumber()) out.append(c.toLower());
        }
        return out;
    };
    const QString left = normalize(trusted);
    const QString right = normalize(advertised);
    return !left.isEmpty() && left == right;
}

quint16 EdgeDiscovery::apiPortFromTxt(const QMap<QString, QString> &txt)
{
    // 方案 §4.7：advice 只允许「局域网 HTTPS（边/云）」，端口只放行 443/8443。
    // TXT 里的 port（旧固件也有）与 SRV 记录都是 MQTT 端口（默认 8883），
    // 拿它拼 https://<ip>:8883/v1/model/trend 会被代理拒绝，所以 API 端口
    // 只认 TXT 显式的 api_port，边端没给就回退 443（不是 8883）。
    const QString raw = txt.value(QStringLiteral("api_port")).trimmed();
    bool ok = false;
    const uint value = raw.toUInt(&ok);
    if (ok && value > 0U && value <= 65535U) return static_cast<quint16>(value);
    return static_cast<quint16>(443);
}

std::optional<EdgeDiscovery::EdgeService> EdgeDiscovery::parseResolvedLine(const QString &line)
{
    // 格式：=;iface;proto;name;type;domain;host;address;port;"txt";flags
    if (!line.startsWith(QLatin1Char('='))) return std::nullopt;
    const QStringList fields = line.split(QLatin1Char(';'));
    if (fields.size() < 10) return std::nullopt;
    EdgeService service;
    service.name = unescape(fields.at(3));
    service.host = unescape(fields.at(6));
    service.address = fields.at(7);
    service.port = fields.at(8).toUShort();
    if (service.address.isEmpty() || service.port == 0) return std::nullopt;
    // avahi-browse -p 的 TXT 是空格分隔的 "k=v" "k2=v2"（不是逗号，
    // 旧实现按逗号切会把 ca_fp 连同后面的字段一起吞掉，指纹永远不匹配）。
    const QString txt = fields.at(9);
    static const QRegularExpression quoted(QStringLiteral("\"([^\"]*)\""));
    bool parsedAny = false;
    for (auto it = quoted.globalMatch(txt); it.hasNext();) {
        const QRegularExpressionMatch match = it.next();
        // 每个引号对里可能是单个 k=v（avahi -p 真实格式），
        // 也可能是逗号分隔的多条（历史测试/旧格式）。
        for (const QString &pair : match.captured(1).split(QLatin1Char(','))) {
            const int equals = pair.indexOf(QLatin1Char('='));
            if (equals <= 0) continue;
            service.txt.insert(unescape(pair.left(equals)), unescape(pair.mid(equals + 1)));
            parsedAny = true;
        }
    }
    if (!parsedAny) {
        // 兜底：兼容逗号分隔的历史格式。
        for (const QString &pair : txt.split(QLatin1Char(','))) {
            const int equals = pair.indexOf(QLatin1Char('='));
            if (equals <= 0) continue;
            service.txt.insert(unescape(pair.left(equals)), unescape(pair.mid(equals + 1)));
        }
    }
    // 方案附录 C 的 TXT 字段是 ca_fp；历史边固件用 ca，两种都接受。
    service.caFingerprint = service.txt.value(QStringLiteral("ca"));
    if (service.caFingerprint.isEmpty())
        service.caFingerprint = service.txt.value(QStringLiteral("ca_fp"));
    return service;
}

void EdgeDiscovery::start()
{
    if (process_) stop();
    edges_.clear();
    rejected_ = 0;
    lastError_.clear();
    // 方案 §5.9：静态地址兜底，mDNS 不可用时仍能列出已配置的边。
    loadStaticEndpoints();
    emit changed();
    if (!available()) {
        lastError_ = QStringLiteral("avahi-browse not installed");
        emit changed();
        emit discoveryFailed(lastError_);
        return;
    }
    process_ = new QProcess(this);
    process_->setProgram(QStringLiteral("avahi-browse"));
    // -r 解析、-p 可解析输出、-t 浏览结束即退出。
    process_->setArguments({QStringLiteral("-rpt"), QStringLiteral("_orpi-edge._tcp")});
    connect(process_, &QProcess::readyReadStandardOutput, this, [this] {
        while (process_ && process_->canReadLine()) {
            consumeLine(QString::fromUtf8(process_->readLine()).trimmed());
        }
    });
    connect(process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) {
        lastError_ = process_ ? process_->errorString() : QStringLiteral("avahi-browse failed");
        emit changed();
        emit discoveryFailed(lastError_);
        finish();
    });
    connect(process_, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this](int, QProcess::ExitStatus) { finish(); });
    process_->start();
    // 浏览最长 5 s；避免发现页卡住。
    QTimer::singleShot(5000, this, [this] {
        if (process_) process_->terminate();
    });
}

void EdgeDiscovery::consumeLine(const QString &line)
{
    const std::optional<EdgeService> parsed = parseResolvedLine(line);
    if (!parsed.has_value()) return;
    // 方案 §4.7：CA 指纹必须与预置信任根一致，假边计入 rejected、不加入列表。
    if (!fingerprintMatches(trusted_, parsed->caFingerprint)) {
        ++rejected_;
        // 现场界面只显示「未发现可见边」时，分不清是没广播、TXT 解析失败还是
        // CA 指纹被拒；把被拒条目的广播指纹与信任根打进日志便于排查。
        qWarning().noquote() << "EdgeDiscovery: rejected edge" << parsed->name
                             << "at" << parsed->address
                             << "advertised ca_fp=" << parsed->caFingerprint
                             << "trusted=" << trusted_;
        emit changed();
        return;
    }
    QVariantMap entry{
        {QStringLiteral("name"), parsed->name},
        {QStringLiteral("host"), parsed->host},
        {QStringLiteral("address"), parsed->address},
        // 方案 §4.7/§5.9：port 保留 SRV 的 MQTT 端口（EdgePairing.begin 用它配对），
        // 并额外暴露 mqtt_port / api_port。API 端点必须用 api_port，不能用 port——
        // 8883 是 MQTT，advice 的 HTTPS 只放行 443/8443。
        {QStringLiteral("port"), parsed->port},
        {QStringLiteral("mqtt_port"), parsed->port},
        {QStringLiteral("api_port"), apiPortFromTxt(parsed->txt)},
        {QStringLiteral("ca"), parsed->caFingerprint},
    };
    for (auto it = parsed->txt.constBegin(); it != parsed->txt.constEnd(); ++it) {
        if (it.key() == QLatin1String("ca") || it.key() == QLatin1String("ca_fp")) continue;
        // 端口字段已归一为上面的三种语义，不让 TXT 原值覆盖（历史固件在 TXT
        // 里也放了 port=8883/8443，覆盖回去会让消费方再次拿错端口）。
        if (it.key() == QLatin1String("port") || it.key() == QLatin1String("mqtt_port")
            || it.key() == QLatin1String("api_port"))
            continue;
        entry.insert(it.key(), it.value());
    }
    addEdge(entry);
}

void EdgeDiscovery::addEdge(const QVariantMap &entry)
{
    for (const QVariant &value : edges_) {
        const QVariantMap existing = value.toMap();
        if (existing.value(QStringLiteral("name")) == entry.value(QStringLiteral("name"))
            && existing.value(QStringLiteral("address")) == entry.value(QStringLiteral("address")))
            return;
    }
    edges_.append(entry);
    emit changed();
}

void EdgeDiscovery::loadStaticEndpoints()
{
    // 方案 §5.9：/etc/orange-pi-terminal/edge.json；环境变量可覆盖（测试/联调）。
    QString path = qEnvironmentVariable("ORPI_EDGE_STATIC_FILE").trimmed();
    if (path.isEmpty()) path = QStringLiteral("/etc/orange-pi-terminal/edge.json");
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) return;
    QJsonArray list = doc.object().value(QStringLiteral("edges")).toArray();
    if (list.isEmpty() && (doc.object().contains(QStringLiteral("address"))
                           || doc.object().contains(QStringLiteral("host"))))
        list.append(doc.object());
    for (const QJsonValue &value : list) {
        const QJsonObject edge = value.toObject();
        QString ca = edge.value(QStringLiteral("ca")).toString();
        if (ca.isEmpty()) ca = edge.value(QStringLiteral("ca_fp")).toString();
        if (!fingerprintMatches(trusted_, ca)) {
            ++rejected_;
            continue;
        }
        const QString address = edge.value(QStringLiteral("address")).toString();
        if (address.isEmpty()) continue;
        // 静态 edge.json 沿用同样语义：port 是 MQTT，HTTPS API 端口优先读
        // api_port，缺省 443（与 mDNS 条目保持一致，见头文件注释）。
        const quint16 mqttPort =
            static_cast<quint16>(edge.value(QStringLiteral("port")).toInt(8883));
        const int apiPortRaw = edge.value(QStringLiteral("api_port")).toInt(443);
        const quint16 apiPort = (apiPortRaw > 0 && apiPortRaw <= 65535)
            ? static_cast<quint16>(apiPortRaw)
            : static_cast<quint16>(443);
        addEdge(QVariantMap{
            {QStringLiteral("name"), edge.value(QStringLiteral("name")).toString(QStringLiteral("static-edge"))},
            {QStringLiteral("host"), edge.value(QStringLiteral("host")).toString()},
            {QStringLiteral("address"), address},
            {QStringLiteral("port"), mqttPort},
            {QStringLiteral("mqtt_port"), mqttPort},
            {QStringLiteral("api_port"), apiPort},
            {QStringLiteral("ca"), ca},
            {QStringLiteral("static"), true},
        });
    }
}

void EdgeDiscovery::finish()
{
    // 发现结束打一行诊断：列表为空或被拒时留下原因，现场排查不用重跑 GUI。
    if (edges_.isEmpty() || rejected_ > 0) {
        qWarning().noquote() << "EdgeDiscovery: finished edges=" << edges_.size()
                             << "rejected=" << rejected_
                             << "trusted=" << trusted_
                             << "error=" << lastError_;
    }
    if (process_) {
        process_->deleteLater();
        process_ = nullptr;
    }
    emit changed();
}

void EdgeDiscovery::stop()
{
    if (!process_) return;
    process_->disconnect(this);
    process_->kill();
    process_->waitForFinished(1000);
    process_->deleteLater();
    process_ = nullptr;
    emit changed();
}

bool EdgeDiscovery::staticConfigExists() const
{
    return QFileInfo::exists(staticConfigPath());
}
