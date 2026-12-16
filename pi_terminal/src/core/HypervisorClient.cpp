#include "core/HypervisorClient.h"
#include "i18n/Translations.h"

#include "core/FileApiBroker.h"
#include "core/NetworkGate.h"
#include "core/PrivacySettings.h"
#include "hypervisor/HypervisorIpc.h"
#include "hypervisor/HypervisorPaths.h"
#include "security/AuditLog.h"
#include "security/SessionManager.h"
#include "security/UserDatabase.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QLocalSocket>
#include <QProcess>
#include <QTimer>
#include <QtEndian>
#include <QUuid>

#include <unistd.h>

namespace {
QString systemdSocketPath()
{
    const QString override = qEnvironmentVariable("ORANGE_PI_HYPERVISOR_SOCKET").trimmed();
    if (!override.isEmpty()) return override;
    // 方案 §4.1 的 mt- 路径优先；迁移期回退旧路径。
    const QString next = QStringLiteral("/run/mt-hypervisor/hypervisor.sock");
    if (QFileInfo::exists(next)) return next;
    return QStringLiteral("/run/orpi-hypervisor/hypervisord.sock");
}

QString defaultBinary()
{
    const QString override = qEnvironmentVariable("ORANGE_PI_HYPERVISORD").trimmed();
    if (!override.isEmpty()) return override;
    // 安装布局统一 /opt/orange-pi-terminal：
    //   bin/ → ../libexec/orange-pi-terminal/mt-hypervisor
    // 同时保留构建树 sibling（开发直接跑 build 目录）与旧名 hypervisord 兼容。
    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList candidates{
        appDir + QStringLiteral("/../libexec/orange-pi-terminal/mt-hypervisor"),
        appDir + QStringLiteral("/../libexec/orange-pi-terminal/hypervisord"),
        appDir + QStringLiteral("/mt-hypervisor"),
        appDir + QStringLiteral("/hypervisord"),
        QStringLiteral("/opt/orange-pi-terminal/libexec/orange-pi-terminal/mt-hypervisor"),
        QStringLiteral("/opt/orange-pi-terminal/libexec/orange-pi-terminal/hypervisord"),
    };
    for (const QString &candidate : candidates) {
        if (QFileInfo(candidate).isExecutable()) return candidate;
    }
    return {};
}
}  // namespace

HypervisorClient::HypervisorClient(QObject *parent) : QObject(parent)
{
    // 本地模型档位从 QSettings 恢复（与 UI 设置页共用同一键）。
    QSettings settings;
    // 默认 fast：full 档 238 MB 超出附录 G 的体积预算，见 AdviceTextWriter.h 的说明。
    const QString saved = settings.value(QStringLiteral("advice/modelVariant"),
                                         QStringLiteral("fast")).toString();
    adviceModelVariant_ = saved == QStringLiteral("fast") ? QStringLiteral("fast")
                                                          : QStringLiteral("full");
    showPastelLogo_ = settings.value(QStringLiteral("advice/showPastelLogo"), true).toBool();
    cloudAdviceAuto_ = settings.value(QStringLiteral("advice/cloud/autoEnabled"), true).toBool();
    morningCloudBatch_ =
        settings.value(QStringLiteral("advice/cloud/morningBatch"), true).toBool();
    // 夜间语音播报默认关：夜里出建议只弹通知，不发声。
    nightAdviceSpeech_ =
        settings.value(QStringLiteral("advice/night/speech"), false).toBool();
    // v2.3：夜间推理覆盖用户数（1–5），默认只服务最近登录用户。
    // v2.3：管理员指定的夜间推理用户（QVariantList → QStringList）。
    {
        const QVariantList saved = settings.value(QStringLiteral("advice/night/userIds")).toList();
        nightUserIds_.clear();
        for (const QVariant &v : saved) {
            const QString id = v.toString().trimmed();
            if (!id.isEmpty() && !nightUserIds_.contains(id)) nightUserIds_.append(id);
        }
    }
    cloudAdviceIntervalMin_ =
        qBound(1, settings.value(QStringLiteral("advice/cloud/intervalMin"), 30).toInt(), 1440);
    // 每分钟检查一次是否到点（间隔本身是分钟级，tick 粒度 60 s 足够）。
    autoAdviceTimer_ = new QTimer(this);
    autoAdviceTimer_->setInterval(60 * 1000);
    connect(autoAdviceTimer_, &QTimer::timeout, this, &HypervisorClient::tickAutoAdvice);
    autoAdviceTimer_->start();
    // 彩蛋状态刻意不持久化：每次启动都回到「hyper 智能助手」，必须重新
    // 连点标题 5 次才会出现 pastel 形态。顺手把历史版本写进去的值清掉。
    settings.remove(QStringLiteral("advice/pastelEgg"));
    pastelEggUnlocked_ = false;
    // 方案 §4.5：L1-out 出端；无 endpoint 时 request() 立即回退本地。
    l1out_ = new L1OutClient(this);
    // 建议来源要能在正常页面看到（不只是调试页）。
    connect(this, &HypervisorClient::adviceCompleted, this,
            [this](int, const QVariantList &, const QString &source, const QString &) {
        if (adviceSource_ == source) return;
        adviceSource_ = source;
        emit stateChanged();
    });
    connect(l1out_, &L1OutClient::completed, this,
            [this](const QVariantList &items, const QString &error, const QString &requestId) {
        // 方案 §4.5：切模块/刷新后旧请求的响应不得覆盖新建议。
        if (requestId != QString::number(generation_)) {
            if (l1outPending_) { l1outPending_ = false; emit l1outPendingChanged(); }
            return;
        }
        if (!error.isEmpty()) {
            // 方案 §11.1：连续失败（可能证书被吊销/服务端不可用）要可观测。
            l1outStatus_.insert(QStringLiteral("failures"),
                                l1out_ ? l1out_->consecutiveFailures() : 0);
            l1outStatus_.insert(QStringLiteral("last_error"), error);
            emit stateChanged();
            // 云端不可用：把刚才压住的本地结果放出来，并明确告诉用户
            // 「本次由终端本地生成」—— 不能让它在云端失败后静默顶上本地文案，
            // 那样用户会误以为看的是云端建议。
            cloudFallbackNotice_ = i18n::t(QStringLiteral("云端不可用，本次由终端本地生成"));
            if (deferLocalAdvice_) {
                deferLocalAdvice_ = false;
                if (!deferredLocalAdvice_.isEmpty()) {
                    advice_ = deferredLocalAdvice_;
                    adviceSource_ = QStringLiteral("local");
                    persistAdviceRows(advice_, QStringLiteral("rule"));
                    emit adviceChanged();
                    qInfo("advice: cloud fallback, showing %d deferred local items",
                          static_cast<int>(advice_.size()));
                }
                // v2.3：云端失败后补跑本地文案（只本地、不再出端）。
                // 此前 defer 时故意跳过文案子进程，云端失败后这里补一次。
                if (!localInference_) {
                    skipCloudOnce_ = true;
                    requestLocalAdvice(true);
                }
            }
            emit stateChanged();
            emit adviceCompleted(lastModuleId_, advice_, QStringLiteral("local"),
                                 QStringLiteral("L1OUT_FALLBACK"));
            if (l1outPending_) { l1outPending_ = false; emit l1outPendingChanged(); }
            return;
        }
        l1outStatus_.insert(QStringLiteral("failures"), 0);
        l1outStatus_.insert(QStringLiteral("last_error"), QString());
        // 成功证据：edgeOnline() 只认这个时间戳，界面据此判断「云端本地 AI」可用。
        l1outStatus_.insert(QStringLiteral("last_ok_ms"),
                            QDateTime::currentMSecsSinceEpoch());
        // 出端真正成功后才推进节流时间戳（失败不占 5 min 窗口）。
        lastL1OutMs_ = QDateTime::currentMSecsSinceEpoch();
        // 方案 §4.5：这批文案来自边/云的模型，来源必须翻成 api。
        // 缺陷：旧实现只在 adviceCompleted 回调里改 adviceSource_，而用户主动
        // 请求时本地结果已经发过完成事件（adviceCompletedEmitted_=true），
        // 云端文案覆盖上来后界面仍显示「本地」——用户看不出千问有没有生效。
        // 赋值必须在 emit stateChanged() 之前，QML 才能在同一次刷新里读到。
        // 云端赢了：暂存的本地结果不再需要（它不是失败，只是被云端取代）。
        deferLocalAdvice_ = false;
        deferredLocalAdvice_.clear();
        cloudFallbackNotice_.clear();
        adviceSource_ = QStringLiteral("api");
        // 本地可能刚判过 no_advice（规则没命中），云端补上一条后状态必须回到
        // ready，否则 QML 会一边显示「当前数据没有需要提醒的异常」，一边列出建议。
        setStatus(QStringLiteral("ready"));
        emit stateChanged();
        // 顺序：先写 advice_ 再发信号，避免 QML 在同一次 stateChanged 里
        // 读到上一批（历史上有过同类 bug）。
        advice_ = items;
        // v2.3：云端结果统一写用户库（来源 api，10 分钟同规则去重）。
        persistAdviceRows(items, QStringLiteral("api"));
        emit adviceChanged();
        // 必须在 adviceChanged 之后才复位：QML 收到 pending=false 时要去读
        // advice_，先复位会让它读到上一批（空），云端建议被判成"没拿到"。
        if (l1outPending_) { l1outPending_ = false; emit l1outPendingChanged(); }
        // L1-out 的建议来自边/云端本地模型，端侧按 api 展示（方案 §4.5）。
        // 同一次推理已经发过本地结果时，这里只更新界面，不再发第二个完成事件。
        if (!adviceCompletedEmitted_) {
            adviceCompletedEmitted_ = true;
            emit adviceCompleted(lastModuleId_, items, QStringLiteral("api"), QString());
        }
        if (database_ && database_->isOpen()) {
            if (security::AuditLog *audit = database_->audit()) {
                audit->record(database_->openUserId(), security::AuditAction::L1Out,
                              QStringLiteral("hypervisor.advice"), security::AuditResult::Ok);
            }
        }
    });
    connect(l1out_, &L1OutClient::renewalCompleted, this,
            [this](bool ok, const QString &error, const QString &path) {
        l1outStatus_.insert(QStringLiteral("renewal"),
                            ok ? QStringLiteral("ok") : QStringLiteral("failed"));
        l1outStatus_.insert(QStringLiteral("renewal_error"), error);
        l1outStatus_.insert(QStringLiteral("renewal_path"), path);
        if (ok && l1out_) {
            // 续期成功后 L1OutClient **直接替换** config 里的 certFile（原文件先备份成
            // <certFile>.bak，见 L1OutClient::requestCertificateRenewal）。旧注释写的
            // 「certFile 指向 .renewed」与实现不符：那条 .renewed 路径早已废弃。
            // 这里只需要重读一次到期信息。
            const QDateTime expiry = l1out_->certificateExpiry();
            const int days = L1OutClient::daysUntil(expiry, QDateTime::currentDateTime());
            l1outCert_ = QVariantMap{
                {QStringLiteral("configured"), true},
                {QStringLiteral("expiry"), expiry.isValid() ? expiry.toMSecsSinceEpoch() : 0},
                {QStringLiteral("days_left"), days},
                {QStringLiteral("warning"), days >= 0 && days <= 30},
            };
        }
        emit stateChanged();
    });
    reconnectTimer_ = new QTimer(this);
    reconnectTimer_->setSingleShot(true);
    reconnectTimer_->setInterval(1000);
    connect(reconnectTimer_, &QTimer::timeout, this, &HypervisorClient::connectSocket);
    // 方案 §4.1：请求表每秒清扫一次。daemon 静默（不响应）时必须有兜底——
    // 只靠「响应到达时判过期」还不够：响应永不回来时，表会无界增长，而
    // 依赖回调复位的状态（busy_、refresh 的逐条推进链）会永久卡死。
    pendingSweepTimer_ = new QTimer(this);
    pendingSweepTimer_->setInterval(1000);
    connect(pendingSweepTimer_, &QTimer::timeout, this, &HypervisorClient::sweepPendingRequests);
    pendingSweepTimer_->start();
}

HypervisorClient::~HypervisorClient()
{
    stop();
}

void HypervisorClient::setSessionManager(security::SessionManager *session)
{
    if (session_ == session) return;
    session_ = session;
    if (session_) {
        connect(session_, &security::SessionManager::changed, this, &HypervisorClient::syncSession);
        connect(session_, &security::SessionManager::databaseChanged, this,
                [this](security::UserDatabase *database) { setDatabase(database); });
    }
    syncSession();
}

void HypervisorClient::setDatabase(security::UserDatabase *database)
{
    database_ = database;
    if (helloDone_ && connected_) sendDbGrant();
    // 用户库可能晚于 socket/hello 就绪（登录后才打开）；历史只从本机用户库读，
    // 库一就绪就回显，不依赖用户先点「生成建议」。
    if (helloDone_ && connected_ && database_ && database_->isOpen() && !userId_.isEmpty())
        requestAdviceHistory();
}

void HypervisorClient::syncSession()
{
    const QString nextUser = session_ ? session_->activeUserId() : QString();
    if (nextUser == userId_) return;
    userId_ = nextUser;
    helloDone_ = false;
    connected_ = false;
    advice_.clear();
    emit adviceChanged();
    // 夜间建议与历史都是「某个 subject」的数据，换用户必须清，
    // 否则新用户会看到上一位的健康趋势（syncSession 原来只清 advice_）。
    nightAdvice_.clear();
    emit nightAdviceChanged();
    adviceHistory_.clear();
    adviceHistoryError_.clear();
    emit adviceHistoryChanged();
    if (socket_) {
        socket_->abort();
        socket_->deleteLater();
        socket_ = nullptr;
    }
    pending_.clear();
    // 换用户/换会话：让所有在途的兜底定时器失效。
    ++adviceRequestSeq_;
    // 未连接期间缓存的 record 属于上一个用户：切换会话时必须一并清空，
    // 否则新用户 hello 成功后 flushPendingRecords() 会把这些记录以新用户的
    // session 发出去，HV 按新用户 subject 入库（§5.10「迟到事件不得挂到新用户」）。
    if (!pendingRecords_.isEmpty()) {
        qWarning("hypervisor client: dropping %lld pending records from previous session",
                 static_cast<long long>(pendingRecords_.size()));
        pendingRecords_.clear();
    }
    if (!started_) {
        setStatus(userId_.isEmpty() ? QStringLiteral("waiting_login") : QStringLiteral("connecting"));
        return;
    }
    if (userId_.isEmpty()) {
        setStatus(QStringLiteral("waiting_login"));
        return;
    }
    ensureProcess();
    connectSocket();
}

void HypervisorClient::start()
{
    if (started_) return;
    started_ = true;
    stopping_ = false;
    syncSession();
    ensureProcess();
    connectSocket();
}

void HypervisorClient::stop()
{
    stopping_ = true;
    started_ = false;
    if (reconnectTimer_) reconnectTimer_->stop();
    if (socket_) {
        socket_->abort();
        delete socket_;
        socket_ = nullptr;
    }
    pending_.clear();
    if (process_) {
        process_->terminate();
        if (!process_->waitForFinished(1500)) process_->kill();
        delete process_;
        process_ = nullptr;
    }
    connected_ = false;
    helloDone_ = false;
}

void HypervisorClient::ensureProcess()
{
    if (stopping_) return;
    // 系统级 socket 存在时由 socket activation 拉起服务，宿主不再自己 spawn。
    const QString systemSocket = systemdSocketPath();
    if (QFileInfo::exists(systemSocket)) {
        socketPath_ = systemSocket;
        return;
    }
    // 用户级 systemd socket：mt- 新路径优先，旧 orpi- 路径回退。
    const QString userSocket = hypervisor::defaultSocketPath();
    if (QFileInfo::exists(userSocket)) {
        socketPath_ = userSocket;
        return;
    }
    const QString legacySocket = hypervisor::legacySocketPathForUid(static_cast<quint32>(::getuid()));
    if (QFileInfo::exists(legacySocket)) {
        socketPath_ = legacySocket;
        return;
    }
    if (process_ && process_->state() != QProcess::NotRunning) return;
    const QString binary = defaultBinary();
    if (binary.isEmpty()) {
        setStatus(QStringLiteral("unavailable"), QStringLiteral("hypervisord not found"));
        return;
    }
    if (socketPath_.isEmpty()) socketPath_ = hypervisor::defaultSocketPath();
    process_ = new QProcess(this);
    process_->setProgram(binary);
    QString dataRoot = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (dataRoot.isEmpty()) dataRoot = QDir::homePath() + QStringLiteral("/.local/share/orange-pi-terminal");
    const QString outbox = dataRoot + QStringLiteral("/hypervisor/outbox.jsonl");
    // 显式传 --state-dir：不传的话 daemon 用 XDG 默认目录，而 systemd 单元
    // 用的是 /var/lib/orange-pi-terminal —— 同一台机器会出现两套 device-salt，
    // subject 前后不一致（历史聚合对不上、§11.4「subject 稳定」被破坏）。
    // 优先跟随系统级部署的 state dir（若存在且可读），否则退回用户级默认。
    QString stateDir = hypervisor::DeviceIdentity::defaultStateDir();
    const QString systemStateDir = QStringLiteral("/var/lib/orange-pi-terminal");
    // 只有当前用户真的能读系统级 device-salt（systemd 服务以 root/mt-hypervisor 组
    // 运行时是 0600 root:mt-hypervisor）才跟系统 state dir 对齐；仅 exists() 为真
    // 但在用户会话不可读时，spawn 出来的用户 daemon 会因读不到 salt 而无法签名 hello。
    const QFileInfo systemSalt(systemStateDir + QStringLiteral("/device-salt"));
    if (systemSalt.exists() && systemSalt.isReadable()) stateDir = systemStateDir;
    process_->setArguments({QStringLiteral("--socket"), socketPath_,
                            QStringLiteral("--outbox"), outbox,
                            QStringLiteral("--state-dir"), stateDir});
    process_->setProcessChannelMode(QProcess::ForwardedChannels);
    connect(process_, &QProcess::errorOccurred, this, [this](auto) {
        setStatus(QStringLiteral("unavailable"), process_ ? process_->errorString() : QString());
    });
    process_->start();
    setStatus(QStringLiteral("starting"));
}

void HypervisorClient::connectSocket()
{
    if (stopping_ || !started_) return;
    // 未登录也要连：只收 daemon 的夜间推理广播（不发 hello，不建会话），
    // 否则登录页收不到「不登录也弹」的通知。
    if (userId_.isEmpty()) setStatus(QStringLiteral("waiting_login"));
    if (socket_ && socket_->state() == QLocalSocket::ConnectedState) return;
    if (!socket_) {
        socket_ = new QLocalSocket(this);
        connect(socket_, &QLocalSocket::connected, this, &HypervisorClient::onSocketConnected);
        connect(socket_, &QLocalSocket::readyRead, this, &HypervisorClient::onReadyRead);
        connect(socket_, &QLocalSocket::disconnected, this,
                [this] { onSocketDisconnected(QStringLiteral("disconnected")); });
        connect(socket_, &QLocalSocket::errorOccurred, this,
                [this](auto) { onSocketDisconnected(socket_ ? socket_->errorString() : QString()); });
    }
    if (socket_->state() == QLocalSocket::UnconnectedState) {
        setStatus(QStringLiteral("connecting"));
        qInfo("hypervisor client: connecting %s", qPrintable(socketPath_));
        socket_->connectToServer(socketPath_);
    }
}

void HypervisorClient::scheduleReconnect()
{
    if (stopping_ || !started_) return;
    if (reconnectTimer_ && !reconnectTimer_->isActive()) {
        // 1 s → 5 s → 30 s（封顶），成功后由 onSocketConnected 清零。
        static const int kBackoffMs[] = {1000, 5000, 30000};
        const int index = qMin(reconnectAttempts_, 2);
        reconnectTimer_->setInterval(kBackoffMs[index]);
        ++reconnectAttempts_;
        reconnectTimer_->start();
    }
}

void HypervisorClient::onSocketConnected()
{
    reconnectAttempts_ = 0;
    connected_ = true;
    // 排障必需：L1-out 的特征按会话用户的假名取数，uid 不对就永远是 NO_DATA。
    // 只打「有没有」时无法判断是「未登录」还是「登录成了别的名字」，实测为此
    // 排查了多轮；这里直接打明文（终端本身就在本机，日志不进云端）。
    qInfo("hypervisor client: connected (user=%s)",
          userId_.isEmpty() ? "-" : qPrintable(userId_));
    buffer_.clear();
    assembler_.clear();
    sendHello();
}

void HypervisorClient::onSocketDisconnected(const QString &error)
{
    connected_ = false;
    helloDone_ = false;
    assembler_.clear();
    if (socket_) {
        socket_->deleteLater();
        socket_ = nullptr;
    }
    pending_.clear();
    // 历史页的 loading 只由回调复位，断线时回调永远不会来 → 页面永久转圈。
    // 这里显式收尾并记下原因，UI 才能显示「因断线未取到」而不是一直等。
    adviceHistoryLoading_ = false;
    adviceHistoryError_ = QStringLiteral("disconnected");
    pendingAdviceRequestId_.clear();
    emit adviceHistoryChanged();
    if (!stopping_ && !userId_.isEmpty()) {
        setStatus(QStringLiteral("disconnected"), error);
        scheduleReconnect();
    }
}

void HypervisorClient::ensureIdentity()
{
    if (!deviceKey_.isEmpty()) return;
    QString error;
    // 顺序：显式文件 →（仅系统级）共享 device-key → 本地 key → 本地 salt 派生。
    // 用户级 daemon 用的是自己的 state-dir key；此时读系统 key 会签错。
    const bool systemScoped = hypervisor::isSystemScopedSocket(socketPath_);
    const QString explicitPath = qEnvironmentVariable("ORANGE_PI_HV_DEVICE_KEY_FILE").trimmed();
    if (!explicitPath.isEmpty())
        deviceKey_ = hypervisor::DeviceIdentity::readDeviceKeyFile(explicitPath, &error);
    if (deviceKey_.isEmpty() && systemScoped) {
        const QString systemKey = QStringLiteral("/var/lib/orange-pi-terminal/device-key");
        if (QFileInfo::exists(systemKey))
            deviceKey_ = hypervisor::DeviceIdentity::readDeviceKeyFile(systemKey, &error);
    }
    if (deviceKey_.isEmpty()) {
        const QString localKey =
            hypervisor::DeviceIdentity::defaultStateDir() + QStringLiteral("/device-key");
        if (QFileInfo::exists(localKey))
            deviceKey_ = hypervisor::DeviceIdentity::readDeviceKeyFile(localKey, &error);
    }
    if (deviceKey_.isEmpty() && identity_.valid()) deviceKey_ = identity_.deviceKey();
    if (deviceKey_.isEmpty()
        && identity_.loadOrCreate(hypervisor::DeviceIdentity::defaultStateDir(), &error)) {
        deviceKey_ = identity_.deviceKey();
    }
    if (deviceKey_.isEmpty())
        qWarning("hypervisor client: device-key unavailable: %s", qPrintable(error));
}

void HypervisorClient::startHelloRefresh()
{
    if (!helloRefreshTimer_) {
        helloRefreshTimer_ = new QTimer(this);
        // 比 exp 的 24 h 提前 4 h，留出重连/重试窗口。
        helloRefreshTimer_->setInterval(20LL * 60 * 60 * 1000);
        connect(helloRefreshTimer_, &QTimer::timeout, this, [this] {
            if (connected_) sendHello();
        });
    }
    helloRefreshTimer_->start();
    if (!healthTimer_) {
        healthTimer_ = new QTimer(this);
        healthTimer_->setInterval(30 * 1000);
        connect(healthTimer_, &QTimer::timeout, this, [this] {
            if (connected_ && helloDone_) {
                refreshHealth();
                // 顺带刷新可推理指标数：数据由模块上报后才出现，
                // 缓存为 0 会让「提建议」误判无可推理数据。
                refreshFeatureCount();
            }
        });
    }
    healthTimer_->start();
}

void HypervisorClient::sendHello()
{
    if (!socket_ || socket_->state() != QLocalSocket::ConnectedState) return;
    if (userId_.isEmpty()) {
        setStatus(QStringLiteral("waiting_login"));
        return;
    }
    ensureIdentity();
    // 方案 §4.1：hello {session, uid, exp, sig}；sig 不可用时退回旧 user_id 形态。
    // 取 20 h 而不是 daemon 允许的上限 24 h：daemon 的判定是严格的
    // `exp > now + 24h → hello exp too far`，宿主一旦取满 24 h，两边时钟只要
    // 差几毫秒（甚至同一次握手里 now 往后走了一格）就会被判过期，
    // 表现为「connected 之后 hello failed NOT_AUTHORIZED hello exp too far」，
    // 整条建议链路静默失效。留 4 h 余量，与 startHelloRefresh() 的刷新周期一致。
    const qint64 exp = QDateTime::currentMSecsSinceEpoch() + 20LL * 60 * 60 * 1000;
    const QString sessionId = hypervisor::ipc::newId();
    QJsonObject params{{QStringLiteral("uid"), userId_},
                       {QStringLiteral("protocol_versions"), QJsonArray{1}},
                       {QStringLiteral("locale"), QStringLiteral("zh-CN")},
                       {QStringLiteral("client"), QStringLiteral("terminal_core")}};
    const QString sig = hypervisor::DeviceIdentity::signHello(deviceKey_, sessionId, userId_, exp);
    if (!sig.isEmpty()) {
        params.insert(QStringLiteral("session"), sessionId);
        params.insert(QStringLiteral("exp"), static_cast<double>(exp));
        params.insert(QStringLiteral("sig"), sig);
    }
    sendRequest(QStringLiteral("hello"), params, [this](const QJsonObject &response) {
        if (response.value(QStringLiteral("ok")).toBool()) {
            qInfo("hypervisor client: hello ok");
            helloDone_ = true;
            refreshFeatureCount();
            setStatus(QStringLiteral("ready"));
            refreshHealth();
            startHelloRefresh();
            flushPendingRecords();
            sendAccessGrants();
            sendDbGrant();
            // 登录/重连成功后立刻回显当前用户的历史建议；否则助手里历史为空，
            // 必须等用户点一次「生成建议」或手动刷新才发现数据还在。
            if (database_ && database_->isOpen()) requestAdviceHistory();
            // 开关状态只在宿主持久化；每次 hello 后补发一次给 daemon。
            pushPrivacy();
            // 模型档位同样在 host 侧持久化：daemon 重启后 UI 显示 fast 而 daemon 是 full，
            // 必须在 hello 后补发（§4.3 档位切换）。
            pushAdviceModelVariant();
            // 夜间自动推理开关/时段同样在 host 侧持久化，hello 后补发。
            pushNightAdvice();
            // v2.3：登录后把夜间未登录时暂存在设备库的建议补写进用户库。
            persistNightStaging();
        } else {
            const QString message = response.value(QStringLiteral("error")).toObject()
                                        .value(QStringLiteral("message")).toString();
            const QString code = response.value(QStringLiteral("error")).toObject()
                                     .value(QStringLiteral("code")).toString();
            qWarning("hypervisor client: hello failed %s %s",
                     qPrintable(code), qPrintable(message));
            setStatus(QStringLiteral("error"), message);
        }
    });
}

void HypervisorClient::setPrivacySettings(PrivacySettings *privacy)
{
    if (privacy_ == privacy) return;
    privacy_ = privacy;
    if (!privacy_) return;
    // 方案 §8.5：演示环境显式开启群体分析时，把操作者写进当前用户审计。
    connect(privacy_, &PrivacySettings::auditRequested, this,
            [this](const QString &action, const QString &operatorId) {
        if (!database_ || !database_->isOpen()) return;
        if (security::AuditLog *audit = database_->audit()) {
            audit->record(database_->openUserId(), security::AuditAction::SetPrivacy,
                          action, security::AuditResult::Ok);
        }
        qInfo("privacy: %s by %s", qPrintable(action), qPrintable(operatorId));
    });
    // 方案 §8.3：隐私开关变更写审计（只记动作，不记值），并下发给 daemon。
    connect(privacy_, &PrivacySettings::changed, this, [this] {
        pushPrivacy();
        if (!database_ || !database_->isOpen()) return;
        if (security::AuditLog *audit = database_->audit()) {
            audit->record(database_->openUserId(), security::AuditAction::SetPrivacy,
                          QStringLiteral("privacy.toggle"), security::AuditResult::Ok);
        }
    });
}

void HypervisorClient::pushPrivacy()
{
    if (!helloDone_ || !connected_ || !privacy_) return;
    sendRequest(QStringLiteral("privacy.set"),
                QJsonObject{{QStringLiteral("personalization"), privacy_->personalizationEnabled()},
                            {QStringLiteral("group_analytics"), privacy_->groupAnalyticsEnabled()},
                            {QStringLiteral("l1_out"), privacy_->l1OutEnabled()}},
                nullptr);
}

QVariantMap HypervisorClient::renewL1OutCertificate()
{
    if (!l1out_)
        return {{QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("l1out not configured")}};
    // 异步：提交成功返回 submitted，结果通过 l1outStatus.renewal 回填。
    const bool submitted = l1out_->requestCertificateRenewal();
    if (!submitted)
        return {{QStringLiteral("ok"), false},
                {QStringLiteral("error"), l1out_->lastError()},
                {QStringLiteral("certificate"), l1outCert_}};
    return {{QStringLiteral("ok"), true},
            {QStringLiteral("status"), QStringLiteral("submitted")},
            {QStringLiteral("certificate"), l1outCert_}};
}

void HypervisorClient::setL1OutConfig(const L1OutClient::Config &config)
{
    if (!l1out_) l1out_ = new L1OutClient(this);
    l1out_->setConfig(config);
    // 方案 §0.2-12：证书到期检查 + 自动续期（边侧 POST /v1/cert/renew）。
    const QDateTime expiry = l1out_->certificateExpiry();
    const int days = L1OutClient::daysUntil(expiry, QDateTime::currentDateTime());
    l1outCert_ = QVariantMap{
        {QStringLiteral("configured"), !config.certFile.isEmpty()},
        {QStringLiteral("expiry"), expiry.isValid() ? expiry.toMSecsSinceEpoch() : 0},
        {QStringLiteral("days_left"), days},
        {QStringLiteral("warning"), days >= 0 && days <= 30},
    };
    l1outStatus_ = QVariantMap{
        {QStringLiteral("configured"), l1out_->configured()},
        {QStringLiteral("failures"), l1out_->consecutiveFailures()},
        {QStringLiteral("last_error"), l1out_->lastError()},
        {QStringLiteral("renewal"), QStringLiteral("idle")},
    };
    // 方案 §0.2-12：到期前 30 天自动续期（每天最多尝试一次）。
    // 「每天最多一次」由 QSettings 的 last-renewal-attempt 判定；本函数只在启动时
    // 被调用一次，所以还要排一个 24 h 的检查，否则常驻不重启的终端永远只有
    // 开机那天尝试过（开机时距到期 >30 天时甚至一次都不会尝试）。
    checkCertificateRenewal();
    scheduleDailyRenewalCheck();
    emit stateChanged();
}

void HypervisorClient::checkCertificateRenewal()
{
    if (!l1out_ || !l1out_->configured() || stopping_) return;
    const QDateTime expiry = l1out_->certificateExpiry();
    const int days = L1OutClient::daysUntil(expiry, QDateTime::currentDateTime());
    QSettings settings;
    const QString lastAttempt = settings.value(QStringLiteral("l1out/last-renewal-attempt"))
                                    .toString();
    if (!L1OutClient::renewalDue(days, lastAttempt, QDate::currentDate())) return;
    settings.setValue(QStringLiteral("l1out/last-renewal-attempt"),
                      QDate::currentDate().toString(Qt::ISODate));
    settings.sync();
    qInfo("l1out: certificate renewal due (days_left=%d), submitting", days);
    l1out_->requestCertificateRenewal();
}

void HypervisorClient::scheduleDailyRenewalCheck()
{
    if (!renewalTimer_) {
        renewalTimer_ = new QTimer(this);
        renewalTimer_->setSingleShot(true);
        connect(renewalTimer_, &QTimer::timeout, this, [this] {
            // 先续期、再排下一次：中途换证书/失败都不影响明天的重试。
            checkCertificateRenewal();
            scheduleDailyRenewalCheck();
        });
    }
    renewalTimer_->start(24LL * 60 * 60 * 1000);
}

void HypervisorClient::setAccessGrantsProvider(std::function<QJsonArray()> provider)
{
    accessGrantsProvider_ = std::move(provider);
    if (helloDone_ && connected_) sendAccessGrants();
}

void HypervisorClient::refreshAccessGrants()
{
    if (helloDone_ && connected_) sendAccessGrants();
}

void HypervisorClient::sendAccessGrants()
{
    if (!helloDone_ || !connected_ || !accessGrantsProvider_) return;
    const QJsonArray grants = accessGrantsProvider_();
    QJsonObject params;
    params.insert(QStringLiteral("grants"), grants);
    sendRequest(QStringLiteral("access.set"), params, [](const QJsonObject &response) {
        if (response.value(QStringLiteral("ok")).toBool()) return;
        const QString code = response.value(QStringLiteral("error")).toObject()
                                 .value(QStringLiteral("code")).toString();
        qWarning("hypervisor client: access.set failed: %s", qPrintable(code));
    });
}

void HypervisorClient::sendDbGrant()
{
    if (!helloDone_ || !connected_) return;
    if (!session_ || !database_ || !database_->isOpen()) return;
    // WAL 模式下只读 bind mount 不能创建 -shm：先 checkpoint，HV 用 immutable 打开。
    // 授权窗口内关闭自动 checkpoint，避免宿主写入触发 checkpoint 改主库。
    database_->setAutoCheckpoint(false);
    database_->checkpoint();
    // 方案 §6.5：只在授权窗口内保持关闭；窗口（5 min）结束后恢复自动 checkpoint，
    // 否则 WAL 会无界增长（v19 修复）。
    if (!dbGrantRestoreTimer_) {
        dbGrantRestoreTimer_ = new QTimer(this);
        dbGrantRestoreTimer_->setSingleShot(true);
        connect(dbGrantRestoreTimer_, &QTimer::timeout, this, [this] {
            if (database_ && database_->isOpen()) database_->setAutoCheckpoint(true);
        });
    }
    dbGrantRestoreTimer_->start(330000);
    QByteArray key = session_->databaseKey();
    const QString path = database_->databasePath();
    if (key.size() != 32 || path.isEmpty()) {
        key.fill('\0');
        return;
    }
    QJsonObject params{{QStringLiteral("db_path"), path},
                       {QStringLiteral("key_b64"), QString::fromLatin1(key.toBase64())},
                       {QStringLiteral("ttl_ms"), 300000}};
    key.fill('\0');
    sendRequest(QStringLiteral("db.grant"), params, [this](const QJsonObject &response) {
        if (response.value(QStringLiteral("ok")).toBool()) return;
        const QString code = response.value(QStringLiteral("error")).toObject()
                                 .value(QStringLiteral("code")).toString();
        // 库还没建好/没有记录时 STORAGE_UNAVAILABLE 是正常的，不刷日志。
        if (code != QLatin1String("STORAGE_UNAVAILABLE"))
            qWarning("hypervisor client: db.grant failed: %s", qPrintable(code));
    });
}

QString HypervisorClient::sendRequest(const QString &method, const QJsonObject &params,
                                      Callback callback, int timeoutMs)
{
    if (!socket_ || socket_->state() != QLocalSocket::ConnectedState) {
        qWarning().noquote() << "sendRequest: socket unavailable for" << method;
        if (callback) callback(hypervisor::ipc::failure(QString(), QStringLiteral("INTERNAL"),
                                                       QStringLiteral("socket unavailable")));
        return {};
    }
    const QString id = hypervisor::ipc::newId();
    QString error;
    // 方案 §4.1：超 64 KiB 自动分片。
    const QVector<QByteArray> frames = hypervisor::ipc::encodeFragments(
        hypervisor::ipc::request(id, method, params), &error);
    if (frames.isEmpty()) {
        qWarning().noquote() << "sendRequest: encode failed for" << method << error;
        // 旧实现这里只是 pending_.remove(id) 就返回：回调永远不会被调用，调用方
        // 的 loading 状态永远不复位。与 socket 不可用对齐成「立即失败回调」。
        if (callback) callback(hypervisor::ipc::failure(id, QStringLiteral("INTERNAL"),
                                                       QStringLiteral("encode failed")));
        return {};
    }
    // 先登记再写：write() 可能在返回前排空内核缓冲并触发 readyRead。
    pending_.insert(id, std::move(callback), timeoutMs);
    for (const QByteArray &frame : frames) socket_->write(frame);
    socket_->flush();
    return id;
}

void HypervisorClient::cancelRequest(const QString &id)
{
    if (id.isEmpty()) return;
    pending_.erase(id);
}

void HypervisorClient::sweepPendingRequests()
{
    const QVector<Callback> expired = pending_.takeExpired();
    for (const Callback &callback : expired) {
        if (!callback) continue;
        // TIMEOUT 走与 daemon 错误同一条回调路径：调用方不必区分「没回」与「回了错误」。
        callback(hypervisor::ipc::failure(QString(), QStringLiteral("TIMEOUT"),
                                          QStringLiteral("request timed out")));
    }
}

void HypervisorClient::onReadyRead()
{
    if (!socket_) return;
    buffer_ += socket_->readAll();
    while (buffer_.size() >= 4) {
        const quint32 declared = qFromLittleEndian<quint32>(buffer_.constData());
        if (declared == 0 || declared > static_cast<quint32>(hypervisor::ipc::kMaxFrameBytes)) {
            onSocketDisconnected(QStringLiteral("invalid frame"));
            return;
        }
        if (buffer_.size() < static_cast<int>(declared) + 4) break;
        const QByteArray frame = buffer_.left(static_cast<int>(declared) + 4);
        buffer_.remove(0, static_cast<int>(declared) + 4);
        QString error;
        const QJsonObject decoded = hypervisor::ipc::decode(frame, &error);
        if (decoded.isEmpty()) continue;
        bool complete = false;
        const QJsonObject response = assembler_.feed(decoded, &complete, &error);
        if (!complete || response.isEmpty()) continue;
        const QString id = response.value(QStringLiteral("id")).toString();
        // 方案 §4.1：已超时摘掉的请求，其响应必须整帧丢弃。它们不再属于 pending_，
        // 若继续往下走会掉进「daemon 主动推送帧」分支，被当成 night advice 或
        // async advice push 处理 —— 比崩溃更隐蔽的错误（串数据）。
        if (pending_.consumeLate(id)) {
            qWarning().noquote() << "hypervisor client: dropping late response (request timed out)";
            continue;
        }
        HypervisorRequestTable::Callback callback;
        if (pending_.take(id, &callback) && callback) { callback(response); continue; }
        // 方案 §4.3：异步建议的主动帧（服务端发起，id 不在 pending_ 里）。
        const QJsonObject pushResult = response.value(QStringLiteral("result")).toObject();
        // 夜间自动推理：daemon 广播（不绑定会话），未登录也要弹通知。
        if (pushResult.value(QStringLiteral("night")).toBool()) {
            const QJsonObject advice = pushResult.value(QStringLiteral("advice")).toObject();
            QVariantList items;
            QString firstText;
            QString firstRisk;
            for (const QJsonValue &value : advice.value(QStringLiteral("items")).toArray()) {
                const QJsonObject item = value.toObject();
                const QString text = item.value(QStringLiteral("text")).toString();
                if (text.isEmpty()) continue;
                if (firstText.isEmpty()) {
                    firstText = text;
                    firstRisk = item.value(QStringLiteral("risk")).toString();
                }
                QVariantMap row;
                row.insert(QStringLiteral("text"), text);
                row.insert(QStringLiteral("risk"), item.value(QStringLiteral("risk")).toString());
                row.insert(QStringLiteral("confidence"), item.value(QStringLiteral("confidence")).toDouble());
                row.insert(QStringLiteral("generated_at"), item.value(QStringLiteral("generated_at")).toDouble());
                row.insert(QStringLiteral("ruleId"), item.value(QStringLiteral("rule_id")).toString());
                row.insert(QStringLiteral("metric"), item.value(QStringLiteral("metric")).toString());
                row.insert(QStringLiteral("module_id"),
                           advice.value(QStringLiteral("module_id")).toInt());
                items.append(row);
            }
            nightAdvice_ = items;
            // v2.3：夜间建议同样进用户库（设备库只做未登录暂存）。
            persistAdviceRows(items, QStringLiteral("rule"));
            // 已进库：清掉该用户暂存，避免登录后 persistNightStaging 重复写入。
            sendRequest(QStringLiteral("advice.staging.clear"), {}, nullptr);
            qInfo("night advice received: items=%lld", static_cast<long long>(items.size()));
            emit nightAdviceChanged();
            if (!firstText.isEmpty()) {
                emit nightAdviceReady(firstText, firstRisk,
                                      pushResult.value(QStringLiteral("edge_reachable")).toBool(),
                                      advice.value(QStringLiteral("module_id")).toInt());
            }
            continue;
        }
        const QString pushRequestId = pushResult.value(QStringLiteral("request_id")).toString();
        if (!pendingAdviceRequestId_.isEmpty() && pushRequestId == pendingAdviceRequestId_) {
            pendingAdviceRequestId_.clear();
            // 顺序：先把内容写进 advice_，再结束推理态。
            // onLocalInferenceChanged 是同一次 stateChanged 里同步跑的，它会
            // 立刻读 advice 判断「本次有没有建议」；先发信号会让它读到推送前
            // 的旧值（空），于是明明拿到 1 条也判成「本次没有新的建议」。
            applyAdvicePayload(pushResult.value(QStringLiteral("advice")).toObject());
            // 出端必须在结束推理态之前启动：QML 的 onLocalInferenceChanged 是
            // 同步跑的，它靠 l1outPending 决定「要不要等云端」。放在后面启动，
            // QML 读到 false，就会立刻弹「没有需要提醒的异常」，随后云端建议
            // 又冒出来 —— 用户看到的就是「先报没数据、再给建议」。
            maybeRequestL1Out(generation_);
            localInference_ = false; emit localInferenceChanged();
            emit stateChanged();
        }
    }
}

void HypervisorClient::maybeRequestL1Out(int generation)
{
    // v2.3：云端失败后补跑本地文案的那一轮不再出端（否则会再打一次云端）。
    if (skipCloudOnce_) {
        skipCloudOnce_ = false;
        qInfo("l1out: skip (local-text fallback after cloud failure)");
        return;
    }
    // 出端这条路上每个 return 都必须留痕：历史上「点了提建议但没有云端文案」
    // 排查了整条链路，最后发现是 NO_ADVICE 分支根本没调用这里。没有日志时
    // 只能靠边/云日志反推，成本极高。
    if (!l1out_ || !privacy_) {
        qInfo("l1out: skip (client or privacy settings not wired)");
        return;
    }
    // 方案 §0.2/§4.5：个性化关闭后只给本地建议，L1-out 也不出端。
    if (!L1OutClient::allowed(l1out_->configured(), privacy_->l1OutEnabled())) {
        qInfo("l1out: skip (configured=%d l1Out=%d)",
              l1out_->configured() ? 1 : 0, privacy_->l1OutEnabled() ? 1 : 0);
        return;
    }
    if (!gate_ || !gate_->allow(QStringLiteral("advice"))) {
        qInfo("l1out: skip (advice channel disabled by network policy)");
        return;
    }
    // features.req 只接受 5m / 1h / 24h 三档（HypervisorEngine::features）。
    // 这里固定用 24h：L1-out 要的是「趋势」（§4.5 示例甚至是 7 天），而 5 min
    // 窗口在真实使用里经常是空的 —— 模块没上报、用户刚打开页面、隔了半小时
    // 再点，features.req 直接 NO_DATA，出端永不触发，界面上看不出原因。
    // 24h 既保证有样本算斜率，也在 daemon 支持的档位内。
    const qint64 supportableWindow = 24LL * 60 * 60 * 1000;
    // 立刻置位：features.req 是异步 IPC，等它的回调再置位，QML 早就把这个
    // 属性读成 false 了（onLocalInferenceChanged 与本次调用在同一轮事件循环里
    // 同步执行），于是判成「没有建议」先弹窗，云端结果随后才到。
    if (!l1outPending_) { l1outPending_ = true; emit l1outPendingChanged(); }
    sendRequest(QStringLiteral("features.req"),
                QJsonObject{{QStringLiteral("module_id"), lastModuleId_},
                            {QStringLiteral("window_ms"), supportableWindow}},
                [this, generation, supportableWindow](const QJsonObject &response) {
        if (generation != generation_) return;
        if (!response.value(QStringLiteral("ok")).toBool()) {
            // 出端链路失败要留痕，否则「点了建议但没有云端结果」无从排查。
            qWarning("l1out: features.req failed: %s",
                     qPrintable(response.value(QStringLiteral("error")).toObject()
                                    .value(QStringLiteral("code")).toString()));
            if (l1outPending_) { l1outPending_ = false; emit l1outPendingChanged(); }
            return;
        }
        const QJsonArray metrics = response.value(QStringLiteral("result")).toObject()
                                       .value(QStringLiteral("metrics")).toArray();
        if (metrics.isEmpty()) {
            // 窗口里没有可出端的特征：要么真的没数据，要么窗口选得不对。
            qInfo("l1out: skip (no metrics in window, module=%d window=%lld)",
                  lastModuleId_, static_cast<long long>(supportableWindow));
            if (l1outPending_) { l1outPending_ = false; emit l1outPendingChanged(); }
            return;
        }
        // 方案 §4.5：相同指标不重复出端；否则至少间隔 5 min。
        // 例外：用户自己在建议页点了「提建议」—— 他要的就是重算，
        // 不能因为「和上次一样」就直接返回，那样连点两次会第二次什么都不做。
        const QByteArray signature = L1OutClient::payloadSignature(metrics);
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (!adviceRequestByUser_
            && L1OutClient::throttled(now, lastL1OutMs_, lastL1OutSignature_, signature)) {
            qInfo("l1out: skip (throttled, same signature within 5 min)");
            if (l1outPending_) { l1outPending_ = false; emit l1outPendingChanged(); }
            return;
        }
        qInfo("l1out: sending %d metrics (module=%d window=%lld)",
              static_cast<int>(metrics.size()), lastModuleId_,
              static_cast<long long>(supportableWindow));
        // 只记录签名用于去重；时间戳等请求真正成功后再推进 —— 否则一次网络
        // 抖动会白占 5 min 窗口，用户在这段时间里点建议不会补发。
        lastL1OutSignature_ = signature;
        // v2.3：手动出网逐次征询（不记住选择）。用户点了「提建议」才问，
        // 自动云推理/夜间/清晨补报不打扰用户。同意后原样发出这批指标。
        if (adviceRequestByUser_) {
            consentPending_ = true;
            consentSignature_ = signature;
            consentMetrics_ = metrics;
            consentGeneration_ = generation;
            consentModuleId_ = lastModuleId_;
            if (l1outPending_) { l1outPending_ = false; emit l1outPendingChanged(); }
            emit cloudConsentRequested(lastModuleId_);
            qInfo("l1out: awaiting user consent (module=%d)", lastModuleId_);
            return;
        }
        // 带上当前模块：边/云返回的建议行需要 module_id 才能被 QML 的
        // 忽略规则与未读计数正确处理（否则恒为 0，忽略按钮对该行无效）。
        l1out_->request(metrics, QStringLiteral("zh-CN"), QString::number(generation),
                        lastModuleId_);
    });
}

void HypervisorClient::respondCloudConsent(bool allow)
{
    if (!consentPending_) return;
    consentPending_ = false;
    const int generation = consentGeneration_;
    const QJsonArray metrics = consentMetrics_;
    const QByteArray signature = consentSignature_;
    const int moduleId = consentModuleId_;
    consentGeneration_ = -1;
    consentModuleId_ = 0;
    consentMetrics_ = QJsonArray();
    consentSignature_.clear();
    if (!allow) {
        qInfo("l1out: user declined egress (module=%d), staying local", moduleId);
        emit cloudAdviceStateChanged();
        return;
    }
    if (!l1out_ || generation != generation_) {
        qInfo("l1out: consent granted but request is stale, dropping");
        return;
    }
    lastL1OutSignature_ = signature;
    if (!l1outPending_) { l1outPending_ = true; emit l1outPendingChanged(); }
    qInfo("l1out: user consented, sending %d metrics (module=%d)",
          static_cast<int>(metrics.size()), moduleId);
    l1out_->request(metrics, QStringLiteral("zh-CN"), QString::number(generation), moduleId);
}

void HypervisorClient::setStatus(const QString &status, const QString &error)
{
    const bool changed = status_ != status || lastError_ != error;
    status_ = status;
    lastError_ = error;
    if (changed) emit stateChanged();
}

void HypervisorClient::requestExportAdvice()
{
    exportTruncated_ = false;
    if (!database_ || !database_->isOpen()) {
        emit exportFinished(false, QStringLiteral("no user database"));
        return;
    }
    QJsonArray items;
    for (const QVariant &value : advice_) {
        const QVariantMap row = value.toMap();
        items.append(QJsonObject{{QStringLiteral("text"), row.value(QStringLiteral("text")).toString()},
                                 {QStringLiteral("risk"), row.value(QStringLiteral("risk")).toString()},
                                 {QStringLiteral("confidence"), row.value(QStringLiteral("confidence")).toDouble()},
                                 {QStringLiteral("metric"), row.value(QStringLiteral("metric")).toString()}});
    }
    const QJsonObject report{
        {QStringLiteral("schema"), QStringLiteral("orpi.hypervisor.advice-export.v1")},
        {QStringLiteral("exported_at"), static_cast<double>(QDateTime::currentMSecsSinceEpoch())},
        {QStringLiteral("module_id"), lastModuleId_},
        {QStringLiteral("items"), items},
    };
    writeExportAsync(QStringLiteral("advice"), report, QStringLiteral("hypervisor.advice"), false);
}

int HypervisorClient::adviceUnreadCount() const
{
    QSettings settings;
    const qint64 lastRead = settings.value(QStringLiteral("advice/lastReadAtMs"), 0).toLongLong();
    int count = 0;
    for (const QVariant &value : advice_) {
        const QVariantMap row = value.toMap();
        const QString risk = row.value(QStringLiteral("risk")).toString();
        if (risk != QLatin1String("watch") && risk != QLatin1String("alert")) continue;
        const qint64 generated = row.value(QStringLiteral("generated_at")).toLongLong();
        if (generated <= lastRead) continue;
        const int moduleId = row.value(QStringLiteral("module_id")).toInt();
        if (adviceIgnored(moduleId, row.value(QStringLiteral("ruleId")).toString(), risk)) continue;
        ++count;
    }
    return count;
}

void HypervisorClient::markAdviceRead()
{
    QSettings settings;
    settings.setValue(QStringLiteral("advice/lastReadAtMs"),
                      QDateTime::currentMSecsSinceEpoch());
    emit adviceChanged();
}

bool HypervisorClient::adviceIgnored(int moduleId, const QString &ruleId, const QString &risk) const
{
    if (ruleId.isEmpty()) return false;
    QSettings settings;
    const QString key = QStringLiteral("advice/ignored/%1/%2").arg(moduleId).arg(ruleId);
    return settings.value(key).toString() == risk;
}

void HypervisorClient::ignoreAdvice(int moduleId, const QString &ruleId, const QString &risk)
{
    if (ruleId.isEmpty()) return;
    QSettings settings;
    // 方案 §4.3：忽略到「下次状态变化」——只记当前 risk，risk 变了就自然恢复。
    settings.setValue(QStringLiteral("advice/ignored/%1/%2").arg(moduleId).arg(ruleId), risk);
    emit adviceChanged();
}

void HypervisorClient::unignoreAdvice(int moduleId, const QString &ruleId)
{
    if (ruleId.isEmpty()) return;
    QSettings settings;
    settings.remove(QStringLiteral("advice/ignored/%1/%2").arg(moduleId).arg(ruleId));
    emit adviceChanged();
}

QVariantList HypervisorClient::ignoredAdviceRules() const
{
    QSettings settings;
    QVariantList out;
    const QString prefix = QStringLiteral("advice/ignored/");
    const QStringList keys = settings.allKeys();
    for (const QString &key : keys) {
        if (!key.startsWith(prefix)) continue;
        const QStringList parts = key.mid(prefix.size()).split(QLatin1Char('/'));
        if (parts.size() < 2) continue;
        QVariantMap row;
        row.insert(QStringLiteral("moduleId"), parts.at(0).toInt());
        row.insert(QStringLiteral("ruleId"), parts.at(1));
        row.insert(QStringLiteral("risk"), settings.value(key).toString());
        out.append(row);
    }
    std::sort(out.begin(), out.end(), [](const QVariant &a, const QVariant &b) {
        const QVariantMap am = a.toMap();
        const QVariantMap bm = b.toMap();
        const int aid = am.value(QStringLiteral("moduleId")).toInt();
        const int bid = bm.value(QStringLiteral("moduleId")).toInt();
        if (aid != bid) return aid < bid;
        return am.value(QStringLiteral("ruleId")).toString()
             < bm.value(QStringLiteral("ruleId")).toString();
    });
    return out;
}

QVariantMap HypervisorClient::requestAdviceHistory()
{
    // v2.3：建议历史迁到用户库后，历史页直接读本机用户库，不再经 daemon 转发。
    // 用户库是唯一权威：设备聚合库 advice 表停写，只保留夜间未登录暂存。
    if (!database_ || !database_->isOpen()) {
        adviceHistoryError_ = QStringLiteral("no user database");
        emit adviceHistoryChanged();
        return {{QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("no user database")}};
    }
    adviceHistoryLoading_ = true;
    adviceHistoryError_.clear();
    emit adviceHistoryChanged();
    QVariantList items;
    for (const security::UserDatabase::AdviceRow &row : database_->queryRecentAdvice(200)) {
        QVariantMap out;
        out.insert(QStringLiteral("text"), row.text);
        out.insert(QStringLiteral("risk"), row.risk);
        out.insert(QStringLiteral("confidence"), row.confidence);
        out.insert(QStringLiteral("module_id"), row.moduleId);
        out.insert(QStringLiteral("source"), row.source);
        out.insert(QStringLiteral("ruleId"), row.ruleId);
        out.insert(QStringLiteral("metric"), row.metric);
        out.insert(QStringLiteral("generated_at"), static_cast<double>(row.createdAt));
        items.append(out);
    }
    adviceHistoryLoading_ = false;
    adviceHistory_ = items;
    qInfo().noquote() << "advice history: loaded" << items.size() << "row(s)";
    emit adviceHistoryChanged();
    return {{QStringLiteral("ok"), true}};
}

QVariantMap HypervisorClient::refreshHealth()
{
    if (!helloDone_ || !connected_)
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("not connected")}};
    sendRequest(QStringLiteral("health"), {},
                [this](const QJsonObject &response) {
        if (!response.value(QStringLiteral("ok")).toBool()) return;
        health_ = response.value(QStringLiteral("result")).toObject().toVariantMap();
        // 边在线/离线会改变 cloudAdviceInUse()：翻转时重推夜间开关，
        // 让「云在用时本地不跑、云退出后本地恢复」真正生效。
        if (cloudAdviceInUse() != lastCloudInUseSent_) pushNightAdvice();
        emit healthChanged();
    });
    return {{QStringLiteral("ok"), true}};
}

QVariantMap HypervisorClient::requestLocalAdvice(bool userInitiated)
{
    adviceRequestByUser_ = userInitiated;
    adviceCompletedEmitted_ = false;
    // 云端优先（§4.3：有网走云端，超时才回端上模型）：边可能可用时，
    // 本地结果先暂存不显示，等云端回来再决定显示哪一批。否则用户会先看到
    // 本地文案、1.5 s 后被云端替换，观感就是「闪了一下」。
    // v2.3：出网授权统一由 adviceEgressAllowed() 判定（脱敏趋势上报 +
    // 个性化 + 通道授权 + 端点）。关掉任一项就纯本地，不再有第二个"主开关"。
    deferLocalAdvice_ = !skipCloudOnce_ && userInitiated
                        && adviceEgressAllowed() && edgeProbablyOnline();
    // 用户主动点了建议：记下时间，让自动定时器跳过刚跑过的这一轮。
    if (userInitiated) lastUserInitiatedMs_ = QDateTime::currentMSecsSinceEpoch();
    deferredLocalAdvice_.clear();
    // 用户主动点击必须真的出端一次：清掉「同签名 5 分钟」去重，否则连点第二次
    // 会被节流吞掉，云端一次没问，界面上却只剩本地结论（实测就是这个症状）。
    // 自动建议（userInitiated=false）仍受节流保护，不额外打云端。
    if (userInitiated) {
        lastL1OutSignature_.clear();
        lastL1OutMs_ = 0;
    }
    // 配了边但判定不可用（上次出端失败过 / 通道关 / 个性化关）：这一轮从
    // 一开始就是端本地生成，必须当场说明，否则用户以为云端一直在工作。
    if (!deferLocalAdvice_ && userInitiated && l1out_ && l1out_->configured())
        cloudFallbackNotice_ = i18n::t(QStringLiteral("云端不可用，本次由终端本地生成"));
    else
        cloudFallbackNotice_.clear();
    if (!connected_)
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("not connected")}};
    if (!helloDone_) {
        // socket 已连、会话还没建好（刚登录）：补发一次 hello，并让 UI 提示稍候，
        // 而不是笼统报 "not connected"。
        sendHello();
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("connecting")}};
    }
    if (localInference_)
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("busy")}};
    // 没有任何指标数据时直接拦下：不要先弹「推理中」再瞬间关闭。
    if (featureMetricCount_ == 0) {
        refreshFeatureCount();   // 顺手刷新一次，数据刚上报时下次就能点
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("no_data")}};
    }
    localInference_ = true; emit localInferenceChanged();
    emit stateChanged();
    const QString requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    // 未 refresh 过时 lastModuleId_ 为 0，HV 会拒绝；这里退回 83（无头/mock 模块号）。
    const int moduleId = lastModuleId_ > 0 ? lastModuleId_ : 83;
    // 文案模型（大模型）的预算由设置页决定，随请求一起下发。
    // daemon 不读 QSettings（它是 systemd 起的独立进程），不下发就只能用
    // 硬编码的 15 s —— 用户选 60 s 也会被模型侧提前掐断，永远回退规则模板。
    QSettings budgetSettings;
    const int textBudgetMs = qBound(5000,
        budgetSettings.value(QStringLiteral("advice/timeoutMs"), 30000).toInt(), 120000);
    // 设置页的「文案模型：自动/关闭」开关：关掉时连子进程都不该启动。
    // v2.3：云端可用（deferLocalAdvice_）时本地只跑判断、跳过文案子进程，
    // 云端失败后再补一次本地文案（l1out 失败回调里 requestLocalAdvice(true)）。
    const bool rewriteTextWanted =
        budgetSettings.value(QStringLiteral("advice/textEnabled"), true).toBool();
    const bool rewriteText = rewriteTextWanted && !deferLocalAdvice_;
    QJsonObject params{{QStringLiteral("module_id"), moduleId},
                       {QStringLiteral("window_ms"), lastWindowMs_ > 0 ? lastWindowMs_ : 300000},
                       {QStringLiteral("request_id"), requestId},
                       {QStringLiteral("timeout_ms"), textBudgetMs},
                       {QStringLiteral("rewrite"), rewriteText}};
    if (!lastRecord_.isEmpty()) params.insert(QStringLiteral("record"), lastRecord_);
    adviceError_.clear();
    emit adviceErrorChanged();
    qInfo("advice.req send module_id=%d window_ms=%lld record=%s",
          moduleId, static_cast<long long>(lastWindowMs_), qPrintable(lastRecord_));
    sendRequest(QStringLiteral("advice.req"), params,
                [this](const QJsonObject &response) {
        const QString code = response.value(QStringLiteral("error")).toObject()
                                 .value(QStringLiteral("code")).toString();
        qInfo().noquote() << "advice.req result ok=" << response.value(QStringLiteral("ok")).toBool()
                          << "code=" << code;
        if (!response.value(QStringLiteral("ok")).toBool()) {
            // 真失败才结束推理态。让 UI 区分「真跑了但没建议」与「请求失败」，
            // 别再统一显示「推理完成」。
            //
            // 顺序很关键：必须先写 adviceError_ 再发 stateChanged。QML 的
            // onLocalInferenceChanged 是挂在 stateChanged 上的，它在同一个回调里
            // 读 adviceError —— 先发信号会让它读到上一次的旧值（通常为空），
            // 于是 NO_ADVICE 被当成「没有新建议」，错误码文案永远不生效。
            adviceError_ = code.isEmpty() ? QStringLiteral("FAILED") : code;
            emit adviceErrorChanged();
            // 同上：先把出端点起来，再结束推理态，QML 才能看到 l1outPending。
            if (code == QLatin1String("NO_ADVICE")) maybeRequestL1Out(generation_);
            localInference_ = false; emit localInferenceChanged();
            emit stateChanged();
            return;
        }
        const QJsonObject result = response.value(QStringLiteral("result")).toObject();
        const QString status = result.value(QStringLiteral("status")).toString();
        if (status == QLatin1String("pending")) {
            // 文案模型在 worker 线程生成中：保持 localInference_，等主动帧。
            //
            // 这里绝不能在前面先置一次 false 再置回 true：false 那一刻 QML 的
            // onLocalInferenceChanged 会按「没有建议」收尾，弹出一个 info 提示，
            // 紧接着 adviceGenerationStarted 又弹出「推理中」——两个弹窗互相
            // 覆盖，用户看到的就是一条闪一下就没的进度条。
            pendingAdviceRequestId_ = result.value(QStringLiteral("request_id")).toString();
            localInference_ = true; emit localInferenceChanged();
            emit stateChanged();
            emit adviceGenerationStarted();
            return;
        }
        // 顺序与异步推送那条一致：先把内容写进 advice_，再结束推理态。
        // onLocalInferenceChanged 挂在 stateChanged 上，是同步跑的；先发信号
        // 会让它读到上一次的旧值（首次为空），于是明明拿到建议也判成
        // hasAdvice=false，弹出「本次没有新的建议」。28ca275 只修了推送路径，
        // 这里漏了——同步返回（无文案模型改写）走的就是这条。
        applyAdvicePayload(result.value(QStringLiteral("advice")).toObject());
        // 云端优先：出端要在结束推理态之前启动（见上面推送分支的说明）。
        maybeRequestL1Out(generation_);
        localInference_ = false; emit localInferenceChanged();
        emit stateChanged();
        // 方案 §4.5：本地结果也是一次「完成」。原来只有 refresh/L1-out 发这个事件，
        // 导致建议页点「提建议」拿到结果后不播报（语音只在别的路径响）。
        // 自动云推理由 QML 用 adviceRequestByUser 过滤，不会打扰用户。
        if (!advice_.isEmpty()) {
            const QVariantMap first = advice_.first().toMap();
            adviceCompletedEmitted_ = true;
            emit adviceCompleted(first.value(QStringLiteral("module_id")).toInt(),
                                 advice_, adviceSource_, QString());
        }
    });
    // 默认 60 s，设置页可改；超时按取消处理，回退规则建议。
    QSettings timeoutSettings;
    const int timeoutMs = timeoutSettings.value(QStringLiteral("advice/timeoutMs"), 30000).toInt();
    // 捕获本次请求的代次：上一次请求的定时器若在这次请求开始后才到期，
    // 会把**当前**请求的 localInference_ 置 false，导致「推理中」提前结束，
    // 随后真正的推送到达时 QML 已按「无建议」收尾。
    // 捕获本次请求的序号：上一次请求的兜底定时器若在这次请求开始后才到期，
    // 会把**当前**请求的 localInference_ 置 false，导致「推理中」提前结束，
    // 随后真正的推送到达时 QML 已按「无建议」收尾。
    const int timeoutSeq = ++adviceRequestSeq_;
    QTimer::singleShot(qBound(5000, timeoutMs, 300000), this, [this, timeoutSeq] {
        if (adviceRequestSeq_ != timeoutSeq) return;    // 已有更新的请求，本定时器作废
        if (!localInference_) return;
        localInference_ = false; emit localInferenceChanged();
        emit stateChanged();
    });
    return {{QStringLiteral("ok"), true}};
}

bool HypervisorClient::nightAdviceEnabled() const
{
    QSettings settings;
    // 与 daemon 默认一致：首次启动就是开启状态（23:00–07:00）。
    return settings.value(QStringLiteral("advice/night/enabled"), true).toBool();
}

QVariantMap HypervisorClient::nightAdviceSettings() const
{
    QSettings settings;
    return {{QStringLiteral("enabled"), settings.value(QStringLiteral("advice/night/enabled"), true).toBool()},
            {QStringLiteral("start_min"), settings.value(QStringLiteral("advice/night/start_min"), 23 * 60).toInt()},
            {QStringLiteral("end_min"), settings.value(QStringLiteral("advice/night/end_min"), 7 * 60).toInt()}};
}

void HypervisorClient::setNightAdviceSettings(bool enabled, int startMin, int endMin)
{
    QSettings settings;
    settings.setValue(QStringLiteral("advice/night/enabled"), enabled);
    settings.setValue(QStringLiteral("advice/night/start_min"), qBound(0, startMin, 24 * 60 - 1));
    settings.setValue(QStringLiteral("advice/night/end_min"), qBound(0, endMin, 24 * 60 - 1));
    settings.sync();
    emit nightAdviceSettingsChanged();
    pushNightAdvice();
}

void HypervisorClient::setNightUserIds(const QStringList &ids)
{
    QStringList next;
    for (const QString &raw : ids) {
        const QString id = raw.trimmed();
        if (!id.isEmpty() && !next.contains(id)) next.append(id);
    }
    if (nightUserIds_ == next) return;
    nightUserIds_ = next;
    QSettings settings;
    QVariantList saved;
    for (const QString &id : nightUserIds_) saved.append(id);
    settings.setValue(QStringLiteral("advice/night/userIds"), saved);
    settings.sync();
    emit nightAdviceSettingsChanged();
    pushNightAdvice();
}

void HypervisorClient::toggleNightUser(const QString &userId, bool selected)
{
    const QString id = userId.trimmed();
    if (id.isEmpty()) return;
    QStringList next = nightUserIds_;
    if (selected) {
        if (!next.contains(id)) next.append(id);
    } else {
        next.removeAll(id);
    }
    setNightUserIds(next);
}

void HypervisorClient::pushNightAdvice()
{
    if (!helloDone_ || !connected_) return;
    const QVariantMap config = nightAdviceSettings();
    // 方案 §4.3/§8.5：夜间推理是「云端不可用时的端侧兜底」。云端在用时必须让
    // daemon 真的停下本地夜间推理——只把设置页置灰是不够的，否则两边同时跑
    // （Pi 3B 上本地文案模型 15–45 s，会和云请求抢 CPU 与模型子进程）。
    const bool cloudInUse = cloudAdviceInUse();
    const bool effective = config.value(QStringLiteral("enabled")).toBool() && !cloudInUse;
    lastCloudInUseSent_ = cloudInUse;
    sendRequest(QStringLiteral("advice.night"),
                {{QStringLiteral("enabled"), effective},
                 {QStringLiteral("start_min"), config.value(QStringLiteral("start_min")).toInt()},
                 {QStringLiteral("end_min"), config.value(QStringLiteral("end_min")).toInt()},
                 // 旧实现只发 user_ids，daemon 的 users 默认 1 → 勾选多人也只跑第一个。
                 {QStringLiteral("users"),
                  qMax(1, static_cast<int>(nightUserIds_.size()))},
                 {QStringLiteral("user_ids"), QJsonArray::fromStringList(nightUserIds_)}},
                [this](const QJsonObject &response) {
        // 记录 daemon 实际生效值：云端在用时它会比用户偏好更保守（enabled=false）。
        if (!response.value(QStringLiteral("ok")).toBool()) return;
        const QJsonObject result = response.value(QStringLiteral("result")).toObject();
        const bool enabled = result.value(QStringLiteral("enabled")).toBool();
        if (enabled != nightAdviceDaemonEnabled_) {
            nightAdviceDaemonEnabled_ = enabled;
            emit nightAdviceSettingsChanged();
        }
    });
}

void HypervisorClient::refreshFeatureCount()
{
    if (!connected_ || !helloDone_) return;
    const int moduleId = lastModuleId_ > 0 ? lastModuleId_ : 83;
    sendRequest(QStringLiteral("features.req"),
                {{QStringLiteral("module_id"), moduleId},
                 {QStringLiteral("window_ms"), lastWindowMs_ > 0 ? lastWindowMs_ : 300000}},
                [this](const QJsonObject &response) {
        if (!response.value(QStringLiteral("ok")).toBool()) return;
        const int count = response.value(QStringLiteral("result")).toObject()
                              .value(QStringLiteral("metrics")).toArray().size();
        if (count == featureMetricCount_) return;
        featureMetricCount_ = count;
        emit adviceFeatureCountChanged();
    });
}

void HypervisorClient::applyAdvicePayload(const QJsonObject &advice)
{
    // 云端的建议已经落地时，本地异步文案不得再覆盖它。
    // 实测时序：云端 1.5 s 就回来，而本地 270M 写一句要几秒；本地那批
    // 后到就会把「云端本地 AI」的结果整批换成本地文案 —— 云端明明算了
    // （日志、GPU 占用都能看到），用户看到的却是本地的，来源标签也跟着错。
    if (adviceSource_ == QLatin1String("api")) {
        qInfo("advice: cloud result already applied, dropping late local payload");
        return;
    }
    if (deferLocalAdvice_) {
        // 云端优先：本地结果先存着不显示，云端失败/超时再放出来。
        deferredLocalAdvice_.clear();
        for (const QJsonValue &value : advice.value(QStringLiteral("items")).toArray()) {
            const QJsonObject item = value.toObject();
            QVariantMap row;
            row.insert(QStringLiteral("text"), item.value(QStringLiteral("text")).toString());
            // 规则建议的英文版（text_en）：开发者页全英文，其它页面仍读 text。
            row.insert(QStringLiteral("textEn"), item.value(QStringLiteral("text_en")).toString());
            row.insert(QStringLiteral("risk"), item.value(QStringLiteral("risk")).toString());
            row.insert(QStringLiteral("confidence"), item.value(QStringLiteral("confidence")).toDouble());
            row.insert(QStringLiteral("metric"), item.value(QStringLiteral("metric")).toString());
            row.insert(QStringLiteral("ruleId"), item.value(QStringLiteral("rule_id")).toString());
            row.insert(QStringLiteral("module_id"), advice.value(QStringLiteral("module_id")).toInt());
            row.insert(QStringLiteral("generated_at"), item.value(QStringLiteral("generated_at")).toDouble());
            deferredLocalAdvice_.append(row);
        }
        qInfo("advice: cloud-first, local payload deferred (%d items)",
              static_cast<int>(deferredLocalAdvice_.size()));
        return;
    }
    QVariantList items;
    for (const QJsonValue &value : advice.value(QStringLiteral("items")).toArray()) {
        const QJsonObject item = value.toObject();
        QVariantMap row;
        row.insert(QStringLiteral("text"), item.value(QStringLiteral("text")).toString());
        // 规则建议的英文版（text_en）：开发者页全英文，其它页面仍读 text。
        row.insert(QStringLiteral("textEn"), item.value(QStringLiteral("text_en")).toString());
        row.insert(QStringLiteral("risk"), item.value(QStringLiteral("risk")).toString());
        row.insert(QStringLiteral("confidence"), item.value(QStringLiteral("confidence")).toDouble());
        row.insert(QStringLiteral("metric"), item.value(QStringLiteral("metric")).toString());
        row.insert(QStringLiteral("ruleId"), item.value(QStringLiteral("rule_id")).toString());
        row.insert(QStringLiteral("module_id"), advice.value(QStringLiteral("module_id")).toInt());
        row.insert(QStringLiteral("generated_at"), item.value(QStringLiteral("generated_at")).toDouble());
        items.append(row);
    }
    advice_ = items;
    qInfo().noquote() << "advice items=" << items.size();
    // 方案 §4.5：payload 带 source=local|api 与 origin=rule|model。两个都要落到
    // 属性上并发 stateChanged，否则页面上的来源标签停在旧值（origin 变了不刷）。
    bool stateDirty = false;
    const QString origin = advice.value(QStringLiteral("origin")).toString();
    if (!origin.isEmpty() && adviceOrigin_ != origin) { adviceOrigin_ = origin; stateDirty = true; }
    const QString source = advice.value(QStringLiteral("source")).toString();
    if (!source.isEmpty() && adviceSource_ != source) { adviceSource_ = source; stateDirty = true; }
    if (stateDirty) emit stateChanged();
    // v2.3：所有建议请求统一写用户库。本地结果标规则/模型，云端结果标 api；
    // 10 分钟同规则去重（自动云推理与手动连点都不会刷爆历史）。
    const QString persistSource =
        source == QLatin1String("api")
            ? QStringLiteral("api")
            : (origin.isEmpty() ? QStringLiteral("rule") : origin);
    persistAdviceRows(items, persistSource);
    emit adviceChanged();
}

void HypervisorClient::persistAdviceRows(const QVariantList &rows, const QString &source)
{
    if (!database_ || !database_->isOpen() || rows.isEmpty()) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 dedupSince = now - 10LL * 60 * 1000;
    int written = 0;
    for (const QVariant &value : rows) {
        const QVariantMap row = value.toMap();
        const QString text = row.value(QStringLiteral("text")).toString();
        const QString risk = row.value(QStringLiteral("risk")).toString();
        if (text.isEmpty() || risk.isEmpty()) continue;
        const QString ruleId = row.value(QStringLiteral("ruleId")).toString();
        const QString metric = row.value(QStringLiteral("metric")).toString();
        // 10 分钟去重：自动云推理每 30 分钟一轮、手动连点也归并到同一规则，
        // 避免历史被同一句建议刷屏。ruleId 为空（云端自由文本）时不去重。
        if (!ruleId.isEmpty() && database_->hasRecentAdvice(ruleId, metric, dedupSince))
            continue;
        security::UserDatabase::AdviceRow advice;
        advice.moduleId = row.value(QStringLiteral("module_id")).toInt();
        advice.text = text;
        advice.risk = risk;
        advice.confidence = row.value(QStringLiteral("confidence")).toDouble();
        advice.createdAt =
            static_cast<qint64>(row.value(QStringLiteral("generated_at")).toDouble());
        if (advice.createdAt <= 0) advice.createdAt = now;
        advice.source = source.isEmpty() ? QStringLiteral("rule") : source;
        advice.ruleId = ruleId;
        advice.metric = metric;
        if (database_->appendAdvice(advice)) ++written;
    }
    if (written > 0) {
        qInfo("advice: persisted %d row(s) to user database (source=%s)", written,
              qPrintable(source));
        // 新建议落库后同步刷新历史，避免模块页/助手的历史页仍显示旧列表，
        // 直到用户再打开一次或点「生成建议」才看到刚生成的条目。
        if (database_ && database_->isOpen()) requestAdviceHistory();
    }
}

void HypervisorClient::persistNightStaging()
{
    if (!database_ || !database_->isOpen() || !helloDone_ || !connected_) return;
    sendRequest(QStringLiteral("advice.staging"), {{QStringLiteral("limit"), 100}},
                [this](const QJsonObject &response) {
        if (!response.value(QStringLiteral("ok")).toBool()) return;
        const QJsonObject result = response.value(QStringLiteral("result")).toObject();
        QVariantList rows;
        for (const QJsonValue &value : result.value(QStringLiteral("items")).toArray()) {
            const QJsonObject item = value.toObject();
            QVariantMap row;
            row.insert(QStringLiteral("text"), item.value(QStringLiteral("text")).toString());
            row.insert(QStringLiteral("risk"), item.value(QStringLiteral("risk")).toString());
            row.insert(QStringLiteral("confidence"),
                       item.value(QStringLiteral("confidence")).toDouble());
            row.insert(QStringLiteral("module_id"),
                       item.value(QStringLiteral("module_id")).toInt());
            row.insert(QStringLiteral("ruleId"),
                       item.value(QStringLiteral("rule_id")).toString());
            row.insert(QStringLiteral("metric"), item.value(QStringLiteral("metric")).toString());
            row.insert(QStringLiteral("generated_at"),
                       item.value(QStringLiteral("generated_at")).toDouble());
            rows.append(row);
        }
        if (!rows.isEmpty()) persistAdviceRows(rows, QStringLiteral("rule"));
        // 取走即清空，避免下次登录重复写入。
        sendRequest(QStringLiteral("advice.staging.clear"), {}, nullptr);
    });
}

void HypervisorClient::persistRecordAdvice(const QJsonObject &result)
{
    const QJsonObject advice = result.value(QStringLiteral("advice")).toObject();
    if (advice.isEmpty()) return;
    const int moduleId = advice.value(QStringLiteral("module_id")).toInt();
    QVariantList rows;
    for (const QJsonValue &value : advice.value(QStringLiteral("items")).toArray()) {
        const QJsonObject item = value.toObject();
        const QString text = item.value(QStringLiteral("text")).toString();
        const QString risk = item.value(QStringLiteral("risk")).toString();
        if (text.isEmpty() || risk.isEmpty()) continue;
        QVariantMap row;
        row.insert(QStringLiteral("text"), text);
        row.insert(QStringLiteral("risk"), risk);
        row.insert(QStringLiteral("confidence"),
                   item.value(QStringLiteral("confidence")).toDouble());
        row.insert(QStringLiteral("metric"), item.value(QStringLiteral("metric")).toString());
        row.insert(QStringLiteral("ruleId"), item.value(QStringLiteral("rule_id")).toString());
        row.insert(QStringLiteral("module_id"), moduleId);
        row.insert(QStringLiteral("generated_at"),
                   item.value(QStringLiteral("generated_at")).toDouble());
        rows.append(row);
    }
    persistAdviceRows(rows, QStringLiteral("rule"));
}

QString HypervisorClient::modelStatus() const
{
    // 端侧文案模型（advice-270m）优先，安装前缀统一 /opt/orange-pi-terminal；
    // ORPI_ADVICE_TEXT_DIR 可覆盖。有任一 gguf 就认为「端侧模型就绪」，
    // 不再依赖 shared_student（ONNX）是否存在。
    const QString envDir = qEnvironmentVariable("ORPI_ADVICE_TEXT_DIR").trimmed();
    QStringList adviceDirs;
    if (!envDir.isEmpty()) {
        adviceDirs.append(envDir);
    } else {
        adviceDirs << QStringLiteral("/opt/orange-pi-terminal/share/orange-pi-terminal/models/advice-270m");
    }
    for (const QString &dir : adviceDirs) {
        if (!dir.isEmpty() && !QDir(dir).entryList({QStringLiteral("*.gguf")}, QDir::Files).isEmpty())
            return QStringLiteral("full");
    }
    // 没有文案模型时退回 shared_student 的旧口径（base/head）。
    const QString studentDir =
        QStringLiteral("/opt/orange-pi-terminal/share/orange-pi-terminal/models/shared_student");
    const bool student = QFileInfo::exists(studentDir + QStringLiteral("/shared_student_int8.orpi"));
    if (!student) return QStringLiteral("missing");
    return QStringLiteral("base");
}

bool HypervisorClient::adviceTextReady() const
{
    const QVariantMap adviceText = health_.value(QStringLiteral("advice_text")).toMap();
    return adviceText.value(QStringLiteral("last_origin")).toString() == QLatin1String("llama");
}

QString HypervisorClient::adviceTextDegradedReason() const
{
    const QVariantMap adviceText = health_.value(QStringLiteral("advice_text")).toMap();
    const QString origin = adviceText.value(QStringLiteral("last_origin")).toString();
    // origin 为空 = 后端还没跑过，不编造原因；只有明确回退过才给理由。
    if (origin.isEmpty() || origin == QLatin1String("llama")) return QString();
    return adviceText.value(QStringLiteral("last_reject")).toString();
}

// 方案 §4.1 report.now：信号驱动。
// 旧实现（同步）在栈上建 QEventLoop，用 `[&]` 捕获 out/loop 存进 pending_；
// 5 s 超时后 loop 退出、栈帧销毁，而回调仍留在表里 —— 迟到的响应就是一次
// 写已析构栈内存的 UAF。现在回调只捕获 this，结果直接 emit；请求本身带
// deadline，超时后响应整帧丢弃（见 HypervisorRequestTable / onReadyRead）。
void HypervisorClient::reconnectEdge()
{
    // 配对完成时可能还没 hello（密码验证前的配对不会），静默忽略；下次连接
    // ready 时 daemon 自己会用新证书建 MQTT 并发布 status。
    if (!helloDone_ || !connected_) return;
    sendRequest(QStringLiteral("edge.reconnect"), {}, nullptr);
}

void HypervisorClient::requestReportNow()
{
    if (!helloDone_ || !connected_) {
        emit reportNowFinished(QVariantMap{{QStringLiteral("ok"), false},
                                           {QStringLiteral("error"), QStringLiteral("not connected")}});
        return;
    }
    sendRequest(QStringLiteral("report.now"), {{QStringLiteral("reason"), QStringLiteral("manual")}},
                [this](const QJsonObject &response) {
        QVariantMap out{{QStringLiteral("ok"), false}};
        if (response.value(QStringLiteral("ok")).toBool()) {
            const QJsonObject result = response.value(QStringLiteral("result")).toObject();
            // HV 的 report.now 返回 {reason, written, pruned}；旧实现读的是不存在的
            // "flushed"，界面上的「手动上报」永远显示 0 条。
            const int written = result.contains(QStringLiteral("written"))
                ? result.value(QStringLiteral("written")).toInt()
                : result.value(QStringLiteral("flushed")).toInt();
            out = {{QStringLiteral("ok"), true},
                   {QStringLiteral("flushed"), written},
                   {QStringLiteral("written"), written},
                   {QStringLiteral("pruned"), result.value(QStringLiteral("pruned")).toInt()}};
        } else {
            out = {{QStringLiteral("ok"), false},
                   {QStringLiteral("error"), response.value(QStringLiteral("error")).toObject()
                                                 .value(QStringLiteral("code")).toString()}};
        }
        emit reportNowFinished(out);
    });
}

// 方案 §8.3 删除权：信号驱动（理由同 requestReportNow，旧版本是同样的 UAF）。
void HypervisorClient::requestDeleteMyAnalytics()
{
    if (!helloDone_ || !connected_) {
        emit deleteAnalyticsFinished(QVariantMap{{QStringLiteral("ok"), false},
                                                 {QStringLiteral("error"), QStringLiteral("not connected")}});
        return;
    }
    sendRequest(QStringLiteral("privacy.delete"), {}, [this](const QJsonObject &response) {
        const bool ok = response.value(QStringLiteral("ok")).toBool();
        int removed = 0;
        QString errorCode;
        if (ok) {
            removed = response.value(QStringLiteral("result")).toObject()
                          .value(QStringLiteral("removed")).toInt();
            // 方案 §8.3：删除后不能靠 refresh() 把 7 天记录立刻重灌回 HV。
            // 清 L1-out 节流签名和断连缓存，下一次建议请求重新走全新窗口。
            lastL1OutMs_ = 0;
            lastL1OutSignature_.clear();
            pendingRecords_.clear();
        } else {
            errorCode = response.value(QStringLiteral("error")).toObject()
                            .value(QStringLiteral("code")).toString();
        }
        if (database_ && database_->isOpen()) {
            if (security::AuditLog *audit = database_->audit()) {
                audit->record(database_->openUserId(), security::AuditAction::PurgeData,
                              QStringLiteral("hypervisor.analytics"),
                              ok ? security::AuditResult::Ok : security::AuditResult::Failed);
            }
        }
        emit deleteAnalyticsFinished(ok ? QVariantMap{{QStringLiteral("ok"), true},
                                                      {QStringLiteral("removed"), removed}}
                                        : QVariantMap{{QStringLiteral("ok"), false},
                                                      {QStringLiteral("error"), errorCode}});
    });
}

// 方案 §8.3 可携带：导出当前用户 L0。写文件走异步（writeExportAsync），
// 结果经 exportFinished 回来。
void HypervisorClient::requestExportL0()
{
    exportTruncated_ = false;
    if (!database_ || !database_->isOpen()) {
        emit exportFinished(false, QStringLiteral("no user database"));
        return;
    }
    // 先让 QML 的「导出中…」状态渲染出来，再做 5000 行本地查询：单次取满
    // 5000 行在 Pi 3B 上要 100-300 ms，放在按钮回调栈里连 loading 都来不及显示。
    QTimer::singleShot(0, this, [this] { exportL0Now(); });
}

void HypervisorClient::exportL0Now()
{
    if (!database_ || !database_->isOpen()) {
        emit exportFinished(false, QStringLiteral("no user database"));
        return;
    }
    // 数据收集仍在 GUI 线程：UserDatabase::exportL0() 是本地 SQLite 查询，与
    // SQLCipher 连接同线程，不能挪到工作线程；它自带 5000 行上限并带 truncated。
    // 旧实现慢在写文件那一段（FileApiBroker::requestSync 最坏等满 5 s），
    // 现在只有它在异步侧。
    const QJsonObject payload = database_->exportL0();
    if (payload.isEmpty()) {
        emit exportFinished(false, QStringLiteral("empty export"));
        return;
    }
    exportTruncated_ = payload.value(QStringLiteral("truncated")).toBool();
    writeExportAsync(QStringLiteral("l0"), payload, QStringLiteral("hypervisor.l0"), true);
}

bool HypervisorClient::exportTruncated() const
{
    return exportTruncated_;
}

void HypervisorClient::auditExportResult(const QString &target, bool ok)
{
    if (!database_ || !database_->isOpen()) return;
    if (security::AuditLog *audit = database_->audit()) {
        audit->record(database_->openUserId(), security::AuditAction::ExportData, target,
                      ok ? security::AuditResult::Ok : security::AuditResult::Failed);
    }
}

void HypervisorClient::writeExportAsync(const QString &prefix, const QJsonObject &root,
                                        const QString &auditTarget, bool l0)
{
    if (!fileBroker_) {
        fileBroker_ = new FileApiBroker(this);
        // 一次连接、按 requestId 分发：导出可以并发，互不覆盖。
        connect(fileBroker_, &FileApiBroker::writeFinished, this,
                &HypervisorClient::onExportWriteFinished, Qt::UniqueConnection);
    }
    const QString appId = QStringLiteral("mt-hypervisor");
    const QString exportsRoot = fileBroker_->appDataRoot(appId);
    if (exportsRoot.isEmpty()) {
        auditExportResult(auditTarget, false);
        emit exportFinished(false, QStringLiteral("export root unavailable"));
        return;
    }
    // 方案 §4.4：写授权 24 h；HV 不直接 open() 用户目录，仍走宿主代理。
    const QString token = fileBroker_->grantWrite(appId, exportsRoot, 86400);
    if (token.isEmpty()) {
        auditExportResult(auditTarget, false);
        emit exportFinished(false, QStringLiteral("write grant denied"));
        return;
    }
    const QByteArray json = QJsonDocument(root).toJson(QJsonDocument::Indented);
    // 文件名带毫秒：两次导出落在同一秒内时旧实现会互相覆盖。
    const QString name = QStringLiteral("%1-%2.json").arg(
        prefix, QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")));
    const QString path = exportsRoot + QLatin1Char('/') + name;
    const QString requestId = fileBroker_->writeAsync(appId, token, path, exportsRoot, json);
    if (requestId.isEmpty()) {
        auditExportResult(auditTarget, false);
        emit exportFinished(false, QStringLiteral("write request rejected"));
        return;
    }
    // 先登记再等信号：writeAsync 的回归是 queued 的，这里不会漏。
    exportRequests_.insert(requestId, ExportRequest{path, auditTarget, l0, exportTruncated_});
}

void HypervisorClient::onExportWriteFinished(const QString &requestId, const QJsonObject &result)
{
    auto it = exportRequests_.find(requestId);
    if (it == exportRequests_.end()) return;
    const ExportRequest request = it.value();
    exportRequests_.erase(it);
    const bool ok = result.value(QStringLiteral("ok")).toBool();
    // L0 的 truncated 属于本次导出：异步期间可能又点了别的导出，按请求回填。
    if (request.l0) exportTruncated_ = request.truncated;
    auditExportResult(request.auditTarget, ok);
    if (!ok) {
        emit exportFinished(false, result.value(QStringLiteral("error")).toString());
        return;
    }
    emit exportFinished(true, request.path);
}

bool HypervisorClient::refresh(int moduleId, int windowMs, const QString &record)
{
    if (!started_) start();
    if (!helloDone_ || !connected_) {
        lastRefreshError_ = QStringLiteral("NOT_READY");
        setStatus(QStringLiteral("not_ready"), QStringLiteral("HyperVisor not connected"));
        return false;
    }
    if (busy_) {
        lastRefreshError_ = QStringLiteral("BUSY");
        return false;
    }
    if (!database_ || !database_->isOpen()) {
        lastRefreshError_ = QStringLiteral("STORAGE_UNAVAILABLE");
        setStatus(QStringLiteral("error"), QStringLiteral("user database is not open"));
        return false;
    }
    if (moduleId <= 0 || moduleId > 255) moduleId = 83;
    // 方案 §4.5 的请求示例是 7 天窗口。daemon 对非 5m/1h/24h 的窗口按
    // 「参考窗口」处理（不据此收窄规则），这里只做上下界夹取。
    if (windowMs <= 0 || windowMs > 7 * 24 * 60 * 60 * 1000) windowMs = 300000;
    lastModuleId_ = moduleId;
    lastWindowMs_ = windowMs;
    recordFailures_ = 0;
    recordError_.clear();
    busy_ = true;
    // 2026-11-21：不再在这里 clear()。
    //
    // 原实现一进 refresh 就 advice_.clear()，切模块/刷新时列表立刻变空，
    // 用户看到的是「建议消失了」；随后推送回来只恢复本模块的条目，
    // 再叠加「内容未变」的提示，整个交互读起来就是「点一下就没了，还不回来」。
    //
    // 现在保留旧列表，只把状态置 refreshing，由页面显示「正在生成…」；
    // 新结果到达时 applyAdvicePayload() 会 overall 替换 advice_。
    // 若请求失败（NO_ADVICE / 后端错误），对应分支仍会清空并给出原因，
    // 所以不会出现「旧模块建议一直挂着」的假象。
    setStatus(QStringLiteral("refreshing"));
    // 换模块后本地结果重新有机会落地：不清掉上一批的 api 标记，
    // 新模块的本地文案会被 applyAdvicePayload 的保护直接丢掉。
    adviceSource_ = QStringLiteral("local");
    emit stateChanged();
    const int generation = ++generation_;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const auto records = database_->queryModuleRecords(moduleId, {}, record,
                                                       now - 7LL * 24 * 60 * 60 * 1000, now, 500);
    QVariantList rows;
    lastRecord_ = record;
    for (const auto &record : records) {
        if (!record.valid) continue;
        if (lastRecord_.isEmpty()) lastRecord_ = record.record;
        QVariantMap row;
        row.insert(QStringLiteral("record"), record.record);
        row.insert(QStringLiteral("moduleId"), record.moduleId);
        row.insert(QStringLiteral("instance"), record.instance);
        row.insert(QStringLiteral("ts"), record.recordedAt > 0 ? record.recordedAt : record.receivedAt);
        row.insert(QStringLiteral("source"), record.source);
        // 方案 §4.1：kind / schema_version 随记录上报，不能统一写成 sample/1。
        row.insert(QStringLiteral("kind"), record.kind.isEmpty() ? QStringLiteral("sample")
                                                                 : record.kind);
        row.insert(QStringLiteral("schemaVersion"), record.schemaVersion > 0 ? record.schemaVersion : 1);
        row.insert(QStringLiteral("payload"), record.payload.toVariantMap());
        rows.append(row);
    }
    lastRefreshError_.clear();
    setStatus(QStringLiteral("refreshing"));
    if (rows.isEmpty()) {
        requestAdvice(generation);
        return true;
    }
    refreshNext(generation, 0, rows);
    return true;
}

void HypervisorClient::forwardRecord(const QVariantMap &row)
{
    const qint64 ts = row.value(QStringLiteral("ts")).toLongLong();
    QJsonObject params{
        {QStringLiteral("record"), row.value(QStringLiteral("record")).toString()},
        {QStringLiteral("module_id"), row.value(QStringLiteral("moduleId")).toInt()},
        {QStringLiteral("instance"), row.value(QStringLiteral("instance")).toString()},
        {QStringLiteral("recorded_at"), static_cast<double>(ts)},
        {QStringLiteral("kind"), row.value(QStringLiteral("kind"), QStringLiteral("sample")).toString()},
        {QStringLiteral("schema_version"), row.value(QStringLiteral("schemaVersion"), 1).toInt()},
        {QStringLiteral("source"), row.value(QStringLiteral("source")).toString()},
        {QStringLiteral("payload"),
         QJsonObject::fromVariantMap(row.value(QStringLiteral("payload")).toMap())},
    };
    // 实时转发只带 24h 内的点；更早的由 refresh 的补读通道负责。
    if (ts > 0 && ts < QDateTime::currentMSecsSinceEpoch() - 24LL * 60 * 60 * 1000)
        params.insert(QStringLiteral("backfill"), true);
    qInfo().noquote() << "forwardRecord:" << params.value(QStringLiteral("record")).toString()
                      << "helloDone=" << helloDone_ << "connected=" << connected_;
    // 方案 §4.6：断连/握手窗口不能静默丢记录；先缓存，hello 成功后补发。
    if (!helloDone_ || !connected_ || !session_) {
        if (pendingRecords_.size() < 256) pendingRecords_.append(params);
        return;
    }
    sendRequest(QStringLiteral("record"), params, [this](const QJsonObject &response) {
        // v2.3：record 命中的规则建议由宿主写进用户库（设备库已停写）。
        if (response.value(QStringLiteral("ok")).toBool())
            persistRecordAdvice(response.value(QStringLiteral("result")).toObject());
    });
}

void HypervisorClient::flushPendingRecords()
{
    if (!helloDone_ || !connected_ || !session_) return;
    const QVector<QJsonObject> pending = pendingRecords_;
    pendingRecords_.clear();
    qInfo().noquote() << "flushPendingRecords:" << pending.size();
    for (const QJsonObject &params : pending) {
        const QString record = params.value(QStringLiteral("record")).toString();
        sendRequest(QStringLiteral("record"), params, [this, record](const QJsonObject &response) {
            if (!response.value(QStringLiteral("ok")).toBool()) {
                qWarning().noquote() << "flush record" << record << "rejected:"
                                     << response.value(QStringLiteral("error")).toObject()
                                            .value(QStringLiteral("code")).toString();
                return;
            }
            persistRecordAdvice(response.value(QStringLiteral("result")).toObject());
        });
    }
}

void HypervisorClient::refreshNext(int generation, int index, const QVariantList &rows)
{
    if (generation != generation_ || !busy_) return;
    if (index >= rows.size()) {
        // 方案 §4.2：daemon 的 schema 复核拒绝要可见；全部失败时不再出建议。
        if (recordFailures_ > 0 && recordFailures_ >= rows.size()) {
            busy_ = false;
            advice_.clear();
            setStatus(QStringLiteral("error"), recordError_);
            emit adviceChanged();
            emit adviceCompleted(lastModuleId_, QVariantList{}, QStringLiteral("local"),
                                 recordError_);
            return;
        }
        if (recordFailures_ > 0)
            setStatus(QStringLiteral("refreshing"),
                      QStringLiteral("PARTIAL_RECORDS:") + recordError_);
        requestAdvice(generation);
        return;
    }
    const QVariantMap row = rows.at(index).toMap();
    QJsonObject params{
        {QStringLiteral("record"), row.value(QStringLiteral("record")).toString()},
        {QStringLiteral("module_id"), row.value(QStringLiteral("moduleId")).toInt()},
        {QStringLiteral("instance"), row.value(QStringLiteral("instance")).toString()},
        {QStringLiteral("recorded_at"), static_cast<double>(row.value(QStringLiteral("ts")).toLongLong())},
        {QStringLiteral("kind"), row.value(QStringLiteral("kind"), QStringLiteral("sample")).toString()},
        {QStringLiteral("schema_version"),
         row.value(QStringLiteral("schemaVersion"), 1).toInt()},
        {QStringLiteral("source"), row.value(QStringLiteral("source")).toString()},
        {QStringLiteral("payload"), QJsonObject::fromVariantMap(row.value(QStringLiteral("payload")).toMap())},
    };
    // 超过 24h 的点走回填通道，供 7 天基线使用；实时语义仍是 24h。
    const qint64 ts = row.value(QStringLiteral("ts")).toLongLong();
    if (ts < QDateTime::currentMSecsSinceEpoch() - 24LL * 60 * 60 * 1000)
        params.insert(QStringLiteral("backfill"), true);
    sendRequest(QStringLiteral("record"), params,
                [this, generation, index, rows](const QJsonObject &response) {
        if (generation != generation_ || !busy_) return;
        if (!response.value(QStringLiteral("ok")).toBool()) {
            ++recordFailures_;
            if (recordError_.isEmpty()) {
                recordError_ = response.value(QStringLiteral("error")).toObject()
                                   .value(QStringLiteral("code")).toString();
                if (recordError_.isEmpty()) recordError_ = QStringLiteral("RECORD_REJECTED");
            }
        } else {
            // v2.3：重放的历史记录命中规则时，建议同样写进用户库。
            persistRecordAdvice(response.value(QStringLiteral("result")).toObject());
        }
        QTimer::singleShot(0, this, [this, generation, index, rows] {
            refreshNext(generation, index + 1, rows);
        });
    });
}

void HypervisorClient::requestAdvice(int generation)
{
    if (generation != generation_ || !busy_) return;
    // 方案 §4.1 advice.req：{request_id, module_id, record, window_ms}。
    const QString requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    // 未 refresh 过时 lastModuleId_ 为 0，HV 会拒绝；这里退回 83（无头/mock 模块号）。
    const int moduleId = lastModuleId_ > 0 ? lastModuleId_ : 83;
    QJsonObject params{{QStringLiteral("module_id"), moduleId},
                       {QStringLiteral("window_ms"), lastWindowMs_ > 0 ? lastWindowMs_ : 300000},
                       {QStringLiteral("request_id"), requestId}};
    // 模块页（refresh/record 路径）此前不带 timeout/rewrite，设置页的 120 秒和
    // “文案模型关闭”只对助手页生效；这里与 requestLocalAdvice 对齐。
    {
        QSettings adviceSettings;
        const int budget = qBound(5000,
            adviceSettings.value(QStringLiteral("advice/timeoutMs"), 30000).toInt(), 300000);
        params.insert(QStringLiteral("timeout_ms"), budget);
        params.insert(QStringLiteral("rewrite"),
                      adviceSettings.value(QStringLiteral("advice/textEnabled"), true).toBool());
    }
    if (!lastRecord_.isEmpty()) params.insert(QStringLiteral("record"), lastRecord_);
    sendRequest(QStringLiteral("advice.req"), params,
                [this, generation, requestId, moduleId](const QJsonObject &response) {
        if (generation != generation_) return;
        // 宿主发出的 request_id 必须被回显；不一致说明响应串话，丢弃。
        const QString responseId = response.value(QStringLiteral("result")).toObject()
                                       .value(QStringLiteral("request_id")).toString();
        if (!responseId.isEmpty() && responseId != requestId) {
            qWarning("hypervisor: advice response request_id mismatch");
            return;
        }
        busy_ = false;
        if (response.value(QStringLiteral("ok")).toBool()) {
            const QJsonObject result = response.value(QStringLiteral("result")).toObject();
            const QJsonObject advice = result.value(QStringLiteral("advice")).toObject();
            // 文案模型异步改写时，这里先拿到 status=pending、items 为空。
            // 原实现把它当成功：清空列表 → status=ready → 之后 worker 的推送帧
            // 因 pendingAdviceRequestId_ 为空被丢弃，用户看到的是「刷新后什么都没了」。
            //
            // 2026-11-21 修（真机实测）：daemon 把 status / request_id 放在 **result 顶层**
            //   {"result":{"ack":{...},"request_id":"...","status":"pending","window_ms":300000}}
            // 而 advice 对象在 pending 时根本不存在。原来读 result.advice.status 永远是空串，
            // 于是 pending 被当成「成功、items 为空」，直接清空建议并置 ready，
            // 随后异步推送帧又因 pendingAdviceRequestId_ 为空被丢弃 —— 切换模块后建议再也回不来。
            // 现在先看 result.status；非 pending 时才用 result.advice。
            if (result.value(QStringLiteral("status")).toString()
                    == QLatin1String("pending")) {
                pendingAdviceRequestId_ = result.value(QStringLiteral("request_id")).toString();
                if (pendingAdviceRequestId_.isEmpty()) pendingAdviceRequestId_ = requestId;
                setStatus(QStringLiteral("refreshing"));
                return;
            }
            // module_id 在 advice 顶层（advice.v1 的 item 不含它）。原来没拷进行里，
            // 导致 refresh 路径的建议 module_id 恒 0：右栏显示「模块 0」，
            // 忽略键也按 0 号模块算，与 requestLocalAdvice 路径不一致。
            const int adviceModuleId = advice.value(QStringLiteral("module_id")).toInt(moduleId);
            QVariantList items;
            for (const QJsonValue &value : advice.value(QStringLiteral("items")).toArray()) {
                const QJsonObject item = value.toObject();
                QVariantMap row;
                row.insert(QStringLiteral("text"), item.value(QStringLiteral("text")).toString());
                row.insert(QStringLiteral("textEn"), item.value(QStringLiteral("text_en")).toString());
                row.insert(QStringLiteral("risk"), item.value(QStringLiteral("risk")).toString());
                row.insert(QStringLiteral("confidence"), item.value(QStringLiteral("confidence")).toDouble());
                row.insert(QStringLiteral("metric"), item.value(QStringLiteral("metric")).toString());
                row.insert(QStringLiteral("module_id"), adviceModuleId);
                // ruleId 只给 QML 用（来源标签/忽略某条建议），不进 wiring。
                row.insert(QStringLiteral("ruleId"), item.value(QStringLiteral("rule_id")).toString());
                // 方案 §4.5 payload：items 带 generated_at（ms）。
                row.insert(QStringLiteral("generated_at"),
                           item.value(QStringLiteral("generated_at")).toDouble());
                items.append(row);
            }
            advice_ = items;
            const QString origin = advice.value(QStringLiteral("origin")).toString();
            if (!origin.isEmpty() && adviceOrigin_ != origin) {
                adviceOrigin_ = origin;
                emit stateChanged();
            }
            // v2.3：refresh/重放路径产生的建议同样写用户库（10 分钟去重）。
            persistAdviceRows(items,
                              origin.isEmpty() ? QStringLiteral("rule") : origin);
            setStatus(QStringLiteral("ready"));
            emit adviceChanged();
            emit adviceCompleted(lastModuleId_, items, QStringLiteral("local"), QString());
            maybeRequestL1Out(generation);
            return;
        }
        const QString code = response.value(QStringLiteral("error")).toObject()
                                 .value(QStringLiteral("code")).toString();
        if (code == QLatin1String("NO_ADVICE")) {
            advice_.clear();
            setStatus(QStringLiteral("no_advice"));
        } else {
            advice_.clear();
            setStatus(QStringLiteral("error"), code);
        }
        emit adviceChanged();
        emit adviceCompleted(lastModuleId_, QVariantList{}, QStringLiteral("local"), code);
        // 方案 §4.3-3：「规则候选为空时，模型可以补一条低置信度领域建议」。
        // 旧实现在 NO_ADVICE 就地收工，于是数据平稳时用户点「提建议」永远只看到
        // 「当前数据没有异常」，云端千问根本没被问过 —— 出端链路建好了也是摆设。
        // 这里让出端继续跑；云端补上一条后会覆盖列表并把状态退回 ready。
    });
}

void HypervisorClient::setAdviceModelVariant(const QString &variant)
{
    const QString next = variant == QStringLiteral("fast") ? QStringLiteral("fast")
                                                            : QStringLiteral("full");
    if (next == adviceModelVariant_) return;
    adviceModelVariant_ = next;
    QSettings settings;
    settings.setValue(QStringLiteral("advice/modelVariant"), adviceModelVariant_);
    emit adviceModelVariantChanged();
    pushAdviceModelVariant();
}

void HypervisorClient::setShowPastelLogo(bool on)
{
    if (showPastelLogo_ == on) return;
    showPastelLogo_ = on;
    QSettings settings;
    settings.setValue(QStringLiteral("advice/showPastelLogo"), showPastelLogo_);
    settings.sync();
    emit showPastelLogoChanged();
}

bool HypervisorClient::cloudAdviceAvailable() const
{
    // 「边存在」= 出端端点已配置（来自部署环境变量、cloud.json 或配对回填）。
    return l1out_ && l1out_->configured();
}

QString HypervisorClient::cloudAdviceUnavailableReason() const
{
    if (!l1out_ || !l1out_->configured())
        return i18n::t(QStringLiteral("未发现边或边端点未配置"));
    // 通道未授权时云推理同样跑不起来（§4.7 的门控）。
    if (!gate_ || !gate_->allow(QStringLiteral("advice")))
        return i18n::t(QStringLiteral("联网权限未开放「智能建议」通道"));
    // v2.3：出网只看「脱敏趋势上报」。原来这里检查的是个性化分析，
    // 于是关掉脱敏趋势上报后界面置灰却没有任何原因说明（真 bug）。
    if (privacy_ && !privacy_->l1OutEnabled())
        return i18n::t(QStringLiteral("已关闭脱敏趋势上报"));
    return QString();
}

int HypervisorClient::cloudAdviceLastRunAgoSec() const
{
    if (lastAutoAdviceMs_ <= 0) return -1;
    return static_cast<int>((QDateTime::currentMSecsSinceEpoch() - lastAutoAdviceMs_) / 1000);
}

void HypervisorClient::setCloudAdviceAuto(bool on)
{
    if (cloudAdviceAuto_ == on) return;
    cloudAdviceAuto_ = on;
    QSettings settings;
    settings.setValue(QStringLiteral("advice/cloud/autoEnabled"), cloudAdviceAuto_);
    settings.sync();
    emit cloudAdviceAutoChanged();
    emit cloudAdviceStateChanged();
    // 关掉自动云推理 = 用户选择了本地，夜间推理随即变得可选。
    emit nightAdviceStateChanged();
}

void HypervisorClient::setCloudAdviceIntervalMin(int minutes)
{
    // 产品要求：最小单位分钟；上下界给 1 min – 24 h。
    const int bounded = qBound(1, minutes, 1440);
    if (cloudAdviceIntervalMin_ == bounded) return;
    cloudAdviceIntervalMin_ = bounded;
    QSettings settings;
    settings.setValue(QStringLiteral("advice/cloud/intervalMin"), cloudAdviceIntervalMin_);
    settings.sync();
    emit cloudAdviceIntervalChanged();
    emit cloudAdviceStateChanged();
}

bool HypervisorClient::adviceEgressAllowed() const
{
    // v2.3：建议出网的唯一口径。原来拆成「允许建议联网」（智能建议页）与
    // 「脱敏趋势上报」（安全页）两个开关，前者只拦「要不要等云端」、后者才
    // 真正拦发不发，于是关掉主开关后模块页手动请求照样出网。现在统一到这里：
    //   脱敏趋势上报 + 个性化 + 建议通道授权 + 端点已配置，四者全开才允许出网。
    if (!privacy_) return false;
    if (!privacy_->l1OutEnabled()) return false;
    if (!gate_ || !gate_->allow(QStringLiteral("advice"))) return false;
    return l1out_ && l1out_->configured();
}

void HypervisorClient::tickAutoAdvice()
{
    // 边状态可能随时变化（配对/断连/通道授权），每次都发一次，
    // 让 QML 的置灰与「上次 N 分钟前」跟着刷新。
    emit cloudAdviceStateChanged();
    emit nightAdviceStateChanged();

    if (!cloudAdviceAuto_) return;
    if (!cloudAdviceAvailable()) return;
    if (!cloudAdviceUnavailableReason().isEmpty()) return;
    // 自动建议只在云真的可能存在时才跑：端点没配 / 上次出端失败过，就完全
    // 不跑，避免用户看到「自动建议」却永远是终端本地生成的文案。
    // 夜间本地推理（nightAdvice）走另一条链路，不受这里影响。
    if (!edgeProbablyOnline()) return;
    // 没有模块上下文时不自动跑（还没打开过任何模块页）。
    if (lastModuleId_ <= 0) return;
    // 推理进行中/正在刷新时不叠加。
    if (localInference_ || busy_) return;
    if (!connected_ || !helloDone_) return;

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 intervalMs = static_cast<qint64>(cloudAdviceIntervalMin_) * 60 * 1000;
    if (lastAutoAdviceMs_ > 0 && now - lastAutoAdviceMs_ < intervalMs) return;
    // v2.3：用户刚手动跑过一轮就跳过这次自动推理——手动会强制清掉 5 分钟
    // 节流，若自动这边再来一次，云端会收到两批相同统计量（重复但不冲突，
    // 纯属浪费带宽与云端算力）。手动永远优先。
    if (lastUserInitiatedMs_ > 0 && now - lastUserInitiatedMs_ < intervalMs) {
        qInfo("cloud advice: skip auto run (user ran %llds ago)",
              static_cast<long long>((now - lastUserInitiatedMs_) / 1000));
        return;
    }
    // 用户正在回答「是否允许本次出网」的弹窗时不叠加。
    if (consentPending_) return;

    lastAutoAdviceMs_ = now;
    qInfo("cloud advice: auto run module=%d interval=%dmin",
          lastModuleId_, cloudAdviceIntervalMin_);
    // 走与「提建议」同一条链路：本地先出建议，随后 maybeRequestL1Out() 追边/云。
    // 不设置 QML 的 adviceRequestedByUser，所以不会弹「推理中」窗口。
    // 自动云推理：不弹「推理中」、不暂停媒体（用户没有点任何按钮）。
    requestLocalAdvice(false);
}

bool HypervisorClient::edgeOnline() const
{
    if (!l1out_ || !l1out_->configured()) return false;
    // 旧实现把「没失败过」当成在线 —— 端点配好但一次都没试过时，界面就会
    // 显示云端可用，实际从没成功过（实测：用户以为看的是云端建议，其实是
    // 本地 270M 写的）。这里改成只认成功证据。
    if (l1outStatus_.value(QStringLiteral("failures")).toInt() > 0) return false;
    return l1outStatus_.value(QStringLiteral("last_ok_ms")).toLongLong() > 0;
}

bool HypervisorClient::edgeProbablyOnline() const
{
    // 调度用：一次没试过时也要给它机会，否则永远是「未验证」→ 自动建议永不触发。
    if (!l1out_ || !l1out_->configured()) return false;
    return l1outStatus_.value(QStringLiteral("failures")).toInt() == 0;
}

bool HypervisorClient::cloudAdviceInUse() const
{
    // v2.3：出网授权统一走 adviceEgressAllowed()（含脱敏趋势上报/个性化/通道/端点）。
    if (!adviceEgressAllowed()) return false;
    if (!cloudAdviceAuto_) return false;                 // 用户手动选了本地
    if (!edgeOnline()) return false;                      // 边不在线
    return true;
}

bool HypervisorClient::nightAdviceAvailable() const
{
    return !cloudAdviceInUse();
}

QString HypervisorClient::nightAdviceUnavailableReason() const
{
    if (!cloudAdviceInUse()) return QString();
    return i18n::t(QStringLiteral("边在线且已开启自动云推理，夜间建议由边/云端生成；"
                                   "要改用端侧夜间推理，请先关闭「自动云推理」"));
}

void HypervisorClient::setMorningCloudBatch(bool on)
{
    if (morningCloudBatch_ == on) return;
    morningCloudBatch_ = on;
    QSettings settings;
    settings.setValue(QStringLiteral("advice/cloud/morningBatch"), morningCloudBatch_);
    settings.sync();
    emit morningCloudBatchChanged();
}

void HypervisorClient::reportMorningBatch(int hour)
{
    if (!morningCloudBatch_) return;
    // 只在「夜间推理没进行」时补报：云推理在用时夜里没跑本地推理，整晚的趋势
    // 没人管；夜间推理本身在跑的话它已经覆盖了夜间数据，再补一次是重复。
    if (nightAdviceAvailable()) return;
    if (!cloudAdviceInUse()) return;
    if (lastModuleId_ <= 0) return;
    if (localInference_ || busy_) return;
    if (!connected_ || !helloDone_) return;

    // 「早上第一次」：以夜间窗口的结束小时为起点给 3 小时窗口
    // （默认 23:00-07:00 → 7/8/9/10 点都算早上）。窗口外（半夜/下午）的
    // 报时不触发。
    const QVariantMap night = nightAdviceSettings();
    const int endMinute = night.value(QStringLiteral("end_min")).toInt();
    const int morningStartHour = qBound(0, endMinute / 60, 23);
    if (hour < morningStartHour || hour > morningStartHour + 3) return;

    // 当天去重：同一天多次整点报时只补一次。
    const QDate today = QDate::currentDate();
    if (lastMorningBatchDay_.isValid() && lastMorningBatchDay_ == today) return;
    lastMorningBatchDay_ = today;

    qInfo("cloud advice: morning batch at %02d:00, module=%d window=24h", hour, lastModuleId_);
    // 用 24h 窗口重跑一次：内部会走 advise → maybeRequestL1Out，
    // 把整晚的脱敏趋势一并送去边/云。
    refresh(lastModuleId_, 24LL * 60 * 60 * 1000);
}

void HypervisorClient::setNightAdviceSpeech(bool on)
{
    if (nightAdviceSpeech_ == on) return;
    nightAdviceSpeech_ = on;
    QSettings settings;
    settings.setValue(QStringLiteral("advice/night/speech"), nightAdviceSpeech_);
    settings.sync();
    emit nightAdviceSpeechChanged();
}

void HypervisorClient::setPastelEggUnlocked(bool on)
{
    if (pastelEggUnlocked_ == on) return;
    pastelEggUnlocked_ = on;
    // 不写 QSettings：彩蛋是当次会话的临时状态。
    emit pastelEggUnlockedChanged();
}

void HypervisorClient::pushAdviceModelVariant()
{
    // hello 后与切换时都走这里：daemon 侧 setModelVariant + 重启子进程。
    sendRequest(QStringLiteral("advice.set_model"),
                {{QStringLiteral("variant"), adviceModelVariant_}},
                [](const QJsonObject &) {});
}
