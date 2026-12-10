#pragma once

#include "i18n/Translations.h"
#include <functional>

#include <QObject>
#include <QVariantList>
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
    Q_INVOKABLE void disconnectModule(const QString &instance);
    Q_INVOKABLE void releasePage(const QString &instance);
    Q_INVOKABLE void action(const QString &instance, const QString &name);
    Q_INVOKABLE void retry(const QString &instance);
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

    // 设备直连模块（DeviceDirectPolicy::declared）的装配入口。
    //
    // 这类模块的业务面是它自己监听的 HTTPS 服务，不走 PBR 业务数据通道，
    // 也没有插件包与 manifest。宿主在这里一次性问清楚三件事：卡片标题、
    // 页面位置、会话模型（页面里读 sessionModel 得到实时状态）。返回空页面
    // 表示「宿主还没准备好这个模块的页面」，会话仍然 ready（数据通道可以
    // 先跑起来），只是打不开界面。
    struct DirectModuleParts {
        QString title;    // 卡片标题，空则用「模块 N」
        QString icon;     // 卡片图标名
        QString pageUrl;  // 本地文件 URL（与标准模块页同一加载方式）
        QObject *model = nullptr;  // 宿主持有的会话模型，生命期覆盖本次会话
    };
    std::function<DirectModuleParts(const QString &instance, int moduleId,
                                    const QJsonObject &moduleConfig)> directModuleProvider;
    // 预装插件包：设备直连模块（无包下载流程）从模块根目录里按 module_id 找
    // 一个现成的包直接加载，走标准 ModuleManager（manifest 校验 + worker 隔离
    // + 页面注入），而不是由宿主手写页面装配。
    // 返回空表示没有预装包，调用方退回到 directModuleProvider 的兜底路径。
    mutable QHash<int, QPair<QString, QString>> manifestLabelCache_;
    QString findPreinstalledPackage(int moduleId) const;
    // 按 module_id 在模块根目录里找 manifest 的 name/icon，与「是否已加载」无关。
    // 用在 cards() 的标题兜底：直连设备不一定会走到 ModuleManager::load()
    // （无包直连、架构不符、加载被拒都会跳过），那时标题就会退化成「模块 81」。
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
    // 桥板级 RFID 事件（T-08）。raw UID 只在信号参数里短暂存在，
    // 接收方必须立即派生索引并丢弃原文。
    void cardPresented(QString uidHex, int uidLen);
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
        // 设备直连模块：没有 manifest，卡片标题/图标由宿主装配时给出，
        // pageUrl 由 pages_ 登记（走与标准模块页相同的本地文件加载路径）。
        bool direct = false;
        QString title, icon, pageUrl;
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
        int closeRetries = 0;
        qint64 closeDeadline = 0;
    };
    ModuleManager modules_;
    ModuleCardModel cards_;
    PageProvider pages_;
    PogoControlTransport pogo_;
    // 物理槽位路由（T-05）。仅在事件带齐 bridge_id/slot_id/binding_generation/
    // device_id 时启用；旧格式事件完全走原路径，行为不变。
    SlotRouter slotRouter_;
    BridgeConnectionMonitor bridgeMonitor_;
    HostEventDetector hostEvents_;
    QTimer tick_;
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
};
