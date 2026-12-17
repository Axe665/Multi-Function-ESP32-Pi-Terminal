#pragma once

#include "i18n/Translations.h"
#include <functional>

#include <QObject>
#include <QVariantList>
#include <QVariantMap>
#include <QJsonObject>
#include <QHash>
#include <QSet>
#include <QSharedPointer>
#include <QProcess>
#include <QTimer>
#include "ModuleManager.h"
#include "ModuleCardModel.h"
#include "PageProvider.h"
#include "SessionStateMachine.h"
#include "security/DeviceBinding.h"
#include "SlotRouter.h"
#include "PackageReceiver.h"
#include "HostEventDetector.h"
#include "BridgeConnectionMonitor.h"
#include "TransportPolicy.h"
#include "LaneGate.h"
#include "transport/PogoControlTransport.h"
#include "transport/BleTransport.h"
#include "transport/HotspotLanTransport.h"

class NetworkGate;
class ConnectionManager : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList cards READ cards NOTIFY cardsChanged)
    Q_PROPERTY(QString status READ status NOTIFY cardsChanged)
    Q_PROPERTY(ModuleCardModel *cardModel READ cardModel CONSTANT)
    Q_PROPERTY(PageProvider *pageProvider READ pageProvider CONSTANT)
    Q_PROPERTY(bool bridgeConnected READ bridgeConnected NOTIFY bridgeConnectionChanged)
    Q_PROPERTY(bool bridgeMonitoring READ bridgeMonitoring NOTIFY bridgeConnectionChanged)
    // RC522 桥板级状态遥测（来自已认证控制事件流 rfid_status）。只含
    // enabled/online/version/计数/keyReady 等，不含任何原始 UID。
    Q_PROPERTY(QVariantMap rfidStatus READ rfidStatus NOTIFY rfidStatusChanged)
public:
    explicit ConnectionManager(QObject *parent = nullptr);
    ~ConnectionManager() override;
    bool configure(const QString &path);
    bool start(const QString &device);
    // PBR 握手宿主能力；必须在 start() 之前注入。
    // 桥板身份被撤销：立刻中断 PBR 控制会话（不清业务会话）。
    void abortBridge(const QString &bridgeId) { pogo_.abortBridge(bridgeId); }
    void setPogoHandshakeContext(const PogoControlTransport::HandshakeContext &context)
    { pogo_.setHandshakeContext(context); }
    void setNetworkGate(NetworkGate *gate) { modules_.setNetworkGate(gate); }
    Q_INVOKABLE QString modulePackageId(const QString &instance) const;
    // 当前宿主 profile 与模块上报里的 BLE 地址（已去重）。蓝牙设置页据此把
    // 模块设备排除在普通蓝牙管理之外（设置页 QML 与 C++ 动作层双重过滤）。
    QStringList moduleBleAddresses() const;
    // 会话状态 → 面向用户的中文文案（QML 直接 connectionManager.stateLabel(state)）。
    // 状态机（SessionStateMachine）是唯一真值源，文案集中在这里：
    // 之前 Main.qml 与 ModuleAuthPanel.qml 各维护一份，ModuleAuthPanel 缺 data_lost，
    // 同一模块在两处显示不一致。覆盖状态机全部 14 个态；未知状态回退为原状态名。
    // 注意：返回的是**中文原文**（QML 的 I18n.t 是 QML 侧实现），英文模式请在
    // 调用点写成 I18n.t(connectionManager.stateLabel(state))。
    Q_INVOKABLE QString stateLabel(const QString &state) const;
    DataSchema dataSchema(const QString &instance) const { return modules_.dataSchema(instance); }
    bool bridgeConnected() const { return bridgeMonitor_.connected(); }
    bool bridgeMonitoring() const { return bridgeMonitor_.enabled(); }
    QVariantMap rfidStatus() const { return rfidStatus_; }
    QVariantList cards() const;
    // 物理槽位快照（T-05 界面接点）。只读：槽位是"可空的位置属性"，
    // 业务身份仍由 cards() 表达。未绑定的槽也返回一条，bound=false。
    Q_INVOKABLE QVariantList slotStatus() const;
    // 槽位判定计数：accepted / rejected / lastRejection。
    // 用于回答「刷卡没反应是不是被当成迟到事件丢了」。
    Q_INVOKABLE QVariantMap slotStats() const;
    // 诊断：worker 隔离模式与 IPC 契约（开发者面板用）。
    Q_INVOKABLE QVariantMap workerInfo() const;
    // 模块安装根目录（config cache，空则环境变量/系统目录）。
    Q_INVOKABLE QString moduleRoot() const;
    QString status() const { return status_; }
    ModuleCardModel *cardModel() { return &cards_; }
    PageProvider *pageProvider() { return &pages_; }
    Q_INVOKABLE void attach(const QJsonObject &event);
    // 手动断开（所有模式统一，契约 §1.1）：停止业务传输、抑制该实例自动重连，
    // 卡片保留为 manual_disconnected/「已断开」；直到 connectModule() 或物理重新插拔。
    Q_INVOKABLE void disconnectModule(const QString &instance);
    // 手动连接：从 manual_disconnected（或 data_lost/error 的显式重试）恢复自动连接。
    Q_INVOKABLE void connectModule(const QString &instance);
    Q_INVOKABLE void releasePage(const QString &instance);
    Q_INVOKABLE void action(const QString &instance, const QString &name);
    Q_INVOKABLE void retry(const QString &instance);
    // 手动“重新配对”BLE 会话密钥（契约 §3.1）。只允许设备所有者/管理员；
    // 双模经已认证 LAN 业务会话执行，BLE-only 经模块 LAN 临时配对入口执行。
    // 返回 true 表示已发起；结果经 blePairingStarted/blePairingFinished 通知 UI。
    Q_INVOKABLE bool repairBlePairing(const QString &instance);
    // 设备绑定：按指纹重连。扫描发现已绑定设备时用它取代 retry——retry 只接受
    // state=="error"，而「周边扫描到设备」时会话通常停在 data_lost。
    // 返回 true 表示确实发起了一次重连（找不到会话/已在连接中则 false）。
    Q_INVOKABLE bool reconnectBoundDevice(const QString &deviceUid);
    Q_INVOKABLE void trust(const QString &instance, bool always);

    // §0.8.5：业务数据必须挂在当前登录用户上。由 TerminalApplication 在
    // 登录/切用户/退出时调用；空字符串表示无人登录（业务数据全部拒绝）。
    void setActiveUserId(const QString &userId);
    QString activeUserId() const { return activeUserId_; }

    // 设备绑定（功能设计 §4）。未注入管理器时 attach 路径完全保持旧行为：
    // 不读不写设备表、不发绑定信号。
    void setDeviceBinding(security::DeviceBindingManager *binding);
    security::DeviceBindingManager *deviceBinding() const { return deviceBinding_; }
    // 访客会话标志：由宿主在登录/访客切换时设置，只用于绑定判定（§6：访客
    // 不读不写绑定数据）。
    void setGuestSession(bool guest);
    // 用户库刚注入后调用：把「因为库还没打开而没写下去」的绑定动作补一次。
    // 登录时序是 begin() 先发 changed（此时 session_.database() 还是 nullptr），
    // openDatabase() 之后才拿到库；只靠 setActiveUserId() 补落会永远落空，
    // 因为它的 activeUserId_ 早已经是同一个值、直接 return 了。
    void retryDeviceBindingWrites();
    // UI 在「此模块已被他人绑定」弹窗里选「发送绑定请求」时调用（§4.3）。
    Q_INVOKABLE void requestModuleBinding(const QString &deviceUid, int moduleId);
    // 信任弹窗里的一句话：这次确认会不会把设备绑到当前账户。非首绑返回空，
    // 让 UI 直接不显示那一行。绑定确认不另开弹窗 —— 信任确认本身就是需求里
    // 说的「确认连接」，再叠一个弹窗会让首插模块连弹两次。
    Q_INVOKABLE QString bindingHint(const QString &instance) const;

    // 报告 §10.3：桥板失联时位置未知，禁止新的刷卡/绑卡/物理插入确认。
    // 已授权任务不因此中断（用户仍可 PIN 解锁查看/停止/撤权）。
    bool positionOpsAllowed() const;
    bool bridgeLost() const { return bridgeUnavailable_; }

    // 模块页的数据接口工厂（§6.1）。由 TerminalApplication 接到
    // 当前打开的用户库；返回 nullptr 时模块页拿不到数据接口。
    std::function<QObject *(int moduleId, const QString &instance)> moduleDataApiFactory;
    // 观测值写入可信存储（报告 §6.1）。由 TerminalApplication 接到
    // SessionManager；未设置时不写历史，绝不退回模块侧明文 JSON。
    std::function<bool(const QString &instance, double value)> observationSink;
    // manifest 请求的能力（只请求，不授予）。由 TerminalApplication 接到
    // SecurityService::noteRequestedCapabilities。
    std::function<void(int moduleId, const QStringList &capabilities)> requestedCapabilitiesSink;

    // ── 访问门控接入点（契约 §4；由 lead 在 TerminalApplication 注入 ModuleUseGate）──
    // 返回空串=允许使用；返回非空=稳定错误码（如 MODULE_ACCESS_NOT_APPROVED）。
    // 为空时不拦截，保持引入本功能前的行为。
    // 已接入的强制点：receive() 的 data 帧、action()、loadVerified() 前的插件加载、
    // 自动 BLE 配对；手动“重新配对”另要求设备所有者/管理员。
    std::function<QString(const QString &deviceUid, const QString &instance)> moduleUseCheck;
    // 手动“重新配对”权限（仅所有者/管理员）。为空时退化为 DeviceBinding::ownersOf
    // + FirstBind 判定；lead 可注入与 ModuleUseGate 同源的 owner/admin 判定。
    std::function<bool(const QString &deviceUid, const QString &instance)> bleRepairPermissionCheck;

    mutable QHash<int, QPair<QString, QString>> manifestLabelCache_;
#ifdef ORANGE_PI_TEST_PREINSTALLED
    // 仅测试/离线演示构建可用：从宿主模块目录直接取包，跳过下载和签名校验。
    // 生产构建不声明此入口，避免常规模块误走旁路。
    QString findPreinstalledPackage(int moduleId) const;
#endif
    // 按 module_id 在模块根目录里找 manifest 的 name/icon，与「是否已加载」无关。
    // 用在 cards() 的标题兜底：加载未完成或卡片缺少 manifest 时保持标题可读。
    QPair<QString, QString> manifestLabelForModuleId(int moduleId) const;

    // 模块页热更新：包版本变化后重新加载模块与页面，不重启终端。
    // 返回 true 表示已按新版本重建（旧 worker 先停、旧页面先卸）。
    bool refreshModule(const QString &instance);
signals:
    void cardsChanged();
    void pageMustClose(QString instance);
    void announcement(QString text);
    void trustRequired(QString instance, QString title, QStringList permissions);
    // 设备绑定（§4.3）：模块已被他人绑定，UI 弹窗后二选一：
    //   「仅本次使用」→ 什么都不用回传（连接已继续，不落表）；
    //   「发送绑定请求」→ 调 requestModuleBinding(deviceUid, moduleId)。
    void deviceBindingConflict(QString deviceUid, QString ownerDisplayName,
                               bool ownerIsAdmin, int moduleId);
    // 访客会话遇到需要绑定的模块（§6）：仅提示，不落绑定。
    void deviceBindingGuestBlocked(QString deviceUid, int moduleId);
    void deviceAttached(QString instance, int moduleId);
    void deviceDetached(QString instance);
    void dataLost(QString instance);
    void dataRestored(QString instance);
    void sessionDisconnected(QString instance);
    void hotspotLeaseRequested(QString instance);
    void hotspotLeaseReleased(QString instance);
    void moduleRefreshed(QString instance, QString version);
    // BLE 会话密钥配对（契约 §3.1）。密钥本身永不经过信号/日志。
    void blePairingStarted(QString instance);
    void blePairingFinished(QString instance, bool ok, QString message);
    // 桥板级 RFID 事件（T-08）。参数是桥板用 uid_index.key 算好的 32 字节
    // UID 索引（64 位小写 hex），不是原始 UID；原始 UID 不出桥板。
    void cardPresented(QString uidIndexHex);
    void rfidStatusChanged();
    // 桥板可用性变化（§10.3）：离线时禁止新的刷卡/绑卡。
    void bridgeAvailabilityChanged(bool available);
    void bridgeConnectionChanged();
    void bridgeUnavailable();
    // 桥板电量遥测（MAX17043）。valid=false 表示缺电池或电量计无应答，
    // 此时 percent=-1，调用方必须保持"未知"，不能显示 0 %。
    // volts 是桥板报的电池电压（V），拿不到时传 -1。端侧以前只取 percent
    // 和 source，把固件已经上报的 volts 丢了 —— 「电池」页要显示它。
    // volts: 电池电压（V），-1 未知。
    // crate: MAX17043 的电流变化率（%/hr，正=充电），新固件才带，缺省 -999。
    void batteryReported(int percent, bool valid, QString source,
                         double volts, double crate);
public slots:
    void hotspotLeaseReady(const QString &instance, bool ready);
private:
    void handleBridgeUnavailable();
    void handleBridgeRestored();
    void handleRfidStatusEvent(const QJsonObject &event);
    // 在 PBR 认证完成后把 uid_index.key 经加密控制通道下发给桥板；之后
    // 每 20 s 重发一次（同时刷新桥板的密钥空闲超时与轮换后的新密钥）。
    void deliverRfidKey();
    void handleBatteryEvent(const QJsonObject &event);
public:
private:
    struct Session {
        int id = 0;
        QString instance, state, message, packagePath;
        QJsonObject profile;
        QJsonObject verifiedManifest;
        QString trustKey;
        SessionStateMachine *machine = nullptr;
        PackageReceiver *receiver = nullptr;
        QString incoming;
        HotspotLanTransport *lan = nullptr;
        BleTransport *ble = nullptr;
        // §0.8.5：每个 attach 一个 lane 门控实例（切 lane 必须重新认证、最多 3 次）。
        LaneGate *laneGate = nullptr;
        QProcess *installer = nullptr;
        quint32 tx = 0, rx = 0;
        qint64 lastSeen = 0, lostAt = 0, retryAt = 0;
        int progress = 0;
        bool contact = true, ready = false, loaded = false, stopping = false, bleConnected = false, lanConnected = false;
        QString title, icon;
        // 模块页数据接口：每实例一个，生命周期随会话。
        QObject *moduleDataApi = nullptr;
        bool hotspotPending = false, hotspotLease = false, packageNeedsHotspot = false;
        bool firstDataLogged = false;
        // 设备绑定（§4.1）：attach 时判定一次；信任确认后按判定落库。
        QString deviceUid;
        security::DeviceBinding::Evaluation binding;
        bool bindingHandled = false;
        quint8 activeTransport = 0;
        quint8 candidateTransport = 0;
        bool releasing = false;
        bool closePending = false;
        bool awaitingPeerClose = false;
        // 模块主动请求断开且 auto_reconnect=false：先回 disconnect_ack，等模块
        // session_close（或超时）后再转入手动断开抑制，不丢 ack。
        bool manualDisconnectOnPeerClose = false;
        int closeRetries = 0;
        qint64 closeDeadline = 0;
        // 手动断开抑制：直到 connectModule() 或物理重新插拔（contact=false→attach）。
        bool manualDisconnected = false;
        // 本周期出现过安全/身份失败：错误终态，后续旧 transport 的断开回调不得覆盖。
        bool securityFailed = false;
        // 单次 attach/手动重试周期内的 lane 切换次数（含配对成功后的切回）。
        int laneSwitches = 0;
        // transportLost 重入保护：关闭旧传输时同步触发的 disconnected 不得再次触发回退。
        bool transportLossHandling = false;
        // BLE 会话密钥（内存副本，绝不进日志/卡片/信号）。bleKeyReady 表示模块 NVS
        // 已有密钥（来自 module_config.ble_key_ready，配对成功后置 true）。
        QByteArray bleKey;
        bool bleKeyReady = false;
        bool blePairAttempted = false;   // 自动配对每个周期最多一次
        bool pairingPending = false;     // 已发 ble_pair / 正在等 ble_pair_ack
        bool pairingManual = false;      // 本次配对是否手动触发
        qint64 pairingDeadline = 0;
        QByteArray pendingBleKey;        // 等待 ack 的密钥，失败/成功即清零
        // BLE-only 的临时 LAN 配对入口（HotspotLanTransport）。
        HotspotLanTransport *pairingLan = nullptr;
        // 双模 BLE-first 首次无密钥：当前 LAN 只为配对，成功后切回 BLE。
        bool lanForPairing = false;
        // 手动“重新配对”已排队：LAN 会话就绪后发送 ble_pair。
        bool manualRepairPending = false;
        // 未审批导致“信任授权”弹窗被抑制：审批/登录/重插后补弹，未处理前不为 false。
        bool trustPromptSuppressed = false;
        // 未审批导致插件包安装/下载被抑制：审批/登录/重插后恢复安装。
        bool installSuppressed = false;
    };
    ModuleManager modules_;
    ModuleCardModel cards_;
    PageProvider pages_;
    PogoControlTransport pogo_;
    // 物理槽位路由（T-05）。attach 需要 device_id 才能建立绑定；detach 按
    // pbr-secure-v1 §4.3 只需 bridge_id/slot_id/binding_generation 即可释放。
    // 旧格式事件完全走原路径，行为不变。
    SlotRouter slotRouter_;
    BridgeConnectionMonitor bridgeMonitor_;
    HostEventDetector hostEvents_;
    QTimer tick_;
    QTimer rfidKeyTimer_;
    QVariantMap rfidStatus_;
    QHash<QString, QSharedPointer<Session>> sessions_;
    QSet<QString> suppressedInstances_;
    QJsonObject profiles_, config_;
    QString status_ = i18n::t(QStringLiteral("等待模块"));
    QString activeUserId_;
    bool bridgeUnavailable_ = false;
    security::DeviceBindingManager *deviceBinding_ = nullptr;
    bool guestSession_ = false;
    void state(const QSharedPointer<Session> &, const QString &, const QString &);
    // §E-14：状态投递拆成「记日志」与「尝试迁移」两步。迁移失败必须留下
    // warning（含当前态），否则调用方会误以为状态已生效——这正是
    // installing_package 被静默丢弃却没人发现的根因。
    void logState(const QSharedPointer<Session> &, const QString &, const QString &);
    bool tryTransition(const QSharedPointer<Session> &, const QString &, const QString &);
    void connectData(const QSharedPointer<Session> &);
    void requestHotspot(const QSharedPointer<Session> &, bool forPackage);
    void releaseHotspot(const QSharedPointer<Session> &);
    void receive(const QString &, quint8, const QByteArray &);
    bool send(const QSharedPointer<Session> &, const QString &, const QJsonObject & = {}, quint8 transport = 0);
    void lost(const QString &, const QString &);
    void cancelDataPackageTransfer(const QSharedPointer<Session> &);
    void install(const QSharedPointer<Session> &);
    // 设备绑定（§4.1）：只在 module_uid 非空且格式合法时调用。
    void applyBindingVerdict(const QSharedPointer<Session> &, const QString &deviceUid);
    // 信任确认后落首次绑定（§4.2）；幂等，不阻塞连接。
    void completeFirstBind(const QSharedPointer<Session> &);
    void finishInstall(const QSharedPointer<Session> &, const QString &verifiedPath);
    QString moduleStagingRoot() const;
    void loadVerified(const QSharedPointer<Session> &);
    // §E-1：模块加载的异步结果（worker 模式）。inproc 模式不会走到这里。
    void finishModuleLoad(const QString &instance, bool ok, const QString &errorCode, bool refresh);
    void stop(const QSharedPointer<Session> &, const QString &);
    void finishRelease(const QSharedPointer<Session> &);
    void sendCloseRequest(const QSharedPointer<Session> &);
    void transportLost(const QSharedPointer<Session> &, quint8 transport, const QString &reason);
    // ── 双模 lane 回退 / 安全失败分类 ──
    // 安全失败：记错误终态、关闭传输、不回退。
    void securityFailed(const QSharedPointer<Session> &, quint8 transport, const QString &code,
                        const QString &reason);
    // 账号/门控判定辅助。
    QString moduleUseVerdict(const QSharedPointer<Session> &) const;
    // 是否允许弹“信任授权”弹窗：未审批用户不弹；首次绑定候选例外（门控此时
    // 返回 UNBOUND，需要先完成信任把首个用户落成 owner）。
    bool trustPromptAllowed(const QSharedPointer<Session> &) const;
    // 之前因未审批被抑制的信任弹窗，在登录/审批后重新插入或“连接”时补弹
    // （若已被信任则直接走 loadVerified）。
    void resumeSuppressedTrustPrompt(const QSharedPointer<Session> &);
    // 之前因未审批被抑制的插件包安装：审批/登录/重插后重新进入 install()。
    void resumeSuppressedInstall(const QSharedPointer<Session> &);
    bool autoBlePairingAllowed(const QSharedPointer<Session> &) const;
    bool manualBleRepairAllowed(const QSharedPointer<Session> &) const;
    // 初始候选 lane：dual_ble_first 首次无可用密钥时先走 LAN 配对。
    quint8 initialCandidate(const QSharedPointer<Session> &) const;
    bool bleKeyUsable(const QSharedPointer<Session> &) const;
    // 重置一次 attach/手动重试周期的切换与配对状态（不碰已建立的用户认证）。
    void resetLaneCycle(const QSharedPointer<Session> &);
    // 执行 lane 切换：关闭旧传输、丢弃旧认证、计入 1 次预算、重新连接/认证。
    bool performLaneSwitch(const QSharedPointer<Session> &, quint8 next, quint8 from,
                           const QString &reason);
    // BLE 会话密钥配对（契约 §3.1）。
    void sendSessionBlePairing(const QSharedPointer<Session> &, bool manual);
    void startLanEntryPairing(const QSharedPointer<Session> &, bool manual);
    void closePairingLan(const QSharedPointer<Session> &);
    void handleBlePairAck(const QSharedPointer<Session> &, const QJsonObject &event);
    void finishBlePairing(const QSharedPointer<Session> &, bool ok, const QString &message);
    void switchBackToBleAfterPairing(const QSharedPointer<Session> &);
    void onLanSessionReady(const QSharedPointer<Session> &);
    void pairingTick(const QSharedPointer<Session> &);
    // 手动断开/恢复（契约 §1.1）。
    void manualDisconnect(const QSharedPointer<Session> &, const QString &reason);
    void resumeSession(const QSharedPointer<Session> &, const QString &reason);
};
