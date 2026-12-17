// D 写：设备配对授权页的渲染回归。
//
// 背景：配对界面搬进「设置 → 设备与模块」后，这两条约定仍要守着
// （历史用例从 AdminPairingPage.qml / ModuleAuthPanel.qml 迁到这里）：
// 原先 AdminPairingPage.qml 的「已配对桥板 / 已绑定卡片」两个 Repeater 用的是
// ListModel，但 delegate 声明了 `required property var modelData`。ListModel
// 只提供具名 role（bridgeId / fingerprint / label），不提供 modelData，于是
// delegate 初始化失败，整行渲染不出来。运行时表现是：
//     AdminPairingPage.qml:95: QML Component: Cannot create delegate
//     AdminPairingPage.qml:96: Required property modelData was not initialized
// 症状：信任库里明明有桥板，界面却是空白（"还没有配对任何桥板"也被 count>0 隐藏）。
//
// 本用例断言"信任库里有记录，页面就必须出现该桥板"，因此**在缺陷修好前会失败**。
// 修复方向二选一：delegate 改用 `required property string bridgeId` 等具名 role，
// 或者把模型换成 JS 数组（QVariantList）保留 modelData。
//
// 2026-12 起配对界面并入「设置 → 设备与模块」，用例改为加载新页面。

#include <QtTest>
#include <QDateTime>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QVariantList>
#include <QVariantMap>

#include "ui/TerminalUi.h"

namespace {

// 最小 securityService 桩：只实现页面用到的只读接口。
class StubSecurityService : public QObject {
    Q_OBJECT
public:
    QVariantList bridges;
    Q_INVOKABLE QVariantList trustedBridges() const { return bridges; }
    Q_INVOKABLE QVariantList boundCards() const { return {}; }
    Q_INVOKABLE QVariantList recentAudit(int) const { return {}; }
    Q_INVOKABLE bool healthy() const { return true; }
    Q_INVOKABLE bool revokeBridge(const QString &) { return true; }
    Q_INVOKABLE bool revokeCard(const QString &) { return true; }
    Q_INVOKABLE int revokeAllCards() { return 0; }
    Q_INVOKABLE int cardBindingRemainingMs() const { return 0; }
    Q_INVOKABLE bool openCardBindingWindow() { return true; }
    Q_INVOKABLE void closeCardBindingWindow() {}

    // 数据与读数（UserSecurityPage 新增区块）。
    QVariantList readingList;
    Q_INVOKABLE QVariantList readings(int) const { return readingList; }
    Q_INVOKABLE bool addManualReading(double value, const QString &unit, const QString &)
    {
        QVariantMap row;
        row.insert("receivedAtMs", QDateTime::currentMSecsSinceEpoch());
        row.insert("value", value);
        row.insert("unit", unit);
        row.insert("hasValue", true);
        row.insert("source", QStringLiteral("user.entry"));
        readingList.prepend(row);
        return true;
    }
    Q_INVOKABLE bool createBackup(const QString &, const QString &) { return true; }
    Q_INVOKABLE bool restoreBackup(const QString &, const QString &) { return true; }
    Q_INVOKABLE bool startBackup(const QString &, const QString &) { return true; }
    Q_INVOKABLE bool startRestore(const QString &, const QString &) { return true; }
    Q_INVOKABLE void cancelBackup() {}
    Q_INVOKABLE int backupVersion(const QString &) const { return 3; }
    Q_INVOKABLE bool purgeOwnData() { return true; }
    Q_INVOKABLE bool exportEncrypted(const QString &, const QString &) { return true; }
    Q_PROPERTY(QString lastMessage READ lastMessage CONSTANT)
    Q_PROPERTY(bool backupBusy READ backupBusy NOTIFY changed)
    Q_PROPERTY(int backupProgress READ backupProgress NOTIFY changed)
    Q_PROPERTY(QString backupStage READ backupStage NOTIFY changed)
    Q_PROPERTY(QString lastBackupError READ lastBackupError NOTIFY changed)
    QString lastMessage() const { return {}; }
    bool backupBusy() const { return false; }
    int backupProgress() const { return 0; }
    QString backupStage() const { return {}; }
    QString lastBackupError() const { return {}; }
signals:
    void changed();
    void backupFinished(bool ok, int version, int historyCount, int recordCount, bool restore);
};

// SecurityStatus 桩：只提供 UserSecurityPage 用到的只读字段。
class StubSecurityStatus : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList trustRecords READ trustRecords NOTIFY trustChanged)
    Q_PROPERTY(bool trustStoreHealthy READ trustStoreHealthy NOTIFY trustChanged)
    Q_PROPERTY(QString trustStorePath READ trustStorePath CONSTANT)
    Q_PROPERTY(QString identityFingerprint READ identityFingerprint NOTIFY identityChanged)
    Q_PROPERTY(QString identityState READ identityState NOTIFY identityChanged)
    Q_PROPERTY(bool uidKeyReady READ uidKeyReady NOTIFY uidKeyChanged)
public:
    QVariantList records;
    QVariantList trustRecords() const { return records; }
    bool trustStoreHealthy() const { return true; }
    QString trustStorePath() const { return QStringLiteral("/tmp/trust.json"); }
    QString identityFingerprint() const { return QStringLiteral("0123456789abcdef"); }
    QString identityState() const { return QStringLiteral("ready"); }
    bool uidKeyReady() const { return true; }
    Q_INVOKABLE QVariantList slotSnapshot() const
    {
        QVariantMap bound;
        bound.insert("slot", 0);
        bound.insert("bound", true);
        bound.insert("deviceId", QStringLiteral("dev-a"));
        bound.insert("generation", QStringLiteral("gen1"));
        QVariantMap free;
        free.insert("slot", 1);
        free.insert("bound", false);
        QVariantList out;
        out.append(bound);
        out.append(free);
        return out;
    }
    Q_INVOKABLE QVariantMap slotStats() const
    {
        QVariantMap m;
        m.insert("accepted", 3);
        m.insert("rejected", 1);
        m.insert("lastRejection", QStringLiteral("StaleGeneration"));
        return m;
    }
    Q_INVOKABLE void refresh() {}
signals:
    void trustChanged();
    void identityChanged();
    void uidKeyChanged();
};

class StubSessionManager : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool isAdmin READ isAdmin CONSTANT)
    Q_PROPERTY(bool loggedIn READ loggedIn CONSTANT)
    Q_PROPERTY(QString activeUserId READ activeUserId CONSTANT)
    Q_PROPERTY(QString activeDisplayName READ activeDisplayName CONSTANT)
    Q_PROPERTY(QString ownAvatarSource READ ownAvatarSource CONSTANT)
    Q_PROPERTY(QVariantList users READ users CONSTANT)
    Q_PROPERTY(QString message READ message CONSTANT)
public:
    QVariantList userList;
    QString createResult = QStringLiteral("recovery-code-1");
    bool createOk = true;
    bool admin = true;
    bool isAdmin() const { return admin; }
    bool loggedIn() const { return true; }
    QString activeUserId() const { return QStringLiteral("u-1"); }
    QString activeDisplayName() const { return QStringLiteral("验收员"); }
    QString ownAvatarSource() const { return {}; }
    QVariantList users() const { return userList; }
    QString message() const { return {}; }
    Q_INVOKABLE QVariantMap createUser(const QString &name, const QString &, bool isAdmin)
    {
        if (!createOk) return {};
        QVariantMap out;
        out.insert("userId", QStringLiteral("u-new"));
        out.insert("recoveryCode", createResult);
        userList.append(QVariantMap{{"userId", "u-new"}, {"displayName", name}, {"admin", isAdmin}});
        emit usersChanged();
        return out;
    }
    Q_INVOKABLE bool changeOwnPin(const QString &, const QString &) { return true; }
    Q_INVOKABLE bool verifyPin(const QString &) { return true; }
    // 真实 SessionManager 的清空数据重验已改成异步（KdfClient + pinReauthFinished，
    // 不再同步冻 1–6 s）。桩必须提供同名入口与信号，否则 UserSecurityPage 里的
    // `sessionManager.verifyPinAsync(...)` 是一次静默失败，界面永远停在「清空中」。
    Q_INVOKABLE void verifyPinAsync(const QString &)
    {
        // 用排队投递模拟异步：调用点返回后结果才到，和真实链路的事件序一致。
        QMetaObject::invokeMethod(this, [this] { emit pinReauthFinished(true, QString()); },
                                  Qt::QueuedConnection);
    }
signals:
    void usersChanged();
    void changed();
    void pinReauthFinished(bool ok, const QString &error);
};

// 模块认证面板用的桩：connectionManager + 能力接口。
class StubConnectionManager : public QObject {
    Q_OBJECT
    // 与真实 ConnectionManager 一致：cards 必须带 NOTIFY，否则 QML 会把它
    // 当常量缓存，绑定拿不到新值。
    Q_PROPERTY(QVariantList cards READ cards NOTIFY cardsChanged)
public:
    QVariantList cardList;
    QVariantList cards() const { return cardList; }
    // 与真实 ConnectionManager 对齐：ModuleAuthPanel 现在把状态文案交给 C++，
    // 桩必须提供同名可调用方法，否则 QML 调用失败会让整个 refresh 抛异常。
    Q_INVOKABLE QString stateLabel(const QString &state) const
    {
        if (state == QStringLiteral("ready")) return QStringLiteral("已连接");
        if (state == QStringLiteral("awaiting_trust")) return QStringLiteral("等待确认权限");
        if (state == QStringLiteral("error")) return QStringLiteral("连接失败");
        if (state == QStringLiteral("data_lost")) return QStringLiteral("正在重连");
        if (state == QStringLiteral("contact_detached")) return QStringLiteral("无线已连接，触点已断开");
        return QStringLiteral("连接中");
    }
signals:
    void cardsChanged();
};

class StubCapabilityService : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString lastMessage READ lastMessage CONSTANT)
public:
    QVariantList requested;
    Q_INVOKABLE QVariantList requestedCapabilities(int) { return requested; }
    Q_INVOKABLE bool grantCapability(const QString &, int, const QString &) { return true; }
    Q_INVOKABLE bool revokeCapability(const QString &, int, const QString &) { return true; }
    Q_INVOKABLE QVariantList trustedBridges() const { return {}; }
    Q_INVOKABLE QVariantList boundCards() const { return {}; }
    Q_INVOKABLE QVariantList recentAudit(int) const { return {}; }
    Q_INVOKABLE bool revokeBridge(const QString &) { return true; }
    Q_INVOKABLE bool revokeCard(const QString &) { return true; }
    Q_INVOKABLE int revokeAllCards() { return 0; }
    Q_INVOKABLE int cardBindingRemainingMs() const { return 0; }
    Q_INVOKABLE bool openCardBindingWindow() { return true; }
    Q_INVOKABLE void closeCardBindingWindow() {}
    QString lastMessage() const { return {}; }
signals:
    void changed();
};

// 设备绑定 QML 门面桩：设置页只用只读列表与解绑/撤销动作。
class StubDeviceBindingUi : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList boundDevices READ boundDevices NOTIFY changed)
    Q_PROPERTY(QVariantList pendingBindingRequests READ pendingBindingRequests NOTIFY changed)
    Q_PROPERTY(QString lastActionError READ lastActionError NOTIFY changed)
    Q_PROPERTY(QString lastActionMessage READ lastActionMessage NOTIFY changed)
public:
    QVariantList devices;
    QVariantList requests;
    QString lastError;
    QString lastMessage;
    QStringList unbindCalls;
    QStringList revokeCalls;

    QVariantList boundDevices() const { return devices; }
    QVariantList pendingBindingRequests() const { return requests; }
    QString lastActionError() const { return lastError; }
    QString lastActionMessage() const { return lastMessage; }
    Q_INVOKABLE void refresh() {}
    Q_INVOKABLE void setDeviceAutoConnect(const QString &, bool) {}
    Q_INVOKABLE void unbindDevice(const QString &deviceUid)
    {
        unbindCalls.append(deviceUid);
        lastError.clear();
        lastMessage = QStringLiteral("已解除绑定；已批准用户需重新申请后才能使用");
        emit changed();
    }
    Q_INVOKABLE void rejectBindingRequest(const QString &requestId)
    {
        revokeCalls.append(requestId);
        lastError.clear();
        lastMessage = QStringLiteral("已撤销该用户的设备授权");
        emit changed();
    }

signals:
    void changed();
};

QString I18nLike(const QString &text) { return text; }

QQuickItem *findItemByObjectName(QQuickItem *root, const QString &name)
{
    if (!root) return nullptr;
    if (root->objectName() == name) return root;
    for (QQuickItem *child : root->childItems())
        if (QQuickItem *found = findItemByObjectName(child, name)) return found;
    return nullptr;
}

void collectTexts(QQuickItem *root, QStringList *out)
{
    if (!root) return;
    const QVariant text = root->property("text");
    if (text.isValid() && !text.toString().isEmpty()) out->append(text.toString());
    for (QQuickItem *child : root->childItems()) collectTexts(child, out);
}

} // namespace

class PairingUiTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QQuickStyle::setStyle(QStringLiteral("Material"));
        initializeTerminalUi();
    }

    void trustedBridgeRendersInDeviceModulePage()
    {
        StubSecurityService service;
        QVariantMap bridge;
        bridge.insert(QStringLiteral("bridgeId"), QStringLiteral("bridge-01"));
        bridge.insert(QStringLiteral("fingerprint"), QStringLiteral("bf1c990de882b0e3"));
        service.bridges.append(bridge);

        StubSessionManager session;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("securityService"), &service);
        engine.rootContext()->setContextProperty(QStringLiteral("sessionManager"), &session);

        QQmlComponent component(&engine,
                                QUrl(QStringLiteral("qrc:/qt/qml/OrangePiTerminal/DeviceModuleSettingsPage.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.createWithInitialProperties(
            {{QStringLiteral("width"), 1024}}));
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);

        QQuickWindow window;
        window.resize(1024, 800);
        page->setParentItem(window.contentItem());
        page->setWidth(1024);
        window.show();
        QTest::qWait(200);

        // 桥板清单在「配对」段（第 1 段）。
        page->setProperty("currentIndex", 1);
        QTest::qWait(300);

        QStringList texts;
        collectTexts(page, &texts);
        QVERIFY2(texts.join(QStringLiteral(" | ")).contains(QStringLiteral("bridge-01")),
                 qPrintable(QStringLiteral("已配对桥板没有渲染出来，当前文本：") +
                            texts.join(QStringLiteral(" | "))));
    }

    void userPageShowsUsersAndRecoveryCode()
    {
        StubSessionManager session;
        session.userList.append(QVariantMap{{"userId", "u-1"}, {"displayName", QStringLiteral("验收员")}, {"admin", true}});

        QQmlEngine engine;
        engine.rootContext()->setContextProperty("sessionManager", &session);
        QQmlComponent component(&engine,
                                QUrl(QStringLiteral("qrc:/qt/qml/OrangePiTerminal/UserSecurityPage.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.createWithInitialProperties({{QStringLiteral("width"), 1024}}));
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);

        QQuickWindow window;
        window.resize(1024, 700);
        page->setParentItem(window.contentItem());
        page->setWidth(1024);
        window.show();
        QTest::qWait(200);

        QStringList texts;
        collectTexts(page, &texts);
        const QString joined = texts.join(QStringLiteral(" | "));
        QVERIFY2(joined.contains(QStringLiteral("验收员")), qPrintable(joined));
        // 2026-11-01 改版：入口改成「添加用户」按钮，表单默认收起。
        QVERIFY2(joined.contains(I18nLike(QStringLiteral("添加用户"))), qPrintable(joined));
        // 新入口：管理员账户管理 + 危险区删号。
        QVERIFY2(joined.contains(I18nLike(QStringLiteral("账户管理"))), qPrintable(joined));
        QVERIFY2(joined.contains(I18nLike(QStringLiteral("删除我的账户"))), qPrintable(joined));
        auto *managerButton = findItemByObjectName(page, QStringLiteral("accountManagerButton"));
        QVERIFY(managerButton && managerButton->isVisible());
        auto *deleteButton = findItemByObjectName(page, QStringLiteral("deleteOwnAccountButton"));
        QVERIFY(deleteButton);
        // 2026-11-01 起最后一名管理员也能自删：按钮保持可用，删完回首次开机向导。
        QVERIFY(deleteButton->property("enabled").toBool());
        QVERIFY2(joined.contains(QStringLiteral("最后一名管理员")), qPrintable(joined));

        // 恢复码弹窗：创建后必须出现且只显示一次。先填显示名，否则会被校验挡住。
        if (auto *nameField = findItemByObjectName(page, QStringLiteral("newUserName")))
            nameField->setProperty("text", QStringLiteral("新同事"));
        QVERIFY(QMetaObject::invokeMethod(page, "createUser"));
        QTest::qWait(150);
        // Popup 的内容不在 childItems 里，按页面属性 + 弹窗可见性断言。
        QCOMPARE(page->property("recoveryCode").toString(), QStringLiteral("recovery-code-1"));
        auto *dialog = page->findChild<QObject *>(QStringLiteral("recoveryCodeDialog"));
        QVERIFY2(dialog && dialog->property("visible").toBool(), "recovery dialog should be visible");
        // 2026-12-17 实机回归：弹窗高度曾绑定 contentItem.height，而 Loader 首次激活时
        // 内容尚未加载，该绑定先得到 0 —— 弹窗被压成一条约 20px 的细横条，modal
        // 遮罩却仍拦住整页，创建用户后无法继续操作、也看不到恢复码。
        // 断言弹窗有可正文内容的最小高度（1024×700 测试窗口下为 420）。
        QVERIFY2(dialog->property("height").toReal() > 200,
                 qPrintable(QStringLiteral("recovery dialog collapsed: height=%1")
                                .arg(dialog->property("height").toReal())));
        window.grabWindow().save(QStringLiteral("/tmp/ui-user-security.png"));
    }

    // 用户与权限的输入框：点击才请求键盘；焦点自动回到输入框不能触发。
    // 背景：原来用 onActiveFocusChanged 请求键盘，键盘收起时 Qt 会把焦点
    // 还给输入框，焦点变化又请求弹出，表现为"键盘关不上、循环开启"。
    void userPageFieldRequestsKeyboardOnTapOnly()
    {
        StubSessionManager session;
        session.userList.append(QVariantMap{{"userId", "u-1"},
                                            {"displayName", QStringLiteral("验收员")},
                                            {"admin", true}});

        QQmlEngine engine;
        engine.rootContext()->setContextProperty("sessionManager", &session);
        QQmlComponent component(&engine,
                                QUrl(QStringLiteral("qrc:/qt/qml/OrangePiTerminal/UserSecurityPage.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.createWithInitialProperties(
            {{QStringLiteral("width"), 1024}}));
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);

        QQuickWindow window;
        // 页面默认不分区（section=-1）时五组一起排，窗口开高一点让字段都在视口内。
        // resize 必须在 show() 之后再调一次：show 之前设的尺寸会被窗口系统改回屏幕上限。
        page->setParentItem(window.contentItem());
        page->setWidth(1024);
        window.show();
        window.resize(1024, 3600);
        QTest::qWait(250);

        QSignalSpy keySpy(page, SIGNAL(keyboardRequested()));
        // 添加用户表单默认收起，先展开再点输入框。
        page->setProperty("addUserOpen", true);
        QTest::qWait(150);
        auto *field = findItemByObjectName(page, QStringLiteral("newUserName"));
        QVERIFY2(field, "newUserName field missing");
        QVERIFY(field->isVisible());

        const QPoint center =
            field->mapToScene(QPointF(field->width() / 2, field->height() / 2)).toPoint();
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, center);
        QTRY_COMPARE_WITH_TIMEOUT(keySpy.count(), 1, 2000);

        // 模拟键盘收起后焦点回到输入框：不能再发一次 keyboardRequested。
        auto *other = findItemByObjectName(page, QStringLiteral("newUserPin"));
        QVERIFY(other);
        other->forceActiveFocus();
        QTest::qWait(80);
        field->forceActiveFocus();
        QTest::qWait(120);
        QCOMPARE(keySpy.count(), 1);
    }

    void deviceModulePageShowsModulesAndCapabilities()
    {
        StubConnectionManager connection;
        StubCapabilityService caps;
        StubSessionManager session;

        QQmlEngine engine;
        engine.rootContext()->setContextProperty("connectionManager", &connection);
        engine.rootContext()->setContextProperty("securityService", &caps);
        engine.rootContext()->setContextProperty("sessionManager", &session);
        QQmlComponent component(&engine,
                                QUrl(QStringLiteral("qrc:/qt/qml/OrangePiTerminal/DeviceModuleSettingsPage.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.createWithInitialProperties({{QStringLiteral("width"), 1024}}));
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);

        QQuickWindow window;
        window.resize(1024, 500);
        page->setParentItem(window.contentItem());
        page->setWidth(1024);
        window.show();
        QTest::qWait(200);

        QStringList texts;
        collectTexts(page, &texts);
        const QString joined = texts.join(QStringLiteral(" | "));
        // 无模块时必须给出确定的状态，而不是空白（文案随「连接管理并入设置」改了）。
        QVERIFY2(joined.contains(QStringLiteral("当前无模块连接")), qPrintable(joined));

        connection.cardList.append(QVariantMap{{"title", QStringLiteral("啸天红外围界")},
                                               {"moduleId", 82}, {"state", "ready"}, {"ready", true}});
        caps.requested.append(QVariantMap{{"capability", "sensor.read"}, {"requested", true}, {"granted", false}});
        emit connection.cardsChanged();
        emit caps.changed();
        QTest::qWait(200);

        QStringList withCard;
        collectTexts(page, &withCard);
        const QString cardText = withCard.join(QStringLiteral(" | "));
        QVERIFY2(cardText.contains(QStringLiteral("啸天红外围界")), qPrintable(cardText));
        QVERIFY2(cardText.contains(QStringLiteral("sensor.read")), qPrintable(cardText));
        window.grabWindow().save(QStringLiteral("/tmp/ui-device-module.png"));
    }

    // D 写：数据导出的界面契约（路径/密码/按钮都在且可见，校验先于后端调用）。
    // v2.3：导出/备份/恢复/清空已从「用户」分类搬到新的「数据」分类，
    // 控件现在住在 DataUserSection.qml；断言内容不变，只换被测页面。
    void userPageShowsExportSection()
    {
        StubSessionManager session;
        session.userList.append(QVariantMap{{"userId", "u-1"}, {"displayName", QStringLiteral("验收员")}, {"admin", true}});

        QQmlEngine engine;
        engine.rootContext()->setContextProperty("sessionManager", &session);
        QQmlComponent component(&engine,
                                QUrl(QStringLiteral("qrc:/qt/qml/OrangePiTerminal/DataUserSection.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.createWithInitialProperties({{QStringLiteral("width"), 1024}}));
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);

        QQuickWindow window;
        window.resize(1024, 700);
        page->setParentItem(window.contentItem());
        page->setWidth(1024);
        window.show();
        QTest::qWait(200);

        // 2026-12 起导出参数收进弹窗：入口按钮常驻，U 盘选择 / 密码在弹窗内。
        auto *entry = findItemByObjectName(page, QStringLiteral("exportDatabaseButton"));
        QVERIFY2(entry, "导出入口按钮缺失");
        QVERIFY(entry->isVisible());

        auto *dialog = page->findChild<QObject *>(QStringLiteral("exportDialog"));
        QVERIFY2(dialog, "导出弹窗缺失");
        dialog->setProperty("visible", true);
        QTest::qWait(150);

        // 弹窗内容挂在 Overlay 上，不在页面的 childItems 里，从窗口根节点找。
        auto *picker = findItemByObjectName(window.contentItem(), QStringLiteral("exportDevicePicker"));
        auto *password = findItemByObjectName(window.contentItem(), QStringLiteral("exportPassword"));
        QVERIFY2(picker && password, "导出弹窗控件缺失：U 盘选择 / 密码");
        // 2026-12 起：没插 U 盘时弹窗只留空盘提示，U 盘选择与密码都收起来。
        QVERIFY2(!picker->isVisible(), "没插 U 盘时不应显示 U 盘选择器");
        QVERIFY2(!password->isVisible(), "没插 U 盘时不应显示密码框");
        QStringList dialogTexts;
        collectTexts(window.contentItem(), &dialogTexts);
        QVERIFY2(dialogTexts.join(QStringLiteral(" | ")).contains(I18nLike(QStringLiteral("没有检测到 U 盘"))),
                 qPrintable(dialogTexts.join(QStringLiteral(" | "))));
        // 没有插 U 盘时「开始导出」必须是禁用的，不能让人点了个空路径。
        auto *start = findItemByObjectName(window.contentItem(), QStringLiteral("exportStartButton"));
        QVERIFY2(start, "导出执行按钮缺失");
        QVERIFY(!start->property("enabled").toBool());

        // 空密码点导出：必须被界面校验挡住，此时不应触碰 securityService。
        QVERIFY(QMetaObject::invokeMethod(page, "exportDatabase"));
        QCOMPARE(page->property("message").toString(), I18nLike(QStringLiteral("导出密码至少 8 位")));
        window.grabWindow().save(QStringLiteral("/tmp/ui-export-section.png"));
    }

    // 数据备份 / 读数 / 安全状态三块必须在页面上真实渲染，且校验先于后端调用。
    // v2.3：同上，备份/恢复/清空入口现在在 DataUserSection。
    void userPageShowsBackupReadingsAndSecurity()
    {
        StubSecurityService service;
        StubSecurityStatus status;
        StubSessionManager session;
        session.userList.append(QVariantMap{{"userId", "u-1"}, {"displayName", QStringLiteral("验收员")}, {"admin", true}});
        QVariantMap record;
        record.insert("bridgeId", QStringLiteral("bridge-01"));
        record.insert("fingerprintHex", QStringLiteral("bf1c990de882b0e3"));
        status.records.append(record);

        QQmlEngine engine;
        engine.rootContext()->setContextProperty("securityService", &service);
        engine.rootContext()->setContextProperty("securityStatus", &status);
        engine.rootContext()->setContextProperty("sessionManager", &session);
        QQmlComponent component(&engine,
                                QUrl(QStringLiteral("qrc:/qt/qml/OrangePiTerminal/DataUserSection.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.createWithInitialProperties({{QStringLiteral("width"), 1024}}));
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);

        QQuickWindow window;
        window.resize(1024, 1400);
        page->setParentItem(window.contentItem());
        page->setWidth(1024);
        window.show();
        QTest::qWait(250);

        // 常驻入口按钮仍然要在页面上。
        // 「刷新安全状态」已随信任库/槽位搬到「设置 → 设备与模块 → 诊断」，
        // 用户页的高级段只剩本机身份三行，不再断言那个按钮。
        for (const char *name : {"createBackupButton", "restoreBackupButton",
                                 "purgeDataButton"}) {
            auto *item = findItemByObjectName(page, QString::fromLatin1(name));
            QVERIFY2(item, name);
            QVERIFY2(item->isVisible(), name);
        }
        // 弹窗里的参数控件：先把弹窗打开，未打开的 Popup 其 contentItem 不挂在任何 item 树上。
        for (const char *dlg : {"backupDialog", "restoreDialog", "purgeConfirmDialog"}) {
            auto *d = page->findChild<QObject *>(QString::fromLatin1(dlg));
            QVERIFY2(d, dlg);
            d->setProperty("visible", true);
        }
        QTest::qWait(200);
        // Popup 的 contentItem 的 QObject 父级挂在 Popup 自己身上，不是窗口根节点，
        // 所以按弹窗逐个 findChild。
        auto findInDialogs = [page](const char *name) -> QObject * {
            for (const char *dlg : {"backupDialog", "restoreDialog", "purgeConfirmDialog"}) {
                if (auto *d = page->findChild<QObject *>(QString::fromLatin1(dlg)))
                    if (auto *o = d->findChild<QObject *>(QString::fromLatin1(name))) return o;
            }
            return nullptr;
        };
        for (const char *name : {"backupDevicePicker", "backupPassword",
                                 "restoreDevicePicker", "purgePin"}) {
            QVERIFY2(findInDialogs(name), name);
        }

        // 血压计（手工读数）暂时不做：界面元素必须**还在**（代码保留在项目内），
        // 但不可见。等恢复时把 UserSecurityPage 里那个 ColumnLayout 的 visible 改回 true，
        // 并把下面这段改回"可见"断言即可。
        for (const char *name : {"readingValue", "addReadingButton", "refreshReadingsButton"}) {
            auto *item = findItemByObjectName(page, QString::fromLatin1(name));
            QVERIFY2(item, name);
            QVERIFY2(!item->isVisible(), "health readings must stay hidden for now");
        }

        QStringList texts;
        collectTexts(page, &texts);
        const QString joined = texts.join(QStringLiteral(" | "));
        // 2026-11-01 改版：页内不再重复「数据与备份」标题，主标题已经是「数据」。
        QVERIFY2(joined.contains(I18nLike(QStringLiteral("导出数据库"))), qPrintable(joined));
        // v2.3：本机身份三行留在「用户 → 高级」，本测试改为加载 DataUserSection
        // （数据分类的用户数据段），那三行不再出现在这里——断言随之移除，
        // 由 userPageShowsAdvancedIdentity 一类的用户页用例覆盖。

        // 空密码备份：界面先拦，不能触碰后端。
        QVERIFY(QMetaObject::invokeMethod(page, "createBackup"));
        QCOMPARE(page->property("message").toString(), I18nLike(QStringLiteral("备份密码至少 8 位")));

        // 手工读数：填 128 → 保存 → 列表出现一条 user.entry。
        if (auto *value = findItemByObjectName(page, QStringLiteral("readingValue")))
            value->setProperty("text", QStringLiteral("128"));
        QVERIFY(QMetaObject::invokeMethod(page, "addReading"));
        QCOMPARE(page->property("message").toString(), QStringLiteral("已记录 128 mmHg"));
        QCOMPARE(page->property("readingRows").toList().size(), 1);

        // 清空：点入口只负责打开确认弹窗（PIN 输入框在弹窗里，弹窗不开时控件
        // 还不存在——旧实现在入口预校验它，导致点了完全没反应）。
        QVERIFY(QMetaObject::invokeMethod(page, "requestPurge"));
        // Popup 的 contentItem 打开后才创建，而且挂在 Overlay 下、不在 page 的
        // childItems 里，所以从窗口根找。
        QQuickItem *purgePin = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (purgePin = findItemByObjectName(window.contentItem(), QStringLiteral("purgePin")))
                != nullptr,
            5000);
        purgePin->setProperty("text", QStringLiteral("135790"));
        QVERIFY(QMetaObject::invokeMethod(page, "confirmPurge"));
        // 重验是异步的：结果经 pinReauthFinished 回来后 message 才会变。
        QTRY_COMPARE(page->property("message").toString(), I18nLike(QStringLiteral("已清空本用户数据")));

        window.grabWindow().save(QStringLiteral("/tmp/ui-user-data-security.png"));
    }

    // 非管理员：清空入口必须不可见（后端 verifyPin 只认管理员）。
    // v2.3：同上，清空入口现在在 DataUserSection。
    // v2.3：导出/备份/清空搬走后，「本机身份」三行仍留在「用户 → 高级」。
    // 原 userPageShowsBackupReadingsAndSecurity 同时断言两处，拆分后由这里补回覆盖。
    void userPageAdvancedKeepsIdentity()
    {
        StubSecurityService service;
        StubSecurityStatus status;
        StubSessionManager session;
        session.userList.append(QVariantMap{{"userId", "u-1"}, {"displayName", QStringLiteral("验收员")}, {"admin", true}});

        QQmlEngine engine;
        engine.rootContext()->setContextProperty("securityService", &service);
        engine.rootContext()->setContextProperty("securityStatus", &status);
        engine.rootContext()->setContextProperty("sessionManager", &session);
        QQmlComponent component(&engine,
                                QUrl(QStringLiteral("qrc:/qt/qml/OrangePiTerminal/UserSecurityPage.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.createWithInitialProperties({{QStringLiteral("width"), 1024}}));
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);

        QQuickWindow window;
        window.resize(1024, 900);
        page->setParentItem(window.contentItem());
        page->setWidth(1024);
        window.show();
        QTest::qWait(200);

        // 段序：我的账户 / 安全 / 其他用户 / 高级（索引 3）。
        page->setProperty("currentIndex", 3);
        QTest::qWait(300);

        QStringList texts;
        collectTexts(page, &texts);
        const QString joined = texts.join(QStringLiteral(" | "));
        QVERIFY2(joined.contains(I18nLike(QStringLiteral("本机身份"))), qPrintable(joined));
        QVERIFY2(joined.contains(QStringLiteral("0123456789abcdef")), qPrintable(joined));
    }

    void nonAdminCannotSeePurge()
    {
        StubSecurityService service;
        StubSecurityStatus status;
        StubSessionManager session;
        session.admin = false;

        QQmlEngine engine;
        engine.rootContext()->setContextProperty("securityService", &service);
        engine.rootContext()->setContextProperty("securityStatus", &status);
        engine.rootContext()->setContextProperty("sessionManager", &session);
        QQmlComponent component(&engine,
                                QUrl(QStringLiteral("qrc:/qt/qml/OrangePiTerminal/DataUserSection.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.createWithInitialProperties({{QStringLiteral("width"), 1024}}));
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);

        QQuickWindow window;
        window.resize(1024, 1200);
        page->setParentItem(window.contentItem());
        page->setWidth(1024);
        window.show();
        QTest::qWait(200);

        auto *purge = findItemByObjectName(page, QStringLiteral("purgeDataButton"));
        QVERIFY(purge);
        QVERIFY2(!purge->isVisible(), "non-admin must not see the purge entry");
    }

    // 任务收尾弹窗必须提供「取消（标记未完成）」，不能只有完成。
    void taskFinishDialogOffersCancel()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine,
                                QUrl(QStringLiteral("qrc:/qt/qml/OrangePiTerminal/TaskFinishDialog.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QVariantList tasks;
        tasks.append(QVariantMap{{"taskId", "t1"}, {"label", QStringLiteral("任务 t1")}});
        QScopedPointer<QObject> object(component.createWithInitialProperties(
            {{QStringLiteral("width"), 640}, {QStringLiteral("tasks"), tasks}}));
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *dialog = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(dialog);

        QQuickWindow window;
        window.resize(640, 480);
        dialog->setParentItem(window.contentItem());
        dialog->setWidth(640);
        window.show();
        QTest::qWait(200);

        QVERIFY2(object->metaObject()->indexOfSignal("cancelTask(QString)") >= 0,
                 "TaskFinishDialog must expose cancelTask(taskId)");
        QStringList texts;
        collectTexts(dialog, &texts);
        const QString joined = texts.join(QStringLiteral(" | "));
        QVERIFY2(joined.contains(I18nLike(QStringLiteral("取消（标记未完成）"))), qPrintable(joined));
        QVERIFY2(joined.contains(I18nLike(QStringLiteral("全部完成"))), qPrintable(joined));
        window.grabWindow().save(QStringLiteral("/tmp/ui-task-finish.png"));
    }


    // 设置页「绑定」段：我的设备/已批准其他用户渲染，解除绑定要二次确认后调
    // deviceBindingUi.unbindDevice；已批准授权可撤销（调 rejectBindingRequest）。
    // 门控本身由 C++ 判定（device_binding_test / device_binding_qml_test 覆盖）。
    void deviceModulePageShowsBindingGrantsAndRoutesActions()
    {
        StubConnectionManager connection;
        StubCapabilityService caps;
        StubSessionManager session;
        StubDeviceBindingUi bindingUi;
        const QString uid = QStringLiteral("0123456789abcdef0123456789abcdef");
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        bindingUi.devices.append(QVariantMap{
            {QStringLiteral("deviceUid"), uid}, {QStringLiteral("moduleId"), 80},
            {QStringLiteral("moduleInstance"), QStringLiteral("inst-1")},
            {QStringLiteral("label"), QString()}, {QStringLiteral("displayName"),
                                                   QStringLiteral("智能盆栽")},
            {QStringLiteral("boundAtMs"), now - 1000}, {QStringLiteral("lastSeenMs"), now},
            {QStringLiteral("autoConnect"), true}, {QStringLiteral("recent"), true}});
        bindingUi.requests.append(QVariantMap{
            {QStringLiteral("id"), QStringLiteral("req-1")}, {QStringLiteral("deviceUid"), uid},
            {QStringLiteral("moduleId"), 80}, {QStringLiteral("deviceLabel"),
                                               QStringLiteral("智能盆栽")},
            {QStringLiteral("requesterDisplayName"), QStringLiteral("Bob")},
            {QStringLiteral("createdMs"), now - 500},
            {QStringLiteral("status"), QStringLiteral("approved")},
            {QStringLiteral("approved"), true}});

        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("connectionManager"), &connection);
        engine.rootContext()->setContextProperty(QStringLiteral("securityService"), &caps);
        engine.rootContext()->setContextProperty(QStringLiteral("sessionManager"), &session);
        engine.rootContext()->setContextProperty(QStringLiteral("deviceBindingUi"), &bindingUi);
        QQmlComponent component(&engine,
                                QUrl(QStringLiteral("qrc:/qt/qml/OrangePiTerminal/DeviceModuleSettingsPage.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.createWithInitialProperties(
            {{QStringLiteral("width"), 1024}}));
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);

        QQuickWindow window;
        window.resize(1024, 900);
        page->setParentItem(window.contentItem());
        page->setWidth(1024);
        window.show();
        page->setProperty("currentIndex", 2);
        QTest::qWait(300);

        QStringList texts;
        collectTexts(page, &texts);
        const QString joined = texts.join(QStringLiteral(" | "));
        QVERIFY2(joined.contains(QStringLiteral("智能盆栽")), qPrintable(joined));
        QVERIFY2(joined.contains(QStringLiteral("Bob")), qPrintable(joined));
        QVERIFY2(joined.contains(I18nLike(QStringLiteral("已批准的其他用户"))), qPrintable(joined));
        // 「解除绑定/撤销」是图标动作，label 不上屏；用 objectName 定位真实动作项。
        auto *unbind = findItemByObjectName(page, QStringLiteral("deviceBindingUnbind_") + uid);
        QVERIFY2(unbind, "device unbind action missing");
        QVERIFY2(findItemByObjectName(page, QStringLiteral("deviceBindingRevoke_req-1")),
                 "approved grant revoke action missing");

        // 解除绑定：第一次点击只进入二次确认，不调 C++；确认后才解绑并显示结果。
        QVERIFY(QMetaObject::invokeMethod(unbind, "clicked"));
        QTest::qWait(150);
        QVERIFY(bindingUi.unbindCalls.isEmpty());
        auto *confirm =
            findItemByObjectName(page, QStringLiteral("deviceBindingConfirmUnbind_") + uid);
        QVERIFY2(confirm, "unbind confirmation action missing");
        QVERIFY(QMetaObject::invokeMethod(confirm, "clicked"));
        QTRY_COMPARE(bindingUi.unbindCalls.size(), 1);
        QCOMPARE(bindingUi.unbindCalls.first(), uid);
        QTRY_COMPARE(page->property("actionMessage").toString(), bindingUi.lastMessage);

        // 已批准授权：点「撤销」直接调用 C++（DeviceBindingUi 按状态分派到 revoke）。
        auto *revoke = findItemByObjectName(page, QStringLiteral("deviceBindingRevoke_req-1"));
        QVERIFY2(revoke, "approved grant revoke action missing");
        QVERIFY(QMetaObject::invokeMethod(revoke, "clicked"));
        QTRY_COMPARE(bindingUi.revokeCalls.size(), 1);
        QCOMPARE(bindingUi.revokeCalls.first(), QStringLiteral("req-1"));
        QTRY_COMPARE(page->property("actionMessage").toString(), bindingUi.lastMessage);
    }

};

QTEST_MAIN(PairingUiTest)
#include "pairing_ui_test.moc"
