// 绑定审批弹窗的 QML 接线回归（DeviceBindingDialogs.qml）。
//
// 用 fake sessionManager / connectionManager / deviceBindingUi 注入真实 QML：
//   - 待审批请求在登录且未锁屏时弹出；锁屏/访客/未登录时收起或推迟；
//   - 审批弹窗只展示 status=pending 的项，允许/拒绝把当前身份下的 requestId
//     交给 deviceBindingUi（真正的权限判定在 C++ 判定层）；
//   - 「已被他人/管理员绑定」与访客提示弹窗的文案、按钮动作、串行排队；
//   - 冲突/访客信号在锁屏时先存着，解锁后再弹。
// 不替代 C++ 判定层测试（device_binding_test），只锁 QML 门控接线。
#include <QtTest>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QScopedPointer>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>

#include <memory>

#include "ui/TerminalUi.h"

namespace {

class FakeSession : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool loggedIn READ loggedIn NOTIFY changed)
    Q_PROPERTY(bool locked READ locked NOTIFY changed)
    Q_PROPERTY(bool guestSession READ guestSession NOTIFY changed)
public:
    bool loggedIn_ = true;
    bool locked_ = false;
    bool guest_ = false;
    bool loggedIn() const { return loggedIn_; }
    bool locked() const { return locked_; }
    bool guestSession() const { return guest_; }
    void setState(bool loggedIn, bool locked, bool guest)
    {
        if (loggedIn_ == loggedIn && locked_ == locked && guest_ == guest) return;
        loggedIn_ = loggedIn;
        locked_ = locked;
        guest_ = guest;
        emit changed();
    }
signals:
    void changed();
};

class FakeConnection : public QObject {
    Q_OBJECT
public:
    QString lastRequestedUid;
    int lastRequestedModule = 0;
    int requestCalls = 0;
    Q_INVOKABLE void requestModuleBinding(const QString &uid, int moduleId)
    {
        lastRequestedUid = uid;
        lastRequestedModule = moduleId;
        ++requestCalls;
    }
signals:
    void deviceBindingConflict(const QString &deviceUid, const QString &ownerDisplayName,
                               bool ownerIsAdmin, int moduleId);
    void deviceBindingGuestBlocked(const QString &deviceUid, int moduleId);
};

class FakeBindingUi : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList pendingBindingRequests READ pendingBindingRequests NOTIFY pendingBindingRequestsChanged)
    Q_PROPERTY(QString lastActionError READ lastActionError NOTIFY lastActionChanged)
    Q_PROPERTY(QString lastActionMessage READ lastActionMessage NOTIFY lastActionChanged)
public:
    QVariantList requests;
    QString error;
    QString message;
    QStringList approvedIds;
    QStringList rejectedIds;
    bool failNext = false;

    QVariantList pendingBindingRequests() const { return requests; }
    QString lastActionError() const { return error; }
    QString lastActionMessage() const { return message; }

    void setRequests(const QVariantList &next)
    {
        requests = next;
        emit pendingBindingRequestsChanged();
    }
    void setError(const QString &value)
    {
        error = value;
        emit lastActionChanged();
    }
    void setMessage(const QString &value)
    {
        message = value;
        emit lastActionChanged();
    }

    Q_INVOKABLE void approveBindingRequest(const QString &id)
    {
        if (failNext) {
            setError(QStringLiteral("NOT_AUTHORIZED"));
            return;
        }
        approvedIds.append(id);
        remove(id);
    }
    Q_INVOKABLE void rejectBindingRequest(const QString &id)
    {
        if (failNext) {
            setError(QStringLiteral("NOT_AUTHORIZED"));
            return;
        }
        rejectedIds.append(id);
        remove(id);
    }
    Q_INVOKABLE void refresh() {}

private:
    void remove(const QString &id)
    {
        setError(QString());
        setMessage(QStringLiteral("ok"));
        QVariantList kept;
        for (const QVariant &value : requests) {
            if (value.toMap().value(QStringLiteral("id")).toString() != id)
                kept.append(value);
        }
        setRequests(kept);
    }

signals:
    void pendingBindingRequestsChanged();
    void lastActionChanged();
};

QVariantMap requestRow(const QString &id, const QString &name, const QString &status)
{
    return QVariantMap{
        {QStringLiteral("id"), id},
        {QStringLiteral("deviceUid"), QStringLiteral("0123456789abcdef0123456789abcdef")},
        {QStringLiteral("moduleId"), 80},
        {QStringLiteral("deviceLabel"), QStringLiteral("智能盆栽")},
        {QStringLiteral("requesterDisplayName"), name},
        {QStringLiteral("createdMs"), 1730000000000LL},
        {QStringLiteral("status"), status},
        {QStringLiteral("approved"), status == QLatin1String("approved")},
    };
}

QObject *findObject(QObject *root, const QString &name)
{
    if (!root) return nullptr;
    if (root->objectName() == name) return root;
    return root->findChild<QObject *>(name);
}

struct DialogsPage {
    std::unique_ptr<QObject> object;
    QQuickItem *root = nullptr;
    std::unique_ptr<QQuickWindow> window;

    ~DialogsPage()
    {
        if (window) window->hide();
    }
};

QQuickItem *findItemByName(QQuickItem *root, const QString &name)
{
    if (!root) return nullptr;
    if (root->objectName() == name) return root;
    for (QQuickItem *child : root->childItems()) {
        if (QQuickItem *found = findItemByName(child, name)) return found;
    }
    return nullptr;
}

// Popup 的 delegate 由 Overlay 的视觉树拥有，QObject 子树不一定挂在 root 下；
// 依次查 root、窗口 QObject 树、窗口视觉树。
QObject *findInPage(DialogsPage *page, const QString &name)
{
    if (!page) return nullptr;
    if (QObject *found = findObject(page->object.get(), name)) return found;
    if (page->window) {
        if (QObject *found = page->window->findChild<QObject *>(name)) return found;
        if (QQuickItem *found = findItemByName(page->window->contentItem(), name))
            return found;
    }
    return nullptr;
}

std::unique_ptr<DialogsPage> loadDialogs(QQmlEngine *engine, FakeSession *session,
                                         FakeConnection *connection, FakeBindingUi *binding)
{
    auto page = std::make_unique<DialogsPage>();
    QQmlComponent component(
        engine, QUrl(QStringLiteral("qrc:/qt/qml/OrangePiTerminal/DeviceBindingDialogs.qml")));
    if (!component.isReady()) {
        qWarning().noquote() << "DeviceBindingDialogs.qml:" << component.errorString();
        return nullptr;
    }
    engine->rootContext()->setContextProperty(QStringLiteral("sessionManager"), session);
    engine->rootContext()->setContextProperty(QStringLiteral("connectionManager"), connection);
    engine->rootContext()->setContextProperty(QStringLiteral("deviceBindingUi"), binding);
    page->object.reset(component.create());
    if (!page->object) {
        qWarning().noquote() << "DeviceBindingDialogs.qml create:" << component.errorString();
        return nullptr;
    }
    page->root = qobject_cast<QQuickItem *>(page->object.get());
    if (!page->root) return nullptr;
    page->window = std::make_unique<QQuickWindow>();
    page->window->resize(800, 1000);
    page->root->setParentItem(page->window->contentItem());
    page->root->setWidth(800);
    page->root->setHeight(1000);
    page->window->show();
    QTest::qWait(200);
    return page;
}

}  // namespace

class DeviceBindingQmlTest : public QObject {
    Q_OBJECT
private:
    QScopedPointer<QQmlEngine> engine_;

private slots:
    void initTestCase()
    {
        QQuickStyle::setStyle(QStringLiteral("Material"));
        initializeTerminalUi();
        engine_.reset(new QQmlEngine());
        engine_->addImportPath(QStringLiteral("qrc:/qt/qml"));
    }

    // 待审批列表只取 status=pending；允许后回调 deviceBindingUi，列表清空后弹窗关闭。
    void approvalPopupOnlyShowsPendingAndApproves()
    {
        FakeSession session;
        FakeConnection connection;
        FakeBindingUi binding;
        auto page = loadDialogs(engine_.data(), &session, &connection, &binding);
        QVERIFY(page);
        // 弹窗组件加载后请求才到达（真实宿主里 QML 先存在，pendingChanged 再通知）。
        binding.setRequests({requestRow(QStringLiteral("r1"), QStringLiteral("Bob"),
                                        QStringLiteral("pending")),
                             requestRow(QStringLiteral("r2"), QStringLiteral("Carol"),
                                        QStringLiteral("approved"))});
        QTRY_COMPARE(page->root->property("activeDialog").toString(), QStringLiteral("approval"));
        QObject *approval = findInPage(page.get(), QStringLiteral("deviceBindingApprovalPopup"));
        QVERIFY(approval);
        QVERIFY(approval->property("opened").toBool());

        QObject *approveButton = nullptr;
        QTRY_VERIFY((approveButton = findInPage(page.get(),
                                                QStringLiteral("deviceBindingApprove"))) != nullptr);
        QMetaObject::invokeMethod(approveButton, "clicked");
        QTRY_COMPARE(binding.approvedIds.size(), 1);
        QCOMPARE(binding.approvedIds.first(), QStringLiteral("r1"));
        QTRY_COMPARE(page->root->property("activeDialog").toString(), QString());
        QVERIFY(!approval->property("opened").toBool());
    }

    // 拒绝走 rejectBindingRequest（与已批准项的撤销分派由 C++ DeviceBindingUi 处理）。
    void approvalPopupRejectsPending()
    {
        FakeSession session;
        FakeConnection connection;
        FakeBindingUi binding;
        auto page = loadDialogs(engine_.data(), &session, &connection, &binding);
        QVERIFY(page);
        binding.setRequests({requestRow(QStringLiteral("r9"), QStringLiteral("Bob"),
                                        QStringLiteral("pending"))});
        QTRY_COMPARE(page->root->property("activeDialog").toString(), QStringLiteral("approval"));
        QObject *rejectButton = nullptr;
        QTRY_VERIFY((rejectButton = findInPage(page.get(),
                                               QStringLiteral("deviceBindingReject"))) != nullptr);
        QMetaObject::invokeMethod(rejectButton, "clicked");
        QTRY_COMPARE(binding.rejectedIds.size(), 1);
        QCOMPARE(binding.rejectedIds.first(), QStringLiteral("r9"));
        QTRY_COMPARE(page->root->property("activeDialog").toString(), QString());
    }

    // 失败时保留该条与弹窗，并显示错误码，用户可重试。
    void approvalFailureKeepsRequestVisible()
    {
        FakeSession session;
        FakeConnection connection;
        FakeBindingUi binding;
        binding.failNext = true;
        auto page = loadDialogs(engine_.data(), &session, &connection, &binding);
        QVERIFY(page);
        binding.setRequests({requestRow(QStringLiteral("r7"), QStringLiteral("Bob"),
                                        QStringLiteral("pending"))});
        QTRY_COMPARE(page->root->property("activeDialog").toString(), QStringLiteral("approval"));
        QObject *approveButton = nullptr;
        QTRY_VERIFY((approveButton = findInPage(page.get(),
                                                QStringLiteral("deviceBindingApprove"))) != nullptr);
        QMetaObject::invokeMethod(approveButton, "clicked");
        QTRY_COMPARE(binding.error, QStringLiteral("NOT_AUTHORIZED"));
        QVERIFY(binding.approvedIds.isEmpty());
        QVERIFY(page->root->property("activeDialog").toString() == QLatin1String("approval"));

        binding.failNext = false;
        QMetaObject::invokeMethod(approveButton, "clicked");
        QTRY_COMPARE(binding.approvedIds.size(), 1);
        QTRY_COMPARE(page->root->property("activeDialog").toString(), QString());
    }

    // 锁屏/访客/未登录时审批弹窗不出现；解锁恢复后才弹，请求没有被消费。
    void approvalDeferredWhileLockedOrGuest()
    {
        FakeSession session;
        FakeConnection connection;
        FakeBindingUi binding;
        binding.setRequests({requestRow(QStringLiteral("r3"), QStringLiteral("Bob"),
                                        QStringLiteral("pending"))});
        session.setState(true, true, false);   // 锁屏
        auto page = loadDialogs(engine_.data(), &session, &connection, &binding);
        QVERIFY(page);
        QTest::qWait(150);
        QCOMPARE(page->root->property("activeDialog").toString(), QString());

        session.setState(true, false, true);   // 访客
        QTest::qWait(150);
        QCOMPARE(page->root->property("activeDialog").toString(), QString());

        session.setState(true, false, false);  // 登录的非访客、未锁屏
        QTRY_COMPARE(page->root->property("activeDialog").toString(), QStringLiteral("approval"));
    }

    // 「已被他人绑定」弹窗：文案按 ownerIsAdmin 区分，按钮把 deviceUid + moduleId
    // 交给 connectionManager.requestModuleBinding。
    void conflictPopupShowsOwnerAndRequestsAccess()
    {
        FakeSession session;
        FakeConnection connection;
        FakeBindingUi binding;
        auto page = loadDialogs(engine_.data(), &session, &connection, &binding);
        QVERIFY(page);
        emit connection.deviceBindingConflict(
            QStringLiteral("0123456789abcdef0123456789abcdef"), QStringLiteral("Alice"),
            false, 80);
        QTRY_COMPARE(page->root->property("activeDialog").toString(), QStringLiteral("conflict"));
        QObject *message =
            findInPage(page.get(), QStringLiteral("deviceBindingConflictMessage"));
        QVERIFY(message);
        QVERIFY2(message->property("text").toString().contains(QStringLiteral("Alice")),
                 qPrintable(message->property("text").toString()));
        QObject *requestButton =
            findInPage(page.get(), QStringLiteral("deviceBindingRequestAccess"));
        QVERIFY(requestButton);
        QMetaObject::invokeMethod(requestButton, "clicked");
        QTRY_COMPARE(connection.requestCalls, 1);
        QCOMPARE(connection.lastRequestedUid,
                 QStringLiteral("0123456789abcdef0123456789abcdef"));
        QCOMPARE(connection.lastRequestedModule, 80);
        QTRY_COMPARE(page->root->property("activeDialog").toString(), QString());
    }

    void adminOwnerConflictHidesDisplayName()
    {
        FakeSession session;
        FakeConnection connection;
        FakeBindingUi binding;
        auto page = loadDialogs(engine_.data(), &session, &connection, &binding);
        QVERIFY(page);
        emit connection.deviceBindingConflict(
            QStringLiteral("fedcba9876543210fedcba9876543210"), QStringLiteral("AdminName"),
            true, 81);
        QTRY_COMPARE(page->root->property("activeDialog").toString(), QStringLiteral("conflict"));
        QObject *message =
            findInPage(page.get(), QStringLiteral("deviceBindingConflictMessage"));
        QVERIFY(message);
        const QString text = message->property("text").toString();
        QVERIFY2(text.contains(QStringLiteral("管理员")), qPrintable(text));
        QVERIFY2(!text.contains(QStringLiteral("AdminName")), qPrintable(text));
    }

    // 锁屏时到达的冲突先暂存、不弹（避免把设备名/归属暴露给路过的人），解锁后补弹。
    void conflictIsDeferredWhileLockedAndFlushedOnUnlock()
    {
        FakeSession session;
        FakeConnection connection;
        FakeBindingUi binding;
        session.setState(true, true, false);
        auto page = loadDialogs(engine_.data(), &session, &connection, &binding);
        QVERIFY(page);
        emit connection.deviceBindingConflict(
            QStringLiteral("0123456789abcdef0123456789abcdef"), QStringLiteral("Alice"),
            false, 80);
        QTest::qWait(150);
        QCOMPARE(page->root->property("activeDialog").toString(), QString());

        session.setState(true, false, false);
        QTRY_COMPARE(page->root->property("activeDialog").toString(), QStringLiteral("conflict"));
    }

    // 访客信号只弹访客提示（不弹归属信息）；冲突信号在访客态被忽略。
    void guestPopupAndGuestIgnoresConflict()
    {
        FakeSession session;
        FakeConnection connection;
        FakeBindingUi binding;
        session.setState(true, false, true);
        auto page = loadDialogs(engine_.data(), &session, &connection, &binding);
        QVERIFY(page);
        emit connection.deviceBindingConflict(
            QStringLiteral("0123456789abcdef0123456789abcdef"), QStringLiteral("Alice"),
            false, 80);
        emit connection.deviceBindingGuestBlocked(
            QStringLiteral("0123456789abcdef0123456789abcdef"), 80);
        QTRY_COMPARE(page->root->property("activeDialog").toString(), QStringLiteral("guest"));
        QObject *ack = findInPage(page.get(), QStringLiteral("deviceBindingGuestAck"));
        QVERIFY(ack);
        QMetaObject::invokeMethod(ack, "clicked");
        QTRY_COMPARE(page->root->property("activeDialog").toString(), QString());
        QTest::qWait(100);
        QCOMPARE(page->root->property("activeDialog").toString(), QString());
    }
};

QTEST_MAIN(DeviceBindingQmlTest)
#include "device_binding_qml_test.moc"
