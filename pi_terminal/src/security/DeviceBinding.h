#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

namespace security {
class UserDatabase;
class UserService;

// 模块设备绑定（功能设计 _feat-device-binding/设计.md §2、§4、§5）。
//
// 两层数据：
//   - 每用户库 bound_devices：用户隔离，A 用户的库只出现 A 绑过的设备；
//   - 全局注册表 device-registry.db（SQLite，0600）：跨用户判定「是否首次
//     绑定」「该向谁申请」「谁能审批」。
//
// module_uid 来自桥板（SHA256(module_mac‖module_type)[0:16] → 32 hex），
// 走 AEAD 认证通道，未认证的明文 PBR 不放行 attach，所以不可伪造。
//
// 归属模型（docs/design/module-ble-transport.md §4）：
//   devices 表存设备本身（型号/显示名/首绑时间/module_instance），device_owners
//   只记录首个绑定者（kind=first）。**有效所有者/审批者 = 首个所有者 + 当前所有
//   启用状态的管理员（UserService admin && !disabled）**，管理员不写回注册表：
//   - 新管理员天然是审批者，无需批量回写；
//   - 被停用的管理员立刻失去审批权；
//   - 历史 kind=admin 行不再作权限依据（写路径会顺手清掉）。
namespace DeviceBinding {

enum class Verdict {
    NoUid,               // 旧桥板/无指纹：不参与设备表，行为与引入本功能前一致
    GuestBlocked,        // 访客会话：不读不写任何绑定数据
    SessionRequired,     // 未登录：设备已归属他人，但此刻不能判定归属，等登录后重判
    FirstBind,           // 全局表无此 uid
    AlreadyBoundBySelf,  // 自己是首位绑定者/共同管理员，或已审批通过待懒落库
    BoundByOther         // 他人已绑（owner 见 Evaluation）
};

struct Evaluation {
    Verdict verdict = Verdict::NoUid;
    QString ownerUserId;
    // 首位用户是管理员时为空：UI 显示「已被管理员绑定」，不暴露管理员名。
    QString ownerDisplayName;
    bool ownerIsAdmin = false;
};

// 访问门控用的细粒度判定（ModuleUseGate 消费；evaluate 仍保持五态兼容）。
enum class AccessVerdict {
    Allowed,          // 有效所有者/启用管理员/已批准请求者
    NotApproved,      // 设备有可用所有者，但当前用户没有被批准
    Pending,          // 当前用户有待审批的请求
    Revoked,          // 当前用户的授权已被撤销（需重新申请）
    Unbound,          // 设备/该 module_instance 没有绑定（或设备无主）
    OwnerUnavailable  // 设备有所有者记录，但没有可用的所有者可审批（已删除/停用且无启用管理员）
};

struct AccessEvaluation {
    AccessVerdict verdict = AccessVerdict::Unbound;
    QString ownerUserId;
    bool ownerIsAdmin = false;
    // module_instance 与设备登记的作用域是否一致。false 表示这次访问落在
    // 未授权的实例上（按设备实例授权，不回退到 module_id）。
    bool scopeMatched = true;
};

// 全局表 requests[] 里的一条（§2.2）。
struct PendingRequest {
    QString id;                     // uuid
    QString deviceUid;              // 32 hex
    QString requesterUserId;
    QString requesterDisplayName;
    QString ownerUserId;            // 首位绑定者
    int moduleId = 0;
    qint64 createdMs = 0;
    QString status;                 // pending / approved / rejected
};

// 判定名（日志/UI 文案用）。
QString verdictName(Verdict verdict);
QString accessVerdictName(AccessVerdict verdict);
// 32 位小写十六进制。空串或格式错一律 false。
bool validDeviceUid(const QString &deviceUid);

}  // namespace DeviceBinding

// 全局注册表 + 业务判定。线程约束：与宿主同线程（用户库与注册表都在主线程访问）。
class DeviceBindingManager : public QObject
{
    Q_OBJECT
public:
    // registryPath 为空时用 AppConfigLocation/device-registry.db（与 users/
    // 同一父目录）。测试传临时路径，避免碰真实配置。
    explicit DeviceBindingManager(QString registryPath = {}, QObject *parent = nullptr);
    ~DeviceBindingManager() override;

    QString registryPath() const;

    // 当前登录用户库/用户服务；由宿主在登录/切用户/退出时注入（可空）。
    // evaluate 不依赖它们；bindFirst/bindLocal 需要数据库，显示名/管理员
    // 优先从 UserService 取，取不到时用调用方参数。
    void setUserDatabase(UserDatabase *database);
    void setUserService(UserService *service);
    UserDatabase *userDatabase() const { return database_; }

    // 只做判定，不产生副作用（只读全局注册表）。
    DeviceBinding::Evaluation evaluate(const QString &deviceUid, int moduleId,
                                       const QString &currentUserId, bool guest) const;

    // 门控细粒度判定（只读）：按 deviceUid + module_instance 授权。
    // moduleInstance 为空表示旧调用方不限定实例；设备登记了实例时以登记为准。
    // 当前有效所有者 = 首个所有者 + 启用管理员；已批准请求者也可用。
    DeviceBinding::AccessEvaluation evaluateAccess(const QString &deviceUid, int moduleId,
                                                   const QString &moduleInstance,
                                                   const QString &currentUserId,
                                                   bool guest) const;

    // 首次绑定：先写本用户库、再写全局表；全局表失败时删掉用户库记录。
    // 全局表已绑定给他人（且该设备仍有有效所有者）时返回 false（error = "BOUND_BY_OTHER"）。
    // 只把首位绑定者记为 kind=first；管理员不再写 owner 行（动态按 UserService 判定）。
    bool bindFirst(const QString &deviceUid, int moduleId, const QString &userId,
                   const QString &displayName, bool admin, QString *error = nullptr,
                   const QString &moduleInstance = {});
    // 只把绑定写进当前用户库（全局表不动）。用于两种既有归属：
    //   1) evaluate 返回 AlreadyBoundBySelf 但本库缺记录（换设备/重装后）；
    //   2) 首位用户审批通过后，申请者下次登录时懒落库。
    bool bindLocal(const QString &deviceUid, int moduleId, const QString &userId,
                   QString *error = nullptr, const QString &moduleInstance = {});

    // 写 pending 请求。同 (uid, requester) 已有 pending 时幂等成功。
    bool requestAccess(const QString &deviceUid, int moduleId, const QString &requesterUserId,
                       const QString &requesterName, QString *error = nullptr);
    // 当前用户作为有效所有者（首位绑定者或启用管理员）可以审批的 pending 请求。
    QList<DeviceBinding::PendingRequest> pendingFor(const QString &ownerUserId) const;
    // 有效所有者可见的全部请求（pending + approved）：UI 用 approved 展示「撤销」。
    QList<DeviceBinding::PendingRequest> requestsFor(const QString &ownerUserId) const;
    // 请求当前状态（pending/approved/rejected/revoked）；不存在返回空串。
    QString requestStatus(const QString &requestId) const;
    // 审批只改全局表状态，不改申请者库（审批时没有申请者的 dbKey）。
    // 申请者下次 attach/登录时 evaluate 会因 approved 请求返回
    // AlreadyBoundBySelf，ConnectionManager 再调 bindLocal() 落库。
    //
    // callerUserId 必须是该设备的 owner（first 或 admin），否则 NOT_AUTHORIZED：
    // 权限判定必须在判定层，不能只靠 UI 不显示按钮。
    bool approve(const QString &requestId, const QString &callerUserId, QString *error = nullptr);
    bool reject(const QString &requestId, const QString &callerUserId, QString *error = nullptr);
    // 有效所有者撤销一条已批准（或待审批）的请求：状态置 revoked。
    // 撤权只改授权，不动任何用户库里的历史数据；申请者重新申请并被批准后恢复。
    bool revoke(const QString &requestId, const QString &callerUserId, QString *error = nullptr);

    // 用户主动解绑：删本用户库记录 + 释放/撤销自己在全局表里的授权。
    //   - 有效所有者（首位绑定者/启用管理员）：移除自己的 owner 行；设备若仍有
    //     有效所有者（另一位启用管理员或剩余首个所有者）则保留，否则连同请求删除；
    //   - 已批准请求者：把自己的 approved/pending 请求置 revoked（清掉全局授权），
    //     下次使用需重新申请。
    bool unbind(const QString &deviceUid, const QString &userId, QString *error = nullptr);

    // 用户被删除时释放他名下的归属（§4 删除策略）：
    //   - 删除 device_owners 里该用户的行（历史 kind=admin 行也清理）；
    //   - 待审批请求保留给启用管理员；已批准请求继续有效；
    //   - 首个所有者被删但仍有启用管理员时设备不消失；最后一位有效所有者
    //     消失时才删除设备及其请求；
    //   - 不转移任何个人数据。
    // 返回被释放归属的设备数。
    int releaseOwnedDevices(const QString &deletedUserId);

    // 该设备的有效所有者（首个所有者 + 当前启用管理员；不含历史 kind=admin 行）。
    QStringList ownersOf(const QString &deviceUid) const;

    // 原始全局表（诊断/UI 只读展示；不含业务数据）。
    QJsonObject registry() const;

    // 给 HypervisorClient 推送 access.set 用的授权表：当前所有设备的有效所有者
    // （首个所有者 + 启用管理员）和已批准申请者 → {user_id, module_id, instance}。
    // 只读全局注册表；不含任何业务数据。审批状态变化后宿主重新调用并下发。
    QJsonArray hypervisorAccessGrants() const;

signals:
    void pendingChanged();

private:
    struct Registry {
        QJsonObject devices;    // uid -> {display_name, is_admin, module_id, first_bound_ms, module_instance}
        QJsonArray requests;    // PendingRequest[]
        QJsonObject owners;     // uid -> QStringList[userId]
        bool existed = false;   // 库文件原本存在（区分「懒创建」与「损坏重建」）
        bool recovered = false; // 损坏后已备份 .bak 并重建
    };
    Registry loadRegistry() const;
    bool saveRegistry(const Registry &registry, QString *error) const;
    static QString defaultRegistryPath();
    QJsonObject findDevice(const Registry &registry, const QString &deviceUid) const;
    // 找某状态的请求：moduleInstance 由调用方给（空 = 不限定；请求记录里为空时
    // 回退设备登记实例，兼容历史注册表）。
    bool hasRequest(const Registry &registry, const QString &deviceUid,
                    const QString &moduleInstance, const QString &userId,
                    const QString &status) const;
    bool hasApprovedRequest(const Registry &registry, const QString &deviceUid,
                            const QString &userId) const;
    // 该用户是否为这台设备的有效所有者（kind=first 行，或当前启用管理员）。
    // 历史 kind=admin 行不再算权限依据。
    bool isOwnerOf(const Registry &registry, const QString &deviceUid,
                   const QString &userId) const;
    // 当前 UserService 里启用状态的管理员（admin && !disabled）。
    QStringList enabledAdminIds() const;
    // 设备首个所有者是否仍是可用账户（UserService 未注入时按存在处理）。
    bool firstOwnerAvailable(const QString &firstUserId, bool *disabled = nullptr) const;

    QString registryPath_;
    UserDatabase *database_ = nullptr;
    UserService *userService_ = nullptr;
};

}  // namespace security
