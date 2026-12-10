#include "ConnectionManager.h"
#include "i18n/Translations.h"

#include "core/NetworkGate.h"
#include "security/UserDatabase.h"
#include "LaneGate.h"
#include "DeviceDirectPolicy.h"
#include <QJsonDocument>
#include <QJsonArray>
#include <QFile>
#include <QDateTime>
#include <QStandardPaths>
#include <QSysInfo>
#include <QRegularExpression>
#include <QCryptographicHash>
#include <QSettings>
#include <QDir>

static qint64 now() { return QDateTime::currentMSecsSinceEpoch(); }

namespace {
// §E-12：超时集中在这里，改平台/链路不必全局搜数字。
// 安装 helper（pkexec 复制 + 校验）是本地文件操作，30 s 远大于实测（<2 s），
// 超时只用于兜底"pkexec 卡在授权对话框"，避免会话永久停在 installing_package。
constexpr int kInstallerTimeoutMs = 30000;
// package_tool 下载 + 验签：1 MiB 包经热点/BLE 数据链路，官方实测 <20 s；
// 取 90 s 是给热点关联留余量（模块刚开热点时 STA 关联可能数秒）。
constexpr int kPackageToolTimeoutMs = 90000;
// 位置事件的可路由形态（pbr-secure-v1 §4.3）。
// 四项缺一不可：旧版桥板不发这些字段，缺失时保持既有行为、不路由，
// 避免把兼容性做成回归。
struct SlotPosition
{
    QString bridgeId;
    QString deviceId;
    QString generation;
    int slotId = -1;
    bool valid() const
    {
        return slotId >= 0 && !bridgeId.isEmpty() && !generation.isEmpty() && !deviceId.isEmpty();
    }
};

SlotPosition slotPositionOf(const QJsonObject &event)
{
    SlotPosition position;
    const QJsonValue slot = event.value(QStringLiteral("slot_id"));
    if (slot.isDouble()) position.slotId = slot.toInt(-1);
    position.bridgeId = event.value(QStringLiteral("bridge_id")).toString();
    position.deviceId = event.value(QStringLiteral("device_id")).toString();
    position.generation = event.value(QStringLiteral("binding_generation")).toString();
    return position;
}
} // namespace

ConnectionManager::ConnectionManager(QObject *parent) : QObject(parent), modules_(this), pogo_(this) {
    connect(this, &ConnectionManager::cardsChanged, this, [this] { cards_.synchronize(cards()); });
    connect(&pogo_, &TransportBase::connected, &hostEvents_, &HostEventDetector::reset);
    connect(&pogo_, &TransportBase::connected, this, [this] {
        bridgeMonitor_.setConnected(true);
        // 首次连上不会走 handleBridgeRestored；这里显式放行刷卡/绑卡。
        emit bridgeAvailabilityChanged(true);
    });
    connect(&bridgeMonitor_, &BridgeConnectionMonitor::connectionChanged, this, [this](bool) { emit bridgeConnectionChanged(); });
    connect(&bridgeMonitor_, &BridgeConnectionMonitor::unavailable, this, [this] {
        handleBridgeUnavailable();
    });
    // 桥板重新连上：解除位置 unknown 并允许新的物理插入判定。
    connect(&bridgeMonitor_, &BridgeConnectionMonitor::connectionChanged, this,
            [this](bool connected) {
        if (connected) handleBridgeRestored();
    });
    connect(&pogo_, &TransportBase::controlEvent, this, [this](const QJsonObject &event) {
        // 电量遥测不是模块事件，不参与 attach 判定。
        if (event.value("event").toString() == QLatin1String("battery"))
            handleBatteryEvent(event);
    });
    connect(&pogo_, &TransportBase::controlEvent, &hostEvents_, &HostEventDetector::consume);
    connect(&hostEvents_, &HostEventDetector::detected, this, [this](const QJsonObject &event) {
        // T-08：RC522 是桥板级事件，不进入 attach 路径。
        if (event.value("event").toString() == QLatin1String("rfid_card")) {
            if (!positionOpsAllowed()) {
                // §10.3：桥板失联时位置未知，禁止新的刷卡。
                qWarning().noquote() << "rfid_card dropped: bridge unavailable";
                return;
            }
            // raw UID 只经信号传递一次，接收方必须立即派生并丢弃。
            emit cardPresented(event.value("uid").toString(),
                               event.value("uid_len").toInt(-1));
            return;
        }
        attach(event);
    });
    connect(&pogo_, &TransportBase::disconnected, this, [this](const auto &reason) {
        bridgeMonitor_.setConnected(false);
        status_ = "控制桥断开：" + reason;
        emit cardsChanged();
    });
    connect(&pogo_, &TransportBase::error, this, [this](const auto &s) { status_ = s; emit cardsChanged(); });
    connect(&modules_, &ModuleManager::error, this, [this](const auto &id, const auto &m) {
        auto s = sessions_.value(id); if (s) state(s, "error", m);
    });
    connect(&modules_, &ModuleManager::event, this, [this](const auto &id, const auto &type, const auto &json) {
        auto s = sessions_.value(id); if (s && !s->stopping) {
            const QJsonObject payload = QJsonDocument::fromJson(json.toUtf8()).object();

            // 报告 §6.1：模块只发原始观测，历史写进当前用户的加密库。
            // 模块自己不再写明文 JSON；这里拿不到 DB 就不写，不伪造归属。
            if (type == QLatin1String("sample")) {
                const QJsonValue temperature = payload.value(QStringLiteral("temperature_C"));
                if (temperature.isDouble() && observationSink)
                    observationSink(id, temperature.toDouble());
            }

            pages_.update(id, payload.toVariantMap());
            s->message = json.left(2048); emit cardsChanged();
        }
    });
    modules_.sender = [this](const QString &id, quint8 t, const QByteArray &data) {
        auto s = sessions_.value(id);
        const bool allowed = s && s->loaded && s->ready && !s->stopping;
        if (!allowed) {
            qWarning().noquote() << "module data blocked: loaded=" << (s ? s->loaded : false)
                                 << "ready=" << (s ? s->ready : false) << "session=" << id;
            return false;
        }
        return send(s, "data", {{"payload", QString::fromLatin1(data.toBase64())}}, t);
    };
    modules_.controlSender = [this](const QString &id, quint8 cmd, const QByteArray &payload, quint16 *seq) {
        auto s = sessions_.value(id); if (!s || s->stopping) return false;
        if (!payload.isEmpty()) return false;
        QString command;
        if (cmd == PI_BRIDGE_CONTROL_PING) command = "ping";
        else if (cmd == PI_BRIDGE_CONTROL_STATUS) command = "status";
        else return false;
        quint32 bridgeSequence = 0;
        const bool sent = pogo_.sendCommand({{"command", command}}, &bridgeSequence);
        if (sent && seq) *seq = quint16(bridgeSequence);
        return sent;
    };
    // 设备直连模块的数据轮询：插件的 network_request 是同步 IPC，只能由宿主在
    // 自己的线程里驱动，所以节奏放在这里（插件不自己起线程/定时器）。
    QTimer *directPoll = new QTimer(this);
    directPoll->setInterval(1000);
    connect(directPoll, &QTimer::timeout, this, [this] {
        for (auto s : sessions_) {
            if (!s->direct || !s->loaded || s->stopping) continue;
            if (!s->packagePath.isEmpty()) modules_.action(s->instance, QStringLiteral("sync"));
        }
    });
    directPoll->start();

    tick_.setInterval(1000);
    connect(&tick_, &QTimer::timeout, this, [this] {
        for (auto s : sessions_) {
            if (s->stopping) continue;
            // 设备直连会话的数据面在模块自己的 HTTPS 服务上，PBR 只承载控制面。
            // 这里没有 lastSeen 可看，判超时会把稳定可用的模块打成「正在重连」，
            // 还会连带关掉已打开的页面。在线状态由设备通道自己维护。
            if (s->direct) continue;
            if (s->ready) {
                if (s->closePending && now() >= s->closeDeadline) {
                    if (s->awaitingPeerClose) { stop(s, "等待模块关闭确认超时，已安全关闭本地会话"); continue; }
                    if (s->closeRetries >= 3) { stop(s, "断开确认超时，已安全关闭本地会话"); continue; }
                    ++s->closeRetries;
                    sendCloseRequest(s);
                    continue;
                }
                if (now() - s->lastSeen > 6000) lost(s->instance, "数据超时，正在重连");
                else if (!s->closePending) send(s, "ping");
            } else if (s->lostAt && now() - s->lostAt > 30000) stop(s, "重连超时");
            else if (s->retryAt && now() >= s->retryAt) { s->retryAt = now() + 3000; connectData(s); }
        }
    });
    // §E-1：worker 模式的模块加载是异步的，结果统一在这里收口。
    connect(&modules_, &ModuleManager::loaded, this,
            [this](const QString &instance, bool ok, const QString &code, bool refresh) {
        finishModuleLoad(instance, ok, code, refresh);
    });
    tick_.start();
}
ConnectionManager::~ConnectionManager() {
    tick_.stop();
    for (auto s : sessions_) {
        s->stopping = true;
        releaseHotspot(s);
        if (s->receiver) s->receiver->cancel();
        if (s->installer) { s->installer->disconnect(this); s->installer->kill(); s->installer->waitForFinished(2000); }
        if (s->lan) s->lan->close();
        if (s->ble) s->ble->close();
        modules_.unload(s->instance);
    }
}
bool ConnectionManager::configure(const QString &path) {
    QFile f(path); if (!f.open(QIODevice::ReadOnly)) { status_ = f.errorString(); return false; }
    QJsonParseError error;
    const auto doc = QJsonDocument::fromJson(f.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) { status_ = "配置 JSON 无效: " + error.errorString(); return false; }
    config_ = doc.object(); profiles_ = config_.value("modules").toObject();
    if (profiles_.isEmpty()) { status_ = "配置缺少 modules"; return false; }
    const QDir base = QFileInfo(path).absoluteDir();
    for (const auto *key : {"public_key", "package_tool", "cache"}) {
        const auto value = config_.value(key).toString();
        if (!value.isEmpty() && QDir::isRelativePath(value)) config_[key] = base.absoluteFilePath(value);
    }
    return true;
}
bool ConnectionManager::start(const QString &device) {
    bridgeMonitor_.enable(); emit bridgeConnectionChanged();
    return pogo_.open(device);
}
QVariantList ConnectionManager::slotStatus() const {
    QVariantList list;
    for (int slot = 0; slot < 2; ++slot) {
        const SlotRouter::Binding binding = slotRouter_.binding(slot);
        QVariantMap entry{{"slot", slot}, {"bound", binding.valid()}};
        if (binding.valid()) {
            entry.insert("bridgeId", binding.bridgeId);
            entry.insert("deviceId", binding.deviceId);
            entry.insert("generation", binding.generation);
            entry.insert("instance", binding.instance);
            entry.insert("boundAt", binding.boundAt);
            entry.insert("bridgeOnline", slotRouter_.bridgeOnline(binding.bridgeId));
        }
        list.append(entry);
    }
    return list;
}

QVariantMap ConnectionManager::slotStats() const {
    return QVariantMap{
        {"accepted", QVariant::fromValue(slotRouter_.acceptedCount())},
        {"rejected", QVariant::fromValue(slotRouter_.rejectedCount())},
        {"lastRejection", slotRouter_.lastRejection()},
    };
}

QVariantList ConnectionManager::cards() const {
    QVariantList list;
    for (auto s : sessions_) {
        const bool direct = s->direct;
        // 标题回退链（2026-12）：直连设备不一定会进 ModuleManager（无包直连 /
        // 架构不符 / 加载被拒都会跳过），只看 modules_.manifest 就会退化成
        // 「模块 81」。这里依次用：会话标题 → 已验签 manifest → 按 module_id
        // 扫盘找到的 manifest → 已加载 manifest → 最后才是「模块 N」。
        QString cardTitle = s->title;
        if (cardTitle.isEmpty())
            cardTitle = s->verifiedManifest.value(QStringLiteral("name")).toString();
        if (cardTitle.isEmpty())
            cardTitle = manifestLabelForModuleId(s->id).first;
        if (cardTitle.isEmpty())
            cardTitle = modules_.manifest(s->instance).value(QStringLiteral("name")).toString();
        if (cardTitle.isEmpty())
            cardTitle = QStringLiteral("模块 %1").arg(s->id);
        QString cardIcon = s->icon;
        if (cardIcon.isEmpty())
            cardIcon = s->verifiedManifest.value(QStringLiteral("icon")).toString();
        if (cardIcon.isEmpty())
            cardIcon = manifestLabelForModuleId(s->id).second;
        if (cardIcon.isEmpty())
            cardIcon = modules_.manifest(s->instance).value(QStringLiteral("icon")).toString();
        list.append(QVariantMap{{"instance", s->instance}, {"moduleId", s->id}, {"state", s->state},
            {"deviceUid", s->deviceUid},
            {"message", s->message}, {"progress", s->progress}, {"contact", s->contact},
            {"ready", s->ready && s->loaded && !s->stopping},
            {"page", direct ? s->pageUrl : modules_.page(s->instance)},
            {"direct", direct},
            {"title", cardTitle},
            {"icon", cardIcon},
            {"packageId", modules_.manifest(s->instance).value("id").toString()},
            {"networkApi", modules_.manifest(s->instance).value("network_api").toString()},
            {"fileApi", modules_.manifest(s->instance).value("file_api").toString(QStringLiteral("none"))},
            {"actions", modules_.manifest(s->instance).value("actions").toArray().toVariantList()}});
    }
    return list;
}

QString ConnectionManager::modulePackageId(const QString &instance) const
{
    return modules_.manifest(instance).value(QStringLiteral("id")).toString();
}

QString ConnectionManager::stateLabel(const QString &state) const
{
    // 文案沿用 Main.qml 原有那套（中文原文，QML 侧再包 I18n.t 做英文）；
    // 并补上 Main.qml 漏掉的 installing_package（安装到只读模块目录的 30 s 窗口）。
    static const QHash<QString, QString> labels{
        {QStringLiteral("attached"), QStringLiteral("检测到模块")},
        {QStringLiteral("connecting"), QStringLiteral("正在连接")},
        {QStringLiteral("downloading_package"), QStringLiteral("下载功能包")},
        {QStringLiteral("verifying_package"), QStringLiteral("验证签名")},
        {QStringLiteral("installing_package"), QStringLiteral("安装功能包")},
        {QStringLiteral("awaiting_trust"), QStringLiteral("等待权限确认")},
        {QStringLiteral("loading_plugin"), QStringLiteral("加载界面")},
        {QStringLiteral("ready"), QStringLiteral("已连接")},
        {QStringLiteral("contact_detached"), QStringLiteral("无线已连接，触点已断开")},
        {QStringLiteral("data_lost"), QStringLiteral("正在重连")},
        {QStringLiteral("error"), QStringLiteral("连接失败")},
        {QStringLiteral("disconnecting"), QStringLiteral("正在断开")},
        {QStringLiteral("unloading"), QStringLiteral("正在卸载")},
        {QStringLiteral("closed"), QStringLiteral("已断开")},
    };
    const auto it = labels.constFind(state);
    // 兜底与 Main.qml 原实现一致（|| state）：状态机新增状态而文案没跟上时，
    // 至少把原始状态名交给调用方，不要静默显示空串。
    return it == labels.constEnd() ? state : i18n::t(it.value());
}

void ConnectionManager::state(const QSharedPointer<Session> &s, const QString &value, const QString &text) {
    logState(s, value, text);
    // 迁移失败时 tryTransition 已打 warning；这里不重复处理，但仍不更新
    // s->state / 不伪造进度，保证卡片显示与实际状态机一致。
    tryTransition(s, value, text);
}

void ConnectionManager::logState(const QSharedPointer<Session> &s, const QString &value, const QString &text) {
    qInfo().noquote() << "Module session state:" << s->id << s->instance << value << text;
}

bool ConnectionManager::tryTransition(const QSharedPointer<Session> &s, const QString &value, const QString &text) {
    if (!s || !s->machine) return false;
    if (s->machine->request(value, text)) return true;
    qWarning().noquote() << "Module session transition rejected:" << s->id << s->instance
                         << value << "from" << s->state << "-" << text;
    return false;
}
void ConnectionManager::attach(const QJsonObject &e) {
    if (!HostEventDetector::valid(e)) return;
    const auto instance = e.value("module_instance").toString();
    const auto type = e.value("event").toString();
    if (type == "attach") {
        const auto moduleConfig = e.value("module_config").toObject();
        // §E-9：pin_sha256 是 TLS 信任锚指纹，完整值不进日志（会被审计导出/
        // 工单附件带走）。只留前 8 位供排查"是不是同一把指纹"。
        const QString pin = moduleConfig.value("pin_sha256").toString();
        const QString pinHint = pin.isEmpty() ? QStringLiteral("none")
                                              : pin.left(8) + QStringLiteral("...");
        qInfo().noquote() << "Module-provided config:" << instance
                          << "schema=" << moduleConfig.value("schema").toString()
                          << "mode=" << moduleConfig.value("transport_mode").toString()
                          << "package=" << moduleConfig.value("package_transport").toString()
                          << "pin_prefix=" << pinHint;
    }
    if (type == "detach") {
        // 位置事件先过槽位路由：迟到的 detach 不得解掉新设备的绑定，
        // 也不得把新会话的 contact 清掉。旧格式事件不带这些字段，跳过。
        const SlotPosition position = slotPositionOf(e);
        if (position.valid()) {
            const auto decision = slotRouter_.release(position.bridgeId, position.slotId,
                                                      position.generation, now());
            if (decision.verdict != SlotRouter::Verdict::Accepted) {
                qWarning().noquote() << "Slot detach rejected:" << instance
                                     << SlotRouter::verdictName(decision.verdict) << decision.detail;
                return;
            }
        }
        suppressedInstances_.remove(instance);
        auto s = sessions_.value(instance);
        if (s && e.value("module_id").toInt(-1) == s->id) {
            if (s->contact) emit deviceDetached(instance);
            s->contact = false;
            if (s->loaded && s->ready) state(s, "contact_detached", "触点已拔出，数据会话继续");
            emit cardsChanged();
        }
        return;
    }
    if (suppressedInstances_.contains(instance)) return;
    const double numericId = e.value("module_id").toDouble(-1);
    if (type != "attach" || numericId < 1 || numericId > 255 || numericId != int(numericId) ||
        !QRegularExpression("^[A-Za-z0-9_-]{1,64}$").match(instance).hasMatch()) return;
    {
        // 双槽路由：同一槽换设备必换 binding_generation，旧代次的迟到 attach
        // 在这里被拒，不会建立/覆盖会话。重复上报同代次是幂等的。
        const SlotPosition position = slotPositionOf(e);
        if (position.valid()) {
            const auto decision = slotRouter_.bind(position.bridgeId, position.slotId,
                                                   position.deviceId, position.generation,
                                                   instance, now());
            if (decision.verdict != SlotRouter::Verdict::Accepted) {
                qWarning().noquote() << "Slot attach rejected:" << instance
                                     << SlotRouter::verdictName(decision.verdict) << decision.detail;
                return;
            }
        }
    }
    if (sessions_.contains(instance)) {
        auto s = sessions_[instance];
        if (s->id != int(numericId) || s->stopping) return;
        // 设备直连模块靠每帧 attach 报活，重复上报必须幂等：下面那段是按
        // transport_mode 判断「模块传输配置变了要重建」，而直连会话的
        // transport_mode 是宿主填的 device_https，与模块自报的 fixed_hotspot_lan
        // 天然不同，会每帧都判成「配置已更新」→ 拆会话 → 页面被关。
        if (s->direct) {
            s->contact = true;
            s->lastSeen = now();
            // 触点曾拔开的话，重新吸附时把卡片从「触点已断开」拉回可用：
            // 无线数据会话本来就没断，直连模块的页面不受触点影响。
            if (s->state == QLatin1String("contact_detached"))
                state(s, "ready", "模块已就绪（设备直连）");
            emit cardsChanged();
            return;
        }
        QJsonObject updatedProfile = s->profile;
        if (TransportPolicy::applyModuleConfig(&updatedProfile, e.value("module_config").toObject()) &&
            (updatedProfile.value("transport_mode") != s->profile.value("transport_mode") ||
             updatedProfile.value("package_transport") != s->profile.value("package_transport"))) {
            qInfo().noquote() << "Module transport config changed; replacing session:" << instance
                              << s->profile.value("transport_mode").toString() << "->"
                              << updatedProfile.value("transport_mode").toString();
            s->contact = true;
            stop(s, "模块传输配置已更新，正在按新配置重建会话");
            return;
        }
        // 重复 attach 是幂等的：已绑定设备顺手刷新 last_seen，并记住最新的
        // module_instance（会话重插后可能换实例名，绑定表要跟着更新，否则
        // 「登录后按绑定记录找回会话」会指向一个不存在的实例）。
        if (!s->deviceUid.isEmpty() && deviceBinding_ && deviceBinding_->userDatabase()) {
            deviceBinding_->userDatabase()->touchBoundDevice(s->deviceUid, now());
            if (s->binding.verdict == security::DeviceBinding::Verdict::AlreadyBoundBySelf)
                deviceBinding_->bindLocal(s->deviceUid, s->id, activeUserId_, nullptr, instance);
        }
        if (s->contact) return; // Periodic live-state announcements are idempotent.
        s->contact = true;
        if (s->loaded && s->ready) state(s, "ready", "模块触点已恢复");
        // 只有触点真的拔插过才重新提示归属。桥板每 3 s 重播 attach，如果每次
        // 都发冲突信号，用户选完「仅本次使用」三秒后弹窗又回来。
        if (s->binding.verdict == security::DeviceBinding::Verdict::BoundByOther)
            emit deviceBindingConflict(s->deviceUid, s->binding.ownerDisplayName,
                                       s->binding.ownerIsAdmin, s->id);
        emit cardsChanged(); return;
    }
    if (sessions_.size() >= 8) { status_ = "模块数量已达上限"; emit cardsChanged(); return; }
    auto s = QSharedPointer<Session>::create(); s->id = int(numericId); s->instance = instance;
    s->profile = profiles_.value(QString::number(s->id)).toObject();
    // 设备绑定（§3.1）：module_uid 可选；存在时必须是 32 hex，格式错拒绝本次
    // attach（旧桥板不带该字段，直接继续，行为与引入本功能前一致）。
    QString moduleUid = e.value(QStringLiteral("module_uid")).toString();
    if (!moduleUid.isEmpty() && !security::DeviceBinding::validDeviceUid(moduleUid)) {
        qWarning().noquote() << "module attach rejected: invalid module_uid" << instance;
        emit announcement(i18n::t(QStringLiteral("模块指纹格式错误：module_uid 必须是 32 位小写十六进制")));
        return;
    }
    if (moduleUid.isEmpty()) {
        // 桥板没上报 module_uid（旧桥板固件/模块没报 MAC）。用实例名派生一个
        // 稳定指纹，让账户绑定至少可用；它不是桥板认证过的身份，日志明确标注。
        // 桥板升级并上报 uid 后，这里自动走真实指纹。
        const QByteArray digest = QCryptographicHash::hash(instance.toUtf8(),
                                                           QCryptographicHash::Sha256).left(16);
        moduleUid = QString::fromLatin1(digest.toHex());
        qWarning().noquote() << "module_uid missing; derived from instance" << instance
                             << moduleUid.left(8) << "...";
    }
    const auto moduleConfig = e.value("module_config").toObject();
    qInfo().noquote() << "Module attach identity:" << instance
                      << "module_id=" << int(e.value("module_id").toDouble(-1))
                      << "module_uid=" << (e.value("module_uid").toString().isEmpty()
                                            ? QStringLiteral("(none)")
                                            : e.value("module_uid").toString().left(8) + "...");
    // Module-provided configuration is authoritative for data/package lanes.
    // The host profile supplies only local credentials, BLE discovery identity,
    // trust key, and network endpoint details; it cannot override the module.
    const bool moduleConfigValid = TransportPolicy::applyModuleConfig(&s->profile, moduleConfig);
    sessions_.insert(instance, s);
    // 设备绑定（§4.1）：只在带 module_uid 时判定；NoUid 不碰设备表。
    if (!moduleUid.isEmpty()) applyBindingVerdict(s, moduleUid);
    QTimer::singleShot(0, this, [this, instance] {
        auto session = sessions_.value(instance);
        if (session && !session->stopping) emit deviceAttached(instance, session->id);
    });
    // 直连判定要在建状态机之前拿到：attached→ready 这条边只对直连会话开放，
    // 插件模块仍需经过下载/校验/加载（见 SessionStateMachine 的说明）。
    s->direct = DeviceDirectPolicy::declared(moduleConfig);
    s->machine = new SessionStateMachine(this, s->direct);
    connect(s->machine, &SessionStateMachine::changed, this, [this, instance](const QString &value, const QString &text) {
        auto session = sessions_.value(instance); if (!session) return;
        session->state = value; session->message = text; status_ = text;
        emit cardsChanged(); emit announcement(text);
        if (value == "unloading" && session->releasing) {
            modules_.unload(instance); pages_.remove(instance); session->loaded = false;
            state(session, "closed", "模块已断开");
        } else if (value == "closed" && session->releasing) finishRelease(session);
    });
    state(s, "attached", "检测到模块，Host 已完成唤醒确认");
    // 设备直连（DeviceDirectPolicy）：模块自带业务服务端，数据面不属于 PBR。
    // 这类模块没有 profile、没有插件包、没有 manifest，因此不走下面的
    // 「认证信息 → 传输策略 → 建连接」流程，直接进入 ready。
    // 判定只看 module_config 的取值（business_adapter + https_port），不认
    // module_id —— 新模块只要这样自描述就能接进来，宿主代码不用改。
    if (s->direct) {
        s->profile["transport_mode"] = QStringLiteral("device_https");
        s->profile["business_adapter"] = DeviceDirectPolicy::adapter(moduleConfig);
        // 优先走**标准插件路径**：模块根目录里若有这个 module_id 的预装包，
        // 就按 ModuleManager 加载（manifest 校验、worker 隔离、页面注入都与
        // 插件模块一致），数据由插件经 network_request 拉、emit_event 上行。
        // 没有预装包时退回宿主内置页面（directModuleProvider），保证旧形态可用。
        const QString packageDir = findPreinstalledPackage(s->id);
        if (!packageDir.isEmpty()) {
            // 设备四要素放进 profile：插件在 on_attach 的 transport_json 里读它们。
            // 来源是配对文件，宿主持有，插件不落盘。
            QFile pairing(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
                          + QStringLiteral("/xiaotian-device.json"));
            if (pairing.open(QIODevice::ReadOnly)) {
                const QJsonObject device = QJsonDocument::fromJson(pairing.readAll()).object();
                pairing.close();
                s->profile["device_host"] = device.value(QStringLiteral("host")).toString();
                s->profile["device_port"] = device.value(QStringLiteral("port")).toInt(8443);
                s->profile["pin_sha256"] = device.value(QStringLiteral("pin_sha256")).toString();
                s->profile["token"] = device.value(QStringLiteral("token")).toString();
            }
            // 设备直连模块的「在线」不靠 transport：模块就在网段里，数据由插件
            // 经 network_request 拉。ready 必须在加载前就置上，否则 loadVerified
            // 会把「没有数据连接」当成 data_lost（那会让卡片一直显示正在重连）。
            s->ready = true;
            s->packagePath = packageDir;
            s->verifiedManifest =
                QJsonDocument::fromJson([&packageDir] {
                    QFile f(packageDir + QStringLiteral("/manifest.json"));
                    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
                }()).object();
            // 名称与图标在 manifest 里，别等 ModuleManager 加载完再取：
            // 加载是异步的，失败（架构不符/被拒）时 instances_ 里没有条目，
            // 卡片标题就会退化成「模块 81」。这里先落到会话上。
            if (s->title.isEmpty())
                s->title = s->verifiedManifest.value(QStringLiteral("name")).toString();
            if (s->icon.isEmpty())
                s->icon = s->verifiedManifest.value(QStringLiteral("icon")).toString();
            QFile key(config_.value("public_key").toString());
            key.open(QIODevice::ReadOnly);
            s->trustKey = QString::fromLatin1(QCryptographicHash::hash(
                key.readAll() + QJsonDocument(s->verifiedManifest).toJson(QJsonDocument::Compact),
                QCryptographicHash::Sha256).toHex());
            qInfo().noquote() << "device-direct transport keys:" << s->profile.keys()
                              << "host=" << s->profile.value("device_host").toString()
                              << "port=" << s->profile.value("device_port").toInt();
            loadVerified(s);
            qInfo().noquote() << "device-direct module loaded via preinstalled package:"
                              << instance << packageDir;
            emit cardsChanged();
            return;
        }
        s->loaded = true;
        s->ready = true;
        if (directModuleProvider) {
            const auto parts = directModuleProvider(instance, s->id, moduleConfig);
            s->title = parts.title;
            s->icon = parts.icon;
            s->pageUrl = parts.pageUrl;
            if (!parts.pageUrl.isEmpty()) pages_.registerPage(instance, parts.pageUrl);
            pages_.registerExternalModel(instance, parts.model);
        }
        if (s->pageUrl.isEmpty()) {
            // 既没有预装插件包、宿主也没有内置页（pages/ 机制已废弃）：
            // 这种会话没有任何界面可展示，报「已连接」是不诚实的 ——
            // 用户会看到「已连接 + 模块 81 且点不开」。
            qWarning().noquote() << "device-direct module has no package and no page:" << instance;
            state(s, "error", i18n::t(QStringLiteral("未找到插件包（module_id=%1）")).arg(s->id));
            emit cardsChanged();
            return;
        }
        state(s, "ready", "模块已就绪（设备直连）");
        qInfo().noquote() << "Device-direct module ready:" << instance << "id=" << s->id
                          << "adapter=" << s->profile.value("business_adapter").toString();
        emit cardsChanged();
        return;
    }
    if (!moduleConfigValid) {
        state(s, "error", moduleConfig.isEmpty() ? "缺少模块提供的传输配置文件" : "模块传输配置文件无效或版本不支持");
        return;
    }
    if (s->profile.isEmpty() || s->profile.value("token").toString().isEmpty()) { state(s, "error", "缺少预置模块配置/认证信息"); return; }
    const auto policy = TransportPolicy::fromProfile(s->profile);
    if (!policy.valid()) { state(s, "error", "未知传输方式或包传输配置"); return; }
    if (!policy.packageUsesDataLane() && s->profile.value("package_url").toString().isEmpty()) {
        state(s, "error", "HTTP插件包模式缺少package_url"); return;
    }
    if (policy.allowsLan()) {
        s->lan = new HotspotLanTransport(this);
        connect(s->lan, &TransportBase::connected, this, [this, instance] {
            auto s = sessions_.value(instance); if (!s || s->stopping) return; s->lanConnected = true;
            // TLS 指纹已比对通过（HotspotLanTransport 只在 pinnedVerified 后 emit connected）。
            if (s->laneGate) s->laneGate->markAuthenticated(LaneGate::Lane::Lan);
            send(s, "session_open", {{"token", s->profile.value("token")}, {"transport_choice", "hotspot_lan"}}, 2);
        });
        connect(s->lan, &TransportBase::payloadReceived, this, [this, instance](quint8 t, const auto &p) { receive(instance, t, p); });
        connect(s->lan, &TransportBase::disconnected, this, [this, instance](const auto &m) {
            auto s = sessions_.value(instance); if (s) transportLost(s, 2, m);
        });
        connect(s->lan, &TransportBase::error, this, [this, instance](const auto &m) {
            auto s = sessions_.value(instance); if (s) transportLost(s, 2, m);
        });
    }
    if (policy.allowsBle()) {
        s->ble = new BleTransport(this);
        connect(s->ble, &TransportBase::connected, this, [this, instance] {
            auto s = sessions_.value(instance); if (!s || s->stopping) return; s->bleConnected = true;
            // 挑战-响应已通过（BleTransport 只在 authenticated 后 emit connected）。
            if (s->laneGate) s->laneGate->markAuthenticated(LaneGate::Lane::Ble);
            send(s, "session_open", {{"token", s->profile.value("token")}, {"transport_choice", "ble"}}, 1);
        });
        connect(s->ble, &TransportBase::payloadReceived, this, [this, instance](quint8 t, const auto &p) { receive(instance, t, p); });
        connect(s->ble, &TransportBase::error, this, [this, instance](const auto &m) { auto s = sessions_.value(instance); if (s) transportLost(s, 1, m); });
        connect(s->ble, &TransportBase::disconnected, this, [this, instance](const auto &m) { auto s = sessions_.value(instance); if (s) transportLost(s, 1, m); });
    }
    s->lostAt = 0; s->retryAt = 0;

    // §0.8.5：本次 attach 的 lane 门控。绑定当前用户；未登录时为匿名会话，
    // 业务数据在 requestSwitch 时会被 RejectedNoSession/RejectedUnbound 拦下。
    if (!s->laneGate) {
        s->laneGate = new LaneGate();
        const QString gateSession = s->instance;
        connect(s->laneGate, &LaneGate::invalidated, this, [this, gateSession](const QString &reason) {
            auto session = sessions_.value(gateSession);
            if (!session) return;
            qInfo().noquote() << "lane gate invalidated:" << gateSession << reason;
        });
        connect(s->laneGate, &LaneGate::switchRequired, this, [this, gateSession](int lane) {
            auto session = sessions_.value(gateSession);
            if (!session) return;
            // 切换时丢弃未完成分片，不重传；由连接重跑一次 connectData。
            qInfo().noquote() << "lane switch required:" << gateSession
                              << (lane == int(LaneGate::Lane::Lan) ? "hotspot_lan" : "ble");
        });
    }
    s->laneGate->beginAttach(activeUserId_, s->instance);

    state(s, "connecting", "正在连接模块"); connectData(s);
}
void ConnectionManager::connectData(const QSharedPointer<Session> &s) {
    // Product profiles are mutually exclusive: BLE-only or LAN-only. PBR1
    // control remains independent and never carries business/package data.
    const auto policy = TransportPolicy::fromProfile(s->profile);
    if (!policy.valid()) { state(s, "error", "未知传输方式或包传输配置"); return; }
    if (!s->candidateTransport) s->candidateTransport = policy.initialTransport();
    qInfo().noquote() << "Session handshake candidate:" << s->instance
                      << (s->candidateTransport == 2 ? "hotspot_lan" : "ble");
    if (s->candidateTransport == 2 && s->lan && policy.sessionNeedsHotspot() && !s->hotspotLease) {
        requestHotspot(s, false);
        return;
    }
    if (s->candidateTransport == 2 && s->lan) {
        // §0.8.1：LAN 必须指纹固定。profile 里没有 pin_sha256 就不连——
        // 空指纹等于不校验，宁可连不上也不降级明文。
        const QByteArray pinned =
            QByteArray::fromHex(s->profile.value("pin_sha256").toString().toLatin1());
        if (pinned.size() != 32) {
            state(s, "error", "LAN 缺少已登记的证书指纹（pin_sha256）");
            return;
        }
        const QString sessionName = s->instance;
        qInfo().noquote() << "Session LAN target:" << s->profile.value("address").toString()
                          << s->profile.value("port").toInt() << "pin_bytes" << pinned.size();
        connect(s->lan, &HotspotLanTransport::identityRejected, this,
                [this, sessionName](const QString &reason) {
            auto session = sessions_.value(sessionName);
            if (!session || session->stopping) return;
            qWarning().noquote() << "LAN identity rejected:" << sessionName << reason;
            state(session, "error", "IDENTITY_REJECTED");
        }, Qt::UniqueConnection);
        s->lan->connectToModule(QHostAddress(s->profile.value("address").toString()),
                                quint16(s->profile.value("port").toInt()), pinned,
                                QString::number(s->id));
    } else if (s->candidateTransport == 1 && s->ble) {
        QJsonObject bleConfig = s->profile.value("ble").toObject();
        // §0.8.2 应用层认证参数：密钥来自配对下发（T-03），只在内存里传。
        bleConfig.insert("module_id", s->id);
        bleConfig.insert("boot_id", s->profile.value("boot_id").toString());
        bleConfig.insert("session_key", s->profile.value("session_key").toString());
        const QString sessionName = s->instance;
        connect(s->ble, &BleTransport::authenticationFailed, this,
                [this, sessionName](const QString &reason) {
            auto session = sessions_.value(sessionName);
            if (!session || session->stopping) return;
            qWarning().noquote() << "BLE authentication failed:" << sessionName << reason;
            state(session, "error", "TRANSPORT_SECURITY_REQUIRED");
        }, Qt::UniqueConnection);
        s->ble->start(bleConfig);
    }
}
void ConnectionManager::handleBridgeUnavailable() {
    // 报告 §10.3：桥板 USB 失联只使位置变为 unknown 并禁止**新的**
    // 刷卡/绑卡/物理接入确认；已登记用户仍可用本机 PIN 解锁查看、停止或撤权。
    // 已认证且仍有效的无线业务**不因此中断**。
    bridgeUnavailable_ = true;
    // 把当前所有已绑定桥板在 SlotRouter 里标成离线，位置判定转 unknown。
    for (const auto &binding : slotRouter_.bindings()) {
        if (binding.valid()) slotRouter_.setBridgeOnline(binding.bridgeId, false);
    }
    status_ = "控制桥失联：位置未知，禁止新的刷卡/绑卡";
    qWarning().noquote() << "bridge unavailable; position-based operations blocked";
    emit bridgeUnavailable();
    emit bridgeAvailabilityChanged(false);
    emit cardsChanged();
}

void ConnectionManager::handleBridgeRestored() {
    if (!bridgeUnavailable_) return;
    bridgeUnavailable_ = false;
    for (const auto &binding : slotRouter_.bindings()) {
        if (binding.valid()) slotRouter_.setBridgeOnline(binding.bridgeId, true);
    }
    // 恢复后仍须重新认证与核对位置；这里不重建任何旧业务会话。
    status_ = "控制桥已恢复：需重新认证与核对位置";
    qInfo().noquote() << "bridge restored; re-authentication required";
    emit bridgeAvailabilityChanged(true);
    emit cardsChanged();
}

bool ConnectionManager::positionOpsAllowed() const {
    // 桥板在线才允许基于物理位置的新操作。
    return !bridgeUnavailable_;
}

void ConnectionManager::handleBatteryEvent(const QJsonObject &event) {
    // 桥板只报告电池本身；USB/外部供电仍需要 PG/VBUS 硬件信号，
    // 这里绝不由"电量计有读数"推断外部供电（见项目电源保护边界）。
    const QJsonObject battery = event.value(QStringLiteral("battery")).toObject();
    if (battery.isEmpty()) return;
    const bool valid = battery.value(QStringLiteral("valid")).toBool(false);
    const int percent = battery.value(QStringLiteral("percent")).toInt(-1);
    // 固件会带 volts（MAX17043 的 VCELL），此前被忽略。缺字段时按 -1 透传，
    // 由 PowerStatus 决定不显示，而不是编一个 0 V。
    const double volts = battery.value(QStringLiteral("volts")).toDouble(-1.0);
    // 只有新固件会带 crate；缺省用一个不可能的哨兵值，避免把 0 当成"静置"。
    const bool hasCrate = battery.contains(QStringLiteral("crate"));
    const double crate = hasCrate ? battery.value(QStringLiteral("crate")).toDouble(0.0) : -999.0;
    if (!valid || percent < 0 || percent > 100) {
        // 缺电池/电量计无应答：发"未知"，不伪造 0 %。
        emit batteryReported(-1, false, QStringLiteral("unknown"), -1.0, -999.0);
        return;
    }
    const QString source = battery.value(QStringLiteral("source")).toString(QStringLiteral("battery"));
    emit batteryReported(percent, true, source, volts, crate);
}

void ConnectionManager::setActiveUserId(const QString &userId) {
    if (activeUserId_ == userId) return;
    const bool wasEmpty = activeUserId_.isEmpty();
    activeUserId_ = userId;
    // 切用户/退出：所有已建立的 lane 认证立即作废，业务数据不得继续流入。
    for (auto it = sessions_.begin(); it != sessions_.end(); ++it) {
        if (!it.value()) continue;
        // 登录/切用户后必须重算 verdict：attach 时用的是「当时的身份」，而
        // 「谁登录」恰恰会改变归属结论。只补 FirstBind 不够 —— 访客插着的
        // 模块在正式用户登录后仍是 GuestBlocked，A 用户的设备切给 B 也永远
        // 不提示冲突，都要靠拔插才能纠正。
        // 登出与访客不重判：那只会把会话改成 SessionRequired/GuestBlocked，
        // 既无收益又会重复弹「访客无法绑定」。
        if (deviceBinding_ && !it.value()->deviceUid.isEmpty() && !userId.isEmpty()
            && !guestSession_) {
            applyBindingVerdict(it.value(), it.value()->deviceUid);
            // 登录（空 → 非空）时补落「登录前已 attach 并已信任」的首次绑定。
            if (it.value()->loaded) completeFirstBind(it.value());
        }
        if (!it.value()->laneGate) continue;
        it.value()->laneGate->invalidateAll(
            userId.isEmpty() ? QStringLiteral("logged out")
                             : QStringLiteral("active user changed"));
        // 登录（空 → 非空）时必须把已经 attach 的会话重新绑到当前用户上。
        // 模块往往在用户登录之前就已经 attach（桥板一直在发），那时
        // beginAttach() 拿到的是空 userId，attached() 恒为 false，此后所有业务
        // 数据都被判「no active session」永久拒绝，直到会话被重建。
        // 这里不重建传输：TLS/BLE 的链路认证没有失效，失效的只是用户归属，
        // 所以重新 beginAttach + 对还活着的 lane 补一次 markAuthenticated。
        if (wasEmpty && !userId.isEmpty()) {
            auto s = it.value();
            s->laneGate->beginAttach(activeUserId_, s->instance);
            if (s->lanConnected) s->laneGate->markAuthenticated(LaneGate::Lane::Lan);
            if (s->bleConnected) s->laneGate->markAuthenticated(LaneGate::Lane::Ble);
        }
    }
}

void ConnectionManager::setDeviceBinding(security::DeviceBindingManager *binding) {
    deviceBinding_ = binding;
}

void ConnectionManager::setGuestSession(bool guest) {
    guestSession_ = guest;
}

void ConnectionManager::requestModuleBinding(const QString &deviceUid, int moduleId) {
    // 三种「发不出去」的情况都必须让用户看见：旧实现在这里静默 return，
    // QML 点完按钮就关窗，用户以为请求已发出，其实什么都没发生。
    if (!deviceBinding_) {
        emit announcement(i18n::t(QStringLiteral("无法发送绑定请求：设备绑定未初始化")));
        return;
    }
    if (guestSession_) {
        emit announcement(i18n::t(QStringLiteral("访客模式无法保存设备绑定")));
        return;
    }
    if (activeUserId_.isEmpty()) {
        emit announcement(i18n::t(QStringLiteral("请先登录后再发送绑定请求")));
        return;
    }
    QString error;
    if (!deviceBinding_->requestAccess(deviceUid, moduleId, activeUserId_, QString(), &error)) {
        qWarning().noquote() << "device binding: request access failed:"
                             << deviceUid << error;
        emit announcement(i18n::t(QStringLiteral("无法发送绑定请求：%1")).arg(error));
        return;
    }
    emit announcement(i18n::t(QStringLiteral("已向设备所有者发送绑定请求，等待对方登录后确认")));
    qInfo().noquote() << "device binding: access requested:" << deviceUid
                      << "module" << moduleId;
}

QString ConnectionManager::bindingHint(const QString &instance) const
{
    const auto s = sessions_.value(instance);
    if (!s || s->deviceUid.isEmpty()) return {};
    if (s->binding.verdict != security::DeviceBinding::Verdict::FirstBind) return {};
    if (activeUserId_.isEmpty() || guestSession_) return {};
    return i18n::t(QStringLiteral("确认后，该模块会绑定到当前用户账户；可在「连接设置 → 我的设备」里随时解绑。"));
}

void ConnectionManager::applyBindingVerdict(const QSharedPointer<Session> &s,
                                            const QString &deviceUid) {
    if (!deviceBinding_ || !s) return;
    s->deviceUid = deviceUid;
    // §4.1 五态判定：evaluate 只读全局表，不产生副作用。
    s->binding = deviceBinding_->evaluate(deviceUid, s->id, activeUserId_, guestSession_);
    qInfo().noquote() << "device binding:" << s->instance << deviceUid
                      << security::DeviceBinding::verdictName(s->binding.verdict);
    switch (s->binding.verdict) {
    case security::DeviceBinding::Verdict::NoUid:
        break;
    case security::DeviceBinding::Verdict::GuestBlocked:
        // §6：访客不读不写绑定数据，只提示；本次会话可用。
        emit deviceBindingGuestBlocked(deviceUid, s->id);
        break;
    case security::DeviceBinding::Verdict::FirstBind:
        // §4.2：等信任确认（loadVerified 前调用 completeFirstBind）。
        break;
    case security::DeviceBinding::Verdict::SessionRequired:
        // 设备已归属，但此刻没有人登录 —— 不能提示「已被他人绑定」：
        // 那时既不能发请求也没人审批。登录后由 setActiveUserId 重判。
        break;
    case security::DeviceBinding::Verdict::AlreadyBoundBySelf:
        // §4.3：自己已绑不弹窗，直接继续；顺手刷新 last_seen 并懒落库
        // （换设备/重装后本用户库可能缺记录）。
        if (deviceBinding_->userDatabase()) {
            deviceBinding_->userDatabase()->touchBoundDevice(deviceUid, now());
            deviceBinding_->bindLocal(deviceUid, s->id, activeUserId_, nullptr, s->instance);
        }
        break;
    case security::DeviceBinding::Verdict::BoundByOther:
        // §4.3：发信号给 UI 二选一；连接继续（「仅本次使用」是默认可用性）。
        emit deviceBindingConflict(deviceUid, s->binding.ownerDisplayName,
                                   s->binding.ownerIsAdmin, s->id);
        break;
    }
}

void ConnectionManager::completeFirstBind(const QSharedPointer<Session> &s) {
    if (!deviceBinding_ || !s || s->bindingHandled || s->deviceUid.isEmpty()) return;
    if (s->binding.verdict != security::DeviceBinding::Verdict::FirstBind) return;
    if (activeUserId_.isEmpty() || guestSession_) return;
    // 登录时序：setActiveUserId() 先于 setUserDatabase() 到达，此时用户库还是
    // nullptr。这不是「已处理」，必须原样退出等下一次 —— 否则 bindingHandled
    // 被提前置位，首次绑定会被永久丢弃，设备表永远是空的，后续「登录后自动
    // 恢复已绑定设备」整条链路就静默空转。
    if (!deviceBinding_->userDatabase()) return;
    QString error;
    if (!deviceBinding_->bindFirst(s->deviceUid, s->id, activeUserId_, QString(), false, &error,
                                   s->instance)) {
        // 绑定是附加动作（§4.2）：失败只告警，不阻塞连接；但保持
        // bindingHandled=false，让下一次 attach/登录还能重试。
        qWarning().noquote() << "device binding: first bind failed:"
                             << s->deviceUid << error;
        return;
    }
    s->bindingHandled = true;
    qInfo().noquote() << "device binding: bound" << s->deviceUid << "to" << activeUserId_;
    // 首次绑定是「设备归属变了」这种用户应当知道的事，但不去抢弹窗：信任/权限
    // 弹窗已经把连接流程打断过一次，这里只补一条不阻断的公告。
    const QString moduleName = s->verifiedManifest.value(QStringLiteral("name")).toString();
    emit announcement(moduleName.isEmpty()
                          ? i18n::t(QStringLiteral("模块已绑定到当前用户"))
                          : i18n::t(QStringLiteral("模块「%1」已绑定到当前用户")).arg(moduleName));
}

// 登录时序决定的补写入口：begin() 里就发了 changed()，那一刻数据库还没打开，
// 于是 bindFirst/bindLocal 全部返回 NOT_READY。等 openDatabase() 之后
// databaseChanged 到达时再补一次，否则「模块先插、用户后登录」这条最常见路径
// 永远写不进设备表。
void ConnectionManager::retryDeviceBindingWrites() {
    if (!deviceBinding_ || !deviceBinding_->userDatabase()) return;
    if (activeUserId_.isEmpty() || guestSession_) return;
    for (auto it = sessions_.begin(); it != sessions_.end(); ++it) {
        const auto &s = it.value();
        if (!s || s->deviceUid.isEmpty()) continue;
        switch (s->binding.verdict) {
        case security::DeviceBinding::Verdict::FirstBind:
            if (s->loaded) completeFirstBind(s);
            break;
        case security::DeviceBinding::Verdict::AlreadyBoundBySelf:
            // 首绑者本人换设备/重装，或申请者已被批准但当时没落库。
            deviceBinding_->userDatabase()->touchBoundDevice(s->deviceUid, now());
            deviceBinding_->bindLocal(s->deviceUid, s->id, activeUserId_, nullptr, s->instance);
            break;
        default:
            break;
        }
    }
}

void ConnectionManager::requestHotspot(const QSharedPointer<Session> &s, bool forPackage) {
    if (!s || s->stopping || s->hotspotLease || s->hotspotPending) return;
    s->hotspotPending = true;
    s->packageNeedsHotspot = forPackage;
    state(s, forPackage ? "downloading_package" : "connecting",
          forPackage ? "正在按需启用热点以下载签名插件" : "正在按需启用模块热点");
    emit hotspotLeaseRequested(s->instance);
}
void ConnectionManager::hotspotLeaseReady(const QString &instance, bool ready) {
    auto s = sessions_.value(instance);
    if (!s || !s->hotspotPending || s->stopping) {
        if (ready) emit hotspotLeaseReleased(instance);
        return;
    }
    const bool forPackage = s->packageNeedsHotspot;
    s->hotspotPending = false;
    s->packageNeedsHotspot = false;
    if (!ready) {
        if (forPackage) {
            state(s, "error", "无法启用Pi模块热点，未下载插件包；请检查Wi-Fi热点/profile");
            return;
        }
        state(s, "error", s->candidateTransport == 2
              ? "LAN only 模式需要Pi热点；终端不会在热点失败时改走BLE"
              : "热点HTTP包下载失败；BLE传感器数据会话保持蓝牙，不切换数据链路");
        return;
    }
    s->hotspotLease = true;
    if (forPackage) install(s);
    else connectData(s);
}
void ConnectionManager::releaseHotspot(const QSharedPointer<Session> &s) {
    if (!s || !s->hotspotLease) return;
    s->hotspotLease = false;
    emit hotspotLeaseReleased(s->instance);
}
bool ConnectionManager::send(const QSharedPointer<Session> &s, const QString &type, const QJsonObject &body, quint8 t) {
    QJsonObject e = body; e["event"] = type; e["module_id"] = s->id; e["module_instance"] = s->instance;
    e["seq"] = double(++s->tx); e["version"] = 1;
    const auto p = QJsonDocument(e).toJson(QJsonDocument::Compact);
    if (!t) t = s->activeTransport ? s->activeTransport : (s->lanConnected ? 2 : s->bleConnected ? 1 : s->lan ? 2 : 1);
    if (t == 2) return s->lan && s->lan->sendData(p);
    return t == 1 && s->ble && s->ble->sendData(p);
}
void ConnectionManager::receive(const QString &instance, quint8 t, const QByteArray &p) {
    auto s = sessions_.value(instance); if (!s || s->stopping) return;
    const auto e = QJsonDocument::fromJson(p).object();
    if (e.value("module_id").toDouble(-1) != s->id || e.value("module_instance").toString() != instance || e.value("version").toInt() != 1) return;
    const auto seq = e.value("seq").toDouble(-1);
    if (seq < 1 || seq > 4294967295.0 || seq != quint32(seq)) return;
    const auto type = e.value("event").toString();
    if (type == "session_ready") {
        if (s->stopping || (t == 1 && !s->bleConnected) || (t == 2 && !s->lanConnected)) return;
        if (e.value("token").toString() != s->profile.value("token").toString()) { lost(instance, "模块身份验证失败"); return; }
        const auto selected = e.value("selected_transport").toString();
        if (!selected.isEmpty() && selected != (t == 1 ? "ble" : "hotspot_lan")) {
            lost(instance, "模块连接方式确认不匹配"); return;
        }
        if (s->candidateTransport && s->candidateTransport != t) return;
        if (s->ready && s->activeTransport != t) return;
        if (s->ready) return; // A replay must not reset the receive sequence or reload a plugin.
        s->rx = quint32(seq); s->ready = true; s->lastSeen = now(); s->lostAt = s->retryAt = 0;
        s->activeTransport = t;
        qInfo().noquote() << "Session handshake selected:" << instance << (t == 1 ? "ble" : "hotspot_lan");
        if (!s->loaded && s->packagePath.isEmpty()) install(s);
        else if (s->loaded) { modules_.connected(instance, t); state(s, s->contact ? "ready" : "contact_detached", "模块连接已恢复"); emit dataRestored(instance); }
        else state(s, "awaiting_trust", "等待确认模块权限");
        return;
    }
    if (!s->ready || (s->activeTransport && t != s->activeTransport)) return;
    const quint32 incoming = quint32(seq);
    const quint32 distance = incoming - s->rx;
    if (distance == 0 || distance >= 0x80000000u) return;
    QByteArray decodedPayload;
    if (type == "package_chunk") {
        if (s->receiver && s->receiver->receive(e)) { s->rx = incoming; s->lastSeen = now(); }
        return;
    } else if (type == "data") {
        if (!e.value("payload").isString()) return;
        const auto decoded = QByteArray::fromBase64Encoding(e.value("payload").toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
        if (!decoded || decoded.decoded.size() > 65536) return;
        decodedPayload = decoded.decoded;
    } else if (type == "module_disconnect_request") {
        if (!e.value("stop_required").isBool() || !e.value("auto_reconnect").isBool()) return;
    } else if (type == "disconnect_ack") {
        if (!e.value("accepted").isBool()) return;
    } else if (type != "pong" && type != "session_close") return;
    s->rx = incoming; s->lastSeen = now();
    if (type == "disconnect_ack") {
        if (!s->closePending || s->awaitingPeerClose) return;
        if (e.value("accepted").toBool()) stop(s, "模块已确认断开");
        else { s->closePending = false; s->closeRetries = 0; state(s, s->contact ? "ready" : "contact_detached", "模块拒绝断开"); }
    } else if (type == "session_close") {
        if (s->closePending && s->awaitingPeerClose) stop(s, "模块已完成断开");
    } else if (type == "module_disconnect_request") {
        const QStringList reasons{"user_button", "low_battery", "fault", "enter_sleep", "reboot", "maintenance"};
        if (!reasons.contains(e.value("reason").toString())) {
            send(s, "disconnect_ack", {{"accepted",false},{"reason","invalid_reason"}}); return;
        }
        const bool policyAllows = s->profile.value("allow_disconnect").toBool(true);
        // A module on a live physical pogo contact is still hard-connected to
        // the host; a radio-side close must not silently discard that wired
        // attachment. Wireless-only sessions (contact=false) may request close.
        const bool accepted = policyAllows && !s->contact;
        if (s->loaded) modules_.disconnectRequest(instance, e);
        // Periodic attach announcements must not undo an explicit disconnect
        // while contact is still present. If DET was already removed, however,
        // the next attach is a new insertion: there will be no further detach
        // to clear a newly inserted suppression entry.
        if (accepted && !e.value("auto_reconnect").toBool() && s->contact)
            suppressedInstances_.insert(instance);
        const QString rejectReason = !policyAllows ? "host_policy" : s->contact ? "physical_contact_active" : "accepted";
        send(s, "disconnect_ack", {{"accepted", accepted}, {"reason", rejectReason}});
        if (accepted) { s->closePending = true; s->awaitingPeerClose = true; s->closeDeadline = now() + 3000; }
    } else if (type == "data" && s->loaded) {
        // §0.8.4：单条业务 payload ≤512 字节，超出直接拒绝（INVALID_MESSAGE）。
        // 不截断、不重试、不降级 —— 交给上层按 INVALID_MESSAGE 处理。
        if (!LaneGate::payloadAcceptable(decodedPayload.size())) {
            state(s, "error", "INVALID_MESSAGE");
            return;
        }
        // §0.8.5：业务数据必须挂在已认证的 lane 与已绑定用户的会话上。
        // 未通过指纹固定 / 挑战-响应的连接一条数据都不放行。
        if (s->laneGate) {
            const auto lane = (t == 2) ? LaneGate::Lane::Lan : LaneGate::Lane::Ble;
            const auto verdict = s->laneGate->requestSwitch(lane);
            if (verdict != LaneGate::Verdict::Accepted) {
                qWarning().noquote() << "business data rejected by lane gate:" << instance
                                     << s->laneGate->lastReason();
                // 未登录（会话还没有绑定用户）时业务数据被拒是正常流程的一部分：
                // 模块会话本身是健康的，不能因此把 session 打成 error——状态机的
                // error 只能经 connecting 复出，用户登录后也回不到 ready，卡片会
                // 一直显示「连接失败」。这里只记警告，等 setActiveUserId() 把会话
                // 重新绑到用户上，下一条数据就会放行。
                // 真正需要报错的是安全层拒绝（指纹不匹配、挑战失败）。
                if (verdict != LaneGate::Verdict::RejectedNoSession &&
                    verdict != LaneGate::Verdict::RejectedUnbound)
                    state(s, "error", "TRANSPORT_SECURITY_REQUIRED");
                return;
            }
        }
        if (!s->firstDataLogged) {
            qInfo().noquote() << "Module data received: module_id=" << s->id
                              << "instance=" << instance
                              << "transport=" << (t == 1 ? "BLE" : "LAN")
                              << "payload_bytes=" << decodedPayload.size();
            s->firstDataLogged = true;
        }
        modules_.data(instance, t, decodedPayload);
    }
}
void ConnectionManager::install(const QSharedPointer<Session> &s) {
    if (s->installer) return;
    // 预装包（product.json 的 profile.preinstalled=true）：随宿主发布的包已经在
    // <moduleRoot>/<id>/，不需要向固件要 package_get。标准插件路径在
    // downloading_package 阶段会卡住（旧固件没有内嵌包），所以在这里短路。
    if (s->profile.value(QStringLiteral("preinstalled")).toBool()) {
        // 目录名不一定等于 module_id（xiaotian 是 xiaotian-81），按 manifest
        // 里的 module_id 扫描，和直连分支用同一套查找。
        const QString dir = findPreinstalledPackage(s->id);
        if (!dir.isEmpty()) {
            s->progress = 100;
            finishInstall(s, dir);
            return;
        }
        state(s, "error", QStringLiteral("预装插件包缺失（module_id=%1）").arg(s->id));
        return;
    }
    const auto policy = TransportPolicy::fromProfile(s->profile);
    if (!policy.valid()) { state(s, "error", "未知传输方式或包传输配置"); return; }
    if (!policy.packageUsesDataLane() && s->profile.value("package_url").toString().isEmpty()) {
        state(s, "error", "HTTP插件包模式缺少package_url"); return;
    }
    if (policy.packageNeedsHotspot() && !s->hotspotLease) {
        requestHotspot(s, true);
        return;
    }
    const bool fetchPackageOverData = policy.packageUsesDataLane();
    if (fetchPackageOverData && s->incoming.isEmpty()) {
        if (s->receiver) return;
        s->progress = 5; state(s, "downloading_package", "正在通过数据链路接收插件包");
        auto *receiver = s->receiver = new PackageReceiver(this);
        const auto id = s->instance;
        connect(receiver, &PackageReceiver::request, this, [this, id](const QJsonObject &body) { auto s = sessions_.value(id); if (s && !s->stopping) send(s, "package_get", body); });
        connect(receiver, &PackageReceiver::progress, this, [this, id](int percent) { auto s = sessions_.value(id); if (s) { s->progress = percent; emit cardsChanged(); } });
        connect(receiver, &PackageReceiver::verifying, this, [this, id] { auto s = sessions_.value(id); if (s) state(s, "verifying_package", "正在验证发布者签名"); });
        connect(receiver, &PackageReceiver::failed, this, [this, id, receiver](const QString &message) {
            auto s = sessions_.value(id); if (s) { s->receiver = nullptr; state(s, "error", message); } receiver->deleteLater();
        });
        connect(receiver, &PackageReceiver::finished, this, [this, id](const QString &folder) { auto s = sessions_.value(id); if (s && !s->stopping) { s->incoming = folder; install(s); } });
        receiver->start(config_.value("python").toString("python3"), config_.value("package_tool").toString(PI_PACKAGE_TOOL), config_.value("public_key").toString(), s->id);
        return;
    }
    s->progress = 10; state(s, "downloading_package", "正在下载并验证模块功能");
    const bool useHelper = !QFileInfo(moduleRoot()).isWritable()
        && qEnvironmentVariableIntValue("ORANGE_PI_MODULE_INSTALL_LOCAL") != 1;
    const QString targetRoot = useHelper ? moduleStagingRoot() : moduleRoot();
    s->installer = new QProcess(this);
    auto *process = s->installer; const auto id = s->instance;
    connect(process, &QProcess::errorOccurred, this, [this, id, process](auto error) {
        auto s = sessions_.value(id);
        if (error == QProcess::FailedToStart) {
            if (s && s->installer == process) s->installer = nullptr;
            process->deleteLater();
        }
        if (s && !s->stopping) {
            state(s, "error", "插件包验证进程失败: " + process->errorString());
            if (TransportPolicy::fromProfile(s->profile).packageNeedsHotspot()) releaseHotspot(s);
        }
    });
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, [this, id, process, useHelper](int code, auto exit) {
        process->deleteLater();
        auto s = sessions_.value(id); if (!s) return;
        s->installer = nullptr;
        if (s->receiver) { s->receiver->cancel(); s->receiver->deleteLater(); s->receiver = nullptr; }
        if (s->stopping) return;
        if (code || exit != QProcess::NormalExit) {
            state(s, "error", "插件包验证失败: " + QString::fromUtf8(process->readAllStandardError()).right(1024));
            const auto policy = TransportPolicy::fromProfile(s->profile);
            if (policy.mode == TransportPolicy::Mode::BleOnly && policy.packageNeedsHotspot()) releaseHotspot(s);
            return;
        }
        const QString verifiedPath = QString::fromUtf8(process->readAllStandardOutput()).trimmed();
        if (!useHelper) {
            finishInstall(s, verifiedPath);
            return;
        }
        const QString helper = config_.value("module_install_helper").toString(PI_MODULE_INSTALL_HELPER);
        if (!QFileInfo(helper).isExecutable()) {
            state(s, "error", "模块安装 helper 缺失或不可执行: " + helper);
            if (TransportPolicy::fromProfile(s->profile).packageNeedsHotspot()) releaseHotspot(s);
            return;
        }
        // 测试/预装：模块包已由部署脚本放到只读模块目录，跳过安装 helper。
        if (s->profile.value("preinstalled").toBool()) {
            finishInstall(s, QStringLiteral("/usr/lib/orange-pi-terminal/modules/%1").arg(s->id));
            return;
        }
        // 磁盘上已是同一 package_id + version 的包：不再走 helper（避免每次
        // 重启都弹 root 认证，也防止 demo/旧包覆盖回去）。
        {
            const QString installedDir = QStringLiteral("/usr/lib/orange-pi-terminal/modules/%1").arg(s->id);
            QFile installedFile(installedDir + QStringLiteral("/manifest.json"));
            QFile servedFile(verifiedPath + QStringLiteral("/manifest.json"));
            if (installedFile.open(QIODevice::ReadOnly) && servedFile.open(QIODevice::ReadOnly)) {
                const QJsonObject installed = QJsonDocument::fromJson(installedFile.readAll()).object();
                const QJsonObject served = QJsonDocument::fromJson(servedFile.readAll()).object();
                if (!installed.isEmpty() && !served.isEmpty()
                    && installed.value(QStringLiteral("package_id")) == served.value(QStringLiteral("package_id"))
                    && installed.value(QStringLiteral("version")) == served.value(QStringLiteral("version"))) {
                    qInfo().noquote() << "module package already installed:" << installedDir;
                    finishInstall(s, installedDir);
                    return;
                }
            }
        }
        s->progress = 85; state(s, "installing_package", "正在安装到只读模块目录");
        auto *installer = new QProcess(this);
        s->installer = installer;
        connect(installer, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
                [this, id, installer](int helperCode, auto helperExit) {
            installer->deleteLater();
            auto session = sessions_.value(id);
            if (!session) return;
            if (session->installer == installer) session->installer = nullptr;
            if (session->stopping) return;
            if (helperCode || helperExit != QProcess::NormalExit) {
                state(session, "error", "模块安装失败: "
                      + QString::fromUtf8(installer->readAllStandardError()).right(1024));
                return;
            }
            finishInstall(session, QString::fromUtf8(installer->readAllStandardOutput()).trimmed());
        });
        connect(installer, &QProcess::errorOccurred, this, [this, id, installer](auto error) {
            if (error != QProcess::FailedToStart) return;
            auto session = sessions_.value(id);
            if (session && session->installer == installer) session->installer = nullptr;
            installer->deleteLater();
            if (session && !session->stopping)
                state(session, "error", "无法启动模块安装 helper: " + installer->errorString());
        });
        QTimer::singleShot(kInstallerTimeoutMs, installer, [installer] {
            if (installer->state() != QProcess::NotRunning) installer->kill();
        });
        installer->start("pkexec", {helper,
            "--source", verifiedPath,
            "--descriptor", verifiedPath + ".package.json",
            "--root", moduleRoot(),
            "--key", config_.value("public_key").toString(),
            "--module", QString::number(s->id),
            "--arch", QSysInfo::currentCpuArchitecture()});
    });
    process->start(config_.value("python").toString("python3"), {config_.value("package_tool").toString(PI_PACKAGE_TOOL),
        s->incoming.isEmpty() ? "install" : "install-local", s->incoming.isEmpty() ? s->profile.value("package_url").toString() : s->incoming, config_.value("public_key").toString(),
        targetRoot,
        QString::number(s->id), QSysInfo::currentCpuArchitecture()});
    // A just-enabled hotspot can take several seconds to associate the module
    // STA. package_tool performs bounded transient HTTP retries; leave time for
    // that recovery without allowing an unbounded child process.
    QTimer::singleShot(kPackageToolTimeoutMs, process, [process] { if (process->state() != QProcess::NotRunning) process->kill(); });
}
void ConnectionManager::finishInstall(const QSharedPointer<Session> &s, const QString &path) {
    s->packagePath = path;
    QFile manifest(s->packagePath + "/manifest.json");
    if (!manifest.open(QIODevice::ReadOnly)) {
        state(s, "error", "无法读取已验证清单");
        if (TransportPolicy::fromProfile(s->profile).packageNeedsHotspot()) releaseHotspot(s);
        return;
    }
    s->verifiedManifest = QJsonDocument::fromJson(manifest.readAll()).object();
    QFile key(config_.value("public_key").toString()); key.open(QIODevice::ReadOnly);
    s->trustKey = QString::fromLatin1(QCryptographicHash::hash(key.readAll() + QJsonDocument(s->verifiedManifest).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex());
    const auto policy = TransportPolicy::fromProfile(s->profile);
    if (policy.mode == TransportPolicy::Mode::BleOnly && policy.packageNeedsHotspot()) releaseHotspot(s);
    QSettings settings;
    // 调试/演示：ORANGE_PI_AUTO_TRUST=1 跳过首次信任弹窗（原见早期开发
    // 日志 09，该日志已移除）。生产不设置即可，默认行为不变。
    // §P3-2：开关统一 IntValue()==1 口径（写 "0"/"false" 一律视为关闭）。
    const bool autoTrust =
        qEnvironmentVariableIntValue("ORANGE_PI_AUTO_TRUST") == 1;
    if (autoTrust || settings.value("trusted/" + s->trustKey, false).toBool())
        loadVerified(s);
    else {
        state(s, "awaiting_trust", "签名验证通过，请确认模块权限");
        QStringList permissions;
        for (const auto &v : s->verifiedManifest.value("permissions").toArray()) permissions.append(v.toString());
        if (s->verifiedManifest.value(QStringLiteral("network_api")).toString()
            == QLatin1String("broker")) permissions.append(QStringLiteral("network.broker"));
        if (s->verifiedManifest.value(QStringLiteral("file_api")).toString()
            == QLatin1String("home-read")) permissions.append(QStringLiteral("files.home_read"));
        // manifest 的 permissions 只是请求；把请求记录给安全服务，
        // 由授权页展示"请求了什么 / 实际授予了什么"，不自动授予。
        if (requestedCapabilitiesSink) requestedCapabilitiesSink(s->id, permissions);
        emit trustRequired(s->instance, s->verifiedManifest.value("name").toString(), permissions);
    }
}

void ConnectionManager::trust(const QString &id, bool always) {
    auto s = sessions_.value(id);
    if (!s || s->stopping || s->loaded || s->packagePath.isEmpty() || s->trustKey.isEmpty()) return;
    if (always) { QSettings settings; settings.setValue("trusted/" + s->trustKey, true); settings.sync(); }
    loadVerified(s);
}
void ConnectionManager::loadVerified(const QSharedPointer<Session> &s) {
    // §4.2：信任确认后（trust()/已信任/autoTrust 都会走到这里）落首次绑定。
    completeFirstBind(s);
    s->progress = 90; state(s, "loading_plugin", "正在准备功能界面");
    pages_.registerPage(s->instance, {});
    auto transport = s->profile; transport["module_instance"] = s->instance;
    bool pending = false;
    if (!modules_.load(s->instance, s->id, s->packagePath, transport, &pending)) {
        pages_.remove(s->instance);
        return;
    }
    // worker 模式是异步加载：registerPage/loaded/state 都交给 loaded 回调，
    // 这里直接返回，避免把"已发起"当成"已加载"。
    if (pending) return;
    pages_.registerPage(s->instance, modules_.page(s->instance));
    s->loaded = true; s->progress = 100;
    // 设备直连模块没有 PBR 业务数据通道：ready 由「插件是否加载成功」决定，
    // 不能用 s->ready（那个标志本该由 transport 置位）。
    if (s->direct) {
        state(s, "ready", "模块已就绪（设备直连）");
    } else if (s->ready) {
        modules_.connected(s->instance, s->activeTransport ? s->activeTransport : (s->lanConnected ? 2 : 1));
        state(s, "ready", "模块已连接");
    } else {
        state(s, "data_lost", "数据连接中断，功能已缓存");
    }
}

void ConnectionManager::finishModuleLoad(const QString &instance, bool ok,
                                         const QString &errorCode, bool refresh) {
    auto s = sessions_.value(instance);
    if (!s || s->stopping) {
        // 会话已在加载期间结束：把 worker 实例收掉，避免泄漏。
        // 必须延迟到下一轮事件循环——本函数可能正跑在 worker 的
        // started 回调栈上，直接 unload 会在其信号发射期间析构发送者。
        if (ok) QTimer::singleShot(0, this, [this, instance] { modules_.unload(instance); });
        return;
    }
    if (!ok) {
        QTimer::singleShot(0, this, [this, instance] { modules_.unload(instance); });
        pages_.remove(instance);
        const QString prefix = refresh ? i18n::t(QStringLiteral("热更新失败："))
                                       : i18n::t(QStringLiteral("模块加载失败："));
        state(s, "error", prefix + (errorCode.isEmpty() ? i18n::t(QStringLiteral("未知原因")) : errorCode));
        return;
    }
    pages_.registerPage(instance, modules_.page(instance));
    s->loaded = true; s->progress = 100;
    if (refresh) {
        const QString version = modules_.packageVersion(instance);
        qInfo().noquote() << "module refreshed:" << instance << version;
        emit moduleRefreshed(instance, version);
    }
    if (s->direct) {
        // 设备直连：没有 transport 可连，插件加载完就算就绪。
        state(s, s->contact ? "ready" : "contact_detached", "模块已就绪（设备直连）");
    } else if (s->ready) {
        modules_.connected(instance, s->activeTransport ? s->activeTransport
                                                        : (s->lanConnected ? 2 : 1));
        state(s, s->contact ? "ready" : "contact_detached", "模块已连接");
    } else {
        state(s, "data_lost", "数据连接中断，功能已缓存");
    }
}
bool ConnectionManager::refreshModule(const QString &instance) {
    auto s = sessions_.value(instance);
    if (!s || s->stopping || !s->loaded || s->packagePath.isEmpty()) return false;

    const QString previousVersion = modules_.packageVersion(instance);
    // 先卸页面与插件：顺序不能反，否则新页面会指向已释放的 model。
    pages_.registerPage(instance, {});
    modules_.unload(instance);
    pages_.remove(instance);

    const QJsonObject transport = s->profile;
    bool pending = false;
    if (!modules_.load(instance, s->id, s->packagePath, transport, &pending, true)) {
        state(s, "error", "热更新失败：模块无法重新加载");
        return false;
    }
    if (pending) {
        // §E-1：worker 热更新也是异步的，页面与 moduleRefreshed 由 loaded 回调补。
        qInfo().noquote() << "module refresh started:" << instance << previousVersion << "-> ...";
        return true;
    }
    pages_.registerPage(instance, modules_.page(instance));
    const QString newVersion = modules_.packageVersion(instance);
    if (s->ready)
        modules_.connected(instance, s->activeTransport ? s->activeTransport
                                                        : (s->lanConnected ? 2 : 1));
    qInfo().noquote() << "module refreshed:" << instance
                      << previousVersion << "->" << newVersion
                      << "page schema" << modules_.pageSchemaVersion(instance);
    emit moduleRefreshed(instance, newVersion);
    return true;
}

void ConnectionManager::retry(const QString &id) {
    auto s = sessions_.value(id); if (!s || s->stopping || s->installer || s->state != "error") return;
    s->packagePath.clear(); s->trustKey.clear(); s->incoming.clear();
    if (s->receiver) { s->receiver->cancel(); s->receiver->deleteLater(); s->receiver = nullptr; }
    if (s->ready) install(s);
    else {
        const auto policy = TransportPolicy::fromProfile(s->profile);
        s->candidateTransport = policy.valid() ? policy.initialTransport() : 0;
        s->lostAt = 0; s->retryAt = 0;
        state(s, "connecting", "正在重试连接"); connectData(s);
    }
}
bool ConnectionManager::reconnectBoundDevice(const QString &deviceUid) {
    if (deviceUid.isEmpty()) return false;
    for (auto s : sessions_) {
        if (s->stopping || s->installer || s->deviceUid != deviceUid) continue;
        if (s->state == QStringLiteral("error")) {
            retry(s->instance);
            return true;
        }
        if (s->state == QStringLiteral("data_lost")) {
            // 与 tick 里的自动重连走同一条 connectData 路径（data_lost → ready 是
            // 状态机合法边），区别只是立刻执行，并把 30 s 超时窗口一起重置——
            // 否则用户/扫描触发的这次重连可能被上一次窗口的 deadline 直接掐掉。
            s->lostAt = now();
            s->retryAt = now() + 3000;
            connectData(s);
            qInfo().noquote() << "device binding: reconnect on discovery" << deviceUid
                              << s->instance;
            return true;
        }
        // ready / connecting / downloading 等：已在连或已连上，不需要额外动作。
        return false;
    }
    return false;
}

void ConnectionManager::lost(const QString &id, const QString &reason) {
    auto s = sessions_.value(id); if (!s || s->stopping) return;
    cancelDataPackageTransfer(s);
    if (s->ready) emit dataLost(id);
    s->ready = false; s->activeTransport = 0; s->lanConnected = false;
    if (!s->lostAt) s->lostAt = now();
    s->retryAt = now() + 3000;
    state(s, "data_lost", reason);
}
void ConnectionManager::cancelDataPackageTransfer(const QSharedPointer<Session> &s) {
    if (!s || !s->receiver) return;
    auto *receiver = s->receiver;
    s->receiver = nullptr;
    receiver->cancel();
    receiver->deleteLater();
    s->incoming.clear();
    s->progress = 0;
}
void ConnectionManager::transportLost(const QSharedPointer<Session> &s, quint8 transport, const QString &reason) {
    if (s->stopping) return;
    if (transport == 1) s->bleConnected = false; else s->lanConnected = false;
    if (!s->ready && s->candidateTransport && s->candidateTransport != transport) return;
    if (s->activeTransport != transport && s->ready) return;
    if (s->activeTransport == transport) {
        const bool wasReady = s->ready;
        s->ready = false; s->activeTransport = 0;
        if (wasReady) emit dataLost(s->instance);
        cancelDataPackageTransfer(s);
    }
    lost(s->instance, reason);
}
void ConnectionManager::disconnectModule(const QString &id) {
    auto s = sessions_.value(id); if (!s || s->stopping || s->closePending) return;
    if (!s->ready) { stop(s, "数据链路不可用，关闭本地会话"); return; }
    s->closePending = true; s->closeRetries = 0; sendCloseRequest(s);
}
void ConnectionManager::sendCloseRequest(const QSharedPointer<Session> &s) {
    s->closeDeadline = now() + 1000;
    if (!send(s, "stop") || !send(s, "session_close")) s->closeDeadline = now();
}
void ConnectionManager::stop(const QSharedPointer<Session> &s, const QString &reason) {
    if (s->stopping) return;
    s->stopping = true; s->ready = false;
    // 会话关闭时释放它占用的物理槽，避免槽位绑定泄漏到下一次插入。
    for (int slot = 0; slot < 2; ++slot) {
        const SlotRouter::Binding binding = slotRouter_.binding(slot);
        if (binding.valid() && binding.instance == s->instance)
            slotRouter_.release(binding.bridgeId, slot, binding.generation, now());
    }
    s->closePending = false;
    s->awaitingPeerClose = false;
    if (s->receiver) s->receiver->cancel();
    if (s->installer) s->installer->kill();
    if (s->lan) s->lan->close();
    if (s->ble) s->ble->close();
    state(s, "disconnecting", reason); emit pageMustClose(s->instance);
}
void ConnectionManager::releasePage(const QString &id) {
    auto s = sessions_.value(id); if (!s || !s->stopping || s->releasing) return;
    s->releasing = true; state(s, "unloading", "正在卸载模块");
}
void ConnectionManager::finishRelease(const QSharedPointer<Session> &s) {
    s->machine->deleteLater();
    if (s->receiver) s->receiver->deleteLater();
    if (s->lan) s->lan->deleteLater();
    if (s->ble) s->ble->deleteLater();
    releaseHotspot(s);
    sessions_.remove(s->instance); status_ = "模块已断开"; emit cardsChanged();
    emit sessionDisconnected(s->instance);
}
void ConnectionManager::action(const QString &id, const QString &name) {
    auto s = sessions_.value(id); if (s && s->ready && !s->stopping) modules_.action(id, name);
}

QVariantMap ConnectionManager::workerInfo() const
{
    return modules_.workerInfo();
}

QString ConnectionManager::moduleRoot() const
{
    // 生产默认 root 可读的模块目录；worker ProtectHome=yes，因此配置
    // cache 不能指向用户 home。root 不可写时由 module_install_helper.py
    // 以 pkexec 复制，普通用户缓存只作为 staging。
    QString root = config_.value("cache").toString();
    if (root.isEmpty())
        root = qEnvironmentVariable("ORANGE_PI_MODULE_ROOT",
                                    QStringLiteral("/usr/lib/orange-pi-terminal/modules"));
    // ProtectHome=yes 下 worker 看不到用户 home；配置误指向 home 时
    // 静默回落到系统目录，避免“签名通过但永远 LIBRARY_UNAVAILABLE”。
    const QString home = QFileInfo(QDir::homePath()).canonicalFilePath();
    if (!home.isEmpty() && root.startsWith(home + QLatin1Char('/'))
        && qEnvironmentVariableIntValue("ORANGE_PI_MODULE_INSTALL_LOCAL") != 1) {
        qWarning().noquote() << "module cache points into HOME; using system module root";
        root = QStringLiteral("/usr/lib/orange-pi-terminal/modules");
    }
    return root;
}

QString ConnectionManager::findPreinstalledPackage(int moduleId) const
{
    if (moduleId <= 0) return {};
    // 只认「模块根目录 + 一层子目录」里的 manifest.json；不递归、不跟随软链，
    // 避免一个错误的目录结构把任意路径变成模块目录。
    const QDir root(moduleRoot());
    if (!root.exists()) return {};
    const auto entries = root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString &name : entries) {
        const QString dir = root.filePath(name);
        QFile manifest(dir + QStringLiteral("/manifest.json"));
        if (!manifest.open(QIODevice::ReadOnly)) continue;
        const QJsonObject m = QJsonDocument::fromJson(manifest.readAll()).object();
        manifest.close();
        if (int(m.value(QStringLiteral("module_id")).toDouble(-1)) != moduleId) continue;
        if (!QFile::exists(dir + QLatin1Char('/') + m.value(QStringLiteral("library")).toString()))
            continue;
        qInfo().noquote() << "preinstalled module package:" << moduleId << "->" << dir;
        return dir;
    }
    return {};
}

QPair<QString, QString> ConnectionManager::manifestLabelForModuleId(int moduleId) const
{
    if (moduleId <= 0) return {};
    const auto cached = manifestLabelCache_.constFind(moduleId);
    if (cached != manifestLabelCache_.constEnd()) return cached.value();
    QPair<QString, QString> out;
    const QDir root(moduleRoot());
    if (root.exists()) {
        const auto entries = root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        for (const QString &name : entries) {
            QFile manifest(root.filePath(name) + QStringLiteral("/manifest.json"));
            if (!manifest.open(QIODevice::ReadOnly)) continue;
            const QJsonObject m = QJsonDocument::fromJson(manifest.readAll()).object();
            manifest.close();
            if (int(m.value(QStringLiteral("module_id")).toDouble(-1)) != moduleId) continue;
            out.first = m.value(QStringLiteral("name")).toString();
            out.second = m.value(QStringLiteral("icon")).toString();
            break;
        }
    }
    // 只缓存命中结果：包可能是后装的，空结果缓存住就永远补不上。
    if (!out.first.isEmpty()) manifestLabelCache_.insert(moduleId, out);
    return out;
}

QString ConnectionManager::moduleStagingRoot() const
{
    const QString root = QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
        + QStringLiteral("/module-staging");
    QDir().mkpath(root);
    return root;
}
