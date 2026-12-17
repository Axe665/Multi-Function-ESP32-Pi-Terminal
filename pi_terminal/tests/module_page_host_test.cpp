// §0.7 / Z-7：模块页必须用独立 QQmlEngine，宿主对象不可见。
#include "core/ModulePageHost.h"
#include "core/ModuleDataApi.h"
#include "core/NetworkGate.h"
#include "core/PageProvider.h"
#include "security/DeviceBinding.h"
#include "security/ModuleUseGate.h"
#include "security/SessionManager.h"
#include "security/UserDatabase.h"

#include <QFile>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtQml>
#include <QtTest>
#include <QVector>

class ModulePageHostTest : public QObject {
    Q_OBJECT

private:
    QTemporaryDir dir_;

private slots:
    void initTestCase() { QVERIFY(dir_.isValid()); }

    void hostObjectsAreNotVisibleInModuleEngine() {
        ModulePageHost host;
        // 独立引擎的根 context 不得含宿主注入项。
        for (const auto *name : {"connectionManager", "systemTools", "musicService",
                                 "desktopShell", "viperBrowser"}) {
            QVERIFY2(!host.hasHostObject(QLatin1String(name)), name);
        }
    }

    void modulePageCanReadUserContextButNotHostServices() {
        const QString path = dir_.filePath("Page.qml");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(R"(
import QtQuick
Item {
    property string uid: userContext.activeUserId
    property bool locked: userContext.locked
    property bool admin: userContext.isAdmin
}
)");
        file.close();

        ModulePageHost host;
        ModulePageHost::UserContext context;
        context.activeUserId = QStringLiteral("user-42");
        context.locked = true;
        context.isAdmin = false;
        host.updateUserContext(context);

        QObject *model = new QObject(&host);
        QVERIFY(host.load(QUrl::fromLocalFile(path), model, {}));
        QVERIFY(host.hasPage());
        QCOMPARE(host.page()->property("uid").toString(), QStringLiteral("user-42"));
        QCOMPARE(host.page()->property("locked").toBool(), true);
        QCOMPARE(host.page()->property("admin").toBool(), false);
    }

    // 模块页的 moduleAction 必须跟随当前加载的实例：同一宿主先后打开两个
    // 模块页时，第二个页面的动作不能继续发给第一个实例（2026-12-17 真机：
    // 花盆页之后打开护栏页，点护栏页「启用监测」却把 enable 发给了花盆）。
    void pageActionsFollowCurrentInstance() {
        const QString path = dir_.filePath("ActionsPage.qml");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("import QtQuick\nItem { function fire() { moduleAction.trigger(\"enable\") } }\n");
        file.close();

        QStringList calls;
        ModulePageHost host;
        host.setActionSink([&calls](const QString &instance, const QString &action) {
            calls << (instance + QLatin1Char(':') + action);
        });
        QObject *model = new QObject(&host);
        const QUrl url = QUrl::fromLocalFile(path);
        host.setActions({QStringLiteral("enable")});
        host.setNetworkInstance(QStringLiteral("inst-a"));
        QVERIFY(host.load(url, model, {}));
        QVERIFY(QMetaObject::invokeMethod(host.page(), "fire"));

        host.setActions({QStringLiteral("enable")});
        host.setNetworkInstance(QStringLiteral("inst-b"));
        QVERIFY(host.load(url, model, {}));
        QVERIFY(QMetaObject::invokeMethod(host.page(), "fire"));

        QCOMPARE(calls, QStringList({QStringLiteral("inst-a:enable"),
                                     QStringLiteral("inst-b:enable")}));
    }

    // 访问门控接入点（契约 §4；task-5 ModuleUseGate 注入）：未批准时 load 直接失败，
    // 不创建页面、lastError 返回稳定错误码；门控放行后照常加载。
    void moduleUseGateBlocksLoad() {
        const QString path = dir_.filePath("Gated.qml");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("import QtQuick\nItem {}\n");
        file.close();

        ModulePageHost host;
        QObject *model = new QObject(&host);
        host.setModuleUseCheck([](const QString &instance, const QString &packageId) {
            return (instance == QLatin1String("blocked") && packageId == QLatin1String("pkg"))
                ? QStringLiteral("MODULE_ACCESS_NOT_APPROVED") : QString();
        });
        host.setNetworkInstance(QStringLiteral("blocked"));
        host.setPackageId(QStringLiteral("pkg"));
        QVERIFY(!host.load(QUrl::fromLocalFile(path), model, {}));
        QCOMPARE(host.lastError(), QStringLiteral("MODULE_ACCESS_NOT_APPROVED"));
        QVERIFY(!host.hasPage());

        host.setNetworkInstance(QStringLiteral("allowed"));
        QVERIFY(host.load(QUrl::fromLocalFile(path), model, {}));
        QVERIFY(host.hasPage());
    }


    // 真实 ModuleUseGate + SessionManager + DeviceBinding 接入页面宿主：
    // 门控按 deviceUid + module_instance 判定，未登录/游客/锁屏/未审批/待审批/
    // 已撤销/实例不匹配都在创建页面与数据接口之前失败关闭；批准后才加载。
    void moduleUseGateStatesDrivePageLoad() {
        const QString path = dir_.filePath("GateDriven.qml");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("import QtQuick\nItem {}\n");
        file.close();

        const QString uid = QStringLiteral("0123456789abcdef0123456789abcdef");
        const QString instance = QStringLiteral("inst-1");
        security::UserDatabase ownerDb(dir_.path());
        QVERIFY(ownerDb.openForSession(QStringLiteral("usera"), QByteArray(32, 'a')));
        security::SessionManager owner(nullptr, nullptr);
        QVERIFY(!owner.begin(QStringLiteral("usera"), QByteArray(32, 'a'), false).isEmpty());
        security::DeviceBindingManager binding(
            QDir(dir_.path()).filePath(QStringLiteral("device-registry.db")));
        binding.setUserDatabase(&ownerDb);
        QVERIFY(binding.bindFirst(uid, 80, QStringLiteral("usera"), QStringLiteral("Owner"),
                                  false, nullptr, instance));
        security::ModuleUseGate gate(&owner, &binding);

        ModulePageHost host;
        host.setModuleUseCheck([&gate, &uid](const QString &instance, const QString &) {
            return gate.check(uid, 80, instance,
                              security::ModuleUseGate::Purpose::Foreground).errorCode;
        });
        host.setNetworkInstance(instance);
        host.setPackageId(QStringLiteral("pkg"));
        QObject *model = new QObject(&host);
        const QUrl url = QUrl::fromLocalFile(path);

        // 所有者：门控放行，页面与数据接口正常加载。
        QVERIFY2(host.load(url, model, {}), qPrintable(host.lastError()));
        QVERIFY(host.hasPage());
        host.unload();

        // 锁屏：前台页面被拒，错误码稳定。
        owner.lock();
        QVERIFY(!host.load(url, model, {}));
        QCOMPARE(host.lastError(), QStringLiteral("SESSION_LOCKED"));
        QVERIFY(!host.hasPage());
        // SessionManager::unlock 只允许在真实验过 PIN 后内部调用；测试用新会话
        // 模拟“已解锁的同一用户”即可（门控只看会话状态）。
        security::SessionManager unlocked(nullptr, nullptr);
        QVERIFY(!unlocked.begin(QStringLiteral("usera"), QByteArray(32, 'a'), false).isEmpty());
        gate.setSessionManager(&unlocked);
        QVERIFY(host.load(url, model, {}));
        host.unload();

        // 未批准 -> 待审批 -> 已批准 -> 已撤销。
        security::SessionManager stranger(nullptr, nullptr);
        QVERIFY(!stranger.begin(QStringLiteral("userb"), QByteArray(32, 'b'), false).isEmpty());
        gate.setSessionManager(&stranger);
        QVERIFY(!host.load(url, model, {}));
        QCOMPARE(host.lastError(), QStringLiteral("MODULE_ACCESS_NOT_APPROVED"));
        QVERIFY(!host.hasPage());
        QString error;
        QVERIFY2(binding.requestAccess(uid, 80, QStringLiteral("userb"), QStringLiteral("Bob"),
                                       &error), qPrintable(error));
        QVERIFY(!host.load(url, model, {}));
        QCOMPARE(host.lastError(), QStringLiteral("MODULE_ACCESS_PENDING"));
        const auto pending = binding.pendingFor(QStringLiteral("usera"));
        QCOMPARE(pending.size(), 1);
        QVERIFY2(binding.approve(pending.first().id, QStringLiteral("usera"), &error),
                 qPrintable(error));
        QVERIFY2(host.load(url, model, {}), qPrintable(host.lastError()));
        QVERIFY(host.hasPage());
        host.unload();
        QVERIFY2(binding.revoke(pending.first().id, QStringLiteral("usera"), &error),
                 qPrintable(error));
        QVERIFY(!host.load(url, model, {}));
        QCOMPARE(host.lastError(), QStringLiteral("MODULE_ACCESS_REVOKED"));

        // 访客：前台永远拒绝。
        security::SessionManager guest(nullptr, nullptr);
        QVERIFY(!guest.begin(QStringLiteral("guest-x"), QByteArray(32, 'g'), false, true).isEmpty());
        gate.setSessionManager(&guest);
        QVERIFY(!host.load(url, model, {}));
        QCOMPARE(host.lastError(), QStringLiteral("MODULE_ACCESS_GUEST"));

        // 实例不匹配：即使所有者也不能借用另一实例的授权。
        gate.setSessionManager(&unlocked);
        host.setNetworkInstance(QStringLiteral("inst-2"));
        QVERIFY(!host.load(url, model, {}));
        QCOMPARE(host.lastError(), QStringLiteral("MODULE_ACCESS_UNBOUND"));

        // 未登录：没有会话身份。
        security::SessionManager loggedOut(nullptr, nullptr);
        gate.setSessionManager(&loggedOut);
        QVERIFY(!host.load(url, model, {}));
        QCOMPARE(host.lastError(), QStringLiteral("SESSION_REQUIRED"));
    }

    void unloadDropsPage() {
        const QString path = dir_.filePath("Bare.qml");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("import QtQuick\nItem {}\n");
        file.close();

        ModulePageHost host;
        QObject *model = new QObject(&host);
        QVERIFY(host.load(QUrl::fromLocalFile(path), model, {}));
        QVERIFY(host.hasPage());
        host.unload();
        QVERIFY(!host.hasPage());
    }

    void brokenPageFailsClosed() {
        const QString path = dir_.filePath("Broken.qml");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("import QtQuick\nItem { this is not qml }\n");
        file.close();

        ModulePageHost host;
        QObject *model = new QObject(&host);
        // 加载失败必须返回 false 且不留半成品页面。
        QVERIFY(!host.load(QUrl::fromLocalFile(path), model, {}));
        QVERIFY(!host.hasPage());
    }

    void reloadDoesNotLeakPreviousContext() {
        const QString first = dir_.filePath("First.qml");
        const QString second = dir_.filePath("Second.qml");
        const QVector<QPair<QString, QByteArray>> pages{
            {first, "import QtQuick\nItem { property string tag: \"first\" }\n"},
            {second, "import QtQuick\nItem { property string tag: \"second\" }\n"}};
        for (const auto &pair : pages) {
            QFile file(pair.first);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(pair.second);
        }

        ModulePageHost host;
        QObject *model = new QObject(&host);
        QVERIFY(host.load(QUrl::fromLocalFile(first), model, {}));
        QCOMPARE(host.page()->property("tag").toString(), QStringLiteral("first"));
        // 换页后必须是新页，且旧页已销毁。
        QVERIFY(host.load(QUrl::fromLocalFile(second), model, {}));
        QCOMPARE(host.page()->property("tag").toString(), QStringLiteral("second"));
    }

    // 核心特色：模块自带的自定义 QML 页面必须能真正加载并挂进宿主容器。
    // 这不是"引擎隔离"能覆盖的 —— 隔离成立但页面不可见，等于功能没了。
    void customModulePageLoadsAndBecomesVisible()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // 模块包自带页面 + 同目录兄弟组件（隐式解析，依赖 baseUrl）。
        QFile sibling(dir.filePath("Tile.qml"));
        QVERIFY(sibling.open(QIODevice::WriteOnly));
        sibling.write("import QtQuick\nRectangle { property string label: \"\" ; "
                      "implicitHeight: 40; color: \"#123456\"; Text { text: parent.label } }\n");
        sibling.close();
        QFile page(dir.filePath("Page.qml"));
        QVERIFY(page.open(QIODevice::WriteOnly));
        page.write("import QtQuick\nRectangle { property var hostTheme: ({}) ; "
                   "implicitHeight: 120; width: 300\n"
                   "  Tile { label: \"from sibling\"; width: 300; height: 40 }\n}\n");
        page.close();

        QQuickWindow window;
        window.resize(1024, 600);
        auto *container = new QQuickItem(window.contentItem());
        container->setWidth(1024);
        container->setHeight(600);

        ModulePageHost host;
        host.setContainer(container);
        QVariantMap theme{{"background", "#08121f"}, {"scale", 1.0}};
        QObject model;
        QVERIFY2(host.load(QUrl::fromLocalFile(dir.filePath("Page.qml")), &model, theme),
                 qPrintable(host.lastError()));
        host.setContainer(container);

        QVERIFY(host.hasPage());
        auto *item = qobject_cast<QQuickItem *>(host.page());
        QVERIFY(item);
        // 页面必须真的挂进容器；宽度跟随容器，高度按页面自己的 implicitHeight 取。
        // 宿主的容器在 Flickable 的 ColumnLayout 里，是被子项撑开的：把页面高度
        // 写成容器高度会形成绑定环，长页面会塌成一条、外层也滚不动。
        QCOMPARE(item->parentItem(), container);
        QCOMPARE(item->width(), 1024.0);
        QCOMPARE(item->height(), 120.0);
        // 内容变长（implicitHeight 变化）时高度要跟着长。
        item->setImplicitHeight(240);
        QTRY_COMPARE(item->height(), 240.0);
        QVERIFY(host.lastError().isEmpty());
    }

    // 页面加载失败必须留下可读错误，不能静默空白。
    void brokenModulePageReportsError()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile page(dir.filePath("Broken.qml"));
        QVERIFY(page.open(QIODevice::WriteOnly));
        page.write("import QtQuick\nRectangle { this is not valid qml\n");
        page.close();

        ModulePageHost host;
        QObject model;
        QVERIFY(!host.load(QUrl::fromLocalFile(dir.filePath("Broken.qml")), &model, {}));
        QVERIFY(!host.hasPage());
        QVERIFY2(!host.lastError().isEmpty(), "failed load must surface a reason");
    }


    // 热更新路径的 QML 侧契约：页面重建后仍是新对象，旧对象不得复用。
    void reloadReplacesPageObject()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile page(dir.filePath("Page.qml"));
        QVERIFY(page.open(QIODevice::WriteOnly));
        page.write("import QtQuick\nRectangle { property var hostTheme: ({}) ; implicitHeight: 60; width: 200 }\n");
        page.close();

        ModulePageHost host;
        QObject model;
        QVERIFY(host.load(QUrl::fromLocalFile(dir.filePath("Page.qml")), &model, {}));
        QObject *first = host.page();
        QVERIFY(first);
        // 在旧页面上打标记；重新加载后这个标记必须消失。
        // 不能比较裸指针：delete 后新对象可能复用同一地址。
        first->setProperty("reloadProbe", QStringLiteral("stale"));
        QCOMPARE(first->property("reloadProbe").toString(), QStringLiteral("stale"));

        QVERIFY(host.load(QUrl::fromLocalFile(dir.filePath("Page.qml")), &model, {}));
        QObject *second = host.page();
        QVERIFY(second);
        QVERIFY2(second->property("reloadProbe").toString().isEmpty(),
                 "reload must not reuse the previous page's state");
    }


    // §8.4：模块页不得 import 能访问文件/网络/设置的模块。
    void dangerousImportsAreNotAllowed()
    {
        const QStringList allowed = ModulePageHost::allowedImports();
        // 明确禁止的几类。
        for (const char *forbidden : {"Qt.labs.platform", "Qt.labs.settings",
                                      "QtQuick.LocalStorage", "QtWebView",
                                      "QtWebEngine", "Qt.labs.folderlistmodel"}) {
            QVERIFY2(!allowed.contains(QLatin1String(forbidden)),
                     qPrintable(QStringLiteral("must not allow %1").arg(QLatin1String(forbidden))));
        }
        // 纯 UI 模块必须允许。
        QVERIFY(allowed.contains(QStringLiteral("QtQuick")));
        QVERIFY(allowed.contains(QStringLiteral("QtQuick.Controls")));
    }

    // 用 Qt.labs.settings 的页面必须加载失败，而不是"加载成功但越权"。
    void pageImportingSettingsFailsToLoad()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile page(dir.filePath("Leak.qml"));
        QVERIFY(page.open(QIODevice::WriteOnly));
        page.write("import QtQuick\nimport Qt.labs.settings\n"
                   "Rectangle { Settings { category: \"host\" } }\n");
        page.close();

        ModulePageHost host;
        QObject model;
        const bool loaded = host.load(QUrl::fromLocalFile(dir.filePath("Leak.qml")), &model, {});
        QVERIFY2(!loaded, "a page importing Qt.labs.settings must not load");
        QVERIFY(!host.hasPage());
        QVERIFY(!host.lastError().isEmpty());
    }

    // 回归：注入项不得被 QML/QtQuick 的同名属性遮蔽。
    // `data` 是 QQuickItem 的自带属性（子项列表），曾经用它做数据接口名，
    // 结果模块页调到的永远是子项列表，appendSample/historySeries 全部失效。
    void moduleDataApiIsNotShadowedByItemData()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile page(dir.filePath("Api.qml"));
        QVERIFY(page.open(QIODevice::WriteOnly));
        page.write(R"(
import QtQuick
Item {
    property bool apiVisible: typeof moduleData !== "undefined" && moduleData !== null
    property string apiScope: apiVisible ? moduleData.scope : ""
}
)");
        page.close();

        ModulePageHost host;
        ModuleDataApi api(82, QStringLiteral("fence-slot0"));
        host.setModuleDataApi(&api);
        QObject model;
        QVERIFY2(host.load(QUrl::fromLocalFile(dir.filePath("Api.qml")), &model, {}),
                 qPrintable(host.lastError()));
        QCOMPARE(host.page()->property("apiVisible").toBool(), true);
        QCOMPARE(host.page()->property("apiScope").toString(), api.scope());
    }

    // 回归：v16 发现 factory 只赋值不调用，生产路径 appData/appAdvice 永不注册。
    void dataApiFactoryIsUsedOnLoad()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile page(dir.filePath("Factory.qml"));
        QVERIFY(page.open(QIODevice::WriteOnly));
        page.write(R"(
import QtQuick
Item {
    property bool apiVisible: typeof appData !== "undefined" && appData !== null
    property string apiScope: apiVisible ? appData.scope : ""
}
)");
        page.close();

        ModulePageHost host;
        ModuleDataApi api(82, QStringLiteral("fence-slot0"));
        int calls = 0;
        host.setDataApiFactory([&](const QString &instance) -> QObject * {
            ++calls;
            if (instance == QLatin1String("fence-slot0")) return &api;
            return nullptr;
        });
        host.setNetworkInstance(QStringLiteral("fence-slot0"));
        QObject model;
        QVERIFY2(host.load(QUrl::fromLocalFile(dir.filePath("Factory.qml")), &model, {}),
                 qPrintable(host.lastError()));
        QCOMPARE(calls, 1);
        QCOMPARE(host.page()->property("apiVisible").toBool(), true);
        QCOMPARE(host.page()->property("apiScope").toString(), api.scope());
    }

    // 回归：SessionModel 更新必须真的驱动模块页绑定。
    // 曾经因页面声明同名属性遮蔽 context property，页面永远拿到 null。
    void sessionModelUpdateReachesPageBinding()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile page(dir.filePath("Live.qml"));
        QVERIFY(page.open(QIODevice::WriteOnly));
        page.write(R"(
import QtQuick
Item {
    readonly property var latest: sessionModel ? sessionModel.data : ({})
    property bool gotSample: latest.armed === true
    property int triggerCount: latest.trigger_count === undefined ? -1 : Number(latest.trigger_count)
}
)");
        page.close();

        ModulePageHost host;
        SessionModel model;
        QVERIFY(host.load(QUrl::fromLocalFile(dir.filePath("Live.qml")), &model, {}));
        QCOMPARE(host.page()->property("gotSample").toBool(), false);

        model.update({{"armed", true}, {"trigger_count", 3}});
        QTRY_COMPARE(host.page()->property("gotSample").toBool(), true);
        QCOMPARE(host.page()->property("triggerCount").toInt(), 3);
    }

    // 回归：容器尺寸变化时页面必须持续跟随。
    // 只取一次快照的话，容器初始 0 宽会让页面永远停在 0 宽。
    void pageFollowsContainerResize()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile page(dir.filePath("Size.qml"));
        QVERIFY(page.open(QIODevice::WriteOnly));
        page.write("import QtQuick\nRectangle { color: \"#000000\" }\n");
        page.close();

        QQuickWindow window;
        window.resize(800, 600);
        auto *container = new QQuickItem(window.contentItem());
        container->setWidth(0);
        container->setHeight(0);

        ModulePageHost host;
        host.setContainer(container);
        QObject model;
        QVERIFY(host.load(QUrl::fromLocalFile(dir.filePath("Size.qml")), &model, {}));
        host.setContainer(container);
        auto *item = qobject_cast<QQuickItem *>(host.page());
        QVERIFY(item);

        container->setWidth(640);
        container->setHeight(480);
        QTRY_COMPARE(item->width(), 640.0);
        QCOMPARE(item->height(), 480.0);
    }

    void appNetworkAndFilesAreInjectedWithDefaultDeny()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile page(dir.filePath("AppApi.qml"));
        QVERIFY(page.open(QIODevice::WriteOnly));
        page.write(R"(
import QtQuick
Item {
    property bool hasNetwork: typeof appNetwork !== "undefined"
    property bool networkAllowed: hasNetwork && appNetwork.allowed
    property bool hasFiles: typeof appFiles !== "undefined"
    property bool fileAllowed: hasFiles && appFiles.allowed
    property bool attachments: hasFiles && appFiles.attachments
    property string appRoot: hasFiles ? appFiles.appRoot : ""
}
)");
        page.close();
        QObject model;

        {
            ModulePageHost host;
            QVERIFY(host.load(QUrl::fromLocalFile(dir.filePath("AppApi.qml")), &model, {}));
            QCOMPARE(host.page()->property("hasNetwork").toBool(), true);
            QCOMPARE(host.page()->property("networkAllowed").toBool(), false);
            QCOMPARE(host.page()->property("hasFiles").toBool(), true);
            QCOMPARE(host.page()->property("fileAllowed").toBool(), false);
        }

        NetworkGate gate;
        gate.setModuleNetworkAllowed(QStringLiteral("app-api-inst"), true);
        gate.setModuleFileAllowed(QStringLiteral("app-api-inst"), true);
        ModulePageHost host;
        host.setNetworkGate(&gate);
        host.setNetworkInstance(QStringLiteral("app-api-inst"));
        host.setPackageId(QStringLiteral("example.device"));
        QVERIFY2(host.load(QUrl::fromLocalFile(dir.filePath("AppApi.qml")), &model, {}),
                 qPrintable(host.lastError()));
        QCOMPARE(host.page()->property("networkAllowed").toBool(), true);
        QCOMPARE(host.page()->property("fileAllowed").toBool(), true);
        QCOMPARE(host.page()->property("attachments").toBool(), false);
        QVERIFY(!host.page()->property("appRoot").toString().isEmpty());
        // 方案 §4.4：data_schema 声明 attachments 后才放开附件目录。
        host.setAttachments(true);
        QVERIFY2(host.load(QUrl::fromLocalFile(dir.filePath("AppApi.qml")), &model, {}),
                 qPrintable(host.lastError()));
        QCOMPARE(host.page()->property("attachments").toBool(), true);
    }

};

QTEST_MAIN(ModulePageHostTest)
#include "module_page_host_test.moc"
