#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>

namespace security {
class UserDatabase;
class UserService;

// 模块设备绑定（功能设计 _feat-device-binding/设计.md §2、§4、§5）。
//
// 两层数据：
//   - 每用户库 bound_devices：用户隔离，A 用户的库只出现 A 绑过的设备；
//   - 全局注册表 device-registry.json（0600）：只存 uid/userId/显示名/
//     moduleId/时间戳，跨用户判定「是否首次绑定」与「该向谁申请」。
//
// module_uid 来自桥板（SHA256(module_mac‖module_type)[0:16] → 32 hex），
// 走 AEAD 认证通道，未认证的明文 PBR 不放行 attach，所以不可伪造。
namespace DeviceBinding {

enum class Verdict {
    NoUid,               // 旧桥板/无指纹：不参与设备表，行为与引入本功能前一致
    GuestBlocked,        // 访客会话：不读不写任何绑定数据
    FirstBind,           // 全局表无此 uid
    AlreadyBoundBySelf,  // 自己已绑（或已审批通过待懒落库）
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

// 全局注册表 + 业务判定。线程约束：与宿主同线程（DB/JSON 都在主线程访问）。
class DeviceBindingManager : public QObject
{
    Q_OBJECT
public:
    // registryPath 为空时用 AppConfigLocation/device-registry.json（与 users/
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
    bool bindFirst(const QString &deviceUid, int moduleId, const QString &userId,
                   const QString &displayName, bool admin, QString *error = nullptr);
    // 只把绑定写进当前用户库（全局表不动）。用于两种既有归属：
    //   1) evaluate 返回 AlreadyBoundBySelf 但本库缺记录（换设备/重装后）；
    //   2) 首位用户审批通过后，申请者下次登录时懒落库。
    bool bindLocal(const QString &deviceUid, int moduleId, const QString &userId,
                   QString *error = nullptr);

    // 写 pending 请求。同 (uid, requester, owner) 已有 pending 时幂等成功。
    bool requestAccess(const QString &deviceUid, int moduleId, const QString &requesterUserId,
                       const QString &requesterName, QString *error = nullptr);
    QList<DeviceBinding::PendingRequest> pendingFor(const QString &ownerUserId) const;
    // 审批只改全局表状态，不改申请者库（首位用户登录时申请者库未打开、也没有
    // 其 dbKey）。申请者下次 attach 时 evaluate 会因 approved 请求返回
    // AlreadyBoundBySelf，ConnectionManager 再调 bindLocal() 落库。
    bool approve(const QString &requestId, QString *error = nullptr);
    bool reject(const QString &requestId, QString *error = nullptr);

    // 原始全局表（诊断/UI 只读展示；不含业务数据）。
    QJsonObject registry() const;

signals:
    void pendingChanged();

private:
    struct Registry {
        QJsonObject devices;    // uid -> {first_user_id, display_name, is_admin, module_id, first_bound_ms}
        QJsonArray requests;    // PendingRequest[]
        bool existed = false;   // 文件原本存在（区分「懒创建」与「损坏重建」）
        bool recovered = false; // 损坏后已备份 .bak 并重建
    };
    Registry loadRegistry() const;
    bool saveRegistry(const Registry &registry, QString *error) const;
    static QString defaultRegistryPath();
    // 从注册表取 owner 展示信息（管理员名返回空）。
    static DeviceBinding::Evaluation ownerEvaluation(const QJsonObject &entry,
                                                     const QString &ownerUserId);
    QJsonObject findDevice(const Registry &registry, const QString &deviceUid) const;
    // 找 approved 请求：申请者已被首位用户批准但尚未落库。
    bool hasApprovedRequest(const Registry &registry, const QString &deviceUid,
                            const QString &userId) const;

    QString registryPath_;
    UserDatabase *database_ = nullptr;
    UserService *userService_ = nullptr;
};

}  // namespace security
