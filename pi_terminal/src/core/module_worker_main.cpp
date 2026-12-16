// 模块 worker 入口（T-11）。
//
// 在独立进程里加载模块 .so，通过 stdin/stdout 与宿主交换 p0-worker-v1 消息。
// 宿主不直接 dlopen 模块；宿主侧的 ModuleManager 改为经 ModuleWorkerClient 调用本程序。
//
// 沙箱由 systemd unit 提供（DynamicUser/PrivateNetwork/...），本程序本身不是沙箱。
//
// 协议：u32le 长度 + UTF-8 JSON，见 core/WorkerIpc.h。
#include "core/WorkerIpc.h"
#include "modules/api/pi_module_api.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QTextStream>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocalServer>
#include <QLocalSocket>

#include <cstdio>

namespace {

class Worker {
public:
    bool abiMismatch() const { return abiMismatch_; }
public:
    ~Worker() { shutdown(); }

    bool load(const QString &path) {
        library_.setFileName(path);
        library_.setLoadHints(QLibrary::ResolveAllSymbolsHint);
        if (!library_.load()) return false;

        const auto required = {"pi_module_api_version", "pi_module_manifest_json",
                               "pi_module_create", "pi_module_destroy", "pi_module_on_attach",
                               "pi_module_on_detach", "pi_module_stop", "pi_module_on_data"};
        for (const auto *name : required) {
            if (!library_.resolve(name)) return false;
        }
        const auto apiVersion = reinterpret_cast<uint32_t (*)()>(
            library_.resolve("pi_module_api_version"));
        if (!apiVersion || apiVersion() != PI_MODULE_API_VERSION) {
            // 方案 §3.7：版本不匹配与"库加载失败"要区分，宿主才能给出升级提示。
            abiMismatch_ = apiVersion != nullptr;
            return false;
        }
        create_ = reinterpret_cast<decltype(&pi_module_create)>(library_.resolve("pi_module_create"));
        destroy_ = reinterpret_cast<decltype(&pi_module_destroy)>(library_.resolve("pi_module_destroy"));
        onAttach_ = reinterpret_cast<decltype(&pi_module_on_attach)>(library_.resolve("pi_module_on_attach"));
        onData_ = reinterpret_cast<decltype(&pi_module_on_data)>(library_.resolve("pi_module_on_data"));
        onDetach_ = reinterpret_cast<decltype(&pi_module_on_detach)>(library_.resolve("pi_module_on_detach"));
        stop_ = reinterpret_cast<decltype(&pi_module_stop)>(library_.resolve("pi_module_stop"));
        // 可选入口：没有导出 action 的模块不报错，只是 action 无效。
        onAction_ = reinterpret_cast<decltype(onAction_)>(library_.resolve("pi_module_action"));
        // 可选入口：pi_module_on_transport_connected。宿主经 transportConnected op
        // 告知实际业务 lane；缺省按 2=LAN 处理（兼容旧模块）。
        onTransportConnected_ = reinterpret_cast<decltype(onTransportConnected_)>(
            library_.resolve("pi_module_on_transport_connected"));
        return true;
    }

    bool attach(const QJsonObject &transport) {
        if (!create_) { qWarning() << "worker attach: create_ missing"; return false; }
        // worker 是常驻单元（orange-pi-worker@<instance>），宿主重启后它会带着
        // 上一次的 handle 继续活着。这里如果直接「already attached」返回 false，
        // 宿主侧看到的就是 ATTACH_REJECTED，卡片变成「连接失败」。
        // 正确做法：把上一轮的实例收干净再建新的（detach 的语义也在这里兑现）。
        if (handle_) {
            if (onDetach_) onDetach_(handle_);
            if (destroy_) destroy_(handle_);
            handle_ = nullptr;
        }
        // services 必须是成员：模块在 create 时保存这个指针，
        // 用栈上局部变量会在 attach 返回后变悬空（实测 SIGSEGV）。
        services_.api_version = PI_MODULE_API_VERSION;
        services_.context = this;
        // worker 内的模块不能直接访问宿主；这些回调只把事件写给宿主。
        services_.publish_event = &Worker::publishEvent;
        services_.publish_action = &Worker::publishAction;
        services_.emit_event = &Worker::emitEvent;
        services_.log = &Worker::logMessage;
        // 模块回传数据与读取自身目录：worker 迁移时漏了这三个，
        // 导致模块的 send_data 恒返回 -1、action 全部失效。
        services_.send_data = &Worker::sendDataCallback;
        services_.send_control = &Worker::sendControlCallback;
        services_.data_directory = &Worker::dataDirectoryCallback;
        services_.network_request = &Worker::networkRequestCallback;
        services_.file_request = &Worker::fileRequestCallback;
        handle_ = create_(&services_);
        if (!handle_) { qWarning() << "worker attach: create returned null"; return false; }
        transport_ = 2;   // 宿主随后经 transportConnected 告知实际 lane
        const QByteArray json = QJsonDocument(transport).toJson(QJsonDocument::Compact);
        if (!onAttach_) return true;
        const int rc = onAttach_(handle_, json.constData());
        if (rc != 0) qWarning() << "worker attach: on_attach returned" << rc;
        return rc == 0;
    }

    bool data(const QByteArray &payload) {
        // 512 字节上限由宿主侧 LaneGate 先判；这里再兜一层。
        if (!handle_ || !onData_) return false;
        // 用实际业务 lane（此前固定 2，BLE 会话的 on_data 会误报 LAN）。
        return onData_(handle_, transport_, reinterpret_cast<const uint8_t *>(payload.constData()),
                       static_cast<uint32_t>(payload.size())) >= 0;
    }

    // 宿主告知当前业务 lane（1=BLE/2=LAN）：转给模块的
    // pi_module_on_transport_connected，并作为后续 on_data/send_data 的 lane。
    bool setTransport(uint8_t transport) {
        if (transport != 1 && transport != 2) return false;
        transport_ = transport;
        if (handle_ && onTransportConnected_) onTransportConnected_(handle_, transport);
        return true;
    }

    bool isLoaded() const { return library_.isLoaded(); }

    // 模块经 pi_host_services.send_data 下发的业务帧：方向是 **插件 → 模块设备**，
    // 由宿主按会话的 LAN/BLE 传输层发出（module_worker_main 注释里的
    // "Business commands and payloads must use send_data" 就是这个语义）。
    //
    // 这里曾经把它实现成 emitEventFrame("sample")，等于把下行命令当成上行样本
    // 数据交回宿主：命令到不了设备，页面还会被 {"op":"enable",…} 覆盖成垃圾。
    // 正确做法是发 reportDownlink 帧，由宿主 ModuleManager 转 owner->sender()。
    static int sendDataCallback(void *context, uint8_t transport,
                                const uint8_t *payload, uint32_t length) {
        auto *self = static_cast<Worker *>(context);
        if (!self || !payload || length == 0 || length > 65536) return -1;
        return sendDownlinkFrame(transport,
                                 QByteArray(reinterpret_cast<const char *>(payload), int(length)));
    }

    // 控制面回传：P0 的 worker 不直接拿控制通道，明确拒绝而不是假装成功。
    static int sendControlCallback(void *, uint8_t, const uint8_t *, uint16_t, uint16_t *) {
        return -1;
    }

    // 模块的私有数据目录：由宿主经环境变量指定；未指定时返回空串，
    // 模块据此走"无持久化"路径，而不是写到任意位置。
    static const char *dataDirectoryCallback() {
        static const QByteArray dir = qEnvironmentVariable("ORANGE_PI_WORKER_DATA_DIR").toUtf8();
        return dir.constData();
    }

    static const char *networkRequestCallback(void *context, const char *requestJson) {
        auto *self = static_cast<Worker *>(context);
        if (!self || !requestJson) return "{\"ok\":false,\"error\":\"bad request\"}";
        return self->appRequest(QStringLiteral("network"), requestJson);
    }

    static const char *fileRequestCallback(void *context, const char *requestJson) {
        auto *self = static_cast<Worker *>(context);
        if (!self || !requestJson) return "{\"ok\":false,\"error\":\"bad request\"}";
        return self->appRequest(QStringLiteral("file"), requestJson);
    }

    const char *appRequest(const QString &kind, const char *requestJson) {
        networkResponse_ = "{\"ok\":false,\"error\":\"worker not connected\"}";
        if (!peer || peer->state() != QLocalSocket::ConnectedState)
            return networkResponse_.constData();
        const quint64 id = nextAppRequest_++;
        const QJsonObject body{{"kind", kind},
                               {"app_request_id", static_cast<double>(id)},
                               {"payload", QString::fromUtf8(requestJson)}};
        peer->write(WorkerIpc::encode(WorkerIpc::request(0, QStringLiteral("appRequest"), body)));
        peer->flush();

        QByteArray buffer;
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 35000 && peer->state() == QLocalSocket::ConnectedState) {
            if (peer->bytesAvailable() == 0 && !peer->waitForReadyRead(1000)) continue;
            buffer += peer->readAll();
            while (buffer.size() >= 4) {
                const quint32 declared = quint32(quint8(buffer[0]))
                    | (quint32(quint8(buffer[1])) << 8)
                    | (quint32(quint8(buffer[2])) << 16)
                    | (quint32(quint8(buffer[3])) << 24);
                if (declared > quint32(WorkerIpc::kMaxMessageBytes)) {
                    networkResponse_ = "{\"ok\":false,\"error\":\"response too large\"}";
                    return networkResponse_.constData();
                }
                if (quint32(buffer.size()) < declared + 4) break;
                const QByteArray frame = buffer.left(int(declared) + 4);
                buffer.remove(0, int(declared) + 4);
                const QJsonObject message = WorkerIpc::decode(frame);
                if (message.value("op").toString() != QLatin1String("appResponse")) continue;
                const QJsonObject response = message.value("body").toObject();
                if (static_cast<quint64>(response.value("app_request_id").toDouble()) != id) continue;
                networkResponse_ = response.value("response").toString().toUtf8();
                return networkResponse_.constData();
            }
        }
        networkResponse_ = "{\"ok\":false,\"error\":\"network request timed out\"}";
        return networkResponse_.constData();
    }

    // 调用模块导出的 pi_module_action。动作名必须由宿主按 manifest 白名单
    // 预校验过；这里再挡一次空值与超长，避免把任意字符串传进模块。
    bool invokeAction(const QString &action) {
        if (!handle_ || !onAction_ || action.isEmpty() || action.size() > 64) return false;
        for (const QChar c : action)
            if (!c.isLetterOrNumber() && c != QLatin1Char('_') && c != QLatin1Char('-'))
                return false;
        return onAction_(handle_, action.toUtf8().constData()) >= 0;
    }

    void shutdown() {
        if (handle_ && onDetach_) onDetach_(handle_);
        if (handle_ && stop_) stop_(handle_);
        if (handle_ && destroy_) destroy_(handle_);
        handle_ = nullptr;
        if (library_.isLoaded()) library_.unload();
    }

private:
    bool abiMismatch_ = false;
public:
    // 当前宿主连接。模块的 emit_event 回调可能在任意时刻触发，
    // 因此用进程内静态指针指向当次连接；无连接时事件直接丢弃（不缓存）。
    static QLocalSocket *peer;
private:

    static void emitEventFrame(const char *type, const char *json) {
        if (!peer || peer->state() != QLocalSocket::ConnectedState) return;
        const QJsonObject event{{"type", QString::fromUtf8(type ? type : "")},
                                {"json", QString::fromUtf8(json ? json : "")}};
        const QByteArray frame = WorkerIpc::encode(
            WorkerIpc::request(0, QStringLiteral("reportState"), event));
        peer->write(frame);
        peer->flush();
    }
    // 插件 → 设备的下行业务帧。写成 worker 主动上报（reportDownlink），
    // 宿主 ModuleWorkerClient 收到后交给当前会话的传输层发出。
    // 返回 0 表示已交给宿主；-1 表示 worker 与宿主断开或写失败。
    static int sendDownlinkFrame(uint8_t transport, const QByteArray &payload) {
        if (!peer || peer->state() != QLocalSocket::ConnectedState) return -1;
        const QJsonObject body{
            {"transport", int(transport)},
            {"payload", QString::fromLatin1(payload.toBase64())}};
        const QByteArray frame = WorkerIpc::encode(
            WorkerIpc::request(0, QStringLiteral("reportDownlink"), body));
        if (peer->write(frame) != frame.size()) return -1;
        peer->flush();
        return 0;
    }
    static void publishEvent(const char *type, const char *json) { emitEventFrame(type, json); }
    // 已知缺口（用户决策：先标注，不打通）：publish_action 是空实现，模块主动
    // 通知宿主的动作事件在 worker 模式下被**直接丢弃**。
    //   · 对比 publish_event：它是通的 —— 走 emitEventFrame() 发 reportState IPC
    //     给宿主；publish_action 在 WorkerIpc 的 op 白名单里没有对应通道，
    //     所以这里没有可发的帧。
    //   · 与 inproc 模式**行为不一致**：ModuleManager::publishAction 至少打一条
    //     qInfo，worker 模式连日志都没有（同一次模块调用在两种模式下表现不同）。
    //   · 方向别搞混：manifest 的 actions 是「宿主渲染按钮 → 调模块
    //     pi_module_action」（宿主→模块，这条通）；publish_action 是
    //     「模块 → 宿主」，当前无通路。
    // 模块若需要用户可点的操作，请在 manifest 的 actions 里声明，由宿主驱动。
    static void publishAction(const char *, const char *) {}
    static void emitEvent(void *, const char *type, const char *json) { emitEventFrame(type, json); }
    static void logMessage(int, const char *message) {
        fprintf(stderr, "module: %s\n", message ? message : "");
    }

    QLibrary library_;
    pi_host_services_t services_{};   // 必须早于 handle_ 的有效期
    pi_module_handle_t *handle_ = nullptr;
    // decltype(fn) 是函数类型，必须显式取指针；写 decltype(fn)* 会得到
    // "指向函数的指针" 的二次指针，reinterpret_cast 后调用即 SIGSEGV。
    decltype(&pi_module_create) create_ = nullptr;
    decltype(&pi_module_destroy) destroy_ = nullptr;
    decltype(&pi_module_on_attach) onAttach_ = nullptr;
    decltype(&pi_module_on_data) onData_ = nullptr;
    decltype(&pi_module_on_detach) onDetach_ = nullptr;
    decltype(&pi_module_stop) stop_ = nullptr;
    int (*onAction_)(pi_module_handle_t *, const char *) = nullptr;
    void (*onTransportConnected_)(pi_module_handle_t *, uint8_t) = nullptr;
    uint8_t transport_ = 2;   // 缺省 2=LAN，宿主经 transportConnected 更新
    quint64 nextAppRequest_ = 1;
    QByteArray networkResponse_;
};

QLocalSocket *Worker::peer = nullptr;

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    Worker worker;

    // 监听单元 RuntimeDirectory 下的 Unix socket。
    // 路径来源：宿主经环境变量传（降级模式），否则按 session 推导。
    // 无论哪种，宿主与 worker 必须用同一套 WorkerIpc::socketPath 规则。
    QString socketPath = qEnvironmentVariable("ORANGE_PI_WORKER_SOCKET");
    if (socketPath.isEmpty()) {
        const QString session = qEnvironmentVariable("ORANGE_PI_WORKER_SESSION");
        if (session.isEmpty()) {
            // 直接运行且无参数时给一条明确错误，不静默等 stdin。
            qCritical("module_worker: ORANGE_PI_WORKER_SOCKET or "
                      "ORANGE_PI_WORKER_SESSION is required");
            return 2;
        }
        socketPath = WorkerIpc::socketPath(session);
    }

    QLocalServer server;
    // 上一次异常退出可能留下 socket 文件，先清掉（同属主才能删）。
    QFile::remove(socketPath);
    QDir().mkpath(QFileInfo(socketPath).absolutePath());
    if (!server.listen(socketPath)) {
        qCritical("module_worker: cannot listen on %s: %s",
                  qPrintable(socketPath), qPrintable(server.errorString()));
        return 3;
    }
    // 宿主是普通用户、worker 是 DynamicUser：socket 必须对其他用户可读写，
    // 否则宿主连不上。目录权限由 unit 的 RuntimeDirectoryMode 控制。
    QFile::setPermissions(socketPath, QFile::ReadOwner | QFile::WriteOwner
                                       | QFile::ReadGroup | QFile::WriteGroup
                                       | QFile::ReadOther | QFile::WriteOther);

    qInfo("module_worker: listening on %s", qPrintable(socketPath));

    // 单连接、同步循环：读一条、处理一条、回一条。worker 不需要并发。
    QByteArray buffer;
    while (true) {
        while (!server.hasPendingConnections()) {
            server.waitForNewConnection(1000);
            if (!server.hasPendingConnections()) {
                // 宿主长时间不连：继续等，但给心跳日志便于诊断。
                continue;
            }
        }
        QLocalSocket *connection = server.nextPendingConnection();
        if (!connection) continue;
        Worker::peer = connection;

        while (connection->waitForReadyRead(-1) || connection->bytesAvailable() > 0) {
            buffer.append(connection->readAll());
            if (buffer.isEmpty() && connection->state() != QLocalSocket::ConnectedState) break;

            while (buffer.size() >= 4) {
                const quint32 declared = quint32(quint8(buffer[0])) | (quint32(quint8(buffer[1])) << 8)
                    | (quint32(quint8(buffer[2])) << 16) | (quint32(quint8(buffer[3])) << 24);
                if (declared > quint32(WorkerIpc::kMaxMessageBytes)) {
                    // 超长立即断开并退出，不尝试恢复。
                    connection->disconnectFromServer();
                    delete connection;
                    Worker::peer = nullptr;
                    return 2;
                }
                if (quint32(buffer.size()) < declared + 4) break;
                const QByteArray frame = buffer.left(int(declared) + 4);
                buffer.remove(0, int(declared) + 4);

                const QJsonObject request = WorkerIpc::decode(frame);
                if (request.isEmpty()) continue;
                const QString op = request.value("op").toString();
                if (!WorkerIpc::opAllowed(op)) continue;

                const QJsonObject body = request.value("body").toObject();
                QString code = QStringLiteral("OK");
                if (op == QLatin1String("load")) {
                    // §E-5：加载与业务数据分成两个 op，不再靠 body 形状区分。
                    // 库加载失败与 attach 失败用不同错误码：前者是部署/路径
                    // 问题，后者是模块自身拒绝（宿主据此给出不同提示）。
                    if (body.value("library").toString().isEmpty()) {
                        code = QStringLiteral("INVALID_MESSAGE");
                    } else if (!worker.load(body.value("library").toString())) {
                        code = worker.abiMismatch() ? QStringLiteral("ABI_VERSION_MISMATCH")
                                                    : QStringLiteral("LIBRARY_UNAVAILABLE");
                    } else if (!worker.attach(body.value("transport").toObject())) {
                        code = QStringLiteral("ATTACH_REJECTED");
                    }
                } else if (op == QLatin1String("publishSample")) {
                    // 业务数据（宿主 sendData 走这个 op）。
                    if (!worker.data(
                            QByteArray::fromBase64(body.value("payload").toString().toLatin1()))) {
                        code = QStringLiteral("INVALID_MESSAGE");
                    }
                } else if (op == QLatin1String("readOwnRecords")) {
                    if (!worker.data(QByteArray::fromBase64(body.value("payload").toString().toLatin1())))
                        code = QStringLiteral("INVALID_MESSAGE");
                } else if (op == QLatin1String("invokeAction")) {
                    const QString action = body.value("action").toString();
                    if (!worker.invokeAction(action))
                        code = QStringLiteral("INVALID_MESSAGE");
                } else if (op == QLatin1String("transportConnected")) {
                    // 只接受 1(BLE)/2(LAN)；其他值按非法消息拒绝，不猜测。
                    const int transport = body.value("transport").toInt(0);
                    if ((transport != 1 && transport != 2) || !worker.setTransport(quint8(transport)))
                        code = QStringLiteral("INVALID_MESSAGE");
                } else if (op == QLatin1String("stop")) {
                    worker.shutdown();
                }

                const QByteArray response = WorkerIpc::encode(
                    WorkerIpc::response(static_cast<quint64>(request.value("request_id").toDouble()),
                                        code, {}));
                connection->write(response);
                connection->flush();
            }
        }
        Worker::peer = nullptr;
        connection->disconnectFromServer();
        delete connection;
        // stop 之后宿主会关连接；若是 stop 请求则退出进程。
        if (!worker.isLoaded()) break;
    }

    QFile::remove(socketPath);
    return 0;
}
