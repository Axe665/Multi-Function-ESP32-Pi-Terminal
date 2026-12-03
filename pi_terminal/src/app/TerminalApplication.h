#pragma once

class ModuleAdviceApi;


#include <QObject>
#include <QSet>
#include <QProcess>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <QQmlApplicationEngine>

#include "core/ConnectionManager.h"
#include "core/DeveloperProbe.h"
#include "core/HypervisorClient.h"
#include "core/MachineInfo.h"
#include "core/TestRunner.h"
#include "app/OnboardingController.h"
#include "core/ModulePageHost.h"
#include "core/ModuleDataApi.h"
#include "core/NetworkGate.h"
#include "net/ModuleDiscovery.h"
#include "net/NetChannels.h"
#include "net/NetworkPolicyController.h"
#include "core/PowerStatus.h"
#include "core/PrivacySettings.h"
#include "core/DemoMode.h"
#include "core/EdgeDiscovery.h"
#include "core/EdgePairing.h"
#include "core/FetchBudget.h"
#include "core/RtcClock.h"
#include "core/SecurityService.h"
#include "core/SecurityStatus.h"
#include "security/AuthService.h"
#include "security/DeviceBinding.h"
#include "security/KdfClient.h"
#include "security/SessionManager.h"
#include "security/UserService.h"
#include "ui/DesktopShell.h"
#include "ui/MusicService.h"
#include "ui/PerformanceMonitor.h"
#include "ui/SystemTools.h"
#include "ui/TimeSyncClient.h"
#include "ui/ViperBrowserController.h"
#include "ui/xiaotian/controller.h"

#include <QHash>
#include <QJsonObject>

class QCommandLineParser;

// 设备绑定的 QML 桥（_feat-device-binding/设计.md §4.4、§5）。
//
// TerminalApplication 不是 QObject，不能直接挂 Q_PROPERTY；这个薄桥只做三件事：
//   1) 把 DeviceBindingManager::pendingFor() 变成 QML 可读的 QVariantList；
//   2) 转发 approve/reject；
//   3) 把 ModuleDiscovery 的发现结果整理成「已发现已绑定设备」状态。
// 不读写串口、不参与 attach 判定，也不缓存绑定数据（每次 refresh 都从 manager 读，
// 避免和全局注册表出现两份真相）。
class DeviceBindingUi final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList pendingBindingRequests READ pendingBindingRequests
                   NOTIFY pendingBindingRequestsChanged)
    Q_PROPERTY(QVariantList boundDevicePresence READ boundDevicePresence
                   NOTIFY boundDevicePresenceChanged)
    Q_PROPERTY(QString lastActionError READ lastActionError NOTIFY lastActionErrorChanged)
    // 「我的设备」页：当前用户库里的绑定记录（指纹/型号/实例/显示名/自动连接）。
    Q_PROPERTY(QVariantList boundDevices READ boundDevices NOTIFY boundDevicesChanged)
    // 操作结果（成功或失败）一句话，供页面内状态行显示；比 lastActionError 覆盖面广。
    Q_PROPERTY(QString lastActionMessage READ lastActionMessage NOTIFY lastActionMessageChanged)
public:
    explicit DeviceBindingUi(QObject *parent = nullptr);

    // 由 TerminalApplication 在 initialize() 里注入；可空（未注入时所有属性为空）。
    void setManager(security::DeviceBindingManager *manager);
    // 登录/切用户/登出/访客切换时调用。userId 为空或 guest=true 时清空 pending，
    // 保证访客读不到任何人的绑定请求。
    void setUser(const QString &userId, bool guest);
    // 用户库打开/关闭后刷新（设备显示名从当前用户库取）。
    // QML 在「我的设备」页里手动刷新用；不加 Q_INVOKABLE 时 QML 会报
    // "Property 'refresh' ... is not a function"（第一次调用就抛出，整段脚本中断）。
    Q_INVOKABLE void refresh();

    QVariantList pendingBindingRequests() const { return pending_; }
    QVariantList boundDevicePresence() const { return presence_; }
    QVariantList boundDevices() const { return boundDevices_; }
    QString lastActionError() const { return lastActionError_; }
    QString lastActionMessage() const { return lastActionMessage_; }

    Q_INVOKABLE void approveBindingRequest(const QString &requestId);
    Q_INVOKABLE void rejectBindingRequest(const QString &requestId);
    // ModuleDiscovery::found 的转发入口；同一 deviceUid 只保留最新一条。
    Q_INVOKABLE void noteDeviceFound(const QString &deviceUid, int moduleId,
                                     const QString &address, const QString &transport);
    // 「我的设备」页的三个动作。解除绑定会同时释放全局归属，所以失败必须能看见。
    Q_INVOKABLE void unbindDevice(const QString &deviceUid);
    Q_INVOKABLE void setDeviceAutoConnect(const QString &deviceUid, bool enabled);
    Q_INVOKABLE void renameDevice(const QString &deviceUid, const QString &label);
    // 只在 --demo + ORANGE_PI_DESKTOP_DEBUG=1 下可用：往当前用户库写一条演示绑定，
    // 让没有桥板硬件时也能把「我的设备」列表、自动连接开关、解绑确认走一遍。
    // 生产路径下直接返回，不留可用后门。
    Q_INVOKABLE void insertDemoDevice();
    void clearPresence();

signals:
    void pendingBindingRequestsChanged();
    void boundDevicePresenceChanged();
    void lastActionErrorChanged();
    void boundDevicesChanged();
    void lastActionMessageChanged();

private:
    QString deviceLabel(const QString &deviceUid, int moduleId) const;
    void setMessage(const QString &message);

    security::DeviceBindingManager *manager_ = nullptr;
    QString userId_;
    bool guest_ = true;
    QVariantList pending_;
    QVariantList presence_;
    QVariantList boundDevices_;
    QString lastActionError_;
    QString lastActionMessage_;
};

class TerminalApplication final {
public:
    int initialize(const QCommandLineParser &options);

    ConnectionManager &connection() { return connection_; }
    SystemTools &systemTools() { return systemTools_; }
    DesktopShell &desktopShell() { return desktopShell_; }
    security::SessionManager &session() { return session_; }
    ModulePageHost &modulePageHost() { return modulePageHost_; }
    TestRunner &testRunner() { return testRunner_; }
    QQmlApplicationEngine &engine() { return engine_; }

private:
    // Reverse destruction order: QML pages/engine, shell, connection sessions
    // (which release hotspot leases), then SystemTools and its helper processes.
    SystemTools systemTools_;
    // 极轻量性能浮层的数据源：关闭时不启动任何定时器。
    PerformanceMonitor performanceMonitor_;
    DeveloperProbe developerProbe_;
    TestRunner testRunner_;
    MachineInfo machineInfo_;
    ConnectionManager connection_;
    SecurityStatus securityStatus_{&connection_};
    SecurityService securityService_;
    NetworkGate networkGate_;
    NetworkPolicyController networkPolicy_;
    // 校时 HTTP 走独立 C++ QNAM + 34005 通道，避免与天气共用 qml 通道。
    TimeSyncClient timeSyncClient_{&networkGate_, NetChannels::TimeSyncPort};

    // 本地出站代理：策略文件由这里写，代理进程由这里拉起并看护。
    void writeNetPolicy();
    void startNetworkProxy();
    QProcess proxyProcess_;
    QTimer retentionTimer_;
    QString proxyPolicyPath_;
    int proxyRestarts_ = 0;
    // 正常退出时置位：避免 terminate 触发重启逻辑又拉起一个代理。
    bool proxyStopping_ = false;
    Power::PowerStatus powerStatus_;
    DesktopShell desktopShell_;
    // 方案 §8.3：个性化默认开、群体默认关、L1-out 默认开。
    PrivacySettings privacySettings_;
    DemoMode demoMode_;
    // 报告 §9.3：有限超时/有上限重试/流量上限。QML 用它约束自动刷新。
    FetchBudget fetchBudget_;
    EdgeDiscovery edgeDiscovery_;
    EdgePairing edgePairing_;
    // 方案 §0.1：RTC 回退；QML 在网络校时全部失败时用它给出近似时间。
    RtcClock rtcClock_;
    L1OutClient::Config baseL1Out_;
    MusicService musicService_;
    ViperBrowserController browserController_;

    // 安全层：注册表与认证是 SessionManager 的依赖，必须先于它构造。
    // 放在 security 命名空间里：Viper-Browser 有一个同名的全局 SessionManager，
    // 不隔离会 ODR 冲突并导致析构时 SIGSEGV（已实测）。
    security::UserService userService_;
    security::AuthService authService_{userService_};
    security::SessionManager session_{&userService_, &authService_};
    // KDF 子进程：把 600k 次 PBKDF2 挪出主线程，登录期间界面不冻结。
    security::KdfClient kdfClient_;
    // 设备绑定（_feat-device-binding/设计.md）：全局注册表 + 五态判定。
    // 用户库在登录时注入、登出/访客置空；ConnectionManager 持有判定指针。
    security::DeviceBindingManager deviceBinding_;

    // 首次开机向导（OOBE）：注册表为空时由 initialize() 打开。
    // 依赖 userService_ 与 session_，必须声明在它们之后。
    OnboardingController onboarding_{userService_, &session_, false};

    // 模块页沙箱（§0.7）：独立 QQmlEngine，宿主对象不可见。
    ModulePageHost modulePageHost_;
    ModuleAdviceApi *moduleAdviceApi_ = nullptr;
    // 宿主侧的 HyperVisor 客户端：自动拉起 daemon、登录后 hello、按需拉建议。
    HypervisorClient hypervisorClient_;
    // 当前模块页的数据接口（每实例一个，随会话重建）。
    ModuleDataApi *moduleDataApi_ = nullptr;

    // 登录后的已绑定设备扫描（设计 §4.5）：只在「已登录、非访客、未锁屏」运行。
    // 扫描只用于 UI 提示与发现状态，**不替代** attach 判定（控制面仍是唯一可信
    // 插入信号，module_uid 只从 attach 事件取）。
    ModuleDiscovery moduleDiscovery_;
    QSet<QString> discoveryUids_;

    // 设备绑定的 QML 门面：pending 审批列表 + 发现状态。声明在 engine_ 之前，
    // 保证 engine_（含 QML 对象）先析构。
    DeviceBindingUi deviceBindingUi_;

    // 啸天红外模块（module_id 81）：不走标准模块包 —— 它的数据面是模块自建的
    // HTTPS 8443，而标准插件跑在 PrivateNetwork=yes 的 worker 沙箱里没有网络。
    // 这里用宿主进程拉起的 Python worker 访问模块，再经 QProcess 把状态喂给 QML。
    // 设备直连模块的会话通道，按 instance 各一个。通道实现（HTTPS + 证书
    // 指纹 + token）与具体模块无关，模块只在 pages/<目录>/channel.json 里
    // 声明自己的 worker 与命令映射。
    QHash<QString, IRController *> deviceChannels_;
    // pages/<目录>/ 的发现结果：adapter → 目录描述（页面、worker、标题）。
    struct DevicePage {
        QString adapter, directory, title, icon, page, program, script,
                deviceFileName, recordDir;
        // 模块没有 manifest，data_schema 只能由页面目录声明；appData 的写入
        // 校验与 appAdvice 的绑定都依赖它。
        QJsonObject schema;
    };
    QList<DevicePage> devicePages_;
    // instance → 该实例的 data_schema（装配时从 DevicePage 抄一份）。
    QHash<QString, QJsonObject> directSchemas_;
    void scanDevicePages();
    QObject *deviceChannelFor(const QString &instance, const DevicePage &page);
    QString devicePageRoot() const;

    QQmlApplicationEngine engine_;

    // 按「已登录 + 非访客 + 未锁屏 + 用户库已打开」启停发现器；wanted 集合
    // 没变且已在跑时不重启（避免每次 changed 都重新扫描耗电）。
    void updateModuleDiscovery();
};
