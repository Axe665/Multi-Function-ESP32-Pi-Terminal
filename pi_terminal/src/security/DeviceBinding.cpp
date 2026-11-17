#include "security/DeviceBinding.h"

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>

#include "security/UserDatabase.h"
#include "security/UserService.h"

namespace security {

namespace DeviceBinding {

QString verdictName(Verdict verdict)
{
    switch (verdict) {
    case Verdict::NoUid: return QStringLiteral("NoUid");
    case Verdict::GuestBlocked: return QStringLiteral("GuestBlocked");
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

constexpr auto kRegistryVersion = 1;

QJsonObject requestToJson(const DeviceBinding::PendingRequest &request)
{
    return QJsonObject{
        {QStringLiteral("id"), request.id},
        {QStringLiteral("device_uid"), request.deviceUid},
        {QStringLiteral("requester_user_id"), request.requesterUserId},
        {QStringLiteral("requester_display_name"), request.requesterDisplayName},
        {QStringLiteral("owner_user_id"), request.ownerUserId},
        {QStringLiteral("module_id"), request.moduleId},
        {QStringLiteral("created_ms"), static_cast<double>(request.createdMs)},
        {QStringLiteral("status"), request.status},
    };
}

bool requestFromJson(const QJsonValue &value, DeviceBinding::PendingRequest *out)
{
    if (!out || !value.isObject()) return false;
    const QJsonObject object = value.toObject();
    out->id = object.value(QStringLiteral("id")).toString();
    out->deviceUid = object.value(QStringLiteral("device_uid")).toString();
    out->requesterUserId = object.value(QStringLiteral("requester_user_id")).toString();
    out->requesterDisplayName = object.value(QStringLiteral("requester_display_name")).toString();
    out->ownerUserId = object.value(QStringLiteral("owner_user_id")).toString();
    out->moduleId = object.value(QStringLiteral("module_id")).toInt();
    out->createdMs = object.value(QStringLiteral("created_ms")).toInteger();
    out->status = object.value(QStringLiteral("status")).toString();
    return !out->id.isEmpty() && DeviceBinding::validDeviceUid(out->deviceUid);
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
        + QStringLiteral("/device-registry.json");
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
    QFile file(registryPath_);
    if (!file.exists()) return registry;  // 懒创建：首次写操作时落盘
    if (!file.open(QIODevice::ReadOnly)) {
        // 读不到（权限/IO）不能当损坏处理：不备份、不覆盖，按空表对外。
        return registry;
    }
    const QByteArray data = file.readAll();
    file.close();

    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(data, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        // §2.2：损坏不崩溃 —— 备份为 .bak 后用空表继续；下一次写操作会重建。
        const QString backup = registryPath_ + QStringLiteral(".bak");
        QFile::remove(backup);
        if (!QFile::rename(registryPath_, backup))
            qWarning("device registry: corrupted file could not be backed up: %s",
                     qPrintable(registryPath_));
        registry.recovered = true;
        return registry;
    }
    const QJsonObject root = document.object();
    registry.existed = true;
    registry.devices = root.value(QStringLiteral("devices")).toObject();
    registry.requests = root.value(QStringLiteral("requests")).toArray();
    return registry;
}

bool DeviceBindingManager::saveRegistry(const Registry &registry, QString *error) const
{
    const QString directory = QFileInfo(registryPath_).absolutePath();
    if (!QDir().mkpath(directory)) {
        if (error) *error = QStringLiteral("STORAGE_UNAVAILABLE");
        return false;
    }
    QSaveFile file(registryPath_);
    // 全局表只含 uid/userId/显示名/moduleId/时间戳，0600 只给本用户读写。
    if (!file.open(QIODevice::WriteOnly) || !file.setPermissions(QFile::ReadOwner | QFile::WriteOwner)) {
        if (error) *error = QStringLiteral("STORAGE_UNAVAILABLE");
        return false;
    }
    QJsonObject root{
        {QStringLiteral("version"), kRegistryVersion},
        {QStringLiteral("devices"), registry.devices},
        {QStringLiteral("requests"), registry.requests},
    };
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (error) *error = QStringLiteral("STORAGE_UNAVAILABLE");
        return false;
    }
    // QSaveFile 会重命名临时文件，权限需要再钉一次（不同文件系统行为差异）。
    QFile::setPermissions(registryPath_, QFile::ReadOwner | QFile::WriteOwner);
    return true;
}

QJsonObject DeviceBindingManager::findDevice(const Registry &registry,
                                             const QString &deviceUid) const
{
    return registry.devices.value(deviceUid).toObject();
}

bool DeviceBindingManager::hasApprovedRequest(const Registry &registry, const QString &deviceUid,
                                              const QString &userId) const
{
    if (userId.isEmpty()) return false;
    for (const QJsonValue &value : registry.requests) {
        DeviceBinding::PendingRequest request;
        if (!requestFromJson(value, &request)) continue;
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
    const QString owner = entry.value(QStringLiteral("first_user_id")).toString();
    if (!currentUserId.isEmpty() && owner == currentUserId) {
        result.verdict = DeviceBinding::Verdict::AlreadyBoundBySelf;
        result.ownerUserId = owner;
        return result;
    }
    // 首位用户批准过、但申请者还没落库（审批时申请者不在登录态）。
    if (hasApprovedRequest(registry, deviceUid, currentUserId)) {
        result.verdict = DeviceBinding::Verdict::AlreadyBoundBySelf;
        result.ownerUserId = owner;
        return result;
    }
    return ownerEvaluation(entry, owner);
}

bool DeviceBindingManager::bindFirst(const QString &deviceUid, int moduleId, const QString &userId,
                                     const QString &displayName, bool admin, QString *error)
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
    Registry registry = loadRegistry();
    const QJsonObject existing = findDevice(registry, deviceUid);
    if (!existing.isEmpty()
        && existing.value(QStringLiteral("first_user_id")).toString() != userId) {
        if (error) *error = QStringLiteral("BOUND_BY_OTHER");
        return false;
    }

    // 显示名/管理员优先取注册表用户（调用方参数只在查不到时兜底）。
    QString name = displayName;
    bool isAdmin = admin;
    if (userService_) {
        UserRecord record;
        if (userService_->lookup(userId, &record)) {
            name = record.displayName;
            isAdmin = record.admin;
        }
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const bool hadLocal = database_->boundDevice(deviceUid, nullptr);

    // 顺序（§5 要求：两处要么都成功要么都回滚）：先用户库、后全局表；
    // 全局表失败则删掉本次新建的用户库记录。全局表是 JSON，做不到真事务。
    UserDatabase::BoundDevice device;
    device.deviceUid = deviceUid;
    device.moduleId = moduleId;
    device.firstBoundBy = userId;
    device.boundAtMs = now;
    device.lastSeenMs = now;
    device.autoConnect = true;
    if (!database_->upsertBoundDevice(device)) {
        if (error) *error = QStringLiteral("STORAGE_UNAVAILABLE");
        return false;
    }

    QJsonObject entry = existing;
    if (entry.isEmpty()) {
        entry.insert(QStringLiteral("first_user_id"), userId);
        entry.insert(QStringLiteral("first_bound_ms"), static_cast<double>(now));
    }
    entry.insert(QStringLiteral("display_name"), name);
    entry.insert(QStringLiteral("is_admin"), isAdmin);
    entry.insert(QStringLiteral("module_id"), moduleId);
    registry.devices.insert(deviceUid, entry);
    QString saveError;
    if (!saveRegistry(registry, &saveError)) {
        if (!hadLocal) database_->removeBoundDevice(deviceUid);
        if (error) *error = saveError.isEmpty() ? QStringLiteral("STORAGE_UNAVAILABLE") : saveError;
        return false;
    }
    return true;
}

bool DeviceBindingManager::bindLocal(const QString &deviceUid, int moduleId, const QString &userId,
                                     QString *error)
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
    Registry registry = loadRegistry();
    const QJsonObject entry = findDevice(registry, deviceUid);
    if (entry.isEmpty()) {
        if (error) *error = QStringLiteral("NOT_BOUND");
        return false;
    }
    const QString owner = entry.value(QStringLiteral("first_user_id")).toString();
    // 只有首位绑定者本人或已被批准的申请者能落本库；否则是越权写。
    if (owner != userId && !hasApprovedRequest(registry, deviceUid, userId)) {
        if (error) *error = QStringLiteral("NOT_AUTHORIZED");
        return false;
    }
    UserDatabase::BoundDevice existing;
    const bool had = database_->boundDevice(deviceUid, &existing);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    UserDatabase::BoundDevice device;
    device.deviceUid = deviceUid;
    device.moduleId = moduleId;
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
    Registry registry = loadRegistry();
    const QJsonObject entry = findDevice(registry, deviceUid);
    if (entry.isEmpty()) {
        // 没有首位绑定者就没有审批人；不该产生孤儿请求。
        if (error) *error = QStringLiteral("NOT_BOUND");
        return false;
    }
    const QString owner = entry.value(QStringLiteral("first_user_id")).toString();
    if (owner == requesterUserId) {
        if (error) *error = QStringLiteral("ALREADY_BOUND");
        return false;
    }
    if (hasApprovedRequest(registry, deviceUid, requesterUserId)) return true;  // 已批准，幂等
    for (const QJsonValue &value : registry.requests) {
        DeviceBinding::PendingRequest request;
        if (!requestFromJson(value, &request)) continue;
        if (request.deviceUid == deviceUid && request.requesterUserId == requesterUserId
            && request.ownerUserId == owner && request.status == QLatin1String("pending"))
            return true;  // 已有 pending，幂等
    }
    QString name = requesterName;
    if (name.isEmpty() && userService_) {
        UserRecord record;
        if (userService_->lookup(requesterUserId, &record)) name = record.displayName;
    }
    DeviceBinding::PendingRequest request;
    request.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    request.deviceUid = deviceUid;
    request.requesterUserId = requesterUserId;
    request.requesterDisplayName = name;
    request.ownerUserId = owner;
    request.moduleId = moduleId;
    request.createdMs = QDateTime::currentMSecsSinceEpoch();
    request.status = QStringLiteral("pending");
    registry.requests.append(requestToJson(request));
    if (!saveRegistry(registry, error)) return false;
    emit pendingChanged();
    return true;
}

QList<DeviceBinding::PendingRequest> DeviceBindingManager::pendingFor(const QString &ownerUserId) const
{
    QList<DeviceBinding::PendingRequest> out;
    if (ownerUserId.isEmpty()) return out;
    const Registry registry = loadRegistry();
    for (const QJsonValue &value : registry.requests) {
        DeviceBinding::PendingRequest request;
        if (!requestFromJson(value, &request)) continue;
        if (request.ownerUserId != ownerUserId || request.status != QLatin1String("pending"))
            continue;
        out.append(request);
    }
    std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) {
        return a.createdMs < b.createdMs;
    });
    return out;
}

bool DeviceBindingManager::approve(const QString &requestId, QString *error)
{
    if (error) error->clear();
    if (requestId.isEmpty()) {
        if (error) *error = QStringLiteral("INVALID_ARGUMENT");
        return false;
    }
    Registry registry = loadRegistry();
    bool found = false;
    for (int index = 0; index < registry.requests.size(); ++index) {
        DeviceBinding::PendingRequest request;
        if (!requestFromJson(registry.requests.at(index), &request)) continue;
        if (request.id != requestId) continue;
        if (request.status != QLatin1String("pending")) {
            if (error) *error = QStringLiteral("NOT_PENDING");
            return false;
        }
        QJsonObject object = registry.requests.at(index).toObject();
        object.insert(QStringLiteral("status"), QStringLiteral("approved"));
        object.insert(QStringLiteral("decided_ms"), static_cast<double>(
                          QDateTime::currentMSecsSinceEpoch()));
        registry.requests.replace(index, object);
        found = true;
        break;
    }
    if (!found) {
        if (error) *error = QStringLiteral("NOT_FOUND");
        return false;
    }
    // 不在这里写申请者库：首位用户登录时申请者库未打开、也没有其 dbKey。
    // 状态置 approved，申请者下次 attach 时 evaluate() 视为
    // AlreadyBoundBySelf，由 ConnectionManager 调 bindLocal() 落库。
    if (!saveRegistry(registry, error)) return false;
    emit pendingChanged();
    return true;
}

bool DeviceBindingManager::reject(const QString &requestId, QString *error)
{
    if (error) error->clear();
    if (requestId.isEmpty()) {
        if (error) *error = QStringLiteral("INVALID_ARGUMENT");
        return false;
    }
    Registry registry = loadRegistry();
    bool found = false;
    for (int index = 0; index < registry.requests.size(); ++index) {
        DeviceBinding::PendingRequest request;
        if (!requestFromJson(registry.requests.at(index), &request)) continue;
        if (request.id != requestId) continue;
        if (request.status != QLatin1String("pending")) {
            if (error) *error = QStringLiteral("NOT_PENDING");
            return false;
        }
        QJsonObject object = registry.requests.at(index).toObject();
        object.insert(QStringLiteral("status"), QStringLiteral("rejected"));
        object.insert(QStringLiteral("decided_ms"), static_cast<double>(
                          QDateTime::currentMSecsSinceEpoch()));
        registry.requests.replace(index, object);
        found = true;
        break;
    }
    if (!found) {
        if (error) *error = QStringLiteral("NOT_FOUND");
        return false;
    }
    if (!saveRegistry(registry, error)) return false;
    emit pendingChanged();
    return true;
}

QJsonObject DeviceBindingManager::registry() const
{
    const Registry loaded = loadRegistry();
    return QJsonObject{
        {QStringLiteral("version"), kRegistryVersion},
        {QStringLiteral("devices"), loaded.devices},
        {QStringLiteral("requests"), loaded.requests},
    };
}

}  // namespace security
