// mtcli — 端边云终端的纯文本命令行。
//
// 设计见 ../DESIGN.md。本文件是入口与命令分发；输出/JSON/i18n 先内置，
// 后续按域拆到 src/cli/ 下。
//
// 约束：
//   - 只用 QtCore/QtNetwork，不碰 QML/Quick/Widgets；
//   - stdout 给人/机器读，stderr 给日志与错误；
//   - 退出码：0 成功，2 用法错误，4 daemon 不可用，5 鉴权失败，6 数据不存在，
//     7 冲突/忙碌，8 协议不兼容。

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QDateTime>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QSettings>
#include <QStandardPaths>
#include <QTextStream>
#include <QProcess>
#include <QRegularExpression>
#include <QHash>
#include <cstdio>
#include <iostream>
#include <unistd.h>

#include "hypervisor/HypervisorIpc.h"
#include "hypervisor/HypervisorIdentity.h"
#include "demo.h"

namespace {

// ---------- 全局状态 ----------
bool gJson = false;
bool gPlain = false;
bool gColor = false;
bool gOffline = false;
QString gLang = QStringLiteral("zh");
int gWidth = 80;
QString gSocketOverride;
QString gDataRoot;
QString gStateDir;
bool gYes = false;

QTextStream out(stdout);
QTextStream err(stderr);

QString tr_(const char *zh, const char *en)
{
    return gLang == QLatin1String("en") ? QString::fromUtf8(en) : QString::fromUtf8(zh);
}

bool isTty(FILE *f) { return ::isatty(fileno(f)) != 0; }

QString ansi(const QString &text, const char *code)
{
    if (!gColor)
        return text;
    return QStringLiteral("\x1b[%1m%2\x1b[0m").arg(QString::fromLatin1(code), text);
}

// ---------- 路径 ----------
QString configDir()
{
    const QString root = gDataRoot.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
        : gDataRoot;
    return root + QStringLiteral("/ModularTerminal/OrangePiTerminal");
}

QString stateDir()
{
    const QString root = gDataRoot.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
        : gDataRoot;
    return root + QStringLiteral("/ModularTerminal/OrangePiTerminal");
}

QString socketPath()
{
    if (!gSocketOverride.isEmpty())
        return gSocketOverride;
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (!runtime.isEmpty())
        return runtime + QStringLiteral("/mt-hypervisor/hypervisor.sock");
    return QStringLiteral("/tmp/mt-hypervisor-%1.sock").arg(static_cast<qint64>(::getuid()));
}

QString stateDirPath()
{
    if (!gStateDir.isEmpty())
        return gStateDir;
    if (!qEnvironmentVariable("MTCLI_STATE_DIR").isEmpty())
        return qEnvironmentVariable("MTCLI_STATE_DIR");
    if (!gDataRoot.isEmpty())
        return gDataRoot;
    return hypervisor::DeviceIdentity::defaultStateDir();
}

QString currentUserId()
{
    if (!qEnvironmentVariable("MTCLI_USER").isEmpty())
        return qEnvironmentVariable("MTCLI_USER");
    QFile f(configDir() + QStringLiteral("/users.json"));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    const QJsonArray users = QJsonDocument::fromJson(f.readAll()).object()
                                 .value(QStringLiteral("users")).toArray();
    for (const QJsonValue &v : users) {
        const QJsonObject u = v.toObject();
        if (!u.value(QStringLiteral("disabled")).toBool())
            return u.value(QStringLiteral("userId")).toString();
    }
    return {};
}

// ---------- IPC ----------
struct IpcReply {
    bool ok = false;
    QString code;
    QString message;
    QJsonObject result;
};

bool ipcConnect(QLocalSocket &sock, IpcReply &reply, int timeoutMs)
{
    sock.connectToServer(socketPath());
    if (!sock.waitForConnected(timeoutMs)) {
        reply.code = QStringLiteral("E_NO_DAEMON");
        reply.message = tr_("连不上 mt-hypervisor（socket 不存在或权限不足）",
                            "cannot reach mt-hypervisor (socket missing or permission denied)");
        return false;
    }
    return true;
}

// 在**同一条连接**上发请求：hello 建立的会话是 per-connection 的，
// 拆成两次 ipcCall 会得到 NO_SESSION。
IpcReply ipcCallOn(QLocalSocket &sock, const QString &method,
                   const QJsonObject &params = {}, int timeoutMs = 3000)
{
    IpcReply reply;
    const QJsonObject request = hypervisor::ipc::request(hypervisor::ipc::newId(), method, params);
    const QByteArray frame = hypervisor::ipc::encode(request);
    sock.write(frame);
    if (!sock.waitForBytesWritten(timeoutMs)) {
        reply.code = QStringLiteral("E_IPC");
        reply.message = tr_("发送请求超时", "write timeout");
        return reply;
    }
    QByteArray recvFrame;
    for (;;) {
        if (sock.bytesAvailable() <= 0 && !sock.waitForReadyRead(timeoutMs)) {
            reply.code = QStringLiteral("E_IPC");
            reply.message = tr_("等待响应超时", "read timeout");
            return reply;
        }
        recvFrame.append(sock.readAll());
        if (recvFrame.size() < 4)
            continue;
        const quint32 declared = (static_cast<quint8>(recvFrame[0]))
            | (static_cast<quint8>(recvFrame[1]) << 8)
            | (static_cast<quint8>(recvFrame[2]) << 16)
            | (static_cast<quint8>(recvFrame[3]) << 24);
        if (declared == 0 || declared > static_cast<quint32>(hypervisor::ipc::kMaxFrameBytes)) {
            reply.code = QStringLiteral("E_PROTOCOL");
            reply.message = tr_("响应帧长度异常", "invalid frame length");
            return reply;
        }
        if (recvFrame.size() >= static_cast<int>(declared) + 4)
            break;
    }
    QString decodeError;
    const QJsonObject response = hypervisor::ipc::decode(recvFrame, &decodeError);
    if (response.isEmpty()) {
        reply.code = QStringLiteral("E_PROTOCOL");
        reply.message = decodeError;
        return reply;
    }
    reply.ok = response.value(QStringLiteral("ok")).toBool();
    if (reply.ok) {
        reply.result = response.value(QStringLiteral("result")).toObject();
    } else {
        const QJsonObject error = response.value(QStringLiteral("error")).toObject();
        reply.code = error.value(QStringLiteral("code")).toString();
        reply.message = error.value(QStringLiteral("message")).toString();
    }
    return reply;
}

IpcReply ipcCall(const QString &method, const QJsonObject &params = {}, int timeoutMs = 3000)
{
    IpcReply reply;
    QLocalSocket sock;
    if (!ipcConnect(sock, reply, timeoutMs))
        return reply;
    return ipcCallOn(sock, method, params, timeoutMs);
}

// ---------- 会话 ----------
IpcReply helloCall(QLocalSocket &sock, const QString &userId, QString *error = nullptr)
{
    hypervisor::DeviceIdentity identity;
    QString loadError;
    if (!identity.loadOrCreate(stateDirPath(), &loadError)) {
        if (error)
            *error = tr_("读不到设备身份：", "cannot load device identity: ") + loadError;
        IpcReply r;
        r.code = QStringLiteral("E_IDENTITY");
        r.message = loadError;
        return r;
    }
    const QByteArray key = hypervisor::DeviceIdentity::readDeviceKeyFile(
        identity.deviceKeyPath(), &loadError);
    if (key.isEmpty()) {
        if (error)
            *error = loadError;
        IpcReply r;
        r.code = QStringLiteral("E_IDENTITY");
        r.message = loadError;
        return r;
    }
    const QString session = QStringLiteral("mtcli-%1-%2")
        .arg(static_cast<qint64>(::getpid()))
        .arg(QDateTime::currentMSecsSinceEpoch());
    const qint64 exp = QDateTime::currentMSecsSinceEpoch() + 3600LL * 1000;
    const QString sig = hypervisor::DeviceIdentity::signHello(key, session, userId, exp);
    const QJsonObject params{
        {QStringLiteral("uid"), userId},
        {QStringLiteral("user_id"), userId},
        {QStringLiteral("session"), session},
        {QStringLiteral("exp"), static_cast<double>(exp)},
        {QStringLiteral("sig"), sig},
        {QStringLiteral("protocol_versions"), QJsonArray{1}},
        {QStringLiteral("locale"), gLang == QLatin1String("zh") ? QStringLiteral("zh_CN") : QStringLiteral("en_US")},
    };
    return ipcCallOn(sock, QStringLiteral("hello"), params);
}

IpcReply callWithSession(const QString &method, const QJsonObject &params = {})
{
    IpcReply err;
    QLocalSocket sock;
    if (!ipcConnect(sock, err, 3000))
        return err;
    const QString uid = currentUserId();
    if (uid.isEmpty()) {
        err.code = QStringLiteral("E_NO_USER");
        err.message = tr_("找不到可用用户（在 GUI 里建账户，或设 MTCLI_USER）",
                          "no available user (create one in the GUI, or set MTCLI_USER)");
        return err;
    }
    const IpcReply hello = helloCall(sock, uid);
    if (!hello.ok)
        return hello;
    return ipcCallOn(sock, method, params);
}

// ---------- 输出 ----------
void emitJson(const QString &command, const QJsonObject &data)
{
    const QJsonObject root{
        {QStringLiteral("schema"), QStringLiteral("mtcli.v1")},
        {QStringLiteral("command"), command},
        {QStringLiteral("data"), data},
    };
    out << QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
    out.flush();
}

void emitKeyValues(const QList<QPair<QString, QString>> &rows)
{
    int width = 0;
    for (const auto &row : rows)
        width = qMax(width, row.first.size());
    for (const auto &row : rows)
        out << row.first.leftJustified(width) << QStringLiteral("  ") << row.second << '\n';
    out.flush();
}

void emitTable(const QStringList &headers, const QList<QStringList> &rows)
{
    QList<int> widths;
    for (const QString &h : headers)
        widths.append(h.size());
    for (const QStringList &row : rows)
        for (int i = 0; i < row.size() && i < widths.size(); ++i)
            widths[i] = qMax(widths[i], row.at(i).size());

    const QString sep = gPlain ? QStringLiteral("-+-") : QStringLiteral("─┼─");
    Q_UNUSED(gWidth);
    const QString bar = gPlain ? QStringLiteral("-") : QStringLiteral("─");

    auto line = [&](const QStringList &cells) {
        QStringList parts;
        for (int i = 0; i < cells.size(); ++i)
            parts << cells.at(i).leftJustified(widths.at(i));
        out << parts.join(QStringLiteral(" │ ")) << '\n';
    };
    QStringList colored = headers;
    for (QString &h : colored)
        h = ansi(h, "1;36");
    line(colored);
    QStringList dashes;
    for (int w : widths)
        dashes << QString(w, bar.at(0));
    out << QStringLiteral("─") << dashes.join(sep) << QStringLiteral("─") << '\n';
    for (const QStringList &row : rows)
        line(row);
    out.flush();
}

[[maybe_unused]] QString sparkline(const QList<double> &values)
{
    if (values.isEmpty())
        return {};
    const QString glyphs = QStringLiteral("▁▂▃▄▅▆▇█");
    double lo = values.first(), hi = values.first();
    for (double v : values) {
        lo = qMin(lo, v);
        hi = qMax(hi, v);
    }
    QString result;
    for (double v : values) {
        if (hi <= lo) {
            result += glyphs.at(3);
            continue;
        }
        const int idx = qBound(0, static_cast<int>((v - lo) / (hi - lo) * (glyphs.size() - 1)), glyphs.size() - 1);
        result += glyphs.at(idx);
    }
    return result;
}

// ---------- settings ----------
QString settingsPath()
{
    return configDir() + QStringLiteral("/OrangePiTerminal.conf");
}

// ---------- 命令 ----------
int cmdSystem(const QStringList &args)
{
    if (args.isEmpty() || args.first() == QLatin1String("status")) {
        const IpcReply health = ipcCall(QStringLiteral("health"));
        if (!health.ok) {
            if (gJson) {
                emitJson(QStringLiteral("system.status"),
                         QJsonObject{{QStringLiteral("daemon"), QStringLiteral("down")},
                                     {QStringLiteral("error"), health.message}});
            } else {
                err << tr_("mt-hypervisor 未运行：", "mt-hypervisor is not running: ") << health.message << '\n';
            }
            return 4;
        }
        const QJsonObject r = health.result;
        if (gJson) {
            emitJson(QStringLiteral("system.status"), r);
            return 0;
        }
        QList<QPair<QString, QString>> rows{
            {tr_("daemon", "daemon"), tr_("在线", "online")},
            {tr_("协议版本", "protocol"), QString::number(r.value(QStringLiteral("protocol")).toInt())},
            {tr_("运行时长", "uptime"), QString::number(r.value(QStringLiteral("uptime_ms")).toDouble() / 1000.0, 'f', 0) + QStringLiteral(" s")},
            {tr_("匿名 k", "anonymity k"), QString::number(r.value(QStringLiteral("agg_k")).toInt())},
            {tr_("outbox 待发", "outbox pending"), QString::number(r.value(QStringLiteral("outbox_pending")).toInt())},
            {tr_("outbox 已发", "outbox sent"), QString::number(r.value(QStringLiteral("outbox_sent")).toInt())},
            {tr_("outbox 失败", "outbox failed"), QString::number(r.value(QStringLiteral("outbox_failed")).toInt())},
        };
        const QJsonObject mqtt = r.value(QStringLiteral("outbox_mqtt")).toObject();
        rows.append({tr_("MQTT", "MQTT"),
                     mqtt.value(QStringLiteral("ready")).toBool() ? tr_("就绪", "ready") : tr_("未就绪", "not ready")});
        emitKeyValues(rows);
        return 0;
    }
    if (args.first() == QLatin1String("doctor")) {
        struct Check { QString name; bool ok; QString detail; };
        QList<Check> checks;
        checks.append({tr_("socket", "socket"), QFileInfo::exists(socketPath()), socketPath()});
        checks.append({tr_("配置目录", "config dir"), QFileInfo::exists(configDir()), configDir()});
        checks.append({tr_("用户注册表", "users.json"), QFileInfo::exists(configDir() + QStringLiteral("/users.json")),
                       configDir() + QStringLiteral("/users.json")});
        checks.append({tr_("analytics.db", "analytics.db"),
                       QFileInfo::exists(stateDir() + QStringLiteral("/analytics.db")),
                       stateDir() + QStringLiteral("/analytics.db")});
        int failed = 0;
        for (const Check &c : checks) {
            if (!c.ok)
                ++failed;
            out << (c.ok ? QStringLiteral("[ok]  ") : QStringLiteral("[fail]")) << ' ' << c.name
                << QStringLiteral("  ") << c.detail << '\n';
        }
        out.flush();
        return failed == 0 ? 0 : 4;
    }
    if (args.first() == QLatin1String("version")) {
        if (gJson) {
            emitJson(QStringLiteral("system.version"),
                     QJsonObject{{QStringLiteral("version"), QStringLiteral("0.1.0")},
                                 {QStringLiteral("protocol"), hypervisor::ipc::kProtocolVersion}});
        } else {
            out << QStringLiteral("mtcli 0.1.0") << '\n';
            out.flush();
        }
        return 0;
    }
    err << tr_("未知的 system 子命令：", "unknown system subcommand: ") << args.first() << '\n';
    return 2;
}

int cmdDiag(const QStringList &args)
{
    if (args.isEmpty() || args.first() == QLatin1String("ping")) {
        const IpcReply reply = ipcCall(QStringLiteral("health"));
        if (!reply.ok) {
            err << reply.message << '\n';
            return 4;
        }
        if (gJson) {
            emitJson(QStringLiteral("diag.ping"), QJsonObject{{QStringLiteral("ok"), true}});
        } else {
            out << tr_("IPC 正常", "IPC ok") << '\n';
            out.flush();
        }
        return 0;
    }
    if (args.first() == QLatin1String("ipc")) {
        const IpcReply reply = ipcCall(QStringLiteral("health"));
        if (gJson) {
            emitJson(QStringLiteral("diag.ipc"), reply.result);
        } else {
            out << tr_("socket：", "socket: ") << socketPath() << '\n';
            out << tr_("方法：hello record advice.req advice.night advice.history "
                       "report.now privacy.set privacy.delete db.grant health",
                       "methods: hello record advice.req advice.night advice.history "
                       "report.now privacy.set privacy.delete db.grant health")
                << '\n';
            out.flush();
        }
        return reply.ok ? 0 : 4;
    }
    err << tr_("未知的 diag 子命令：", "unknown diag subcommand: ") << args.first() << '\n';
    return 2;
}

int cmdSettings(const QStringList &args)
{
    QSettings settings(settingsPath(), QSettings::IniFormat);
    if (args.isEmpty() || args.first() == QLatin1String("list")) {
        const QString prefix = args.size() > 1 ? args.at(1) : QString();
        const QStringList keys = settings.allKeys();
        if (gJson) {
            QJsonObject obj;
            for (const QString &key : keys) {
                if (!prefix.isEmpty() && !key.startsWith(prefix))
                    continue;
                obj.insert(key, QJsonValue(settings.value(key).toString()));
            }
            emitJson(QStringLiteral("settings.list"), obj);
        } else {
            for (const QString &key : keys) {
                if (!prefix.isEmpty() && !key.startsWith(prefix))
                    continue;
                out << key << QStringLiteral(" = ") << settings.value(key).toString() << '\n';
            }
            out.flush();
        }
        return 0;
    }
    if (args.first() == QLatin1String("get") && args.size() >= 2) {
        const QString key = args.at(1);
        if (!settings.contains(key)) {
            err << tr_("键不存在：", "key not found: ") << key << '\n';
            return 6;
        }
        if (gJson) {
            emitJson(QStringLiteral("settings.get"), QJsonObject{{key, settings.value(key).toString()}});
        } else {
            out << settings.value(key).toString() << '\n';
            out.flush();
        }
        return 0;
    }
    if (args.first() == QLatin1String("set") && args.size() >= 3) {
        settings.setValue(args.at(1), args.at(2));
        settings.sync();
        if (settings.status() != QSettings::NoError) {
            err << tr_("写入设置失败", "failed to write settings") << '\n';
            return 7;
        }
        return 0;
    }
    err << tr_("用法：mtcli settings list|get <key>|set <key> <value>",
               "usage: mtcli settings list|get <key>|set <key> <value>") << '\n';
    return 2;
}

int cmdPrivacy(const QStringList &args)
{
    // 当前用户：--user 或 users.json 里第一个可用账户
    QString userId = qEnvironmentVariable("MTCLI_USER");
    if (userId.isEmpty()) {
        QFile f(configDir() + QStringLiteral("/users.json"));
        if (f.open(QIODevice::ReadOnly)) {
            const QJsonArray users = QJsonDocument::fromJson(f.readAll()).object()
                                         .value(QStringLiteral("users")).toArray();
            for (const QJsonValue &v : users) {
                const QJsonObject u = v.toObject();
                if (!u.value(QStringLiteral("disabled")).toBool()) {
                    userId = u.value(QStringLiteral("userId")).toString();
                    break;
                }
            }
        }
    }
    if (userId.isEmpty()) {
        err << tr_("找不到可用用户（先运行 user add 或在 GUI 里建账户）",
                   "no available user (run 'mtcli user add' or create one in the GUI)") << '\n';
        return 6;
    }
    const QString path = configDir() + QStringLiteral("/users/") + userId + QStringLiteral("/privacy.ini");
    QSettings privacy(path, QSettings::IniFormat);
    if (args.isEmpty() || args.first() == QLatin1String("get")) {
        const QJsonObject obj{
            {QStringLiteral("personalization"), privacy.value(QStringLiteral("privacy/personalization"), true).toBool()},
            {QStringLiteral("group_analytics"), privacy.value(QStringLiteral("privacy/group_analytics"), false).toBool()},
            {QStringLiteral("l1_out"), privacy.value(QStringLiteral("privacy/l1_out"), true).toBool()},
        };
        if (gJson) {
            emitJson(QStringLiteral("privacy.get"), obj);
        } else {
            emitKeyValues({
                {QStringLiteral("personalization"), obj.value(QStringLiteral("personalization")).toBool() ? tr_("开", "on") : tr_("关", "off")},
                {QStringLiteral("group_analytics"), obj.value(QStringLiteral("group_analytics")).toBool() ? tr_("开", "on") : tr_("关", "off")},
                {QStringLiteral("l1_out"), obj.value(QStringLiteral("l1_out")).toBool() ? tr_("开", "on") : tr_("关", "off")},
            });
        }
        return 0;
    }
    if (args.first() == QLatin1String("set") && args.size() >= 3) {
        static const QHash<QString, QString> keys{
            {QStringLiteral("personalization"), QStringLiteral("privacy/personalization")},
            {QStringLiteral("group-analytics"), QStringLiteral("privacy/group_analytics")},
            {QStringLiteral("l1-out"), QStringLiteral("privacy/l1_out")},
        };
        const QString key = keys.value(args.at(1));
        if (key.isEmpty()) {
            err << tr_("未知开关：", "unknown switch: ") << args.at(1) << '\n';
            return 2;
        }
        privacy.setValue(key, args.at(2) == QLatin1String("on"));
        privacy.sync();
        return privacy.status() == QSettings::NoError ? 0 : 7;
    }
    if (args.first() == QLatin1String("delete")) {
        if (!gYes) {
            err << tr_("会删除分析数据，确认请加 --yes", "this deletes analytics data; pass --yes") << '\n';
            return 2;
        }
        const IpcReply reply = callWithSession(QStringLiteral("privacy.delete"));
        if (!reply.ok) {
            err << reply.message << '\n';
            return 5;
        }
        return 0;
    }
    err << tr_("用法：mtcli privacy get|set <k> <on|off>|delete --yes",
               "usage: mtcli privacy get|set <k> <on|off>|delete --yes") << '\n';
    return 2;
}

int cmdNetwork(const QStringList &args)
{
    Q_UNUSED(args);
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    QString policy = QStringLiteral("/run/orpi-net-proxy/policy.json");
    if (!runtime.isEmpty())
        policy = runtime + QStringLiteral("/orange-pi-net-policy.json");
    QFile f(policy);
    if (!f.open(QIODevice::ReadOnly)) {
        err << tr_("读不到网络策略：", "cannot read network policy: ") << policy << '\n';
        return 6;
    }
    const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
    const QJsonArray channels = root.value(QStringLiteral("channels")).toArray();
    if (gJson) {
        emitJson(QStringLiteral("network.permissions"), root);
        return 0;
    }
    out << tr_("通道", "channel") << QStringLiteral("  ") << tr_("放行", "allowed") << '\n';
    for (const QJsonValue &v : channels) {
        const QJsonObject c = v.toObject();
        out << c.value(QStringLiteral("name")).toString().leftJustified(10)
            << (c.value(QStringLiteral("allowed")).toBool() ? tr_("是", "yes") : tr_("否", "no")) << '\n';
    }
    out.flush();
    return 0;
}

int cmdModule(const QStringList &args)
{
    // 模块清单：安装目录优先，开发树回退。
#ifdef MTCLI_MODULES_DIR
    const QString devModules = QString::fromUtf8(MTCLI_MODULES_DIR);
#else
    const QString devModules;
#endif
    QStringList roots{
        QStringLiteral("/usr/lib/orange-pi-terminal/modules"),
        devModules,
        QDir::currentPath() + QStringLiteral("/modules"),
    };
    QList<QJsonObject> manifests;
    for (const QString &root : roots) {
        QDir dir(root);
        if (!dir.exists())
            continue;
        for (const QString &entry : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            QFile f(dir.filePath(entry + QStringLiteral("/manifest.json")));
            if (f.open(QIODevice::ReadOnly))
                manifests.append(QJsonDocument::fromJson(f.readAll()).object());
        }
        if (!manifests.isEmpty())
            break;
    }
    if (manifests.isEmpty()) {
        err << tr_("找不到模块清单（/usr/lib/orange-pi-terminal/modules）",
                   "module manifests not found (/usr/lib/orange-pi-terminal/modules)") << '\n';
        return 6;
    }
    if (args.isEmpty() || args.first() == QLatin1String("list")) {
        if (gJson) {
            QJsonArray arr;
            for (const QJsonObject &m : manifests)
                arr.append(m);
            emitJson(QStringLiteral("module.list"), QJsonObject{{QStringLiteral("modules"), arr}});
            return 0;
        }
        QStringList headers{tr_("id", "id"), tr_("名称", "name"), tr_("版本", "version")};
        QList<QStringList> rows;
        for (const QJsonObject &m : manifests) {
            rows.append({m.value(QStringLiteral("module_id")).toString().isEmpty() ? m.value(QStringLiteral("id")).toString() : m.value(QStringLiteral("module_id")).toString(),
                         m.value(QStringLiteral("name")).toString(),
                         m.value(QStringLiteral("version")).toString()});
        }
        emitTable(headers, rows);
        return 0;
    }
    if (args.first() == QLatin1String("show") && args.size() >= 2) {
        const QString id = args.at(1);
        for (const QJsonObject &m : manifests) {
            const QString moduleId = m.value(QStringLiteral("module_id")).toString().isEmpty()
                ? m.value(QStringLiteral("id")).toString()
                : m.value(QStringLiteral("module_id")).toString();
            if (moduleId == id) {
                if (gJson) {
                    emitJson(QStringLiteral("module.show"), m);
                } else {
                    for (auto it = m.begin(); it != m.end(); ++it)
                        out << it.key() << QStringLiteral(" = ")
                            << QString::fromUtf8(QJsonDocument(it.value().toObject()).toJson(QJsonDocument::Compact))
                            << '\n';
                    out.flush();
                }
                return 0;
            }
        }
        err << tr_("没有这个模块：", "no such module: ") << id << '\n';
        return 6;
    }
    err << tr_("用法：mtcli module list|show <id>", "usage: mtcli module list|show <id>") << '\n';
    return 2;
}

int cmdDemo(const QStringList &args)
{
    mtcli::DemoOptions options;
    QString verb = QStringLiteral("status");
    for (int i = 0; i < args.size(); ++i) {
        const QString a = args.at(i);
        if (a == QLatin1String("--pace") && i + 1 < args.size()) { options.pace = args.at(++i); continue; }
        if (a == QLatin1String("--users") && i + 1 < args.size()) { options.users = args.at(++i).toInt(); continue; }
        if (a == QLatin1String("--pin") && i + 1 < args.size()) { options.pin = args.at(++i); continue; }
        if (a == QLatin1String("--force")) { options.force = true; continue; }
        if (!a.startsWith(QLatin1String("--")))
            verb = a;
    }
    if (verb == QLatin1String("serve"))
        return mtcli::demoServe(options);
    if (verb == QLatin1String("status"))
        return mtcli::demoStatus();
    if (verb == QLatin1String("start")) {
        const int rc = QProcess::execute(QStringLiteral("systemctl"),
                                         {QStringLiteral("start"), QStringLiteral("orpi-demo.service")});
        if (rc != 0)
            err << tr_("启动失败：先安装 orpi-demo.service（见 mtcli/README.md）",
                       "start failed: install orpi-demo.service first (see mtcli/README.md)") << '\n';
        return rc == 0 ? 0 : 7;
    }
    if (verb == QLatin1String("stop")) {
        const int rc = QProcess::execute(QStringLiteral("systemctl"),
                                         {QStringLiteral("stop"), QStringLiteral("orpi-demo.service")});
        return rc == 0 ? 0 : 7;
    }
    err << tr_("用法：mtcli demo serve|status|start|stop [--pace real|fast] [--users N] [--pin PIN] [--force]",
               "usage: mtcli demo serve|status|start|stop [--pace real|fast] [--users N] [--pin PIN] [--force]") << '\n';
    return 2;
}

int cmdUser(const QStringList &args)
{
    QFile f(configDir() + QStringLiteral("/users.json"));
    if (!f.open(QIODevice::ReadOnly)) {
        err << tr_("读不到用户注册表：", "cannot read users.json: ") << f.fileName() << '\n';
        return 6;
    }
    const QJsonArray users = QJsonDocument::fromJson(f.readAll()).object()
                                 .value(QStringLiteral("users")).toArray();
    if (args.isEmpty() || args.first() == QLatin1String("list")) {
        if (gJson) {
            emitJson(QStringLiteral("user.list"), QJsonObject{{QStringLiteral("users"), users}});
            return 0;
        }
        QStringList headers{tr_("id", "id"), tr_("名称", "name"), tr_("管理员", "admin"), tr_("状态", "state")};
        QList<QStringList> rows;
        for (const QJsonValue &v : users) {
            const QJsonObject u = v.toObject();
            rows.append({
                u.value(QStringLiteral("userId")).toString(),
                u.value(QStringLiteral("displayName")).toString(),
                u.value(QStringLiteral("admin")).toBool() ? tr_("是", "yes") : tr_("否", "no"),
                u.value(QStringLiteral("disabled")).toBool() ? tr_("已禁用", "disabled") : tr_("可用", "active"),
            });
        }
        emitTable(headers, rows);
        return 0;
    }
    if (args.first() == QLatin1String("add") || args.first() == QLatin1String("remove")
        || args.first() == QLatin1String("disable") || args.first() == QLatin1String("enable")
        || args.first() == QLatin1String("rename")) {
        err << tr_("该操作需要 PIN 与管理员会话，本版本先请用 GUI 或 "
                   "orange_pi_terminal --init-admin；user add/remove 在下一批接入。",
                   "this operation needs a PIN/admin session; use the GUI or "
                   "orange_pi_terminal --init-admin for now (user add/remove lands next).")
            << '\n';
        return 5;
    }
    err << tr_("用法：mtcli user list|add|remove|disable|enable|rename",
               "usage: mtcli user list|add|remove|disable|enable|rename") << '\n';
    return 2;
}

int cmdAdvice(const QStringList &args)
{
    const QString userId = currentUserId();
    if (userId.isEmpty()) {
        err << tr_("找不到可用用户（在 GUI 里建账户，或设 MTCLI_USER）",
                   "no available user (create one in the GUI, or set MTCLI_USER)") << '\n';
        return 6;
    }
    IpcReply connectErr;
    QLocalSocket sock;
    if (!ipcConnect(sock, connectErr, 3000)) {
        err << connectErr.message << '\n';
        return 4;
    }
    const IpcReply hello = helloCall(sock, userId);
    if (!hello.ok) {
        err << tr_("建立会话失败：", "session failed: ") << hello.message << '\n';
        return 5;
    }
    const QString verb = args.isEmpty() ? QStringLiteral("show") : args.first();
    if (verb == QLatin1String("show") || verb == QLatin1String("history")) {
        QJsonObject params;
        params.insert(QStringLiteral("limit"), 10);
        if (args.size() > 1)
            params.insert(QStringLiteral("limit"), args.at(1).toInt());
        const IpcReply reply = ipcCallOn(sock, QStringLiteral("advice.history"), params);
        if (!reply.ok) {
            err << reply.message << '\n';
            return 5;
        }
        if (gJson) {
            emitJson(QStringLiteral("advice.show"), reply.result);
            return 0;
        }
        const QJsonArray items = reply.result.value(QStringLiteral("items")).toArray();
        if (items.isEmpty()) {
            out << tr_("还没有建议", "no advice yet") << '\n';
            out.flush();
            return 0;
        }
        QStringList headers{tr_("时间", "time"), tr_("建议", "advice"), tr_("来源", "source"), tr_("置信度", "confidence")};
        QList<QStringList> rows;
        for (const QJsonValue &v : items) {
            const QJsonObject it = v.toObject();
            rows.append({
                QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(it.value(QStringLiteral("generated_at_ms")).toDouble()))
                    .toString(QStringLiteral("MM-dd HH:mm")),
                it.value(QStringLiteral("text")).toString(),
                it.value(QStringLiteral("source")).toString(),
                QString::number(it.value(QStringLiteral("confidence")).toDouble(), 'f', 2),
            });
        }
        emitTable(headers, rows);
        return 0;
    }
    if (verb == QLatin1String("request")) {
        const IpcReply reply = ipcCallOn(sock, QStringLiteral("advice.req"),
                                       QJsonObject{{QStringLiteral("module_id"), QStringLiteral("80")}});
        if (!reply.ok) {
            err << reply.message << '\n';
            return 5;
        }
        if (gJson) {
            emitJson(QStringLiteral("advice.request"), reply.result);
        } else {
            out << tr_("已请求建议", "advice requested") << '\n';
            out.flush();
        }
        return 0;
    }
    err << tr_("用法：mtcli advice show|history [limit]|request",
               "usage: mtcli advice show|history [limit]|request") << '\n';
    return 2;
}

int cmdReport(const QStringList &args)
{
    if (args.isEmpty() || args.first() == QLatin1String("status")) {
        const IpcReply health = ipcCall(QStringLiteral("health"));
        if (!health.ok) {
            err << health.message << '\n';
            return 4;
        }
        const QJsonObject r = health.result;
        const QJsonObject mqtt = r.value(QStringLiteral("outbox_mqtt")).toObject();
        if (gJson) {
            emitJson(QStringLiteral("report.status"), r);
        } else {
            emitKeyValues({
                {tr_("outbox 待发", "pending"), QString::number(r.value(QStringLiteral("outbox_pending")).toInt())},
                {tr_("outbox 已发", "sent"), QString::number(r.value(QStringLiteral("outbox_sent")).toInt())},
                {tr_("outbox 失败", "failed"), QString::number(r.value(QStringLiteral("outbox_failed")).toInt())},
                {tr_("MQTT 状态", "mqtt"), mqtt.value(QStringLiteral("ready")).toBool() ? tr_("就绪", "ready") : tr_("未就绪", "not ready")},
                {tr_("最近错误", "last error"), mqtt.value(QStringLiteral("last_error")).toString()},
            });
        }
        return 0;
    }
    if (args.first() == QLatin1String("now")) {
        const IpcReply reply = callWithSession(QStringLiteral("report.now"));
        if (!reply.ok) {
            err << reply.message << '\n';
            return 5;
        }
        if (gJson)
            emitJson(QStringLiteral("report.now"), reply.result);
        else
            out << tr_("已请求上报", "report requested") << '\n';
        return 0;
    }
    err << tr_("用法：mtcli report status|now", "usage: mtcli report status|now") << '\n';
    return 2;
}

int cmdShell(QStringList args);

int dispatch(QStringList args)
{
    if (args.isEmpty()) {
        err << tr_("缺少子命令，运行 mtcli --help", "missing subcommand; run mtcli --help") << '\n';
        return 2;
    }
    const QString domain = args.takeFirst();
    if (domain == QLatin1String("system"))
        return cmdSystem(args);
    if (domain == QLatin1String("diag"))
        return cmdDiag(args);
    if (domain == QLatin1String("settings"))
        return cmdSettings(args);
    if (domain == QLatin1String("privacy"))
        return cmdPrivacy(args);
    if (domain == QLatin1String("network"))
        return cmdNetwork(args);
    if (domain == QLatin1String("module"))
        return cmdModule(args);
    if (domain == QLatin1String("user"))
        return cmdUser(args);
    if (domain == QLatin1String("demo"))
        return cmdDemo(args);
    if (domain == QLatin1String("advice"))
        return cmdAdvice(args);
    if (domain == QLatin1String("report"))
        return cmdReport(args);
    if (domain == QLatin1String("shell"))
        return cmdShell(args);
    err << tr_("未知命令：", "unknown command: ") << domain << '\n';
    return 2;
}

int cmdShell(QStringList args)
{
    Q_UNUSED(args);
    if (!isTty(stdin)) {
        err << tr_("shell 需要交互终端（stdin 不是 TTY）", "shell needs an interactive TTY") << '\n';
        return 2;
    }
    out << tr_("mtcli shell — 输入命令，:q 退出，:h 帮助", "mtcli shell — type commands, :q to quit, :h for help") << '\n';
    out.flush();
    for (;;) {
        out << QStringLiteral("mtcli> ");
        out.flush();
        QByteArray line;
        while (!std::cin.eof()) {
            const int c = std::cin.get();
            if (c == '\n' || c == EOF)
                break;
            line.append(static_cast<char>(c));
        }
        if (std::cin.eof() && line.isEmpty())
            break;
        const QString text = QString::fromUtf8(line).trimmed();
        if (text.isEmpty())
            continue;
        if (text == QLatin1String(":q") || text == QLatin1String("quit") || text == QLatin1String("exit"))
            break;
        if (text == QLatin1String(":h") || text == QLatin1String("help")) {
            out << tr_("命令：system status|doctor|version, module list|show, "
                       "advice show, report status|now, privacy get|set, "
                       "network permissions, settings list|get|set, diag ping|ipc",
                       "commands: system status|doctor|version, module list|show, "
                       "advice show, report status|now, privacy get|set, "
                       "network permissions, settings list|get|set, diag ping|ipc")
                << '\n';
            continue;
        }
        QStringList parts = text.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
        if (!parts.isEmpty())
            dispatch(parts);
    }
    return 0;
}

void printHelp()
{
    out << tr_(
        "mtcli — 端边云终端的纯文本命令行\n\n"
        "用法：mtcli [全局选项] <域> <动词> [参数]\n\n"
        "域：system module advice user privacy network report settings data diag shell\n\n"
        "全局选项：\n"
        "  --json            机器可读输出（对齐 contracts/）\n"
        "  --plain           去装饰（脚本友好）\n"
        "  --no-color        关闭颜色\n"
        "  --lang zh|en      语言（默认跟随 LANG，中文环境中文）\n"
        "  --socket PATH     指定 mt-hypervisor socket\n"
        "  --data-root DIR   指定配置根（测试隔离）\n"
        "  --offline         不连 daemon，只读本地文件\n"
        "  --yes             确认破坏性操作\n"
        "  --version         版本\n"
        "  --help            本帮助\n\n"
        "示例：\n"
        "  mtcli system status\n"
        "  mtcli module list --json\n"
        "  mtcli privacy set group-analytics on\n"
        "  mtcli diag ping\n",
        "mtcli — plain-text CLI for the edge device\n\n"
        "Usage: mtcli [global options] <domain> <verb> [args]\n\n"
        "Domains: system module advice user privacy network report settings data diag shell\n\n"
        "Global options:\n"
        "  --json            machine-readable output (contracts-aligned)\n"
        "  --plain           no decoration (script friendly)\n"
        "  --no-color        disable color\n"
        "  --lang zh|en      language (default follows LANG; Chinese in zh_* locales)\n"
        "  --socket PATH     mt-hypervisor socket\n"
        "  --data-root DIR   config root override (test isolation)\n"
        "  --offline         do not contact daemon; local files only\n"
        "  --yes             confirm destructive operations\n"
        "  --version         version\n"
        "  --help            this help\n\n"
        "Examples:\n"
        "  mtcli system status\n"
        "  mtcli module list --json\n"
        "  mtcli privacy set group-analytics on\n"
        "  mtcli diag ping\n");
    out.flush();
}

}  // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("mtcli"));
    QCoreApplication::setOrganizationName(QStringLiteral("ModularTerminal"));

    // 语言：--lang 优先，其次 LANG/LC_ALL
    const QString locale = qEnvironmentVariable("LC_ALL").isEmpty()
        ? qEnvironmentVariable("LANG") : qEnvironmentVariable("LC_ALL");
    gLang = locale.startsWith(QStringLiteral("zh")) ? QStringLiteral("zh") : QStringLiteral("en");

    QStringList args;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a == QLatin1String("--json")) { gJson = true; continue; }
        if (a == QLatin1String("--plain")) { gPlain = true; continue; }
        if (a == QLatin1String("--no-color")) { gColor = false; continue; }
        if (a == QLatin1String("--color")) { gColor = true; continue; }
        if (a == QLatin1String("--offline")) { gOffline = true; continue; }
        if (a == QLatin1String("--yes")) { gYes = true; continue; }
        if (a == QLatin1String("--version")) { out << "mtcli 0.1.0\n"; out.flush(); return 0; }
        if (a == QLatin1String("--help") || a == QLatin1String("-h")) { printHelp(); return 0; }
        if (a == QLatin1String("--lang") && i + 1 < argc) { gLang = QString::fromLocal8Bit(argv[++i]); continue; }
        if (a.startsWith(QLatin1String("--lang="))) { gLang = a.mid(7); continue; }
        if (a == QLatin1String("--socket") && i + 1 < argc) { gSocketOverride = QString::fromLocal8Bit(argv[++i]); continue; }
        if (a.startsWith(QLatin1String("--socket="))) { gSocketOverride = a.mid(9); continue; }
        if (a == QLatin1String("--data-root") && i + 1 < argc) { gDataRoot = QString::fromLocal8Bit(argv[++i]); continue; }
        if (a == QLatin1String("--state-dir") && i + 1 < argc) { gStateDir = QString::fromLocal8Bit(argv[++i]); continue; }
        if (a.startsWith(QLatin1String("--state-dir="))) { gStateDir = a.mid(12); continue; }
        if (a.startsWith(QLatin1String("--data-root="))) { gDataRoot = a.mid(12); continue; }
        args.append(a);
    }

    if (gLang != QLatin1String("zh") && gLang != QLatin1String("en"))
        gLang = QStringLiteral("zh");
    gColor = !gPlain && !gJson && isTty(stdout)
        && !qEnvironmentVariableIsSet("NO_COLOR")
        && qEnvironmentVariable("TERM") != QLatin1String("dumb");

    return dispatch(args);
}
