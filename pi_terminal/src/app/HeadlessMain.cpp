// 方案 §11.1 无头验收：不创建 QML 引擎，用同一套 core/security 轮流登录 N 个用户。
// 用法：
//   orange_pi_terminal_headless --data-root /tmp/orpi-headless --users 10 \
//       --interval 30 --pin 246810 --rounds 1
#include "core/HypervisorClient.h"
#include "core/ModuleDataApi.h"
#include "core/PrivacySettings.h"
#include "security/AuthService.h"
#include "security/SessionManager.h"
#include "security/UserService.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QStandardPaths>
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
    parser.addOption(rootOption);
    parser.addOption(usersOption);
    parser.addOption(intervalOption);
    parser.addOption(pinOption);
    parser.addOption(roundsOption);
    parser.process(app);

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
    // 无头模式不做网络门控与模块沙箱：只验证核心/HV 链路。

    QString adminId;
    for (const security::UserService::PublicUser &user : users.listUsers()) {
        if (user.admin && !user.disabled) adminId = user.userId;
    }
    if (adminId.isEmpty()) {
        adminId = users.createInitialAdmin(QStringLiteral("Headless Admin"), pin);
        if (adminId.isEmpty()) {
            logLine(QStringLiteral("无法创建初始管理员（PIN 需符合策略）"));
            return 2;
        }
        logLine(QStringLiteral("已创建管理员 %1").arg(adminId));
    }
    QList<security::UserService::PublicUser> roster = users.listUsers();
    while (roster.size() < userCount) {
        const QString created = users.createUser(adminId,
            QStringLiteral("headless-%1").arg(roster.size() + 1, 2, 10, QLatin1Char('0')), pin);
        if (created.isEmpty()) {
            logLine(QStringLiteral("创建用户失败，停在 %1 个").arg(roster.size()));
            break;
        }
        roster = users.listUsers();
    }
    if (roster.isEmpty()) {
        logLine(QStringLiteral("没有可用用户"));
        return 2;
    }
    logLine(QStringLiteral("用户数=%1，轮换间隔=%2 s，轮数=%3，根目录=%4")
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

    int index = 0;
    int completedRounds = 0;
    auto rotate = [&] {
        if (session.loggedIn()) session.logout();
        const auto &user = roster.at(index % roster.size());
        // SessionManager::login 成功返回空串，失败返回错误码。
        const QString error = session.login(user.userId, pin);
        if (!error.isEmpty()) {
            logLine(QStringLiteral("登录失败 user=%1 code=%2").arg(user.userId, error));
        } else {
            logLine(QStringLiteral("active user=%1 (%2/%3) db=%4")
                        .arg(user.userId)
                        .arg(index + 1)
                        .arg(roster.size())
                        .arg(session.database() ? QStringLiteral("open") : QStringLiteral("closed")));
            // 每个用户会话写一条 mock 采样，走 ModuleDataApi → recordSink → HV。
            mockData.setSessionManager(&session);
            mockData.setDatabase(session.database());
            QVariantMap sample;
            sample.insert(QStringLiteral("temperature_c"), 21.0 + (index % 7) * 0.3);
            sample.insert(QStringLiteral("humidity_rh"), 45.0 + (index % 5));
            sample.insert(QStringLiteral("sample_seq"), index);
            if (mockData.appendSample(sample))
                logLine(QStringLiteral("mock record forwarded (seq=%1)").arg(index));
            // 血压假数据：偏高值触发 bp-systolic-alert/watch，用来验证端侧建议链路。
            QVariantMap blood;
            const bool spike = index % 2 == 0;
            blood.insert(QStringLiteral("systolic"), spike ? 158 : 126);
            blood.insert(QStringLiteral("diastolic"), spike ? 98 : 82);
            blood.insert(QStringLiteral("pulse"), 86);
            blood.insert(QStringLiteral("unit"), QStringLiteral("mmHg"));
            blood.insert(QStringLiteral("device_model"), QStringLiteral("fake-bp"));
            blood.insert(QStringLiteral("measured_at"), QDateTime::currentMSecsSinceEpoch());
            if (mockData.appendMeasurement(blood))
                logLine(QStringLiteral("mock blood_pressure forwarded (seq=%1)").arg(index));
        }
        ++index;
        if (index % roster.size() == 0) {
            ++completedRounds;
            if (rounds > 0 && completedRounds >= rounds) {
                logLine(QStringLiteral("rss_kb=%1").arg(selfRssKb()));
                logLine(QStringLiteral("完成 %1 轮，退出").arg(completedRounds));
                session.logout();
                QTimer::singleShot(0, &app, &QCoreApplication::quit);
            }
        }
    };

    QTimer timer;
    timer.setInterval(intervalSeconds * 1000);
    QObject::connect(&timer, &QTimer::timeout, &app, rotate);
    QTimer::singleShot(0, &app, rotate);
    timer.start();
    return app.exec();
}
