#pragma once

#include "hypervisor/HypervisorAnalyticsStore.h"
#include "hypervisor/HypervisorIdentity.h"
#include "hypervisor/HypervisorOutboxSender.h"
#include "hypervisor/HypervisorReadStore.h"
#include "hypervisor/FeatureStore.h"
#include "hypervisor/RuleEngine.h"
#include "core/DataSchema.h"
#include "hypervisor/ServerSideAggregator.h"
#include "hypervisor/TrendModelClient.h"
#include "hypervisor/AdviceTextWriter.h"
#include "hypervisor/SharedStudentAdvisor.h"

#include <QHash>
#include <QSet>
#include <functional>
#include <memory>
#include <QJsonObject>
#include <QObject>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

class QThread;

namespace hypervisor {

class AdviceAsyncWorker;
class DeviceAdvertiser;

class HypervisorEngine : public QObject {
    Q_OBJECT

public:
    struct Session {
        bool bound = false;
        // 方案 §4.1：hello 带 session/uid/exp/sig；signedHello 表示签名已验过。
        bool signedHello = false;
        QString userKey;
        QString sessionId;
        QString userId;  // 只在会话内保留，不落盘、不回显
        qint64 expiresAtMs = 0;
        QString locale = QStringLiteral("zh");
    };

    explicit HypervisorEngine(QObject *parent = nullptr);
    ~HypervisorEngine() override;

    bool loadRulesFile(const QString &path, QString *error = nullptr);
    bool loadRulesJson(const QJsonObject &root, QString *error = nullptr);
    bool loadDefaultRules(QString *error = nullptr);
    // 设备假名身份（方案 §4.2）：stateDir 为空时用默认目录。
    bool configureIdentity(const QString &stateDir, QString *error = nullptr);
    bool identityReady() const { return identity_.valid(); }
    QString identitySaltPath() const { return identity_.saltPath(); }
    // 身份与 outbox 路径解耦：没有 --outbox 时也要能用 device_id 发 status。
    void setDeviceIdentity(const QString &deviceId, const QString &edgeId);
    void setServerSideOutbox(const QString &path, const QString &deviceId = {},
                             const QString &edgeId = {});
    // 系统级部署可在单元里打开：没有 sig 的 hello 一律拒绝（方案 §4.1）。
    void setRequireHelloSignature(bool required) { requireHelloSignature_ = required; }
    // 方案 §4.2：生产要求"按包内 schema 再验一次"；找不到包必须拒绝（fail-closed），
    // 而不是静默跳过。测试/无头联调可以关掉。
    void setRequireModuleSchema(bool required) { requireModuleSchema_ = required; }
    // 设备访问门控（docs/design/module-ble-transport.md §4）：宿主/测试注入的
    // 策略回调。参数依次为 subject 假名 userKey、明文 userId（无会话/夜间不知道
    // 时可能为空，只用于按用户查询审批）、module_id、module_instance；
    // 返回空串表示允许，否则返回稳定错误码（如 MODULE_ACCESS_REVOKED）。
    // 未注入策略时保持旧行为（兼容既有单测与无宿主联调）；宿主应注入后试用。
    // 记录摄取、建议生成、夜间自动建议和 db.grant 回填都按该策略过滤，且
    // 不只按 module_id：同一模块的不同 module_instance 分别判定。
    using AccessPolicy = std::function<QString(const QString &userKey, const QString &userId,
                                               int moduleId, const QString &moduleInstance)>;
    void setAccessPolicy(AccessPolicy policy) { accessPolicy_ = std::move(policy); }
    void clearAccessPolicy() { accessPolicy_ = nullptr; }
    bool hasAccessPolicy() const { return static_cast<bool>(accessPolicy_) || accessPolicyFromHost_; }
    bool requireHelloSignature() const { return requireHelloSignature_; }
    // 方案 §0.2/§8.3：群体分析（L2）默认关；只有宿主显式开启才产生/发送聚合。
    // 这里不做持久化：daemon 重启回到默认关，由宿主 hello 后重新下发。
    void setGroupAnalyticsEnabled(bool enabled);
    bool groupAnalyticsEnabled() const { return groupAnalyticsEnabled_; }
    // DB 只读直连的审计落点（JSONL）；空表示不写。
    void setAuditLogPath(const QString &path) { auditPath_ = path; }
    QString auditLogPath() const { return auditPath_; }
    // 测试/部署可覆盖 analytics.db 路径；默认 <state-dir>/analytics.db。
    void setAnalyticsPath(const QString &path);
    // 方案 §4.3 文案生成后端：可执行 + 模型目录；缺一即回规则模板。
    void setAdviceTextBackend(const QString &executable, const QString &modelDir);
    // 方案 §4.3 增强路径：trend-mlp 子进程（缺产物/运行时自动降级）。
    void setTrendModelBackend(const QString &executable, const QString &modelPath) {
        trendModel_.setBackend(executable, modelPath);
    }
    bool trendModelReady() const { return trendModel_.ready(); }
    bool adviceTextAvailable() const { return writer_.available(); }

    // 方案 §4.2：按模块包内 data_schema 复核 record（防篡改宿主）。
    // 目录布局 <dir>/<module_id>/manifest.json；目录不存在时回退通用校验。
    void setModulesDir(const QString &dir);
    QString modulesDir() const { return modulesDir_; }
    // 方案 §4.6：server-side 出端（边侧 ingest）；未配置时只留在本地 outbox。
    void setEdgeConfig(const QUrl &endpoint, const QString &caFile,
                       const QString &certFile, const QString &keyFile,
                       const QString &certificatePin = QString());
    // 方案 §4.6：优先 MQTT（TLS1.3+mTLS）；未配置 broker 时走 HTTPS endpoint。
    void setEdgeMqttConfig(const QString &host, quint16 port, const QString &topic,
                           const QString &caFile = {}, const QString &certFile = {},
                           const QString &keyFile = {},
                           const QString &certificatePin = {},
                           const QString &statusTopic = {}, const QString &cmdTopic = {},
                           const QString &ackTopic = {});
    // 方案 §4.8：网络恢复/定时器驱动 outbox 重试（内存队列 + 发送器）。
    void tickOutbox(qint64 nowMs);
    QString analyticsPath() const { return analytics_.path(); }
    int ruleCount() const { return rules_.ruleCount(); }

    QJsonObject handle(const QJsonObject &request, Session *session, qint64 nowMs);

    // 方案 §4.3/§4.8：advice.req 在文案模型可用时立即回 pending，生成完成后
    // 通过这条信号把最终 payload 推给发起连接的宿主（IPC 服务端主动帧）。
    // userKey 用于把结果送回正确的会话，不落盘、不回显。
    // 方案（夜间自动推理）：不依赖登录会话，按静默时段自动跑一轮本地推理，
    // 结果广播给所有连接（含登录页），由宿主弹通知。
    void setNightAdvice(bool enabled, int startMinute, int endMinute);
    // v2.3：夜间推理覆盖的用户数（1–5）。多于 1 时按最近登录顺序逐用户跑。
    void setNightUsers(int users);
    int nightUsers() const { return nightUsers_; }
    // v2.3：管理员可指定参与夜间推理的用户。宿主下发明文 userId，
    // 这里只用 identity_.subjectFor() 换算成假名后保存，**不落盘 userId**。
    // 传空列表表示「不指定」，回退为最近登录用户。
    void setNightUserKeys(const QStringList &userIds);
    bool nightAdviceEnabled() const { return nightEnabled_; }
    // 由 daemon 定时器每分钟调用；不在静默时段内或未到节流间隔时直接返回。
    void tickNightAdvice(qint64 nowMs);
    bool inQuietWindow(qint64 nowMs) const;
    // v2.3：建议历史迁用户库后，夜间未登录产生的建议暂存在设备库。
    // 宿主登录时取走（写用户库），再调用 clear 清空。
    QJsonObject adviceStaging(const QJsonObject &params, Session *session);
    QJsonObject clearAdviceStaging(const QJsonObject &params, Session *session);

signals:
    void adviceResultReady(const QString &userKey, const QJsonObject &message);
    // 夜间推理/设备级建议：广播给所有连接（Server 不做会话绑定校验）。
    // 夜间建议是个人健康内容：必须按 subject 定向投递，不能广播给所有连接
    // （§4.5「只允许当前登录用户 + 自己的 module_id」）。
    void adviceBroadcast(const QString &userKey, const QJsonObject &message);
    // 主线程 → worker 线程的生成请求（排队执行，daemon 主线程不阻塞）。
    void adviceGenerationRequested(const QString &requestId, const QString &userKey,
                                   const QHash<QString, AdviceTextWriter::Input> &inputs,
                                   int timeoutMs);

private slots:
    void onAdviceGenerated(const QString &requestId, const QString &userKey,
                           const QHash<QString, AdviceTextWriter::Result> &results);

public:
    // 方案 §11.4 数据质量：端内可自证的四项（批次到达率/补传完整率需边侧对账）。
    // 只统计本进程生命周期内的事件，daemon 重启清零。
    struct QualityCounters {
        qint64 accepted = 0;
        QHash<QString, qint64> rejected;   // 拒收错误码 → 次数
        qint64 rawFieldBlocked = 0;        // 含身份/原始值字段被摄入口断言拦下
        qint64 subjectsSeen = 0;           // 登记过的不同 subject 数
        qint64 subjectCollisions = 0;      // 同一 subject 前缀映射到不同 userId
    };
    const QualityCounters &qualityCounters() const { return quality_; }
    void resetQualityCounters();
    QJsonObject qualityReport() const;
    // 方案 §5.2：边通过 cmd 主题下发命令；ping 由发送器直接回 status。
    void handleEdgeCommand(const QJsonObject &command);
    // 方案 §5.9：mDNS 广播状态进 health（没装 avahi-utils 时可解释）。
    void setAdvertiser(DeviceAdvertiser *advertiser) { advertiser_ = advertiser; }
    // 方案 §5.2：status 载荷（retained），由发送器定时/上线时发布。
    QByteArray statusPayload(bool online = true);
    // status.link：wifi / ethernet / offline（按 /sys/class/net 的 operstate）。
    QString linkState() const;
    // 停机：发一次 offline retained 再断开 MQTT（systemd 停止时调用）。
    void shutdownEdge();
    // 单调校准后的当前时间：窗口/冷却用它；健康检查暴露跳变次数。
    // 实现为「启动时墙钟起点 + steady_clock 增量」，因此 ≤60 s 的 NTP 步进
    // 不会平移 5 min 窗口；>60 s 的墙钟跳变会重建基准（见 .cpp 注释）。
    qint64 currentTimeMs();
    int clockJumps() const { return clockJumps_; }

private:
    QJsonObject hello(const QJsonObject &params, Session *session, qint64 nowMs);
    QJsonObject record(const QJsonObject &params, Session *session, qint64 nowMs);
    QJsonObject advise(const QJsonObject &params, Session *session, qint64 nowMs);
    // 方案 §4.5：打开建议页时回显该 subject 的历史建议（只读聚合库里已产生的）。
    QJsonObject adviceHistory(const QJsonObject &params, Session *session);
    QJsonObject health(qint64 nowMs) const;
    QJsonObject reportNow(const QString &reason, qint64 nowMs);
    // 方案 §4.5：user-side 出端只拿脱敏趋势（mean/slope/z/n/window），
    // 不含 subject/userId/min/max 与原始值序列。
    QJsonObject features(const QJsonObject &params, Session *session, qint64 nowMs);
    // 方案 §8.3 删除权：按当前会话 subject 删除聚合贡献并重算桶。
    QJsonObject deleteAnalytics(Session *session, qint64 nowMs);
    // 方案 §8.3：宿主下发隐私开关；只有群体分析会改变 daemon 行为。
    QJsonObject setPrivacy(const QJsonObject &params, Session *session);
    // 方案 §4.8：写库失败（磁盘满）时进内存队列，1 h 超时丢弃并计数。
    bool enqueueOutbox(const QJsonObject &batch, qint64 nowMs);
    void drainMemoryOutbox(qint64 nowMs);
    // 方案 §8.3：含被删 subject 的内存批次整批丢弃（无法精确重算聚合值）。
    void dropSubjectFromMemoryOutbox(const QString &subject);
    int outboxDropped() const { return outboxDropped_; }
    qint64 lastOutboxPruneMs_ = 0;
    // 方案 §4.2：宿主下发短时只读密钥，daemon 以 mode=ro 打开并补读 7 天。
    QJsonObject dbGrant(const QJsonObject &params, Session *session, qint64 nowMs);
    void expireGrant(qint64 nowMs, const Session *session);
    // 访问策略辅助：返回空串=允许；requiredInstance 非空时只保留该实例的特征。
    QString accessError(const QString &userKey, const QString &userId, int moduleId,
                        const QString &moduleInstance) const;
    // 主机通过 IPC access.set 推送的授权表（按 userId + module_id + instance）；
    // 与 C++ 测试钩子 accessPolicy_ 二选一，callback 优先。
    QJsonObject accessSet(const QJsonObject &params, Session *session);
    FeatureSnapshot filterSnapshotForAccess(const QString &userKey, const QString &userId,
                                            const FeatureSnapshot &snapshot,
                                            const QString &requiredInstance,
                                            QString *firstError) const;
    bool openAnalytics(const QString &stateDir);
    void appendAudit(const Session &session, const QString &event, int moduleId, int rows,
                     const QString &result, qint64 nowMs);
    const DataSchema *schemaForModule(int moduleId);
    // 方案 §3.4/§4.2：一条记录是否被包内 schema 允许。
    // 实时 record 通道与只读直连补读共用同一判据，返回空串表示通过。
    QString schemaRejection(const RecordInput &input);
    static QJsonObject withAck(QJsonObject result);
    QJsonObject adviceFor(const QString &requestId, int moduleId, const QVector<AdviceItem> &items,
                          qint64 nowMs, const QString &origin = QStringLiteral("rule")) const;
    // 方案 §4.3：模型层只补趋势/统计异常，方向/安全语义仍以规则为准。
    // ruleCandidates 是规则已经给出的候选，文案阶段把它们交给文案模型重写。
    QVector<AdviceItem> modelAdvice(const FeatureSnapshot &snapshot, int moduleId, qint64 nowMs,
                                    const QVector<AdviceItem> &ruleCandidates,
                                    QHash<QString, AdviceTextWriter::Input> *deferred);
    // 规则候选为空时，让文案模型补一条低置信度领域建议（§4.3 第 3 条）。
    bool domainAdvice(const FeatureSnapshot &snapshot, int moduleId, AdviceItem *out,
                      QHash<QString, AdviceTextWriter::Input> *deferred);
    // metric（record.field）→ schema 里的 label / unit；查不到就留空。
    QPair<QString, QString> schemaLabelUnit(int moduleId, const QString &metric);

    // 方案 §4.3：文案生成跑在独立线程（同步子进程调用不占 daemon 主线程）。
    void startAdviceWorker();
    bool adviceAsyncReady() const;
    // 方案 §4.3：worker 崩溃/信号丢失时请求不能永久挂起。超过超时 + 宽限
    // 仍未收到 adviceAsyncReady 的条目由 tickOutbox 清理并回错误帧。
    // 上限防止 worker 持续异常时 QHash 无限增长。
    static constexpr int kMaxPendingAdvice = 32;
    static constexpr qint64 kPendingAdviceGraceMs = 5000;
    struct PendingAdvice {
        QString userKey;
        QString requestId;
        int moduleId = 0;
        QVector<AdviceItem> items;
        qint64 requestedAtMs = 0;
        // v2.3：本次请求下发的文案预算（毫秒）。清理超时 = 预算 + 宽限，
        // 不再用写死的 15 秒——否则设置页调到 30/60/120 秒时结果先被丢掉。
        int timeoutMs = 0;
        QString origin;
    };
    QString adviceExecutable_;
    QString adviceModelDir_;
    QThread *adviceThread_ = nullptr;
    // 文案后端是否可用：真实状态在 worker 线程的 writer 里，Engine 这份是
    // 由 availabilityChanged 同步过来的缓存（原来 health/adviceTextReady()
    // 读主线程 writer_，而那个 writer 从未配置 backend，恒为 false）。
    bool adviceTextAvailable_ = false;
    // 方案 §4.3：文案后端的**真实**执行结果，供 health 上报。
    // 原来 health 只有 adviceTextAvailable_（=可执行文件存在），UI 据此显示
    // 「端侧模型就绪 · LLM」，但后端可能每次都回退规则模板（实测缺少
    // llama-server 时 CLI 路径恒 verified=false），形成假绿。
    QString lastTextOrigin_;   // "llama" / "rule_template" / 空=还没跑过
    // 最近一次 advice.req 实际生效的文案预算（设置页下发）。health 回显它，
    // 避免用代码常量冒充运行值。
    int lastTextTimeoutMs_ = AdviceTextWriter::kDefaultTimeoutMs;
    QString lastTextReject_;   // 最近一次回退原因（backend_error / unverified / ...）
    qint64 lastTextAtMs_ = 0;
    // 文案回退次数（origin != llama）：health 用它区分「偶发回退」与「一直回退」。
    qint64 textFallbackCount_ = 0;
    AdviceAsyncWorker *adviceWorker_ = nullptr;
    QHash<QString, PendingAdvice> pendingAdvice_;
    // 夜间自动推理：静默时段 + 最近一次会话 subject（无登录时也允许本地推理）。
    // 默认开启：静默时段（23:00–07:00）内 daemon 自主推理，不依赖登录。
    bool nightEnabled_ = true;
    int nightStartMinute_ = 23 * 60;
    int nightEndMinute_ = 7 * 60;
    // v2.3：夜间覆盖用户数（1–5）。默认 1 = 只服务最近登录用户。
    int nightUsers_ = 1;
    qint64 lastNightRunMs_ = 0;
    // 按用户记录节流与去重（多用户夜间推理各算各的）。
    QHash<QString, qint64> lastNightResultMsByUser_;
    QHash<QString, QString> lastNightTextByUser_;
    QString lastUserKey_;
    // 最近登录用户假名（最近优先，最多 5 个），持久化到 state-dir/night_users.json。
    // 只存假名，不存明文 userId；重启后夜间推理仍能继续。
    QStringList nightUserKeys_;
    QString nightUsersPath() const;
    void loadNightUsers();
    void saveNightUsers();
    void rememberNightUser(const QString &userKey);

    FeatureStore store_;
    RuleEngine rules_;
    ServerSideAggregator serverSide_;
    SharedStudentAdvisor model_;
    AdviceTextWriter writer_;
    TrendModelClient trendModel_;
    DeviceIdentity identity_;
    qint64 startedAtMs_ = 0;
    // §4.1 的 hello 形态是 {session, uid, exp, sig}——sig 是协议的一部分，
    // 默认必须校验。只有显式传 --allow-unsigned-hello 才降级（调试/兼容旧宿主）。
    bool requireHelloSignature_ = true;
    bool requireModuleSchema_ = false;
    bool groupAnalyticsEnabled_ = false;
    // true 表示 k-匿名门限被 ORANGE_PI_AGG_MIN_K 调离了生产口径（调试档）。
    // health 会带 agg_k_override，避免「以为在跑生产口径」的误判。
    bool aggKOverridden_ = false;
    // 方案 §4.2「按用户/模块/过期时间限定」：只读授权必须按会话隔离。
    // 原来 readDb_ / expiresAt / backfilled 都是引擎级单值，B 的 db.grant 会
    // 直接 close 掉 A 的连接（10 用户轮换时 A 的补读被打断），过期审计还会
    // 记到当前请求的 session 上（subject 错位）。
    struct ReadGrant {
        std::unique_ptr<ReadOnlyDb> db;
        qint64 expiresAtMs = 0;
        int backfilledRows = 0;
        QString userId;
    };
    QHash<QString, std::shared_ptr<ReadGrant>> readGrants_;  // key = session userKey
    ReadGrant *grantFor(const QString &userKey) const;
    AnalyticsStore analytics_;
    OutboxSender outboxSender_;
    DeviceAdvertiser *advertiser_ = nullptr;
    qint64 grantExpiresAtMs_ = 0;
    // 方案 §4.8：时钟基准。窗口时间 = wallBaseMs_ + (monoNow - monoBaseMs_)，
    // 墙钟只用于起点与跳变检测，避免 NTP 慢校正平移窗口。
    qint64 monoBaseMs_ = 0;
    qint64 wallBaseMs_ = 0;
    int clockJumps_ = 0;
    int backfilledRows_ = 0;
    QString auditPath_;
    QString modulesDir_ = QStringLiteral("/opt/orange-pi-terminal/lib/orange-pi-terminal/modules");
    // 边的 MQTT 地址：status 报 link 时按到它的实际出口接口判定。
    QString edgeMqttHost_;
    // module_id → (manifest mtime, schema)；模块升级后 mtime 变化会重新解析。
    QHash<int, QPair<qint64, DataSchema>> schemaCache_;
    // 签名包按 <sha256>/ 布局安装，manifest 不在 <moduleId>/ 下；
    // 首次扫描找到后记住路径，避免每条 record 都扫目录。
    QHash<int, QString> schemaPaths_;
    bool analyticsRecovered_ = false;
    QVector<QPair<qint64, QJsonObject>> memoryOutbox_;
    int outboxDropped_ = 0;
    int analyticsRecoveryCount_ = 0;
    // 方案 §11.4：质量计数与 subject 碰撞检测。
    // subjectFingerprints_ 存 userId 的 SHA-256 前 8 字节（不是明文），
    // 只用于判断「同一 subject 是否对应了第二个 userId」。
    QualityCounters quality_;
    QHash<QString, QByteArray> subjectFingerprints_;
    // 方案 §8.1：出端载荷里出现身份/原始值字段即视为事故，摄入口直接拒收。
    static bool hasRawIdentityField(const QJsonObject &payload, QString *field);
    // 访问策略回调与 subject→userId 的内存映射（不落盘；会话/设置夜间用户时写入，
    // 仅用于夜间自动建议调用策略，重启后未登录时可能为空）。
    AccessPolicy accessPolicy_;
    QHash<QString, QString> userIdBySubject_;
    // access.set 授权表：userId -> {"<module_id>|<instance>"}；instance 为空表示
    // 该 module 的任意实例（仅用于兼容未登记 module_instance 的旧绑定）。
    QHash<QString, QSet<QString>> accessGrants_;
    bool accessPolicyFromHost_ = false;
    // 登记一次 subject→userId 映射，检测 64-bit 前缀碰撞。
    void registerSubject(const QString &subject, const QString &userId);
};

}  // namespace hypervisor
