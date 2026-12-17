#pragma once
#include <QObject>
#include <QUrl>

#include <functional>
#include <QStringList>
#include <QVariantMap>

class ModulePageActions;
class QQmlEngine;
class QQmlComponent;
class QQmlContext;
class QQuickItem;
class NetworkGate;
class AppNetworkBroker;
class AppNetworkApi;
class FileApiBroker;
class FileApi;

// 模块页沙箱（§0.7 / Z-7）。
//
// 现状问题：Main.qml:675 用 moduleLoader.setSource() 把模块页加载进**宿主同一个
// QQmlEngine**，根 context 里的 connectionManager / systemTools / musicService /
// desktopShell 全部可见，T-13 的「QML 只见用户选择结果」无法验收。
//
// 做法：每个模块页用独立 QQmlEngine + 独立 QQmlContext，只注入
//   sessionModel（该模块自己的数据）
//   userContext（只读 activeUserId / locked / isAdmin）
//   主题与 i18n 的必要值
// 禁止注入任何数据库/密钥/宿主服务对象。
class ModulePageHost : public QObject {
    Q_OBJECT
    Q_PROPERTY(QObject *page READ page NOTIFY pageChanged)
    Q_PROPERTY(bool hasPage READ hasPage NOTIFY pageChanged)
    // 页面加载失败的原因（已本地化前的原始错误串）；成功时为空。
    Q_PROPERTY(QString lastError READ lastError NOTIFY pageChanged)
    // 页面自己声明的自然高度（implicitHeight）；0 表示页面没声明。
    // 宿主容器据此给下限，避免 ColumnLayout 把页面压扁、下半截直接看不见。
    Q_PROPERTY(int pageHeight READ pageHeight NOTIFY pageChanged)

public:
    explicit ModulePageHost(QObject *parent = nullptr);
    ~ModulePageHost() override;

    // 只读用户上下文，不含任何密钥或 DB 句柄。
    struct UserContext {
        QString activeUserId;
        bool locked = false;
        bool isAdmin = false;
    };

    // 加载模块页。source 为空则卸载。
    // sessionModel 必须是宿主拥有的对象，生命周期与本次加载一致。
    Q_INVOKABLE bool load(const QUrl &source, QObject *sessionModel, const QVariantMap &theme);
    // 注入模块的数据接口（§6.1：QML 不持有 DB/SQL，只能用语义化接口）。
    // api 的生命周期由宿主管理；为 nullptr 时模块页拿不到数据接口。
    void setModuleDataApi(QObject *api);
    // 方案 §6.1：数据接口按 instance（→ moduleId）+ 当前用户新建。
    // 宿主只注册工厂，由 load() 在页面加载前调用，避免"工厂没人调"的装配断链。
    // 工厂只收 instance：moduleId 由宿主从 module card 反查，QML 不必传。
    using DataApiFactory = std::function<QObject *(const QString &instance)>;
    void setDataApiFactory(DataApiFactory factory) { dataApiFactory_ = std::move(factory); }
    // 模块页的 user-side 建议入口（方案 §4.5）；nullptr 时不注入。
    void setModuleAdviceApi(QObject *api);
    // 模块声明在 manifest.actions 里的动作，由页面触发（moduleAction(...)）。
    // 这是「页面 → 插件」的唯一上行通道：模块页拿不到 connectionManager，
    // 也不该拿到——它只需要知道动作名字，由宿主转给插件。
    using ActionSink = std::function<void(const QString &instance, const QString &action)>;
    void setActionSink(ActionSink sink) { actionSink_ = std::move(sink); }
    // 访问门控（契约 §4；task-5 ModuleUseGate 注入点）：load() 前调用，返回非空
    // 稳定错误码则拒绝加载模块页（不创建引擎、不加载 QML、不注入数据接口）。
    // 为空时不拦截，保持引入门控前的行为。lead/TerminalApplication 负责注入。
    using ModuleUseCheck = std::function<QString(const QString &instance, const QString &packageId)>;
    void setModuleUseCheck(ModuleUseCheck check) { moduleUseCheck_ = std::move(check); }

    // 网络 broker 的权限来源与当前模块实例；必须在 load() 前设置。
    void setNetworkGate(NetworkGate *gate);
    // 方案 §4.4：模块 manifest 的 data_schema.attachments；每次加载页面时生效。
    void setAttachments(bool attachments) { attachments_ = attachments; }
    Q_INVOKABLE void setNetworkInstance(const QString &instance);
    Q_INVOKABLE void setPackageId(const QString &packageId);
    // manifest.actions：页面里 moduleAction.available() 用它渲染按钮。
    // 必须 Q_INVOKABLE：Main.qml 在 launch() 里调它；普通成员函数从 QML 调会
    // 抛 "Property ... is not a function"，整个 launch() 直接中断，页面永远打不开。
    Q_INVOKABLE void setActions(const QStringList &actions) { actions_ = actions; }
    // 用户在宿主文件选择器中选好目录后调用；token 只留在宿主/FileApi。
    Q_INVOKABLE void grantFileWrite(const QString &path);
    Q_INVOKABLE void unload();
    Q_INVOKABLE void updateUserContext(const UserContext &context);

    // 页面根对象由本类的独立引擎创建，不能放进宿主的 Loader。
    // 宿主提供一个 QQuickItem 容器，页面以子项形式渲染进去。
    Q_INVOKABLE void setContainer(QObject *container);

    // §8.4 / §E-7：模块页只能 import 白名单里的模块。
    // 报告要求"禁止模块任意加载 QML/JavaScript"；产品允许模块自带页面，
    // 但**不允许** import 能访问文件系统/网络/进程的模块。
    // 这里返回的列表是加载路径与测试共用的**单一真值源**：load() 会在
    // 加载前逐行解析 import，任一模块名不在表中即拒绝（不在表里 = 拒绝，
    // 不是"只拦几类危险模块"）。
    static QStringList allowedImports();

    QObject *page() const { return page_; }
    bool hasPage() const { return page_ != nullptr; }
    QString lastError() const { return lastError_; }
    int pageHeight() const { return pageHeight_; }

    // 测试用：确认独立引擎里看不到宿主对象。
    Q_INVOKABLE bool hasHostObject(const QString &name) const;

signals:
    void pageChanged();
    // 模块请求用户选择可写目录；Main 打开 FolderDialog。
    void fileWriteAccessRequested(const QString &instance, const QString &packageId);

private:
    QQmlEngine *engine_ = nullptr;
    QQmlComponent *component_ = nullptr;
    // 每个模块页一个独立 context，随 unload() 一起释放。
    // 原实现 new 了以 this 为 parent 的 context 却从不 delete，
    // 每次打开模块页泄漏一个（含 6+ 个 context property）。
    QQmlContext *context_ = nullptr;
    QObject *page_ = nullptr;
    int pageHeight_ = 0;
    ActionSink actionSink_;
    ModuleUseCheck moduleUseCheck_;
    ModulePageActions *pageActions_ = nullptr;
    QStringList actions_;
    QQuickItem *container_ = nullptr;
    // 已经接过"宽度跟随容器 / 高度跟随 implicitHeight"的页面项。
    // setContainer 会被 pageChanged 反复调用，靠它避免重复连接。
    QQuickItem *sizedItem_ = nullptr;
    QObject *moduleDataApi_ = nullptr;
    NetworkGate *networkGate_ = nullptr;
    QString networkInstance_;
    QString packageId_;
    bool attachments_ = false;
    DataApiFactory dataApiFactory_;
    AppNetworkBroker *appNetworkBroker_ = nullptr;
    AppNetworkApi *appNetworkApi_ = nullptr;
    FileApiBroker *fileApiBroker_ = nullptr;
    FileApi *fileApi_ = nullptr;
    QObject *moduleAdviceApi_ = nullptr;
    int moduleId_ = 0;
    QString dataApiInstance_;
    QString lastError_;
    UserContext userContext_;
};
