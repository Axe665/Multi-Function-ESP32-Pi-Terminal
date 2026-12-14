// mtcli edge —— 无头板子的自动配对与状态查询。
//
// 自动配对（仅限展示机/内网）：
//   1. 读 /etc/orpi-demo/edge-endpoint 里的边地址；
//   2. 生成 EC P-256 私钥与 CSR（CN = device_id）；
//   3. 调边 8001 取 6 位配对码；
//   4. 调边 8444 /api/v1/pair/redeem 换证书；
//   5. 证书/私钥落到配置目录，并回写可用地址。
//
// 安全说明：边当前 admin_token=open，同网段任何设备都能取码。
// 这条路径只适用于内网演示机；生产必须给边加 token/认证。

#include "edge.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QSslCertificate>
#include <QSslKey>
#include <QSslConfiguration>
#include <QStandardPaths>
#include <QTextStream>
#include <QTemporaryDir>
#include <QTimer>

namespace mtcli {
namespace {

QTextStream err(stderr);
QTextStream out(stdout);

struct EdgeConfig {
    QString host = QStringLiteral("192.168.31.71");
    int pairPort = 8444;
    int modelPort = 8443;
    int mqttPort = 18883;
    QString deviceId = QStringLiteral("rock64-01");
    QString caPath;
};

QString configDir()
{
    const QString env = qEnvironmentVariable("MTCLI_EDGE_CONFIG");
    if (!env.isEmpty()) {
        const QFileInfo fi(env);
        return fi.isDir() ? fi.absoluteFilePath() : fi.absolutePath();
    }
    return QStringLiteral("/etc/orpi-demo");
}

QString configPath()
{
    return configDir() + QStringLiteral("/edge-endpoint");
}

EdgeConfig loadConfig()
{
    EdgeConfig cfg;
    QFile f(configPath());
    if (!f.open(QIODevice::ReadOnly))
        return cfg;
    while (!f.atEnd()) {
        const QString line = QString::fromUtf8(f.readLine()).trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        const QString key = line.left(eq).trimmed();
        const QString value = line.mid(eq + 1).trimmed();
        if (key == QLatin1String("edge_host")) cfg.host = value;
        else if (key == QLatin1String("pair_port")) cfg.pairPort = value.toInt();
        else if (key == QLatin1String("model_port")) cfg.modelPort = value.toInt();
        else if (key == QLatin1String("mqtt_port")) cfg.mqttPort = value.toInt();
        else if (key == QLatin1String("device_id")) cfg.deviceId = value;
        else if (key == QLatin1String("ca")) cfg.caPath = value;
    }
    if (cfg.caPath.isEmpty())
        cfg.caPath = configDir() + QStringLiteral("/edge-ca.crt");
    return cfg;
}

void saveConfig(const EdgeConfig &cfg)
{
    QDir().mkpath(configDir());
    QFile f(configPath());
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        err << QStringLiteral("无法写 %1\n").arg(configPath());
        return;
    }
    f.write(QStringLiteral(
                "# 由 mtcli edge autopair 生成；仅限展示机/内网。\n"
                "# 生产环境请给边启用 admin token，不要用无认证取码。\n"
                "edge_host=%1\npair_port=%2\nmodel_port=%3\nmqtt_port=%4\ndevice_id=%5\nca=%6\n")
                .arg(cfg.host).arg(cfg.pairPort).arg(cfg.modelPort)
                .arg(cfg.mqttPort).arg(cfg.deviceId).arg(cfg.caPath)
                .toUtf8());
}

QString certPath() { return configDir() + QStringLiteral("/device.crt"); }
QString keyPath() { return configDir() + QStringLiteral("/device.key"); }

bool runOpenSsl(const QString &program, const QStringList &args, QString *error)
{
    QProcess process;
    process.start(program, args);
    if (!process.waitForFinished(20000)) {
        if (error)
            *error = QStringLiteral("openssl 超时");
        return false;
    }
    if (process.exitCode() != 0) {
        if (error)
            *error = QString::fromLocal8Bit(process.readAllStandardError());
        return false;
    }
    return true;
}

bool makeCsr(const QString &cn, QString *csrOut, QString *error)
{
    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        if (error)
            *error = QStringLiteral("无法创建临时目录");
        return false;
    }
    const QString key = tmp.filePath(QStringLiteral("device.key"));
    const QString csr = tmp.filePath(QStringLiteral("device.csr"));
    if (!runOpenSsl(QStringLiteral("openssl"),
                    {QStringLiteral("ecparam"), QStringLiteral("-name"), QStringLiteral("prime256v1"),
                     QStringLiteral("-genkey"), QStringLiteral("-noout"), QStringLiteral("-out"), key}, error))
        return false;
    if (!runOpenSsl(QStringLiteral("openssl"),
                    {QStringLiteral("req"), QStringLiteral("-new"), QStringLiteral("-key"), key,
                     QStringLiteral("-subj"), QStringLiteral("/CN=%1").arg(cn),
                     QStringLiteral("-out"), csr}, error))
        return false;
    if (!runOpenSsl(QStringLiteral("openssl"),
                    {QStringLiteral("ec"), QStringLiteral("-in"), key, QStringLiteral("-out"), keyPath(),
                     QStringLiteral("-outform"), QStringLiteral("PEM")}, error))
        return false;
    QFile f(csr);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("读 CSR 失败");
        return false;
    }
    *csrOut = QString::fromUtf8(f.readAll());
    return true;
}

QJsonObject httpJson(const QUrl &url, const QByteArray &body, QSslConfiguration *ssl,
                     int timeoutMs, QString *error, int *statusCode)
{
    QNetworkAccessManager manager;
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (ssl)
        request.setSslConfiguration(*ssl);
    QNetworkReply *reply = body.isEmpty()
        ? manager.post(request, QByteArrayLiteral("{}"))
        : manager.post(request, body);
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(timeoutMs);
    loop.exec();
    if (!reply->isFinished()) {
        reply->abort();
        reply->deleteLater();
        if (error)
            *error = QStringLiteral("超时");
        return {};
    }
    const QByteArray data = reply->readAll();
    if (statusCode)
        *statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() != QNetworkReply::NoError) {
        if (error)
            *error = reply->errorString();
        reply->deleteLater();
        return {};
    }
    reply->deleteLater();
    return QJsonDocument::fromJson(data).object();
}

QSslConfiguration sslWithCa(const QString &caPath)
{
    QSslConfiguration ssl = QSslConfiguration::defaultConfiguration();
    const QList<QSslCertificate> cas = QSslCertificate::fromPath(caPath);
    if (!cas.isEmpty())
        ssl.setCaCertificates(cas);
    ssl.setPeerVerifyMode(QSslSocket::VerifyPeer);
    return ssl;
}

bool certDaysLeft(qint64 *days, QString *cn)
{
    const QList<QSslCertificate> certs = QSslCertificate::fromPath(certPath());
    if (certs.isEmpty())
        return false;
    const QSslCertificate &cert = certs.first();
    *days = QDateTime::currentDateTime().secsTo(cert.expiryDate()) / 86400;
    if (cn)
        *cn = cert.subjectInfo(QSslCertificate::CommonName).value(0);
    return true;
}

int doAutopair(const EdgeOptions &options, bool force)
{
    EdgeConfig cfg = loadConfig();
    if (!options.endpoint.isEmpty()) {
        const QUrl url(options.endpoint);
        if (!url.host().isEmpty())
            cfg.host = url.host();
        if (url.port() > 0)
            cfg.pairPort = url.port();
    }
    if (!options.deviceId.isEmpty())
        cfg.deviceId = options.deviceId;
    if (!options.caPath.isEmpty())
        cfg.caPath = options.caPath;
    if (cfg.caPath.isEmpty())
        cfg.caPath = configDir() + QStringLiteral("/edge-ca.crt");
    if (!QFileInfo::exists(cfg.caPath)) {
        err << QStringLiteral("缺少边 CA：%1（从边 data/ca/edge-ca.crt 拷贝）\n").arg(cfg.caPath);
        return 6;
    }

    qint64 days = -1;
    QString cn;
    const bool haveCert = certDaysLeft(&days, &cn);
    if (haveCert && !force && !options.force) {
        out << QStringLiteral("已配对：CN=%1 剩余 %2 天（--force 可强制重配）\n").arg(cn).arg(days);
        out.flush();
        return 0;
    }

    QString error;
    QString csr;
    if (!makeCsr(cfg.deviceId, &csr, &error)) {
        err << QStringLiteral("生成 CSR 失败：") << error << '\n';
        return 5;
    }

    // 取码：http://host:8001/api/v1/devices/<id>/pair（仅展示机允许无认证）
    const QUrl pairCodeUrl(QStringLiteral("http://%1:8001/api/v1/devices/%2/pair")
                               .arg(cfg.host, cfg.deviceId));
    const QJsonObject codeReply = httpJson(pairCodeUrl, QByteArrayLiteral("{}"), nullptr, 8000, &error, nullptr);
    const QString code = codeReply.value(QStringLiteral("code")).toString();
    if (code.isEmpty()) {
        err << QStringLiteral("取配对码失败：") << error << QStringLiteral("（边 API 需可访问，且仅展示机可无认证取码）\n");
        return 5;
    }

    // redeem：https://host:8444/api/v1/pair/redeem
    const QUrl redeemUrl(QStringLiteral("https://%1:%2/api/v1/pair/redeem").arg(cfg.host).arg(cfg.pairPort));
    QSslConfiguration ssl = sslWithCa(cfg.caPath);
    const QJsonObject body{
        {QStringLiteral("code"), code},
        {QStringLiteral("csr"), csr},
    };
    int status = 0;
    const QJsonObject redeemReply = httpJson(redeemUrl,
                                             QJsonDocument(body).toJson(QJsonDocument::Compact),
                                             &ssl, 15000, &error, &status);
    const QString certPem = redeemReply.value(QStringLiteral("cert_pem")).toString();
    if (certPem.isEmpty()) {
        err << QStringLiteral("redeem 失败（HTTP %1）：").arg(status) << error << '\n';
        return 5;
    }
    QDir().mkpath(configDir());
    QFile certFile(certPath());
    if (!certFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        err << QStringLiteral("无法写证书：") << certPath() << '\n';
        return 7;
    }
    certFile.write(certPem.toUtf8());
    certFile.close();
    saveConfig(cfg);
    out << QStringLiteral("配对成功：%1 → %2:%3，证书 %4\n")
               .arg(cfg.deviceId).arg(cfg.host).arg(cfg.pairPort).arg(certPath());
    out.flush();
    return 0;
}

}  // namespace

int edgeAutopair(const EdgeOptions &options)
{
    return doAutopair(options, options.force);
}

int edgeRenew(const EdgeOptions &options)
{
    EdgeConfig cfg = loadConfig();
    qint64 days = -1;
    if (!certDaysLeft(&days, nullptr)) {
        err << QStringLiteral("没有证书，先运行 mtcli edge autopair\n");
        return 6;
    }
    if (days > 30 && !options.force) {
        out << QStringLiteral("证书剩余 %1 天，未到续期窗口（--force 强制）\n").arg(days);
        out.flush();
        return 0;
    }
    QSslConfiguration ssl = sslWithCa(cfg.caPath);
    const QList<QSslCertificate> certs = QSslCertificate::fromPath(certPath());
    QFile keyFile(keyPath());
    if (certs.isEmpty() || !keyFile.open(QIODevice::ReadOnly)) {
        err << QStringLiteral("证书或私钥缺失\n");
        return 6;
    }
    ssl.setLocalCertificate(certs.first());
    ssl.setPrivateKey(QSslKey(keyFile.readAll(), QSsl::Ec));
    QString error;
    int status = 0;
    const QJsonObject reply = httpJson(
        QUrl(QStringLiteral("https://%1:8443/api/v1/devices/%2/renew").arg(cfg.host, cfg.deviceId)),
        QByteArrayLiteral("{}"), &ssl, 15000, &error, &status);
    const QString pem = reply.value(QStringLiteral("cert_pem")).toString();
    if (pem.isEmpty()) {
        err << QStringLiteral("续期失败（HTTP %1）：").arg(status) << error << '\n';
        return 5;
    }
    QFile certFile(certPath());
    if (certFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        certFile.write(pem.toUtf8());
        certFile.close();
    }
    out << QStringLiteral("续期成功\n");
    out.flush();
    return 0;
}

int edgeStatus()
{
    const EdgeConfig cfg = loadConfig();
    qint64 days = -1;
    QString cn;
    const bool haveCert = certDaysLeft(&days, &cn);
    out << QStringLiteral("配置    %1\n").arg(configPath());
    out << QStringLiteral("边      %1（pair %2 / model %3 / mqtt %4）\n")
               .arg(cfg.host).arg(cfg.pairPort).arg(cfg.modelPort).arg(cfg.mqttPort);
    out << QStringLiteral("设备 ID %1\n").arg(cfg.deviceId);
    if (haveCert)
        out << QStringLiteral("证书    CN=%1，剩余 %2 天，%3\n")
                   .arg(cn).arg(days).arg(days < 30 ? QStringLiteral("需要续期") : QStringLiteral("有效"));
    else
        out << QStringLiteral("证书    未配对（运行 mtcli edge autopair）\n");
    out.flush();
    return haveCert ? 0 : 6;
}

}  // namespace mtcli
