// 方案 §11.1 无头验收：不创建 QML 引擎，用同一套 core/security 轮流登录 N 个用户。
// 用法：
//   orange_pi_terminal_headless --data-root /tmp/orpi-headless --users 10 \
//       --interval 30 --pin 246810 --rounds 1
#include "core/ConnectionManager.h"
#include "i18n/Translations.h"
#include "core/HypervisorClient.h"
#include "core/ModuleDataApi.h"
#include "core/PrivacySettings.h"
#include "security/AuditLog.h"
#include "security/AuthService.h"
#include "security/SessionManager.h"
#include "security/UserService.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QStandardPaths>
#include <QEventLoop>
#include <QTimer>

#include <cstdio>

#include <QFile>

namespace {
qint64 selfRssKb()
{
    QFile file(QStringLiteral("/proc/self/status"));
    if (!file.open(QIODevice::ReadOnly)) return -1;
    for (const QByteArray &line : file.readAll().split('\n')) {
        if (line.startsWith("VmRSS:")) {
            const QList<QByteArray> parts = line.mid(6).trimmed().split(' ');
            bool ok = false;
            const qint64 value = parts.value(0).toLongLong(&ok);
            return ok ? value : -1;
        }
    }
    return -1;
}

void logLine(const QString &message)
{
    std::fprintf(stderr, "[%s] %s\n",
                 qPrintable(QDateTime::currentDateTime().toString(Qt::ISODate)), qPrintable(message));
    std::fflush(stderr);
}
}  // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("orange_pi_terminal_headless"));
    QCoreApplication::setApplicationVersion(QStringLiteral("1.0"));

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Orange Pi Terminal headless core（无 QML；轮换用户做稳定性验收）"));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption rootOption(QStringLiteral("data-root"),
                                        QStringLiteral("用户注册表与库根目录"),
                                        QStringLiteral("path"));
    const QCommandLineOption usersOption(QStringLiteral("users"),
                                         QStringLiteral("用户数（默认 10）"), QStringLiteral("n"),
                                         QStringLiteral("10"));
    const QCommandLineOption intervalOption(QStringLiteral("interval"),
                                            QStringLiteral("轮换间隔秒（默认 30）"),
                                            QStringLiteral("seconds"), QStringLiteral("30"));
    const QCommandLineOption pinOption(QStringLiteral("pin"),
                                       QStringLiteral("演示 PIN（默认 246810，至少 6 位）"),
                                       QStringLiteral("pin"), QStringLiteral("246810"));
    const QCommandLineOption roundsOption(QStringLiteral("rounds"),
                                          QStringLiteral("轮换轮数；0 = 无限（默认 0）"),
                                          QStringLiteral("n"), QStringLiteral("0"));
    // 方案 §5.10：测试构建才有 --user-rotate；生产构建必须拒绝。
    const QCommandLineOption rotateOption(
        QStringLiteral("user-rotate"),
        QStringLiteral("test-only：逗号分隔的用户 ID 列表，只轮换这些人"),
        QStringLiteral("list"));
    // 方案 §5.10/§13.1：无头机的桥板由 mock_bridge_multi 顶替，走真实 PTY。
    // 缺省不打开：数据库轮换验收（headless_rotation）不需要模块链路。
    const QCommandLineOption bridgeDeviceOption(
        QStringLiteral("bridge-device"),
        QStringLiteral("控制桥设备路径（PTY/串口）；接 mock_bridge_multi 时传 PTY 从属端"),
        QStringLiteral("path"));
    const QCommandLineOption moduleConfigOption(
        QStringLiteral("module-config"),
        QStringLiteral("模块 profiles/handshake 配置 JSON（可选，ConnectionManager::configure）"),
        QStringLiteral("path"));
    parser.addOption(rootOption);
    parser.addOption(usersOption);
    parser.addOption(intervalOption);
    parser.addOption(pinOption);
    parser.addOption(roundsOption);
    parser.addOption(rotateOption);
    parser.addOption(bridgeDeviceOption);
    parser.addOption(moduleConfigOption);
    parser.process(app);
#if !defined(TERMINAL_ALLOW_USER_ROTATE) || TERMINAL_ALLOW_USER_ROTATE == 0
    if (parser.isSet(rotateOption)) {
        qCritical().noquote() << i18n::t(QStringLiteral("headless: --user-rotate 只在测试构建可用"));
        return 2;
    }
#endif

    const QString root = parser.isSet(rootOption)
        ? parser.value(rootOption)
        : QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    QDir().mkpath(root);
    // 用户库跟随 data-root，避免无头验收写到真实用户目录。
    qputenv("ORANGE_PI_USER_DB_ROOT", (root + QStringLiteral("/users")).toUtf8());
    const int userCount = qMax(1, parser.value(usersOption).toInt());
    const int intervalSeconds = qMax(1, parser.value(intervalOption).toInt());
    const int rounds = qMax(0, parser.value(roundsOption).toInt());
    const QString pin = parser.value(pinOption);

    security::UserService users(root + QStringLiteral("/users.json"));
    security::AuthService auth(users);
    security::SessionManager session(&users, &auth);
    // 方案 §5.10：无头构建只加载 QtCore/QtNetwork、ModuleManager、ModuleDataApi、
    // HypervisorBridge。ModuleManager 由 ConnectionManager 持有，headless 以前
    // 完全没构造它——mock_bridge_multi 的 attach 事件没有消费者，模块链路等于
    // 没跑。这里接进来但不创建 QML 引擎（仍不链接 QtQuick/Qml）；
    // 只有给了 --bridge-device 才真正打开控制桥。
    ConnectionManager connection;
    if (parser.isSet(moduleConfigOption) && !parser.value(moduleConfigOption).isEmpty()) {
        if (connection.configure(parser.value(moduleConfigOption)))
            logLine(i18n::t(QStringLiteral("模块配置已加载：%1")).arg(parser.value(moduleConfigOption)));
        else
            logLine(i18n::t(QStringLiteral("模块配置不可用（继续，模块链路可能无法加载）：%1"))
                        .arg(parser.value(moduleConfigOption)));
    }
    // 模块观测写当前用户的加密库，与 GUI 宿主同一条约定（报告 §6.1）。
    connection.observationSink = [&session](const QString &, double value) {
        return session.recordObservation(QStringLiteral("module"), value);
    };
    QObject::connect(&session, &security::SessionManager::changed, &connection,
                     [&connection, &session] {
        connection.setActiveUserId(session.activeUserId());
    });
    // 无头模式不做网络门控与模块沙箱：只验证核心/HV 链路。

    QString adminId;
    for (const security::UserService::PublicUser &user : users.listUsers()) {
        if (user.admin && !user.disabled) adminId = user.userId;
    }
    if (adminId.isEmpty()) {
        adminId = users.createInitialAdmin(QStringLiteral("Headless Admin"), pin);
        if (adminId.isEmpty()) {
            logLine(i18n::t(QStringLiteral("无法创建初始管理员（PIN 需符合策略）")));
            return 2;
        }
        logLine(i18n::t(QStringLiteral("已创建管理员 %1")).arg(adminId));
    }
    QList<security::UserService::PublicUser> roster = users.listUsers();
    while (roster.size() < userCount) {
        const QString created = users.createUser(adminId,
            QStringLiteral("headless-%1").arg(roster.size() + 1, 2, 10, QLatin1Char('0')), pin);
        if (created.isEmpty()) {
            logLine(i18n::t(QStringLiteral("创建用户失败，停在 %1 个")).arg(roster.size()));
            break;
        }
        roster = users.listUsers();
    }
    if (roster.isEmpty()) {
        logLine(i18n::t(QStringLiteral("没有可用用户")));
        return 2;
    }
    logLine(i18n::t(QStringLiteral("用户数=%1，轮换间隔=%2 s，轮数=%3，根目录=%4"))
                .arg(roster.size())
                .arg(intervalSeconds)
                .arg(rounds == 0 ? QStringLiteral("∞") : QString::number(rounds))
                .arg(root));

    HypervisorClient hypervisor;
    // 方案 §5.10/§11.1：无头验收要产 L2 批次，必须显式开群体分析（默认关），
    // 且只对本次进程生效，不改持久化设置。
    PrivacySettings headlessPrivacy;
    headlessPrivacy.setGroupAnalyticsEnabledForSession(true);
    hypervisor.setPrivacySettings(&headlessPrivacy);
    // 方案 §4.2/§5.10：无头验收也要有数据面——写一条 mock 记录并实时转发给 HV，
    // 否则 5 min 批次与 k≥5 桶永远没有输入。
    ModuleDataApi mockData(83, QStringLiteral("headless-mock"));
    mockData.setRecordSink([&hypervisor](const QVariantMap &row) {
        hypervisor.forwardRecord(row);
    });
    hypervisor.setSessionManager(&session);
    hypervisor.setDatabase(session.database());
    QObject::connect(&hypervisor, &HypervisorClient::stateChanged, &app, [&hypervisor] {
        logLine(QStringLiteral("hypervisor status=%1 error=%2")
                    .arg(hypervisor.status(), hypervisor.lastError()));
    });
    hypervisor.start();

    // 方案 §13.1：无头机用 mock_bridge_multi（PTY）顶替真实桥板。
    // 打开失败只记录并继续跑用户轮换：模块链路不可用不等于验收进程该退出。
    const QString bridgeDevice = parser.value(bridgeDeviceOption);
    if (!bridgeDevice.isEmpty()) {
        if (connection.start(bridgeDevice))
            logLine(i18n::t(QStringLiteral("控制桥已打开：%1")).arg(bridgeDevice));
        else
            logLine(i18n::t(QStringLiteral("控制桥打开失败（模块链路不可用）：%1")).arg(bridgeDevice));
    }

    int index = 0;
    int completedRounds = 0;
    // 方案 §8.3「默认关闭」：无头演示对群体分析的开启也要留审计，不能只改内存开关。
    bool groupAnalyticsAudited = false;
    // 外层轮换定时器在 mock 循环期间暂停，避免 QEventLoop 内重入轮换。
    QTimer timer;
    auto rotate = [&] {
        if (session.loggedIn()) session.logout();
        const auto &user = roster.at(index % roster.size());
        // SessionManager::login 成功返回空串，失败返回错误码。
        const QString error = session.login(user.userId, pin);
        if (!error.isEmpty()) {
            logLine(i18n::t(QStringLiteral("登录失败 user=%1 code=%2")).arg(user.userId, error));
        } else {
            if (!groupAnalyticsAudited && session.database() && session.database()->audit()) {
                session.database()->audit()->record(
                    user.userId, security::AuditAction::SetPrivacy,
                    QStringLiteral("group_analytics=headless build=%1")
                        .arg(QStringLiteral(ORANGE_PI_VERSION)),
                    security::AuditResult::Ok);
                groupAnalyticsAudited = true;
            }
            logLine(QStringLiteral("active user=%1 (%2/%3) db=%4")
                        .arg(user.userId)
                        .arg(index + 1)
                        .arg(roster.size())
                        .arg(session.database() ? QStringLiteral("open") : QStringLiteral("closed")));
            // 方案 §5.10：会话存活期间按 1 Hz 持续注入（默认 30 s = 30 条），
            // 不是一次性 burst；期间事件循环仍在跑，IPC/审计照常处理。
            mockData.setSessionManager(&session);
            mockData.setDatabase(session.database());
            timer.stop();
            const int ticks = qBound(1, intervalSeconds, 300);
            QEventLoop mockLoop;
            QTimer mockTimer;
            int tick = 0;
            QObject::connect(&mockTimer, &QTimer::timeout, &mockLoop, [&] {
                if (tick >= ticks) {
                    mockLoop.quit();
                    return;
                }
                QVariantMap sample;
                sample.insert(QStringLiteral("temperature_c"),
                              21.0 + ((index + tick) % 7) * 0.3);
                sample.insert(QStringLiteral("humidity_rh"), 45.0 + ((index + tick) % 5));
                sample.insert(QStringLiteral("sample_seq"), index * ticks + tick);
                mockData.appendSample(sample);
                // 血压假数据：偏高值触发 bp-systolic-alert/watch，用来验证端侧建议链路。
                QVariantMap blood;
                const bool spike = tick % 2 == 0;
                blood.insert(QStringLiteral("systolic"), spike ? 158 : 126);
                blood.insert(QStringLiteral("diastolic"), spike ? 98 : 82);
                blood.insert(QStringLiteral("pulse"), 86);
                blood.insert(QStringLiteral("unit"), QStringLiteral("mmHg"));
                blood.insert(QStringLiteral("device_model"), QStringLiteral("fake-bp"));
                blood.insert(QStringLiteral("measured_at"), QDateTime::currentMSecsSinceEpoch());
                mockData.appendMeasurement(blood);
                ++tick;
            });
            mockTimer.start(1000);
            mockLoop.exec();
            mockTimer.stop();
            // 方案 §0.2「轮换间隔 30 s，5 min 窗口内每人至少一次」：
            // 每用户占用 = mock 阶段 interval 秒，切换本身不应再等一轮。
            // 原来这里 timer.start() 用默认 interval 又等 interval 秒，
            // 每人实际 2×interval，10 人一轮 10 min —— 5 min 窗口内只有前 5 人，
            // 正好卡在 k=5 的边界上，任一用户登录失败就漏人。
            timer.start(0);
            logLine(QStringLiteral("mock 1Hz forwarded (%1 records/user over %2 s)")
                        .arg(tick)
                        .arg(ticks));
        }
        ++index;
        if (index % roster.size() == 0) {
            ++completedRounds;
            if (rounds > 0 && completedRounds >= rounds) {
                logLine(QStringLiteral("rss_kb=%1").arg(selfRssKb()));
                logLine(i18n::t(QStringLiteral("完成 %1 轮，退出")).arg(completedRounds));
                session.logout();
                QTimer::singleShot(0, &app, &QCoreApplication::quit);
            }
        }
    };

    timer.setInterval(intervalSeconds * 1000);
#if defined(TERMINAL_ALLOW_USER_ROTATE) && TERMINAL_ALLOW_USER_ROTATE == 1
    if (parser.isSet(rotateOption)) {
        const QStringList wanted = parser.value(rotateOption).split(QLatin1Char(','), Qt::SkipEmptyParts);
        QList<security::UserService::PublicUser> filtered;
        for (const auto &user : roster) {
            if (wanted.contains(user.userId)) filtered.append(user);
        }
        if (!filtered.isEmpty()) roster = filtered;
        else qWarning("headless: --user-rotate matched no user, keeping full roster");
    }
#endif
    QObject::connect(&timer, &QTimer::timeout, &app, rotate);
    QTimer::singleShot(0, &app, rotate);
    timer.start();
    return app.exec();
}
