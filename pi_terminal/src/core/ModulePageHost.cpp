#include "core/ModulePageHost.h"

#include "core/AppNetworkApi.h"
#include "core/AppNetworkBroker.h"
#include "core/FileApi.h"
#include "core/FileApiBroker.h"
#include "core/NetworkGate.h"

#include <QQmlComponent>
#include <QQmlContext>
#include <QFile>
#include <QQmlAbstractUrlInterceptor>
#include <QQmlEngine>
#include <QQuickItem>
#include <QDebug>

// 模块页唯一的「上行」出口：页面调 moduleAction.trigger("enable")，宿主转给插件。
// 页面看不到 connectionManager，也不能自己拼动作名之外的东西。
// 定义在文件级作用域（不在匿名 namespace 里）：moc 生成的代码按名字引用它，
// 放进匿名 namespace 会和头文件里的前向声明撞成「两个不同类型」。
class ModulePageActions : public QObject {
    Q_OBJECT
public:
    ModulePageActions(QString instance, ModulePageHost::ActionSink sink, QObject *parent = nullptr)
        : QObject(parent), instance_(std::move(instance)), sink_(std::move(sink)) {}
    Q_INVOKABLE void trigger(const QString &action)
    {
        if (sink_ && !instance_.isEmpty() && !action.isEmpty()) sink_(instance_, action);
    }
    Q_INVOKABLE QStringList available() const { return actions_; }
    void setAvailable(const QStringList &actions) { actions_ = actions; }
    // 页面宿主在整个生命周期里只创建一次 moduleAction 对象（见 load()），但
    // networkInstance 会随每次打开的模块变化。必须同步更新实例，否则第二个
    // 模块页的动作仍会发给第一个打开过的模块（实测：从花盆页切到护栏页后，
    // 护栏页点「启用监测」把 enable 发给了花盆）。
    void setInstance(const QString &instance) { instance_ = instance; }
    void setSink(ModulePageHost::ActionSink sink) { sink_ = std::move(sink); }
private:
    QString instance_;
    ModulePageHost::ActionSink sink_;
    QStringList actions_;
};

namespace {

// 只读用户上下文对象：QML 可读，不可写。
class UserContextObject : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString activeUserId READ activeUserId CONSTANT)
    Q_PROPERTY(bool locked READ locked CONSTANT)
    Q_PROPERTY(bool isAdmin READ isAdmin CONSTANT)
public:
    UserContextObject(ModulePageHost::UserContext context, QObject *parent = nullptr)
        : QObject(parent), context_(std::move(context)) {}
    QString activeUserId() const { return context_.activeUserId; }
    bool locked() const { return context_.locked; }
    bool isAdmin() const { return context_.isAdmin; }
private:
    ModulePageHost::UserContext context_;
};

}  // namespace

namespace {

// §E-7：白名单判定（与 allowedImports() 共用同一份单一真值源）。
// 逐行解析 `import <模块名>`，返回第一个不在白名单里的模块名；全部合法返回空。
// 相对路径 import（`import "components"` / `import "./x.js" as X`）是模块包内
// 文件，允许——越界由签名包校验（verifyManifest 的路径逃逸检查）兜底。
// 必须**精确**匹配模块名，不能用前缀匹配，否则 `QtQuick.LocalStorage`
// 会被 `QtQuick` 放行。
QString firstUnallowedImport(const QString &sourceText)
{
    const QStringList allowed = ModulePageHost::allowedImports();
    const QStringList lines = sourceText.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const QString trimmed = line.trimmed();
        if (!trimmed.startsWith(QLatin1String("import "))) continue;
        const QString rest = trimmed.mid(7).trimmed();
        if (rest.isEmpty()) continue;
        if (rest.startsWith(QLatin1Char('"')) || rest.startsWith(QLatin1Char('\''))) continue;
        // 模块名到第一个空白或分号为止（`import QtQuick 2.15` / `import QtQml;`）。
        int end = 0;
        while (end < rest.size() && !rest.at(end).isSpace() && rest.at(end) != QLatin1Char(';'))
            ++end;
        const QString named = rest.left(end);
        if (named.isEmpty()) continue;
        if (!allowed.contains(named)) return named;
    }
    return {};
}

}  // namespace

QStringList ModulePageHost::allowedImports() {
    // §E-7：这是**单一真值源**，加载路径（firstUnallowedImport）与单元测试
    // 都读它。只允许纯 UI 模块；不在表里的一律拒绝。
    // 明确排除：Qt.labs.platform（原生菜单/文件对话框）、Qt.labs.settings
    // （读写宿主设置）、QtQuick.LocalStorage（本地存储）、QtWebView /
    // QtWebEngine（网络与脚本执行）、Qt.labs.folderlistmodel（任意目录列目录）、
    // QtQuick.Dialogs（原生文件对话框）、QtMultimedia（摄像头/麦克风）。
    // 新增模块必须改这里并走安全评审 —— 这才是白名单的意义。
    return {
        QStringLiteral("QtQuick"),
        QStringLiteral("QtQuick.Layouts"),
        QStringLiteral("QtQuick.Controls"),
        QStringLiteral("QtQuick.Controls.Material"),
        QStringLiteral("QtQuick.Shapes"),
        QStringLiteral("QtQuick.Window"),      // 只允许内嵌，见下
        QStringLiteral("QtQml"),
        QStringLiteral("QtQml.Models"),
    };
}

ModulePageHost::ModulePageHost(QObject *parent) : QObject(parent) {
    // 独立引擎：与宿主 QQmlEngine 完全隔离，宿主 context 属性一个都看不到。
    engine_ = new QQmlEngine(this);
    // 注意：不能清空 importPathList —— QtQuick 等基础模块靠它解析，
    // 清空会让模块页连 Connections 都找不到。隔离靠的是：
    //   1) 独立 QQmlEngine + 独立 context（宿主对象不可见）
    //   2) load() 前按白名单扫描 import 语句，不在 allowedImports() 里的
    //      模块（Qt.labs.*、WebEngine、LocalStorage…）一律拒绝加载。
}

ModulePageHost::~ModulePageHost() {
    unload();
}

bool ModulePageHost::load(const QUrl &source, QObject *sessionModel, const QVariantMap &theme) {
    unload();
    if (source.isEmpty()) return false;

    // 访问门控（契约 §4；task-5 ModuleUseGate 注入点）：未审批用户不能打开模块
    // 页面——在创建数据接口/加载 QML 之前就失败关闭，并给出稳定错误码。
    if (moduleUseCheck_) {
        const QString denied = moduleUseCheck_(networkInstance_, packageId_);
        if (!denied.isEmpty()) {
            lastError_ = denied;
            emit pageChanged();
            return false;
        }
    }

    // 方案 §6.1：每次加载按 moduleId + instance 重建数据接口。
    // 先清空上一页的接口：工厂返回空（moduleId 反查失败、卡片列表还没刷新、
    // 重装后打开等）时必须 fail-closed，否则新模块页会拿到上一个模块的
    // ModuleDataApi，能读写别人的记录与 kv（§3.3「API 实例只绑定自己的 moduleId」）。
    if (dataApiFactory_) {
        // 有 factory（生产路径）：先清空上一页的接口再重建。工厂返回空时必须
        // fail-closed，否则新模块页会拿到上一个模块的 ModuleDataApi，能读写
        // 别人的记录与 kv（§3.3「API 实例只绑定自己的 moduleId」）。
        setModuleDataApi(nullptr);
        if (!networkInstance_.isEmpty()) {
            if (QObject *api = dataApiFactory_(networkInstance_)) {
                setModuleDataApi(api);
                dataApiInstance_ = networkInstance_;
            } else {
                dataApiInstance_.clear();
                qWarning("module page: data api unavailable for instance '%s'; "
                         "appData/moduleData will not be injected",
                         qPrintable(networkInstance_));
            }
        }
    }
    // 没有 factory 时是「宿主手动注入」模式（测试与 headless）：保留调用方
    // 通过 setModuleDataApi() 设置的对象，不要清空。

    // 全新 context：每次加载都不复用，避免上一页的注入项残留。
    auto *context = new QQmlContext(engine_, this);
    context_ = context;
    context->setContextProperty(QStringLiteral("sessionModel"), sessionModel);
    context->setContextProperty(QStringLiteral("userContext"),
                                new UserContextObject(userContext_, context));
    // 主题与 i18n 显式传入，不依赖宿主 context。
    context->setContextProperty(QStringLiteral("hostTheme"), theme);
    // §6.1：模块页访问用户数据的唯一入口。不是数据库句柄、没有 SQL，
    // 作用域写死在 ModuleDataApi 里（moduleId + instance + 当前用户）。
    //
    // 名字必须是 moduleData，不能叫 data：QQuickItem 自带 data 属性
    // （子项列表），会遮蔽 context property，模块页调到的永远是子项列表。
    if (moduleDataApi_) {
        context->setContextProperty(QStringLiteral("moduleData"), moduleDataApi_);
        // v3 名称；moduleData 作为别名保留一个版本周期。
        context->setContextProperty(QStringLiteral("appData"), moduleDataApi_);
    }

    // 模块页的网络入口与 QML 引擎 NAM 工厂都绑定当前模块实例。
    // 未设置实例/未授权时 broker 仍然存在，但一律拒绝（默认拒绝）。
    if (!appNetworkBroker_) {
        appNetworkBroker_ = new AppNetworkBroker(
            [this](const QString &instance) {
                return networkGate_ && networkGate_->moduleNetworkAllowed(instance);
            }, this);
    }
    if (!appNetworkApi_) {
        appNetworkApi_ = new AppNetworkApi(appNetworkBroker_, networkInstance_, this);
    }
    engine_->setNetworkAccessManagerFactory(appNetworkApi_->createNamFactory(engine_));
    context->setContextProperty(QStringLiteral("appNetwork"), appNetworkApi_);
    if (!fileApiBroker_) fileApiBroker_ = new FileApiBroker(this);
    if (!fileApi_) {
        fileApi_ = new FileApi(fileApiBroker_, networkGate_, networkInstance_,
                               packageId_, attachments_, this);
        connect(fileApi_, &FileApi::writeAccessRequested, this,
                &ModulePageHost::fileWriteAccessRequested);
    }
    // 每个模块的 data_schema.attachments 可能不同：每次加载都更新。
    fileApi_->setAttachments(attachments_);
    context->setContextProperty(QStringLiteral("appFiles"), fileApi_);
    // manifest.actions 的动作入口。名字固定为 moduleAction：页面直接
    // moduleAction.trigger("enable")；没声明 actions 时对象仍存在，但
    // available() 为空，宿主侧也不会收到任何东西。
    if (!pageActions_) pageActions_ = new ModulePageActions(networkInstance_, actionSink_, this);
    pageActions_->setInstance(networkInstance_);
    pageActions_->setSink(actionSink_);
    pageActions_->setAvailable(actions_);
    context->setContextProperty(QStringLiteral("moduleAction"), pageActions_);

    if (moduleAdviceApi_) {
        // 作用域绑定：只给本模块 + 当前登录用户（方案 §4.5）。
        if (moduleDataApi_)
            moduleId_ = moduleDataApi_->property("moduleId").toInt();
        QMetaObject::invokeMethod(moduleAdviceApi_, "setModuleId", Q_ARG(int, moduleId_));
        context->setContextProperty(QStringLiteral("appAdvice"), moduleAdviceApi_);
    }

    lastError_.clear();

    // §8.4：模块页不得 import 能访问文件/网络/设置的模块。
    // 拦截点必须在加载**之前**——源码预扫描是最可靠的一层，
    // 因为 urlInterceptor 看不到本地文件里的 import 语句。
    if (source.isLocalFile()) {
        QFile pageFile(source.toLocalFile());
        if (pageFile.open(QIODevice::ReadOnly)) {
            const QString sourceText = QString::fromUtf8(pageFile.readAll());
            pageFile.close();
            const QString unallowed = firstUnallowedImport(sourceText);
            if (!unallowed.isEmpty()) {
                lastError_ = QStringLiteral("module page imports a non-whitelisted module: ")
                    + unallowed;
                qWarning().noquote() << "module page rejected:" << lastError_;
                emit pageChanged();
                return false;
            }
        }
    }

    component_ = new QQmlComponent(engine_, source, QQmlComponent::PreferSynchronous, this);
    if (component_->isError()) {
        lastError_ = component_->errorString();
        qWarning().noquote() << "module page failed to load:" << lastError_;
        delete component_;
        component_ = nullptr;
        emit pageChanged();
        return false;
    }
    page_ = component_->create(context);
    pageHeight_ = 0;
    if (page_) {
        // 独立引擎创建的根对象必须显式挂进宿主容器，否则不可见。
        if (auto *item = qobject_cast<QQuickItem *>(page_)) {
            pageHeight_ = qRound(item->implicitHeight());
            if (container_) {
                item->setParentItem(container_);
                // 直接调 setContainer 而不是只设一次宽高：它会建立
                // widthChanged/implicitHeightChanged → 页面的同步连接。
                // 助手页的模块面板是从 0 宽展开的，load 时容器宽度可能还是 0；
                // 只设一次宽度的话，页面会永远停在 0 宽（面板开了但一片空白）。
                setContainer(container_);
            }
        }
    }
    if (!page_) {
        lastError_ = component_->errorString();
        qWarning().noquote() << "module page created nothing:" << lastError_;
        delete component_;
        component_ = nullptr;
        emit pageChanged();
        return false;
    }
    emit pageChanged();
    return true;
}

void ModulePageHost::unload() {
    if (fileApi_) fileApi_->clearWriteGrant();
    // v19：卸载后清掉"已建过 API 的 instance"记录，重装/升级后才会重建 schema。
    dataApiInstance_.clear();
    if (fileApiBroker_ && !networkInstance_.isEmpty())
        fileApiBroker_->revokeWrites(packageId_, false);
    if (page_) {
        delete page_;
        page_ = nullptr;
    }
    if (component_) {
        delete component_;
        component_ = nullptr;
    }
    // page_/component_ 都已释放，此时才能安全删 context（它持有注入对象指针）。
    if (context_) {
        delete context_;
        context_ = nullptr;
    }
    emit pageChanged();
}

void ModulePageHost::setModuleDataApi(QObject *api) {
    moduleDataApi_ = api;
}

void ModulePageHost::setModuleAdviceApi(QObject *api)
{
    moduleAdviceApi_ = api;
}

void ModulePageHost::setNetworkGate(NetworkGate *gate) {
    networkGate_ = gate;
}

void ModulePageHost::setNetworkInstance(const QString &instance) {
    if (networkInstance_ == instance && appNetworkApi_) return;
    unload();
    networkInstance_ = instance;
    delete appNetworkApi_;
    appNetworkApi_ = nullptr;
    delete appNetworkBroker_;
    appNetworkBroker_ = nullptr;
    delete fileApi_;
    fileApi_ = nullptr;
}

void ModulePageHost::setPackageId(const QString &packageId) {
    if (packageId_ == packageId) return;
    packageId_ = packageId;
    delete fileApi_;
    fileApi_ = nullptr;
}

void ModulePageHost::grantFileWrite(const QString &path) {
    if (!fileApiBroker_ || !fileApi_ || networkInstance_.isEmpty() || path.isEmpty()) return;
    const QString token = fileApiBroker_->grantWrite(packageId_, path);
    if (token.isEmpty()) return;
    fileApi_->setWriteGrant(path, token);
}

void ModulePageHost::setContainer(QObject *container) {
    container_ = qobject_cast<QQuickItem *>(container);
    if (!container_ || !page_) return;
    auto *item = qobject_cast<QQuickItem *>(page_);
    if (!item) return;
    item->setParentItem(container_);

    QQuickItem *box = container_;
    // 宽度跟随容器（容器初始宽度可能是 0，不能只在 setContainer 时取一次）。
    auto sync = [box, item] {
        item->setWidth(box->width());
        // 高度只看页面自己的 implicitHeight：宿主容器在 Flickable/ColumnLayout 里
        // 的高度是由子项撑开的（preferredHeight: childrenRect.height），如果反过来
        // 把页面高度写成容器高度，就会形成绑定环，长页面塌成一条、也滚不动。
        // 页面没给 implicitHeight 时（老页面/纯装饰页）才退回容器高度。
        const qreal implicit = item->implicitHeight();
        item->setHeight(implicit > 0 ? implicit : box->height());
    };
    sync();
    if (sizedItem_ == item) return;
    sizedItem_ = item;
    QObject::connect(box, &QQuickItem::widthChanged, item, [sync] { sync(); });
    // 容器变高只对"没有 implicitHeight 的页面"有意义；对正常页面 sync() 会
    // 把高度重新钉回 implicitHeight，写同一个值不会再触发 heightChanged。
    QObject::connect(box, &QQuickItem::heightChanged, item, [sync] { sync(); });
    // 页面内容变长（建议历史变多）时 implicitHeight 会变，高度要跟着长。
    QObject::connect(item, &QQuickItem::implicitHeightChanged, item, [sync] { sync(); });
    QObject::connect(item, &QQuickItem::destroyed, item, [this, item] {
        if (sizedItem_ == item) sizedItem_ = nullptr;
    });
}

void ModulePageHost::updateUserContext(const UserContext &context) {
    userContext_ = context;
    // 已加载的页面不重建；下次加载时生效。只读属性 CONSTANT 不可动态改。
}

bool ModulePageHost::hasHostObject(const QString &name) const {
    if (!engine_) return false;
    // 宿主注入的是 connectionManager/systemTools/musicService/desktopShell
    // 这类名字；独立引擎的根 context 不该有它们。
    return engine_->rootContext()->contextProperty(name).isValid();
}

#include "ModulePageHost.moc"
