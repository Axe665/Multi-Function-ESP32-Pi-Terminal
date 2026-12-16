// 模块页「建议入口」的行为回归（离屏 QML）。
//
// 用户报告：点开模块页的建议入口，建议页直接显示「生成中」并开始换取建议，
// 而不是等用户点「提建议 / 生成建议」。根因是入口回调里隐式调用了
// appAdvice.request()；本用例加载真实模块 QML，注入 fake appAdvice 后验证：
//   - 打开建议入口只展示已有建议 / 加载历史（loadHistory 可以发生），
//     不发起 advice 请求（request 计数保持 0）；
//   - 首次进入没有建议时显示「点生成」的空态，而不是「生成中」；
//   - 只有显式点击「提建议 / 生成建议」按钮才发请求；
//   - 忙碌态在请求真正发出时才为 true，成功 / 空结果 / 失败后都会复位；
//   - 端侧（source=local）与云端（source=api）已有建议都只是展示，不改变入口行为。
//
// 覆盖 smart-planter、xiaotian 和 module-devkit 模板三份 ModulePage.qml。
// 不连接真机、不访问数据库；孤立的 QQuickWindow 用 software 后端离屏运行。

#include "core/HypervisorClient.h"
#include "core/ModulePageHost.h"
#include "core/PageProvider.h"

#include <QQuickItem>
#include <QQuickWindow>
#include <QtTest>
#include <QVariantList>
#include <QVariantMap>

#include <functional>

namespace {

class FakeAdvice : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool ready READ ready NOTIFY stateChanged)
    Q_PROPERTY(QVariantList history READ history NOTIFY historyChanged)
    Q_PROPERTY(QString lastError READ lastError NOTIFY stateChanged)

public:
    explicit FakeAdvice(QObject *parent = nullptr) : QObject(parent) {}

    bool ready() const { return ready_; }
    void setReady(bool ready)
    {
        if (ready_ == ready) return;
        ready_ = ready;
        emit stateChanged();
    }
    QVariantList history() const { return history_; }
    void setHistory(const QVariantList &history)
    {
        history_ = history;
        emit historyChanged();
    }
    QString lastError() const { return lastError_; }

    // 测试观察点：请求次数、显式历史加载次数、模块绑定次数。
    int requestCount = 0;
    int loadHistoryCount = 0;
    int setModuleIdCount = 0;
    QVariantMap lastRequest;
    std::function<void()> onRequest;

    Q_INVOKABLE void request(const QVariantMap &options)
    {
        ++requestCount;
        lastRequest = options;
        if (onRequest) onRequest();
    }
    Q_INVOKABLE void loadHistory() { ++loadHistoryCount; }
    Q_INVOKABLE void setModuleId(int moduleId)
    {
        ++setModuleIdCount;
        moduleId_ = moduleId;
    }

    // 模拟 ModuleAdviceApi 的异步完成：由测试侧显式触发，不要新增「自动请求」。
    void complete(const QVariantList &items, const QString &source)
    {
        emit adviceReady(QStringLiteral("req-test"),
                         QVariantMap{{QStringLiteral("items"), items},
                                     {QStringLiteral("source"), source}});
    }
    void fail(const QString &code)
    {
        lastError_ = code;
        emit adviceFailed(QStringLiteral("req-test"), code);
    }

signals:
    void adviceReady(const QString &requestId, const QVariantMap &payload);
    void adviceFailed(const QString &requestId, const QString &errorCode);
    void historyChanged();
    void stateChanged();

private:
    bool ready_ = true;
    QVariantList history_;
    QString lastError_;
    int moduleId_ = 0;
};

// 模块页只读的当前用户数据接口。测试里所有读都返回空、写都返回成功，
// 这样页面可以完整加载、自动采样逻辑也不会访问真实用户库。
class FakeAppData : public QObject {
    Q_OBJECT
    Q_PROPERTY(int moduleId READ moduleId CONSTANT)
    Q_PROPERTY(bool ready READ ready CONSTANT)
    Q_PROPERTY(bool schemaReady READ schemaReady CONSTANT)
    Q_PROPERTY(QString lastError READ lastError CONSTANT)

public:
    explicit FakeAppData(int moduleId, QObject *parent = nullptr)
        : QObject(parent), moduleId_(moduleId) {}

    int moduleId() const { return moduleId_; }
    bool ready() const { return true; }
    bool schemaReady() const { return true; }
    QString lastError() const { return QString(); }

    Q_INVOKABLE QVariantList query(const QString &, const QVariantMap &) const { return {}; }
    Q_INVOKABLE QVariantList series(const QString &, const QString &,
                                    const QVariantMap &) const { return {}; }
    Q_INVOKABLE QVariantMap append(const QString &, const QVariantMap &)
    {
        return {{QStringLiteral("ok"), true}};
    }
    Q_INVOKABLE QVariantList records() const { return {}; }
    Q_INVOKABLE QVariantMap injectTestSamples(const QVariant &, int)
    {
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("NONE")}};
    }
    Q_INVOKABLE QVariantList historySeries(qint64, qint64) const { return {}; }
    Q_INVOKABLE QVariantMap appendSample(const QVariantMap &)
    {
        return {{QStringLiteral("ok"), true}};
    }

signals:
    void dataChanged();

private:
    int moduleId_ = 0;
};

QQuickItem *findItem(QQuickItem *root, const QString &name)
{
    if (!root) return nullptr;
    if (root->objectName() == name) return root;
    for (QQuickItem *child : root->childItems())
        if (QQuickItem *hit = findItem(child, name)) return hit;
    return nullptr;
}

// 只收集当前真正显示的文字：建议页关闭时，隐藏页里的「生成中…」不应该
// 被算进可见文案；打开后才参与判断。
void collectVisibleTexts(QQuickItem *root, QStringList *out)
{
    if (!root || !root->isVisible()) return;
    const QVariant text = root->property("text");
    if (text.isValid() && text.canConvert<QString>()) {
        const QString value = text.toString();
        if (!value.isEmpty()) out->append(value);
    }
    for (QQuickItem *child : root->childItems()) collectVisibleTexts(child, out);
}

struct PageFixture {
    QQuickWindow window;
    QQuickItem *container = nullptr;
    // 注入对象先声明、宿主后声明：析构时宿主（含 QML 页面）先释放，
    // 页面绑定的 appAdvice/appData 不会比它更早消失。
    SessionModel session;
    FakeAppData appData{80};
    FakeAdvice advice;
    ModulePageHost host;
    QObject *page = nullptr;

    bool load(const QString &qmlPath)
    {
        window.resize(1024, 768);
        window.show();
        const bool exposed = QTest::qWaitForWindowExposed(&window);
        if (!exposed) qWarning() << "window not exposed; click assertions may not be reliable";
        QTest::qWait(50);

        container = new QQuickItem(window.contentItem());
        container->setWidth(window.width());
        container->setHeight(window.height());

        ModulePageHost::UserContext context;
        context.activeUserId = QStringLiteral("test-user");
        context.locked = false;
        context.isAdmin = false;
        host.updateUserContext(context);
        host.setModuleDataApi(&appData);
        host.setModuleAdviceApi(&advice);
        host.setContainer(container);

        const QVariantMap theme{
            {QStringLiteral("background"), QStringLiteral("#0e1a22")},
            {QStringLiteral("surface"), QStringLiteral("#16232c")},
            {QStringLiteral("surfaceContainerHigh"), QStringLiteral("#1c2b35")},
            {QStringLiteral("foreground"), QStringLiteral("#eef3f2")},
            {QStringLiteral("accent"), QStringLiteral("#ffb454")},
            {QStringLiteral("scale"), 1.0},
            {QStringLiteral("fontState"), 18.0},
            {QStringLiteral("fontDesc"), 14.0},
            {QStringLiteral("fontGroup"), 20.0},
            {QStringLiteral("space1"), 4.0},
            {QStringLiteral("space2"), 8.0},
            {QStringLiteral("space3"), 12.0},
            {QStringLiteral("space4"), 16.0},
            {QStringLiteral("radius"), 12.0},
        };
        const bool ok = host.load(QUrl::fromLocalFile(qmlPath), &session, theme);
        if (!ok) qWarning().noquote() << "module page load failed:" << host.lastError();
        page = host.page();
        return ok && page;
    }

    QQuickItem *pageItem() const { return qobject_cast<QQuickItem *>(page); }
    QQuickItem *item(const QString &name) const { return findItem(pageItem(), name); }

    bool click(const QString &name)
    {
        QQuickItem *target = item(name);
        if (!target || !target->isVisible()) {
            qWarning().noquote() << "click target missing or hidden:" << name;
            return false;
        }
        const QPointF center = target->mapToScene(
            QPointF(target->width() / 2.0, target->height() / 2.0));
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, center.toPoint());
        QTest::qWait(80);
        return true;
    }

    QStringList visibleTexts() const
    {
        QStringList out;
        collectVisibleTexts(pageItem(), &out);
        return out;
    }
};

struct PageCase {
    QString kind;
    QString qmlPath;
    QString initialEmptyPrompt;   // 首次进入、尚未生成的空态提示
    QString noAdvicePrompt;       // 已生成但本次未命中规则时的空态提示
    QString noAdviceStatus;       // 本次未命中规则后的 adviceStatus
};

QStringList moduleCases()
{
    return {
        QStringLiteral("smart-planter"),
        QStringLiteral("xiaotian"),
        QStringLiteral("template"),
    };
}

PageCase caseFor(const QString &kind)
{
    if (kind == QLatin1String("smart-planter")) {
        return {kind,
                QStringLiteral(MODULE_SMART_PLANTER_QML_PATH),
                QStringLiteral("还没有建议。点右上角「提建议」"),
                QStringLiteral("当前数据没有命中需要提醒的规则，植物状态平稳。"),
                QStringLiteral("NO_ADVICE")};
    }
    if (kind == QLatin1String("xiaotian")) {
        return {kind,
                QStringLiteral(MODULE_XIAOTIAN_QML_PATH),
                QStringLiteral("还没有建议。点右上角「生成建议」"),
                QStringLiteral("当前数据没有命中需要提醒的规则，护栏状态平稳。"),
                QStringLiteral("暂无建议")};
    }
    return {kind,
            QStringLiteral(MODULE_TEMPLATE_QML_PATH),
            QStringLiteral("点右上角「提建议」生成。"),
            QStringLiteral("最近这个时间窗内没有足够数据，先让设备上报一会儿。"),
            QStringLiteral("NO_ADVICE")};
}

QVariantMap adviceRow(const QString &text, const QString &risk = QStringLiteral("watch"))
{
    return {{QStringLiteral("text"), text},
            {QStringLiteral("risk"), risk},
            {QStringLiteral("confidence"), 0.8},
            {QStringLiteral("generated_at"), 1760000000000.0}};
}

}  // namespace

class ModuleAdviceEntryTest : public QObject {
    Q_OBJECT

private slots:
    // 打开建议入口：已有建议（端侧/云端都算）只展示并加载历史，不请求 advice.req。
    // 模拟的是「上一轮生成或后台已经拿到建议，用户现在只是点开看一眼」。
    void openEntryShowsExistingAdviceWithoutRequesting_data()
    {
        QTest::addColumn<QString>("kind");
        for (const QString &kind : moduleCases())
            QTest::newRow(qPrintable(kind)) << kind;
    }

    void openEntryShowsExistingAdviceWithoutRequesting()
    {
        QFETCH(QString, kind);
        const PageCase c = caseFor(kind);
        PageFixture f;
        QVERIFY2(f.load(c.qmlPath), qPrintable(f.host.lastError()));
        QQuickItem *page = f.pageItem();
        QVERIFY(page);

        // 打开前先模拟“云端建议已经到达”。入口还没点，不应产生任何 request。
        const QString cloudText = QStringLiteral("云端已有建议：温度偏高，建议通风。");
        f.advice.complete({adviceRow(cloudText)}, QStringLiteral("api"));
        QTRY_COMPARE(page->property("adviceItems").toList().size(), 1);
        QCOMPARE(page->property("adviceSource").toString(), QStringLiteral("api"));
        QCOMPARE(f.advice.requestCount, 0);
        QVERIFY(!page->property("showAdvice").toBool());

        int historyBefore = f.advice.loadHistoryCount;
        QVERIFY(f.click(QStringLiteral("adviceEntry")));
        QTRY_VERIFY(page->property("showAdvice").toBool());
        QCOMPARE(f.advice.requestCount, 0);
        QVERIFY2(f.advice.loadHistoryCount > historyBefore,
                 "打开建议入口应只补拉历史，不触发 advice 请求");
        QCOMPARE(page->property("adviceBusy").toBool(), false);
        QCOMPARE(page->property("adviceItems").toList().size(), 1);
        QCOMPARE(page->property("adviceSource").toString(), QStringLiteral("api"));

        QStringList texts = f.visibleTexts();
        const QString visible = texts.join(QLatin1Char('\n'));
        QVERIFY2(visible.contains(cloudText), qPrintable(visible));
        QVERIFY2(!visible.contains(QStringLiteral("生成中")), qPrintable(visible));

        // 关闭后换成端侧建议再打开：同样只是展示，不请求。
        // 三个页面的返回按钮都是把 showAdvice 置 false（smart-planter 没有单独的
        // closeAdvice() 函数），这里用同一语义关闭。
        QVERIFY(page->setProperty("showAdvice", false));
        QTest::qWait(400);
        const QString localText = QStringLiteral("端侧已有建议：植物状态平稳。");
        f.advice.complete({adviceRow(localText, QStringLiteral("normal"))}, QStringLiteral("local"));
        QTRY_COMPARE(page->property("adviceItems").toList().size(), 1);
        QCOMPARE(page->property("adviceSource").toString(), QStringLiteral("local"));

        historyBefore = f.advice.loadHistoryCount;
        QVERIFY(f.click(QStringLiteral("adviceEntry")));
        QTRY_VERIFY(page->property("showAdvice").toBool());
        QCOMPARE(f.advice.requestCount, 0);
        QVERIFY(f.advice.loadHistoryCount > historyBefore);
        QCOMPARE(page->property("adviceBusy").toBool(), false);
        texts = f.visibleTexts();
        QVERIFY2(texts.join(QLatin1Char('\n')).contains(localText),
                 qPrintable(texts.join(QLatin1Char('\n'))));
        QVERIFY(!texts.join(QLatin1Char('\n')).contains(QStringLiteral("生成中")));
    }

    // 首次进入、没有建议也没有历史：显示“点生成”的空态，不能永远停在“生成中”。
    void emptyEntryStaysIdle_data()
    {
        QTest::addColumn<QString>("kind");
        for (const QString &kind : moduleCases())
            QTest::newRow(qPrintable(kind)) << kind;
    }

    void emptyEntryStaysIdle()
    {
        QFETCH(QString, kind);
        const PageCase c = caseFor(kind);
        PageFixture f;
        QVERIFY2(f.load(c.qmlPath), qPrintable(f.host.lastError()));
        QQuickItem *page = f.pageItem();
        QVERIFY(page);

        const int historyBefore = f.advice.loadHistoryCount;
        QVERIFY(f.click(QStringLiteral("adviceEntry")));
        QTRY_VERIFY(page->property("showAdvice").toBool());
        QTest::qWait(300);   // 等滑入动画结束，避免文案还在旧位置
        QCOMPARE(f.advice.requestCount, 0);
        QCOMPARE(page->property("adviceBusy").toBool(), false);
        QVERIFY2(page->property("adviceStatus").toString().isEmpty(),
                 qPrintable(page->property("adviceStatus").toString()));
        QVERIFY(f.advice.loadHistoryCount > historyBefore);

        const QString visible = f.visibleTexts().join(QLatin1Char('\n'));
        QVERIFY2(visible.contains(c.initialEmptyPrompt), qPrintable(visible));
        QVERIFY2(!visible.contains(QStringLiteral("生成中")), qPrintable(visible));
    }

    // 合法自动建议机制保留：后台定时云推理 / 夜间补报走的是
    // requestLocalAdvice(false)，不能带“用户主动”标记（否则没点按钮也会弹生成中）。
    // 用户显式点击才是 requestLocalAdvice(true)。这里锁定两条入口语义仍然分开。
    void automaticAdviceEntryRemainsNonUserInitiated()
    {
        HypervisorClient client;
        const QVariantMap autoResult = client.requestLocalAdvice(false);
        QVERIFY2(!autoResult.value(QStringLiteral("ok")).toBool(),
                 "未连接时自动入口不应伪造成功");
        QVERIFY2(!client.adviceRequestByUser(),
                 "自动建议入口不能被标成用户主动（用户没点任何按钮）");

        const QVariantMap userResult = client.requestLocalAdvice(true);
        QVERIFY2(!userResult.value(QStringLiteral("ok")).toBool(),
                 "未连接时用户入口不应伪造成功");
        QVERIFY2(client.adviceRequestByUser(),
                 "用户主动点击入口应保留用户触发标记");
    }

    // 只有显式点击生成按钮才发请求；忙碌态在请求时置位，Ready/NO_ADVICE/Failed 后复位。
    void explicitGenerateButtonRequestsAndResetsBusy_data()
    {
        QTest::addColumn<QString>("kind");
        for (const QString &kind : moduleCases())
            QTest::newRow(qPrintable(kind)) << kind;
    }

    void explicitGenerateButtonRequestsAndResetsBusy()
    {
        QFETCH(QString, kind);
        const PageCase c = caseFor(kind);
        PageFixture f;
        QVERIFY2(f.load(c.qmlPath), qPrintable(f.host.lastError()));
        QQuickItem *page = f.pageItem();
        QVERIFY(page);

        QVERIFY(f.click(QStringLiteral("adviceEntry")));
        QTRY_VERIFY(page->property("showAdvice").toBool());
        QTest::qWait(400);   // 建议页滑入完成，生成按钮可点
        QCOMPARE(f.advice.requestCount, 0);
        QCOMPARE(page->property("adviceBusy").toBool(), false);

        // request() 被调用时，页面必须已经进入忙碌态（不能提前显示、也不能漏置）。
        bool busyWhenRequested = false;
        f.advice.onRequest = [&] { busyWhenRequested = page->property("adviceBusy").toBool(); };
        QVERIFY(f.click(QStringLiteral("adviceGenerateButton")));
        QTRY_COMPARE(f.advice.requestCount, 1);
        QVERIFY2(busyWhenRequested, "请求真正发出时 adviceBusy 应为 true");
        QCOMPARE(page->property("adviceBusy").toBool(), true);
        // 忙碌态文案必须来自请求真正发出之后；不要在这一步断言 adviceStatus 的
        // 具体取值（smart-planter 用 "refreshing"，另两个保持空串）。
        QStringList texts = f.visibleTexts();
        QVERIFY2(texts.join(QLatin1Char('\n')).contains(QStringLiteral("生成中")),
                 qPrintable(texts.join(QLatin1Char('\n'))));

        // 成功：刷新建议并复位忙碌态。
        const QString readyText = QStringLiteral("刚生成的建议：湿度略低，可适当补水。");
        f.advice.complete({adviceRow(readyText)}, QStringLiteral("api"));
        QTRY_VERIFY(!page->property("adviceBusy").toBool());
        QCOMPARE(page->property("adviceItems").toList().size(), 1);
        QCOMPARE(page->property("adviceSource").toString(), QStringLiteral("api"));
        texts = f.visibleTexts();
        QVERIFY2(texts.join(QLatin1Char('\n')).contains(readyText),
                 qPrintable(texts.join(QLatin1Char('\n'))));
        QVERIFY(!texts.join(QLatin1Char('\n')).contains(QStringLiteral("生成中")));

        // 空结果（NO_ADVICE）：显示“本次未命中”的空态，不卡在生成中。
        f.advice.onRequest = [&] { busyWhenRequested = page->property("adviceBusy").toBool(); };
        QVERIFY(f.click(QStringLiteral("adviceGenerateButton")));
        QTRY_COMPARE(f.advice.requestCount, 2);
        QVERIFY(busyWhenRequested);
        QVERIFY(page->property("adviceBusy").toBool());
        f.advice.complete({}, QStringLiteral("local"));
        QTRY_VERIFY(!page->property("adviceBusy").toBool());
        QCOMPARE(page->property("adviceStatus").toString(), c.noAdviceStatus);
        texts = f.visibleTexts();
        QVERIFY2(texts.join(QLatin1Char('\n')).contains(c.noAdvicePrompt),
                 qPrintable(texts.join(QLatin1Char('\n'))));
        QVERIFY(!texts.join(QLatin1Char('\n')).contains(QStringLiteral("生成中")));

        // 失败：错误状态可见，忙碌态同样复位。
        QVERIFY(f.click(QStringLiteral("adviceGenerateButton")));
        QTRY_COMPARE(f.advice.requestCount, 3);
        QVERIFY(page->property("adviceBusy").toBool());
        f.advice.fail(QStringLiteral("L1OUT_FAILED"));
        QTRY_VERIFY(!page->property("adviceBusy").toBool());
        QVERIFY(!page->property("adviceStatus").toString().isEmpty());
        QVERIFY(!f.visibleTexts().join(QLatin1Char('\n')).contains(QStringLiteral("生成中")));
    }
};

QTEST_MAIN(ModuleAdviceEntryTest)
#include "module_advice_entry_test.moc"
