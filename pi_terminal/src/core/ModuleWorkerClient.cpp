#include "core/ModuleWorkerClient.h"
#include "core/WorkerIpc.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QProcess>
#include <QProcessEnvironment>

#include <memory>
#include <QTimer>

namespace security {

ModuleWorkerClient::ModuleWorkerClient(QObject *parent) : QObject(parent)
{
    connectTimeout_.setSingleShot(true);
    connectTimeout_.setInterval(WorkerIpc::kTimeoutMs);
    connect(&connectTimeout_, &QTimer::timeout, this, &ModuleWorkerClient::onConnectTimeout);
}

ModuleWorkerClient::~ModuleWorkerClient() { stop(); }

bool ModuleWorkerClient::start(const QString &session, const QString &libraryPath,
                               const QJsonObject &transport)
{
    // §E-1：本函数只做参数校验与流程发起，**不做任何阻塞等待**。
    // 结果经 started(ok, code) 回传；调用方（ModuleManager）据此决定
    // 会话是否进入 loading_plugin 之外的下一态。
    errorCode_.clear();
    lastError_.clear();
    if (session.isEmpty() || libraryPath.isEmpty()) {
        setError(QStringLiteral("INVALID_MESSAGE"),
                 QStringLiteral("session and library path are required"));
        return false;
    }

    // 清理上一会话。stop() 本身不阻塞（systemctl stop 走 detached），
    // 但重建会话时必须确认旧 unit 真的停了：否则紧接着的 systemctl start
    // 对已 active 的 unit 是 no-op，会连到仍持有模块句柄的旧 worker，
    // load 必然 ATTACH_REJECTED。这次等待只在"已有旧会话"时发生
    // （首次加载 unitName_ 为空，跳过），旧实现是同步 waitForFinished(2000)
    // 冻住 GUI；现在走 finished 信号，后续流程挪进 beginWorkerSession()。
    const QString previousUnit = unitName_;
    stop();
    // stop() 会递增 startToken_；本方法随后接管这次启动，重新取一个号。
    const quint64 token = ++startToken_;

    session_ = session;
    libraryPath_ = libraryPath;
    transport_ = transport;
    unitName_ = WorkerIpc::unitName(session);
    socketPath_ = WorkerIpc::socketPath(session);
    degraded_ = false;
    buffer_.clear();
    nextRequestId_ = 1;
    loadRequestId_ = 0;
    connectElapsed_.start();
    connectTimeout_.start();

    if (!previousUnit.isEmpty()) {
        auto *stopper = new QProcess(this);
        auto proceeded = std::make_shared<bool>(false);
        const auto proceed = [this, proceeded, token] {
            if (*proceeded) return;
            *proceeded = true;
            // 等待期间被 stop()（切模块/退出）：这次启动已经作废，不要再拉 worker。
            if (token != startToken_) return;
            beginWorkerSession();
        };
        // finished 与 errorOccurred 都可能来（FailedToStart 时不发 finished），
        // 用共享标志保证后半段只跑一次。
        connect(stopper, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
                [stopper, proceed](int, QProcess::ExitStatus) {
            stopper->deleteLater();
            proceed();
        });
        connect(stopper, &QProcess::errorOccurred, this,
                [stopper, proceed](QProcess::ProcessError) {
            stopper->deleteLater();
            proceed();
        });
        // 2 s 上限，与旧 waitForFinished(2000) 一致；超时 kill 后 finished 仍会到。
        QTimer::singleShot(2000, stopper, [stopper] {
            if (stopper->state() != QProcess::NotRunning) stopper->kill();
        });
        stopper->start(QStringLiteral("systemctl"),
                       {QStringLiteral("stop"), previousUnit});
        return true;
    }
    beginWorkerSession();
    return true;
}

void ModuleWorkerClient::beginWorkerSession()
{
    process_ = new QProcess(this);
    process_->setProcessChannelMode(QProcess::SeparateChannels);
    connect(process_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this](int code, QProcess::ExitStatus) { onProcessFinished(code); });
    connect(process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) {
        onProcessError();
    });
    connect(process_, &QProcess::started, this, &ModuleWorkerClient::onProcessStarted);

    // 探测 systemd 能否管这个 unit：只有它能提供 DynamicUser 等隔离。
    // 测试可以显式要求降级（直接 spawn worker），否则装了模板 unit 的机器上
    // 单元测试会走 systemd 分支，与「不依赖已安装单元」的断言冲突。
    const bool forceDegraded =
        qEnvironmentVariableIntValue("ORANGE_PI_WORKER_FORCE_DEGRADED") == 1;
    if (forceDegraded) {
        phase_ = Phase::StartingWorker;
        startDegradedWorker();
    } else {
        phase_ = Phase::Probing;
        process_->start(QStringLiteral("systemctl"),
                        {QStringLiteral("cat"), unitName_});
    }
}

void ModuleWorkerClient::startDegradedWorker()
{
    // 降级：本机无 systemd unit 时直接起 worker。明确标记 degraded，
    // 这种情形不构成隔离证据（§0.4）。
    degraded_ = true;
    QString workerBinary = qEnvironmentVariable("ORANGE_PI_MODULE_WORKER");
    if (workerBinary.isEmpty()) {
        const QString appDir = QCoreApplication::applicationDirPath();
        const QString relative = appDir + QStringLiteral("/../libexec/orange-pi-terminal/module_worker");
        const QString installed = QStringLiteral("/opt/orange-pi-terminal/libexec/orange-pi-terminal/module_worker");
        const QString sibling = appDir + QStringLiteral("/module_worker");
        if (QFileInfo::exists(relative)) workerBinary = relative;
        else if (QFileInfo::exists(installed)) workerBinary = installed;
        else workerBinary = sibling;
    }
    // 降级模式下 worker 也走 socket；用降级 socket 名避免和 systemd 单元抢路径。
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("ORANGE_PI_WORKER_SOCKET"), socketPath_);
    process_->setProcessEnvironment(env);
    process_->start(workerBinary, {});
}

void ModuleWorkerClient::onProcessStarted()
{
    if (phase_ != Phase::StartingWorker) return;
    // 长期运行的降级 worker 已起来：开始连 socket。
    phase_ = Phase::Connecting;
    tryConnect();
}

void ModuleWorkerClient::onProcessFinished(int code)
{
    if (phase_ == Phase::Probing) {
        // `systemctl cat <unit>`：退出码 0 = unit 存在，交给 systemd 起。
        if (code == 0) {
            phase_ = Phase::StartingUnit;
            process_->start(QStringLiteral("systemctl"),
                            {QStringLiteral("start"), unitName_});
        } else {
            phase_ = Phase::StartingWorker;
            startDegradedWorker();
        }
        return;
    }
    if (phase_ == Phase::StartingUnit) {
        if (code != 0) {
            setError(QStringLiteral("WORKER_UNAVAILABLE"),
                     QString::fromUtf8(process_->readAllStandardError()).trimmed());
            finishStart(false);
            return;
        }
        phase_ = Phase::Connecting;
        tryConnect();
        return;
    }
    if (phase_ == Phase::StartingWorker || phase_ == Phase::Connecting
        || phase_ == Phase::Loading) {
        // 启动阶段/加载阶段的 worker 退出：按启动失败处理，不能假装成功。
        setError(QStringLiteral("WORKER_UNAVAILABLE"),
                 QStringLiteral("worker exited during startup"));
        finishStart(false);
        return;
    }
    // 已加载后 worker 自行退出：宿主必须存活，只报告。
    emit workerExited(code);
}

void ModuleWorkerClient::onProcessError()
{
    if (phase_ == Phase::Idle) return;
    setError(QStringLiteral("WORKER_UNAVAILABLE"),
             process_ ? process_->errorString() : QString());
    finishStart(false);
}

void ModuleWorkerClient::tryConnect()
{
    if (phase_ != Phase::Connecting) return;
    if (socket_) {
        socket_->disconnect(this);
        socket_->abort();
        socket_->deleteLater();
        socket_ = nullptr;
    }
    socket_ = new QLocalSocket(this);
    connect(socket_, &QLocalSocket::connected, this, &ModuleWorkerClient::onSocketConnected);
    connect(socket_, &QLocalSocket::errorOccurred, this, [this](QLocalSocket::LocalSocketError) {
        onSocketError();
    });
    connect(socket_, &QLocalSocket::readyRead, this, &ModuleWorkerClient::onSocketReadyRead);
    socket_->connectToServer(socketPath_);
}

void ModuleWorkerClient::onSocketError()
{
    if (phase_ == Phase::Connecting) {
        // worker 启动到 listen 之间有窗口期，重试到全局超时（不阻塞等待）。
        if (connectElapsed_.elapsed() < WorkerIpc::kTimeoutMs) {
            QTimer::singleShot(100, this, [this] { tryConnect(); });
            return;
        }
        setError(QStringLiteral("WORKER_UNAVAILABLE"),
                 socket_ ? socket_->errorString() : QString());
        finishStart(false);
        return;
    }
    if (phase_ == Phase::Loading) {
        setError(QStringLiteral("WORKER_UNAVAILABLE"),
                 socket_ ? socket_->errorString() : QString());
        finishStart(false);
    }
}

void ModuleWorkerClient::onSocketConnected()
{
    if (phase_ != Phase::Connecting) return;
    phase_ = Phase::Loading;
    loadRequestId_ = nextRequestId_++;
    // 第一条请求：加载模块库并 on_attach（§E-5：独立的 load op）。
    const QJsonObject body{{"library", libraryPath_}, {"transport", transport_}};
    if (!writeFrame(WorkerIpc::request(loadRequestId_, QStringLiteral("load"), body))) {
        finishStart(false);
    }
}

void ModuleWorkerClient::onSocketReadyRead()
{
    if (!socket_) return;
    buffer_.append(socket_->readAll());
    while (buffer_.size() >= 4) {
        const quint32 declared = quint32(quint8(buffer_[0])) | (quint32(quint8(buffer_[1])) << 8)
            | (quint32(quint8(buffer_[2])) << 16) | (quint32(quint8(buffer_[3])) << 24);
        if (declared > quint32(WorkerIpc::kMaxMessageBytes)) {
            // 超长立即断开，按 §5 的要求。
            setError(QStringLiteral("INVALID_MESSAGE"),
                     QStringLiteral("worker frame exceeds kMaxMessageBytes"));
            finishStart(false);
            stop();
            return;
        }
        if (quint32(buffer_.size()) < declared + 4) break;
        const QByteArray frame = buffer_.left(int(declared) + 4);
        buffer_.remove(0, int(declared) + 4);
        const QJsonObject message = WorkerIpc::decode(frame);
        if (message.isEmpty()) {
            // §E-4：WorkerIpc.h 要求「失败返回空对象，调用方必须当拒绝处理」。
            // 旧实现 continue 掉，最后只报 TIMEOUT，协议错误无法定位。
            setError(QStringLiteral("INVALID_MESSAGE"),
                     QStringLiteral("worker sent a malformed frame"));
            if (phase_ != Phase::Idle) {
                finishStart(false);
            } else {
                emit requestFailed(QStringLiteral("decode"), errorCode_);
            }
            stop();
            return;
        }
        dispatch(message);
    }
}

void ModuleWorkerClient::dispatch(const QJsonObject &message)
{
    const QString op = message.value(QStringLiteral("op")).toString();
    if (op == QLatin1String("reportState")) {
        const QJsonObject payload = message.value(QStringLiteral("body")).toObject();
        emit eventReceived(payload.value(QStringLiteral("type")).toString(),
                           payload.value(QStringLiteral("json")).toString());
        return;
    }
    if (op == QLatin1String("reportDownlink")) {
        const QJsonObject body = message.value(QStringLiteral("body")).toObject();
        const QByteArray payload = QByteArray::fromBase64(
            body.value(QStringLiteral("payload")).toString().toLatin1(),
            QByteArray::AbortOnBase64DecodingErrors);
        if (payload.isEmpty() || payload.size() > LaneGate::kMaxBusinessPayload) {
            emit requestFailed(QStringLiteral("downlink"), QStringLiteral("INVALID_MESSAGE"));
            return;
        }
        emit downlinkRequested(body.value(QStringLiteral("transport")).toInt(0), payload);
        return;
    }
    if (op == QLatin1String("appRequest")) {
        const QJsonObject body = message.value(QStringLiteral("body")).toObject();
        QJsonObject result;
        if (appRequestHandler_)
            result = appRequestHandler_(body);
        else
            result.insert(QStringLiteral("response"),
                          QStringLiteral("{\"ok\":false,\"error\":\"app API unavailable\"}"));
        const QJsonObject reply{
            {QStringLiteral("app_request_id"), body.value(QStringLiteral("app_request_id"))},
            {QStringLiteral("response"), result.value(QStringLiteral("response")).toString()}};
        writeFrame(WorkerIpc::request(0, QStringLiteral("appResponse"), reply));
        return;
    }

    const quint64 id = quint64(message.value(QStringLiteral("request_id")).toDouble());
    const QString code = message.value(QStringLiteral("code")).toString();
    if (phase_ == Phase::Loading && id == loadRequestId_) {
        if (code == QLatin1String("OK")) {
            phase_ = Phase::Idle;
            connectTimeout_.stop();
            // 延迟一轮事件循环再通知：避免宿主在 worker 自己的回调栈上
            // 卸载/析构本对象（unload 会 delete worker）。
            QTimer::singleShot(0, this, [this] { emit started(true, QString()); });
        } else {
            setError(code, QStringLiteral("worker refused: ") + code);
            finishStart(false);
        }
        return;
    }
    // 业务数据/动作的响应：宿主不等待，但失败必须可见。
    if (code != QLatin1String("OK") && !op.isEmpty()) {
        const QString failedOp = op;
        const QString failedCode = code;
        QTimer::singleShot(0, this, [this, failedOp, failedCode] {
            emit requestFailed(failedOp, failedCode);
        });
    }
}

void ModuleWorkerClient::onConnectTimeout()
{
    if (phase_ == Phase::Idle) return;
    setError(QStringLiteral("TIMEOUT"),
             QStringLiteral("worker did not respond within timeout"));
    finishStart(false);
}

void ModuleWorkerClient::finishStart(bool ok)
{
    connectTimeout_.stop();
    if (!ok) {
        if (lastError_.isEmpty() && !errorCode_.isEmpty())
            lastError_ = QStringLiteral("worker refused: ") + errorCode_;
        // 启动失败必须把连接与进程一起收掉，否则 isRunning() 仍为真。
        const QString code = errorCode_;
        stop();
        QTimer::singleShot(0, this, [this, code] { emit started(false, code); });
    }
}

void ModuleWorkerClient::stop()
{
    connectTimeout_.stop();
    if (socket_) {
        if (socket_->state() == QLocalSocket::ConnectedState) {
            // 尽力通知 worker 退出，不等响应（非阻塞）。
            socket_->write(WorkerIpc::encode(WorkerIpc::request(0, QStringLiteral("stop"), {})));
            socket_->flush();
        }
        socket_->disconnect(this);
        socket_->abort();
        socket_->deleteLater();
        socket_ = nullptr;
    }
    if (process_) {
        process_->disconnect(this);
        if (process_->state() != QProcess::NotRunning) process_->kill();
        process_->deleteLater();
        process_ = nullptr;
    }
    buffer_.clear();
    if (!unitName_.isEmpty()) {
        // systemctl stop 交给 detached 子进程：不阻塞 GUI 线程。
        QProcess::startDetached(QStringLiteral("systemctl"),
                                {QStringLiteral("stop"), unitName_});
    }
    phase_ = Phase::Idle;
    session_.clear();
    connectElapsed_.invalidate();
    // 让「等待 systemctl stop」的异步回调作废（见 start() 的 token）。
    ++startToken_;
}

bool ModuleWorkerClient::isRunning() const
{
    return socket_ && socket_->state() == QLocalSocket::ConnectedState;
}

bool ModuleWorkerClient::writeFrame(const QJsonObject &request)
{
    if (!socket_ || socket_->state() != QLocalSocket::ConnectedState) {
        setError(QStringLiteral("WORKER_UNAVAILABLE"));
        return false;
    }
    const QByteArray frame = WorkerIpc::encode(request);
    if (socket_->write(frame) != frame.size()) {
        setError(QStringLiteral("WRITE_FAILED"), socket_->errorString());
        return false;
    }
    socket_->flush();
    return true;
}

bool ModuleWorkerClient::sendData(const QByteArray &payload)
{
    if (!isRunning()) {
        setError(QStringLiteral("WORKER_UNAVAILABLE"));
        return false;
    }
    if (payload.size() > LaneGate::kMaxBusinessPayload) {
        setError(QStringLiteral("INVALID_MESSAGE"));
        return false;
    }
    // 业务数据的 op 是 publishSample（把数据交给模块），不是 readOwnRecords。
    // §E-1：写帧即返回；worker 的拒绝经 requestFailed 异步上报。
    const QJsonObject body{{"payload", QString::fromLatin1(payload.toBase64())}};
    return writeFrame(WorkerIpc::request(nextRequestId_++, QStringLiteral("publishSample"), body));
}

bool ModuleWorkerClient::invokeAction(const QString &action)
{
    if (!isRunning() || action.isEmpty() || action.size() > 64) {
        setError(QStringLiteral("INVALID_MESSAGE"));
        return false;
    }
    return writeFrame(WorkerIpc::request(nextRequestId_++, QStringLiteral("invokeAction"),
                                         {{"action", action}}));
}

bool ModuleWorkerClient::notifyTransport(int transport)
{
    if (transport != 1 && transport != 2) {
        setError(QStringLiteral("INVALID_MESSAGE"));
        return false;
    }
    if (!isRunning()) {
        setError(QStringLiteral("WORKER_UNAVAILABLE"));
        return false;
    }
    return writeFrame(WorkerIpc::request(nextRequestId_++, QStringLiteral("transportConnected"),
                                         {{"transport", transport}}));
}

void ModuleWorkerClient::setError(const QString &code, const QString &message)
{
    errorCode_ = code;
    if (!message.isEmpty()) lastError_ = message;
}

}  // namespace security
