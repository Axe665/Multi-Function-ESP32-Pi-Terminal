#include "ModuleManager.h"

#include "core/ModuleWorkerClient.h"
#include "core/WorkerIpc.h"
#include "core/AppNetworkBroker.h"
#include "core/FileApiBroker.h"
#include "core/NetworkGate.h"
#include "modules/api/pi_module_api.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStandardPaths>
#include <QSysInfo>
#include <QThread>
#include <QUrl>

bool ModuleManager::inProcessMode() {
    // 只认显式的 "1"：默认走 worker，避免"忘了配"就悄悄退回非隔离路径。
    return qEnvironmentVariableIntValue("ORANGE_PI_MODULE_INPROCESS") == 1;
}

ModuleManager::~ModuleManager() {
    for (const auto &key : instances_.keys()) unload(key);
    delete appNetworkBroker_;
    appNetworkBroker_ = nullptr;
    delete fileApiBroker_;
    fileApiBroker_ = nullptr;
}

namespace {

// manifest 校验对两条路径都一样：路径逃逸、ABI、架构都必须先挡住。
// 宿主支持的模块页面 schema 上限。新增不兼容字段时递增，
// 旧模块继续用旧版本号运行（宿主只拒绝更高的版本）。
constexpr int kSupportedQmlSchema = 1;

bool verifyManifest(const QJsonObject &m, int id, const QString &directory, QString *error) {
    auto fail = [error](const QString &s) { if (error) *error = s; return false; };
    if (m.value("module_id").toDouble(-1) != id || id < 1 || id > 255
        || m.value("id").toString().isEmpty() || m.value("abi_version").toDouble(-1) != 1
        // 附录 A 写字符串、示例 manifest 写数组；两种都接受。
        || !([&m] {
               const QJsonValue arch = m.value(QStringLiteral("host_arch"));
               const QString current = QSysInfo::currentCpuArchitecture();
               if (arch.isString()) return arch.toString() == current;
               return arch.toArray().contains(current);
           })()
        || m.value("qt_major").toInt() != 6
        || m.value("unload_contract").toString() != QLatin1String("synchronous-stop-v1"))
        return fail(QStringLiteral("manifest incompatible"));
    // 平台 API 强制声明：所有模块都必须接入网络控制（至少声明 none），
    // 老 manifest 没有 platform_api/network_api，直接拒绝，不做兼容回退。
    const int platformApi = m.value(QStringLiteral("platform_api")).toInt(-1);
    const QString networkApi = m.value(QStringLiteral("network_api")).toString();
    const QString fileApi = m.value(QStringLiteral("file_api")).toString(QStringLiteral("none"));
    if (platformApi != 2
        || (networkApi != QLatin1String("broker") && networkApi != QLatin1String("none"))
        || (fileApi != QLatin1String("none") && fileApi != QLatin1String("home-read"))) {
        return fail(QStringLiteral("platform/network/file API declaration missing or unsupported"));
    }
    // v3：data_schema 是加载前置条件；缺了直接拒载，不做 legacy 兼容。
    if (!m.value(QStringLiteral("data_schema")).isObject())
        return fail(QStringLiteral("MANIFEST_SCHEMA_MISSING"));
    const int minHostApi = m.value(QStringLiteral("min_host_api")).toInt(-1);
    if (minHostApi < 1 || minHostApi > 3)
        return fail(QStringLiteral("min_host_api unsupported"));
    // 附录 A 的完整示例要求 manifest 声明协议、载荷上限与能力；以前这几个字段
    // 文档写了但代码没人读，等于"按文档写的 manifest"和"能装上的"不是同一份。
    const QString controlProtocol = m.value(QStringLiteral("control_protocol")).toString().trimmed();
    const QString dataProtocol = m.value(QStringLiteral("data_protocol")).toString().trimmed();
    if (controlProtocol.isEmpty() || controlProtocol.size() > 64
        || dataProtocol.isEmpty() || dataProtocol.size() > 64)
        return fail(QStringLiteral("MANIFEST_PROTOCOL_MISSING"));
    const int maxPayload = m.value(QStringLiteral("max_payload")).toInt(-1);
    if (maxPayload <= 0 || maxPayload > 65536)
        return fail(QStringLiteral("MANIFEST_MAX_PAYLOAD_INVALID"));
    const QJsonValue capabilities = m.value(QStringLiteral("capabilities"));
    if (!capabilities.isArray() || capabilities.toArray().size() > 32)
        return fail(QStringLiteral("MANIFEST_CAPABILITIES_INVALID"));
    for (const QJsonValue &capability : capabilities.toArray()) {
        if (!capability.isString() || capability.toString().trimmed().isEmpty()
            || capability.toString().size() > 64)
            return fail(QStringLiteral("MANIFEST_CAPABILITIES_INVALID"));
    }
    // 页面 schema 版本：宿主在加载前就要拒绝不兼容页面，
    // 而不是等 QML 运行时报一堆绑定错误。缺省视为 1（存量模块兼容）。
    const int pageSchema = m.value("qml_schema_version").toInt(1);
    if (pageSchema < 1 || pageSchema > kSupportedQmlSchema) {
        return fail(QStringLiteral("module page schema %1 unsupported (host supports <= %2)")
                        .arg(pageSchema).arg(kSupportedQmlSchema));
    }
    // 页面文件必须真实存在：manifest 写了但包里没有，是最常见的包构建错误。
    const QString pageRelative = m.value("qml_page").toString();
    if (!QFileInfo(directory + '/' + pageRelative).isFile()) {
        return fail(QStringLiteral("module page missing from package: ") + pageRelative);
    }

    for (const auto *key : {"library", "qml_page"}) {
        const QString relative = m.value(QLatin1String(key)).toString();
        const QString path = QFileInfo(directory + '/' + relative).canonicalFilePath();
        if (relative.isEmpty() || QDir::isAbsolutePath(relative)
            || !path.startsWith(QDir(directory).canonicalPath() + '/'))
            return fail(QStringLiteral("plugin path escapes package"));
    }
    return true;
}

}  // namespace

bool ModuleManager::load(const QString &session, int id, const QString &directory,
                         const QJsonObject &transport, bool *pending, bool refresh) {
    auto fail = [this, &session](const QString &s) { emit error(session, s); return false; };
    if (instances_.contains(session)) return fail(QStringLiteral("duplicate session"));

    QFile file(directory + "/manifest.json");
    if (!file.open(QIODevice::ReadOnly)) return fail(file.errorString());
    QJsonParseError parse;
    const auto m = QJsonDocument::fromJson(file.readAll(), &parse).object();
    if (parse.error != QJsonParseError::NoError) return fail(QStringLiteral("manifest unreadable"));

    QString manifestError;
    if (!verifyManifest(m, id, directory, &manifestError)) return fail(manifestError);

    // v3：data_schema 已是加载前置条件（verifyManifest 缺它直接返回
    // MANIFEST_SCHEMA_MISSING）。这里再解析一次，是为了在任何模块代码被加载前
    // 拒绝“声明存在但格式非法”的包，而不是等到运行时写入才报错。
    QString schemaError;
    const DataSchema schema = DataSchema::parseManifest(m, &schemaError);
    if (schema.status() == DataSchema::Status::Invalid)
        return fail(QStringLiteral("data_schema invalid: ") + schemaError);

    auto i = QSharedPointer<Instance>::create();
    i->owner = this;
    i->session = session;
    i->directory = directory;
    i->manifest = m;
    i->dataSchema = schema;

    if (inProcessMode()) {
        // 回退路径：同进程 QLibrary。保留是为了既有测试与开发调试，
        // 不构成 T-11 的 worker 隔离证据。
        i->library = new QLibrary(directory + '/' + m.value("library").toString());
        i->library->setLoadHints(QLibrary::ResolveAllSymbolsHint);
        if (!i->library->load()) {
            const QString reason = i->library->errorString();
            delete i->library;
            return fail(reason);
        }
        for (const auto *name : {"pi_module_api_version", "pi_module_manifest_json", "pi_module_create",
                                 "pi_module_destroy", "pi_module_on_attach", "pi_module_on_detach",
                                 "pi_module_stop", "pi_module_on_data"}) {
            if (!i->library->resolve(name)) {
                i->library->unload();
                delete i->library;
                return fail(QStringLiteral("missing entry: ") + QLatin1String(name));
            }
        }
        auto version = reinterpret_cast<uint32_t (*)()>(i->library->resolve("pi_module_api_version"));
        auto embedded = reinterpret_cast<const char *(*)()>(i->library->resolve("pi_module_manifest_json"));
        if (version() != PI_MODULE_API_VERSION || QJsonDocument::fromJson(embedded()).object() != m) {
            i->library->unload();
            delete i->library;
            // 方案 §3.7：旧 .so（api_version 不匹配）用契约错误码拒载。
            return fail(QStringLiteral("ABI_VERSION_MISMATCH"));
        }
        i->services = {PI_MODULE_API_VERSION, i.data(), sendControl, sendData, publishAction,
                       publishEvent, dataDirectory,
                       [](int, const char *s) { qInfo("plugin: %s", s ? s : ""); }, emitEvent,
                       nullptr, nullptr};
        auto create = reinterpret_cast<pi_module_handle_t *(*)(const pi_host_services_t *)>(
            i->library->resolve("pi_module_create"));
        i->handle = create(&i->services);
        if (!i->handle) {
            i->library->unload();
            delete i->library;
            return fail(QStringLiteral("create returned null"));
        }
        instances_.insert(session, i);
        auto attach = reinterpret_cast<int (*)(pi_module_handle_t *, const char *)>(
            i->library->resolve("pi_module_on_attach"));
        if (attach(i->handle, QJsonDocument(transport).toJson(QJsonDocument::Compact).constData()) != 0) {
            unload(session);
            return fail(QStringLiteral("attach rejected"));
        }
        return true;
    }

    // 正常路径：独立 worker 进程，由 systemd unit 提供隔离。
    i->worker = new security::ModuleWorkerClient(this);
    connect(i->worker, &security::ModuleWorkerClient::eventReceived, this,
            [this, session](const QString &type, const QString &json) { emit event(session, type, json); });
    // 插件 → 模块设备的下行链路：worker 把 pi_host_services.send_data 的帧报上来，
    // 这里交给会话的传输层（ConnectionManager::send 的 data 事件）。
    // 少了这条，插件的 enable/disable/命令类动作永远到不了设备。
    connect(i->worker, &security::ModuleWorkerClient::downlinkRequested, this,
            [this, session](int transport, const QByteArray &payload) {
        auto it = instances_.value(session);
        if (!it || it->stopping || !it->owner || !it->owner->sender) return;
        const quint8 t = quint8(transport > 0 ? transport : 2);
        if (!it->owner->sender(session, t, payload))
            emit error(session, QStringLiteral("业务下行被拒绝：会话未就绪"));
    });
    connect(i->worker, &security::ModuleWorkerClient::workerExited, this,
            [this, session](int code) {
        // worker 崩溃不得带崩宿主：只报告，由上层决定是否重连。
        emit error(session, QStringLiteral("worker exited with code %1").arg(code));
    });
    // §E-1：加载结果是异步的；宿主不再阻塞等 IPC。
    connect(i->worker, &security::ModuleWorkerClient::started, this,
            [this, session, refresh](bool ok, const QString &code) {
        emit loaded(session, ok, code, refresh);
    });
    connect(i->worker, &security::ModuleWorkerClient::requestFailed, this,
            [this, session](const QString &op, const QString &code) {
        // 写帧成功但 worker 拒绝：数据/动作失败必须可见，不能静默。
        emit error(session, QStringLiteral("worker request failed (%1): %2").arg(op, code));
    });
    if (!appNetworkBroker_ && networkGate_) {
        appNetworkBroker_ = new AppNetworkBroker(
            [this](const QString &instance) {
                return networkGate_ && networkGate_->moduleNetworkAllowed(instance);
            }, this);
    }
    const QString packageId = m.value(QStringLiteral("id")).toString();
    // 设备直连模块：把它的数据面地址登记进网络白名单。地址来自宿主持有的
    // 配对文件（transport 的 device_host/device_port），插件自己无法写入，
    // 因此既不是「放开私网」也不是「模块自报地址」。
    {
        const QString deviceHost = transport.value(QStringLiteral("device_host")).toString();
        const int devicePort = transport.value(QStringLiteral("device_port")).toInt(0);
        // 白名单按 **session（instance）** 登记：broker 的 appId 就是它
        // （见下面的 requestSync(session, …)），用 packageId 登记会永远命中不了。
        if (appNetworkBroker_ && !deviceHost.isEmpty() && devicePort > 0
            && devicePort <= 65535)
            appNetworkBroker_->allowDeviceHost(session, deviceHost, quint16(devicePort),
                                               transport.value(QStringLiteral("pin_sha256")).toString());
    }
    i->worker->setAppRequestHandler([this, session, packageId](const QJsonObject &body) {
        QJsonObject result;
        auto fail = [&result](const QString &message) {
            result.insert(QStringLiteral("response"),
                          QString::fromUtf8(QJsonDocument(QJsonObject{
                              {QStringLiteral("ok"), false}, {QStringLiteral("error"), message}})
                              .toJson(QJsonDocument::Compact)));
            return result;
        };
        const QString kind = body.value(QStringLiteral("kind")).toString();
        const QJsonDocument request = QJsonDocument::fromJson(
            body.value(QStringLiteral("payload")).toString().toUtf8());
        if (!request.isObject()) return fail(QStringLiteral("bad request"));

        if (kind == QLatin1String("network")) {
            if (!appNetworkBroker_) return fail(QStringLiteral("network broker unavailable"));
            const QJsonObject response = appNetworkBroker_->requestSync(session, request.object());
            result.insert(QStringLiteral("response"),
                          QString::fromUtf8(QJsonDocument(response).toJson(QJsonDocument::Compact)));
            return result;
        }
        if (kind == QLatin1String("file")) {
            if (!networkGate_ || !networkGate_->moduleFileAllowed(session))
                return fail(QStringLiteral("file access denied"));
            if (!fileApiBroker_) fileApiBroker_ = new FileApiBroker(this);
            const QString appRoot = fileApiBroker_->appDataRoot(packageId);
            QJsonObject payload = request.object();
            const QString op = payload.value(QStringLiteral("op")).toString();
            payload.insert(QStringLiteral("appId"), packageId);
            payload.insert(QStringLiteral("appRoot"), appRoot);
            if (op == QLatin1String("write") || op == QLatin1String("mkdir")
                || op == QLatin1String("rename") || op == QLatin1String("remove"))
                payload.insert(QStringLiteral("writeRoot"), appRoot);
            const QJsonObject response = fileApiBroker_->requestSync(op, payload);
            result.insert(QStringLiteral("response"),
                          QString::fromUtf8(QJsonDocument(response).toJson(QJsonDocument::Compact)));
            return result;
        }
        return fail(QStringLiteral("unknown app request"));
    });

    const QString libraryPath = QFileInfo(directory + '/' + m.value("library").toString()).canonicalFilePath();
    if (!i->worker->start(session, libraryPath, transport)) {
        const QString reason = i->worker->lastError();
        delete i->worker;
        i->worker = nullptr;
        return fail(QStringLiteral("worker start failed: %1").arg(reason));
    }
    instances_.insert(session, i);
    if (pending) *pending = true;
    return true;
}

void ModuleManager::unload(const QString &session) {
    auto i = instances_.value(session);
    if (!i || i->stopping) return;
    i->stopping = true;
    if (i->worker) {
        i->worker->stop();
        delete i->worker;
        i->worker = nullptr;
    }
    if (i->library && i->handle) {
        // resolve 可能返回空（库已卸载或符号缺失）；空指针调用会 SIGSEGV。
        for (const auto *name : {"pi_module_on_detach", "pi_module_stop", "pi_module_destroy"}) {
            if (auto *fn = reinterpret_cast<void (*)(pi_module_handle_t *)>(i->library->resolve(name)))
                fn(i->handle);
        }
        i->handle = nullptr;
    }
    if (i->library) {
        i->library->unload();
        delete i->library;
        i->library = nullptr;
    }
    instances_.remove(session);
}

void ModuleManager::data(const QString &session, quint8 t, const QByteArray &payload) {
    auto i = instances_.value(session);
    if (!i || i->stopping) return;
    if (i->worker) {
        if (!i->worker->sendData(payload))
            emit error(session, QStringLiteral("worker rejected data: %1").arg(i->worker->errorCode()));
        return;
    }
    auto *onData = reinterpret_cast<int (*)(pi_module_handle_t *, uint8_t, const uint8_t *, uint32_t)>(
        i->library ? i->library->resolve("pi_module_on_data") : nullptr);
    if (!onData) return;
    onData(i->handle, t, reinterpret_cast<const uint8_t *>(payload.constData()), uint32_t(payload.size()));
}

void ModuleManager::connected(const QString &session, quint8 t) {
    auto i = instances_.value(session);
    if (!i || i->stopping) return;
    if (i->worker) {
        // worker 的 transport 在 load 时传入；连接状态变化由 sendData 通道体现。
        return;
    }
    auto *onConnected = reinterpret_cast<void (*)(pi_module_handle_t *, uint8_t)>(
        i->library ? i->library->resolve("pi_module_on_transport_connected") : nullptr);
    if (onConnected) onConnected(i->handle, t);
}

void ModuleManager::action(const QString &session, const QString &action) {
    auto i = instances_.value(session);
    if (!i || i->stopping) return;
    if (!i->manifest.value("actions").toArray().contains(action)) return;
    if (i->worker) {
        // §8.4：动作名已在上面按 manifest 的 actions 白名单校验过；
        // 这里只做转发，不把任意字符串传进模块。
        i->worker->invokeAction(action);
        return;
    }
    auto *onAction = reinterpret_cast<int (*)(pi_module_handle_t *, const char *)>(
        i->library ? i->library->resolve("pi_module_action") : nullptr);
    if (onAction) onAction(i->handle, action.toUtf8().constData());
}

void ModuleManager::disconnectRequest(const QString &session, const QJsonObject &request) {
    auto i = instances_.value(session);
    if (!i || i->stopping) return;
    if (i->worker) return;   // 同上：action 转发不在 P0 IPC 白名单内
    auto *onDisconnect = reinterpret_cast<void (*)(pi_module_handle_t *, const char *)>(
        i->library ? i->library->resolve("pi_module_on_disconnect_request") : nullptr);
    if (onDisconnect)
        onDisconnect(i->handle, QJsonDocument(request).toJson(QJsonDocument::Compact).constData());
}

QJsonObject ModuleManager::manifest(const QString &session) const {
    auto i = instances_.value(session);
    return i ? i->manifest : QJsonObject{};
}

DataSchema ModuleManager::dataSchema(const QString &session) const
{
    auto i = instances_.value(session);
    return i ? i->dataSchema : DataSchema{};
}

QString ModuleManager::packageVersion(const QString &session) const {
    auto i = instances_.value(session);
    if (!i) return {};
    const QString v = i->manifest.value("package_version").toString();
    return v.isEmpty() ? i->manifest.value("version").toString() : v;
}

int ModuleManager::pageSchemaVersion(const QString &session) const {
    auto i = instances_.value(session);
    return i ? i->manifest.value("qml_schema_version").toInt(1) : 0;
}

QString ModuleManager::page(const QString &session) const {
    auto i = instances_.value(session);
    return i ? QUrl::fromLocalFile(i->directory + '/' + i->manifest.value("qml_page").toString()).toString()
             : QString{};
}

int ModuleManager::sendControl(void *c, uint8_t cmd, const uint8_t *p, uint16_t n, uint16_t *seq) {
    auto *i = static_cast<Instance *>(c);
    if (!i || i->stopping || (!p && n) || QThread::currentThread() != i->owner->thread()
        || !i->owner->controlSender)
        return -1;
    return i->owner->controlSender(i->session, cmd, QByteArray(reinterpret_cast<const char *>(p), n), seq)
        ? 0 : -1;
}

int ModuleManager::sendData(void *c, uint8_t t, const uint8_t *p, uint32_t n) {
    auto *i = static_cast<Instance *>(c);
    if (!i || i->stopping || (!p && n) || n > 65536
        || QThread::currentThread() != i->owner->thread() || !i->owner->sender)
        return -1;
    return i->owner->sender(i->session, t, QByteArray(reinterpret_cast<const char *>(p), int(n))) ? 0 : -1;
}

void ModuleManager::publishAction(const char *action, const char *text) {
    // 已知缺口（用户决策：先标注，不打通）：模块主动通知宿主的动作事件当前
    // 只写一条日志，不会到达任何会话、界面或 QML。
    //   · worker 模式更彻底：module_worker_main.cpp 里的 publishAction 是空实现，
    //     事件被直接丢弃、连日志都没有 —— **两种模式行为不一致**。
    //   · 对比 publish_event：worker 模式下它走 reportState IPC 到宿主，是通的；
    //     断的只有 publish_action。
    //   · 方向别搞混：manifest 的 actions 是「宿主渲染按钮 → 调模块
    //     pi_module_action」（宿主→模块，这条通）；publish_action 是
    //     「模块 → 宿主」，当前无通路。
    // 模块若需要用户可点的操作，请在 manifest 的 actions 里声明，由宿主驱动。
    qInfo("plugin action: %s (%s)", action ? action : "", text ? text : "");
}

void ModuleManager::publishEvent(const char *type, const char *json) {
    qInfo("plugin event: %s %s", type ? type : "", json ? json : "");
}

const char *ModuleManager::dataDirectory() {
    static const QByteArray path = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation).toUtf8();
    QDir().mkpath(QString::fromUtf8(path));
    return path.constData();
}

void ModuleManager::emitEvent(void *c, const char *type, const char *json) {
    auto *i = static_cast<Instance *>(c);
    if (i && !i->stopping && type && json && QThread::currentThread() == i->owner->thread())
        emit i->owner->event(i->session, QString::fromUtf8(type), QString::fromUtf8(json));
}

QVariantMap ModuleManager::workerInfo() const
{
    QVariantMap out;
    out.insert(QStringLiteral("inProcessFallback"), inProcessMode());
    out.insert(QStringLiteral("ipcSchema"), QString::fromLatin1(WorkerIpc::Schema));
    out.insert(QStringLiteral("ipcMaxMessageBytes"), WorkerIpc::kMaxMessageBytes);
    out.insert(QStringLiteral("ipcTimeoutMs"), WorkerIpc::kTimeoutMs);
    out.insert(QStringLiteral("ipcMaxInFlight"), WorkerIpc::kMaxInFlight);
    out.insert(QStringLiteral("unitTemplate"), QStringLiteral("orange-pi-worker@<session>.service"));
    QVariantMap sessions;
    for (auto it = instances_.begin(); it != instances_.end(); ++it) {
        const Instance &inst = *it.value();
        QVariantMap info;
        info.insert(QStringLiteral("mode"), inst.worker
                    ? (inst.worker->degraded() ? QStringLiteral("degraded") : QStringLiteral("systemd"))
                    : (inst.library ? QStringLiteral("in-process") : QStringLiteral("none")));
        info.insert(QStringLiteral("running"), inst.worker ? inst.worker->isRunning() : inst.handle != nullptr);
        info.insert(QStringLiteral("degraded"), inst.worker ? inst.worker->degraded() : false);
        info.insert(QStringLiteral("session"), inst.session);
        info.insert(QStringLiteral("directory"), inst.directory);
        info.insert(QStringLiteral("errorCode"), inst.worker ? inst.worker->errorCode() : QString());
        info.insert(QStringLiteral("lastError"), inst.worker ? inst.worker->lastError() : QString());
        if (inst.worker) {
            info.insert(QStringLiteral("socket"),
                        WorkerIpc::socketPath(inst.worker->sessionName()));
        }
        sessions.insert(it.key(), info);
    }
    out.insert(QStringLiteral("sessions"), sessions);
    return out;
}
