// 设备绑定（_feat-device-binding/设计.md §2、§4）：数据层与判定层。
//
// 覆盖：bound_devices 建表/幂等/跨用户隔离；全局注册表 0600、懒创建、
// 损坏备份重建；evaluate 五态；管理员名不显示；请求/审批/拒绝流程。
#include "security/DeviceBinding.h"
#include "security/UserDatabase.h"
#include "security/UserService.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <sqlite3.h>

using namespace security;

namespace {

QByteArray keyOf(char fill) { return QByteArray(32, fill); }

const QString kUidA = QStringLiteral("0123456789abcdef0123456789abcdef");
const QString kUidB = QStringLiteral("fedcba9876543210fedcba9876543210");

// 全局注册表里某条请求的当前状态（审批流断言用；pendingFor 只返回 pending）。
QString requestStatus(const DeviceBindingManager &manager, const QString &requestId)
{
    const QJsonArray requests =
        manager.registry().value(QStringLiteral("requests")).toArray();
    for (const QJsonValue &value : requests) {
        const QJsonObject object = value.toObject();
        if (object.value(QStringLiteral("id")).toString() == requestId)
            return object.value(QStringLiteral("status")).toString();
    }
    return {};
}

// 全局表里某个设备的首位绑定者（device_owners 里 kind=first 的用户）。
// 归属从「单个 first_user_id 字段」改成 owners 表，是为了让管理员成为共同
// 首位用户 —— 管理员也要能审批别人对该设备的申请。
QString firstOwnerOf(const DeviceBindingManager &manager, const QString &deviceUid)
{
    const QJsonObject owners = manager.registry().value(QStringLiteral("owners"))
                                   .toObject().value(deviceUid).toObject();
    for (auto it = owners.begin(); it != owners.end(); ++it) {
        if (it.value().toString() == QLatin1String("first")) return it.key();
    }
    return {};
}

bool isOwnerEntry(const DeviceBindingManager &manager, const QString &deviceUid,
                  const QString &userId)
{
    const QJsonObject owners = manager.registry().value(QStringLiteral("owners"))
                                   .toObject().value(deviceUid).toObject();
    return owners.contains(userId);
}

// 直接写入一条历史版本的 device_owners 行（旧版把管理员写成 kind=admin）。
// 只用于验证“历史 kind=admin 行不再是权限依据、写路径会清掉”，不经过生产 API。
bool insertOwnerRow(const QString &registryPath, const QString &deviceUid,
                    const QString &userId, const QString &kind)
{
    sqlite3 *handle = nullptr;
    if (sqlite3_open_v2(registryPath.toUtf8().constData(), &handle,
                        SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
        if (handle) sqlite3_close(handle);
        return false;
    }
    bool ok = false;
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(handle,
                           "INSERT OR REPLACE INTO device_owners(device_uid, user_id, kind, at_ms)"
                           " VALUES(?,?,?,0)",
                           -1, &stmt, nullptr)
        == SQLITE_OK) {
        const QByteArray uidBytes = deviceUid.toUtf8();
        const QByteArray userBytes = userId.toUtf8();
        const QByteArray kindBytes = kind.toUtf8();
        sqlite3_bind_text(stmt, 1, uidBytes.constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, userBytes.constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, kindBytes.constData(), -1, SQLITE_TRANSIENT);
        ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
    }
    sqlite3_close(handle);
    return ok;
}

bool grantsContain(const QJsonArray &grants, const QString &userId, int moduleId,
                   const QString &instance)
{
    for (const QJsonValue &value : grants) {
        const QJsonObject grant = value.toObject();
        if (grant.value(QStringLiteral("user_id")).toString() == userId
            && grant.value(QStringLiteral("module_id")).toInt() == moduleId
            && grant.value(QStringLiteral("instance")).toString() == instance)
            return true;
    }
    return false;
}

// 测试侧参考实现（**不是主机生产代码**）：uid = SHA256(mac(6B) ‖ type(16B,
// 不足补 0))[0:16] → 32 位小写 hex。主机目前没有该算法的实现（只在桥板/模块
// 固件里，见 tests-uncertain.md），这里只用来固定「算法 + 字节布局 + 已知向量」，
// 防止文档里的向量被无声改写、也供将来主机实现直接对齐。
QByteArray moduleUidReference(const QByteArray &mac, const QString &moduleType)
{
    QByteArray payload = mac.left(6);
    if (payload.size() < 6) return {};
    // 固件两侧统一后的回退：NULL / 空串型号按 "GENERIC" 计算（protocol-done.md「验证」节）。
    const QString type = moduleType.isEmpty() ? QStringLiteral("GENERIC") : moduleType;
    QByteArray padded = type.toUtf8().left(16);
    if (padded.size() < 16) padded.append(QByteArray(16 - padded.size(), '\0'));
    payload += padded;
    return QCryptographicHash::hash(payload, QCryptographicHash::Sha256).left(16).toHex();
}

}  // namespace

class DeviceBindingTest final : public QObject
{
    Q_OBJECT
private slots:
    void boundDeviceTableIsUserScoped()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        UserDatabase database(root.path());
        QVERIFY2(database.openForSession(QStringLiteral("usera"), keyOf('a')),
                 qPrintable(database.errorCode()));

        UserDatabase::BoundDevice device;
        device.deviceUid = kUidA;
        device.moduleId = 80;
        device.label = QStringLiteral("desk-01");
        device.firstBoundBy = QStringLiteral("usera");
        device.boundAtMs = 1730000000000LL;
        device.lastSeenMs = 1730000000000LL;
        QVERIFY(database.upsertBoundDevice(device));
        QCOMPARE(database.boundDevices().size(), 1);
        QVERIFY(database.boundDevice(kUidA, nullptr));
        QVERIFY(!database.boundDevice(kUidB, nullptr));

        // 幂等：同 uid 再写只更新可变列，bound_at/first_bound_by 不被改写。
        UserDatabase::BoundDevice again = device;
        again.boundAtMs = 1;  // 尝试改首次绑定时间（必须被忽略）
        again.label = QStringLiteral("renamed");
        again.lastSeenMs = 1730000009000LL;
        QVERIFY(database.upsertBoundDevice(again));
        UserDatabase::BoundDevice stored;
        QVERIFY(database.boundDevice(kUidA, &stored));
        QCOMPARE(stored.boundAtMs, qint64(1730000000000LL));
        QCOMPARE(stored.firstBoundBy, QStringLiteral("usera"));
        QCOMPARE(stored.label, QStringLiteral("renamed"));
        QCOMPARE(stored.lastSeenMs, qint64(1730000009000LL));

        // touch 只前进不后退。
        QVERIFY(database.touchBoundDevice(kUidA, 1730000005000LL));
        QVERIFY(database.boundDevice(kUidA, &stored));
        QCOMPARE(stored.lastSeenMs, qint64(1730000009000LL));
        QVERIFY(!database.touchBoundDevice(kUidB, 1730000009000LL));  // 未绑定的不创建

        // 删除。
        QVERIFY(database.removeBoundDevice(kUidA));
        QVERIFY(database.boundDevices().isEmpty());
        database.close();

        // 跨用户隔离：B 的库看不到 A 的绑定。
        UserDatabase other(root.path());
        QVERIFY2(other.openForSession(QStringLiteral("userb"), keyOf('b')),
                 qPrintable(other.errorCode()));
        QVERIFY(other.boundDevices().isEmpty());
        QVERIFY(!other.boundDevice(kUidA, nullptr));
    }

    void registryIsLazyCreatedAndPrivate()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.json"));
        QVERIFY(!QFile::exists(path));  // 懒创建：构造与 evaluate 都不落盘

        UserDatabase database(root.path());
        QVERIFY(database.openForSession(QStringLiteral("usera"), keyOf('a')));
        DeviceBindingManager manager(path);
        manager.setUserDatabase(&database);
        const auto evaluation = manager.evaluate(kUidA, 80, QStringLiteral("usera"), false);
        QCOMPARE(evaluation.verdict, DeviceBinding::Verdict::FirstBind);
        QVERIFY(!QFile::exists(path));

        QString error;
        QVERIFY2(manager.bindFirst(kUidA, 80, QStringLiteral("usera"),
                                   QStringLiteral("Alice"), false, &error),
                 qPrintable(error));
        QVERIFY(QFile::exists(path));
        const QFile::Permissions permissions = QFile::permissions(path);
        // 0600：只给 owner 读写，group/other 不得可读可写。
        QVERIFY(permissions & QFile::ReadOwner);
        QVERIFY(permissions & QFile::WriteOwner);
        QVERIFY(!(permissions & QFile::ReadGroup));
        QVERIFY(!(permissions & QFile::WriteGroup));
        QVERIFY(!(permissions & QFile::ReadOther));
        QVERIFY(!(permissions & QFile::WriteOther));

        const QJsonObject registry = manager.registry();
        QCOMPARE(registry.value(QStringLiteral("version")).toInt(), 2);
        const QJsonObject entry = registry.value(QStringLiteral("devices"))
                                      .toObject().value(kUidA).toObject();
        QCOMPARE(firstOwnerOf(manager, kUidA), QStringLiteral("usera"));
        QVERIFY(isOwnerEntry(manager, kUidA, QStringLiteral("usera")));
        QCOMPARE(entry.value(QStringLiteral("module_id")).toInt(), 80);
    }

    void corruptRegistryIsBackedUpAndRebuilt()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.json"));
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("{ this is not json");
        }
        DeviceBindingManager manager(path);
        // 损坏不崩溃：evaluate 按空表走 FirstBind。
        QCOMPARE(manager.evaluate(kUidA, 80, QStringLiteral("usera"), false).verdict,
                 DeviceBinding::Verdict::FirstBind);
        QVERIFY(QFile::exists(path + QStringLiteral(".bak")));
        QFile backup(path + QStringLiteral(".bak"));
        QVERIFY(backup.open(QIODevice::ReadOnly));
        QCOMPARE(backup.readAll(), QByteArray("{ this is not json"));

        // 下一次写操作重建可用的空表。
        UserDatabase database(root.path());
        QVERIFY(database.openForSession(QStringLiteral("usera"), keyOf('a')));
        manager.setUserDatabase(&database);
        QString error;
        QVERIFY2(manager.bindFirst(kUidA, 80, QStringLiteral("usera"),
                                   QStringLiteral("Alice"), false, &error),
                 qPrintable(error));
        QVERIFY(QFile::exists(path));
    }

    void evaluateCoversFiveVerdicts()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.json"));
        UserDatabase database(root.path());
        QVERIFY(database.openForSession(QStringLiteral("usera"), keyOf('a')));
        DeviceBindingManager manager(path);
        manager.setUserDatabase(&database);

        // 1) 空/非法 uid → NoUid（旧桥板）。
        QCOMPARE(manager.evaluate(QString(), 80, QStringLiteral("usera"), false).verdict,
                 DeviceBinding::Verdict::NoUid);
        QCOMPARE(manager.evaluate(QStringLiteral("not-a-uid"), 80,
                                  QStringLiteral("usera"), false).verdict,
                 DeviceBinding::Verdict::NoUid);
        // 2) 访客 → GuestBlocked（不读不写）。
        QCOMPARE(manager.evaluate(kUidA, 80, QStringLiteral("usera"), true).verdict,
                 DeviceBinding::Verdict::GuestBlocked);
        // 3) 全局表无此 uid → FirstBind。
        QCOMPARE(manager.evaluate(kUidA, 80, QStringLiteral("usera"), false).verdict,
                 DeviceBinding::Verdict::FirstBind);
        // 4) 自己已绑 → AlreadyBoundBySelf。
        QVERIFY(manager.bindFirst(kUidA, 80, QStringLiteral("usera"),
                                  QStringLiteral("Alice"), false));
        QCOMPARE(manager.evaluate(kUidA, 80, QStringLiteral("usera"), false).verdict,
                 DeviceBinding::Verdict::AlreadyBoundBySelf);
        // 5) 他人已绑 → BoundByOther + owner。
        const auto conflict = manager.evaluate(kUidA, 80, QStringLiteral("userb"), false);
        QCOMPARE(conflict.verdict, DeviceBinding::Verdict::BoundByOther);
        QCOMPARE(conflict.ownerUserId, QStringLiteral("usera"));
        QCOMPARE(conflict.ownerDisplayName, QStringLiteral("Alice"));
        QVERIFY(!conflict.ownerIsAdmin);

        // 管理员 owner：名字必须为空（UI 显示「已被管理员绑定」）。
        UserDatabase databaseB(root.path());
        QVERIFY(databaseB.openForSession(QStringLiteral("admin"), keyOf('m')));
        manager.setUserDatabase(&databaseB);
        QVERIFY(manager.bindFirst(kUidB, 81, QStringLiteral("admin"),
                                  QStringLiteral("AdminName"), true));
        const auto adminConflict = manager.evaluate(kUidB, 81, QStringLiteral("userb"), false);
        QCOMPARE(adminConflict.verdict, DeviceBinding::Verdict::BoundByOther);
        QVERIFY(adminConflict.ownerIsAdmin);
        QVERIFY(adminConflict.ownerDisplayName.isEmpty());
    }

    void requestApproveAndRejectFlow()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.json"));
        UserDatabase ownerDb(root.path());
        QVERIFY(ownerDb.openForSession(QStringLiteral("owner"), keyOf('o')));
        DeviceBindingManager manager(path);
        manager.setUserDatabase(&ownerDb);
        QVERIFY(manager.bindFirst(kUidA, 80, QStringLiteral("owner"),
                                  QStringLiteral("Owner"), false));

        // 申请者不在登录态（首位用户审批时也打不开申请者库）。
        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, QStringLiteral("requester"),
                                       QStringLiteral("Req"), &error), qPrintable(error));
        QCOMPARE(manager.pendingFor(QStringLiteral("owner")).size(), 1);
        QCOMPARE(manager.pendingFor(QStringLiteral("requester")).size(), 0);
        // 幂等：重复申请不新增。
        QVERIFY(manager.requestAccess(kUidA, 80, QStringLiteral("requester"),
                                      QStringLiteral("Req"), &error));
        QCOMPARE(manager.pendingFor(QStringLiteral("owner")).size(), 1);

        const QString requestId = manager.pendingFor(QStringLiteral("owner")).first().id;
        QVERIFY2(manager.approve(requestId, QStringLiteral("owner"), &error),
                 qPrintable(error));
        QVERIFY(manager.pendingFor(QStringLiteral("owner")).isEmpty());
        // 批准后申请者判定为「已被授权」（未落库由 attach 时 bindLocal 补）。
        QCOMPARE(manager.evaluate(kUidA, 80, QStringLiteral("requester"), false).verdict,
                 DeviceBinding::Verdict::AlreadyBoundBySelf);

        // 申请者登录后落本库（跨用户隔离：owner 库不受影响）。
        UserDatabase requesterDb(root.path());
        QVERIFY(requesterDb.openForSession(QStringLiteral("requester"), keyOf('r')));
        manager.setUserDatabase(&requesterDb);
        QVERIFY2(manager.bindLocal(kUidA, 80, QStringLiteral("requester"), &error),
                 qPrintable(error));
        QCOMPARE(requesterDb.boundDevices().size(), 1);

        // 拒绝：另一台设备的请求被拒后，申请者不会得到 AlreadyBoundBySelf。
        UserDatabase ownerDb2(root.path());
        QVERIFY(ownerDb2.openForSession(QStringLiteral("owner"), keyOf('o')));
        manager.setUserDatabase(&ownerDb2);
        QVERIFY(manager.requestAccess(kUidA, 80, QStringLiteral("userb"),
                                      QStringLiteral("Bob"), &error));
        const auto pending = manager.pendingFor(QStringLiteral("owner"));
        QCOMPARE(pending.size(), 1);
        QVERIFY2(manager.reject(pending.first().id, QStringLiteral("owner"), &error),
                 qPrintable(error));
        QCOMPARE(manager.evaluate(kUidA, 80, QStringLiteral("userb"), false).verdict,
                 DeviceBinding::Verdict::BoundByOther);
    }

    // 审批流 §4.2：首次绑定必须同时落两处 —— 本用户库 + 全局表 first_user_id。
    void firstBindWritesUserTableAndGlobalRegistry()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.json"));
        UserDatabase database(root.path());
        QVERIFY(database.openForSession(QStringLiteral("usera"), keyOf('a')));

        DeviceBindingManager manager(path);
        manager.setUserDatabase(&database);
        QString error;
        QVERIFY2(manager.bindFirst(kUidA, 80, QStringLiteral("usera"),
                                   QStringLiteral("Alice"), false, &error),
                 qPrintable(error));

        // ① 本用户库：记录存在，且字段来自这次绑定（不是默认值）。
        UserDatabase::BoundDevice stored;
        QVERIFY2(database.boundDevice(kUidA, &stored), "首次绑定后用户库必须有记录");
        QCOMPARE(stored.moduleId, 80);
        QCOMPARE(stored.firstBoundBy, QStringLiteral("usera"));
        QCOMPARE(stored.label, QString());  // 未改名时为空，由 UI 回退模块名
        QVERIFY(stored.boundAtMs > 0);
        QVERIFY(stored.autoConnect);                  // §2.1 默认自动连接
        QCOMPARE(database.boundDevices().size(), 1);  // 用户隔离：只出现自己绑的

        // ② 全局表：首位绑定者记在 device_owners 里（管理员是共同首位用户），
        //    且不含业务数据。
        const QJsonObject entry = manager.registry().value(QStringLiteral("devices"))
                                      .toObject().value(kUidA).toObject();
        QCOMPARE(firstOwnerOf(manager, kUidA), QStringLiteral("usera"));
        QCOMPARE(entry.value(QStringLiteral("display_name")).toString(),
                 QStringLiteral("Alice"));
        QCOMPARE(entry.value(QStringLiteral("module_id")).toInt(), 80);
        QVERIFY(!entry.value(QStringLiteral("is_admin")).toBool());
    }

    // §4.1 / §6：B attach 同一 uid → BoundByOther；evaluate 只判定，不得顺手把
    // 绑定写进 B 的库。owner 是管理员时显示名必须为空（UI 写「已被管理员绑定」）。
    void boundByOtherDoesNotWriteRequesterDatabase()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.json"));
        UserDatabase ownerDb(root.path());
        QVERIFY(ownerDb.openForSession(QStringLiteral("admin"), keyOf('m')));
        DeviceBindingManager manager(path);
        manager.setUserDatabase(&ownerDb);
        QVERIFY(manager.bindFirst(kUidA, 80, QStringLiteral("admin"),
                                  QStringLiteral("AdminName"), true));

        // B 是登录态：自己的库打开着，attach 同一 uid。
        UserDatabase requesterDb(root.path());
        QVERIFY(requesterDb.openForSession(QStringLiteral("userb"), keyOf('b')));
        manager.setUserDatabase(&requesterDb);

        const auto conflict = manager.evaluate(kUidA, 80, QStringLiteral("userb"), false);
        QCOMPARE(conflict.verdict, DeviceBinding::Verdict::BoundByOther);
        QCOMPARE(conflict.ownerUserId, QStringLiteral("admin"));
        QVERIFY(conflict.ownerIsAdmin);
        QVERIFY2(conflict.ownerDisplayName.isEmpty(),
                 "管理员作为 owner 时不得暴露显示名");
        QVERIFY2(requesterDb.boundDevices().isEmpty(),
                 "BoundByOther 是只读判定，不得写申请者库");
    }

    // §4.3 / §4.4：B 发请求 → A 能看到；A 拒绝后请求置 rejected，B 再 attach
    // 仍是 BoundByOther，且未获授权时 bindLocal 必须拒绝（越权写防线）。
    void rejectedRequestKeepsBoundByOtherAndBlocksLocalBind()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.json"));
        UserDatabase ownerDb(root.path());
        QVERIFY(ownerDb.openForSession(QStringLiteral("usera"), keyOf('a')));
        DeviceBindingManager manager(path);
        manager.setUserDatabase(&ownerDb);
        QVERIFY(manager.bindFirst(kUidA, 80, QStringLiteral("usera"),
                                  QStringLiteral("Alice"), false));

        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, QStringLiteral("userb"),
                                       QStringLiteral("Bob"), &error), qPrintable(error));
        QCOMPARE(manager.pendingFor(QStringLiteral("usera")).size(), 1);
        const QString requestId = manager.pendingFor(QStringLiteral("usera")).first().id;
        QCOMPARE(requestStatus(manager, requestId), QStringLiteral("pending"));

        // 未批准前：B 的 attach 仍是 BoundByOther，bindLocal 不能落库。
        UserDatabase requesterDb(root.path());
        QVERIFY(requesterDb.openForSession(QStringLiteral("userb"), keyOf('b')));
        manager.setUserDatabase(&requesterDb);
        QCOMPARE(manager.evaluate(kUidA, 80, QStringLiteral("userb"), false).verdict,
                 DeviceBinding::Verdict::BoundByOther);
        QVERIFY2(!manager.bindLocal(kUidA, 80, QStringLiteral("userb"), &error),
                 "未获首位用户批准的申请者不得写库");
        QCOMPARE(error, QStringLiteral("NOT_AUTHORIZED"));
        QVERIFY(requesterDb.boundDevices().isEmpty());

        // A 拒绝。
        QVERIFY2(manager.reject(requestId, QStringLiteral("usera"), &error), qPrintable(error));
        QCOMPARE(requestStatus(manager, requestId), QStringLiteral("rejected"));
        QVERIFY(manager.pendingFor(QStringLiteral("usera")).isEmpty());
        // B 再 attach：仍是 BoundByOther（拒绝不会变成「自己已绑」）。
        QCOMPARE(manager.evaluate(kUidA, 80, QStringLiteral("userb"), false).verdict,
                 DeviceBinding::Verdict::BoundByOther);
        QVERIFY(requesterDb.boundDevices().isEmpty());
    }

    // §4.4.3 + 实现偏差（data-core-done §五-1）：允许只把请求置 approved，
    // 申请者下次 attach 时 evaluate 返回 AlreadyBoundBySelf、由 bindLocal 懒落库。
    void approvedRequestUnlocksLazyLocalBind()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.json"));
        UserDatabase ownerDb(root.path());
        QVERIFY(ownerDb.openForSession(QStringLiteral("usera"), keyOf('a')));
        DeviceBindingManager manager(path);
        manager.setUserDatabase(&ownerDb);
        QVERIFY(manager.bindFirst(kUidA, 80, QStringLiteral("usera"),
                                  QStringLiteral("Alice"), false));

        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, QStringLiteral("userb"),
                                       QStringLiteral("Bob"), &error), qPrintable(error));
        const QString requestId = manager.pendingFor(QStringLiteral("usera")).first().id;
        QVERIFY2(manager.approve(requestId, QStringLiteral("usera"), &error), qPrintable(error));
        QCOMPARE(requestStatus(manager, requestId), QStringLiteral("approved"));
        QVERIFY(manager.pendingFor(QStringLiteral("usera")).isEmpty());

        // 审批只改全局表：申请者库此刻仍是空的（A 登录时打不开 B 的库）。
        UserDatabase requesterDb(root.path());
        QVERIFY(requesterDb.openForSession(QStringLiteral("userb"), keyOf('b')));
        manager.setUserDatabase(&requesterDb);
        QVERIFY(requesterDb.boundDevices().isEmpty());

        // 下次 attach：已授权 → AlreadyBoundBySelf（懒落库路径）。
        const auto evaluation = manager.evaluate(kUidA, 80, QStringLiteral("userb"), false);
        QCOMPARE(evaluation.verdict, DeviceBinding::Verdict::AlreadyBoundBySelf);
        QCOMPARE(evaluation.ownerUserId, QStringLiteral("usera"));
        QVERIFY(requesterDb.boundDevices().isEmpty());  // evaluate 仍无副作用

        // ConnectionManager 在此调 bindLocal()：本用户库补写，首位用户不变。
        QVERIFY2(manager.bindLocal(kUidA, 80, QStringLiteral("userb"), &error),
                 qPrintable(error));
        QCOMPARE(requesterDb.boundDevices().size(), 1);
        UserDatabase::BoundDevice stored;
        QVERIFY(requesterDb.boundDevice(kUidA, &stored));
        QCOMPARE(stored.firstBoundBy, QStringLiteral("userb"));
        QCOMPARE(stored.moduleId, 80);
        QCOMPARE(manager.evaluate(kUidA, 80, QStringLiteral("userb"), false).verdict,
                 DeviceBinding::Verdict::AlreadyBoundBySelf);
        // 全局表首位用户不受审批影响。
        QCOMPARE(firstOwnerOf(manager, kUidA), QStringLiteral("usera"));
    }

    // §6：访客不读不写任何绑定数据 —— 不创建注册表、不改动已有注册表。
    void guestEvaluationLeavesRegistryUntouched()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.json"));

        // ① 没有注册表：访客判定不得因「懒创建/损坏备份」产生文件。
        DeviceBindingManager fresh(path);
        QCOMPARE(fresh.evaluate(kUidA, 80, QStringLiteral("guest-user"), true).verdict,
                 DeviceBinding::Verdict::GuestBlocked);
        QVERIFY2(!QFile::exists(path), "访客判定不得创建全局注册表");
        // uid 校验先于访客判定：无指纹仍是 NoUid（旧桥板语义优先）。
        QCOMPARE(fresh.evaluate(QString(), 80, QStringLiteral("guest-user"), true).verdict,
                 DeviceBinding::Verdict::NoUid);

        // ② 已有注册表：访客判定前后内容逐字节不变。
        UserDatabase ownerDb(root.path());
        QVERIFY(ownerDb.openForSession(QStringLiteral("usera"), keyOf('a')));
        fresh.setUserDatabase(&ownerDb);
        QVERIFY(fresh.bindFirst(kUidA, 80, QStringLiteral("usera"),
                                QStringLiteral("Alice"), false));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray before = file.readAll();
        file.close();
        QVERIFY(!before.isEmpty());

        QCOMPARE(fresh.evaluate(kUidA, 80, QStringLiteral("guest-user"), true).verdict,
                 DeviceBinding::Verdict::GuestBlocked);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), before);
    }

    // P1-1（回归）：用户库还没就绪时首绑不能「算已处理」。
    //
    // 登录时序是 begin() 先发 changed（那一刻 session_.database() 还是空）、
    // openDatabase() 之后才有库。旧实现在调 bindFirst 之前就置了 bindingHandled，
    // 于是 NOT_READY 之后永不重试，设备表永远是空的。这里锁住数据层语义：
    // 失败不落任何东西，库到了以后重试必须成功。
    void firstBindRetriesAfterDatabaseBecomesAvailable()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.db"));
        DeviceBindingManager manager(path);
        manager.setUserDatabase(nullptr);

        QString error;
        QVERIFY(!manager.bindFirst(kUidA, 80, QStringLiteral("usera"),
                                   QStringLiteral("Alice"), false, &error));
        QCOMPARE(error, QStringLiteral("NOT_READY"));
        // 失败不得占掉归属：否则一次时序抖动就把这台设备锁给一个没写成功的用户。
        QCOMPARE(manager.evaluate(kUidA, 80, QStringLiteral("userb"), false).verdict,
                 DeviceBinding::Verdict::FirstBind);

        UserDatabase database(root.path());
        QVERIFY(database.openForSession(QStringLiteral("usera"), keyOf('a')));
        manager.setUserDatabase(&database);
        QVERIFY2(manager.bindFirst(kUidA, 80, QStringLiteral("usera"), QStringLiteral("Alice"),
                                   false, &error), qPrintable(error));
        QCOMPARE(database.boundDevices().size(), 1);
        QCOMPARE(firstOwnerOf(manager, kUidA), QStringLiteral("usera"));
        // module_instance 要落库：没有它，登录后无法凭绑定记录找回会话。
        QCOMPARE(database.boundDevices().first().moduleInstance, QString());
    }

    // P1-3（回归）：未登录时插入「已归属他人」的设备，不得提示冲突。
    //
    // 旧实现把空 userId 当成「不是我」，直接判 BoundByOther 并弹窗；弹窗里的
    // 「发送绑定请求」在未登录时必然失败，用户点完什么都没发生。未登录时既
    // 不能发请求也没人审批，正确做法是静默等登录后重判。
    void unloggedSessionDefersOwnershipVerdict()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.db"));
        UserDatabase ownerDb(root.path());
        QVERIFY(ownerDb.openForSession(QStringLiteral("usera"), keyOf('a')));
        DeviceBindingManager manager(path);
        manager.setUserDatabase(&ownerDb);
        QVERIFY(manager.bindFirst(kUidA, 80, QStringLiteral("usera"),
                                  QStringLiteral("Alice"), false));

        QCOMPARE(manager.evaluate(kUidA, 80, QString(), false).verdict,
                 DeviceBinding::Verdict::SessionRequired);
        // 登录后重判才落到 BoundByOther，并且拿得到 owner 的显示名。
        const DeviceBinding::Evaluation after =
            manager.evaluate(kUidA, 80, QStringLiteral("userb"), false);
        QCOMPARE(after.verdict, DeviceBinding::Verdict::BoundByOther);
        QCOMPARE(after.ownerDisplayName, QStringLiteral("Alice"));
        QVERIFY(!after.ownerIsAdmin);
        // 没有归属的设备在未登录时仍是 FirstBind：登录后可以直接首绑。
        QCOMPARE(manager.evaluate(kUidB, 81, QString(), false).verdict,
                 DeviceBinding::Verdict::FirstBind);
    }

    // P1-2（回归）：首位绑定用户被删除后，设备必须能重新被首绑。
    // 旧实现删号只删 users.json 和用户库，注册表残留一个不存在的 owner：
    // 其他人插入该设备永远得到 BoundByOther，请求无人审批，设备永久锁死。
    void deletedOwnerReleasesDeviceAndRequests()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.db"));
        UserDatabase ownerDb(root.path());
        QVERIFY(ownerDb.openForSession(QStringLiteral("usera"), keyOf('a')));
        DeviceBindingManager manager(path);
        manager.setUserDatabase(&ownerDb);
        QVERIFY(manager.bindFirst(kUidA, 80, QStringLiteral("usera"),
                                  QStringLiteral("Alice"), false));

        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, QStringLiteral("userb"),
                                       QStringLiteral("Bob"), &error), qPrintable(error));
        QCOMPARE(manager.pendingFor(QStringLiteral("usera")).size(), 1);

        QCOMPARE(manager.releaseOwnedDevices(QStringLiteral("usera")), 1);
        // 归属清空后：无人是 owner，设备回到 FirstBind，待办请求一并清掉。
        QVERIFY(manager.ownersOf(kUidA).isEmpty());
        QCOMPARE(manager.evaluate(kUidA, 80, QStringLiteral("userb"), false).verdict,
                 DeviceBinding::Verdict::FirstBind);
        QVERIFY(manager.pendingFor(QStringLiteral("usera")).isEmpty());
    }

    // P1-5（回归）：审批的 owner 校验必须在判定层。
    // 旧实现只凭 requestId 就改状态，任何登录用户拿到 id 都能批准别人的请求；
    // 权限判定放在 UI「不显示按钮」上不算防护。
    void approveAndRejectRequireOwner()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.db"));
        UserDatabase ownerDb(root.path());
        QVERIFY(ownerDb.openForSession(QStringLiteral("usera"), keyOf('a')));
        DeviceBindingManager manager(path);
        manager.setUserDatabase(&ownerDb);
        QVERIFY(manager.bindFirst(kUidA, 80, QStringLiteral("usera"),
                                  QStringLiteral("Alice"), false));

        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, QStringLiteral("userb"),
                                       QStringLiteral("Bob"), &error), qPrintable(error));
        const QString requestId = manager.pendingFor(QStringLiteral("usera")).first().id;

        QVERIFY(!manager.approve(requestId, QStringLiteral("userb"), &error));
        QCOMPARE(error, QStringLiteral("NOT_AUTHORIZED"));
        QVERIFY(!manager.reject(requestId, QStringLiteral("userb"), &error));
        QCOMPARE(error, QStringLiteral("NOT_AUTHORIZED"));
        QVERIFY(!manager.revoke(requestId, QStringLiteral("userb"), &error));
        QCOMPARE(error, QStringLiteral("NOT_AUTHORIZED"));
        QCOMPARE(requestStatus(manager, requestId), QStringLiteral("pending"));

        QVERIFY2(manager.approve(requestId, QStringLiteral("usera"), &error),
                 qPrintable(error));
        QCOMPARE(requestStatus(manager, requestId), QStringLiteral("approved"));
        // 已批准不是 pending：重复批/拒必须报 NOT_PENDING，且状态不变。
        QVERIFY(!manager.reject(requestId, QStringLiteral("usera"), &error));
        QCOMPARE(error, QStringLiteral("NOT_PENDING"));
        QVERIFY(!manager.approve(requestId, QStringLiteral("usera"), &error));
        QCOMPARE(error, QStringLiteral("NOT_PENDING"));
        QCOMPARE(requestStatus(manager, requestId), QStringLiteral("approved"));
        // 申请者本人不能撤销自己的授权，只有有效所有者可以。
        QVERIFY(!manager.revoke(requestId, QStringLiteral("userb"), &error));
        QCOMPARE(error, QStringLiteral("NOT_AUTHORIZED"));
        QCOMPARE(requestStatus(manager, requestId), QStringLiteral("approved"));
        QVERIFY2(manager.revoke(requestId, QStringLiteral("usera"), &error), qPrintable(error));
        QCOMPARE(requestStatus(manager, requestId), QStringLiteral("revoked"));
        // 已撤销的请求可由所有者重新批准恢复（与 revoke 的“恢复访问”契约一致）。
        QVERIFY2(manager.approve(requestId, QStringLiteral("usera"), &error), qPrintable(error));
        QCOMPARE(requestStatus(manager, requestId), QStringLiteral("approved"));
    }

    // 需求「标记该用户以及管理员为首次绑定用户」：管理员是共同首位用户。
    // 首位绑定者不变（firstOwnerOf 仍是绑的人），但管理员也进 device_owners，
    // 所以别人对该设备的申请由他和首位用户一起收到、也都能批。
    void adminIsCoOwnerOfFirstBoundDevice()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        UserService users(QDir(root.path()).filePath(QStringLiteral("users.json")));
        const QString adminId =
            users.createInitialAdmin(QStringLiteral("Admin"), QStringLiteral("111111"));
        QVERIFY2(!adminId.isEmpty(), "初始管理员创建失败");
        const QString aliceId = users.createUser(adminId, QStringLiteral("Alice"),
                                                 QStringLiteral("222222"));
        QVERIFY2(!aliceId.isEmpty(), "普通用户创建失败");

        UserDatabase aliceDb(root.path());
        QVERIFY(aliceDb.openForSession(aliceId, keyOf('a')));
        DeviceBindingManager manager(
            QDir(root.path()).filePath(QStringLiteral("device-registry.db")));
        manager.setUserService(&users);
        manager.setUserDatabase(&aliceDb);
        QVERIFY(manager.bindFirst(kUidA, 80, aliceId, QStringLiteral("Alice"), false));

        QCOMPARE(firstOwnerOf(manager, kUidA), aliceId);
        QVERIFY(isOwnerEntry(manager, kUidA, aliceId));
        // 新模型：管理员不写入 device_owners（不再回写 kind=admin 行）；权限按
        // UserService 的启用管理员动态判定。旧 kind=admin 行不再作为权限依据。
        QVERIFY2(!isOwnerEntry(manager, kUidA, adminId),
                 "管理员不应被批量回写成 owner 行；动态判定即可");
        QVERIFY2(manager.ownersOf(kUidA).contains(adminId),
                 "有效所有者展示必须包含当前启用管理员");
        // 管理员自己插入该设备：算「已绑给自己」，不弹冲突。
        QCOMPARE(manager.evaluate(kUidA, 80, adminId, false).verdict,
                 DeviceBinding::Verdict::AlreadyBoundBySelf);
        // 管理员也能收到并批准别人的申请。
        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, QStringLiteral("bob"), QStringLiteral("Bob"),
                                       &error), qPrintable(error));
        const QList<DeviceBinding::PendingRequest> pending = manager.pendingFor(adminId);
        QCOMPARE(pending.size(), 1);
        QVERIFY2(manager.approve(pending.first().id, adminId, &error), qPrintable(error));
    }

    // 指纹算法一致性（_feat-device-binding/设计.md §1 / protocol-done.md「验证」节）：
    // uid = SHA256(module_mac(6B) ‖ module_type(16B 定长，不足补 0))[0:16] → 32 位小写 hex。
    //
    // 主机侧**没有**该算法的生产实现（只有桥板与模块固件各一份，两侧已用 7 组输入
    // 对拍 7/7 一致）。本用例用测试侧参考实现固定「算法 + 字节布局 + 已知向量」：
    // ① 防止文档/固件里的向量被无声改写；② 将来主机实现时可直接对齐同一组断言。
    // 注意：这不是对生产代码的覆盖（见 tests-uncertain.md）。
    void fingerprintVectorsMatchFirmwareAlgorithm()
    {
        const QByteArray mac = QByteArray::fromHex("246f28aabbcc");  // 24:6f:28:aa:bb:cc
        QCOMPARE(mac.size(), 6);

        struct Vector { const char *type; const char *uid; };
        const Vector vectors[] = {
            {"GENERIC", "c86b514f715ab8ca4870e37fe7e8e149"},
            {"ABCDEFGHIJKLMNO", "ec6f1e93ebe935fe050e06d59191f9b2"},  // 15 字符
            {"ENV SENSOR", "d4887c907199b771474e4cf8744f4ca1"},
            // 固件两侧统一后的空/NULL 回退：按 "GENERIC" 计算。
            {"", "c86b514f715ab8ca4870e37fe7e8e149"},
        };
        for (const Vector &vector : vectors) {
            const QByteArray uid = moduleUidReference(mac, QString::fromLatin1(vector.type));
            QCOMPARE(uid.size(), 32);
            QCOMPARE(uid, QByteArray(vector.uid));
            QCOMPARE(uid, uid.toLower());  // 必须小写：主机侧正则只认 [0-9a-f]{32}
            QVERIFY(DeviceBinding::validDeviceUid(QString::fromLatin1(uid)));
        }
    }
    // 动态管理员（§4）：新管理员无需回写注册表即是有效所有者/审批者；
    // 停用管理员立即失去审批权；旧 kind=admin 行不再算权限依据。
    void adminsAreDynamicOwnersAndDisabledAdminsLoseAccess()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        UserService users(QDir(root.path()).filePath(QStringLiteral("users.json")));
        const QString adminId =
            users.createInitialAdmin(QStringLiteral("Admin"), QStringLiteral("111111"));
        QVERIFY(!adminId.isEmpty());
        const QString aliceId =
            users.createUser(adminId, QStringLiteral("Alice"), QStringLiteral("222222"));
        const QString bobId =
            users.createUser(adminId, QStringLiteral("Bob"), QStringLiteral("333333"));
        const QString daveId =
            users.createUser(adminId, QStringLiteral("Dave"), QStringLiteral("444444"));
        QVERIFY(!aliceId.isEmpty() && !bobId.isEmpty() && !daveId.isEmpty());

        UserDatabase aliceDb(root.path());
        QVERIFY(aliceDb.openForSession(aliceId, keyOf('a')));
        DeviceBindingManager manager(
            QDir(root.path()).filePath(QStringLiteral("device-registry.db")));
        manager.setUserService(&users);
        manager.setUserDatabase(&aliceDb);
        QVERIFY(manager.bindFirst(kUidA, 80, aliceId, QStringLiteral("Alice"), false));

        // 首个绑定者之后才创建的管理员（newAdmin）无需回写就是审批者。
        const QString newAdmin =
            users.createUser(adminId, QStringLiteral("NewAdmin"), QStringLiteral("555555"), true);
        QVERIFY(!newAdmin.isEmpty());
        QVERIFY(!isOwnerEntry(manager, kUidA, newAdmin));
        QCOMPARE(manager.evaluate(kUidA, 80, newAdmin, false).verdict,
                 DeviceBinding::Verdict::AlreadyBoundBySelf);
        QVERIFY(manager.ownersOf(kUidA).contains(newAdmin));

        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, bobId, QStringLiteral("Bob"), &error),
                 qPrintable(error));
        const auto adminPending = manager.pendingFor(newAdmin);
        QCOMPARE(adminPending.size(), 1);
        QVERIFY2(manager.approve(adminPending.first().id, newAdmin, &error), qPrintable(error));
        QCOMPARE(manager.evaluate(kUidA, 80, bobId, false).verdict,
                 DeviceBinding::Verdict::AlreadyBoundBySelf);

        // 停用管理员：不再收到待审批请求，也不能审批；新管理员自动接替。
        QVERIFY(users.disableUser(adminId, newAdmin));
        QVERIFY2(manager.requestAccess(kUidA, 80, daveId, QStringLiteral("Dave"), &error),
                 qPrintable(error));
        QVERIFY(manager.pendingFor(newAdmin).isEmpty());
        const auto davePending = manager.pendingFor(adminId);
        QCOMPARE(davePending.size(), 1);
        QVERIFY(!manager.approve(davePending.first().id, newAdmin, &error));
        QCOMPARE(error, QStringLiteral("NOT_AUTHORIZED"));
        QCOMPARE(manager.evaluate(kUidA, 80, newAdmin, false).verdict,
                 DeviceBinding::Verdict::BoundByOther);
        QVERIFY2(manager.approve(davePending.first().id, adminId, &error), qPrintable(error));
        // 任一启用管理员批准后，被停用的旧管理员 approve 仍不能越权。
        QVERIFY(!manager.revoke(davePending.first().id, newAdmin, &error));
        QCOMPARE(error, QStringLiteral("NOT_AUTHORIZED"));
    }

    // 所有者删除策略（§4）：首所有者删除但仍有启用管理员时设备不消失；待审批
    // 请求保留给管理员；已批准请求继续有效；不转移数据；最后一位有效所有者
    // 删除后才释放设备。
    void ownerDeletionKeepsDeviceWhileEnabledAdminRemains()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        UserService users(QDir(root.path()).filePath(QStringLiteral("users.json")));
        const QString adminId =
            users.createInitialAdmin(QStringLiteral("Admin"), QStringLiteral("111111"));
        const QString aliceId =
            users.createUser(adminId, QStringLiteral("Alice"), QStringLiteral("222222"));
        const QString bobId =
            users.createUser(adminId, QStringLiteral("Bob"), QStringLiteral("333333"));
        const QString daveId =
            users.createUser(adminId, QStringLiteral("Dave"), QStringLiteral("444444"));
        QVERIFY(!adminId.isEmpty() && !aliceId.isEmpty() && !bobId.isEmpty() && !daveId.isEmpty());

        UserDatabase aliceDb(root.path());
        QVERIFY(aliceDb.openForSession(aliceId, keyOf('a')));
        DeviceBindingManager manager(
            QDir(root.path()).filePath(QStringLiteral("device-registry.db")));
        manager.setUserService(&users);
        manager.setUserDatabase(&aliceDb);
        QVERIFY(manager.bindFirst(kUidA, 80, aliceId, QStringLiteral("Alice"), false));

        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, bobId, QStringLiteral("Bob"), &error),
                 qPrintable(error));
        const auto bobPending = manager.pendingFor(aliceId);
        QCOMPARE(bobPending.size(), 1);
        QVERIFY2(manager.approve(bobPending.first().id, aliceId, &error), qPrintable(error));
        QVERIFY2(manager.requestAccess(kUidA, 80, daveId, QStringLiteral("Dave"), &error),
                 qPrintable(error));

        // 删除首所有者（账户记录已从 UserService 移除，之后宿主调 release）。
        QVERIFY(users.removeRecord(aliceId));
        QCOMPARE(manager.releaseOwnedDevices(aliceId), 1);
        QVERIFY2(manager.registry().value(QStringLiteral("devices")).toObject().contains(kUidA),
                 "有启用管理员时设备不能随首所有者消失");
        QVERIFY(!isOwnerEntry(manager, kUidA, aliceId));
        QVERIFY(manager.ownersOf(kUidA).contains(adminId));
        // 已批准请求继续有效。
        QCOMPARE(manager.evaluate(kUidA, 80, bobId, false).verdict,
                 DeviceBinding::Verdict::AlreadyBoundBySelf);
        // 待审批请求保留给管理员。
        const auto keptPending = manager.pendingFor(adminId);
        QCOMPARE(keptPending.size(), 1);
        QCOMPARE(keptPending.first().requesterUserId, daveId);
        // 管理员是有效所有者，可直接审批。
        QVERIFY2(manager.approve(keptPending.first().id, adminId, &error), qPrintable(error));
        QCOMPARE(manager.evaluate(kUidA, 80, daveId, false).verdict,
                 DeviceBinding::Verdict::AlreadyBoundBySelf);
        // 设备不归任何个人账户“接管”：数据仍在各用户自己的库里，未发生转移。
        QVERIFY(manager.evaluate(kUidA, 80, adminId, false).verdict
                == DeviceBinding::Verdict::AlreadyBoundBySelf);

        // 最后一位启用管理员也被删除：设备与请求释放，可重新首绑。
        QVERIFY(users.removeRecord(adminId));
        QVERIFY(manager.releaseOwnedDevices(adminId) >= 1);
        QVERIFY(!manager.registry().value(QStringLiteral("devices")).toObject().contains(kUidA));
        QCOMPARE(manager.evaluate(kUidA, 80, bobId, false).verdict,
                 DeviceBinding::Verdict::FirstBind);
    }

    // 撤权与解绑（§4）：撤回已批准请求后立即变为 Revoked，重新批准恢复；
    // 已批准申请者自己解绑会撤销其请求并清本机绑定。
    void revokeAndRequesterUnbindClearApproval()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.db"));
        UserDatabase ownerDb(root.path());
        QVERIFY(ownerDb.openForSession(QStringLiteral("usera"), keyOf('a')));
        DeviceBindingManager manager(path);
        manager.setUserDatabase(&ownerDb);
        QVERIFY(manager.bindFirst(kUidA, 80, QStringLiteral("usera"),
                                  QStringLiteral("Alice"), false, nullptr,
                                  QStringLiteral("inst-1")));

        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, QStringLiteral("userb"),
                                       QStringLiteral("Bob"), &error), qPrintable(error));
        const auto pending = manager.pendingFor(QStringLiteral("usera"));
        QCOMPARE(pending.size(), 1);
        const QString requestId = pending.first().id;
        QVERIFY2(manager.approve(requestId, QStringLiteral("usera"), &error), qPrintable(error));
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"),
                                        QStringLiteral("userb"), false).verdict,
                 DeviceBinding::AccessVerdict::Allowed);
        QVERIFY(grantsContain(manager.hypervisorAccessGrants(), QStringLiteral("userb"), 80,
                              QStringLiteral("inst-1")));
        QVERIFY2(manager.revoke(requestId, QStringLiteral("usera"), &error), qPrintable(error));
        QCOMPARE(manager.requestStatus(requestId), QStringLiteral("revoked"));
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"),
                                        QStringLiteral("userb"), false).verdict,
                 DeviceBinding::AccessVerdict::Revoked);
        QVERIFY(!grantsContain(manager.hypervisorAccessGrants(), QStringLiteral("userb"), 80,
                               QStringLiteral("inst-1")));
        QVERIFY(!manager.revoke(requestId, QStringLiteral("usera"), &error));
        QCOMPARE(error, QStringLiteral("NOT_REVOCABLE"));
        // 所有者也可以直接对已撤销请求重新批准恢复访问。
        QVERIFY2(manager.approve(requestId, QStringLiteral("usera"), &error), qPrintable(error));
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"),
                                        QStringLiteral("userb"), false).verdict,
                 DeviceBinding::AccessVerdict::Allowed);
        QVERIFY(grantsContain(manager.hypervisorAccessGrants(), QStringLiteral("userb"), 80,
                              QStringLiteral("inst-1")));
        QVERIFY2(manager.revoke(requestId, QStringLiteral("usera"), &error), qPrintable(error));

        // 重新申请 + 批准恢复访问。
        QVERIFY2(manager.requestAccess(kUidA, 80, QStringLiteral("userb"),
                                       QStringLiteral("Bob"), &error), qPrintable(error));
        const auto again = manager.pendingFor(QStringLiteral("usera"));
        QCOMPARE(again.size(), 1);
        QVERIFY2(manager.approve(again.first().id, QStringLiteral("usera"), &error),
                 qPrintable(error));
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"),
                                        QStringLiteral("userb"), false).verdict,
                 DeviceBinding::AccessVerdict::Allowed);

        // 已批准申请者在本机落库，然后主动解绑：本机记录删除 + 请求置 revoked。
        UserDatabase requesterDb(root.path());
        QVERIFY(requesterDb.openForSession(QStringLiteral("userb"), keyOf('b')));
        manager.setUserDatabase(&requesterDb);
        QVERIFY2(manager.bindLocal(kUidA, 80, QStringLiteral("userb"), &error,
                                   QStringLiteral("inst-1")), qPrintable(error));
        QCOMPARE(requesterDb.boundDevices().size(), 1);
        QVERIFY2(manager.unbind(kUidA, QStringLiteral("userb"), &error), qPrintable(error));
        QVERIFY(requesterDb.boundDevices().isEmpty());
        QCOMPARE(manager.requestStatus(again.first().id), QStringLiteral("revoked"));
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"),
                                        QStringLiteral("userb"), false).verdict,
                 DeviceBinding::AccessVerdict::Revoked);
        QVERIFY(!grantsContain(manager.hypervisorAccessGrants(), QStringLiteral("userb"), 80,
                               QStringLiteral("inst-1")));
        QVERIFY(grantsContain(manager.hypervisorAccessGrants(), QStringLiteral("usera"), 80,
                              QStringLiteral("inst-1")));
        // 首个所有者仍在，设备本身不受影响。
        QCOMPARE(manager.evaluate(kUidA, 80, QStringLiteral("usera"), false).verdict,
                 DeviceBinding::Verdict::AlreadyBoundBySelf);
    }

    // 授权按设备实例（deviceUid + module_instance），不是 module_id：同一设备
    // 登记在 inst-1 时，inst-2 的所有者与已批准用户都不能使用；bindLocal 用新
    // 实例名重建会话时更新登记作用域。
    void authorizationIsScopedToDeviceInstance()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.db"));
        UserDatabase ownerDb(root.path());
        QVERIFY(ownerDb.openForSession(QStringLiteral("usera"), keyOf('a')));
        DeviceBindingManager manager(path);
        manager.setUserDatabase(&ownerDb);
        QVERIFY(manager.bindFirst(kUidA, 80, QStringLiteral("usera"),
                                  QStringLiteral("Alice"), false, nullptr,
                                  QStringLiteral("inst-1")));
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"),
                                        QStringLiteral("usera"), false).verdict,
                 DeviceBinding::AccessVerdict::Allowed);
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-2"),
                                        QStringLiteral("usera"), false).verdict,
                 DeviceBinding::AccessVerdict::Unbound);

        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, QStringLiteral("userb"),
                                       QStringLiteral("Bob"), &error), qPrintable(error));
        const auto pending = manager.pendingFor(QStringLiteral("usera"));
        QCOMPARE(pending.size(), 1);
        QVERIFY2(manager.approve(pending.first().id, QStringLiteral("usera"), &error),
                 qPrintable(error));
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"),
                                        QStringLiteral("userb"), false).verdict,
                 DeviceBinding::AccessVerdict::Allowed);
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-2"),
                                        QStringLiteral("userb"), false).verdict,
                 DeviceBinding::AccessVerdict::Unbound);

        // 所有者带新实例名落库（模块重插后会话名变化）：登记作用域更新。
        QVERIFY2(manager.bindLocal(kUidA, 80, QStringLiteral("usera"), &error,
                                   QStringLiteral("inst-2")), qPrintable(error));
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-2"),
                                        QStringLiteral("usera"), false).verdict,
                 DeviceBinding::AccessVerdict::Allowed);
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"),
                                        QStringLiteral("usera"), false).verdict,
                 DeviceBinding::AccessVerdict::Unbound);
    }

    // 门控细态：无主/未审批/待审批/已撤销/所有者不可用/禁用管理员不算。
    void accessVerdictsCoverGateMatrix()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        UserService users(QDir(root.path()).filePath(QStringLiteral("users.json")));
        const QString adminId =
            users.createInitialAdmin(QStringLiteral("Admin"), QStringLiteral("111111"));
        const QString aliceId =
            users.createUser(adminId, QStringLiteral("Alice"), QStringLiteral("222222"));
        const QString bobId =
            users.createUser(adminId, QStringLiteral("Bob"), QStringLiteral("333333"));
        const QString admin2 =
            users.createUser(adminId, QStringLiteral("Admin2"), QStringLiteral("444444"), true);
        QVERIFY(!adminId.isEmpty() && !aliceId.isEmpty() && !bobId.isEmpty() && !admin2.isEmpty());

        UserDatabase aliceDb(root.path());
        QVERIFY(aliceDb.openForSession(aliceId, keyOf('a')));
        DeviceBindingManager manager(
            QDir(root.path()).filePath(QStringLiteral("device-registry.db")));
        manager.setUserService(&users);
        manager.setUserDatabase(&aliceDb);
        // 无主：未绑定设备。
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"), bobId, false).verdict,
                 DeviceBinding::AccessVerdict::Unbound);
        QVERIFY2(manager.bindFirst(kUidA, 80, aliceId, QStringLiteral("Alice"), false, nullptr,
                                   QStringLiteral("inst-1")), "bindFirst failed");
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"), aliceId, false).verdict,
                 DeviceBinding::AccessVerdict::Allowed);
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"), adminId, false).verdict,
                 DeviceBinding::AccessVerdict::Allowed);
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"), bobId, false).verdict,
                 DeviceBinding::AccessVerdict::NotApproved);
        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, bobId, QStringLiteral("Bob"), &error),
                 qPrintable(error));
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"), bobId, false).verdict,
                 DeviceBinding::AccessVerdict::Pending);
        auto pending = manager.pendingFor(admin2);
        QCOMPARE(pending.size(), 1);
        QVERIFY2(manager.approve(pending.first().id, admin2, &error), qPrintable(error));
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"), bobId, false).verdict,
                 DeviceBinding::AccessVerdict::Allowed);
        QVERIFY2(manager.revoke(pending.first().id, admin2, &error), qPrintable(error));
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"), bobId, false).verdict,
                 DeviceBinding::AccessVerdict::Revoked);

        // 所有者不可用：首个所有者账户被删除、且没有启用管理员时给出专用错误码，
        // 而不是误报“未审批”（没人可审批）。
        QVERIFY(users.removeRecord(aliceId));
        QVERIFY(users.removeRecord(adminId));
        QVERIFY(users.removeRecord(admin2));
        // 尚未走 releaseOwnedDevices（注册表残留首所有者行）：所有者不可用。
        // 用一个没有请求记录的用户判定，避免命中上面 bob 的已撤销状态。
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"),
                                        QStringLiteral("stranger"), false).verdict,
                 DeviceBinding::AccessVerdict::OwnerUnavailable);
    }

    // 给 HypervisorClient 的授权表：包含首个所有者、启用管理员与已批准申请者，
    // 不含待审批/被停用管理员；按 module_id + instance 粒度导出。
    void hypervisorGrantsIncludeOwnersAdminsAndApproved()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        UserService users(QDir(root.path()).filePath(QStringLiteral("users.json")));
        const QString adminId =
            users.createInitialAdmin(QStringLiteral("Admin"), QStringLiteral("111111"));
        const QString aliceId =
            users.createUser(adminId, QStringLiteral("Alice"), QStringLiteral("222222"));
        const QString bobId =
            users.createUser(adminId, QStringLiteral("Bob"), QStringLiteral("333333"));
        const QString daveId =
            users.createUser(adminId, QStringLiteral("Dave"), QStringLiteral("444444"));
        QVERIFY(!adminId.isEmpty() && !aliceId.isEmpty() && !bobId.isEmpty() && !daveId.isEmpty());
        UserDatabase aliceDb(root.path());
        QVERIFY(aliceDb.openForSession(aliceId, keyOf('a')));
        DeviceBindingManager manager(
            QDir(root.path()).filePath(QStringLiteral("device-registry.db")));
        manager.setUserService(&users);
        manager.setUserDatabase(&aliceDb);
        QVERIFY(manager.bindFirst(kUidA, 80, aliceId, QStringLiteral("Alice"), false, nullptr,
                                   QStringLiteral("inst-1")));
        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, bobId, QStringLiteral("Bob"), &error),
                 qPrintable(error));
        QVERIFY2(manager.requestAccess(kUidA, 80, daveId, QStringLiteral("Dave"), &error),
                 qPrintable(error));
        const auto pending = manager.pendingFor(aliceId);
        QCOMPARE(pending.size(), 2);
        for (const auto &request : pending) {
            if (request.requesterUserId != bobId) continue;
            QVERIFY2(manager.approve(request.id, aliceId, &error), qPrintable(error));
        }
        QSet<QString> keys;
        for (const QJsonValue &value : manager.hypervisorAccessGrants()) {
            const QJsonObject grant = value.toObject();
            keys.insert(grant.value(QStringLiteral("user_id")).toString() + QLatin1Char('|')
                        + QString::number(grant.value(QStringLiteral("module_id")).toInt())
                        + QLatin1Char('|')
                        + grant.value(QStringLiteral("instance")).toString());
        }
        QVERIFY(keys.contains(aliceId + QStringLiteral("|80|inst-1")));
        QVERIFY(keys.contains(adminId + QStringLiteral("|80|inst-1")));
        QVERIFY(keys.contains(bobId + QStringLiteral("|80|inst-1")));
        QVERIFY(!keys.contains(daveId + QStringLiteral("|80|inst-1")));
    }



    // 启用管理员既能批准也能拒绝；拒绝后申请者仍未被授权，但可以重新申请
    // （旧请求保留为 rejected，新请求进入 pending，由管理员再批）。
    void enabledAdminCanRejectAndRequesterCanRetry()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        UserService users(QDir(root.path()).filePath(QStringLiteral("users.json")));
        const QString adminId =
            users.createInitialAdmin(QStringLiteral("Admin"), QStringLiteral("111111"));
        const QString aliceId =
            users.createUser(adminId, QStringLiteral("Alice"), QStringLiteral("222222"));
        QVERIFY(!adminId.isEmpty() && !aliceId.isEmpty());

        UserDatabase aliceDb(root.path());
        QVERIFY(aliceDb.openForSession(aliceId, keyOf('a')));
        DeviceBindingManager manager(
            QDir(root.path()).filePath(QStringLiteral("device-registry.db")));
        manager.setUserService(&users);
        manager.setUserDatabase(&aliceDb);
        QVERIFY(manager.bindFirst(kUidA, 80, aliceId, QStringLiteral("Alice"), false, nullptr,
                                  QStringLiteral("inst-1")));
        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, QStringLiteral("bob"), QStringLiteral("Bob"),
                                       &error), qPrintable(error));
        const auto pending = manager.pendingFor(adminId);
        QCOMPARE(pending.size(), 1);
        QVERIFY2(manager.reject(pending.first().id, adminId, &error), qPrintable(error));
        QCOMPARE(manager.requestStatus(pending.first().id), QStringLiteral("rejected"));
        QVERIFY(manager.pendingFor(adminId).isEmpty());
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"),
                                        QStringLiteral("bob"), false).verdict,
                 DeviceBinding::AccessVerdict::NotApproved);

        QVERIFY2(manager.requestAccess(kUidA, 80, QStringLiteral("bob"), QStringLiteral("Bob"),
                                       &error), qPrintable(error));
        const auto retry = manager.pendingFor(adminId);
        QCOMPARE(retry.size(), 1);
        QVERIFY(retry.first().id != pending.first().id);
        QVERIFY2(manager.approve(retry.first().id, adminId, &error), qPrintable(error));
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"),
                                        QStringLiteral("bob"), false).verdict,
                 DeviceBinding::AccessVerdict::Allowed);
    }

    // 首绑与本机落库都会改变授权表与「我的设备」列表：绑定状态变化必须通过
    // pendingChanged 通知宿主刷新 UI 并重新下发 Hypervisor access.set。旧实现只在
    // 申请/审批/拒绝/撤销/解绑/删号时发，首绑成功后界面与 daemon 授权表都还是旧的。
    void bindingStateChangesNotifyHost()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.db"));
        UserDatabase ownerDb(root.path());
        QVERIFY(ownerDb.openForSession(QStringLiteral("usera"), keyOf('a')));
        DeviceBindingManager manager(path);
        manager.setUserDatabase(&ownerDb);
        QSignalSpy changes(&manager, &DeviceBindingManager::pendingChanged);

        QString error;
        QVERIFY2(manager.bindFirst(kUidA, 80, QStringLiteral("usera"), QStringLiteral("Alice"),
                                   false, &error, QStringLiteral("inst-1")),
                 qPrintable(error));
        QCOMPARE(changes.count(), 1);
        QVERIFY2(manager.requestAccess(kUidA, 80, QStringLiteral("userb"),
                                       QStringLiteral("Bob"), &error), qPrintable(error));
        QCOMPARE(changes.count(), 2);
        const QString requestId = manager.pendingFor(QStringLiteral("usera")).first().id;
        QVERIFY2(manager.approve(requestId, QStringLiteral("usera"), &error), qPrintable(error));
        QCOMPARE(changes.count(), 3);

        // 已批准用户在本机第一次落库：列表里第一次出现这台设备，必须通知。
        UserDatabase requesterDb(root.path());
        QVERIFY(requesterDb.openForSession(QStringLiteral("userb"), keyOf('b')));
        manager.setUserDatabase(&requesterDb);
        changes.clear();
        QVERIFY2(manager.bindLocal(kUidA, 80, QStringLiteral("userb"), &error,
                                   QStringLiteral("inst-1")), qPrintable(error));
        QCOMPARE(changes.count(), 1);
        // 重复 attach 的幂等落库不广播，避免持续触发 access.set。
        changes.clear();
        QVERIFY2(manager.bindLocal(kUidA, 80, QStringLiteral("userb"), &error,
                                   QStringLiteral("inst-1")), qPrintable(error));
        QCOMPARE(changes.count(), 0);
        // 会话重建带来新的 module_instance：登记作用域变化会影响授权表。
        changes.clear();
        QVERIFY2(manager.bindLocal(kUidA, 80, QStringLiteral("userb"), &error,
                                   QStringLiteral("inst-2")), qPrintable(error));
        QCOMPARE(changes.count(), 1);
    }

    // 首所有者主动解绑且没有启用管理员：设备与它的请求一起释放，别人可重新首绑。
    void firstOwnerUnbindWithoutAdminsReleasesDevice()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.db"));
        UserDatabase aliceDb(root.path());
        QVERIFY(aliceDb.openForSession(QStringLiteral("usera"), keyOf('a')));
        DeviceBindingManager manager(path);
        manager.setUserDatabase(&aliceDb);
        QVERIFY(manager.bindFirst(kUidA, 80, QStringLiteral("usera"),
                                  QStringLiteral("Alice"), false, nullptr,
                                  QStringLiteral("inst-1")));
        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, QStringLiteral("userb"),
                                       QStringLiteral("Bob"), &error), qPrintable(error));
        QVERIFY2(manager.requestAccess(kUidA, 80, QStringLiteral("userc"),
                                       QStringLiteral("Carol"), &error), qPrintable(error));
        const auto pending = manager.pendingFor(QStringLiteral("usera"));
        QCOMPARE(pending.size(), 2);
        QVERIFY2(manager.approve(pending.first().id, QStringLiteral("usera"), &error),
                 qPrintable(error));

        QVERIFY2(manager.unbind(kUidA, QStringLiteral("usera"), &error), qPrintable(error));
        QVERIFY(aliceDb.boundDevices().isEmpty());
        const QJsonObject registry = manager.registry();
        QVERIFY(registry.value(QStringLiteral("devices")).toObject().isEmpty());
        QVERIFY(registry.value(QStringLiteral("requests")).toArray().isEmpty());
        QCOMPARE(manager.evaluate(kUidA, 80, QStringLiteral("userb"), false).verdict,
                 DeviceBinding::Verdict::FirstBind);
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"),
                                        QStringLiteral("userc"), false).verdict,
                 DeviceBinding::AccessVerdict::Unbound);

        // 释放后下一位用户可正常首绑，不会被幽灵所有者卡死。
        UserDatabase bobDb(root.path());
        QVERIFY(bobDb.openForSession(QStringLiteral("userb"), keyOf('b')));
        manager.setUserDatabase(&bobDb);
        QVERIFY2(manager.bindFirst(kUidA, 80, QStringLiteral("userb"), QStringLiteral("Bob"),
                                   false, &error, QStringLiteral("inst-1")),
                 qPrintable(error));
        QCOMPARE(firstOwnerOf(manager, kUidA), QStringLiteral("userb"));
    }

    // 首所有者解绑但仍有启用管理员：设备保留，管理员仍是审批者，已批准用户继续有效，
    // 待审批请求继续留给管理员；解绑者自己（非管理员）失去归属。
    void firstOwnerUnbindKeepsDeviceForEnabledAdmin()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        UserService users(QDir(root.path()).filePath(QStringLiteral("users.json")));
        const QString adminId =
            users.createInitialAdmin(QStringLiteral("Admin"), QStringLiteral("111111"));
        const QString aliceId =
            users.createUser(adminId, QStringLiteral("Alice"), QStringLiteral("222222"));
        const QString bobId =
            users.createUser(adminId, QStringLiteral("Bob"), QStringLiteral("333333"));
        const QString carolId =
            users.createUser(adminId, QStringLiteral("Carol"), QStringLiteral("444444"));
        QVERIFY(!adminId.isEmpty() && !aliceId.isEmpty() && !bobId.isEmpty() && !carolId.isEmpty());

        UserDatabase aliceDb(root.path());
        QVERIFY(aliceDb.openForSession(aliceId, keyOf('a')));
        DeviceBindingManager manager(
            QDir(root.path()).filePath(QStringLiteral("device-registry.db")));
        manager.setUserService(&users);
        manager.setUserDatabase(&aliceDb);
        QVERIFY(manager.bindFirst(kUidA, 80, aliceId, QStringLiteral("Alice"), false, nullptr,
                                  QStringLiteral("inst-1")));
        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, bobId, QStringLiteral("Bob"), &error),
                 qPrintable(error));
        QVERIFY2(manager.requestAccess(kUidA, 80, carolId, QStringLiteral("Carol"), &error),
                 qPrintable(error));
        const auto pending = manager.pendingFor(aliceId);
        QCOMPARE(pending.size(), 2);
        for (const auto &request : pending) {
            if (request.requesterUserId == bobId)
                QVERIFY2(manager.approve(request.id, aliceId, &error), qPrintable(error));
        }

        QVERIFY2(manager.unbind(kUidA, aliceId, &error), qPrintable(error));
        QVERIFY(aliceDb.boundDevices().isEmpty());
        QVERIFY2(manager.registry().value(QStringLiteral("devices")).toObject().contains(kUidA),
                 "有启用管理员时设备不能随首所有者解绑消失");
        QVERIFY(!isOwnerEntry(manager, kUidA, aliceId));
        QVERIFY(manager.ownersOf(kUidA).contains(adminId));
        QVERIFY(!manager.ownersOf(kUidA).contains(aliceId));
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"), aliceId, false).verdict,
                 DeviceBinding::AccessVerdict::NotApproved);
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"), adminId, false).verdict,
                 DeviceBinding::AccessVerdict::Allowed);
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"), bobId, false).verdict,
                 DeviceBinding::AccessVerdict::Allowed);
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"), carolId, false).verdict,
                 DeviceBinding::AccessVerdict::Pending);

        // 待审批请求留给管理员审批。
        const auto carolPending = manager.pendingFor(adminId);
        QCOMPARE(carolPending.size(), 1);
        QVERIFY2(manager.approve(carolPending.first().id, adminId, &error), qPrintable(error));
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"), carolId, false).verdict,
                 DeviceBinding::AccessVerdict::Allowed);
        const QJsonArray grants = manager.hypervisorAccessGrants();
        QVERIFY(grantsContain(grants, adminId, 80, QStringLiteral("inst-1")));
        QVERIFY(grantsContain(grants, bobId, 80, QStringLiteral("inst-1")));
        QVERIFY(grantsContain(grants, carolId, 80, QStringLiteral("inst-1")));
        QVERIFY(!grantsContain(grants, aliceId, 80, QStringLiteral("inst-1")));

        // 启用管理员解绑不会失去管理员身份（设计上就是动态有效所有者），设备仍在。
        UserDatabase adminDb(root.path());
        QVERIFY(adminDb.openForSession(adminId, keyOf('m')));
        manager.setUserDatabase(&adminDb);
        QVERIFY2(manager.unbind(kUidA, adminId, &error), qPrintable(error));
        QVERIFY(manager.registry().value(QStringLiteral("devices")).toObject().contains(kUidA));
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"), adminId, false).verdict,
                 DeviceBinding::AccessVerdict::Allowed);
        QVERIFY(manager.ownersOf(kUidA).contains(adminId));
    }

    // 历史版本的 kind=admin 行不再作权限依据：既不能审批、也不能通过门控、也不进
    // Hypervisor 授权表；下一次写路径会把它清掉（新管理员无需回写注册表）。
    void legacyAdminRowsAreNotAuthoritative()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        UserService users(QDir(root.path()).filePath(QStringLiteral("users.json")));
        const QString adminId =
            users.createInitialAdmin(QStringLiteral("Admin"), QStringLiteral("111111"));
        const QString aliceId =
            users.createUser(adminId, QStringLiteral("Alice"), QStringLiteral("222222"));
        const QString legacyId =
            users.createUser(adminId, QStringLiteral("Legacy"), QStringLiteral("333333"));
        QVERIFY(!adminId.isEmpty() && !aliceId.isEmpty() && !legacyId.isEmpty());

        UserDatabase aliceDb(root.path());
        QVERIFY(aliceDb.openForSession(aliceId, keyOf('a')));
        const QString path = QDir(root.path()).filePath(QStringLiteral("device-registry.db"));
        DeviceBindingManager manager(path);
        manager.setUserService(&users);
        manager.setUserDatabase(&aliceDb);
        QVERIFY(manager.bindFirst(kUidA, 80, aliceId, QStringLiteral("Alice"), false, nullptr,
                                  QStringLiteral("inst-1")));
        QVERIFY(insertOwnerRow(path, kUidA, legacyId, QStringLiteral("admin")));

        QVERIFY(!manager.ownersOf(kUidA).contains(legacyId));
        QVERIFY2(!manager.pendingFor(legacyId).size(), "历史 admin 行不能看到待审批请求");
        QVERIFY2(!manager.requestsFor(legacyId).size(), "历史 admin 行不能看到已批准请求");
        QCOMPARE(manager.evaluate(kUidA, 80, legacyId, false).verdict,
                 DeviceBinding::Verdict::BoundByOther);
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"), legacyId, false).verdict,
                 DeviceBinding::AccessVerdict::NotApproved);
        QVERIFY2(!grantsContain(manager.hypervisorAccessGrants(), legacyId, 80,
                                QStringLiteral("inst-1")),
                 "历史 admin 行不能进入 Hypervisor 授权表");

        // 写路径（首绑重入）顺手清掉历史行。
        QVERIFY2(manager.bindFirst(kUidA, 80, aliceId, QStringLiteral("Alice"), false, nullptr,
                                   QStringLiteral("inst-1")), "重新首绑失败");
        QVERIFY2(!isOwnerEntry(manager, kUidA, legacyId), "历史 kind=admin 行应被写路径清掉");
        QVERIFY(isOwnerEntry(manager, kUidA, aliceId));
    }

    // 启用/禁用管理员即时生效：禁用后不再收到待审批请求、审批被拒、也不进授权表；
    // 重新启用后立即恢复审批权。全程不写回 device registry。
    void disabledAdminLosesAndReenabledAdminRegainsApproval()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        UserService users(QDir(root.path()).filePath(QStringLiteral("users.json")));
        const QString adminId =
            users.createInitialAdmin(QStringLiteral("Admin"), QStringLiteral("111111"));
        const QString aliceId =
            users.createUser(adminId, QStringLiteral("Alice"), QStringLiteral("222222"));
        const QString admin2 =
            users.createUser(adminId, QStringLiteral("Admin2"), QStringLiteral("333333"), true);
        const QString bobId =
            users.createUser(adminId, QStringLiteral("Bob"), QStringLiteral("444444"));
        QVERIFY(!adminId.isEmpty() && !aliceId.isEmpty() && !admin2.isEmpty() && !bobId.isEmpty());

        UserDatabase aliceDb(root.path());
        QVERIFY(aliceDb.openForSession(aliceId, keyOf('a')));
        DeviceBindingManager manager(
            QDir(root.path()).filePath(QStringLiteral("device-registry.db")));
        manager.setUserService(&users);
        manager.setUserDatabase(&aliceDb);
        QVERIFY(manager.bindFirst(kUidA, 80, aliceId, QStringLiteral("Alice"), false, nullptr,
                                  QStringLiteral("inst-1")));
        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, bobId, QStringLiteral("Bob"), &error),
                 qPrintable(error));

        // 禁用 admin2：立即失去审批权、gate 判定与授权表资格。
        QVERIFY(users.disableUser(adminId, admin2));
        QVERIFY(manager.pendingFor(admin2).isEmpty());
        QVERIFY(manager.pendingFor(adminId).size() == 1);
        const QString requestId = manager.pendingFor(adminId).first().id;
        QVERIFY(!manager.approve(requestId, admin2, &error));
        QCOMPARE(error, QStringLiteral("NOT_AUTHORIZED"));
        QVERIFY(!manager.reject(requestId, admin2, &error));
        QCOMPARE(error, QStringLiteral("NOT_AUTHORIZED"));
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"), admin2, false).verdict,
                 DeviceBinding::AccessVerdict::NotApproved);
        QVERIFY(!grantsContain(manager.hypervisorAccessGrants(), admin2, 80,
                               QStringLiteral("inst-1")));
        QVERIFY(!isOwnerEntry(manager, kUidA, admin2));

        // 重新启用（等价于管理员账户恢复）：无需回写注册表，审批权立刻回来。
        UserRecord record;
        QVERIFY(users.lookup(admin2, &record));
        record.disabled = false;
        QVERIFY(users.replaceRecord(record));
        QCOMPARE(manager.pendingFor(admin2).size(), 1);
        QVERIFY2(manager.approve(requestId, admin2, &error), qPrintable(error));
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"), admin2, false).verdict,
                 DeviceBinding::AccessVerdict::Allowed);
        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"), bobId, false).verdict,
                 DeviceBinding::AccessVerdict::Allowed);
        QVERIFY(manager.ownersOf(kUidA).contains(admin2));
        QVERIFY(!isOwnerEntry(manager, kUidA, admin2));
        QVERIFY(grantsContain(manager.hypervisorAccessGrants(), admin2, 80,
                              QStringLiteral("inst-1")));
    }

    // 删除一位没有写回 device_owners 的启用管理员，同样会改变有效所有者/授权表：
    // 宿主必须收到通知去刷新 Hypervisor 授权表，即便 device_owners/requests 行没变。
    void deletingAdminWithoutOwnerRowNotifiesHost()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        UserService users(QDir(root.path()).filePath(QStringLiteral("users.json")));
        const QString adminId =
            users.createInitialAdmin(QStringLiteral("Admin"), QStringLiteral("111111"));
        const QString aliceId =
            users.createUser(adminId, QStringLiteral("Alice"), QStringLiteral("222222"));
        const QString bobId =
            users.createUser(adminId, QStringLiteral("Bob"), QStringLiteral("333333"));
        QVERIFY(!adminId.isEmpty() && !aliceId.isEmpty() && !bobId.isEmpty());

        UserDatabase aliceDb(root.path());
        QVERIFY(aliceDb.openForSession(aliceId, keyOf('a')));
        DeviceBindingManager manager(
            QDir(root.path()).filePath(QStringLiteral("device-registry.db")));
        manager.setUserService(&users);
        manager.setUserDatabase(&aliceDb);
        QVERIFY(manager.bindFirst(kUidA, 80, aliceId, QStringLiteral("Alice"), false, nullptr,
                                  QStringLiteral("inst-1")));
        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, bobId, QStringLiteral("Bob"), &error),
                 qPrintable(error));
        const QString requestId = manager.pendingFor(aliceId).first().id;
        QVERIFY2(manager.approve(requestId, aliceId, &error), qPrintable(error));
        QVERIFY(grantsContain(manager.hypervisorAccessGrants(), adminId, 80,
                              QStringLiteral("inst-1")));

        QVERIFY(users.removeRecord(adminId));
        QSignalSpy changes(&manager, &DeviceBindingManager::pendingChanged);
        QCOMPARE(manager.releaseOwnedDevices(adminId), 0);
        QVERIFY2(changes.count() >= 1,
                 "删除启用管理员必须通知宿主刷新授权表（即使没有 owner 行可删）");
        QVERIFY2(manager.registry().value(QStringLiteral("devices")).toObject().contains(kUidA),
                 "首个所有者仍在，设备不消失");
        QVERIFY(!grantsContain(manager.hypervisorAccessGrants(), adminId, 80,
                               QStringLiteral("inst-1")));
        QVERIFY(grantsContain(manager.hypervisorAccessGrants(), aliceId, 80,
                              QStringLiteral("inst-1")));
        QVERIFY(grantsContain(manager.hypervisorAccessGrants(), bobId, 80,
                              QStringLiteral("inst-1")));
    }

    // 同一 module_id 的两台不同实例设备：授权/请求/授权表互相隔离，不能按
    // module_id 或另一台实例的批准跨用。
    void sameModuleDifferentInstancesAreIndependent()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        UserDatabase aliceDb(root.path());
        QVERIFY(aliceDb.openForSession(QStringLiteral("usera"), keyOf('a')));
        DeviceBindingManager manager(
            QDir(root.path()).filePath(QStringLiteral("device-registry.db")));
        manager.setUserDatabase(&aliceDb);
        QVERIFY(manager.bindFirst(kUidA, 80, QStringLiteral("usera"), QStringLiteral("Alice"),
                                  false, nullptr, QStringLiteral("inst-1")));
        QVERIFY(manager.bindFirst(kUidB, 80, QStringLiteral("usera"), QStringLiteral("Alice"),
                                  false, nullptr, QStringLiteral("inst-2")));
        QString error;
        QVERIFY2(manager.requestAccess(kUidA, 80, QStringLiteral("userb"),
                                       QStringLiteral("Bob"), &error), qPrintable(error));
        const QString requestId = manager.pendingFor(QStringLiteral("usera")).first().id;
        QVERIFY2(manager.approve(requestId, QStringLiteral("usera"), &error), qPrintable(error));

        QCOMPARE(manager.evaluateAccess(kUidA, 80, QStringLiteral("inst-1"),
                                        QStringLiteral("userb"), false).verdict,
                 DeviceBinding::AccessVerdict::Allowed);
        QCOMPARE(manager.evaluateAccess(kUidB, 80, QStringLiteral("inst-2"),
                                        QStringLiteral("userb"), false).verdict,
                 DeviceBinding::AccessVerdict::NotApproved);
        QCOMPARE(manager.evaluateAccess(kUidB, 80, QStringLiteral("inst-1"),
                                        QStringLiteral("userb"), false).verdict,
                 DeviceBinding::AccessVerdict::Unbound);
        const QJsonArray grants = manager.hypervisorAccessGrants();
        QVERIFY(grantsContain(grants, QStringLiteral("userb"), 80, QStringLiteral("inst-1")));
        QVERIFY(!grantsContain(grants, QStringLiteral("userb"), 80,
                               QStringLiteral("inst-2")));
        QVERIFY(grantsContain(grants, QStringLiteral("usera"), 80, QStringLiteral("inst-1")));
        QVERIFY(grantsContain(grants, QStringLiteral("usera"), 80, QStringLiteral("inst-2")));
    }

};

QTEST_GUILESS_MAIN(DeviceBindingTest)
#include "device_binding_test.moc"
