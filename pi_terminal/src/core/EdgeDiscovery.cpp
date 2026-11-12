#include "core/EdgeDiscovery.h"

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
        emit changed();
        return;
    }
    QVariantMap entry{
        {QStringLiteral("name"), parsed->name},
        {QStringLiteral("host"), parsed->host},
        {QStringLiteral("address"), parsed->address},
        {QStringLiteral("port"), parsed->port},
        {QStringLiteral("ca"), parsed->caFingerprint},
    };
    for (auto it = parsed->txt.constBegin(); it != parsed->txt.constEnd(); ++it) {
        if (it.key() == QLatin1String("ca") || it.key() == QLatin1String("ca_fp")) continue;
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
        addEdge(QVariantMap{
            {QStringLiteral("name"), edge.value(QStringLiteral("name")).toString(QStringLiteral("static-edge"))},
            {QStringLiteral("host"), edge.value(QStringLiteral("host")).toString()},
            {QStringLiteral("address"), address},
            {QStringLiteral("port"), static_cast<quint16>(edge.value(QStringLiteral("port")).toInt(8883))},
            {QStringLiteral("ca"), ca},
            {QStringLiteral("static"), true},
        });
    }
}

void EdgeDiscovery::finish()
{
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
