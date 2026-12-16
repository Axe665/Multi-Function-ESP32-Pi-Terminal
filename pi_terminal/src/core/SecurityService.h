#pragma once

#include <QHash>
#include <QMap>
#include <QPair>
#include <QVector>

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

class TrustStore;   // 注意：TrustStore 在全局命名空间（D 侧契约）

namespace security { class BackupJob; }

namespace security {
class PermissionMatrix;
class AuditLog;
class UserDatabase;
class CardIndex;
class SessionManager;
}  // namespace security

// 安全服务的统一门面（T-03 / T-08 / D9b / §8.2 / §3.2）。
//
// 为什么需要它：QML 不得直接持有 TrustStore / PermissionMatrix / AuditLog /
// UserDatabase 这些对象 —— 它们能读写密钥与健康数据。本类只暴露
// **经过服务端校验的操作**与**低敏只读视图**，并且每次都要求调用方
// 带上 currentUserId，由 C++ 复核管理员身份与用户归属。
//
// 所有写操作都落一条审计（AuditLog）：成功记 ok，被拒记 denied。
class SecurityService : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool ready READ ready NOTIFY changed)
    Q_PROPERTY(QString lastMessage READ lastMessage NOTIFY changed)
    Q_PROPERTY(bool backupBusy READ backupBusy NOTIFY backupStateChanged)
    Q_PROPERTY(int backupProgress READ backupProgress NOTIFY backupProgressChanged)
    Q_PROPERTY(QString backupStage READ backupStage NOTIFY backupProgressChanged)
    Q_PROPERTY(QString lastBackupError READ lastBackupError NOTIFY backupStateChanged)

public:
    explicit SecurityService(QObject *parent = nullptr);
    ~SecurityService() override;

    // 由 TerminalApplication 注入。不接管所有权。
    void setSessionManager(security::SessionManager *session);
    // 每用户库：登录后由 SessionManager 打开的那个实例。
    // 未登录时为 nullptr，此时所有写操作一律拒绝。
    void setUserDatabase(security::UserDatabase *database);

    bool ready() const { return ready_; }
    QString lastMessage() const { return lastMessage_; }
    bool backupBusy() const;
    int backupProgress() const;
    QString backupStage() const;
    QString lastBackupError() const { return lastBackupError_; }

    // ---- 桥板信任（T-03）----
    // 只读列表：不返回完整公钥，只给指纹与 key_id。
    Q_INVOKABLE QVariantList trustedBridges() const;
    Q_INVOKABLE bool healthy() const;
    // 配对：publicKeyHex 是 65 字节未压缩点。需要管理员。
    Q_INVOKABLE bool pairBridge(const QString &bridgeId, const QString &publicKeyHex);
    // PBR 握手专用：按线上 key_id 返回 (bridgeId, 65B 公钥) 候选。
    // 只含身份公钥，不含任何私钥；供 TerminalApplication 注入传输层。
    QVector<QPair<QString, QByteArray>> bridgeHandshakeCandidates(quint8 keyId) const;
    // 撤销：按指纹前缀（16 hex）定位。需要管理员。
    Q_INVOKABLE bool revokeBridge(const QString &fingerprintHex);

    // ---- 刷卡选用户（T-08 / 报告 §5.1）----
    // 输入是桥板算好的 UID 索引（32 字节 HMAC，64 位小写 hex），不是原始 UID。
    // 宿主不再接收/派生原始 UID；索引只在本调用内存活，不落盘、不记录、不回传。
    // 返回：matched=true + userId（只可跳 PIN 页，**不直接登录**）；
    //       matched=false 表示无归属或索引非法。
    // 桥板失联时位置未知，一律拒绝新的刷卡（§10.3）。
    Q_INVOKABLE QVariantMap resolveCard(const QString &uidIndexHex);
    // 桥板在线状态（由 ConnectionManager 同步）。离线时 resolveCard 恒失败。
    void setBridgeAvailable(bool available);
    bool bridgeAvailable() const { return bridgeAvailable_; }

    // ---- 卡绑定（T-08 Z 侧）----
    // 每条含 uidIndexHex（伪名索引，不是原始 UID）与绑定时间，供界面按序号挂失。
    Q_INVOKABLE QVariantList boundCards() const;
    // 绑卡：需要已登录 + 30 秒窗口由调用方持有时序；输入是 UID 索引而非原始 UID。
    Q_INVOKABLE bool bindCard(const QString &uidIndexHex);
    Q_INVOKABLE bool revokeCard(const QString &uidIndexHex);
    Q_INVOKABLE int revokeAllCards();

    // 账户删除后的可信侧清理：物理移除该用户的卡索引条目与权限矩阵。
    // 只由宿主在 userDeleted 信号里调用，不暴露给 QML。
    int forgetUser(const QString &userId);

    // ---- 绑卡窗口（D 写：设置页“绑定卡片”入口）----
    // 调用方先用 sessionManager.verifyPin() 重验 PIN，再开窗口；窗口内到达的
    // rfid_card 由 TerminalApplication 路由到 bindCard()，消费一次即关窗。
    Q_INVOKABLE bool openCardBindingWindow();
    Q_INVOKABLE void closeCardBindingWindow();
    Q_INVOKABLE bool cardBindingWindowOpen() const;
    Q_INVOKABLE int cardBindingRemainingMs() const;

    // ---- 用户级能力授权（§8.2）----
    Q_INVOKABLE QVariantList capabilities(int moduleId) const;
    // manifest 声明的能力只是"请求"，不自动授予。
    // 返回：已授予 / 被请求但未授予 / 互斥被拒。供信任弹窗与授权页展示。
    Q_INVOKABLE QVariantList requestedCapabilities(int moduleId) const;
    // 记录当前模块在 manifest 里请求了哪些能力（由 ConnectionManager 在
    // 校验通过后调用）。不授予任何权限。
    Q_INVOKABLE void noteRequestedCapabilities(int moduleId, const QStringList &capabilities);
    // 授予/撤销：互斥冲突时返回 false 并给出原因（不部分授予）。
    Q_INVOKABLE bool grantCapability(const QString &targetUserId, int moduleId,
                                     const QString &capability);
    Q_INVOKABLE bool revokeCapability(const QString &targetUserId, int moduleId,
                                      const QString &capability);

    // ---- 审计（§3.2）----
    // 只返回本用户可见的最近记录；不含任何值。
    Q_INVOKABLE QVariantList recentAudit(int limit = 50) const;

    // ---- 手工录入（报告 §12.1）----
    // 只写当前用户库，来源标记为 user.entry，与设备读数分开。
    Q_INVOKABLE bool addManualReading(double value, const QString &unit,
                                      const QString &deviceModel);
    // 只读：当前用户的读数列表（含来源、单位、有效性）。
    Q_INVOKABLE QVariantList readings(int limit = 50) const;

    // ---- 数据生命周期（§6.4 / §7）----
    // 导出：加密写出到 path，密码由用户提供。返回 false 表示失败。
    Q_INVOKABLE bool exportEncrypted(const QString &path, const QString &password);
    // 备份/恢复（§7.1/§7.2）：同密码学原语，但语义是"可恢复的完整副本"。
    Q_INVOKABLE bool createBackup(const QString &path, const QString &password);
    Q_INVOKABLE bool restoreBackup(const QString &path, const QString &password);
    // 后台版本：UI 使用这两个入口；返回 false 只表示“没启动”。
    Q_INVOKABLE bool startBackup(const QString &path, const QString &password);
    Q_INVOKABLE bool startRestore(const QString &path, const QString &password);
    Q_INVOKABLE void cancelBackup();
    // 只读文件头；0=无法识别，>当前版本由 UI 拒绝。
    Q_INVOKABLE int backupVersion(const QString &path) const;
    // 删除本用户全部数据：需要二次确认由界面负责，这里只执行。
    Q_INVOKABLE bool purgeOwnData();

signals:
    void changed();
    // 本用户数据已清空（含库内时序数据）。宿主据此删除该用户的文件级数据
    // （便签/绘图/页面设置），否则「清除数据」对文件类数据无效。
    void ownDataPurged();
    void backupStateChanged();
    void backupProgressChanged();
    void backupFinished(bool ok, int version, int historyCount, int recordCount, bool restore);
    void backupRestored();
    // 管理员撤销桥板身份后发出：宿主据此立即断开匹配的 PBR 会话并清密钥。
    void bridgeRevoked(QString bridgeId);
    // 刷卡选中用户：QML 据此只跳 PIN 页，不得直接登录。
    void cardUserSelected(QString userId);

private:
    // 当前登录用户；未登录返回空。所有写操作先过这一步。
    QString activeUserId() const;
    bool requireAdmin(const QString &action);
    bool requireUser(const QString &action);
    void setMessage(const QString &message);
    void audit(const QString &action, const QString &target, const QString &result);
    // 懒加载：TrustStore 与 PermissionMatrix 是进程级单例语义。
    ::TrustStore *trustStore() const;
    security::PermissionMatrix *permissions() const;

    security::SessionManager *session_ = nullptr;
    security::UserDatabase *database_ = nullptr;
    mutable ::TrustStore *trustStore_ = nullptr;
    mutable security::PermissionMatrix *permissions_ = nullptr;
    mutable security::CardIndex *cards_ = nullptr;
    // moduleId → manifest 请求的能力。只表示"请求"，授予状态在 PermissionMatrix。
    QHash<int, QStringList> requested_;
    bool ready_ = false;
    bool bridgeAvailable_ = false;
    QString lastMessage_;
    security::BackupJob *backupJob_ = nullptr;

    // 备份 v5：用户目录 files/ 下的数据文件（便签、画图草稿）随备份一起走。
    QString userFilesDir() const;
    QMap<QString, QString> collectBackupFiles() const;
    void writeBackupFiles(const QMap<QString, QString> &files);
    QString lastBackupError_;
    // 绑卡窗口开启时刻（epoch ms）；-1 表示未开启。
    qint64 cardBindingOpenedAtMs_ = -1;
};
