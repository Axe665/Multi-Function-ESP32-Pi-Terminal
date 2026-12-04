// 首次管理员初始化（src/app/AdminInitializer.*）的返回码与副作用回归。
//
// run() 是纯进程内调用，只依赖：
//   · QCommandLineParser（用 TerminalOptions::configure 构造真实选项表）；
//   · UserService（默认注册表路径 = QStandardPaths::AppConfigLocation/users.json）；
//   · stdin（--init-pin-stdin 或交互分支）。
//
// 隔离：每条用例把 XDG_* 全部指到新的 QTemporaryDir；init() 里先确认
// UserService().path() 真的落在临时目录，否则 QSKIP——绝不把管理员写进真实配置。
// stdin 用 std::freopen 重定向到临时文件（先断到 /dev/null，避免 TTY 阻塞）。
#include "app/AdminInitializer.h"
#include "app/TerminalOptions.h"
#include "security/UserService.h"

#include <QtTest>

#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <cstdio>

class AdminInitializerTest final : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir *root_ = nullptr;

    static void redirectStdinToDevNull()
    {
        if (std::freopen("/dev/null", "r", stdin) != nullptr)
            clearerr(stdin);
    }

    bool feedStdin(const QByteArray &content)
    {
        const QString path = root_->filePath(QStringLiteral("stdin.txt"));
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return false;
        if (file.write(content) != content.size())
            return false;
        file.close();
        // 每次 freopen 都会丢弃 FILE* 的旧缓冲与 EOF 标志，模拟一次新的输入会话。
        if (std::freopen(QFile::encodeName(path).constData(), "r", stdin) == nullptr)
            return false;
        clearerr(stdin);
        return true;
    }

private slots:
    void initTestCase()
    {
        // 注意：这里**不**调用 QStandardPaths::setTestModeEnabled(true)。
        // Qt 的 test mode 会把 GenericConfigLocation 固定成 ~/.qttest/config，
        // 反而忽略 XDG_CONFIG_HOME，导致用例无法逐条隔离。
        redirectStdinToDevNull();
    }

    void init()
    {
        // 先断开上一条用例的 stdin 文件，否则临时目录删不掉（fd 仍打开）。
        redirectStdinToDevNull();
        delete root_;
        root_ = new QTemporaryDir;
        QVERIFY2(root_ != nullptr && root_->isValid(), "无法创建隔离目录");

        qputenv("XDG_CONFIG_HOME", QFile::encodeName(root_->path() + QStringLiteral("/config")));
        qputenv("XDG_DATA_HOME", QFile::encodeName(root_->path() + QStringLiteral("/data")));
        qputenv("XDG_CACHE_HOME", QFile::encodeName(root_->path() + QStringLiteral("/cache")));
        qputenv("XDG_STATE_HOME", QFile::encodeName(root_->path() + QStringLiteral("/state")));

        // 安全检查：AppConfigLocation 必须跟着 XDG_CONFIG_HOME 走。
        const security::UserService probe;
        if (!probe.path().startsWith(root_->path())) {
            QSKIP(qPrintable(QStringLiteral("QStandardPaths 未跟随 XDG_CONFIG_HOME（%1），"
                                            "跳过后面的写操作以免污染真实配置")
                                 .arg(probe.path())));
        }
    }

    void cleanupTestCase()
    {
        redirectStdinToDevNull();
        delete root_;
        root_ = nullptr;
    }

    // 未请求 --init-admin：返回 -1，调用方继续正常启动；不创建注册表。
    void notRequestedReturnsMinusOneWithoutSideEffects()
    {
        QCommandLineParser parser;
        TerminalOptions::configure(parser);
        QVERIFY2(parser.parse({QStringLiteral("orange_pi_terminal")}),
                 qPrintable(parser.errorText()));

        QCOMPARE(AdminInitializer::run(parser), -1);

        const security::UserService users;
        QVERIFY2(!QFile::exists(users.path()),
                 qPrintable(QStringLiteral("未请求初始化却创建了注册表：%1").arg(users.path())));
    }

    // 空注册表 + --init-pin-stdin：建出唯一管理员，并附带一次性恢复码。
    void createsFirstAdministratorFromStdin()
    {
        QVERIFY(feedStdin("123456\n"));

        QCommandLineParser parser;
        TerminalOptions::configure(parser);
        QVERIFY2(parser.parse({QStringLiteral("orange_pi_terminal"),
                               QStringLiteral("--init-admin"), QStringLiteral("Alice"),
                               QStringLiteral("--init-pin-stdin")}),
                 qPrintable(parser.errorText()));

        QCOMPARE(AdminInitializer::run(parser), 0);

        const security::UserService users;
        QVERIFY2(QFile::exists(users.path()), qPrintable(users.path()));
        const QList<security::UserService::PublicUser> list = users.listUsers();
        QCOMPARE(list.size(), 1);
        QCOMPARE(list.first().displayName, QStringLiteral("Alice"));
        QVERIFY2(list.first().admin, "首次初始化出来的账户不是管理员");
        QVERIFY2(users.hasAdminUser(), "注册表里没有可用管理员");
        // 报告 §6.2/§7.2：首次初始化必须给离线恢复路径。
        QVERIFY2(users.hasRecoveryCode(list.first().userId), "首次管理员缺少恢复码");
    }

    // 已有管理员：拒绝（返回 2），且不覆盖现有记录。
    void refusesWhenAdministratorAlreadyExists()
    {
        {
            security::UserService seed;
            QVERIFY2(!seed.hasAnyUser(), "用例起始注册表应为空");
            const QString id = seed.createInitialAdmin(QStringLiteral("Existing"),
                                                       QStringLiteral("654321"));
            QVERIFY2(!id.isEmpty(), "预置管理员失败");
        }

        QVERIFY(feedStdin("999999\n"));
        QCommandLineParser parser;
        TerminalOptions::configure(parser);
        QVERIFY2(parser.parse({QStringLiteral("orange_pi_terminal"),
                               QStringLiteral("--init-admin"), QStringLiteral("Alice"),
                               QStringLiteral("--init-pin-stdin")}),
                 qPrintable(parser.errorText()));

        QCOMPARE(AdminInitializer::run(parser), 2);

        const security::UserService users;
        const QList<security::UserService::PublicUser> list = users.listUsers();
        QCOMPARE(list.size(), 1);
        QCOMPARE(list.first().displayName, QStringLiteral("Existing"));
    }

    // 空显示名：返回 2，不落盘任何用户。
    void emptyDisplayNameIsRejected()
    {
        QVERIFY(feedStdin("123456\n"));
        QCommandLineParser parser;
        TerminalOptions::configure(parser);
        QVERIFY2(parser.parse({QStringLiteral("orange_pi_terminal"),
                               QStringLiteral("--init-admin"), QStringLiteral("   "),
                               QStringLiteral("--init-pin-stdin")}),
                 qPrintable(parser.errorText()));

        QCOMPARE(AdminInitializer::run(parser), 2);

        const security::UserService users;
        QVERIFY2(!users.hasAnyUser(), "空显示名却创建了用户");
    }

    // PIN 不足 6 位：UserService 拒绝，run() 返回 3，不落盘。
    void shortPinFailsWithoutCreatingUser()
    {
        QVERIFY(feedStdin("12345\n"));
        QCommandLineParser parser;
        TerminalOptions::configure(parser);
        QVERIFY2(parser.parse({QStringLiteral("orange_pi_terminal"),
                               QStringLiteral("--init-admin"), QStringLiteral("Bob"),
                               QStringLiteral("--init-pin-stdin")}),
                 qPrintable(parser.errorText()));

        QCOMPARE(AdminInitializer::run(parser), 3);

        const security::UserService users;
        QVERIFY2(!users.hasAnyUser(), "PIN 不合规却创建了用户");
    }

    // 不带 --init-pin-stdin 的交互分支：实现直接读 stdin，没有 isatty 检查
    // （AdminInitializer.cpp:39-46 的注释说「TTY 不可用时拒绝」，代码里没有）。
    // 这里用普通文件模拟非 TTY 输入，锁定「非 TTY 也照读」的现状。
    void interactiveBranchReadsNonTtyStdin()
    {
        QVERIFY(feedStdin("123456\n"));
        QCommandLineParser parser;
        TerminalOptions::configure(parser);
        QVERIFY2(parser.parse({QStringLiteral("orange_pi_terminal"),
                               QStringLiteral("--init-admin"), QStringLiteral("Carol")}),
                 qPrintable(parser.errorText()));

        QCOMPARE(AdminInitializer::run(parser), 0);

        const security::UserService users;
        const QList<security::UserService::PublicUser> list = users.listUsers();
        QCOMPARE(list.size(), 1);
        QCOMPARE(list.first().displayName, QStringLiteral("Carol"));
    }

    // 注册表里只剩普通用户（管理员被删）：AdminInitializer 用 hasAnyUser() 拒绝，
    // 而 UserService::createInitialAdmin 用的是 hasAdminUser()（允许重建）。
    // 两层判断不一致，这里锁住实际行为并标明差异，避免改成「按意图」时无声回归。
    void normalUserWithoutAdministratorIsStillRefused()
    {
        security::UserService users;
        const QString adminId = users.createInitialAdmin(QStringLiteral("Admin"),
                                                         QStringLiteral("111111"));
        QVERIFY2(!adminId.isEmpty(), "预置管理员失败");
        const QString memberId = users.createUser(adminId, QStringLiteral("Member"),
                                                  QStringLiteral("222222"));
        QVERIFY2(!memberId.isEmpty(), "预置普通用户失败");
        QVERIFY2(users.removeRecord(adminId), "移除管理员失败");
        QVERIFY2(!users.hasAdminUser(), "注册表里仍有管理员");
        QVERIFY2(users.hasAnyUser(), "普通用户记录丢失");

        QVERIFY(feedStdin("333333\n"));
        QCommandLineParser parser;
        TerminalOptions::configure(parser);
        QVERIFY2(parser.parse({QStringLiteral("orange_pi_terminal"),
                               QStringLiteral("--init-admin"), QStringLiteral("NewAdmin"),
                               QStringLiteral("--init-pin-stdin")}),
                 qPrintable(parser.errorText()));

        // hasAnyUser() 分支：返回 2，而不是像 UserService 那样允许重建管理员。
        QCOMPARE(AdminInitializer::run(parser), 2);
        const QList<security::UserService::PublicUser> list = users.listUsers();
        QCOMPARE(list.size(), 1);
        QCOMPARE(list.first().displayName, QStringLiteral("Member"));
    }
};

QTEST_GUILESS_MAIN(AdminInitializerTest)
#include "admin_initializer_test.moc"
