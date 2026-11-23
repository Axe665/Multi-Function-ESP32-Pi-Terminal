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
// 归属模型（需求「标记该用户以及管理员为首次绑定用户」）：
//   devices 表存设备本身（型号/显示名/首绑时间），device_owners 存「谁能审批
//   这台设备的绑定申请」——kind=first 是首位绑定者，kind=admin 是首绑当时
//   在册的管理员。管理员换人后旧管理员仍保留，新管理员在下次首绑时追加。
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

    // 首次绑定：先写本用户库、再写全局表；全局表失败时删掉用户库记录。
    // 全局表已绑定给他人时返回 false（error = "BOUND_BY_OTHER"）。
    // 同时把首位绑定者记为 kind=first，把在册管理员记为 kind=admin（共同
    // 首位用户：管理员也能审批后续申请）。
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
    // 当前用户作为 owner（首位绑定者或共同管理员）可以审批的 pending 请求。
    QList<DeviceBinding::PendingRequest> pendingFor(const QString &ownerUserId) const;
    // 审批只改全局表状态，不改申请者库（审批时没有申请者的 dbKey）。
    // 申请者下次 attach/登录时 evaluate 会因 approved 请求返回
    // AlreadyBoundBySelf，ConnectionManager 再调 bindLocal() 落库。
    //
    // callerUserId 必须是该设备的 owner（first 或 admin），否则 NOT_AUTHORIZED：
    // 权限判定必须在判定层，不能只靠 UI 不显示按钮。
    bool approve(const QString &requestId, const QString &callerUserId, QString *error = nullptr);
    bool reject(const QString &requestId, const QString &callerUserId, QString *error = nullptr);

    // 用户主动解绑：删本用户库记录 + 把自己从 device_owners 移除。
    // 首位绑定者解绑后设备若再无 kind=first 的 owner，就连同请求一起删除，
    // 让别人可以重新首绑 —— 否则设备会留在一个「已放弃」的归属下。
    bool unbind(const QString &deviceUid, const QString &userId, QString *error = nullptr);

    // 用户被删除时释放他名下的归属：删掉 device_owners 里的行；失去首位绑定者
    // 的设备整条删除（连同其请求），让设备重新可被首绑，而不是永久归幽灵用户。
    // 返回被释放归属的设备数。
    int releaseOwnedDevices(const QString &deletedUserId);

    // 该设备的所有 owner（诊断/UI 只读展示）。
    QStringList ownersOf(const QString &deviceUid) const;

    // 原始全局表（诊断/UI 只读展示；不含业务数据）。
    QJsonObject registry() const;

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
    // 从注册表取 owner 展示信息（管理员名返回空）。
    static DeviceBinding::Evaluation ownerEvaluation(const QJsonObject &entry,
                                                     const QString &ownerUserId);
    QJsonObject findDevice(const Registry &registry, const QString &deviceUid) const;
    // 找 approved 请求：申请者已被 owner 批准但尚未落库。
    bool hasApprovedRequest(const Registry &registry, const QString &deviceUid,
                            const QString &userId) const;
    // 该用户是否为这台设备的 owner（first 或 admin）。
    static bool isOwnerOf(const Registry &registry, const QString &deviceUid,
                          const QString &userId);

    QString registryPath_;
    UserDatabase *database_ = nullptr;
    UserService *userService_ = nullptr;
};

}  // namespace security
