#include "ui/TerminalUi.h"
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QtTest>

// 浏览器内嵌视频播放层的接口回归。
//
// 与 video_player_ui_test 分开：那个测本地文件播放器（VideoPlayer.qml），
// 这个测克隆出来的浏览器版本（BrowserVideoPlayer.qml）。两者有意分叉，
// 所以断言也不同 —— 这里必须确认「视频库态」真的删干净了，以及顶栏是
// 唯一的返回入口。
class BrowserVideoTools : public QObject {
    Q_OBJECT
    Q_PROPERTY(double mediaGain MEMBER gain NOTIFY gainChanged)
    Q_PROPERTY(QString uiLanguage MEMBER language CONSTANT)
public:
    double gain = 1;
    QString language = QStringLiteral("zh");
    Q_INVOKABLE QVariantList files(const QString &) { return {}; }
    Q_INVOKABLE QUrl fileUrl(const QString &file) { return QUrl::fromLocalFile(file); }
    // 返回真实的 qrc 图标而不是空 URL：空 URL 时所有 IconButton 只剩透明热区，
    // 截图上什么都看不到，布局问题会被误判成「按钮丢了」。
    Q_INVOKABLE QString monochromeIcon(const QString &name, bool) {
        return QStringLiteral("qrc:/icons/material/light/%1.svg").arg(name);
    }
    Q_INVOKABLE QUrl tintedIcon(const QString &name, const QColor &) {
        return QUrl(QStringLiteral("qrc:/icons/material/light/%1.svg").arg(name));
    }
signals:
    void gainChanged();
};

class BrowserVideoUiTests : public QObject {
    Q_OBJECT
private:
    // 每次新建一份窗口与页面，避免用例之间的动画/属性互相污染。
    QObject *createPage(QQuickWindow &window, QQmlEngine &engine, BrowserVideoTools &tools, const QSize &size) {
        window.resize(size);
        engine.rootContext()->setContextProperty("systemTools", &tools);
        QQmlComponent component(&engine, QUrl("qrc:/qt/qml/OrangePiTerminal/BrowserVideoPlayer.qml"));
        QObject *object = component.createWithInitialProperties({{"width", size.width()}, {"height", size.height()}});
        if (!object) {
            qWarning("%s", qPrintable(component.errorString()));
            return nullptr;
        }
        auto *page = qobject_cast<QQuickItem *>(object);
        if (!page) {
            delete object;
            return nullptr;
        }
        page->setParentItem(window.contentItem());
        window.show();
        return object;
    }

private slots:
    void structure_data() {
        QTest::addColumn<QSize>("size");
        QTest::newRow("small") << QSize(320, 320);
        QTest::newRow("pi") << QSize(1024, 600);
        QTest::newRow("desktop") << QSize(1920, 1080);
    }
    void structure() {
        QFETCH(QSize, size);
        BrowserVideoTools tools;
        QQuickWindow window;
        QQmlEngine engine;
        QScopedPointer<QObject> object(createPage(window, engine, tools, size));
        QVERIFY(object);
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);

        // 播放内核：必须是 VLC 那一路，网页内核没有解码能力。
        QVERIFY(page->findChild<QQuickItem *>(QStringLiteral("browserVlcVideoOutput")));
        // 本地视频库态整体删除：文件列表不能再出现在浏览器播放器里。
        QVERIFY(!page->findChild<QObject *>(QStringLiteral("videoFileList")));
        QVERIFY(!page->findChild<QObject *>(QStringLiteral("videoOutputFormatSelector")));

        auto *topBar = page->findChild<QQuickItem *>(QStringLiteral("browserVideoTopBar"));
        auto *bottomBar = page->findChild<QQuickItem *>(QStringLiteral("browserVideoBottomBar"));
        auto *back = page->findChild<QQuickItem *>(QStringLiteral("browserVideoBack"));
        QVERIFY(topBar);
        QVERIFY(bottomBar);
        QVERIFY(back);
        // 返回键只在顶栏：底部控件条不再重复一个返回。
        QVERIFY(topBar->isAncestorOf(back));
        QVERIFY(!bottomBar->isAncestorOf(back));

        // 抽屉与它的开关
        auto *drawer = page->findChild<QQuickItem *>(QStringLiteral("browserVideoDrawer"));
        QVERIFY(drawer);
        QVERIFY(page->findChild<QQuickItem *>(QStringLiteral("browserVideoDrawerToggle")));
        QVERIFY(page->findChild<QQuickItem *>(QStringLiteral("browserVideoList")));
        // 候选为空时显示空态，而不是把用户踢回网页。这里只验判定，
        // 可见性在抽屉拉出来之后才验证 —— 抽屉关着时整条链在视口外。
        QVERIFY(page->findChild<QQuickItem *>(QStringLiteral("browserVideoEmpty")));
        QVERIFY(page->property("candidatesEmpty").toBool());

        // 初始未打开：整层不可见，不抢网页的触摸。
        QVERIFY(!page->isVisible());
    }

    void openAndDrawer() {
        const QSize size(1024, 600);
        BrowserVideoTools tools;
        QQuickWindow window;
        QQmlEngine engine;
        QScopedPointer<QObject> object(createPage(window, engine, tools, size));
        QVERIFY(object);
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);

        QVERIFY(!page->property("opened").toBool());
        page->setProperty("opened", true);
        QTRY_VERIFY_WITH_TIMEOUT(page->isVisible(), 2000);
        QCOMPARE(page->property("opened").toBool(), true);

        auto *drawer = page->findChild<QQuickItem *>(QStringLiteral("browserVideoDrawer"));
        QVERIFY(drawer);
        // 关闭时抽屉停在父项右边界之外，打开后整块滑进视口。
        QCOMPARE(drawer->x(), page->width());
        page->setProperty("drawerOpen", true);
        QTRY_COMPARE_WITH_TIMEOUT(drawer->x(), page->width() - drawer->width(), 2000);
        // 抽屉拉出来之后，空态（候选为 0）必须是可见的。
        auto *empty = page->findChild<QQuickItem *>(QStringLiteral("browserVideoEmpty"));
        QVERIFY(empty);
        QTRY_VERIFY_WITH_TIMEOUT(empty->isVisible(), 2000);
        page->setProperty("drawerOpen", false);
        QTRY_COMPARE_WITH_TIMEOUT(drawer->x(), page->width(), 2000);

        // 关闭播放层：整层退回不可见（300ms 淡出）。
        page->setProperty("opened", false);
        QTRY_VERIFY_WITH_TIMEOUT(!page->isVisible(), 2000);
    }

    void outputFormats() {
        const QSize size(1024, 600);
        BrowserVideoTools tools;
        QQuickWindow window;
        QQmlEngine engine;
        QScopedPointer<QObject> object(createPage(window, engine, tools, size));
        QVERIFY(object);
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);
        page->setProperty("opened", true);
        page->setProperty("drawerOpen", true);

        // 三档规格全保留（480p/720p/1080p），与原播放器一致。
        auto *formats = page->findChild<QObject *>(QStringLiteral("browserVideoFormatSelector"));
        QVERIFY(formats);
        QCOMPARE(formats->property("count").toInt(), 3);
        QCOMPARE(page->property("outputHeight").toInt(), 480);

        auto *warning = page->findChild<QObject *>(QStringLiteral("browserVideoHighOutputWarning"));
        QVERIFY(warning);
        QVERIFY(QMetaObject::invokeMethod(page, "chooseOutputHeight", Q_ARG(QVariant, QVariant(720))));
        QCOMPARE(page->property("outputHeight").toInt(), 720);
        // 1080p 要显式确认，不能因为点错就切过去。
        QVERIFY(QMetaObject::invokeMethod(page, "chooseOutputHeight", Q_ARG(QVariant, QVariant(1080))));
        QTRY_VERIFY(warning->property("visible").toBool());
        QCOMPARE(page->property("outputHeight").toInt(), 720);
        auto *cancel = page->findChild<QQuickItem *>(QStringLiteral("browserVideoHighOutputCancel"));
        QVERIFY(cancel);
        QMetaObject::invokeMethod(cancel, "clicked");
        QTRY_VERIFY(!warning->property("visible").toBool());
        QCOMPARE(page->property("outputHeight").toInt(), 720);
    }

    // 截图留证：打开播放层 + 拉出抽屉 + 填入三个候选（一个 blob: 置灰），
    // 用 TERMINAL_TEST_ARTIFACTS 指定输出目录时落盘。offscreen 平台grabWindow
    // 拿不到图，这条只在真实平台上产出。
    void screenshotLayout() {
        const QSize size(1024, 600);
        BrowserVideoTools tools;
        QQuickWindow window;
        QQmlEngine engine;
        QScopedPointer<QObject> object(createPage(window, engine, tools, size));
        QVERIFY(object);
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);

        QVariantList list;
        for (int i = 0; i < 3; ++i) {
            QVariantMap item;
            item["src"] = QStringLiteral("https://example.invalid/v%1.mp4").arg(i + 1);
            item["label"] = QStringLiteral("视频 %1").arg(i + 1);
            item["w"] = 640 - i * 40;
            item["h"] = 360 - i * 20;
            item["vw"] = 1280 - i * 80;
            item["vh"] = 720 - i * 40;
            item["duration"] = 95 + i * 40;
            item["blocked"] = (i == 2);
            list.append(item);
        }
        page->setProperty("candidates", list);
        page->setProperty("pageTitle", QStringLiteral("示例站点 - 一个演示用的长标题"));
        page->setProperty("pageHost", QStringLiteral("example.invalid"));
        page->setProperty("opened", true);
        page->setProperty("drawerOpen", true);
        QTRY_VERIFY_WITH_TIMEOUT(page->isVisible(), 2000);
        QTest::qWait(600); // 等抽屉滑入与候选委托建好

        const QString artifacts = qEnvironmentVariable("TERMINAL_TEST_ARTIFACTS");
        if (artifacts.isEmpty())
            return;
        const QImage image = window.grabWindow();
        if (image.isNull()) {
            qInfo("Window screenshot unavailable on this platform; layout assertions still ran.");
            return;
        }
        QVERIFY(image.save(artifacts + QString("/browser-video-%1x%2.png").arg(size.width()).arg(size.height())));
    }

    // 收起 ≠ 结束：收起后会话还在（可以续播），结束才清掉。
    void sessionLifecycle() {
        const QSize size(1024, 600);
        BrowserVideoTools tools;
        QQuickWindow window;
        QQmlEngine engine;
        QScopedPointer<QObject> object(createPage(window, engine, tools, size));
        QVERIFY(object);
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);

        page->setProperty("sessionActive", true);
        page->setProperty("opened", true);
        QTRY_VERIFY_WITH_TIMEOUT(page->isVisible(), 2000);

        // 收起：层不可见，但会话仍然活着。
        page->setProperty("opened", false);
        QTRY_VERIFY_WITH_TIMEOUT(!page->isVisible(), 2000);
        QVERIFY(page->property("sessionActive").toBool());

        // 继续观看：重新展开，会话不变。
        page->setProperty("opened", true);
        QTRY_VERIFY_WITH_TIMEOUT(page->isVisible(), 2000);
        QVERIFY(page->property("sessionActive").toBool());

        // 结束：会话清零，播放源也清空。
        QVERIFY(QMetaObject::invokeMethod(page, "endSession"));
        QVERIFY(!page->property("sessionActive").toBool());
        QCOMPARE(page->property("currentSrc").toString(), QString());
    }

    // 播放失败面板：中文说明 + 重试/下一个两个出口。
    void errorPane() {
        const QSize size(1024, 600);
        BrowserVideoTools tools;
        QQuickWindow window;
        QQmlEngine engine;
        QScopedPointer<QObject> object(createPage(window, engine, tools, size));
        QVERIFY(object);
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);
        page->setProperty("opened", true);

        auto *pane = page->findChild<QQuickItem *>(QStringLiteral("browserVideoErrorPane"));
        QVERIFY(pane);
        QVERIFY(!pane->isVisible());
        page->setProperty("playbackError", QStringLiteral("测试错误"));
        QTRY_VERIFY_WITH_TIMEOUT(pane->isVisible(), 2000);
        QVERIFY(page->findChild<QQuickItem *>(QStringLiteral("browserVideoRetry")));
        QVERIFY(page->findChild<QQuickItem *>(QStringLiteral("browserVideoNextCandidate")));
    }

    // 空态里的「打开视频列表」按钮必须真的能点开抽屉。
    // 回归背景：视频区有一层全屏 MouseArea(z:1) 做点击唤出控件，空态容器
    // 原来 z 是默认 0，按钮点击被那层吃掉，表现为「点了没反应」。
    void emptyStateButtonOpensDrawer() {
        const QSize size(1024, 600);
        BrowserVideoTools tools;
        QQuickWindow window;
        QQmlEngine engine;
        QScopedPointer<QObject> object(createPage(window, engine, tools, size));
        QVERIFY(object);
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);
        page->setProperty("opened", true);
        QTRY_VERIFY_WITH_TIMEOUT(page->isVisible(), 2000);

        auto *button = page->findChild<QObject *>(QStringLiteral("browserVideoEmptyOpenList"));
        QVERIFY(button);
        auto *drawer = page->findChild<QQuickItem *>(QStringLiteral("browserVideoDrawer"));
        QVERIFY(drawer);
        QCOMPARE(drawer->x(), page->width());          // 抽屉初始在右边界外

        QVERIFY(QMetaObject::invokeMethod(button, "clicked"));   // 等价于用户点击
        QVERIFY(page->property("drawerOpen").toBool());
        QTRY_COMPARE_WITH_TIMEOUT(drawer->x(), page->width() - drawer->width(), 2000);
    }

    void blockedCandidatesAreInert() {
        const QSize size(1024, 600);
        BrowserVideoTools tools;
        QQuickWindow window;
        QQmlEngine engine;
        QScopedPointer<QObject> object(createPage(window, engine, tools, size));
        QVERIFY(object);
        auto *page = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(page);

        // blob: 分片在网页内部生成，真实地址拿不到；标成 blocked 并置灰。
        QVariantList list;
        QVariantMap playable;
        playable["src"] = QStringLiteral("https://example.invalid/a.mp4");
        playable["label"] = QStringLiteral("视频 1");
        playable["blocked"] = false;
        list.append(playable);
        QVariantMap blocked;
        blocked["src"] = QStringLiteral("blob:https://example.invalid/1234");
        blocked["label"] = QStringLiteral("视频 2");
        blocked["blocked"] = true;
        list.append(blocked);
        page->setProperty("candidates", list);

        auto *view = page->findChild<QObject *>(QStringLiteral("browserVideoList"));
        QVERIFY(view);
        QTRY_COMPARE(view->property("count").toInt(), 2);
        QCOMPARE(page->property("playableCount").toInt(), 1);
        // blocked 项点不动：playAt 返回 false，且不设置播放源。
        QVariant played;
        QVERIFY(QMetaObject::invokeMethod(page, "playAt", Q_RETURN_ARG(QVariant, played), Q_ARG(QVariant, QVariant(1))));
        QVERIFY(!played.toBool());
        QCOMPARE(page->property("currentSrc").toString(), QString());
    }
};

// 和 video_player_ui_test 一样自己写 main：QML 模块 "Terminal.Native" 由
// initializeTerminalUi() 注册，QTEST_MAIN 会跳过这一步，加载时直接报
// 「module is not installed」。
int main(int argc, char **argv) {
    QGuiApplication app(argc, argv);
    QQuickStyle::setStyle(QStringLiteral("Material"));
    initializeTerminalUi();
    BrowserVideoUiTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "browser_video_player_ui_test.moc"
