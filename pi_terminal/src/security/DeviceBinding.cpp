#include "security/DeviceBinding.h"

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUuid>

#include <sqlite3.h>

#include <algorithm>
#include <functional>

#include "security/UserDatabase.h"
#include "security/UserService.h"

namespace security {

namespace DeviceBinding {

QString verdictName(Verdict verdict)
{
    switch (verdict) {
    case Verdict::NoUid: return QStringLiteral("NoUid");
    case Verdict::GuestBlocked: return QStringLiteral("GuestBlocked");
    case Verdict::SessionRequired: return QStringLiteral("SessionRequired");
    case Verdict::FirstBind: return QStringLiteral("FirstBind");
    case Verdict::AlreadyBoundBySelf: return QStringLiteral("AlreadyBoundBySelf");
    case Verdict::BoundByOther: return QStringLiteral("BoundByOther");
    }
    return QStringLiteral("Unknown");
}

bool validDeviceUid(const QString &deviceUid)
{
    static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{32}$"));
    return pattern.match(deviceUid).hasMatch();
}

}  // namespace DeviceBinding

namespace {

constexpr int kBusyTimeoutMs = 5000;
constexpr auto kKindFirst = "first";
constexpr auto kKindAdmin = "admin";

// 全局设备注册表用的最小 SQLite 封装。
//
// 为什么不再用 JSON 文件：绑定判定要跨用户、跨进程读改写，JSON 只能靠
// QSaveFile 做「原子替换」，读和写之间的窗口会让两台设备同时首绑时互相覆盖；
// 而注册表一旦损坏，旧实现把它改名 .bak 后按空表对外，等于把所有归属清空、
// 让任何人下次插上就能抢绑。这两类问题在 JSON 上无解，在 SQLite 上分别由
// 事务和主键约束直接消掉。
//
// 它刻意不是加密库：注册表要跨用户共享，没有任何一个用户的 dbKey 能解开它
// （每个用户的库 key 都不同）。所以这里只放 uid / 用户 id / 显示名 / 型号 /
// 时间戳，绝不放业务数据，文件权限钉死 0600。
class Db {
public:
    Db() = default;
    ~Db() { close(); }
    Db(const Db &) = delete;
    Db &operator=(const Db &) = delete;

    bool open(const QString &path, QString *error);
    void close();
    bool isOpen() const { return handle_ != nullptr; }
    sqlite3 *handle() const { return handle_; }
    QString lastError() const { return lastError_; }
    bool exec(const char *sql);
    bool beginImmediate();
    bool commit();
    void rollback();

private:
    sqlite3 *handle_ = nullptr;
    QString lastError_;
};

bool Db::open(const QString &path, QString *error)
{
    close();
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        lastError_ = QStringLiteral("STORAGE_UNAVAILABLE");
        if (error) *error = lastError_;
        return false;
    }
    const int rc = sqlite3_open_v2(path.toUtf8().constData(), &handle_,
                                   SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    if (rc != SQLITE_OK) {
        lastError_ = handle_ ? QString::fromUtf8(sqlite3_errmsg(handle_))
                             : QStringLiteral("STORAGE_UNAVAILABLE");
        if (handle_) {
            sqlite3_close(handle_);
            handle_ = nullptr;
        }
        if (error) *error = lastError_;
        return false;
    }
    sqlite3_busy_timeout(handle_, kBusyTimeoutMs);
    // 首次创建后立即收紧权限：文件里有用户显示名。
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    return true;
}

void Db::close()
{
    if (handle_) {
        sqlite3_close(handle_);
        handle_ = nullptr;
    }
}

bool Db::exec(const char *sql)
{
    if (!handle_) {
        lastError_ = QStringLiteral("STORAGE_UNAVAILABLE");
        return false;
    }
    char *message = nullptr;
    if (sqlite3_exec(handle_, sql, nullptr, nullptr, &message) != SQLITE_OK) {
        lastError_ = message ? QString::fromUtf8(message) : QStringLiteral("SQL_FAILED");
        if (message) sqlite3_free(message);
        return false;
    }
    return true;
}

bool Db::beginImmediate() { return exec("BEGIN IMMEDIATE"); }
bool Db::commit() { return exec("COMMIT"); }
void Db::rollback() { exec("ROLLBACK"); }

const char *kRegistrySchema = R"SQL(
CREATE TABLE IF NOT EXISTS devices(
    device_uid      TEXT PRIMARY KEY,
    module_id       INTEGER NOT NULL DEFAULT 0,
    module_instance TEXT NOT NULL DEFAULT '',
    display_name    TEXT NOT NULL DEFAULT '',
    is_admin        INTEGER NOT NULL DEFAULT 0,
    first_bound_ms  INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS device_owners(
    device_uid TEXT NOT NULL,
    user_id    TEXT NOT NULL,
    kind       TEXT NOT NULL,
    at_ms      INTEGER NOT NULL DEFAULT 0,
    PRIMARY KEY(device_uid, user_id)
);
CREATE INDEX IF NOT EXISTS device_owners_user ON device_owners(user_id);
CREATE TABLE IF NOT EXISTS requests(
    id                     TEXT PRIMARY KEY,
    device_uid             TEXT NOT NULL,
    requester_user_id      TEXT NOT NULL,
    requester_display_name TEXT NOT NULL DEFAULT '',
    owner_user_id          TEXT NOT NULL,
    module_id              INTEGER NOT NULL DEFAULT 0,
    created_ms             INTEGER NOT NULL DEFAULT 0,
    status                 TEXT NOT NULL,
    decided_ms             INTEGER NOT NULL DEFAULT 0
);
CREATE INDEX IF NOT EXISTS requests_device ON requests(device_uid, status);
)SQL";

// 建表。打不开/写不进 schema 视为损坏：改名 .bak 后重建，绝不带着半个结构跑。
bool ensureSchema(Db &db, const QString &path, bool *recovered)
{
    if (db.exec(kRegistrySchema)) {
        if (recovered) *recovered = false;
        return true;
    }
    if (recovered) *recovered = true;
    const QString backup = path + QStringLiteral(".bak");
    QFile::remove(backup);
    db.close();
    if (!QFile::rename(path, backup)) {
        qWarning("device registry: corrupted file could not be backed up: %s",
                 qPrintable(path));
    } else {
        qWarning("device registry: corrupted database backed up to %s", qPrintable(backup));
    }
    QString error;
    if (!db.open(path, &error)) return false;
    return db.exec(kRegistrySchema);
}

// 读全表。所有写路径都在 BEGIN IMMEDIATE 之后调用它，所以拿到的快照与
// 后续写回之间没有第三方插入。
bool readRegistry(Db &db, QJsonObject *devices, QJsonArray *requests, QJsonObject *owners)
{
    if (!devices || !requests || !owners) return false;
    *devices = QJsonObject();
    *requests = QJsonArray();
    *owners = QJsonObject();

    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(db.handle(),
                           "SELECT device_uid, module_id, module_instance, display_name,"
                           " is_admin, first_bound_ms FROM devices", -1, &stmt, nullptr)
        != SQLITE_OK) {
        return false;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const QString uid = QString::fromUtf8(
            reinterpret_cast<const char *>(sqlite3_column_text(stmt, 0)));
        QJsonObject entry{
            {QStringLiteral("module_id"), sqlite3_column_int(stmt, 1)},
            {QStringLiteral("module_instance"),
             QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(stmt, 2)))},
            {QStringLiteral("display_name"),
             QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(stmt, 3)))},
            {QStringLiteral("is_admin"), sqlite3_column_int(stmt, 4) != 0},
            {QStringLiteral("first_bound_ms"),
             static_cast<double>(sqlite3_column_int64(stmt, 5))},
        };
        devices->insert(uid, entry);
    }
    sqlite3_finalize(stmt);

    // owners：uid -> { userId: kind }
    if (sqlite3_prepare_v2(db.handle(),
                           "SELECT device_uid, user_id, kind FROM device_owners", -1, &stmt,
                           nullptr)
        != SQLITE_OK) {
        return false;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const QString uid = QString::fromUtf8(
            reinterpret_cast<const char *>(sqlite3_column_text(stmt, 0)));
        const QString userId = QString::fromUtf8(
            reinterpret_cast<const char *>(sqlite3_column_text(stmt, 1)));
        const QString kind = QString::fromUtf8(
            reinterpret_cast<const char *>(sqlite3_column_text(stmt, 2)));
        QJsonObject list = owners->value(uid).toObject();
        list.insert(userId, kind);
        owners->insert(uid, list);
    }
    sqlite3_finalize(stmt);

    if (sqlite3_prepare_v2(db.handle(),
                           "SELECT id, device_uid, requester_user_id, requester_display_name,"
                           " owner_user_id, module_id, created_ms, status FROM requests", -1,
                           &stmt, nullptr)
        != SQLITE_OK) {
        return false;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        requests->append(QJsonObject{
            {QStringLiteral("id"),
             QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(stmt, 0)))},
            {QStringLiteral("device_uid"),
             QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(stmt, 1)))},
            {QStringLiteral("requester_user_id"),
             QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(stmt, 2)))},
            {QStringLiteral("requester_display_name"),
             QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(stmt, 3)))},
            {QStringLiteral("owner_user_id"),
             QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(stmt, 4)))},
            {QStringLiteral("module_id"), sqlite3_column_int(stmt, 5)},
            {QStringLiteral("created_ms"), static_cast<double>(sqlite3_column_int64(stmt, 6))},
            {QStringLiteral("status"),
             QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(stmt, 7)))},
        });
    }
    sqlite3_finalize(stmt);
    return true;
}

// 全量写回。只在事务内调用：调用方已经持有写锁，写的是自己刚读到的快照，
// 所以不会覆盖别人的更新。
bool writeRegistry(Db &db, const QJsonObject &devices, const QJsonArray &requests,
                   const QJsonObject &owners)
{
    if (!db.exec("DELETE FROM devices") || !db.exec("DELETE FROM device_owners")
        || !db.exec("DELETE FROM requests"))
        return false;

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(db.handle(),
                           "INSERT INTO devices(device_uid, module_id, module_instance,"
                           " display_name, is_admin, first_bound_ms) VALUES(?,?,?,?,?,?)",
                           -1, &stmt, nullptr)
        != SQLITE_OK)
        return false;
    for (auto it = devices.begin(); it != devices.end(); ++it) {
        const QJsonObject entry = it.value().toObject();
        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
        sqlite3_bind_text(stmt, 1, it.key().toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 2, entry.value(QStringLiteral("module_id")).toInt());
        sqlite3_bind_text(stmt, 3,
                          entry.value(QStringLiteral("module_instance")).toString().toUtf8()
                              .constData(),
                          -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4,
                          entry.value(QStringLiteral("display_name")).toString().toUtf8()
                              .constData(),
                          -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 5, entry.value(QStringLiteral("is_admin")).toBool() ? 1 : 0);
        sqlite3_bind_int64(
            stmt, 6,
            static_cast<sqlite3_int64>(entry.value(QStringLiteral("first_bound_ms")).toDouble()));
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            sqlite3_finalize(stmt);
            return false;
        }
    }
    sqlite3_finalize(stmt);

    if (sqlite3_prepare_v2(db.handle(),
                           "INSERT INTO device_owners(device_uid, user_id, kind, at_ms)"
                           " VALUES(?,?,?,?)",
                           -1, &stmt, nullptr)
        != SQLITE_OK)
        return false;
    for (auto it = owners.begin(); it != owners.end(); ++it) {
        const QJsonObject list = it.value().toObject();
        for (auto owner = list.begin(); owner != list.end(); ++owner) {
            sqlite3_reset(stmt);
            sqlite3_clear_bindings(stmt);
            sqlite3_bind_text(stmt, 1, it.key().toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, owner.key().toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, owner.value().toString().toUtf8().constData(), -1,
                              SQLITE_TRANSIENT);
            sqlite3_bind_int64(stmt, 4, static_cast<sqlite3_int64>(now));
            if (sqlite3_step(stmt) != SQLITE_DONE) {
                sqlite3_finalize(stmt);
                return false;
            }
        }
    }
    sqlite3_finalize(stmt);

    if (sqlite3_prepare_v2(db.handle(),
                           "INSERT INTO requests(id, device_uid, requester_user_id,"
                           " requester_display_name, owner_user_id, module_id, created_ms,"
                           " status, decided_ms) VALUES(?,?,?,?,?,?,?,?,?)",
                           -1, &stmt, nullptr)
        != SQLITE_OK)
        return false;
    for (const QJsonValue &value : requests) {
        const QJsonObject request = value.toObject();
        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
        sqlite3_bind_text(stmt, 1, request.value(QStringLiteral("id")).toString().toUtf8().constData(),
                          -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2,
                          request.value(QStringLiteral("device_uid")).toString().toUtf8().constData(),
                          -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(
            stmt, 3, request.value(QStringLiteral("requester_user_id")).toString().toUtf8().constData(),
            -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4,
                          request.value(QStringLiteral("requester_display_name")).toString().toUtf8()
                              .constData(),
                          -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(
            stmt, 5, request.value(QStringLiteral("owner_user_id")).toString().toUtf8().constData(),
            -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 6, request.value(QStringLiteral("module_id")).toInt());
        sqlite3_bind_int64(
            stmt, 7,
            static_cast<sqlite3_int64>(request.value(QStringLiteral("created_ms")).toDouble()));
        sqlite3_bind_text(stmt, 8, request.value(QStringLiteral("status")).toString().toUtf8().constData(),
                          -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(
            stmt, 9,
            static_cast<sqlite3_int64>(request.value(QStringLiteral("decided_ms")).toDouble()));
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            sqlite3_finalize(stmt);
            return false;
        }
    }
    sqlite3_finalize(stmt);
    return true;
}

// 读-改-写要在一个写事务里完成，否则并发首绑会互相覆盖。
bool mutateRegistry(const QString &path,
                    const std::function<bool(QJsonObject &devices, QJsonArray &requests,
                                             QJsonObject &owners, QString *error)> &mutation,
                    QString *error, bool *recovered = nullptr)
{
    Db db;
    QString openError;
    if (!db.open(path, &openError)) {
        if (error) *error = openError.isEmpty() ? QStringLiteral("STORAGE_UNAVAILABLE") : openError;
        return false;
    }
    bool wasRecovered = false;
    if (!ensureSchema(db, path, &wasRecovered)) {
        if (error) *error = QStringLiteral("STORAGE_UNAVAILABLE");
        return false;
    }
    if (recovered) *recovered = wasRecovered;
    if (!db.beginImmediate()) {
        if (error) *error = QStringLiteral("STORAGE_BUSY");
        return false;
    }
    QJsonObject devices;
    QJsonArray requests;
    QJsonObject owners;
    if (!readRegistry(db, &devices, &requests, &owners)) {
        db.rollback();
        if (error) *error = QStringLiteral("STORAGE_UNAVAILABLE");
        return false;
    }
    QString mutationError;
    if (!mutation(devices, requests, owners, &mutationError)) {
        db.rollback();
        if (error) *error = mutationError.isEmpty() ? QStringLiteral("REJECTED") : mutationError;
        return false;
    }
    if (!writeRegistry(db, devices, requests, owners)) {
        db.rollback();
        if (error) *error = QStringLiteral("STORAGE_UNAVAILABLE");
        return false;
    }
    if (!db.commit()) {
        db.rollback();
        if (error) *error = QStringLiteral("STORAGE_UNAVAILABLE");
        return false;
    }
    return true;
}

QString firstOwnerOf(const QJsonObject &owners, const QString &deviceUid)
{
    const QJsonObject list = owners.value(deviceUid).toObject();
    for (auto it = list.begin(); it != list.end(); ++it) {
        if (it.value().toString() == QLatin1String(kKindFirst)) return it.key();
    }
    return {};
}

QStringList ownerIdsOf(const QJsonObject &owners, const QString &deviceUid)
{
    return owners.value(deviceUid).toObject().keys();
}

QJsonObject requestFromJson(const QJsonValue &value, bool *ok)
{
    if (ok) *ok = false;
    if (!value.isObject()) return {};
    const QJsonObject object = value.toObject();
    const QString id = object.value(QStringLiteral("id")).toString();
    const QString uid = object.value(QStringLiteral("device_uid")).toString();
    if (id.isEmpty() || !DeviceBinding::validDeviceUid(uid)) return {};
    if (ok) *ok = true;
    return object;
}

DeviceBinding::PendingRequest toPendingRequest(const QJsonObject &object)
{
    DeviceBinding::PendingRequest request;
    request.id = object.value(QStringLiteral("id")).toString();
    request.deviceUid = object.value(QStringLiteral("device_uid")).toString();
    request.requesterUserId = object.value(QStringLiteral("requester_user_id")).toString();
    request.requesterDisplayName =
        object.value(QStringLiteral("requester_display_name")).toString();
    request.ownerUserId = object.value(QStringLiteral("owner_user_id")).toString();
    request.moduleId = object.value(QStringLiteral("module_id")).toInt();
    request.createdMs =
        static_cast<qint64>(object.value(QStringLiteral("created_ms")).toDouble());
    request.status = object.value(QStringLiteral("status")).toString();
    return request;
}

}  // namespace

DeviceBindingManager::DeviceBindingManager(QString registryPath, QObject *parent)
    : QObject(parent),
      registryPath_(registryPath.isEmpty() ? defaultRegistryPath() : std::move(registryPath))
{
}

DeviceBindingManager::~DeviceBindingManager() = default;

QString DeviceBindingManager::defaultRegistryPath()
{
    // 与 UserDatabase 的 users/ 同一父目录：AppConfigLocation。
    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
        + QStringLiteral("/device-registry.db");
}

QString DeviceBindingManager::registryPath() const { return registryPath_; }

void DeviceBindingManager::setUserDatabase(security::UserDatabase *database)
{
    database_ = database;
}

void DeviceBindingManager::setUserService(security::UserService *service)
{
    userService_ = service;
}

DeviceBindingManager::Registry DeviceBindingManager::loadRegistry() const
{
    Registry registry;
    if (!QFileInfo::exists(registryPath_)) return registry;  // 懒创建：首次写操作时落盘
    Db db;
    QString error;
    if (!db.open(registryPath_, &error)) {
        // 读不到（权限/IO）不能当损坏处理：不备份、不覆盖，按空表对外。
        return registry;
    }
    bool recovered = false;
    if (!ensureSchema(db, registryPath_, &recovered)) return registry;
    registry.existed = true;
    registry.recovered = recovered;
    if (!readRegistry(db, &registry.devices, &registry.requests, &registry.owners))
        return registry;
    return registry;
}

bool DeviceBindingManager::saveRegistry(const Registry &registry, QString *error) const
{
    return mutateRegistry(
        registryPath_,
        [&registry](QJsonObject &devices, QJsonArray &requests, QJsonObject &owners,
                    QString *) {
            devices = registry.devices;
            requests = registry.requests;
            owners = registry.owners;
            return true;
        },
        error);
}

QJsonObject DeviceBindingManager::findDevice(const Registry &registry,
                                             const QString &deviceUid) const
{
    return registry.devices.value(deviceUid).toObject();
}

bool DeviceBindingManager::isOwnerOf(const Registry &registry, const QString &deviceUid,
                                     const QString &userId)
{
    if (userId.isEmpty()) return false;
    return registry.owners.value(deviceUid).toObject().contains(userId);
}

bool DeviceBindingManager::hasApprovedRequest(const Registry &registry,
                                              const QString &deviceUid,
                                              const QString &userId) const
{
    if (userId.isEmpty()) return false;
    for (const QJsonValue &value : registry.requests) {
        bool ok = false;
        const QJsonObject object = requestFromJson(value, &ok);
        if (!ok) continue;
        const DeviceBinding::PendingRequest request = toPendingRequest(object);
        if (request.deviceUid == deviceUid && request.requesterUserId == userId
            && request.status == QLatin1String("approved"))
            return true;
    }
    return false;
}

DeviceBinding::Evaluation DeviceBindingManager::ownerEvaluation(const QJsonObject &entry,
                                                                const QString &ownerUserId)
{
    DeviceBinding::Evaluation result;
    result.verdict = DeviceBinding::Verdict::BoundByOther;
    result.ownerUserId = ownerUserId;
    result.ownerIsAdmin = entry.value(QStringLiteral("is_admin")).toBool();
    // §6：管理员名不显示，UI 走「已被管理员绑定」。
    if (!result.ownerIsAdmin) {
        result.ownerDisplayName = entry.value(QStringLiteral("display_name")).toString();
        // 显示名缓存可能为空（旧注册表/查不到用户）：用不透明 userId 前 8 位
        // 兜底，避免 UI 显示空名，也仍然不暴露用户名以外的信息。
        if (result.ownerDisplayName.isEmpty())
            result.ownerDisplayName = ownerUserId.left(8);
    }
    return result;
}

DeviceBinding::Evaluation DeviceBindingManager::evaluate(const QString &deviceUid, int moduleId,
                                                         const QString &currentUserId,
                                                         bool guest) const
{
    Q_UNUSED(moduleId)
    DeviceBinding::Evaluation result;
    if (!DeviceBinding::validDeviceUid(deviceUid)) {
        result.verdict = DeviceBinding::Verdict::NoUid;
        return result;
    }
    if (guest) {
        // §6：访客不读不写任何绑定数据。
        result.verdict = DeviceBinding::Verdict::GuestBlocked;
        return result;
    }
    const Registry registry = loadRegistry();
    const QJsonObject entry = findDevice(registry, deviceUid);
    if (entry.isEmpty()) {
        result.verdict = DeviceBinding::Verdict::FirstBind;
        return result;
    }
    const QString first = firstOwnerOf(registry.owners, deviceUid);
    const QStringList owners = ownerIdsOf(registry.owners, deviceUid);
    // 未登录：设备有归属，但此刻没有身份可判。绝不能当成「他人已绑」——
    // 否则登录前就插着的设备会弹一个「发送绑定请求」的框，而那时既不能发
    // 也没人审批，用户点完就静默失败。等登录后由宿主重判。
    if (currentUserId.isEmpty()) {
        result.verdict = DeviceBinding::Verdict::SessionRequired;
        result.ownerUserId = first;
        return result;
    }
    if (owners.contains(currentUserId)) {
        // 首位绑定者本人，或首绑当时在册的管理员（共同首位用户）。
        result.verdict = DeviceBinding::Verdict::AlreadyBoundBySelf;
        result.ownerUserId = first;
        return result;
    }
    // 首位用户批准过、但申请者还没落库（审批时申请者不在登录态）。
    if (hasApprovedRequest(registry, deviceUid, currentUserId)) {
        result.verdict = DeviceBinding::Verdict::AlreadyBoundBySelf;
        result.ownerUserId = first;
        return result;
    }
    // 首位绑定者已被删除（注册表残留）：设备不能永久归一个幽灵用户，
    // 否则请求永远无人审批。允许重新首绑。
    if (!first.isEmpty() && userService_) {
        UserRecord record;
        if (!userService_->lookup(first, &record)) {
            result.verdict = DeviceBinding::Verdict::FirstBind;
            return result;
        }
    }
    return ownerEvaluation(entry, first);
}

bool DeviceBindingManager::bindFirst(const QString &deviceUid, int moduleId, const QString &userId,
                                     const QString &displayName, bool admin, QString *error,
                                     const QString &moduleInstance)
{
    if (error) error->clear();
    if (!DeviceBinding::validDeviceUid(deviceUid)) {
        if (error) *error = QStringLiteral("INVALID_UID");
        return false;
    }
    if (moduleId < 1 || moduleId > 255 || userId.isEmpty()) {
        if (error) *error = QStringLiteral("INVALID_ARGUMENT");
        return false;
    }
    if (!database_ || !database_->isOpen()) {
        if (error) *error = QStringLiteral("NOT_READY");
        return false;
    }
    // 防串档：只能写当前打开的那个用户库。
    if (!database_->openUserId().isEmpty() && database_->openUserId() != userId) {
        if (error) *error = QStringLiteral("USER_MISMATCH");
        return false;
    }

    // 显示名/管理员优先取注册表用户（调用方参数只在查不到时兜底）。
    QString name = displayName;
    bool isAdmin = admin;
    QStringList adminIds;
    if (userService_) {
        UserRecord record;
        if (userService_->lookup(userId, &record)) {
            name = record.displayName;
            isAdmin = record.admin;
        }
        // 「标记该用户以及管理员为首次绑定用户」：管理员是共同首位用户，
        // 落在 device_owners 里，所以他能审批后续别人对该设备的申请。
        for (const auto &user : userService_->listUsers()) {
            if (user.admin && !user.userId.isEmpty()) adminIds.append(user.userId);
        }
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const bool hadLocal = database_->boundDevice(deviceUid, nullptr);

    // 顺序（§5 要求：两处要么都成功要么都回滚）：先用户库、后全局表；
    // 全局表失败则删掉本次新建的用户库记录。注册表在事务里，做不到跨库事务。
    UserDatabase::BoundDevice device;
    device.deviceUid = deviceUid;
    device.moduleId = moduleId;
    device.moduleInstance = moduleInstance;
    device.firstBoundBy = userId;
    device.boundAtMs = now;
    device.lastSeenMs = now;
    device.autoConnect = true;
    if (!database_->upsertBoundDevice(device)) {
        if (error) *error = QStringLiteral("STORAGE_UNAVAILABLE");
        return false;
    }

    QString registryError;
    const bool stored = mutateRegistry(
        registryPath_,
        [&](QJsonObject &devices, QJsonArray &, QJsonObject &owners, QString *why) {
            if (devices.contains(deviceUid)
                && !owners.value(deviceUid).toObject().contains(userId)) {
                if (why) *why = QStringLiteral("BOUND_BY_OTHER");
                return false;
            }
            QJsonObject entry = devices.value(deviceUid).toObject();
            if (entry.isEmpty())
                entry.insert(QStringLiteral("first_bound_ms"), static_cast<double>(now));
            entry.insert(QStringLiteral("display_name"), name);
            entry.insert(QStringLiteral("is_admin"), isAdmin);
            entry.insert(QStringLiteral("module_id"), moduleId);
            entry.insert(QStringLiteral("module_instance"), moduleInstance);
            devices.insert(deviceUid, entry);

            // owners = 首位绑定者 + 在册管理员。管理员换人时不回删旧管理员：
            // 已经授予的审批权不该被后面的人事变动静默收回。
            QJsonObject list = owners.value(deviceUid).toObject();
            if (!list.contains(userId)) list.insert(userId, QString::fromLatin1(kKindFirst));
            for (const QString &adminId : adminIds) {
                if (!list.contains(adminId)) list.insert(adminId, QString::fromLatin1(kKindAdmin));
            }
            owners.insert(deviceUid, list);
            return true;
        },
        &registryError);
    if (!stored) {
        if (!hadLocal) database_->removeBoundDevice(deviceUid);
        if (error)
            *error = registryError.isEmpty() ? QStringLiteral("STORAGE_UNAVAILABLE") : registryError;
        return false;
    }
    return true;
}

bool DeviceBindingManager::bindLocal(const QString &deviceUid, int moduleId, const QString &userId,
                                     QString *error, const QString &moduleInstance)
{
    if (error) error->clear();
    if (!DeviceBinding::validDeviceUid(deviceUid) || moduleId < 1 || moduleId > 255
        || userId.isEmpty()) {
        if (error) *error = QStringLiteral("INVALID_ARGUMENT");
        return false;
    }
    if (!database_ || !database_->isOpen()) {
        if (error) *error = QStringLiteral("NOT_READY");
        return false;
    }
    if (!database_->openUserId().isEmpty() && database_->openUserId() != userId) {
        if (error) *error = QStringLiteral("USER_MISMATCH");
        return false;
    }
    const Registry registry = loadRegistry();
    const QJsonObject entry = findDevice(registry, deviceUid);
    if (entry.isEmpty()) {
        if (error) *error = QStringLiteral("NOT_BOUND");
        return false;
    }
    // 只有 owner（首位绑定者/共同管理员）或已被批准的申请者能落本库；
    // 否则是越权写。
    if (!isOwnerOf(registry, deviceUid, userId)
        && !hasApprovedRequest(registry, deviceUid, userId)) {
        if (error) *error = QStringLiteral("NOT_AUTHORIZED");
        return false;
    }
    UserDatabase::BoundDevice existing;
    const bool had = database_->boundDevice(deviceUid, &existing);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    UserDatabase::BoundDevice device;
    device.deviceUid = deviceUid;
    device.moduleId = moduleId;
    device.moduleInstance = moduleInstance;
    device.label = had ? existing.label : QString();
    device.firstBoundBy = userId;
    device.boundAtMs = had ? existing.boundAtMs : now;
    device.lastSeenMs = now;
    device.autoConnect = had ? existing.autoConnect : true;
    if (!database_->upsertBoundDevice(device)) {
        if (error) *error = QStringLiteral("STORAGE_UNAVAILABLE");
        return false;
    }
    return true;
}

bool DeviceBindingManager::requestAccess(const QString &deviceUid, int moduleId,
                                         const QString &requesterUserId,
                                         const QString &requesterName, QString *error)
{
    if (error) error->clear();
    if (!DeviceBinding::validDeviceUid(deviceUid) || moduleId < 1 || moduleId > 255
        || requesterUserId.isEmpty()) {
        if (error) *error = QStringLiteral("INVALID_ARGUMENT");
        return false;
    }
    QString name = requesterName;
    if (name.isEmpty() && userService_) {
        UserRecord record;
        if (userService_->lookup(requesterUserId, &record)) name = record.displayName;
    }
    bool created = false;
    QString why;
    const bool ok = mutateRegistry(
        registryPath_,
        [&](QJsonObject &devices, QJsonArray &requests, QJsonObject &owners, QString *reason) {
            if (!devices.contains(deviceUid)) {
                // 没有首位绑定者就没有审批人；不该产生孤儿请求。
                if (reason) *reason = QStringLiteral("NOT_BOUND");
                return false;
            }
            if (owners.value(deviceUid).toObject().contains(requesterUserId)) {
                // 本人就是 owner（含共同管理员）：不需要申请。
                if (reason) *reason = QStringLiteral("ALREADY_BOUND");
                return false;
            }
            const QString first = firstOwnerOf(owners, deviceUid);
            for (const QJsonValue &value : requests) {
                bool parsed = false;
                const QJsonObject object = requestFromJson(value, &parsed);
                if (!parsed) continue;
                const DeviceBinding::PendingRequest request = toPendingRequest(object);
                if (request.deviceUid != deviceUid
                    || request.requesterUserId != requesterUserId)
                    continue;
                if (request.status == QLatin1String("approved")
                    || request.status == QLatin1String("pending"))
                    return true;  // 幂等
            }
            DeviceBinding::PendingRequest request;
            request.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            request.deviceUid = deviceUid;
            request.requesterUserId = requesterUserId;
            request.requesterDisplayName = name;
            request.ownerUserId = first;
            request.moduleId = moduleId;
            request.createdMs = QDateTime::currentMSecsSinceEpoch();
            request.status = QStringLiteral("pending");
            requests.append(QJsonObject{
                {QStringLiteral("id"), request.id},
                {QStringLiteral("device_uid"), request.deviceUid},
                {QStringLiteral("requester_user_id"), request.requesterUserId},
                {QStringLiteral("requester_display_name"), request.requesterDisplayName},
                {QStringLiteral("owner_user_id"), request.ownerUserId},
                {QStringLiteral("module_id"), request.moduleId},
                {QStringLiteral("created_ms"), static_cast<double>(request.createdMs)},
                {QStringLiteral("status"), request.status},
            });
            created = true;
            return true;
        },
        &why);
    if (!ok) {
        if (error) *error = why.isEmpty() ? QStringLiteral("REJECTED") : why;
        return false;
    }
    if (created) emit pendingChanged();
    return true;
}

QList<DeviceBinding::PendingRequest> DeviceBindingManager::pendingFor(
    const QString &ownerUserId) const
{
    QList<DeviceBinding::PendingRequest> out;
    if (ownerUserId.isEmpty()) return out;
    const Registry registry = loadRegistry();
    for (const QJsonValue &value : registry.requests) {
        bool ok = false;
        const QJsonObject object = requestFromJson(value, &ok);
        if (!ok) continue;
        const DeviceBinding::PendingRequest request = toPendingRequest(object);
        if (request.status != QLatin1String("pending")) continue;
        // owner 判定走 device_owners，所以共同管理员也能看到并审批。
        if (!isOwnerOf(registry, request.deviceUid, ownerUserId)) continue;
        out.append(request);
    }
    std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) {
        return a.createdMs < b.createdMs;
    });
    return out;
}

bool DeviceBindingManager::approve(const QString &requestId, const QString &callerUserId,
                                   QString *error)
{
    if (error) error->clear();
    if (requestId.isEmpty() || callerUserId.isEmpty()) {
        if (error) *error = QStringLiteral("INVALID_ARGUMENT");
        return false;
    }
    bool authorized = false;
    const bool ok = mutateRegistry(
        registryPath_,
        [&](QJsonObject &, QJsonArray &requests, QJsonObject &owners, QString *reason) {
            for (int index = 0; index < requests.size(); ++index) {
                bool parsed = false;
                const QJsonObject object = requestFromJson(requests.at(index), &parsed);
                if (!parsed) continue;
                const DeviceBinding::PendingRequest request = toPendingRequest(object);
                if (request.id != requestId) continue;
                // 权限判定必须在判定层：任何登录用户只要拿到 requestId 就能
                // 批准别人的申请，是这里最容易出的洞。
                if (!owners.value(request.deviceUid).toObject().contains(callerUserId)) {
                    if (reason) *reason = QStringLiteral("NOT_AUTHORIZED");
                    return false;
                }
                if (request.status != QLatin1String("pending")) {
                    if (reason) *reason = QStringLiteral("NOT_PENDING");
                    return false;
                }
                QJsonObject updated = object;
                updated.insert(QStringLiteral("status"), QStringLiteral("approved"));
                updated.insert(QStringLiteral("decided_ms"),
                               static_cast<double>(QDateTime::currentMSecsSinceEpoch()));
                requests.replace(index, updated);
                authorized = true;
                return true;
            }
            if (reason) *reason = QStringLiteral("NOT_FOUND");
            return false;
        },
        error);
    if (!ok) return false;
    // 不在这里写申请者库：owner 登录时申请者库未打开、也没有其 dbKey。
    // 状态置 approved，申请者下次登录/attach 时 evaluate 视为
    // AlreadyBoundBySelf，由 ConnectionManager 调 bindLocal() 落库。
    if (authorized) emit pendingChanged();
    return authorized;
}

bool DeviceBindingManager::reject(const QString &requestId, const QString &callerUserId,
                                  QString *error)
{
    if (error) error->clear();
    if (requestId.isEmpty() || callerUserId.isEmpty()) {
        if (error) *error = QStringLiteral("INVALID_ARGUMENT");
        return false;
    }
    bool decided = false;
    const bool ok = mutateRegistry(
        registryPath_,
        [&](QJsonObject &, QJsonArray &requests, QJsonObject &owners, QString *reason) {
            for (int index = 0; index < requests.size(); ++index) {
                bool parsed = false;
                const QJsonObject object = requestFromJson(requests.at(index), &parsed);
                if (!parsed) continue;
                const DeviceBinding::PendingRequest request = toPendingRequest(object);
                if (request.id != requestId) continue;
                if (!owners.value(request.deviceUid).toObject().contains(callerUserId)) {
                    if (reason) *reason = QStringLiteral("NOT_AUTHORIZED");
                    return false;
                }
                if (request.status != QLatin1String("pending")) {
                    if (reason) *reason = QStringLiteral("NOT_PENDING");
                    return false;
                }
                QJsonObject updated = object;
                updated.insert(QStringLiteral("status"), QStringLiteral("rejected"));
                updated.insert(QStringLiteral("decided_ms"),
                               static_cast<double>(QDateTime::currentMSecsSinceEpoch()));
                requests.replace(index, updated);
                decided = true;
                return true;
            }
            if (reason) *reason = QStringLiteral("NOT_FOUND");
            return false;
        },
        error);
    if (!ok) return false;
    if (decided) emit pendingChanged();
    return decided;
}

bool DeviceBindingManager::unbind(const QString &deviceUid, const QString &userId, QString *error)
{
    if (error) error->clear();
    if (!DeviceBinding::validDeviceUid(deviceUid) || userId.isEmpty()) {
        if (error) *error = QStringLiteral("INVALID_ARGUMENT");
        return false;
    }
    if (!database_ || !database_->isOpen()) {
        if (error) *error = QStringLiteral("NOT_READY");
        return false;
    }
    if (!database_->openUserId().isEmpty() && database_->openUserId() != userId) {
        if (error) *error = QStringLiteral("USER_MISMATCH");
        return false;
    }
    // 先释放全局归属（含「是否已无首位绑定者」的判定），再删本用户库记录。
    // 顺序反过来的话，全局写失败会留下一个「本地已删、全局仍归属」的残局。
    const bool ok = mutateRegistry(
        registryPath_,
        [&](QJsonObject &devices, QJsonArray &requests, QJsonObject &owners, QString *why) {
            QJsonObject list = owners.value(deviceUid).toObject();
            if (!list.contains(userId)) {
                // 本来就不归我：允许继续删本用户库（幂等），但不动全局表。
                if (why) why->clear();
                return true;
            }
            list.remove(userId);
            bool hasFirst = false;
            for (auto owner = list.begin(); owner != list.end(); ++owner) {
                if (owner.value().toString() == QLatin1String(kKindFirst)) {
                    hasFirst = true;
                    break;
                }
            }
            if (list.isEmpty() || !hasFirst) {
                owners.remove(deviceUid);
                devices.remove(deviceUid);
                QJsonArray kept;
                for (const QJsonValue &value : requests) {
                    const QJsonObject object = value.toObject();
                    if (object.value(QStringLiteral("device_uid")).toString() != deviceUid)
                        kept.append(value);
                }
                requests = kept;
            } else {
                owners.insert(deviceUid, list);
            }
            return true;
        },
        error);
    if (!ok) return false;
    database_->removeBoundDevice(deviceUid);
    emit pendingChanged();
    return true;
}

int DeviceBindingManager::releaseOwnedDevices(const QString &deletedUserId)
{
    if (deletedUserId.isEmpty()) return 0;
    int released = 0;
    QString error;
    mutateRegistry(
        registryPath_,
        [&](QJsonObject &devices, QJsonArray &requests, QJsonObject &owners, QString *) {
            for (auto it = owners.begin(); it != owners.end();) {
                const QString uid = it.key();
                QJsonObject list = it.value().toObject();
                if (!list.contains(deletedUserId)) {
                    ++it;
                    continue;
                }
                list.remove(deletedUserId);
                bool hasFirst = false;
                for (auto owner = list.begin(); owner != list.end(); ++owner) {
                    if (owner.value().toString() == QLatin1String(kKindFirst)) {
                        hasFirst = true;
                        break;
                    }
                }
                if (list.isEmpty() || !hasFirst) {
                    // 失去首位绑定者：整条设备记录和它名下的待办请求一起清掉，
                    // 让设备重新可被首绑，而不是永久挂在一个已删除的用户上。
                    it = owners.erase(it);
                    devices.remove(uid);
                    QJsonArray kept;
                    for (const QJsonValue &value : requests) {
                        const QJsonObject object = value.toObject();
                        if (object.value(QStringLiteral("device_uid")).toString() != uid)
                            kept.append(value);
                    }
                    requests = kept;
                    ++released;
                } else {
                    it.value() = list;
                    ++it;
                }
            }
            return true;
        },
        &error);
    return released;
}

QStringList DeviceBindingManager::ownersOf(const QString &deviceUid) const
{
    if (!DeviceBinding::validDeviceUid(deviceUid)) return {};
    const Registry registry = loadRegistry();
    return ownerIdsOf(registry.owners, deviceUid);
}

QJsonObject DeviceBindingManager::registry() const
{
    const Registry loaded = loadRegistry();
    return QJsonObject{
        {QStringLiteral("version"), 2},
        {QStringLiteral("devices"), loaded.devices},
        {QStringLiteral("owners"), loaded.owners},
        {QStringLiteral("requests"), loaded.requests},
    };
}

}  // namespace security
