#include "controller.h"
#include "i18n/Translations.h"
#include "net/HttpDeviceClient.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QtMath>

namespace {

// 模块 status 的 schema 版本；固件改结构时这里必须同步，否则宁可不显示也不
// 把不认识的字段当业务值渲染。
constexpr char kStatusSchema[] = "xiaotian.node.v2";

QByteArray decodePin(const QString &pinHex)
{
    static const QRegularExpression kHex(QStringLiteral("^[0-9a-fA-F]{64}$"));
    if (!kHex.match(pinHex).hasMatch()) return {};
    return QByteArray::fromHex(pinHex.toLatin1());
}

}  // namespace

IRController::IRController(bool demo, QObject *parent) : QObject(parent), m_demo(demo)
{
    useDeviceLayout(demo ? "demo" : "unbound");

    m_client = new HttpDeviceClient(this);

    m_poll.setInterval(1000);
    connect(&m_poll, &QTimer::timeout, this, &IRController::pollStatus);

    m_stale.setSingleShot(true);
    m_stale.setInterval(4500);
    connect(&m_stale, &QTimer::timeout, this, [this] {
        m_online = false;
        setMessage(i18n::t(QStringLiteral("数据超时，状态未知")));
        emit changed();
    });

    if (demo) {
        m_online = true;
        m_data = {{"device_id", "demo"}, {"version", "2.1.0"}, {"enabled", true},
                  {"mode", "monitoring"}, {"state", "clear"}, {"stable", 1},
                  {"recording", false}, {"changes", 0}, {"gpio", 4},
                  {"pogo", QVariantMap{{"wired", true}, {"ready", true}, {"rx_frames", 0}}}};
        setMessage(i18n::t(QStringLiteral("演示数据 · 未连接真实设备")));
    } else {
        setMessage(i18n::t(QStringLiteral("等待设备数据")));
    }
}

IRController::~IRController() = default;

void IRController::start(const QString &host, quint16 port, const QString &pinHex,
                         const QString &token)
{
    if (m_demo) return;
    m_pin = decodePin(pinHex);
    if (m_pin.size() != 32) {
        // 没有指纹就不连：那等于不校验对端身份。
        setMessage(i18n::t(QStringLiteral("配对文件缺少有效的证书指纹")));
        emit changed();
        return;
    }
    m_host = host;
    m_port = port;
    m_token = token;
    m_running = true;
    setMessage(i18n::t(QStringLiteral("正在连接设备")));
    emit changed();
    m_poll.start();
    pollStatus();
}

void IRController::setMessage(const QString &text)
{
    if (m_message == text) return;
    m_message = text;
}

void IRController::pollStatus()
{
    if (!m_running || m_demo) return;
    // 上一个请求还没回来就跳过这一拍：设备是单连接服务，堆请求只会互相挤掉。
    if (m_client->busy()) return;

    const QHostAddress address(m_host);
    const QByteArray body = QJsonDocument(QJsonObject{{QStringLiteral("op"),
                                                       QStringLiteral("status")}})
                                .toJson(QJsonDocument::Compact);
    m_client->post(address, m_port, m_pin, QStringLiteral("/v1/rpc"), body,
                   {{"Authorization", "Bearer " + m_token.toUtf8()},
                    {"Content-Type", "application/json"}},
                   4000, [this](const HttpDeviceClient::Reply &reply) {
                       if (reply.ok) {
                           handleReply(reply.body, QString());
                           return;
                       }
                       m_online = false;
                       m_busy = false;
                       switch (reply.error.startsWith(QStringLiteral("PIN"))
                                   ? 1
                                   : reply.error == QLatin1String("TIMEOUT") ? 2
                                   : reply.error.startsWith(QStringLiteral("NETWORK")) ? 3 : 0) {
                       case 1:
                           setMessage(i18n::t(QStringLiteral("证书指纹不匹配，已拒绝连接（请求未发出）")));
                           m_poll.stop();   // 指纹不对就不该继续重试
                           break;
                       case 2:
                           setMessage(i18n::t(QStringLiteral("设备响应超时")));
                           break;
                       case 3:
                           setMessage(i18n::t(QStringLiteral("设备不可达：检查模块是否在同一网络")));
                           break;
                       default:
                           setMessage(reply.error);
                           break;
                       }
                       emit changed();
                   });
}

void IRController::send(const QVariantMap &command)
{
    if (m_demo) return;
    if (!m_running) {
        setMessage(i18n::t(QStringLiteral("通道未启动")));
        emit changed();
        return;
    }
    if (m_client->busy()) {
        // 轮询正在跑：让调用方稍后重试，比排一条队列更可预测。
        setMessage(i18n::t(QStringLiteral("设备正忙，请稍后重试")));
        emit changed();
        return;
    }
    m_busy = true;
    setMessage(i18n::t(QStringLiteral("等待设备确认…")));
    emit changed();

    const QByteArray body = QJsonDocument::fromVariant(command).toJson(QJsonDocument::Compact);
    m_client->post(QHostAddress(m_host), m_port, m_pin, QStringLiteral("/v1/rpc"), body,
                   {{"Authorization", "Bearer " + m_token.toUtf8()},
                    {"Content-Type", "application/json"}},
                   6000, [this](const HttpDeviceClient::Reply &reply) {
                       m_busy = false;
                       if (!reply.ok) {
                           setMessage(i18n::t(QStringLiteral("操作失败：")) + reply.error);
                           emit changed();
                           return;
                       }
                       // 命令的响应体就是最新的 status，直接当一次状态更新用掉，
                       // 省掉一次立刻跟进的轮询。
                       handleReply(reply.body, QString());
                   });
}

void IRController::handleReply(const QByteArray &body, const QString &error)
{
    if (!error.isEmpty()) {
        m_online = false;
        setMessage(error);
        emit changed();
        return;
    }
    const QJsonObject object = QJsonDocument::fromJson(body).object();
    if (!object.value(QStringLiteral("ok")).toBool(false)) {
        const QString code = object.value(QStringLiteral("error")).toString();
        m_online = false;
        setMessage(code.isEmpty() ? i18n::t(QStringLiteral("设备返回失败"))
                                  : i18n::t(QStringLiteral("设备错误：")) + code);
        emit changed();
        return;
    }
    // 模块的 RPC 响应是**扁平**的：{"ok":true,"schema":...,"enabled":...}，
    // 没有再包一层 result（Python 版的 check() 也是直接把整个对象当状态用）。
    QVariantMap data = object.toVariantMap();
    data.remove(QStringLiteral("ok"));
    const QString id = data.value(QStringLiteral("device_id")).toString();
    if (id.isEmpty() || data.value(QStringLiteral("schema")).toString() != QLatin1String(kStatusSchema)) {
        setMessage(i18n::t(QStringLiteral("设备返回的 schema 不受支持")));
        emit changed();
        return;
    }
    if (id != m_device) useDeviceLayout(id);
    m_data = data;
    m_online = true;
    m_stale.start();
    if (!m_busy) setMessage(i18n::t(QStringLiteral("实时连接 · 触点拔开不影响无线监测")));
    emit changed();
}

void IRController::setEnabled(bool enabled)
{
    if (m_demo) {
        m_data["enabled"] = enabled;
        m_data["mode"] = enabled ? "monitoring" : "standby";
        emit changed();
        return;
    }
    // enable/disable 要带 boot_id 与 revision 做乐观并发：设备重启过或状态被
    // 别人改过时会拒绝，避免把「旧状态的指令」套到新状态上。
    const QString bootId = m_data.value(QStringLiteral("boot_id")).toString();
    const int revision = m_data.value(QStringLiteral("revision")).toInt();
    if (bootId.isEmpty()) {
        // 还没拿到过状态：先补一次，开一个短延时的重试，不丢用户的点击。
        setMessage(i18n::t(QStringLiteral("正在读取设备状态，请稍后重试")));
        emit changed();
        pollStatus();
        return;
    }
    send(QVariantMap{{QStringLiteral("op"), enabled ? QStringLiteral("enable")
                                                     : QStringLiteral("disable")},
                     {QStringLiteral("boot_id"), bootId},
                     {QStringLiteral("if_revision"), revision}});
}

void IRController::setRecording(bool enabled)
{
    // 记录是宿主侧语义（按登录用户写 appData），页面自己调 appData.append；
    // 设备侧的个人记录会话（record_start/events 流）当前没有接线，这里只维护
    // 界面上的开关状态，不伪装成已经开始在设备上录。
    if (enabled && !m_authenticated) {
        setMessage(i18n::t(QStringLiteral("请先通过终端完成身份认证")));
        emit changed();
        return;
    }
    m_data["recording"] = enabled;
    if (!enabled) setMessage(i18n::t(QStringLiteral("已停止记录")));
    emit changed();
}

void IRController::setAuthenticatedUser(const QString &user)
{
    m_authenticated = !user.isEmpty();
    if (!m_authenticated) m_data["recording"] = false;
    emit changed();
}

void IRController::setHostBattery(int percent)
{
    const int normalised = (percent >= 0 && percent <= 100) ? percent : -1;
    if (normalised == m_hostBattery) return;
    m_hostBattery = normalised;
    emit changed();
}

void IRController::useDeviceLayout(const QString &id)
{
    m_device = id;
    const QString group = "layout/"
        + QString::fromLatin1(QCryptographicHash::hash(id.toUtf8(), QCryptographicHash::Sha256).toHex());
    m_settings.beginGroup(group);
    m_placement = {{"name", m_settings.value("name", QStringLiteral("实验室入口"))},
                   {"x", m_settings.value("x", 0.5)},
                   {"y", m_settings.value("y", 0.5)},
                   {"angle", m_settings.value("angle", 0.0)},
                   {"length", m_settings.value("length", 0.45)}};
    m_settings.endGroup();
    emit placementChanged();
}

void IRController::setPlacement(const QString &name, double x, double y, double angle, double length)
{
    if (!qIsFinite(x) || !qIsFinite(y) || !qIsFinite(angle) || !qIsFinite(length)) return;
    m_placement = {{"name", name.left(64)},
                   {"x", qBound(0.05, x, 0.95)},
                   {"y", qBound(0.05, y, 0.95)},
                   {"angle", qBound(-180.0, angle, 180.0)},
                   {"length", qBound(0.15, length, 0.7)}};
    m_settings.beginGroup("layout/"
        + QString::fromLatin1(QCryptographicHash::hash(m_device.toUtf8(), QCryptographicHash::Sha256).toHex()));
    for (auto it = m_placement.begin(); it != m_placement.end(); ++it)
        m_settings.setValue(it.key(), it.value());
    m_settings.endGroup();
    m_settings.sync();
    emit placementChanged();
}

void IRController::demoToggleBeam()
{
    if (!m_demo || !m_data.value("enabled").toBool()) return;
    const bool blocked = m_data.value("state").toString() != QLatin1String("blocked");
    m_data["state"] = blocked ? "blocked" : "clear";
    m_data["stable"] = blocked ? 0 : 1;
    m_data["changes"] = m_data.value("changes").toInt() + 1;
    emit changed();
}

void IRController::demoTogglePogo()
{
    if (!m_demo) return;
    auto pogo = m_data.value("pogo").toMap();
    pogo["wired"] = !pogo.value("wired").toBool();
    m_data["pogo"] = pogo;
    emit changed();
}
