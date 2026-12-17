// 登入门禁端到端：无用户 / 有用户未登录 / 登录成功 / 锁屏 / 解锁 / 退出。
// 走真实 SessionManager + UserService + AuthService，不 mock 认证。
#include "security/AuditLog.h"
#include "security/AuthService.h"
#include "security/DeviceBinding.h"
#include "security/KdfClient.h"
#include "security/ModuleUseGate.h"
#include "security/RecoveryCode.h"
#include "security/SessionManager.h"
#include "security/UserService.h"
#include "security/UserDatabase.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QStandardPaths>
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <unistd.h>

using namespace security;

class SessionGateTest : public QObject {
    Q_OBJECT

private:
    QTemporaryDir dir_;
    QString registry_() const { return dir_.filePath("users.json"); }
    QString locks_() const { return dir_.filePath("locks.json"); }

private:
    // 与 UserDatabase::defaultRoot 同源：测试必须隔离宿主已部署的 /var/lib 用户库。
    QString usersRoot_() const {
        const QString override = qEnvironmentVariable("ORANGE_PI_USER_DB_ROOT");
        if (!override.isEmpty()) return override;
        return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
               + QStringLiteral("/users");
    }

private slots:
    void initTestCase() {
        qputenv("ORANGE_PI_USER_DB_ROOT", dir_.filePath("users").toUtf8());
        QVERIFY(QDir().mkpath(usersRoot_()));
    }

    void init() {
        QFile::remove(registry_());
        QFile::remove(locks_());
        // 设备绑定注册表也是跨测试共享的临时文件：每个用例必须从空表开始，
        // 否则上一个用例的 uid/owner 会让下一个用例的 bindFirst 得到 BOUND_BY_OTHER。
        QFile::remove(dir_.filePath(QStringLiteral("device-registry.db")));
    }

    void noUsersMeansCannotLogin() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);

        // 空注册表：hasUsers 必须为 false，QML 据此显示"请先创建管理员"。
        QVERIFY(!session.hasUsers());
        QVERIFY(session.users().isEmpty());
        QVERIFY(!session.loggedIn());
        // 没有用户时任何登录尝试都失败，且不泄漏原因。
        QCOMPARE(session.login(QStringLiteral("nobody"), QStringLiteral("246810")),
                 QString(AuthResult::AuthFailed));
    }

    // 临时会话：无密码进入、库真的打开、锁屏固定 5 分钟、退出后数据目录被删。
    void guestSessionLivesAndDiesCleanly() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        users.createInitialAdmin(QStringLiteral("Owner"), QStringLiteral("246810"));
        session.refreshUsers();

        // 走的是无 PIN 路径，注册表里没有 guest 这个用户。
        QCOMPARE(session.startGuestSession(), QString());
        QVERIFY(session.isGuest());
        QVERIFY(session.loggedIn());
        QVERIFY(!session.isAdmin());
        QVERIFY(session.database() != nullptr);

        // 固定 5 分钟，且访客改不了。
        QCOMPARE(session.ownLockTimeoutMinutes(), 5);
        QVERIFY(!session.setOwnLockTimeout(30));
        QCOMPARE(session.ownLockTimeoutMinutes(), 5);

        // 按具体 id 断言，而不是数目录个数（别的测试可能留下 guest* 目录）。
        const QString dataRoot = usersRoot_();
        const QString guestId = session.activeUserId();
        QVERIFY2(guestId.startsWith(QStringLiteral("guest")), qPrintable(guestId));
        const QString guestDir = dataRoot + QLatin1Char('/') + guestId;
        QVERIFY2(QDir(guestDir).exists(), qPrintable(guestDir));

        session.endGuestSession();
        QVERIFY(!session.isGuest());
        QVERIFY(!session.loggedIn());
        QVERIFY(session.database() == nullptr);
        QVERIFY2(!QDir(guestDir).exists(), "guest data must be deleted on exit");
    }

    void loginGateBlocksUntilAuthenticated() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        const QString id = users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        session.refreshUsers();
        QVERIFY(session.hasUsers());
        // 未登录：QML 的 needLogin 依赖这两个状态。
        QVERIFY(!session.loggedIn());
        QVERIFY(!session.locked());

        // 错误 PIN：仍然未登录。
        QCOMPARE(session.login(id, QStringLiteral("000000")), QString(AuthResult::AuthFailed));
        QVERIFY(!session.loggedIn());
        QVERIFY(!session.message().isEmpty());   // QML 用它显示错误

        // 正确 PIN：建立会话，门禁放开。
        QTest::qWait(1100);   // 终端级 1 次/秒
        QCOMPARE(session.login(id, QStringLiteral("246810")), QString());
        QVERIFY(session.loggedIn());
        QCOMPARE(session.activeUserId(), id);
        QVERIFY(session.message().isEmpty());
    }

    void loginOpensUserDatabase() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        const QString id = users.createInitialAdmin(QStringLiteral("DB"), QStringLiteral("246810"));
        session.refreshUsers();

        QSignalSpy dbSpy(&session, &SessionManager::databaseChanged);
        QTest::qWait(1100);
        QCOMPARE(session.login(id, QStringLiteral("246810")), QString());
        // SecurityService 的绑定卡片/备份/审计都以库已打开为前提；
        // 登录后必须已经打开，且通过信号把指针交给宿主组件。
        QVERIFY(session.database());
        QVERIFY(session.database()->isOpen());
        QCOMPARE(dbSpy.count(), 1);

        session.logout();
        QVERIFY(!session.database());
        QCOMPARE(dbSpy.count(), 2);   // 退出时通知宿主清空指针
    }

    void lockRequiresPinNotCard() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        const QString id = users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        session.refreshUsers();
        QCOMPARE(session.login(id, QStringLiteral("246810")), QString());

        QSignalSpy lockSpy(&session, &SessionManager::lockStateChanged);
        session.lockNow();
        QVERIFY(session.locked());
        QVERIFY(session.loggedIn());       // 会话还在，只是锁住
        QVERIFY(session.dbKey().isEmpty()); // 前台拿不到 DB key
        QCOMPARE(lockSpy.count(), 1);

        // 解锁必须输 PIN，且错误 PIN 不解锁。
        QTest::qWait(1100);
        QCOMPARE(session.unlockWithPin(QStringLiteral("000000")), QString(AuthResult::AuthFailed));
        QVERIFY(session.locked());

        QTest::qWait(1100);
        QCOMPARE(session.unlockWithPin(QStringLiteral("246810")), QString());
        QVERIFY(!session.locked());
        QVERIFY(!session.dbKey().isEmpty());
    }

    void signOutReturnsToLogin() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        const QString id = users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        session.refreshUsers();
        QCOMPARE(session.login(id, QStringLiteral("246810")), QString());

        QSignalSpy invalidated(&session, &SessionManager::sessionInvalidated);
        session.signOut();
        QVERIFY(!session.loggedIn());
        QVERIFY(!session.locked());
        QVERIFY(session.activeUserId().isEmpty());
        QCOMPARE(invalidated.count(), 1);
        // 退出后用户列表还在（可以重新登录），但会话没了。
        QVERIFY(session.hasUsers());
        QVERIFY(!session.users().isEmpty());
    }

    void loginRefusedWhileTasksUnfinished() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        const QString id = users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        session.refreshUsers();
        QCOMPARE(session.login(id, QStringLiteral("246810")), QString());

        const QString task = session.startTask(QStringLiteral("planter-1"));
        QVERIFY(!task.isEmpty());
        // 有未完成任务时不能切用户/重新登录（f-day1 §2）。
        QTest::qWait(1100);
        QCOMPARE(session.login(id, QStringLiteral("246810")), QString("BUSY"));
        QVERIFY(session.finishTask(task));
    }

    void userListIsLowSensitivity() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        session.refreshUsers();

        QCOMPARE(session.users().size(), 1);
        const QVariantMap user = session.users().first().toMap();
        // 只允许显示名与不透明 ID；不能泄漏 salt/verifier/DB key。
        QVERIFY(user.contains("displayName"));
        QVERIFY(user.contains("userId"));
        QVERIFY(!user.contains("salt"));
        QVERIFY(!user.contains("verifier"));
        QVERIFY(!user.contains("wrappedDbKey"));
        QVERIFY(!user.contains("pin"));
    }

    void disabledUserIsHiddenFromList() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        const QString admin = users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        const QString member = users.createUser(admin, QStringLiteral("M"), QStringLiteral("111222"));
        QVERIFY(!member.isEmpty());
        session.refreshUsers();
        QCOMPARE(session.users().size(), 2);

        QVERIFY(users.disableUser(admin, member));
        session.refreshUsers();
        // 停用用户不出现在登录选择列表里。
        QCOMPARE(session.users().size(), 1);
        QCOMPARE(session.users().first().toMap().value("displayName").toString(), QStringLiteral("Z"));
    }

    void avatarIsInstalledAndRemoved() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        const QString id = users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        session.refreshUsers();
        QCOMPARE(session.login(id, QStringLiteral("246810")), QString());
        QVERIFY(session.ownAvatarSource().isEmpty());

        const QString source = dir_.filePath("portrait.png");
        QImage image(120, 80, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(200, 30, 40));
        QVERIFY(image.save(source));

        QCOMPARE(session.setOwnAvatar(source), QString());
        QVERIFY(session.ownAvatarSource().startsWith(QStringLiteral("file://")));

        // users.json 只存文件名，不落绝对路径；文件名带版本后缀，换头像时 URL 变化。
        UserRecord record;
        QVERIFY(users.lookup(id, &record));
        QVERIFY(record.avatar.startsWith(id + QStringLiteral("-")));
        QVERIFY(record.avatar.endsWith(QStringLiteral(".png")));
        const QString firstAvatar = dir_.filePath("avatars/" + record.avatar);
        QVERIFY(QFileInfo::exists(firstAvatar));
        // 用户列表也要带上可显示的头像地址（登录页直接绑定）。
        QCOMPARE(session.users().first().toMap().value("avatarSource").toString(),
                 session.ownAvatarSource());
        QCOMPARE(session.users().first().toMap().value("avatar").toString(), record.avatar);
        QFile registry(registry_());
        QVERIFY(registry.open(QIODevice::ReadOnly));
        const QString registryText = QString::fromUtf8(registry.readAll());
        QVERIFY(!registryText.contains(firstAvatar));
        // 注册表不接受带路径的头像名（防目录穿越）。
        QVERIFY(!users.setAvatar(id, QStringLiteral("../evil.png")));
        QVERIFY(!users.setAvatar(id, QStringLiteral("sub/evil.png")));

        // 非图片不能装成头像。
        const QString notImage = dir_.filePath("not-image.txt");
        QFile text(notImage);
        QVERIFY(text.open(QIODevice::WriteOnly));
        text.write("not an image");
        text.close();
        QCOMPARE(session.setOwnAvatar(notImage), QStringLiteral("INVALID_IMAGE"));
        QCOMPARE(session.setOwnAvatar(dir_.filePath("missing.png")), QStringLiteral("INVALID_IMAGE"));

        // 再换一张：文件名必须变化（QML Image 以 URL 为缓存键），旧文件被清掉。
        QImage second(64, 64, QImage::Format_ARGB32_Premultiplied);
        second.fill(QColor(20, 120, 200));
        QVERIFY(second.save(source));
        const QString firstSource = session.ownAvatarSource();
        QCOMPARE(session.setOwnAvatar(source), QString());
        QVERIFY(session.ownAvatarSource() != firstSource);   // URL 变化才会刷新 QML 图片缓存
        QVERIFY(users.lookup(id, &record));
        QVERIFY(record.avatar.startsWith(id + QStringLiteral("-")));
        QVERIFY(record.avatar.endsWith(QStringLiteral(".png")));
        const QString secondAvatar = dir_.filePath("avatars/" + record.avatar);
        QVERIFY(QFileInfo::exists(secondAvatar));
        if (secondAvatar != firstAvatar) QVERIFY(!QFileInfo::exists(firstAvatar));

        QVERIFY(session.removeOwnAvatar());
        QVERIFY(!QFileInfo::exists(secondAvatar));
        QVERIFY(session.ownAvatarSource().isEmpty());
        QVERIFY(users.lookup(id, &record));
        QVERIFY(record.avatar.isEmpty());
    }

    QString databasePath_(const QString &userId) const {
        return usersRoot_() + QLatin1Char('/') + userId + QStringLiteral("/data.db");
    }

    // 改自己的显示名：只动注册表字段，不动 PIN/恢复码/加密库。
    void changeOwnDisplayNameUpdatesRegistry() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        const QString admin = users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        session.refreshUsers();
        QCOMPARE(session.login(admin, QStringLiteral("246810")), QString());

        QCOMPARE(session.changeOwnDisplayName(QStringLiteral("新 名字")), QString());
        QCOMPARE(session.activeDisplayName(), QStringLiteral("新 名字"));
        UserRecord record;
        QVERIFY(users.lookup(admin, &record));
        QCOMPARE(record.displayName, QStringLiteral("新 名字"));
        // 改名不影响登录：同一个 PIN 仍然可用（终端级限速 1 次/秒，等过窗口）。
        session.logout();
        QTest::qWait(1200);
        QCOMPARE(session.login(admin, QStringLiteral("246810")), QString());

        // 太短/太长的名字被拒绝，名字保持不变。
        QCOMPARE(session.changeOwnDisplayName(QStringLiteral("x")), QStringLiteral("NAME_INVALID"));
        QCOMPARE(session.changeOwnDisplayName(QString(30, QChar('A'))), QStringLiteral("NAME_INVALID"));
        QCOMPARE(session.activeDisplayName(), QStringLiteral("新 名字"));

        session.logout();
        QCOMPARE(session.changeOwnDisplayName(QStringLiteral("未登录")),
                 QStringLiteral("NOT_AUTHORIZED"));
    }

    void deleteOwnAccountRequiresPinAndRemovesEverything() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        const QString admin = users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        const QString member = users.createUser(admin, QStringLiteral("M"), QStringLiteral("111222"));
        QVERIFY(!member.isEmpty());
        session.refreshUsers();
        QCOMPARE(session.login(member, QStringLiteral("111222")), QString());
        QVERIFY(session.openDatabase());

        // 头像：新旧两种文件名都要清掉。
        const QString avatarDir = dir_.filePath("avatars");
        QVERIFY(QDir().mkpath(avatarDir));
        const QString avatarOld = avatarDir + "/" + member + ".png";
        const QString avatarNew = avatarDir + "/" + member + "-deadbeef.png";
        for (const QString &path : {avatarOld, avatarNew}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("x");
        }
        QVERIFY(QFileInfo::exists(databasePath_(member)));

        QCOMPARE(session.deleteOwnAccount(QStringLiteral("000000")),
                 QStringLiteral("AUTH_FAILED"));
        QVERIFY(session.loggedIn());
        UserRecord stillThere;
        QVERIFY(users.lookup(member, &stillThere));   // 仍在，只是 PIN 错

        QSignalSpy deleted(&session, &SessionManager::userDeleted);
        QSignalSpy invalidated(&session, &SessionManager::sessionInvalidated);
        QCOMPARE(session.deleteOwnAccount(QStringLiteral("111222")), QString());
        QVERIFY(!session.loggedIn());
        QCOMPARE(session.message(), QStringLiteral("ACCOUNT_DELETED"));
        QCOMPARE(deleted.count(), 1);
        QCOMPARE(invalidated.count(), 1);

        UserRecord record;
        QVERIFY(!users.lookup(member, &record));
        QVERIFY(users.lookup(admin, &record));
        QCOMPARE(session.users().size(), 1);
        QVERIFY(!QFileInfo::exists(databasePath_(member)));
        QVERIFY(!QFileInfo::exists(avatarOld));
        QVERIFY(!QFileInfo::exists(avatarNew));

        QTest::qWait(1100);
        QCOMPARE(session.login(admin, QStringLiteral("246810")), QString());
    }

    // 用户要求（2026-11-01）：最后一名管理员也能删除自己。删完注册表为空，
    // 宿主（TerminalApplication）把首次开机向导重新拉起来重建管理员。
    void lastAdminCanDeleteSelfAndLeavesRegistryEmpty() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        const QString admin = users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        session.refreshUsers();
        QCOMPARE(session.login(admin, QStringLiteral("246810")), QString());
        QCOMPARE(session.deleteOwnAccount(QStringLiteral("246810")), QString());
        QVERIFY(!session.loggedIn());
        QVERIFY(!users.hasAnyUser());
        UserRecord gone;
        QVERIFY(!users.lookup(admin, &gone));
    }

    void deleteOwnAccountRefusedWhileTasksUnfinished() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        const QString admin = users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        const QString member = users.createUser(admin, QStringLiteral("M"), QStringLiteral("111222"));
        session.refreshUsers();
        QCOMPARE(session.login(member, QStringLiteral("111222")), QString());
        const QString task = session.startTask(QStringLiteral("planter-1"));
        QVERIFY(!task.isEmpty());
        QCOMPARE(session.deleteOwnAccount(QStringLiteral("111222")), QStringLiteral("BUSY"));
        QVERIFY(session.loggedIn());
        QVERIFY(session.finishTask(task));
        QCOMPARE(session.deleteOwnAccount(QStringLiteral("111222")), QString());
        QVERIFY(!session.loggedIn());
    }

    void adminDeletesUserAndAudits() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        const QString admin = users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        const QString member = users.createUser(admin, QStringLiteral("M"), QStringLiteral("111222"));
        session.refreshUsers();
        QCOMPARE(session.login(admin, QStringLiteral("246810")), QString());
        QVERIFY(session.openDatabase());

        // 目标库目录：内容不重要，删除必须整目录消失。
        const QString memberDir = QFileInfo(databasePath_(member)).absolutePath();
        QVERIFY(QDir().mkpath(memberDir));
        QFile dummy(databasePath_(member));
        QVERIFY(dummy.open(QIODevice::WriteOnly));
        dummy.write("not-a-real-db");
        dummy.close();

        QCOMPARE(session.deleteUser(QStringLiteral("246810"), admin, QStringLiteral("Z")),
                 QStringLiteral("NOT_AUTHORIZED"));
        QCOMPARE(session.deleteUser(QStringLiteral("000000"), member, QStringLiteral("M")),
                 QStringLiteral("AUTH_FAILED"));
        QCOMPARE(session.deleteUser(QStringLiteral("246810"), member, QStringLiteral("wrong")),
                 QStringLiteral("NAME_MISMATCH"));
        QCOMPARE(session.deleteUser(QStringLiteral("246810"), QStringLiteral("nope"), QStringLiteral("M")),
                 QStringLiteral("NOT_FOUND"));
        QVERIFY(session.loggedIn());

        QSignalSpy deleted(&session, &SessionManager::userDeleted);
        QCOMPARE(session.deleteUser(QStringLiteral("246810"), member, QStringLiteral("M")), QString());
        QCOMPARE(deleted.count(), 1);
        QVERIFY(!QFileInfo::exists(memberDir));
        UserRecord record;
        QVERIFY(!users.lookup(member, &record));
        QVERIFY(session.loggedIn());
        QCOMPARE(session.users().size(), 1);

        // 审计落在管理员自己的库里，actor 是管理员，target 是被删用户。
        QVERIFY(session.database() != nullptr);
        auto *log = session.database()->audit();
        QVERIFY(log);
        bool foundOk = false;
        for (const auto &entry : log->recent(20)) {
            if (entry.action == QLatin1String("user.delete")
                && entry.target == member
                && entry.result == QLatin1String("ok"))
                foundOk = true;
        }
        QVERIFY2(foundOk, "deleting a user must write a user.delete audit entry");
    }

    void twoAdminsHaveIndependentLockTimeouts() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        const QString first = users.createInitialAdmin(QStringLiteral("A"), QStringLiteral("246810"));
        const QString second = users.createUser(first, QStringLiteral("B"), QStringLiteral("135790"), true);
        QVERIFY(!second.isEmpty());
        session.refreshUsers();

        QCOMPARE(session.login(first, QStringLiteral("246810")), QString());
        QCOMPARE(session.autoLockSeconds(), 300);
        QVERIFY(session.setOwnLockTimeout(0));   // A: 永不
        QCOMPARE(session.autoLockSeconds(), 0);

        // 另一个管理员登录：默认 5 分钟，不会被 A 的“永不”影响。
        QTest::qWait(1100);
        QCOMPARE(session.login(second, QStringLiteral("135790")), QString());
        QCOMPARE(session.autoLockSeconds(), 300);
        QVERIFY(session.setOwnLockTimeout(30));
        QCOMPARE(session.autoLockSeconds(), 1800);

        // 切回 A：仍是永不；两个管理员各存各的。
        QTest::qWait(1100);
        QCOMPARE(session.login(first, QStringLiteral("246810")), QString());
        QCOMPARE(session.autoLockSeconds(), 0);
        UserRecord a;
        UserRecord b;
        QVERIFY(users.lookup(first, &a));
        QVERIFY(users.lookup(second, &b));
        QCOMPARE(a.lockTimeoutMinutes, 0);
        QCOMPARE(b.lockTimeoutMinutes, 30);
    }

    void lockTimeoutIsPerUserAndPersisted() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        const QString admin = users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        const QString member = users.createUser(admin, QStringLiteral("M"), QStringLiteral("111222"));
        session.refreshUsers();
        QCOMPARE(session.login(admin, QStringLiteral("246810")), QString());

        // 未设置时默认 5 分钟；-1 表示没有个人值。
        QCOMPARE(session.ownLockTimeoutMinutes(), -1);
        QCOMPARE(session.autoLockSeconds(), 300);
        QVERIFY(session.setOwnLockTimeout(0));
        QCOMPARE(session.ownLockTimeoutMinutes(), 0);
        QCOMPARE(session.autoLockSeconds(), 0);
        QVERIFY(!session.setOwnLockTimeout(7));   // 非允许值
        QVERIFY(session.setOwnLockTimeout(15));
        QCOMPARE(session.autoLockSeconds(), 900);

        // 重新建 SessionManager：偏好从 users.json 读回。
        SessionManager reopened(&users, &auth);
        reopened.refreshUsers();
        QTest::qWait(1100);
        QCOMPARE(reopened.login(admin, QStringLiteral("246810")), QString());
        QCOMPARE(reopened.ownLockTimeoutMinutes(), 15);
        QCOMPARE(reopened.autoLockSeconds(), 900);

        // 另一个用户有自己的默认值和独立设置。
        QTest::qWait(1100);
        QCOMPARE(reopened.login(member, QStringLiteral("111222")), QString());
        QCOMPARE(reopened.ownLockTimeoutMinutes(), -1);
        QCOMPARE(reopened.autoLockSeconds(), 300);
        QVERIFY(reopened.setOwnLockTimeout(2));
        QCOMPARE(reopened.autoLockSeconds(), 120);
        UserRecord memberRecord;
        QVERIFY(users.lookup(member, &memberRecord));
        QCOMPARE(memberRecord.lockTimeoutMinutes, 2);
        UserRecord adminRecord;
        QVERIFY(users.lookup(admin, &adminRecord));
        QCOMPARE(adminRecord.lockTimeoutMinutes, 15);
    }

    // 文档 §5.10：KDF 是异步的，迟到的成功回调不得覆盖已经切换的新会话。
    // 旧实现里回调只捕获 userId、成功即 completeLogin()，会把 activeUserId_
    // 改回旧用户（库却还是访客库）。修复后靠 authAttempt_/loginGeneration_ 拒绝。
    void lateLoginCallbackCannotOverrideNewSession() {
        if (QStandardPaths::findExecutable(QStringLiteral("python3")).isEmpty())
            QSKIP("需要 python3 才能驱动慢速 KDF worker");
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        const QString id = users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        session.refreshUsers();

        // 慢速 KDF worker：收到请求后 800 ms 才返回正确 KEK，制造"回调迟到"。
        const QString worker = dir_.filePath(QStringLiteral("slow_kdf.py"));
        QFile script(worker);
        QVERIFY(script.open(QIODevice::WriteOnly | QIODevice::Text));
        script.write(
            "#!/usr/bin/env python3\n"
            "import hashlib, sys, time\n"
            "for line in sys.stdin:\n"
            "    line = line.strip()\n"
            "    if not line:\n"
            "        continue\n"
            "    if line == 'quit':\n"
            "        break\n"
            "    parts = line.split()\n"
            "    iterations = int(parts[1])\n"
            "    salt = bytes.fromhex(parts[2])\n"
            "    pin = bytes.fromhex(parts[3])\n"
            "    time.sleep(0.8)\n"
            "    kek = hashlib.pbkdf2_hmac('sha256', pin, salt, iterations, 32)\n"
            "    sys.stdout.write('ok ' + kek.hex() + '\\n')\n"
            "    sys.stdout.flush()\n");
        script.close();
        QVERIFY(script.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                      | QFileDevice::ExeOwner));
        KdfClient kdf;
        QVERIFY2(kdf.start(worker), qPrintable(kdf.lastError()));
        session.setKdfClient(&kdf);

        QVERIFY(session.loginWithWorker(id, QStringLiteral("246810")));
        QVERIFY(!session.loggedIn());
        // 回调还在路上：先切到访客。clear() 让会话代次前进。
        QCOMPARE(session.startGuestSession(), QString());
        const QString guestId = session.activeUserId();
        QVERIFY(guestId.startsWith(QStringLiteral("guest")));
        QVERIFY(session.isGuest());
        // 切会话必须把上一次的「正在解锁」状态收掉，否则 45 s 内登录全被拒。
        QVERIFY(!session.unlocking());
        QVERIFY(session.authStage().isEmpty());

        // 等慢 worker 回包 + 迟到回调进入事件循环。
        QTest::qWait(1600);
        // 迟到回调必须被丢弃：会话、库、提示都不被旧登录改写。
        QCOMPARE(session.activeUserId(), guestId);
        QVERIFY(session.isGuest());
        QVERIFY(session.database() != nullptr);
        QCOMPARE(session.message(), QString());
        QVERIFY(!session.unlocking());
    }

    // 文档 §5.10：访客切库必须先证明新库能开，再丢弃旧会话。
    // 旧实现的 clear()→begin()→openDatabase() 顺序在开库失败时会落到
    // "已登出且没有库"；修复后失败时旧会话与旧库原样保留。
    void failedGuestDatabaseOpenKeepsPreviousSession() {
        if (::geteuid() == 0) QSKIP("root 不受目录权限限制，无法注入开库失败");
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        session.refreshUsers();
        QCOMPARE(session.startGuestSession(), QString());
        const QString firstGuest = session.activeUserId();
        QVERIFY(!firstGuest.isEmpty());
        QVERIFY(session.database() && session.database()->isOpen());

        const QFileDevice::Permissions original = QFile::permissions(usersRoot_());
        struct RestorePermissions {
            QString path;
            QFileDevice::Permissions permissions;
            ~RestorePermissions() { QFile::setPermissions(path, permissions); }
        } restore{usersRoot_(), original};
        // 去掉写位：新访客目录建不出来（模拟 SD 卡只读/满盘）。
        QVERIFY(QFile::setPermissions(usersRoot_(),
                                      QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        QCOMPARE(session.startGuestSession(), QStringLiteral("STORAGE_UNAVAILABLE"));
        QFile::setPermissions(usersRoot_(), original);

        // 旧会话、旧库、旧用户都必须还在。
        QCOMPARE(session.activeUserId(), firstGuest);
        QVERIFY(session.isGuest());
        QVERIFY(session.database() && session.database()->isOpen());
        QCOMPARE(session.message(), QStringLiteral("STORAGE_UNAVAILABLE"));

        session.endGuestSession();
        QVERIFY(!session.loggedIn());
    }

    void avatarRequiresSession() {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        session.refreshUsers();
        QCOMPARE(session.setOwnAvatar(dir_.filePath("portrait.png")),
                 QStringLiteral("NOT_AUTHORIZED"));
        QVERIFY(!session.removeOwnAvatar());
    }
    // 访客标志延迟（报告问题）：begin() 的第一条 changed 就必须已经是访客态，
    // 否则监听方会把访客 id 当正式用户去读绑定归属。
    void guestFlagIsSetBeforeFirstChanged()
    {
        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        session.refreshUsers();
        bool sawChanged = false;
        bool guestOnFirstChanged = false;
        QObject::connect(&session, &SessionManager::changed, &session,
                         [&] {
                             if (sawChanged) return;
                             sawChanged = true;
                             guestOnFirstChanged = session.isGuest();
                         });
        QCOMPARE(session.startGuestSession(), QString());
        QVERIFY(sawChanged);
        QVERIFY2(guestOnFirstChanged,
                 "first changed() from startGuestSession must already report isGuest()==true");
        QVERIFY(session.isGuest());
        session.endGuestSession();
        QVERIFY(!session.isGuest());
    }


    // 动态管理员即时影响 ModuleUseGate：启用管理员天然有效所有者；被停用后
    // 立刻失去，重新启用后立刻恢复；全程不写回 device registry（无 owner 行）。
    void dynamicAdminGateFollowsEnableDisable()
    {
        UserService users(registry_());
        AuthService auth(users, locks_());
        const QString admin =
            users.createInitialAdmin(QStringLiteral("Admin"), QStringLiteral("111111"));
        const QString alice =
            users.createUser(admin, QStringLiteral("Alice"), QStringLiteral("222222"));
        const QString admin2 =
            users.createUser(admin, QStringLiteral("Admin2"), QStringLiteral("333333"), true);
        QVERIFY(!admin.isEmpty() && !alice.isEmpty() && !admin2.isEmpty());
        const QString uid = QStringLiteral("0123456789abcdef0123456789abcdef");
        const QString instance = QStringLiteral("inst-1");
        const QByteArray key(32, 'a');

        UserDatabase aliceDb(dir_.filePath("dynamic-admin-db"));
        QVERIFY(aliceDb.openForSession(alice, key));
        DeviceBindingManager binding(dir_.filePath("device-registry.db"));
        binding.setUserService(&users);
        binding.setUserDatabase(&aliceDb);
        QVERIFY2(binding.bindFirst(uid, 80, alice, QStringLiteral("Alice"), false, nullptr,
                                   instance), "bindFirst failed");

        // 管理员会话无需数据库即可做门控判定（session.begin 绕过 PIN 只用于测试）。
        SessionManager admin2Session(&users, &auth);
        QVERIFY(!admin2Session.begin(admin2, QByteArray(32, 'x'), true).isEmpty());
        ModuleUseGate gate(&admin2Session, &binding);
        QCOMPARE(gate.check(uid, 80, instance).state, ModuleUseGate::State::Allowed);
        QVERIFY(binding.ownersOf(uid).contains(admin2));
        QVERIFY(!binding.registry().value(QStringLiteral("owners")).toObject()
                     .value(uid).toObject().contains(admin2));

        QVERIFY(users.disableUser(admin, admin2));
        QCOMPARE(gate.check(uid, 80, instance).state, ModuleUseGate::State::NotApproved);
        QVERIFY(!binding.ownersOf(uid).contains(admin2));

        UserRecord record;
        QVERIFY(users.lookup(admin2, &record));
        record.disabled = false;
        QVERIFY(users.replaceRecord(record));
        QCOMPARE(gate.check(uid, 80, instance).state, ModuleUseGate::State::Allowed);
        QVERIFY(binding.ownersOf(uid).contains(admin2));
        QVERIFY(!binding.registry().value(QStringLiteral("owners")).toObject()
                     .value(uid).toObject().contains(admin2));
    }

    // 所有者删除策略的端到端链路：管理员通过 SessionManager 删除首所有者 →
    // host 的 userDeleted 接线释放归属（与 TerminalApplication 同形）→ 设备保留、
    // 已批准用户继续可用、待审批请求交给管理员审批；最后一位管理员删除后
    // 设备与请求一起释放，所有授权失效。
    void ownerDeletionThroughSessionKeepsAndThenReleasesDevice()
    {
        UserService users(registry_());
        AuthService auth(users, locks_());
        const QString admin =
            users.createInitialAdmin(QStringLiteral("Admin"), QStringLiteral("246810"));
        const QString alice =
            users.createUser(admin, QStringLiteral("Alice"), QStringLiteral("111222"));
        const QString bob =
            users.createUser(admin, QStringLiteral("Bob"), QStringLiteral("333444"));
        const QString carol =
            users.createUser(admin, QStringLiteral("Carol"), QStringLiteral("555666"));
        QVERIFY(!admin.isEmpty() && !alice.isEmpty() && !bob.isEmpty() && !carol.isEmpty());

        const QString uid = QStringLiteral("0123456789abcdef0123456789abcdef");
        const QString instance = QStringLiteral("inst-1");
        const QByteArray key(32, 'a');
        UserDatabase aliceDb;
        QVERIFY(aliceDb.openForSession(alice, key));
        DeviceBindingManager binding(dir_.filePath("device-registry.db"));
        binding.setUserService(&users);
        binding.setUserDatabase(&aliceDb);
        QVERIFY2(binding.bindFirst(uid, 80, alice, QStringLiteral("Alice"), false, nullptr,
                                   instance), "bindFirst failed");
        QString error;
        QVERIFY2(binding.requestAccess(uid, 80, bob, QStringLiteral("Bob"), &error),
                 qPrintable(error));
        QVERIFY2(binding.requestAccess(uid, 80, carol, QStringLiteral("Carol"), &error),
                 qPrintable(error));
        const auto pending = binding.pendingFor(alice);
        QCOMPARE(pending.size(), 2);
        for (const auto &request : pending) {
            if (request.requesterUserId == bob)
                QVERIFY2(binding.approve(request.id, alice, &error), qPrintable(error));
        }
        const QString aliceDir = usersRoot_() + QLatin1Char('/') + alice;
        QVERIFY(QDir(aliceDir).exists());
        aliceDb.close();

        SessionManager session(&users, &auth);
        // 与 TerminalApplication::userDeleted 接线同形：删号后释放设备归属。
        QObject::connect(&session, &SessionManager::userDeleted, &session,
                         [&binding](const QString &userId) { binding.releaseOwnedDevices(userId); });
        QCOMPARE(session.login(admin, QStringLiteral("246810")), QString());

        QCOMPARE(session.deleteUser(QStringLiteral("246810"), alice, QStringLiteral("Alice")),
                 QString());
        QVERIFY2(!QDir(aliceDir).exists(), "删除首所有者必须清掉其用户数据目录");
        UserRecord gone;
        QVERIFY(!users.lookup(alice, &gone));
        QVERIFY2(binding.registry().value(QStringLiteral("devices")).toObject().contains(uid),
                 "有启用管理员时设备不能随首所有者删除消失");
        QVERIFY(!binding.ownersOf(uid).contains(alice));
        QVERIFY(binding.ownersOf(uid).contains(admin));

        SessionManager bobSession(&users, &auth);
        QVERIFY(!bobSession.begin(bob, key, false).isEmpty());
        ModuleUseGate bobGate(&bobSession, &binding);
        QCOMPARE(bobGate.check(uid, 80, instance).state, ModuleUseGate::State::Allowed);
        SessionManager carolSession(&users, &auth);
        QVERIFY(!carolSession.begin(carol, key, false).isEmpty());
        ModuleUseGate carolGate(&carolSession, &binding);
        QCOMPARE(carolGate.check(uid, 80, instance).state, ModuleUseGate::State::Pending);
        ModuleUseGate adminGate(&session, &binding);
        QCOMPARE(adminGate.check(uid, 80, instance).state, ModuleUseGate::State::Allowed);

        // 待审批请求保留给管理员，管理员批准后申请者进入可用态。
        const auto kept = binding.pendingFor(admin);
        QCOMPARE(kept.size(), 1);
        QCOMPARE(kept.first().requesterUserId, carol);
        QVERIFY2(binding.approve(kept.first().id, admin, &error), qPrintable(error));
        QCOMPARE(carolGate.check(uid, 80, instance).state, ModuleUseGate::State::Allowed);

        // 最后一位管理员自删：设备与请求一起释放，已批准用户也失去授权。
        QCOMPARE(session.deleteOwnAccount(QStringLiteral("246810")), QString());
        QVERIFY(!users.lookup(admin, &gone));
        QVERIFY2(binding.registry().value(QStringLiteral("devices")).toObject().isEmpty(),
                 "最后一位有效所有者删除后设备应被释放");
        QVERIFY(binding.registry().value(QStringLiteral("requests")).toArray().isEmpty());
        QCOMPARE(bobGate.check(uid, 80, instance).state, ModuleUseGate::State::Unbound);
        QCOMPARE(carolGate.check(uid, 80, instance).state, ModuleUseGate::State::Unbound);
    }

    // 统一门控状态矩阵（§4）：未登录/访客/锁定/必须改密/未审批/待审批/无主/
    // 已撤销；后台采集在锁屏时仅对已批准用户继续。
    void moduleUseGateStateMatrix()
    {
        UserService users(registry_());
        AuthService auth(users, locks_());
        const QString admin =
            users.createInitialAdmin(QStringLiteral("Admin"), QStringLiteral("111111"));
        const QString alice =
            users.createUser(admin, QStringLiteral("Alice"), QStringLiteral("222222"));
        const QString bob =
            users.createUser(admin, QStringLiteral("Bob"), QStringLiteral("333333"));
        const QString recovery = RecoveryCode::generate();
        const QString charlie =
            users.createUser(admin, QStringLiteral("Charlie"), QStringLiteral("444444"), false,
                             recovery);
        QVERIFY(!admin.isEmpty() && !alice.isEmpty() && !bob.isEmpty() && !charlie.isEmpty());
        const QString uid = QStringLiteral("0123456789abcdef0123456789abcdef");
        const QString instance = QStringLiteral("inst-1");
        const QByteArray key(32, 'a');

        UserDatabase aliceDb(dir_.filePath("binding-db"));
        QVERIFY(aliceDb.openForSession(alice, key));
        DeviceBindingManager binding(dir_.filePath("device-registry.db"));
        binding.setUserService(&users);
        binding.setUserDatabase(&aliceDb);
        QVERIFY2(binding.bindFirst(uid, 80, alice, QStringLiteral("Alice"), false, nullptr,
                                   instance), "bindFirst failed");

        // 没有注入上下文默认拒绝。
        ModuleUseGate empty;
        QCOMPARE(empty.check(uid, 80, instance).state, ModuleUseGate::State::Unbound);

        SessionManager session(&users, &auth);
        ModuleUseGate gate(&session, &binding);
        // 未登录。
        QCOMPARE(gate.check(uid, 80, instance).state, ModuleUseGate::State::NotLoggedIn);
        QCOMPARE(gate.check(uid, 80, instance).errorCode, QStringLiteral("SESSION_REQUIRED"));
        // 所有者可用。
        QVERIFY(!session.begin(alice, key, false).isEmpty());
        QCOMPARE(gate.check(uid, 80, instance).state, ModuleUseGate::State::Allowed);
        // 锁屏：前台拒绝；后台采集继续（已批准用户）。
        session.lock();
        QCOMPARE(gate.check(uid, 80, instance).state, ModuleUseGate::State::Locked);
        QCOMPARE(gate.check(uid, 80, instance).errorCode, QStringLiteral("SESSION_LOCKED"));
        QCOMPARE(gate.checkCollection(uid, 80, instance).state, ModuleUseGate::State::Allowed);
        session.logout();

        // 访客：前后台都拒绝。
        QVERIFY(!session.begin(QStringLiteral("guest-x"), key, false, true).isEmpty());
        QVERIFY(session.isGuest());
        QCOMPARE(gate.check(uid, 80, instance).state, ModuleUseGate::State::Guest);
        QCOMPARE(gate.checkCollection(uid, 80, instance).state, ModuleUseGate::State::Guest);
        QCOMPARE(gate.check(uid, 80, instance).errorCode, QStringLiteral("MODULE_ACCESS_GUEST"));
        session.logout();

        // 未审批 -> 待审批 -> 已批准 -> 已撤销。
        QVERIFY(!session.begin(bob, key, false).isEmpty());
        QCOMPARE(gate.check(uid, 80, instance).state, ModuleUseGate::State::NotApproved);
        QCOMPARE(gate.checkCollection(uid, 80, instance).errorCode,
                 QStringLiteral("MODULE_ACCESS_NOT_APPROVED"));
        QString error;
        QVERIFY2(binding.requestAccess(uid, 80, bob, QStringLiteral("Bob"), &error),
                 qPrintable(error));
        QCOMPARE(gate.check(uid, 80, instance).state, ModuleUseGate::State::Pending);
        QCOMPARE(gate.checkCollection(uid, 80, instance).state, ModuleUseGate::State::Pending);
        const auto pending = binding.pendingFor(admin);
        QCOMPARE(pending.size(), 1);
        QVERIFY2(binding.approve(pending.first().id, admin, &error), qPrintable(error));
        QCOMPARE(gate.check(uid, 80, instance).state, ModuleUseGate::State::Allowed);
        QVERIFY2(binding.revoke(pending.first().id, admin, &error), qPrintable(error));
        QCOMPARE(gate.check(uid, 80, instance).state, ModuleUseGate::State::Revoked);
        QCOMPARE(gate.checkCollection(uid, 80, instance).errorCode,
                 QStringLiteral("MODULE_ACCESS_REVOKED"));
        // 另一个 module_instance 未被授权：无主。
        QCOMPARE(gate.check(uid, 80, QStringLiteral("inst-2")).state,
                 ModuleUseGate::State::Unbound);
        session.logout();

        // 必须改 PIN：前台/后台都拒绝（恢复码登录后的强制改密）。
        SessionManager recoverySession(&users, &auth);
        QCOMPARE(recoverySession.loginWithRecoveryCode(charlie, recovery), QString());
        QVERIFY(recoverySession.mustChangePin());
        ModuleUseGate recoveryGate(&recoverySession, &binding);
        QCOMPARE(recoveryGate.check(uid, 80, instance).state,
                 ModuleUseGate::State::MustChangePin);
        QCOMPARE(recoveryGate.checkCollection(uid, 80, instance).state,
                 ModuleUseGate::State::MustChangePin);
        QCOMPARE(recoveryGate.check(uid, 80, instance).errorCode,
                 QStringLiteral("SESSION_PIN_CHANGE_REQUIRED"));
    }

    // 账户删除必须清掉该用户 AppConfig / AppLocalData 下的全部文件（不只是
    // SQLCipher 库），且不影响其他账户。
    void accountDeletionRemovesUserAppFiles()
    {
        struct TestModeGuard {
            ~TestModeGuard() { QStandardPaths::setTestModeEnabled(false); }
        } guard;
        QStandardPaths::setTestModeEnabled(true);

        UserService users(registry_());
        AuthService auth(users, locks_());
        SessionManager session(&users, &auth);
        const QString admin =
            users.createInitialAdmin(QStringLiteral("Z"), QStringLiteral("246810"));
        const QString member =
            users.createUser(admin, QStringLiteral("M"), QStringLiteral("111222"));
        QVERIFY(!admin.isEmpty() && !member.isEmpty());
        session.refreshUsers();
        QCOMPARE(session.login(admin, QStringLiteral("246810")), QString());
        QVERIFY(session.openDatabase());

        const QString config = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
        const QString local =
            QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        const QString data = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        const QStringList memberFiles{
            config + "/users/" + member + "/settings.ini",
            local + "/users/" + member + "/files/note.txt",
            local + "/viper-browser/users/" + member + "/history.db",
            data + "/viper-browser/users/" + member + "/bookmarks.db",
        };
        for (const QString &path : memberFiles) {
            QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("data");
        }
        const QString adminFile = config + "/users/" + admin + "/settings.ini";
        QVERIFY(QDir().mkpath(QFileInfo(adminFile).absolutePath()));
        {
            QFile file(adminFile);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("keep");
        }
        for (const QString &path : memberFiles) QVERIFY(QFileInfo::exists(path));

        QCOMPARE(session.deleteUser(QStringLiteral("246810"), member, QStringLiteral("M")),
                 QString());
        for (const QString &path : memberFiles)
            QVERIFY2(!QFileInfo::exists(path), qPrintable(path));
        QVERIFY2(!QDir(config + "/users/" + member).exists(), "AppConfig user dir must be removed");
        QVERIFY2(!QDir(local + "/users/" + member).exists(), "AppLocalData user dir must be removed");
        QVERIFY2(!QDir(local + "/viper-browser/users/" + member).exists(),
                 "browser AppLocalData must be removed");
        QVERIFY2(QFileInfo::exists(adminFile), "other users' files must stay untouched");
    }

};

QTEST_GUILESS_MAIN(SessionGateTest)
#include "session_gate_test.moc"

