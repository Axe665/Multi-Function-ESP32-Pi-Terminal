// 方案 §11.1 无头验收：
//   「无头 headless：不渲染 QML；一个核心轮换 10 用户；库内 10 个隔离用户」
// 与 §0.1「headless 单独 target，不链接 QtQuick/WebEngine」。
//
// 这条以前只能靠人手动跑 tools/sim/issue_records.sh 观察，没有任何自动化断言。
// 这里直接跑真实的无头二进制，检查三件事：
//   1. 二进制不依赖 Qt6Quick / Qt6WebEngine（不渲染 QML）；
//   2. --users 10 --rounds 1 能正常跑完并返回 0；
//   3. 数据根下确实落了 10 个用户库，且每库独立（不同目录、各自有 data.db）。
#include <QtTest>

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>

namespace {

// 读 ldd 输出，判断是否链接了某个库。
QStringList linkedLibraries(const QString &binary)
{
    QProcess process;
    process.start(QStringLiteral("ldd"), {binary});
    if (!process.waitForFinished(20000)) return {};
    return QString::fromUtf8(process.readAllStandardOutput())
        .split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

int countUserDatabases(const QString &root)
{
    const QDir usersDir(root + QStringLiteral("/users"));
    if (!usersDir.exists()) return 0;
    int count = 0;
    for (const QString &entry : usersDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (QFileInfo::exists(usersDir.filePath(entry + QStringLiteral("/data.db")))) ++count;
    }
    return count;
}

}  // namespace

class HeadlessRotationTest : public QObject {
    Q_OBJECT
private slots:
    // §0.1：无头只编 QtCore/QtNetwork，不链接 QML 渲染栈。
    void binaryDoesNotLinkQmlStack()
    {
        const QString binary = QStringLiteral(HEADLESS_BINARY);
        QVERIFY2(QFileInfo::exists(binary), qPrintable(binary));
        const QStringList libs = linkedLibraries(binary);
        QVERIFY2(!libs.isEmpty(), "ldd produced no output");
        const QString all = libs.join(QLatin1Char('\n'));
        QVERIFY2(!all.contains(QStringLiteral("Qt6Quick")),
                 "headless must not link Qt6Quick");
        QVERIFY2(!all.contains(QStringLiteral("Qt6Qml")),
                 "headless must not link Qt6Qml");
        QVERIFY2(!all.contains(QStringLiteral("Qt6WebEngine")),
                 "headless must not link Qt6WebEngine");
    }

    // §11.1：一个核心轮换 10 个用户，库内 10 个互相隔离的用户库。
    void rotatesTenIsolatedUsers()
    {
        const QString binary = QStringLiteral(HEADLESS_BINARY);
        if (!QFileInfo::exists(binary)) QSKIP("headless binary missing");

        QTemporaryDir root;
        QVERIFY(root.isValid());

        QProcess process;
        process.setProcessChannelMode(QProcess::MergedChannels);
        // interval 不能压到 1：AuthService 有「距上次认证结束不足 1 秒即限流」的
        // 终端级节流（PinPolicy::kTerminalMinIntervalMs=1000），配合 PBKDF2 的
        // ~760 ms 会插在边界上，表现为部分用户 RATE_LIMITED、只建出 5 个库。
        // 3 秒既避开限流，又能在半分钟内跑完 10 个用户。
        process.start(binary, {QStringLiteral("--data-root"), root.path(),
                               QStringLiteral("--users"), QStringLiteral("10"),
                               QStringLiteral("--interval"), QStringLiteral("3"),
                               QStringLiteral("--rounds"), QStringLiteral("1")});
        QVERIFY2(process.waitForStarted(15000), "headless did not start");
        QVERIFY2(process.waitForFinished(180000), "headless did not finish in time");

        const QString output = QString::fromUtf8(process.readAll());
        QVERIFY2(process.exitStatus() == QProcess::NormalExit,
                 qPrintable(QStringLiteral("headless crashed: %1").arg(output.right(800))));
        QCOMPARE(process.exitCode(), 0);

        // 用户数按参数建满，并且真的轮换过（日志里有 active user 行）。
        QVERIFY2(output.contains(QStringLiteral("用户数=10")),
                 qPrintable(QStringLiteral("user count not honoured: %1").arg(output.left(600))));
        QVERIFY2(output.contains(QStringLiteral("active user=")),
                 "no session rotation happened");

        // 10 个独立库：每个用户目录下都有自己的 data.db。
        const int databases = countUserDatabases(root.path());
        QCOMPARE(databases, 10);
    }
};

QTEST_MAIN(HeadlessRotationTest)
#include "headless_rotation_test.moc"
