// 命令行选项表（src/app/TerminalOptions.*）的解析回归。
//
// 被测类的全部职责是 **注册选项**（TerminalOptions.cpp:7-57 只有一个 configure()）；
// 取值之后的合法性/互斥/优先级分散在消费方，且都在内联代码里：
//   · --window-size 的 "WxH" 校正在 TerminalRuntime.cpp:46-56（需要 QQuickWindow）；
//   · --preview-page / --preview-settings / --preview-panel / --debug-click 的
//     语义在 DiagnosticRunner.cpp:311-421（需要 root + QQuickWindow）；
//   · --user-rotate 在 HeadlessMain.cpp:76-102，由 TERMINAL_ALLOW_USER_ROTATE 宏控制；
//   · 主程序没有 --headless 这个开关（无头形态是独立可执行
//     orange_pi_terminal_headless，见 CMakeLists.txt:262）。
// 因此本文件锁死「这一层实际能保证的东西」：选项名、值名、缺值/未知选项的失败、
// 以及参数被原样传给消费方（不做校验）。
#include "app/TerminalOptions.h"

#include <QtTest>

#include <QCommandLineParser>
#include <QHash>

namespace {

struct Parsed
{
    bool ok = false;
    QString error;
    QHash<QString, QString> values;
    QHash<QString, bool> set;
};

Parsed parseCli(const QStringList &arguments, const QStringList &valueOptions = {},
                const QStringList &flagOptions = {})
{
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("orpi-test"));
    TerminalOptions::configure(parser);

    Parsed parsed;
    parsed.ok = parser.parse(arguments);
    parsed.error = parser.errorText();
    for (const QString &name : valueOptions)
        parsed.values.insert(name, parser.value(name));
    for (const QString &name : flagOptions)
        parsed.set.insert(name, parser.isSet(name));
    return parsed;
}

}  // namespace

class TerminalOptionsTest final : public QObject
{
    Q_OBJECT

private slots:
    // 解析层原样传值：--window-size 的合法性不在 TerminalOptions。
    void windowSizeIsPassedThroughUnvalidated()
    {
        const Parsed spaced =
            parseCli({QStringLiteral("orange_pi_terminal"), QStringLiteral("--window-size"),
                      QStringLiteral("1024x600")},
                     {QStringLiteral("window-size")});
        QVERIFY2(spaced.ok, qPrintable(spaced.error));
        QCOMPARE(spaced.values.value(QStringLiteral("window-size")), QStringLiteral("1024x600"));

        const Parsed equals =
            parseCli({QStringLiteral("orange_pi_terminal"), QStringLiteral("--window-size=800x480")},
                     {QStringLiteral("window-size")});
        QVERIFY2(equals.ok, qPrintable(equals.error));
        QCOMPARE(equals.values.value(QStringLiteral("window-size")), QStringLiteral("800x480"));

        // 非法格式同样被接受——这证明校正在 TerminalRuntime.cpp:46-56，
        // 而不是在这里（改这里不会让 --window-size big 变成钳制值）。
        const Parsed malformed =
            parseCli({QStringLiteral("orange_pi_terminal"), QStringLiteral("--window-size"),
                      QStringLiteral("big")},
                     {QStringLiteral("window-size")});
        QVERIFY2(malformed.ok, qPrintable(malformed.error));
        QCOMPARE(malformed.values.value(QStringLiteral("window-size")), QStringLiteral("big"));
    }

    // --preview-page 4 与 --preview-settings 2 可以同时出现；后者不依赖前者
    // 在解析层（依赖关系在 DiagnosticRunner.cpp:388-394 的 preview-page 分支里）。
    void previewOptionsParseIndependently()
    {
        const Parsed combined = parseCli(
            {QStringLiteral("orange_pi_terminal"), QStringLiteral("--preview-page"),
             QStringLiteral("4"), QStringLiteral("--preview-settings"), QStringLiteral("2"),
             QStringLiteral("--preview-panel"), QStringLiteral("wifi")},
            {QStringLiteral("preview-page"), QStringLiteral("preview-settings"),
             QStringLiteral("preview-panel")});
        QVERIFY2(combined.ok, qPrintable(combined.error));
        QCOMPARE(combined.values.value(QStringLiteral("preview-page")), QStringLiteral("4"));
        QCOMPARE(combined.values.value(QStringLiteral("preview-settings")), QStringLiteral("2"));
        QCOMPARE(combined.values.value(QStringLiteral("preview-panel")), QStringLiteral("wifi"));

        // 只给 --preview-settings：解析层不报错；消费方只在 --preview-page 存在时读它。
        const Parsed settingsOnly =
            parseCli({QStringLiteral("orange_pi_terminal"), QStringLiteral("--preview-settings"),
                      QStringLiteral("3")},
                     {QStringLiteral("preview-settings")});
        QVERIFY2(settingsOnly.ok, qPrintable(settingsOnly.error));
        QCOMPARE(settingsOnly.values.value(QStringLiteral("preview-settings")),
                 QStringLiteral("3"));

        // 非数字也原样传下去：DiagnosticRunner 用 toInt()，不校验。
        const Parsed nonNumeric =
            parseCli({QStringLiteral("orange_pi_terminal"), QStringLiteral("--preview-page"),
                      QStringLiteral("settings")},
                     {QStringLiteral("preview-page")});
        QVERIFY2(nonNumeric.ok, qPrintable(nonNumeric.error));
        QCOMPARE(nonNumeric.values.value(QStringLiteral("preview-page")),
                 QStringLiteral("settings"));
    }

    // --debug-click 支持 "x,y;x,y;…" 序列；切分在 DiagnosticRunner.cpp:311-318。
    void debugClickKeepsRawSequence()
    {
        const QString raw = QStringLiteral("100,200;300,400");
        const Parsed parsed =
            parseCli({QStringLiteral("orange_pi_terminal"), QStringLiteral("--debug-click"), raw},
                     {QStringLiteral("debug-click")});
        QVERIFY2(parsed.ok, qPrintable(parsed.error));
        QCOMPARE(parsed.values.value(QStringLiteral("debug-click")), raw);
    }

    // 值型选项缺值必须失败，且错误信息可读（否则会静默用空路径截图）。
    void missingValueIsRejected()
    {
        const Parsed missing = parseCli(
            {QStringLiteral("orange_pi_terminal"), QStringLiteral("--screenshot")},
            {QStringLiteral("screenshot")});
        QVERIFY2(!missing.ok, "缺值的 --screenshot 不应解析成功");
        QVERIFY2(!missing.error.isEmpty(), "缺值错误没有可读的 errorText");
        QVERIFY2(missing.values.value(QStringLiteral("screenshot")).isEmpty(),
                 qPrintable(QStringLiteral("缺值时仍取到值：")
                                + missing.values.value(QStringLiteral("screenshot"))));
    }

    // 主程序没有 --headless / --user-rotate：它们分别属于独立可执行与
    // HeadlessMain 的宏控参数（打断言是为了防止将来把它们误注册进主程序）。
    void headlessAndUserRotateAreNotRegistered()
    {
        const QStringList absent{QStringLiteral("--headless"), QStringLiteral("--user-rotate")};
        for (const QString &name : absent) {
            const Parsed parsed =
                parseCli({QStringLiteral("orange_pi_terminal"), name});
            QVERIFY2(!parsed.ok,
                     qPrintable(QStringLiteral("%1 不应出现在 TerminalOptions 中").arg(name)));
            QVERIFY2(!parsed.error.isEmpty(),
                     qPrintable(QStringLiteral("%1 被拒但没有 errorText").arg(name)));
        }
    }

    // 无值开关与值型选项的边界：开关不带值可以解析；带值的选项必须给值。
    void flagsAndValueOptionsFollowTable()
    {
        const Parsed flags = parseCli(
            {QStringLiteral("orange_pi_terminal"), QStringLiteral("--demo"),
             QStringLiteral("--no-login"), QStringLiteral("--skip-onboarding"),
             QStringLiteral("--keep-stale-data"), QStringLiteral("--render-benchmark")},
            {}, {QStringLiteral("demo"), QStringLiteral("no-login"),
                 QStringLiteral("skip-onboarding"), QStringLiteral("keep-stale-data"),
                 QStringLiteral("render-benchmark")});
        QVERIFY2(flags.ok, qPrintable(flags.error));
        for (auto it = flags.set.constBegin(); it != flags.set.constEnd(); ++it)
            QVERIFY2(it.value(), qPrintable(QStringLiteral("开关未置位：%1").arg(it.key())));

        const Parsed values = parseCli(
            {QStringLiteral("orange_pi_terminal"), QStringLiteral("--screenshot"),
             QStringLiteral("/tmp/orpi.png"), QStringLiteral("--metrics"),
             QStringLiteral("/tmp/orpi.json"), QStringLiteral("--init-admin"),
             QStringLiteral("Alice"), QStringLiteral("--init-pin-stdin")},
            {QStringLiteral("screenshot"), QStringLiteral("metrics"),
             QStringLiteral("init-admin")},
            {QStringLiteral("init-pin-stdin")});
        QVERIFY2(values.ok, qPrintable(values.error));
        QCOMPARE(values.values.value(QStringLiteral("screenshot")), QStringLiteral("/tmp/orpi.png"));
        QCOMPARE(values.values.value(QStringLiteral("metrics")), QStringLiteral("/tmp/orpi.json"));
        QCOMPARE(values.values.value(QStringLiteral("init-admin")), QStringLiteral("Alice"));
        QVERIFY2(values.set.value(QStringLiteral("init-pin-stdin")), "--init-pin-stdin 未置位");
    }

    // -c 是 --config 的短别名（产品配置 JSON）。
    void configShortAliasWorks()
    {
        const Parsed parsed = parseCli(
            {QStringLiteral("orange_pi_terminal"), QStringLiteral("-c"),
             QStringLiteral("/tmp/product.json")},
            {QStringLiteral("config")});
        QVERIFY2(parsed.ok, qPrintable(parsed.error));
        QCOMPARE(parsed.values.value(QStringLiteral("config")), QStringLiteral("/tmp/product.json"));
    }

    // helpText 是这份选项表的对外文档；每条关键选项都必须出现。
    void helpTextListsRegisteredOptions()
    {
        QCommandLineParser parser;
        TerminalOptions::configure(parser);
        const QString help = parser.helpText();

        const QStringList expected{
            QStringLiteral("--window-size"),      QStringLiteral("--preview-page"),
            QStringLiteral("--preview-settings"), QStringLiteral("--preview-panel"),
            QStringLiteral("--debug-click"),      QStringLiteral("--screenshot"),
            QStringLiteral("--metrics"),          QStringLiteral("--init-admin"),
            QStringLiteral("--init-pin-stdin"),   QStringLiteral("--skip-onboarding"),
            QStringLiteral("--keep-stale-data"),  QStringLiteral("--list-tests")};
        for (const QString &option : expected) {
            QVERIFY2(help.contains(option),
                     qPrintable(QStringLiteral("helpText 缺少 %1").arg(option)));
        }
        // 值名也要在 help 里可见（<size> / <path> 这类占位是使用者的唯一提示）。
        QVERIFY2(help.contains(QStringLiteral("--window-size <size>")),
                 qPrintable(help));
        QVERIFY2(help.contains(QStringLiteral("--screenshot <path>")),
                 qPrintable(help));
        QVERIFY2(help.contains(QStringLiteral("--init-admin <display-name>")),
                 qPrintable(help));
    }
};

QTEST_GUILESS_MAIN(TerminalOptionsTest)
#include "terminal_options_test.moc"
