#include "core/EdgeDiscovery.h"

#include <QJsonObject>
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
    QString txt = fields.at(9);
    if (txt.startsWith(QLatin1Char('"')) && txt.endsWith(QLatin1Char('"')))
        txt = txt.mid(1, txt.size() - 2);
    for (const QString &pair : txt.split(QLatin1Char(','))) {
        const int equals = pair.indexOf(QLatin1Char('='));
        if (equals <= 0) continue;
        service.txt.insert(unescape(pair.left(equals)), unescape(pair.mid(equals + 1)));
    }
    service.caFingerprint = service.txt.value(QStringLiteral("ca"));
    return service;
}

void EdgeDiscovery::start()
{
    if (process_) stop();
    if (!available()) {
        emit discoveryFailed(QStringLiteral("avahi-browse not installed"));
        return;
    }
    edges_.clear();
    rejected_ = 0;
    emit changed();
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
        emit discoveryFailed(process_ ? process_->errorString()
                                      : QStringLiteral("avahi-browse failed"));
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
        if (it.key() == QLatin1String("ca")) continue;
        entry.insert(it.key(), it.value());
    }
    for (const QVariant &value : edges_) {
        const QVariantMap existing = value.toMap();
        if (existing.value(QStringLiteral("name")) == entry.value(QStringLiteral("name"))
            && existing.value(QStringLiteral("address")) == entry.value(QStringLiteral("address")))
            return;
    }
    edges_.append(entry);
    emit changed();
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
