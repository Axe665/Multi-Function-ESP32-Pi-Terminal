// 「关于本机 → 开发者与感谢」二级页的渲染回归。
//
// 只验证渲染与结构，不碰服务端：
// - 「开发者与感谢」是彩蛋：默认不出现，连点版本号 5 次才放出入口；
// - 点开后从右侧滑入名单页（RightSlidePage，240ms），默认停在「开发者」；
// - 切到「感谢」后显示感谢名单；
// - 返回箭头只关页面；「取消」关页面并把入口一起收回；
// - 关闭关于本机时名单页一并归位，不会留到下一次打开。

#include <QtTest>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QFile>
#include <QColor>
#include <QRegularExpression>
#include <QVariantList>
#include <QVariantMap>

#include "ui/TerminalUi.h"

namespace {

// AboutDevicePage 只需要这几个只读接口；真实实现读 /proc，测试里给固定值。
class StubMachineInfo : public QObject {
    Q_OBJECT
public:
    Q_INVOKABLE QVariantMap snapshot() const
    {
        QVariantMap m;
        m.insert(QStringLiteral("cpuModel"), QStringLiteral("Test CPU"));
        m.insert(QStringLiteral("cpuCores"), 4);
        m.insert(QStringLiteral("cpuArch"), QStringLiteral("x86_64"));
        m.insert(QStringLiteral("memTotalBytes"), qint64(8) * 1024 * 1024 * 1024);
        m.insert(QStringLiteral("memAvailableBytes"), qint64(4) * 1024 * 1024 * 1024);
        return m;
    }
};

class StubSystemTools : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString uiLanguage READ uiLanguage CONSTANT)
    Q_PROPERTY(QVariantList logs READ logs CONSTANT)
public:
    QString uiLanguage() const { return QStringLiteral("zh"); }
    QVariantList logs() const { return {}; }
    Q_INVOKABLE QString settingsRead(const QString &, const QString &fallback) const
    {
        return fallback;
    }
    Q_INVOKABLE bool settingsWrite(const QString &, const QString &) { return true; }
    // 与真实 SystemTools 一样走 qrc 里的 Material 图标，并按明暗替换描边色，
    // 这样截图里的返回箭头等图标与产品一致。
    Q_INVOKABLE QUrl monochromeIcon(const QString &name, bool white) const
    {
        return renderIcon(name, white ? QStringLiteral("#ffffff") : QStringLiteral("#000000"));
    }
    // MaterialIcon 的着色分支（tint 有 alpha 时走这里），桩里按 tint 颜色替换描边，
    // 截图才和产品一致；缺了它每次绘制都会刷 "tintedIcon ... is not a function"。
    Q_INVOKABLE QUrl tintedIcon(const QString &name, const QColor &tint) const
    {
        return renderIcon(name, tint.name(QColor::HexRgb));
    }

private:
    QUrl renderIcon(const QString &name, const QString &paintColor) const
    {
        QFile file(QStringLiteral(":/icons/material/light/") + name + QStringLiteral(".svg"));
        if (!file.exists())
            file.setFileName(QStringLiteral(":/icons/material/dark/") + name + QStringLiteral(".svg"));
        if (!file.open(QIODevice::ReadOnly)) return {};
        QString svg = QString::fromUtf8(file.readAll());
        static const QRegularExpression paint(
            QStringLiteral("(fill|stroke)=\"#[0-9a-fA-F]{3,8}\""));
        svg.replace(paint, QStringLiteral("\\1=\"%1\"").arg(paintColor));
        return QUrl(QStringLiteral("data:image/svg+xml;base64,")
                    + QString::fromLatin1(svg.toUtf8().toBase64()));
    }
};

QQuickItem *findItemByObjectName(QQuickItem *root, const QString &name)
{
    if (!root) return nullptr;
    if (root->objectName() == name) return root;
    for (QQuickItem *child : root->childItems()) {
        if (QQuickItem *hit = findItemByObjectName(child, name)) return hit;
    }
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

class AboutUiTest : public QObject {
    Q_OBJECT
private slots:
    // 依赖打砖块：至少验证「打开后 board 有尺寸、发球后球真的在动」。
    // 这三步任一为假，用户看到的就是「进去了但发不了球」。
    void creditsBreakoutRuns() {
        StubSystemTools tools;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("systemTools"), &tools);
        QQuickWindow window;
        QQmlComponent component(&engine, QUrl("qrc:/qt/qml/OrangePiTerminal/CreditsPage.qml"));
        QScopedPointer<QObject> object(component.createWithInitialProperties({{"width", 1024}, {"height", 900}}));
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);
        page->setParentItem(window.contentItem());
        window.show();
        QTest::qWait(200);

        auto *game = findItemByObjectName(page, QStringLiteral("creditsBreakout"));
        QVERIFY2(game, "breakout easter egg missing");
        QVariant groups = page->property("openSourceGroups");
        QVERIFY(QMetaObject::invokeMethod(game, "startFrom", Q_ARG(QVariant, groups)));
        QTRY_VERIFY_WITH_TIMEOUT(game->property("opened").toBool(), 2000);

        auto *board = findItemByObjectName(game, QStringLiteral("creditsBreakoutBoard"));
        QVERIFY2(board, "board missing");
        QTRY_VERIFY_WITH_TIMEOUT(board->width() > 0 && board->height() > 0, 2000);

        auto *ball = findItemByObjectName(game, QStringLiteral("creditsBreakoutBall"));
        QVERIFY2(ball, "ball missing");
        qDebug() << "board" << board->width() << board->height()
                 << "ball" << ball->x() << ball->y()
                 << "opened" << game->property("opened").toBool()
                 << "bricks" << game->property("brickCount").toInt()
                 << "root" << page->width() << page->height();
        QVERIFY2(ball->y() > 0, "ball must start inside the board, not at y=0");

        QVERIFY(QMetaObject::invokeMethod(game, "launch"));
        QTRY_VERIFY_WITH_TIMEOUT(game->property("ballRunning").toBool(), 1000);
        const qreal before = ball->y();
        QTest::qWait(150);
        QVERIFY2(ball->y() != before, "ball did not move after launch");

        // 关卡推进：清一关应该进下一关，打完最后一关应该把 finished 置真并
        // 显示通关层。原来 isCleared() 读一个不存在的 alive 字段，永远判不清关。
        auto *win = findItemByObjectName(game, QStringLiteral("creditsBreakoutWin"));
        QVERIFY2(win, "win layer missing");
        QVERIFY2(!win->property("active").toBool(), "win layer must be inactive before finishing");
        const int totalGroups = page->property("openSourceGroups").toList().size();
        QVERIFY2(totalGroups > 0, "no credit groups");
        for (int i = 0; i < totalGroups; ++i) {
            QVERIFY(QMetaObject::invokeMethod(game, "nextLevel"));
            QTest::qWait(30);
        }
        QVERIFY2(game->property("finished").toBool(), "last level must set finished");
        // Loader active 为真时会真的创建通关层
        QTRY_VERIFY_WITH_TIMEOUT(win->property("active").toBool(), 2000);
    }

    void initTestCase()
    {
        QQuickStyle::setStyle(QStringLiteral("Material"));
        initializeTerminalUi();
    }

    void aboutDeviceShowsCreditsEntryAndPage()
    {
        StubMachineInfo machineInfo;
        StubSystemTools tools;

        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("machineInfo"), &machineInfo);
        engine.rootContext()->setContextProperty(QStringLiteral("systemTools"), &tools);

        QQmlComponent component(
            &engine, QUrl(QStringLiteral("qrc:/qt/qml/OrangePiTerminal/AboutDevicePage.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.createWithInitialProperties(
            {{QStringLiteral("width"), 1024}, {QStringLiteral("height"), 760},
             {QStringLiteral("open"), true}}));
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);

        QQuickWindow window;
        window.resize(1024, 760);
        page->setParentItem(window.contentItem());
        page->setWidth(1024);
        page->setHeight(760);
        window.show();
        // 240ms 滑入 + 布局余量。
        QTest::qWait(400);

        // 2026-12 起「关于本机」拆成三段（本机 / 设备信息 / 软件与更新）：
        // 版本号与致谢入口都在第三段，先切过去再跑彩蛋。
        page->setProperty("currentIndex", 2);
        QTest::qWait(300);

        // 彩蛋：默认不出现入口，连点版本号 5 次才放出来。
        auto *entry = findItemByObjectName(page, QStringLiteral("creditsEntry"));
        QVERIFY2(entry, "credits entry row missing");
        QVERIFY2(!entry->isVisible(), "credits entry must stay hidden until the easter egg fires");
        QCOMPARE(page->property("creditsRevealed").toBool(), false);

        for (int i = 0; i < 4; ++i) QMetaObject::invokeMethod(page, "registerVersionTap");
        QTest::qWait(50);
        QVERIFY2(!entry->isVisible(), "four taps must not reveal the credits entry");
        QMetaObject::invokeMethod(page, "registerVersionTap");
        QTest::qWait(100);
        QCOMPARE(page->property("creditsRevealed").toBool(), true);
        QVERIFY2(entry->isVisible(), "five taps must reveal the credits entry");

        QStringList texts;
        collectTexts(page, &texts);
        const QString joined = texts.join(QStringLiteral(" | "));
        QVERIFY2(joined.contains(QStringLiteral("开发者与感谢")), qPrintable(joined));
        // 2026-12 起页面嵌在设置页右栏、滚动归宿主，页面内不再有 aboutDeviceFlick。
        // 截图只作为人工复核用，不再自己滚滚动区。
        QVERIFY(entry);
        window.grabWindow().save(QStringLiteral("/tmp/about-with-credits.png"));

        // 入口现在向宿主请求「全屏致谢页」（Main 层显示）：嵌在设置右栏里游戏太小。
        QSignalSpy creditsSpy(page, SIGNAL(creditsRequested()));
        const QPoint clickAt = entry->mapToScene(QPointF(entry->width() / 2, entry->height() / 2)).toPoint();
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, clickAt);
        QTest::qWait(150);
        QCOMPARE(creditsSpy.count(), 1);

        // 致谢页本身单独加载验证（它是窗口层全屏页，不再挂在关于本机里）。
        QQmlComponent creditsComp(
            &engine, QUrl(QStringLiteral("qrc:/qt/qml/OrangePiTerminal/CreditsPage.qml")));
        QVERIFY2(creditsComp.isReady(), qPrintable(creditsComp.errorString()));
        QScopedPointer<QObject> creditsObj(creditsComp.createWithInitialProperties(
            {{QStringLiteral("width"), 1024}, {QStringLiteral("height"), 600}}));
        QVERIFY2(creditsObj, qPrintable(creditsComp.errorString()));
        auto *creditsPage = qobject_cast<QQuickItem *>(creditsObj.data());
        QVERIFY(creditsPage);
        creditsPage->setParentItem(window.contentItem());
        creditsPage->setProperty("open", true);
        QTest::qWait(400);

        QStringList devTexts;
        collectTexts(creditsPage, &devTexts);
        const QString devJoined = devTexts.join(QStringLiteral(" | "));
        QVERIFY2(devJoined.contains(QStringLiteral("@Axe665")), qPrintable(devJoined));
        QVERIFY2(devJoined.contains(QStringLiteral("@gggitj")), qPrintable(devJoined));

        // 切到「感谢」分段。
        creditsPage->setProperty("tab", 1);
        QTest::qWait(300);
        QStringList thanksTexts;
        collectTexts(creditsPage, &thanksTexts);
        const QString thanksJoined = thanksTexts.join(QStringLiteral(" | "));
        QVERIFY2(thanksJoined.contains(QStringLiteral("平台与框架")), qPrintable(thanksJoined));
        QVERIFY2(thanksJoined.contains(QStringLiteral("工具与参考")), qPrintable(thanksJoined));
        window.grabWindow().save(QStringLiteral("/tmp/credits-thanks.png"));

        // 页面打开默认进游戏。
        auto *game = findItemByObjectName(creditsPage, QStringLiteral("creditsBreakout"));
        QVERIFY2(game, "breakout layer missing");
        QVERIFY2(game->property("opened").toBool(), "credits page must open into the game");

        // 回归：游戏里的「退出」只发 closeRequested，不能直接写 open（会破坏宿主绑定）。
        // 关掉再打开必须还能显示——之前第二次点入口没反应就是这个原因。
        creditsPage->setProperty("open", false);
        QTest::qWait(350);
        QVERIFY(!creditsPage->property("shown").toBool());
        creditsPage->setProperty("open", true);
        QTest::qWait(400);
        QVERIFY2(creditsPage->property("shown").toBool(), "reopening the credits page must work");
    }
};

QTEST_MAIN(AboutUiTest)
#include "about_ui_test.moc"
