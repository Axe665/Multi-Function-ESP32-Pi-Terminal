#include "ConnectionManager.h"
#include "i18n/Translations.h"

#include "core/NetworkGate.h"
#include "core/RfidKey.h"
#include "security/UserDatabase.h"
#include "LaneGate.h"
#include "transport/BleSessionKeyStore.h"
#include <QCoreApplication>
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
#include <QScopeGuard>
#include <QBluetoothUuid>

static qint64 now() { return QDateTime::currentMSecsSinceEpoch(); }

namespace {
// 安装树统一为 /opt/orange-pi-terminal：bin/ 与 libexec/orange-pi-terminal/
// 的相对位置固定。编译期烘焙的绝对路径在构建前缀不一致时会失效，这里优先
// 用相对可执行文件的 libexec，再回退到编译期路径。
QString resolveLibexecTool(const QString &configured, const char *name)
{
    if (QFileInfo(configured).isExecutable()) return configured;
    const QString relative = QCoreApplication::applicationDirPath()
        + QStringLiteral("/../libexec/orange-pi-terminal/") + QLatin1String(name);
    if (QFileInfo(relative).isExecutable()) return relative;
    return configured;
}

// §E-12：超时集中在这里，改平台/链路不必全局搜数字。
// 安装 helper（pkexec 复制 + 校验）是本地文件操作，30 s 远大于实测（<2 s），
// 超时只用于兜底"pkexec 卡在授权对话框"，避免会话永久停在 installing_package。
constexpr int kInstallerTimeoutMs = 30000;
// package_tool 下载 + 验签：1 MiB 包经热点/BLE 数据链路，官方实测 <20 s；
// 取 90 s 是给热点关联留余量（模块刚开热点时 STA 关联可能数秒）。
constexpr int kPackageToolTimeoutMs = 90000;
// 位置事件的可路由形态（pbr-secure-v1 §4.3）。
// detach 只需要 bridge_id + slot_id + binding_generation 就能判断迟到/串槽；
// attach 另要求 device_id 才能建立绑定，旧桥板不带它时继续走不开槽位路由的旧路径。
// 早期实现把 device_id 也算进 valid()，真实桥板的 detach 不带这个字段，
// 导致 release() 一次都没被调用，换槽后旧槽绑定永久残留。
struct SlotPosition
{
    QString bridgeId;
    QString deviceId;
    QString generation;
    int slotId = -1;
    bool valid() const
    {
        return slotId >= 0 && !bridgeId.isEmpty() && !generation.isEmpty();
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
        const QString name = event.value("event").toString();
        if (name == QLatin1String("rfid_status")) {
            handleRfidStatusEvent(event);
            return;
        }
        if (name == QLatin1String("rfid_card")) {
            if (!positionOpsAllowed()) {
                // §10.3：桥板失联时位置未知，禁止新的刷卡。
                qWarning().noquote() << "rfid_card dropped: bridge unavailable";
                return;
            }
            // 桥板已用自己的 RAM 密钥把 UID 算成 32 字节索引；宿主只转发
            // 64 位小写 hex 索引，原始 UID 从未离开桥板。
            emit cardPresented(event.value(QStringLiteral("uid_index")).toString());
            return;
        }
        attach(event);
    });
    connect(&pogo_, &TransportBase::disconnected, this, [this](const auto &reason) {
        bridgeMonitor_.setConnected(false);
        rfidKeyTimer_.stop();
        // 状态是当前会话的遥测；桥板断开后不保留可能过期的 online/keyReady。
        if (!rfidStatus_.isEmpty()) {
            rfidStatus_.clear();
            emit rfidStatusChanged();
        }
        status_ = "控制桥断开：" + reason;
        emit cardsChanged();
    });
    // PBR 认证完成后才下发桥板 UID 索引密钥；每 20 s 重发一次，既刷新桥板
    // 的密钥空闲超时，也让运行中轮换的 uid_index.key 在下一个周期生效。
    connect(&pogo_, &PogoControlTransport::sessionAuthenticated, this, [this] {
        if (!rfidStatus_.isEmpty()) {
            rfidStatus_.clear();
            emit rfidStatusChanged();
        }
        deliverRfidKey();
        rfidKeyTimer_.start();
    });
    rfidKeyTimer_.setInterval(20 * 1000);
    connect(&rfidKeyTimer_, &QTimer::timeout, this, &ConnectionManager::deliverRfidKey);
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
    tick_.setInterval(1000);
    connect(&tick_, &QTimer::timeout, this, [this] {
        for (auto s : sessions_) {
            if (s->stopping) continue;
            // 手动断开后停止业务会话并抑制自动重连/重试，直到 connectModule() 或物理重插。
            if (s->manualDisconnected) continue;
            // BLE 会话密钥配对超时兜底（模块不回应 ble_pair_ack）。
            pairingTick(s);
            if (s->stopping || s->manualDisconnected) continue;
            if (s->ready) {
                if (s->closePending && now() >= s->closeDeadline) {
                    if (s->awaitingPeerClose) {
                        if (s->manualDisconnectOnPeerClose)
                            manualDisconnect(s, QStringLiteral("模块请求断开"));
                        else
                            stop(s, "等待模块关闭确认超时，已安全关闭本地会话");
                        continue;
                    }
                    if (s->closeRetries >= 3) { stop(s, "断开确认超时，已安全关闭本地会话"); continue; }
                    ++s->closeRetries;
                    sendCloseRequest(s);
                    continue;
                }
                if (now() - s->lastSeen > 6000) {
                    // 数据超时 = 当前 lane 的非预期丢失：单模走 data_lost 重试，
                    // 双模按链路故障回退（都经 transportLost 统一判定）。
                    if (s->activeTransport)
                        transportLost(s, s->activeTransport, "数据超时，正在重连");
                    else
                        lost(s->instance, "数据超时，正在重连");
                } else if (!s->closePending) send(s, "ping");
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
        closePairingLan(s);
        if (s->lan) s->lan->close();
        if (s->ble) s->ble->close();
        s->pendingBleKey.fill('\0');
        s->pendingBleKey.clear();
        s->bleKey.fill('\0');
        s->bleKey.clear();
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
        // 标题回退链：会话标题 → 已验签 manifest → 按 module_id 扫盘找到的
        // manifest → 已加载 manifest → 最后才是「模块 N」。加载尚未完成时也
        // 要让卡片保持可识别，避免标题退化成「模块 N」。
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
            {"manualDisconnected", s->manualDisconnected},
            {"ready", s->ready && s->loaded && !s->stopping},
            {"blePaired", s->bleKey.size() == 32 && s->bleKeyReady},
            {"page", modules_.page(s->instance)},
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

QStringList ConnectionManager::moduleBleAddresses() const
{
    QStringList addresses;
    auto appendProfile = [&addresses](const QJsonObject &profile) {
        const QString reported = profile.value(QStringLiteral("ble_address")).toString();
        if (!reported.isEmpty()) addresses.append(reported);
        const QString configured = profile.value(QStringLiteral("ble")).toObject()
                                       .value(QStringLiteral("address")).toString();
        if (!configured.isEmpty()) addresses.append(configured);
    };
    const QJsonObject modules = config_.value(QStringLiteral("modules")).toObject();
    for (auto it = modules.begin(); it != modules.end(); ++it)
        appendProfile(it.value().toObject());
    for (const auto &session : sessions_)
        if (session) appendProfile(session->profile);
    addresses.removeDuplicates();
    return addresses;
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
        {QStringLiteral("manual_disconnected"), QStringLiteral("已断开")},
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
void ConnectionManager::handleRfidStatusEvent(const QJsonObject &event)
{
    QVariantMap status;
    status.insert(QStringLiteral("readerId"), event.value(QStringLiteral("reader_id")).toString());
    status.insert(QStringLiteral("enabled"), event.value(QStringLiteral("enabled")).toBool());
    status.insert(QStringLiteral("online"), event.value(QStringLiteral("online")).toBool());
    status.insert(QStringLiteral("version"), event.value(QStringLiteral("version")).toInt());
    status.insert(QStringLiteral("reports"), event.value(QStringLiteral("reports")).toDouble());
    status.insert(QStringLiteral("readErrors"), event.value(QStringLiteral("read_errors")).toDouble());
    status.insert(QStringLiteral("txFailures"), event.value(QStringLiteral("tx_failures")).toDouble());
    status.insert(QStringLiteral("lastError"), event.value(QStringLiteral("last_error")).toInt());
    status.insert(QStringLiteral("keyReady"), event.value(QStringLiteral("key_ready")).toBool());
    status.insert(QStringLiteral("bridgeId"), event.value(QStringLiteral("bridge_id")).toString());
    status.insert(QStringLiteral("bootId"), event.value(QStringLiteral("boot_id")).toString());
    status.insert(QStringLiteral("receivedAtMs"),
                  double(QDateTime::currentMSecsSinceEpoch()));
    rfidStatus_ = status;
    emit rfidStatusChanged();
}

void ConnectionManager::deliverRfidKey()
{
    // 只允许在 PBR 认证会话内下发；握手期/未认证/明文开发桥一律不发。
    if (pogo_.plaintextMode()) return;
    if (!pogo_.authenticated() || pogo_.handshakeActive()) return;
    QJsonObject command;
    if (!RfidKey::buildDeliveryCommand(&command)) {
        // 密钥缺失/损坏：桥板保持 key_ready=false，不产生刷卡事件；这里不打印、
        // 不伪造占位密钥。
        return;
    }
    // 发送失败时下次定时器重试；绝不在日志里输出命令内容。
    (void)pogo_.sendCommand(command);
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
            qInfo().noquote() << "Slot detach accepted:" << instance << "slot" << position.slotId;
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
    int migratedFromSlot = -1;
    {
        // 双槽路由：同一槽换设备必换 binding_generation，旧代次的迟到 attach
        // 在这里被拒，不会建立/覆盖会话。重复上报同代次是幂等的。
        const SlotPosition position = slotPositionOf(e);
        // attach 仍必须有 device_id 才能建立/迁移槽位绑定；旧桥板的 attach
        // 不带 device_id，继续按旧路径只建会话、不启用槽位路由。
        if (position.valid() && !position.deviceId.isEmpty()) {
            // 同一块模块从别的槽移到当前槽时，桥板的 detach 可能晚到或丢失。
            // 物理上一个模块只能占一个槽，所以新槽 attach 成功后主动回收旧槽；
            // 不能只依赖 detach，否则槽位绑定会永久残留。
            QVector<SlotRouter::Binding> staleOtherSlots;
            for (int slot = 0; slot < 2; ++slot) {
                if (slot == position.slotId) continue;
                const SlotRouter::Binding binding = slotRouter_.binding(slot);
                if (binding.valid() && binding.bridgeId == position.bridgeId
                    && binding.deviceId == position.deviceId)
                    staleOtherSlots.append(binding);
            }
            const auto decision = slotRouter_.bind(position.bridgeId, position.slotId,
                                                   position.deviceId, position.generation,
                                                   instance, now());
            if (decision.verdict != SlotRouter::Verdict::Accepted) {
                qWarning().noquote() << "Slot attach rejected:" << instance
                                     << SlotRouter::verdictName(decision.verdict) << decision.detail;
                return;
            }
            for (const auto &binding : staleOtherSlots) {
                const auto released = slotRouter_.release(binding.bridgeId, binding.slotId,
                                                           binding.generation, now());
                if (released.verdict == SlotRouter::Verdict::Accepted) {
                    migratedFromSlot = binding.slotId;
                    qInfo().noquote() << "Slot migrate:" << instance << "slot"
                                      << binding.slotId << "->" << position.slotId;
                } else {
                    qWarning().noquote() << "Slot migrate: stale slot release rejected:"
                                         << instance << "slot" << binding.slotId
                                         << SlotRouter::verdictName(released.verdict)
                                         << released.detail;
                }
            }
        }
    }
    if (sessions_.contains(instance)) {
        auto s = sessions_[instance];
        if (s->id != int(numericId) || s->stopping) return;
        QJsonObject updatedProfile = s->profile;
        // 模块启动早期 WiFi 可能还没拿到地址：后续周期 attach 补齐 lan_address/lan_port
        // 或 ble_key_ready 变化后，之前因"配对入口还不可达/未就绪"停在 error 的会话
        // 需要重试，否则只能等物理拔插。只对尚未加载插件的 error 会话生效，且不触碰
        // 已建立 TLS/BLE 认证的 ready 会话（那些由各自链路错误路径处理）。
        const QString endpointBefore = s->profile.value(QStringLiteral("lan_address")).toString()
            + QLatin1Char(':') + QString::number(s->profile.value(QStringLiteral("lan_port")).toInt());
        const bool keyReadyBefore = s->profile.value(QStringLiteral("ble_key_ready")).toBool(false);
        bool profileChanged = false;
        if (TransportPolicy::applyModuleConfig(&updatedProfile, e.value("module_config").toObject())) {
            const bool modeChanged =
                updatedProfile.value("transport_mode") != s->profile.value("transport_mode")
                || updatedProfile.value("package_transport") != s->profile.value("package_transport");
            // 每次 LinkIt 配置按当前状态重建：boot_id / BLE 身份变了意味着模块重启或
            // 换了 BLE 身份，旧会话的挑战参数/HMAC 不再适用，必须重建并重新认证。
            const bool identityChanged =
                updatedProfile.value("boot_id").toString() != s->profile.value("boot_id").toString()
                || updatedProfile.value("ble_name").toString() != s->profile.value("ble_name").toString()
                || updatedProfile.value("ble_address").toString() != s->profile.value("ble_address").toString();
            if (modeChanged || identityChanged) {
                qInfo().noquote() << "Module transport config changed; replacing session:" << instance
                                  << s->profile.value("transport_mode").toString() << "->"
                                  << updatedProfile.value("transport_mode").toString()
                                  << (modeChanged ? "mode" : "identity");
                s->contact = true;
                stop(s, "模块传输配置已更新，正在按新配置重建会话");
                return;
            }
            // 其余字段（lan_address/lan_port/ble_key_ready 等）只更新会话 profile：
            // 下一次 LAN 连接/回退会按新地址走，密钥状态变化也立即生效。
            // 刚配对成功后的下次 LinkIt 之前模块可能仍按旧状态上报 false；已确认
            // 可用的密钥状态不被过期上报回退（boot_id 变了会走上面的重建分支）。
            const bool reportedKeyReady = updatedProfile.value("ble_key_ready").toBool(false);
            if (!s->bleKeyReady || reportedKeyReady) s->bleKeyReady = reportedKeyReady;
            if (s->bleKeyReady) updatedProfile[QStringLiteral("ble_key_ready")] = true;
            const QString endpointAfter = updatedProfile.value(QStringLiteral("lan_address")).toString()
                + QLatin1Char(':') + QString::number(updatedProfile.value(QStringLiteral("lan_port")).toInt());
            profileChanged = endpointAfter != endpointBefore
                || updatedProfile.value(QStringLiteral("ble_key_ready")).toBool(false) != keyReadyBefore;
            s->profile = updatedProfile;
        }
        if (profileChanged && s->state == QLatin1String("error") && !s->ready && !s->loaded
            && !s->manualDisconnected && !s->stopping) {
            qInfo().noquote() << "Module config updated after error; retrying session:" << instance;
            retry(instance);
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
        // 只有物理重插或真正换槽才恢复；桥板每 3 s 重播的周期 attach 不能
        // 把用户正在看的错误状态自动抹掉，也不能解除手动断开的抑制。
        const bool physicalReattach = !s->contact || migratedFromSlot >= 0;
        if (!physicalReattach) return;
        s->contact = true;
        // 物理重新插拔 = 新的 attach 周期：重置切换预算/配对一次机会/手动断开抑制。
        if (s->manualDisconnected) {
            resumeSession(s, "模块已重新插入，恢复连接");
            return;
        }
        resetLaneCycle(s);
        // 之前因未审批被抑制的“信任授权”弹窗/插件包安装：重新插入后若已审批/
        // 已登录则补弹信任或恢复下载安装。
        resumeSuppressedTrustPrompt(s);
        resumeSuppressedInstall(s);
        if (s->state == QLatin1String("error")) {
            s->lostAt = 0;
            s->retryAt = 0;
            // 被协议帧错误（INVALID_MESSAGE）打断、但业务会话和插件都还活着：
            // 保留无线会话与已加载页面，只清除 error 状态。其他错误说明会话
            // 本身不可信，走一次完整的 retry（会重新下载/加载或重连传输）。
            if (s->loaded && s->ready && s->message == QLatin1String("INVALID_MESSAGE")) {
                qInfo().noquote() << "Module attach: recovering live session from INVALID_MESSAGE"
                                  << instance;
                state(s, "ready", "模块触点已恢复，连接错误已清除");
            } else {
                qInfo().noquote() << "Module attach: retrying session after error" << instance
                                  << s->message;
                retry(instance);
            }
        } else if (s->loaded && s->ready) {
            state(s, "ready", "模块触点已恢复");
        }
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
    s->machine = new SessionStateMachine(this);
    connect(s->machine, &SessionStateMachine::changed, this, [this, instance](const QString &value, const QString &text) {
        auto session = sessions_.value(instance); if (!session) return;
        session->state = value; session->message = text; status_ = text;
        emit cardsChanged(); emit announcement(text);
        if (value == "unloading" && session->releasing) {
            modules_.unload(instance); pages_.remove(instance); session->loaded = false;
            state(session, "closed", "模块已断开");
        } else if (value == "closed" && session->releasing) finishRelease(session);
        // 双模 BLE-first 首次为配对走 LAN：配对成功且包下载/插件加载完成、会话
        // 真正 ready 后再切回 BLE，避免打断正在数据链路上传输的包。
        if (value == QLatin1String("ready") && session->lanForPairing && !session->pairingPending
            && !session->manualDisconnected && session->ready && session->activeTransport == 2
            && bleKeyUsable(session)) {
            QTimer::singleShot(0, this, [this, instance] {
                auto s = sessions_.value(instance);
                if (s && s->lanForPairing && s->ready && s->activeTransport == 2)
                    switchBackToBleAfterPairing(s);
            });
        }
    });
    state(s, "attached", "检测到模块，Host 已完成唤醒确认");
    if (!moduleConfigValid) {
        state(s, "error", moduleConfig.isEmpty() ? "缺少模块提供的传输配置文件" : "模块传输配置文件无效或版本不支持");
        return;
    }
    if (s->profile.isEmpty() || s->profile.value("token").toString().isEmpty()) { state(s, "error", "缺少预置模块配置/认证信息"); return; }
    const auto policy = TransportPolicy::fromProfile(s->profile);
    if (!policy.valid()) { state(s, "error", "未知传输方式或包传输配置"); return; }
    // 注意：HTTP 包模式的 package_url 要等模块 Wi-Fi 拿到地址后才上报，这里
    // 不能先于 transport 对象创建就提前返回。否则首次 attach 报“缺少
    // package_url”后，后续配置补齐触发 retry() 时 s->ble/s->lan 仍为空，
    // connectData() 会误报“未知传输方式或包传输配置”。因此把该检查放到
    // 下面 transport 创建完成之后。
    // BLE 会话密钥：按 deviceUid（缺失用 instance）从本机密钥存储读取。密钥只在
    // 内存与 QSettings（0600），不进日志。ble_key_ready 来自模块上报。
    {
        bool keyFound = false;
        s->bleKey = BleSessionKeyStore::load(s->deviceUid, s->instance, &keyFound);
        s->bleKeyReady = s->profile.value("ble_key_ready").toBool(false);
        if (policy.allowsBle())
            qInfo().noquote() << "BLE session key:" << (keyFound ? "present" : "missing")
                              << "module_key_ready=" << s->bleKeyReady << instance;
    }
    if (policy.allowsLan()) {
        s->lan = new HotspotLanTransport(this);
        connect(s->lan, &TransportBase::connected, this, [this, instance] {
            auto s = sessions_.value(instance);
            if (!s || s->stopping || s->manualDisconnected) return;
            s->lanConnected = true;
            // TLS 指纹已比对通过（HotspotLanTransport 只在 pinnedVerified 后 emit connected）。
            if (s->laneGate) s->laneGate->markAuthenticated(LaneGate::Lane::Lan);
            send(s, "session_open", {{"token", s->profile.value("token")}, {"transport_choice", "hotspot_lan"}}, 2);
        });
        connect(s->lan, &TransportBase::payloadReceived, this, [this, instance](quint8 t, const auto &p) { receive(instance, t, p); });
        // 链路错误/断开 → 链路故障（双模可回退）；证书指纹/CN 不匹配在
        // identityRejected 里按安全失败处理，不回退。
        connect(s->lan, &TransportBase::disconnected, this, [this, instance](const auto &m) {
            auto s = sessions_.value(instance); if (s) transportLost(s, 2, m);
        });
        connect(s->lan, &TransportBase::error, this, [this, instance](const auto &m) {
            auto s = sessions_.value(instance); if (s) transportLost(s, 2, m);
        });
        connect(s->lan, &HotspotLanTransport::identityRejected, this,
                [this, instance](const QString &reason) {
            auto s = sessions_.value(instance);
            if (!s || s->stopping) return;
            securityFailed(s, 2, QStringLiteral("IDENTITY_REJECTED"), reason);
        });
    }
    if (policy.allowsBle()) {
        s->ble = new BleTransport(this);
        connect(s->ble, &TransportBase::connected, this, [this, instance] {
            auto s = sessions_.value(instance);
            if (!s || s->stopping || s->manualDisconnected) return;
            s->bleConnected = true;
            // 挑战-响应已通过（BleTransport 只在 authenticated 后 emit connected）。
            if (s->laneGate) s->laneGate->markAuthenticated(LaneGate::Lane::Ble);
            send(s, "session_open", {{"token", s->profile.value("token")}, {"transport_choice", "ble"}}, 1);
        });
        connect(s->ble, &TransportBase::payloadReceived, this, [this, instance](quint8 t, const auto &p) { receive(instance, t, p); });
        // 只认分类后的信号：链路错误可回退；安全错误（密钥缺失/HMAC 不匹配/认证
        // 超时）直接报错，不回退。通用 error/disconnected 不再驱动状态机。
        connect(s->ble, &BleTransport::linkFailure, this, [this, instance](const auto &m) {
            auto s = sessions_.value(instance); if (s) transportLost(s, 1, m);
        });
        connect(s->ble, &BleTransport::securityFailure, this,
                [this, instance](const QString &reason, const QString &code) {
            auto s = sessions_.value(instance);
            if (!s || s->stopping) return;
            securityFailed(s, 1, code, reason);
        });
    }
    s->lostAt = 0; s->retryAt = 0;

    // HTTP 包模式的 URL 依赖模块拿到 Wi-Fi 地址后上报的 lan_address/lan_port。
    // 停在 error 后由后续 attach 的配置补齐触发 retry；此时 transport 已建好。
    if (!policy.packageUsesDataLane() && s->profile.value("package_url").toString().isEmpty()) {
        state(s, "error", "HTTP插件包模式缺少package_url");
        return;
    }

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
    // 业务 lane 由 module-transport-v1 的模式决定；双模按优先级尝试，且每次
    // 换 lane 都走本函数重新完成该 lane 的认证。PBR1 控制通道独立，不承载业务。
    const auto policy = TransportPolicy::fromProfile(s->profile);
    if (!policy.valid()) { state(s, "error", "未知传输方式或包传输配置"); return; }
    if (s->manualDisconnected || s->stopping) return;
    if (!s->candidateTransport) s->candidateTransport = initialCandidate(s);
    qInfo().noquote() << "Session handshake candidate:" << s->instance
                      << (s->candidateTransport == 2 ? "hotspot_lan" : "ble")
                      << "lane_switches=" << s->laneSwitches;
    if (s->candidateTransport == 2 && s->lan) {
        // 热点策略（§1.1）：LAN-only 与 dual_lan_first 常开；dual_ble_first 只在
        // 尝试 LAN（首次配对或回退）时在这里申请。
        if (policy.laneNeedsHotspot(2) && !s->hotspotLease) { requestHotspot(s, false); return; }
        // LAN 目标：模块上报 lan_address/lan_port 优先，缺失回退 profile address/port；
        // 两者都没有是“缺少 LAN 目标地址”（配置缺失，不是链路故障，不回退）。
        QString target;
        quint16 port = 0;
        QString targetError;
        if (!TransportPolicy::resolveLanTarget(s->profile, &target, &port, &targetError)) {
            state(s, "error", targetError.isEmpty() ? QStringLiteral("缺少 LAN 目标地址") : targetError);
            return;
        }
        // §0.8.1：LAN 必须指纹固定。profile 里没有 pin_sha256 就不连——
        // 空指纹等于不校验，宁可连不上也不降级明文。
        const QByteArray pinned =
            QByteArray::fromHex(s->profile.value("pin_sha256").toString().toLatin1());
        if (pinned.size() != 32) {
            state(s, "error", "LAN 缺少已登记的证书指纹（pin_sha256）");
            return;
        }
        qInfo().noquote() << "Session LAN target:" << target << port << "pin_bytes" << pinned.size()
                          << (s->profile.contains(QStringLiteral("lan_address"))
                                  ? "(module-reported)" : "(profile)");
        if (!s->lan->connectToModule(QHostAddress(target), port, pinned, QString::number(s->id))) {
            // 未发起连接按链路故障处理（会走双模回退/单模重试）。
            transportLost(s, 2, QStringLiteral("LAN 连接未发起"));
        }
        return;
    }
    if (s->candidateTransport == 1 && s->ble) {
        // 每次尝试/切换 BLE 都要重新完成挑战-响应认证，旧认证一律作废。
        if (s->laneGate) s->laneGate->dropLane(LaneGate::Lane::Ble);
        if (!bleKeyUsable(s)) {
            if (policy.mode == TransportPolicy::Mode::BleOnly) {
                // BLE-only 未配对：走模块的临时 LAN 配对入口（不经业务会话）。
                if (!s->blePairAttempted && autoBlePairingAllowed(s)) {
                    s->blePairAttempted = true;
                    startLanEntryPairing(s, false);
                    return;
                }
                securityFailed(s, 1, QStringLiteral("TRANSPORT_SECURITY_REQUIRED"),
                               QStringLiteral("BLE 会话密钥缺失，且当前不可自动配对"));
                return;
            }
            // 双模回退到 BLE 但宿主没有可用密钥：这是安全前置条件缺失，不回退。
            securityFailed(s, 1, QStringLiteral("TRANSPORT_SECURITY_REQUIRED"),
                           QStringLiteral("BLE 会话密钥缺失（32 字节）"));
            return;
        }
        QJsonObject bleConfig = s->profile.value("ble").toObject();
        // 配置合并（§2/§3）：模块上报的 ble_name/ble_address 优先于 profile 里静态的
        // ble.device_name / ble.address；boot_id 来自本次配置；会话密钥只在内存传入。
        const QString reportedName = s->profile.value("ble_name").toString();
        const QString reportedAddress = s->profile.value("ble_address").toString();
        if (!reportedName.isEmpty()) bleConfig.insert("device_name", reportedName);
        if (!reportedAddress.isEmpty()) bleConfig.insert("address", reportedAddress);
        bleConfig.insert("module_id", s->id);
        bleConfig.insert("boot_id", s->profile.value("boot_id").toString());
        bleConfig.insert("session_key", QString::fromLatin1(s->bleKey.toBase64()));
        // 宿主配置缺失（UUID/名称/地址）是配置错误，不是链路故障：在 start() 前
        // 明确报 error，避免 BleTransport 只 emit 诊断 error 而会话停在 connecting。
        for (const char *uuidKey : {"service_uuid", "write_uuid", "notify_uuid"}) {
            if (QBluetoothUuid(bleConfig.value(QLatin1String(uuidKey)).toString()).isNull()) {
                state(s, "error",
                      QStringLiteral("BLE 配置缺少 UUID（%1）").arg(QLatin1String(uuidKey)));
                return;
            }
        }
        if (bleConfig.value("device_name").toString().isEmpty()
            || bleConfig.value("address").toString().isEmpty()) {
            state(s, "error", "BLE 配置缺少设备名或地址");
            return;
        }
        qInfo().noquote() << "Session BLE target:" << bleConfig.value("device_name").toString()
                          << bleConfig.value("address").toString()
                          << "boot_id_present=" << !s->profile.value("boot_id").toString().isEmpty();
        s->ble->start(bleConfig);
        return;
    }
    state(s, "error", "未知传输方式或包传输配置");
}
// ───────────────────────── 双模 lane / BLE 配对 / 手动断开 辅助 ─────────────────────────

QString ConnectionManager::moduleUseVerdict(const QSharedPointer<Session> &s) const
{
    if (!s || !moduleUseCheck) return {};
    return moduleUseCheck(s->deviceUid, s->instance);
}

bool ConnectionManager::trustPromptAllowed(const QSharedPointer<Session> &s) const
{
    if (!s) return false;
    // 首次绑定候选：门控此时会以 MODULE_ACCESS_UNBOUND 拒绝（还不是 owner），
    // 但必须先弹信任确认让用户确认归属；确认后 loadVerified 先 completeFirstBind
    // 再走门控。未登录/访客不弹。
    const bool firstBindCandidate =
        s->binding.verdict == security::DeviceBinding::Verdict::FirstBind
        && !activeUserId_.isEmpty() && !guestSession_;
    if (firstBindCandidate) return true;
    // 未审批/待审批/他人绑定等：不弹信任授权（契约 §4：未审批不弹信任授权、不装插件）。
    return moduleUseVerdict(s).isEmpty();
}

void ConnectionManager::resumeSuppressedTrustPrompt(const QSharedPointer<Session> &s)
{
    if (!s || s->stopping || s->loaded || s->packagePath.isEmpty()
        || !s->trustPromptSuppressed)
        return;
    if (!trustPromptAllowed(s)) return;   // 仍未审批/未登录：继续保持抑制
    s->trustPromptSuppressed = false;
    QSettings settings;
    if (settings.value("trusted/" + s->trustKey, false).toBool()) {
        loadVerified(s);
        return;
    }
    QStringList permissions;
    for (const auto &v : s->verifiedManifest.value("permissions").toArray())
        permissions.append(v.toString());
    if (s->verifiedManifest.value(QStringLiteral("network_api")).toString()
        == QLatin1String("broker")) permissions.append(QStringLiteral("network.broker"));
    if (s->verifiedManifest.value(QStringLiteral("file_api")).toString()
        == QLatin1String("home-read")) permissions.append(QStringLiteral("files.home_read"));
    emit trustRequired(s->instance, s->verifiedManifest.value("name").toString(), permissions);
    state(s, "awaiting_trust", "等待确认模块权限");
}

void ConnectionManager::resumeSuppressedInstall(const QSharedPointer<Session> &s)
{
    if (!s || s->stopping || !s->installSuppressed || s->loaded
        || !s->packagePath.isEmpty())
        return;
    if (!trustPromptAllowed(s)) return;   // 仍未审批/未登录：继续保持抑制
    s->installSuppressed = false;
    // 会话已在数据链路上 ready（session_ready 后停在 install 门口）：直接重新安装；
    // 否则交给下一次 session_ready 的 install()。
    if (s->ready) install(s);
}

bool ConnectionManager::bleKeyUsable(const QSharedPointer<Session> &s) const
{
    return s && s->bleKey.size() == 32 && s->bleKeyReady;
}

quint8 ConnectionManager::initialCandidate(const QSharedPointer<Session> &s) const
{
    const auto policy = TransportPolicy::fromProfile(s->profile);
    if (!policy.valid() || !s) return 0;
    // 双模 BLE-first 首次没有可用密钥：初始走 LAN 完成配对，成功后切回 BLE
    // （契约 §3.1）。这次 LAN 只用于配对，标记 lanForPairing。
    if (policy.mode == TransportPolicy::Mode::DualBleFirst && !bleKeyUsable(s)) {
        s->lanForPairing = true;
        return 2;
    }
    s->lanForPairing = false;
    return policy.initialTransport();
}

bool ConnectionManager::autoBlePairingAllowed(const QSharedPointer<Session> &s) const
{
    if (!s || activeUserId_.isEmpty() || guestSession_) return false;
    // 访问门控（task-5 ModuleUseGate）：注入后以它为准（已登录/非访客由上面先判）。
    if (moduleUseCheck) return moduleUseCheck(s->deviceUid, s->instance).isEmpty();
    if (!deviceBinding_) return true;
    switch (s->binding.verdict) {
    case security::DeviceBinding::Verdict::FirstBind:
    case security::DeviceBinding::Verdict::AlreadyBoundBySelf:
    case security::DeviceBinding::Verdict::NoUid:
        return true;
    default:
        return false;
    }
}

bool ConnectionManager::manualBleRepairAllowed(const QSharedPointer<Session> &s) const
{
    if (!s || activeUserId_.isEmpty() || guestSession_) return false;
    if (bleRepairPermissionCheck) return bleRepairPermissionCheck(s->deviceUid, s->instance);
    // 未注入权限钩子时：设备所有者（首位绑定者/启用管理员）或首个绑定者本人放行；
    // 无绑定管理器的测试环境放行已登录用户。真实权限由 lead/task-5 注入。
    if (!deviceBinding_) return true;
    if (s->binding.verdict == security::DeviceBinding::Verdict::FirstBind) return true;
    if (s->deviceUid.isEmpty()) return false;
    return deviceBinding_->ownersOf(s->deviceUid).contains(activeUserId_);
}

void ConnectionManager::resetLaneCycle(const QSharedPointer<Session> &s)
{
    if (!s) return;
    const bool wasPairing = s->pairingPending;
    s->laneSwitches = 0;
    s->securityFailed = false;
    s->blePairAttempted = false;
    s->pairingPending = false;
    s->pairingManual = false;
    s->pairingDeadline = 0;
    s->manualRepairPending = false;
    s->manualDisconnectOnPeerClose = false;
    s->pendingBleKey.fill('\0');
    s->pendingBleKey.clear();
    closePairingLan(s);
    s->candidateTransport = 0;
    s->lanForPairing = false;
    if (s->laneGate) s->laneGate->resetSwitchBudget();
    // 未完成的配对在周期重置时显式取消，避免 UI 一直停在“配对中”。
    if (wasPairing) emit blePairingFinished(s->instance, false, QStringLiteral("配对已取消"));
}

void ConnectionManager::securityFailed(const QSharedPointer<Session> &s, quint8 transport,
                                       const QString &code, const QString &reason)
{
    if (!s || s->stopping || s->manualDisconnected) return;
    if (s->securityFailed) return;   // 已进入错误终态；旧链路的迟到回调不得覆盖
    s->securityFailed = true;
    const bool wasPairing = s->pairingPending;
    qWarning().noquote() << "Module transport security failure:" << s->instance
                         << "lane" << (transport == 1 ? "ble"
                                        : transport == 2 ? "hotspot_lan" : "none")
                         << "code" << code << "reason" << reason;
    // 安全/身份/token/HMAC/密钥缺失不回退：停止所有传输，直接 error。
    s->ready = false;
    s->activeTransport = 0;
    s->lanConnected = false;
    s->bleConnected = false;
    s->lostAt = 0;
    s->retryAt = 0;
    s->closePending = false;
    s->awaitingPeerClose = false;
    s->manualDisconnectOnPeerClose = false;
    s->pairingPending = false;
    s->pairingManual = false;
    s->pairingDeadline = 0;
    s->manualRepairPending = false;
    s->pendingBleKey.fill('\0');
    s->pendingBleKey.clear();
    s->hotspotPending = false;
    closePairingLan(s);
    if (s->laneGate) s->laneGate->invalidateAll(reason.isEmpty() ? code : reason);
    cancelDataPackageTransfer(s);
    if (s->lan) s->lan->close();
    if (s->ble) s->ble->close();
    if (wasPairing) emit blePairingFinished(s->instance, false, QStringLiteral("配对已取消"));
    state(s, "error", code.isEmpty() ? reason : code);
}

bool ConnectionManager::performLaneSwitch(const QSharedPointer<Session> &s, quint8 next, quint8 from,
                                          const QString &reason)
{
    if (!s || s->stopping || s->manualDisconnected) return false;
    if (next != 1 && next != 2) return false;
    if (next == from) return false;
    const auto policy = TransportPolicy::fromProfile(s->profile);
    // 切到 BLE 必须有可用会话密钥；缺失是安全失败，不回退。
    if (next == 1 && !bleKeyUsable(s)) {
        securityFailed(s, from, QStringLiteral("TRANSPORT_SECURITY_REQUIRED"),
                       QStringLiteral("无法切换到 BLE：会话密钥缺失"));
        return false;
    }
    if (s->laneSwitches >= TransportPolicy::kMaxLaneSwitches) {
        state(s, "error", QStringLiteral("链路切换次数已达上限"));
        return false;
    }
    qInfo().noquote() << "Session lane switch:" << s->instance
                      << (from == 1 ? "ble" : "hotspot_lan") << "->"
                      << (next == 1 ? "ble" : "hotspot_lan")
                      << "count" << (s->laneSwitches + 1) << "reason" << reason;
    // 切换时先关闭旧 transport、丢弃旧 lane 认证；新 lane 重新 session_open/认证。
    // 关闭旧传输可能同步 emit disconnected：先撤掉 ready/active 并开重入保护，
    // 让旧链路的断开回调不再触发一次回退。
    s->transportLossHandling = true;
    const auto releaseGuard = qScopeGuard([s] { s->transportLossHandling = false; });
    s->ready = false;
    s->activeTransport = 0;
    if (from == 1) {
        if (s->ble) s->ble->close();
        s->bleConnected = false;
    } else {
        if (s->lan) s->lan->close();
        s->lanConnected = false;
    }
    if (s->laneGate)
        s->laneGate->dropLane(from == 1 ? LaneGate::Lane::Ble : LaneGate::Lane::Lan);
    // dual_ble_first 切回 BLE 后不再需要热点：释放租约（LAN-only / dual_lan_first
    // 的 LAN 是常开/优先 lane，保留租约）。
    if (from == 2 && next == 1 && !policy.sessionNeedsHotspot()) {
        s->hotspotPending = false;
        s->packageNeedsHotspot = false;
        releaseHotspot(s);
    }
    s->candidateTransport = next;
    s->lostAt = 0;
    s->retryAt = 0;
    ++s->laneSwitches;
    // 状态机没有 ready→connecting 边：会话状态保持「正在重连/正在连接」，
    // 新 lane 的 session_ready 到达后再回 ready。热点由 connectData 按策略申请。
    connectData(s);
    return true;
}

void ConnectionManager::closePairingLan(const QSharedPointer<Session> &s)
{
    if (!s || !s->pairingLan) return;
    HotspotLanTransport *transport = s->pairingLan;
    s->pairingLan = nullptr;
    transport->disconnect(this);
    transport->close();
    transport->deleteLater();
}

void ConnectionManager::switchBackToBleAfterPairing(const QSharedPointer<Session> &s)
{
    if (!s || s->stopping || s->manualDisconnected || s->pairingPending) return;
    if (!s->ready || s->activeTransport != 2 || !bleKeyUsable(s)) return;
    const auto policy = TransportPolicy::fromProfile(s->profile);
    const auto decision = policy.explicitSwitch(2, s->laneSwitches);
    s->lanForPairing = false;
    if (!decision.switchLane) {
        if (decision.exhausted)
            qWarning().noquote() << "BLE pairing: switch budget exhausted, staying on LAN" << s->instance;
        return;
    }
    // 从 ready 切回 BLE：先进入 data_lost（状态机合法边），新 BLE session_ready 回 ready。
    state(s, "data_lost", QStringLiteral("BLE 配对成功，正在切回 BLE"));
    performLaneSwitch(s, decision.nextTransport, 2, QStringLiteral("BLE 配对成功，切回优先链路"));
}

void ConnectionManager::finishBlePairing(const QSharedPointer<Session> &s, bool ok,
                                          const QString &message)
{
    if (!s) return;
    const bool manual = s->pairingManual;
    const bool wasPending = s->pairingPending;
    s->pairingPending = false;
    s->pairingManual = false;
    s->pairingDeadline = 0;
    s->manualRepairPending = false;
    s->pendingBleKey.fill('\0');
    s->pendingBleKey.clear();
    closePairingLan(s);
    if (!ok) {
        qWarning().noquote() << "BLE pairing failed:" << s->instance << message;
        emit blePairingFinished(s->instance, false, message);
        emit announcement(i18n::t(QStringLiteral("BLE 配对失败：%1")).arg(message));
        // BLE-only 没有业务会话可退：配对失败时停在 error（用户可重试），
        // 不能卡在 connecting 永远等一个不会来的密钥。
        if (!s->ready && s->state == QLatin1String("connecting")
            && TransportPolicy::fromProfile(s->profile).mode == TransportPolicy::Mode::BleOnly)
            state(s, "error", QStringLiteral("BLE 配对失败：%1").arg(message));
        // 双模首次为配对而走 LAN：留在 LAN 会话（业务仍可用），不再自动切回 BLE。
        s->lanForPairing = false;
        return;
    }
    if (!wasPending) return;
    qInfo().noquote() << "BLE pairing succeeded:" << s->instance
                      << (manual ? "(manual)" : "(auto)");
    emit blePairingFinished(s->instance, true, QStringLiteral("BLE 配对成功"));
    emit announcement(i18n::t(QStringLiteral("模块 BLE 配对成功")));
    const auto policy = TransportPolicy::fromProfile(s->profile);
    // BLE-only 首次自动配对成功：立即用新密钥发起 BLE 连接（此前候选就是 BLE，
    // 只是在等密钥；不重新连接会话会永远停在 connecting）。
    if (!manual && policy.mode == TransportPolicy::Mode::BleOnly && !s->ready
        && s->state == QLatin1String("connecting")) {
        connectData(s);
        return;
    }
    // 双模 BLE-first 首次为配对走 LAN：配对成功后在会话可用时切回 BLE
    // （包下载/插件加载期间不切，避免打断正在传输的数据）。
    if (!manual && policy.mode == TransportPolicy::Mode::DualBleFirst && s->lanForPairing) {
        if (s->ready && s->activeTransport == 2
            && (s->state == QLatin1String("ready") || s->state == QLatin1String("contact_detached"))) {
            switchBackToBleAfterPairing(s);
        }
        // 否则保留 lanForPairing，等 state 变 ready 时在状态回调里切回。
    }
}

void ConnectionManager::handleBlePairAck(const QSharedPointer<Session> &s, const QJsonObject &e)
{
    if (!s || !s->pairingPending || s->stopping) return;
    if (!e.value("ok").isBool() || !e.value("key_ready").isBool()) return;
    const bool ok = e.value("ok").toBool();
    const bool keyReady = e.value("key_ready").toBool();
    if (!ok || !keyReady) {
        const QString error = e.value("error").toString();
        finishBlePairing(s, false, error.isEmpty() ? QStringLiteral("模块拒绝了 ble_pair") : error);
        return;
    }
    // 配对成功才写本机密钥存储（0600）；写失败不切 BLE，按配对失败处理。
    if (s->pendingBleKey.size() != 32) {
        finishBlePairing(s, false, QStringLiteral("待写入的会话密钥无效"));
        return;
    }
    QString storeError;
    if (!BleSessionKeyStore::save(s->deviceUid, s->instance, s->pendingBleKey, &storeError)) {
        qWarning().noquote() << "BLE pairing: key store write failed:" << s->instance
                             << storeError;
        finishBlePairing(s, false, storeError.isEmpty()
                                           ? QStringLiteral("本机会话密钥保存失败") : storeError);
        return;
    }
    s->bleKey = s->pendingBleKey;
    s->bleKeyReady = true;
    if (s->profile.contains(QStringLiteral("ble_key_ready")))
        s->profile["ble_key_ready"] = true;
    finishBlePairing(s, true, QStringLiteral("BLE 配对成功"));
}

void ConnectionManager::sendSessionBlePairing(const QSharedPointer<Session> &s, bool manual)
{
    if (!s || s->stopping || s->manualDisconnected || s->pairingPending) return;
    if (!s->ready || s->activeTransport != 2 || !s->lanConnected) return;
    s->pendingBleKey = BleSessionKeyStore::generateKey();
    s->pairingPending = true;
    s->pairingManual = manual;
    s->pairingDeadline = now() + 10000;
    emit blePairingStarted(s->instance);
    qInfo().noquote() << "BLE pairing request via LAN session:" << s->instance
                      << (manual ? "(manual)" : "(auto)");
    // 密钥只放在帧里经已认证的 LAN TLS 通道下发（后续帧不记录明文）。
    if (!send(s, "ble_pair", {{"key", QString::fromLatin1(s->pendingBleKey.toBase64())}}, 2)) {
        finishBlePairing(s, false, QStringLiteral("发送 ble_pair 失败"));
    }
}

void ConnectionManager::startLanEntryPairing(const QSharedPointer<Session> &s, bool manual)
{
    if (!s || s->stopping || s->pairingPending) return;
    const auto policy = TransportPolicy::fromProfile(s->profile);
    if (!policy.allowsBle()) return;
    QString target;
    quint16 port = 0;
    QString targetError;
    if (!TransportPolicy::resolveLanTarget(s->profile, &target, &port, &targetError)) {
        qWarning().noquote() << "BLE LAN pairing entry unavailable:" << s->instance << targetError;
        const QString message = targetError.isEmpty()
            ? QStringLiteral("缺少 LAN 配对入口地址（lan_address/lan_port）") : targetError;
        emit blePairingFinished(s->instance, false, message);
        // 没有 BLE 密钥又没有配对入口：安全前置条件缺失，直接报错（不回退）。
        // 已有可用 BLE 会话的手动“重新配对”失败只报失败，不能打死正在工作的会话。
        if (!s->ready)
            securityFailed(s, 1, QStringLiteral("TRANSPORT_SECURITY_REQUIRED"), message);
        return;
    }
    const QByteArray pinned =
        QByteArray::fromHex(s->profile.value("pin_sha256").toString().toLatin1());
    if (pinned.size() != 32) {
        securityFailed(s, 1, QStringLiteral("IDENTITY_REJECTED"),
                       QStringLiteral("LAN 配对入口缺少证书指纹（pin_sha256）"));
        return;
    }
    s->pendingBleKey = BleSessionKeyStore::generateKey();
    s->pairingPending = true;
    s->pairingManual = manual;
    s->pairingDeadline = now() + 10000;
    emit blePairingStarted(s->instance);
    closePairingLan(s);
    auto *transport = s->pairingLan = new HotspotLanTransport(this);
    const QString instance = s->instance;
    connect(transport, &TransportBase::connected, this, [this, instance] {
        auto session = sessions_.value(instance);
        if (!session || !session->pairingPending || !session->pairingLan) return;
        // BLE-only 临时配对入口：不是业务会话，帧带同一 token、seq=1（契约 §3.1）。
        const QJsonObject frame{
            {"event", QStringLiteral("ble_pair")},
            {"version", 1},
            {"module_id", session->id},
            {"module_instance", session->instance},
            {"token", session->profile.value("token").toString()},
            {"seq", 1},
            {"key", QString::fromLatin1(session->pendingBleKey.toBase64())},
        };
        qInfo().noquote() << "BLE pairing request via LAN entry:" << instance;
        if (!session->pairingLan->sendData(QJsonDocument(frame).toJson(QJsonDocument::Compact))) {
            finishBlePairing(session, false, QStringLiteral("发送 ble_pair 失败"));
        }
    });
    connect(transport, &TransportBase::payloadReceived, this,
            [this, instance](quint8, const QByteArray &payload) {
        auto session = sessions_.value(instance);
        if (!session || !session->pairingPending || session->stopping) return;
        const QJsonObject e = QJsonDocument::fromJson(payload).object();
        if (e.value("module_id").toDouble(-1) != session->id
            || e.value("module_instance").toString() != session->instance
            || e.value("version").toInt() != 1) {
            qWarning().noquote() << "BLE pairing entry: identity mismatch ignored" << instance;
            return;
        }
        if (e.value("event").toString() != QLatin1String("ble_pair_ack")) return;
        handleBlePairAck(session, e);
    });
    connect(transport, &HotspotLanTransport::identityRejected, this,
            [this, instance](const QString &reason) {
        auto session = sessions_.value(instance);
        if (session && session->pairingPending)
            finishBlePairing(session, false, QStringLiteral("IDENTITY_REJECTED：%1").arg(reason));
    });
    connect(transport, &TransportBase::error, this, [this, instance](const QString &reason) {
        auto session = sessions_.value(instance);
        if (session && session->pairingPending) finishBlePairing(session, false, reason);
    });
    connect(transport, &TransportBase::disconnected, this, [this, instance](const QString &reason) {
        auto session = sessions_.value(instance);
        if (session && session->pairingPending) finishBlePairing(session, false, reason);
    });
    qInfo().noquote() << "BLE pairing entry target:" << target << port;
    if (!transport->connectToModule(QHostAddress(target), port, pinned,
                                    QString::number(s->id))) {
        finishBlePairing(s, false, QStringLiteral("LAN 配对入口连接未发起"));
        if (!s->stopping && !s->ready && s->state == QLatin1String("connecting"))
            securityFailed(s, 1, QStringLiteral("TRANSPORT_SECURITY_REQUIRED"),
                           QStringLiteral("BLE 会话密钥缺失，且 LAN 配对入口无法建立"));
    }
}

void ConnectionManager::onLanSessionReady(const QSharedPointer<Session> &s)
{
    if (!s) return;
    const auto policy = TransportPolicy::fromProfile(s->profile);
    if (!policy.valid() || !policy.allowsBle()) return;
    if (policy.mode == TransportPolicy::Mode::LanOnly) return;   // 无 BLE lane
    if (s->pairingPending) return;
    if (s->manualRepairPending) {
        // 手动“重新配对”经已认证 LAN 业务会话执行。
        s->manualRepairPending = false;
        sendSessionBlePairing(s, true);
        return;
    }
    if (bleKeyUsable(s)) {
        if (policy.mode == TransportPolicy::Mode::DualBleFirst && s->lanForPairing)
            switchBackToBleAfterPairing(s);
        return;
    }
    if (!s->blePairAttempted && autoBlePairingAllowed(s)) {
        s->blePairAttempted = true;
        // BLE-first 首次没有密钥（含登录后才补配对）：配对成功后切回 BLE。
        s->lanForPairing = policy.mode == TransportPolicy::Mode::DualBleFirst;
        sendSessionBlePairing(s, false);
        return;
    }
    // 不可自动配对（未登录/访客/门控拒绝）：dual_ble_first 留在 LAN（BLE lane 不可用）。
    if (policy.mode == TransportPolicy::Mode::DualBleFirst && s->lanForPairing) {
        s->lanForPairing = false;
        qWarning().noquote() << "BLE auto pairing skipped (not logged in or access denied):"
                             << s->instance;
    }
}

void ConnectionManager::pairingTick(const QSharedPointer<Session> &s)
{
    if (!s || !s->pairingPending || !s->pairingDeadline || now() < s->pairingDeadline) return;
    qWarning().noquote() << "BLE pairing timeout:" << s->instance;
    finishBlePairing(s, false, QStringLiteral("配对超时"));
}

void ConnectionManager::manualDisconnect(const QSharedPointer<Session> &s, const QString &reason)
{
    if (!s || s->stopping || s->manualDisconnected) return;
    const bool wasPairing = s->pairingPending;
    s->manualDisconnected = true;
    s->closePending = false;
    s->awaitingPeerClose = false;
    s->manualDisconnectOnPeerClose = false;
    s->closeRetries = 0;
    s->lostAt = 0;
    s->retryAt = 0;
    s->ready = false;
    s->activeTransport = 0;
    s->candidateTransport = 0;
    s->lanConnected = false;
    s->bleConnected = false;
    s->securityFailed = false;
    s->pairingPending = false;
    s->pairingManual = false;
    s->pairingDeadline = 0;
    s->manualRepairPending = false;
    s->pendingBleKey.fill('\0');
    s->pendingBleKey.clear();
    closePairingLan(s);
    // 停止业务会话：取消未完成的包传输/安装、关闭传输、释放热点租约。
    if (s->receiver) {
        s->receiver->cancel();
        s->receiver->deleteLater();
        s->receiver = nullptr;
        s->incoming.clear();
    }
    if (s->installer) {
        s->installer->disconnect(this);
        s->installer->kill();
        s->installer->waitForFinished(500);
        s->installer->deleteLater();
        s->installer = nullptr;
    }
    if (s->lan) s->lan->close();
    if (s->ble) s->ble->close();
    s->hotspotPending = false;
    s->packageNeedsHotspot = false;
    releaseHotspot(s);
    if (s->laneGate) s->laneGate->invalidateAll(reason.isEmpty() ? QStringLiteral("manual disconnect") : reason);
    if (wasPairing) emit blePairingFinished(s->instance, false, QStringLiteral("配对已取消"));
    // 卡片保留并显示“已断开”，用户可点“连接”恢复；不 emit pageMustClose（不删卡片）。
    state(s, "manual_disconnected", reason.isEmpty() ? QStringLiteral("用户已断开模块") : reason);
    qInfo().noquote() << "Module manually disconnected:" << s->instance;
}

void ConnectionManager::resumeSession(const QSharedPointer<Session> &s, const QString &reason)
{
    if (!s || s->stopping) return;
    const auto policy = TransportPolicy::fromProfile(s->profile);
    if (!policy.valid()) { state(s, "error", "未知传输方式或包传输配置"); return; }
    // 访问门控：重新使用模块前再判一次，点击“连接”不能绕过审批。
    const QString denied = moduleUseVerdict(s);
    if (!denied.isEmpty()) {
        s->manualDisconnected = true;
        state(s, "manual_disconnected", denied);
        emit cardsChanged();
        return;
    }
    s->manualDisconnected = false;
    resetLaneCycle(s);
    s->lostAt = 0;
    s->retryAt = 0;
    if (s->state == QLatin1String("manual_disconnected") || s->state == QLatin1String("error"))
        state(s, "connecting", reason.isEmpty() ? QStringLiteral("正在连接模块") : reason);
    // 每次连接都重新完成新 lane 的认证（LAN TLS pin / BLE 挑战-响应）。
    connectData(s);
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
            // 未登录时 attach 的会话可能跳过了自动 BLE 配对（条件要求已登录非访客）；
            // 登录后若正停在已认证 LAN 会话上，补一次自动配对。
            if (s->ready && s->activeTransport == 2 && !s->manualDisconnected
                && !s->pairingPending && !s->blePairAttempted)
                onLanSessionReady(s);
            // 登录后才满足“已登录非访客 + 门控允许”：补弹此前被抑制的信任授权/
            // 恢复此前被抑制的插件包安装。
            if (s->trustPromptSuppressed || s->installSuppressed) {
                const QString instance = s->instance;
                QTimer::singleShot(0, this, [this, instance] {
                    auto session = sessions_.value(instance);
                    resumeSuppressedTrustPrompt(session);
                    resumeSuppressedInstall(session);
                });
            }
        }
    }
    // 登录后用户库可能已经就绪（databaseChanged 不一定会再次到来）：补一次首绑
    // 落库与“首绑延迟加载插件”的恢复。
    if (!userId.isEmpty() && !guestSession_) retryDeviceBindingWrites();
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
            if (!s->bindingHandled) {
                completeFirstBind(s);
                // 首绑此前没落库导致 loadVerified() 延迟加载插件：用户库就绪、
                // 补写成功后继续走原来的加载路径（已加载/加载中的不重复触发）。
                if (s->bindingHandled && !s->loaded && !s->stopping
                    && !s->packagePath.isEmpty())
                    loadVerified(s);
            } else if (s->loaded) {
                completeFirstBind(s);   // 已处理：幂等空操作，保留原有补写路径
            }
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
        // 热点申请失败 = 当前 LAN 尝试的链路故障：双模按契约回退，单模走 data_lost
        // 重试（候选 lane 仍是 LAN，下一次 tick 会重新申请热点）。
        transportLost(s, 2, QStringLiteral("无法启用 Pi 模块热点"));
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
    // 同一时刻只允许一条业务会话：插件自报的 lane 与当前 active lane 不一致时，
    // 按会话实际 lane 发送（配合 pi_module_on_transport_connected 传给插件的实际 lane，
    // 避免默认 2=LAN 的插件在 BLE 会话上把动作发到不存在的 LAN 链路）。
    if (s->activeTransport && t != s->activeTransport) {
        qWarning().noquote() << "module downlink lane mismatch; using active lane:"
                             << s->instance << "requested" << int(t)
                             << "active" << int(s->activeTransport);
        t = s->activeTransport;
    }
    if (t == 2) return s->lan && s->lan->sendData(p);
    return t == 1 && s->ble && s->ble->sendData(p);
}
void ConnectionManager::receive(const QString &instance, quint8 t, const QByteArray &p) {
    auto s = sessions_.value(instance); if (!s || s->stopping || s->manualDisconnected) return;
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(p, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        // 帧结构损坏：无法归属身份，按协议错误安全失败（不回退，不猜测解析）。
        securityFailed(s, t, QStringLiteral("PROTOCOL_ERROR"), QStringLiteral("模块协议帧无效"));
        return;
    }
    const auto e = document.object();
    // 协议身份（module_id / module_instance / version）不匹配：安全失败，不回退。
    if (e.value("module_id").toDouble(-1) != s->id || e.value("module_instance").toString() != instance || e.value("version").toInt() != 1) {
        securityFailed(s, t, QStringLiteral("IDENTITY_REJECTED"), QStringLiteral("模块协议身份不匹配"));
        return;
    }
    const auto seq = e.value("seq").toDouble(-1);
    if (seq < 1 || seq > 4294967295.0 || seq != quint32(seq)) {
        securityFailed(s, t, QStringLiteral("IDENTITY_REJECTED"), QStringLiteral("模块事件序号非法"));
        return;
    }
    const auto type = e.value("event").toString();
    if (type == "session_ready") {
        if (s->stopping || (t == 1 && !s->bleConnected) || (t == 2 && !s->lanConnected)) return;
        // token 不匹配属于安全失败：不得换 lane 重试，直接 error（§1.1）。
        if (e.value("token").toString() != s->profile.value("token").toString()) {
            securityFailed(s, t, QStringLiteral("TOKEN_MISMATCH"), QStringLiteral("模块 token 验证失败"));
            return;
        }
        const auto selected = e.value("selected_transport").toString();
        if (!selected.isEmpty() && selected != (t == 1 ? "ble" : "hotspot_lan")) {
            securityFailed(s, t, QStringLiteral("IDENTITY_REJECTED"), QStringLiteral("模块连接方式确认不匹配"));
            return;
        }
        if (s->candidateTransport && s->candidateTransport != t) return;
        if (s->ready && s->activeTransport != t) return;
        if (s->ready) return; // A replay must not reset the receive sequence or reload a plugin.
        s->rx = quint32(seq); s->ready = true; s->lastSeen = now(); s->lostAt = s->retryAt = 0;
        s->activeTransport = t;
        s->candidateTransport = t;
        qInfo().noquote() << "Session handshake selected:" << instance << (t == 1 ? "ble" : "hotspot_lan");
        // LAN 会话就绪：按策略执行自动配对/手动重新配对，或在 BLE-first 首次时切回 BLE。
        if (t == 2) onLanSessionReady(s);
        if (!s->loaded && s->packagePath.isEmpty()) install(s);
        else if (s->loaded) { modules_.connected(instance, t); state(s, s->contact ? "ready" : "contact_detached", "模块连接已恢复"); emit dataRestored(instance); }
        else {
            // 包已验签但尚未信任（例如手动断开后点“连接”）：重新弹信任确认，
            // 否则卡片会停在 awaiting_trust 而用户没有可操作入口。
            const bool announceTrust = s->state != QLatin1String("awaiting_trust");
            state(s, "awaiting_trust", "等待确认模块权限");
            if (announceTrust && !s->verifiedManifest.isEmpty()) {
                if (trustPromptAllowed(s)) {
                    s->trustPromptSuppressed = false;
                    QStringList permissions;
                    for (const auto &v : s->verifiedManifest.value("permissions").toArray())
                        permissions.append(v.toString());
                    if (s->verifiedManifest.value(QStringLiteral("network_api")).toString()
                        == QLatin1String("broker")) permissions.append(QStringLiteral("network.broker"));
                    if (s->verifiedManifest.value(QStringLiteral("file_api")).toString()
                        == QLatin1String("home-read")) permissions.append(QStringLiteral("files.home_read"));
                    emit trustRequired(s->instance, s->verifiedManifest.value("name").toString(),
                                       permissions);
                } else {
                    s->trustPromptSuppressed = true;
                    qWarning().noquote() << "trust prompt suppressed by module use gate:"
                                         << s->instance << moduleUseVerdict(s);
                }
            }
        }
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
    } else if (type == "ble_pair_ack") {
        if (!e.value("ok").isBool() || !e.value("key_ready").isBool()) return;
    } else if (type != "pong" && type != "session_close") return;
    s->rx = incoming; s->lastSeen = now();
    if (type == "ble_pair_ack") {
        // ble_pair 只在已认证 LAN 业务会话里处理；BLE lane 上不处理（§3.1）。
        if (t != 2) return;
        handleBlePairAck(s, e);
    } else if (type == "disconnect_ack") {
        if (!s->closePending || s->awaitingPeerClose) return;
        if (e.value("accepted").toBool()) stop(s, "模块已确认断开");
        else { s->closePending = false; s->closeRetries = 0; state(s, s->contact ? "ready" : "contact_detached", "模块拒绝断开"); }
    } else if (type == "session_close") {
        if (s->closePending && s->awaitingPeerClose) {
            if (s->manualDisconnectOnPeerClose)
                manualDisconnect(s, QStringLiteral("模块请求断开"));
            else
                stop(s, "模块已完成断开");
        }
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
        const QString rejectReason = !policyAllows ? "host_policy" : s->contact ? "physical_contact_active" : "accepted";
        send(s, "disconnect_ack", {{"accepted", accepted}, {"reason", rejectReason}});
        if (accepted) {
            // 模块主动请求断开且 auto_reconnect=false：先保证 disconnect_ack 发出去，
            // 等模块 session_close（或 3s 超时）再转入统一的手动断开抑制，卡片保留为
            // 「已断开」；auto_reconnect=true 维持原有关闭并移除会话。
            s->manualDisconnectOnPeerClose = !e.value("auto_reconnect").toBool();
            s->closePending = true; s->awaitingPeerClose = true; s->closeDeadline = now() + 3000;
        }
    } else if (type == "data" && s->loaded) {
        // §0.8.4：单条业务 payload ≤512 字节，超出直接拒绝（INVALID_MESSAGE）。
        // 不截断、不重试、不降级 —— 交给上层按 INVALID_MESSAGE 处理。
        if (!LaneGate::payloadAcceptable(decodedPayload.size())) {
            state(s, "error", "INVALID_MESSAGE");
            return;
        }
        // 访问门控（契约 §4；task-5 ModuleUseGate 注入点）：未批准/访客/未登录等
        // 场景下业务数据不得进入模块，这里直接丢弃该帧（会话本身不因此中断）。
        const QString useDenied = moduleUseVerdict(s);
        if (!useDenied.isEmpty()) {
            qWarning().noquote() << "business data rejected by module use gate:" << instance
                                 << useDenied;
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
    // 访问门控（契约 §4）：未审批用户只能看卡片/状态与申请/等待入口，不能下载/
    // 安装插件包；FirstBind 候选与已批准用户仍放行，package_chunk 因 receiver 为空
    // 自然被忽略。恢复由审批后的重新插拔/登录/连接触发（resumeSuppressedInstall）。
    if (!trustPromptAllowed(s)) {
        qWarning().noquote() << "module install suppressed by use gate:" << s->instance
                             << moduleUseVerdict(s);
        s->installSuppressed = true;
        return;
    }
    s->installSuppressed = false;
#ifdef ORANGE_PI_TEST_PREINSTALLED
    // 仅测试/离线演示构建：从宿主模块目录加载现成包，跳过 package_get 和签名校验。
    // 目录名不一定等于 module_id（xiaotian 是 xiaotian-81），按 manifest 里的
    // module_id 扫描。
    if (s->profile.value(QStringLiteral("preinstalled")).toBool()) {
        const QString dir = findPreinstalledPackage(s->id);
        if (!dir.isEmpty()) {
            s->progress = 100;
            finishInstall(s, dir);
            return;
        }
        state(s, "error", QStringLiteral("预装插件包缺失（module_id=%1）").arg(s->id));
        return;
    }
#else
    if (s->profile.value(QStringLiteral("preinstalled")).toBool()) {
        qWarning().noquote() << "profile.preinstalled 只在测试构建生效；当前构建走标准签名包流程";
    }
#endif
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
        receiver->start(config_.value("python").toString("python3"),
                        resolveLibexecTool(config_.value("package_tool").toString(PI_PACKAGE_TOOL),
                                           "package_tool.py"),
                        config_.value("public_key").toString(), s->id);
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
            const auto policy = TransportPolicy::fromProfile(s->profile);
            // 只释放“为包临时申请”的热点；LAN-only / dual_lan_first 的会话热点保留。
            if (policy.packageNeedsHotspot() && !policy.sessionNeedsHotspot()) releaseHotspot(s);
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
            if (policy.packageNeedsHotspot() && !policy.sessionNeedsHotspot()) releaseHotspot(s);
            return;
        }
        const QString verifiedPath = QString::fromUtf8(process->readAllStandardOutput()).trimmed();
        if (!useHelper) {
            finishInstall(s, verifiedPath);
            return;
        }
        const QString helper = resolveLibexecTool(
            config_.value("module_install_helper").toString(PI_MODULE_INSTALL_HELPER),
            "module_install_helper.py");
        if (!QFileInfo(helper).isExecutable()) {
            state(s, "error", "模块安装 helper 缺失或不可执行: " + helper);
            if (TransportPolicy::fromProfile(s->profile).packageNeedsHotspot()
                && !TransportPolicy::fromProfile(s->profile).sessionNeedsHotspot())
                releaseHotspot(s);
            return;
        }
#ifdef ORANGE_PI_TEST_PREINSTALLED
        // 仅测试构建：模块包已由测试部署放到只读模块目录，跳过安装 helper。
        if (s->profile.value("preinstalled").toBool()) {
            finishInstall(s, moduleRoot() + QStringLiteral("/%1").arg(s->id));
            return;
        }
#endif
        // 磁盘上已是同一 package_id + version 的包：不再走 helper（避免每次
        // 重启都弹 root 认证，也防止 demo/旧包覆盖回去）。
        {
            const QString installedDir = moduleRoot() + QStringLiteral("/%1").arg(s->id);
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
    process->start(config_.value("python").toString("python3"),
        {resolveLibexecTool(config_.value("package_tool").toString(PI_PACKAGE_TOOL),
                            "package_tool.py"),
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
        const auto failedPolicy = TransportPolicy::fromProfile(s->profile);
        if (failedPolicy.packageNeedsHotspot() && !failedPolicy.sessionNeedsHotspot())
            releaseHotspot(s);
        return;
    }
    s->verifiedManifest = QJsonDocument::fromJson(manifest.readAll()).object();
    QFile key(config_.value("public_key").toString()); key.open(QIODevice::ReadOnly);
    s->trustKey = QString::fromLatin1(QCryptographicHash::hash(key.readAll() + QJsonDocument(s->verifiedManifest).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex());
    const auto policy = TransportPolicy::fromProfile(s->profile);
    // 包已就绪：只为包临时申请的热点可以释放；dual_lan_first/LAN-only 会话还要用热点。
    if (policy.packageNeedsHotspot() && !policy.sessionNeedsHotspot()) releaseHotspot(s);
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
        // 未审批用户不弹信任授权（契约 §4）：只看卡片/申请入口；首次绑定候选例外。
        if (trustPromptAllowed(s)) {
            s->trustPromptSuppressed = false;
            emit trustRequired(s->instance, s->verifiedManifest.value("name").toString(), permissions);
        } else {
            s->trustPromptSuppressed = true;
            qWarning().noquote() << "trust prompt suppressed by module use gate:"
                                 << s->instance << moduleUseVerdict(s);
        }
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
    // 首次绑定必须先落库再加载插件：门控对 FirstBind 候选放行是为了让首次配对/
    // 信任流程能走到这里；若 completeFirstBind() 失败（用户库未就绪/持久化竞态），
    // binding.verdict 仍是 FirstBind、bindingHandled=false，此时不能继续加载插件。
    // 等 databaseChanged → retryDeviceBindingWrites() 补写成功后再重入本函数。
    if (s->binding.verdict == security::DeviceBinding::Verdict::FirstBind
        && !s->bindingHandled) {
        qWarning().noquote() << "first bind not persisted; delaying plugin load:" << s->instance;
        state(s, "awaiting_trust", "首次绑定尚未写入本机，等待用户库就绪后继续");
        return;
    }
    // 访问门控（契约 §4；task-5 ModuleUseGate 注入点）：审批是使用前提，
    // 未批准用户不加载插件（只保留卡片/状态与申请入口），而不是只藏 QML。
    const QString denied = moduleUseVerdict(s);
    if (!denied.isEmpty()) {
        qWarning().noquote() << "module plugin load denied by use gate:" << s->instance << denied;
        state(s, "error", denied);
        return;
    }
    s->trustPromptSuppressed = false;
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
    if (s->ready) {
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
    if (s->ready) {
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
    // 撤权后不得通过热更新重新加载插件（task-5 ModuleUseGate 注入点）。
    if (!moduleUseVerdict(s).isEmpty()) return false;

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
    s->manualDisconnected = false;
    // 用户手动“重试”开启新的切换周期：重置 3 次上限与自动配对一次机会。
    resetLaneCycle(s);
    s->lostAt = 0; s->retryAt = 0;
    if (s->ready) { install(s); return; }
    s->candidateTransport = initialCandidate(s);
    state(s, "connecting", "正在重试连接"); connectData(s);
}
void ConnectionManager::connectModule(const QString &id) {
    auto s = sessions_.value(id);
    if (!s || s->stopping) return;
    if (s->installSuppressed) {
        // 审批完成后的“连接”：恢复此前被抑制的插件包下载/安装（仍在连接态）。
        resumeSuppressedInstall(s);
        return;
    }
    if (s->state == QLatin1String("awaiting_trust") && s->trustPromptSuppressed) {
        // 审批完成后的“连接”：补弹此前被抑制的信任授权（或直接加载已信任包）。
        resumeSuppressedTrustPrompt(s);
        return;
    }
    if (s->state == QLatin1String("error")) {
        // error 的恢复沿用既有 retry 语义（清理未验签包并重新下载/连接）。
        retry(id);
        return;
    }
    if (!s->manualDisconnected && s->state != QLatin1String("manual_disconnected")
        && s->state != QLatin1String("data_lost"))
        return;
    if (s->state == QLatin1String("data_lost") && !s->manualDisconnected) {
        // data_lost 下用户点“连接”：等价于一次手动重试（重置切换预算并立即重连）。
        const QString denied = moduleUseVerdict(s);
        if (!denied.isEmpty()) {
            qWarning().noquote() << "module connect denied by use gate:" << id << denied;
            emit announcement(i18n::t(denied));
            return;
        }
        resetLaneCycle(s);
        s->lostAt = 0; s->retryAt = 0;
        connectData(s);
        return;
    }
    resumeSession(s, "用户重新连接模块");
}
bool ConnectionManager::repairBlePairing(const QString &instance) {
    auto s = sessions_.value(instance);
    if (!s || s->stopping) return false;
    const auto policy = TransportPolicy::fromProfile(s->profile);
    if (!policy.valid() || !policy.allowsBle()) {
        emit blePairingFinished(instance, false, QStringLiteral("当前模块不支持 BLE 配对"));
        emit announcement(i18n::t(QStringLiteral("当前模块不支持 BLE 配对")));
        return false;
    }
    if (!manualBleRepairAllowed(s)) {
        qWarning().noquote() << "BLE repair denied: not owner/admin" << instance;
        emit blePairingFinished(instance, false, QStringLiteral("只有设备所有者或管理员可以重新配对"));
        emit announcement(i18n::t(QStringLiteral("只有设备所有者或管理员可以重新配对")));
        return false;
    }
    if (s->manualDisconnected) {
        emit blePairingFinished(instance, false, QStringLiteral("请先连接模块再重新配对"));
        return false;
    }
    if (s->pairingPending) return true;   // 已在配对中，等待 ble_pair_ack
    if (policy.mode == TransportPolicy::Mode::BleOnly) {
        // BLE-only：经模块 LAN 临时配对入口（要求模块未配对/入口已打开）。
        startLanEntryPairing(s, true);
        return true;
    }
    // 双模：经已认证 LAN 业务会话执行。
    if (s->ready && s->activeTransport == 2) {
        sendSessionBlePairing(s, true);
        return true;
    }
    if (s->ready && s->activeTransport == 1) {
        // 当前在 BLE：切到 LAN 业务会话后再发送 ble_pair（计入一次切换）。
        const auto decision = policy.explicitSwitch(1, s->laneSwitches);
        if (!decision.switchLane) {
            const QString message = decision.exhausted
                ? QStringLiteral("链路切换次数已达上限，请稍后重试")
                : QStringLiteral("无法切换到 LAN 执行配对");
            emit blePairingFinished(instance, false, message);
            emit announcement(i18n::t(message));
            return false;
        }
        s->manualRepairPending = true;
        state(s, "data_lost", QStringLiteral("正在切到 LAN 执行 BLE 重新配对"));
        performLaneSwitch(s, decision.nextTransport, 1, QStringLiteral("重新配对 BLE"));
        return true;
    }
    // 尚未 ready：把下一次 LAN 会话就绪当作配对时机（包传输中不打断）。
    if (s->receiver || s->installer) {
        emit blePairingFinished(instance, false, QStringLiteral("请等待当前下载/安装完成后再重新配对"));
        return false;
    }
    const QStringList activeStates{
        QStringLiteral("connecting"), QStringLiteral("data_lost"),
        QStringLiteral("awaiting_trust"), QStringLiteral("loading_plugin")};
    if (!activeStates.contains(s->state)) {
        emit blePairingFinished(instance, false, QStringLiteral("请在模块连接后重新配对"));
        return false;
    }
    if (s->candidateTransport != 2) {
        // 候选在 BLE：切到 LAN 才可能发送 ble_pair（只经 LAN），计入一次切换。
        const quint8 from = s->candidateTransport ? s->candidateTransport
                                                  : policy.initialTransport();
        const auto decision = policy.explicitSwitch(from, s->laneSwitches);
        if (!decision.switchLane) {
            emit blePairingFinished(instance, false,
                                    QStringLiteral("链路切换次数已达上限，请稍后重试"));
            return false;
        }
        if (s->laneGate)
            s->laneGate->dropLane(from == 1 ? LaneGate::Lane::Ble : LaneGate::Lane::Lan);
        ++s->laneSwitches;
        if (from == 1 && s->ble) { s->ble->close(); s->bleConnected = false; }
        s->candidateTransport = decision.nextTransport;
        s->manualRepairPending = true;
        connectData(s);
        return true;
    }
    s->manualRepairPending = true;
    return true;
}
bool ConnectionManager::reconnectBoundDevice(const QString &deviceUid) {
    if (deviceUid.isEmpty()) return false;
    for (auto s : sessions_) {
        if (s->stopping || s->installer || s->deviceUid != deviceUid) continue;
        // 手动断开后抑制自动重连，直到用户点“连接”或物理重新插拔。
        if (s->manualDisconnected) return false;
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
    auto s = sessions_.value(id);
    if (!s || s->stopping || s->manualDisconnected || s->securityFailed) return;
    cancelDataPackageTransfer(s);
    if (s->ready) emit dataLost(id);
    s->ready = false; s->activeTransport = 0; s->lanConnected = false; s->bleConnected = false;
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
    if (!s || s->stopping || s->manualDisconnected) return;
    // 已进入安全失败终态的会话：旧 transport 的断开/错误回调不得把 error 覆盖成 data_lost。
    if (s->securityFailed) return;
    // 关闭旧 transport / 切换 lane 时可能同步触发 disconnected：重入直接忽略。
    if (s->transportLossHandling) return;
    s->transportLossHandling = true;
    const auto releaseGuard = qScopeGuard([s] { s->transportLossHandling = false; });
    const auto policy = TransportPolicy::fromProfile(s->profile);
    const bool isActive = s->ready && s->activeTransport == transport;
    const bool isCandidate = !s->ready && s->candidateTransport == transport;
    if (!isActive && !isCandidate) return;
    if (transport == 1) s->bleConnected = false; else s->lanConnected = false;
    if (s->laneGate)
        s->laneGate->dropLane(transport == 1 ? LaneGate::Lane::Ble : LaneGate::Lane::Lan);
    if (isActive) {
        s->ready = false; s->activeTransport = 0;
        emit dataLost(s->instance);
        cancelDataPackageTransfer(s);
    }
    // 配对进行中链路断了：本次配对失败，不无限等 ack。
    if (s->pairingPending)
        finishBlePairing(s, false, QStringLiteral("配对期间链路中断"));
    qWarning().noquote() << "Module transport link failure:" << s->instance
                         << (transport == 1 ? "ble" : "hotspot_lan") << reason;
    // 只有链路故障 + 双模才允许换 lane；安全失败在 securityFailed() 里直接 error。
    const auto decision = policy.fallbackDecision(
        transport, TransportPolicy::FailureClass::Link, s->laneSwitches);
    if (decision.switchLane) {
        // 目标 BLE 需要可用会话密钥；没有密钥是安全前置条件缺失，不回退。
        if (decision.nextTransport == 1 && !bleKeyUsable(s)) {
            securityFailed(s, 1, QStringLiteral("TRANSPORT_SECURITY_REQUIRED"),
                           QStringLiteral("链路故障，但 BLE 会话密钥不可用，无法回退"));
            return;
        }
        // 状态机没有 ready→connecting 边：从 ready/contact_detached 掉下来的会话
        // 先进入 data_lost（“正在重连”），新 lane 的 session_ready 再回 ready。
        if (s->state != QLatin1String("connecting") && s->state != QLatin1String("data_lost")
            && s->state != QLatin1String("error"))
            state(s, "data_lost", reason);
        performLaneSwitch(s, decision.nextTransport, transport,
                          QStringLiteral("链路故障，切换到备用链路"));
        return;
    }
    if (decision.exhausted) {
        qWarning().noquote() << "Module transport fallback budget exhausted:" << s->instance;
        state(s, "error", QStringLiteral("链路切换次数已达上限"));
        return;
    }
    // 单模（或没有可换的 lane）：保持原有 data_lost 重试逻辑，不换 lane。
    lost(s->instance, reason);
}
void ConnectionManager::disconnectModule(const QString &id) {
    auto s = sessions_.value(id);
    if (!s || s->stopping) return;
    // 手动断开（所有模式统一）：停止业务会话、抑制自动重连，卡片保留为已断开。
    manualDisconnect(s, QStringLiteral("用户已手动断开模块"));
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
    s->manualDisconnectOnPeerClose = false;
    s->pairingPending = false;
    s->pairingManual = false;
    s->pairingDeadline = 0;
    s->manualRepairPending = false;
    s->pendingBleKey.fill('\0');
    s->pendingBleKey.clear();
    closePairingLan(s);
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
    closePairingLan(s);
    if (s->lan) s->lan->deleteLater();
    if (s->ble) s->ble->deleteLater();
    s->pendingBleKey.fill('\0');
    s->pendingBleKey.clear();
    s->bleKey.fill('\0');
    s->bleKey.clear();
    releaseHotspot(s);
    sessions_.remove(s->instance); status_ = "模块已断开"; emit cardsChanged();
    emit sessionDisconnected(s->instance);
}
void ConnectionManager::action(const QString &id, const QString &name) {
    auto s = sessions_.value(id);
    if (!s || !s->ready || s->stopping) return;
    // 访问门控（契约 §4；task-5 ModuleUseGate 注入点）：未批准用户不得执行模块动作。
    const QString denied = moduleUseVerdict(s);
    if (!denied.isEmpty()) {
        qWarning().noquote() << "module action rejected by use gate:" << id << name << denied;
        return;
    }
    modules_.action(id, name);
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
                                    QStringLiteral("/opt/orange-pi-terminal/lib/orange-pi-terminal/modules"));
    // ProtectHome=yes 下 worker 看不到用户 home；配置误指向 home 时
    // 静默回落到系统目录，避免“签名通过但永远 LIBRARY_UNAVAILABLE”。
    const QString home = QFileInfo(QDir::homePath()).canonicalFilePath();
    if (!home.isEmpty() && root.startsWith(home + QLatin1Char('/'))
        && qEnvironmentVariableIntValue("ORANGE_PI_MODULE_INSTALL_LOCAL") != 1) {
        qWarning().noquote() << "module cache points into HOME; using system module root";
        root = QStringLiteral("/opt/orange-pi-terminal/lib/orange-pi-terminal/modules");
    }
    return root;
}

#ifdef ORANGE_PI_TEST_PREINSTALLED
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
#endif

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
