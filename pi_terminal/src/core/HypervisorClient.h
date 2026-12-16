#pragma once

#include "hypervisor/HypervisorIdentity.h"
#include "hypervisor/HypervisorIpc.h"

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include <functional>

#include "core/HypervisorRequestTable.h"
#include "core/L1OutClient.h"

class FileApiBroker;
class NetworkGate;
class PrivacySettings;
class QLocalSocket;
class QProcess;
class QTimer;

namespace security {
class SessionManager;
class UserDatabase;
}

// 宿主侧的 HyperVisor 客户端：
// - 自动拉起本机 hypervisord（若 systemd socket 不存在）；
// - 登录后按 activeUserId 发 hello；
// - 把当前用户最近的 module_records 推给 HV，再拉取 advice.v1；
// - 不把数据库、密钥或 SQL 暴露给 QML。
// 方案 §4.1 把宿主侧组件写成 HypervisorBridge；实现类叫 HypervisorClient，
// 这里保留一个别名，避免读文档的人找不到对应的类。
class HypervisorClient;
using HypervisorBridge = HypervisorClient;

class HypervisorClient : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString status READ status NOTIFY stateChanged)
    Q_PROPERTY(bool connected READ connected NOTIFY stateChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY stateChanged)
    Q_PROPERTY(QString lastError READ lastError NOTIFY stateChanged)
    Q_PROPERTY(QVariantList advice READ advice NOTIFY adviceChanged)
    Q_PROPERTY(int lastModuleId READ lastModuleId NOTIFY stateChanged)
    // 方案 §0.2-12：边证书状态（到期前 30 天告警）。
    Q_PROPERTY(QVariantMap l1outCertificate READ l1outCertificate NOTIFY stateChanged)
    // 方案 §11.1：出端连续失败可观测（证书吊销/网络/服务端问题）。
    Q_PROPERTY(QVariantMap l1outStatus READ l1outStatus NOTIFY stateChanged)
    // L1-out（问边/云）是否还在飞。QML 用它决定「本地判了没有异常」时要不要
    // 立刻弹结论：云端还要 1-2 秒才回来，先弹就等于告诉用户"没建议"再被打脸。
    Q_PROPERTY(bool l1outPending READ l1outPending NOTIFY l1outPendingChanged)
    // 出端端点是否配好了（决定「云端本地 AI」这一档是否存在）。
    Q_PROPERTY(bool l1outConfigured READ l1outConfigured NOTIFY stateChanged)
    // 云端降级提示：边超时/不可用时才非空，界面据此说明这批是端本地生成的。
    Q_PROPERTY(QString cloudFallbackNotice READ cloudFallbackNotice NOTIFY stateChanged)
    // 最近一次建议的来源：local / api（方案 §4.5）。
    Q_PROPERTY(QString adviceSource READ adviceSource NOTIFY stateChanged)
    // 方案 §4.3/§4.5：建议来源三态 rule/model/llm，供助手卡片显示。
    Q_PROPERTY(QString adviceOrigin READ adviceOrigin NOTIFY stateChanged)
    // 模型层状态：就绪/head/LLM，按本地部署文件推断（daemon 的加载结果另见日志）。
    Q_PROPERTY(QString modelStatus READ modelStatus NOTIFY stateChanged)
    // 方案 §4.3：文案后端**是否真的能生成**（health.advice_text.last_origin == "llama"）。
    // modelStatus 只表示「模型文件在不在」；把两者混为一谈会让「装了模型但后端
    // 不可用」显示成「就绪 · LLM」（实测缺少 llama-server 时就是这种假绿）。
    // 本次推理是否由用户主动触发：自动云推理也会走同一条 advice.req，
    // 但它不该弹「推理中」弹窗、更不该暂停后台媒体。
    Q_PROPERTY(bool adviceRequestByUser READ adviceRequestByUser NOTIFY stateChanged)
    // daemon 侧实际生效的夜间开关/时段（advice.night 的返回值）。
    // 宿主会因「云端推理在用」把 enabled 压成 false，UI 若只显示用户偏好就会
    // 出现「开关是开的、但实际不跑」的错觉。
    Q_PROPERTY(bool nightAdviceDaemonEnabled READ nightAdviceDaemonEnabled
               NOTIFY nightAdviceSettingsChanged)
    Q_PROPERTY(bool adviceTextReady READ adviceTextReady NOTIFY healthChanged)
    Q_PROPERTY(QString adviceTextDegradedReason READ adviceTextDegradedReason
               NOTIFY healthChanged)
    // 本地文案模型档位：full（239 MB，高质量慢速）/ fast（81 MB，裁剪版快速）。
    Q_PROPERTY(QString adviceModelVariant READ adviceModelVariant WRITE setAdviceModelVariant
               NOTIFY adviceModelVariantChanged)
    // 建议页/角标（方案 §4.3/§4.5）：未读 = 未读的 watch+alert，忽略到状态变化才恢复。
    Q_PROPERTY(int adviceUnreadCount READ adviceUnreadCount NOTIFY adviceChanged)
    // 建议页是否显示 pastel 品牌图案（左栏徽章与空状态各一处）。默认显示。
    Q_PROPERTY(bool showPastelLogo READ showPastelLogo WRITE setShowPastelLogo
               NOTIFY showPastelLogoChanged)
    // ------------------------------------------------------ 云推理自动上报
    // 产品需求：边存在时默认把脱敏趋势自动上报给边做云推理，按分钟级间隔。
    // 用户在设置里可以关掉；边不可用时（未配置端点 / 通道未授权）整个选项置灰。
    Q_PROPERTY(bool cloudAdviceAuto READ cloudAdviceAuto WRITE setCloudAdviceAuto
               NOTIFY cloudAdviceAutoChanged)
    Q_PROPERTY(int cloudAdviceIntervalMin READ cloudAdviceIntervalMin
               WRITE setCloudAdviceIntervalMin NOTIFY cloudAdviceIntervalChanged)
    // 边是否可用：驱动 QML 的置灰。不可用时 reason 说明原因。
    // v2.3：建议出网的唯一授权口径。原「允许建议联网」开关已删除——
    // 它与安全页的「脱敏趋势上报」表达同一件事，却拦在不同层（前者只拦
    // 「要不要等云端」，后者才真正拦发不发），导致关掉主开关后模块页手动
    // 请求仍会出网。现在统一由下面这组条件判定，设置页据此置灰。
    Q_PROPERTY(bool adviceEgressAllowed READ adviceEgressAllowed
               NOTIFY cloudAdviceStateChanged)
    Q_PROPERTY(bool cloudAdviceAvailable READ cloudAdviceAvailable NOTIFY cloudAdviceStateChanged)
    Q_PROPERTY(QString cloudAdviceUnavailableReason READ cloudAdviceUnavailableReason
               NOTIFY cloudAdviceStateChanged)
    // 最近一次自动上报距今秒数（-1 表示还没跑过），供设置页显示「上次 N 分钟前」。
    Q_PROPERTY(int cloudAdviceLastRunAgoSec READ cloudAdviceLastRunAgoSec
               NOTIFY cloudAdviceStateChanged)
    // ------------------------------------------------------ 夜间本地推理的互斥
    // 夜间推理是「云不可用时的兜底」：边在线、用户又开着自动云推理时，
    // 夜间照样能走云，不需要再在端上跑一遍本地模型（Pi 3B 上要 15-45 s，
    // 还会和白天的手动建议抢模型子进程）。所以此时夜间开关置灰。
    Q_PROPERTY(bool nightAdviceAvailable READ nightAdviceAvailable
               NOTIFY nightAdviceStateChanged)
    Q_PROPERTY(QString nightAdviceUnavailableReason READ nightAdviceUnavailableReason
               NOTIFY nightAdviceStateChanged)
    // 早上补报：夜间推理没跑（云在用的状态）时，整晚的趋势没人管；整点报时
    // 的早上第一次触发时把 24h 窗口一并送去边/云，用户可关。
    Q_PROPERTY(bool morningCloudBatch READ morningCloudBatch WRITE setMorningCloudBatch
               NOTIFY morningCloudBatchChanged)
    // 夜间推理的语音播报，**默认关**：夜里自动跑出来的建议不该把用户吵醒。
    // 打开后按原设计走——整点报时开着就攒到早上第一次报时一起读，
    // 没开报时才即时出声。
    Q_PROPERTY(bool nightAdviceSpeech READ nightAdviceSpeech WRITE setNightAdviceSpeech
               NOTIFY nightAdviceSpeechChanged)
    // pastel 彩蛋：正常形态是「hyper 智能助手」，连点标题 5 次才露出
    // 「hyper pastel v1.0」这个身份与图案开关。状态刻意不持久化。
    Q_PROPERTY(bool pastelEggUnlocked READ pastelEggUnlocked WRITE setPastelEggUnlocked
               NOTIFY pastelEggUnlockedChanged)

    QString adviceModelVariant() const { return adviceModelVariant_; }
    void setAdviceModelVariant(const QString &variant);
    bool showPastelLogo() const { return showPastelLogo_; }
    void setShowPastelLogo(bool on);
    bool cloudAdviceAuto() const { return cloudAdviceAuto_; }
    void setCloudAdviceAuto(bool on);
    int cloudAdviceIntervalMin() const { return cloudAdviceIntervalMin_; }
    void setCloudAdviceIntervalMin(int minutes);
    bool adviceEgressAllowed() const;
    bool cloudAdviceAvailable() const;
    QString cloudAdviceUnavailableReason() const;
    int cloudAdviceLastRunAgoSec() const;
    bool nightAdviceAvailable() const;
    QString nightAdviceUnavailableReason() const;
    bool morningCloudBatch() const { return morningCloudBatch_; }
    void setMorningCloudBatch(bool on);
    bool nightAdviceSpeech() const { return nightAdviceSpeech_; }
    void setNightAdviceSpeech(bool on);
    bool pastelEggUnlocked() const { return pastelEggUnlocked_; }
    void setPastelEggUnlocked(bool on);
    void pushAdviceModelVariant();
    Q_PROPERTY(bool localInference READ localInference NOTIFY stateChanged)
    // 上一次 advice.req 的 daemon 错误码（NO_ADVICE 等）；空串表示成功或无错误。
    Q_PROPERTY(QString adviceError READ adviceError NOTIFY adviceErrorChanged)
    // daemon 里当前会话可用的指标数（features.req 缓存）；0 表示没数据可推理。
    Q_PROPERTY(int adviceFeatureCount READ adviceFeatureCount NOTIFY adviceFeatureCountChanged)
    // 方案 §4.5：历史建议（advice.history）。与 advice 分开，避免覆盖当前建议流。
    Q_PROPERTY(QVariantList adviceHistory READ adviceHistory NOTIFY adviceHistoryChanged)
    Q_PROPERTY(bool adviceHistoryLoading READ adviceHistoryLoading NOTIFY adviceHistoryChanged)
    // 历史拉取失败原因：空 = 成功或还没拉过。空态文案必须据此区分「没有历史」
    // 与「拉取失败」，否则 daemon 回 NO_SESSION 时页面会显示「还没有历史建议」。
    Q_PROPERTY(QString adviceHistoryError READ adviceHistoryError NOTIFY adviceHistoryChanged)
    // 夜间自动推理（未登录也生效）：开关 + 静默时段。
    Q_PROPERTY(QVariantList nightAdvice READ nightAdvice NOTIFY nightAdviceChanged)
    Q_PROPERTY(bool nightAdviceEnabled READ nightAdviceEnabled NOTIFY nightAdviceSettingsChanged)
    // v2.3：夜间推理覆盖用户数（1–5，最近登录优先）。
    // v2.3：管理员可指定参与夜间推理的用户（userId 列表）。
    // 空列表 = 不指定，守护进程回退为「最近登录用户」。
    Q_PROPERTY(QStringList nightUserIds READ nightUserIds WRITE setNightUserIds
               NOTIFY nightAdviceSettingsChanged)
    // 方案 §11.4/§4.3：daemon health（数据质量、模型可用性、磁盘水位、RTC）。
    Q_PROPERTY(QVariantMap health READ health NOTIFY healthChanged)

public:
    explicit HypervisorClient(QObject *parent = nullptr);
    ~HypervisorClient() override;

    void setSessionManager(security::SessionManager *session);
    void setDatabase(security::UserDatabase *database);
    void setPrivacySettings(PrivacySettings *privacy);
    void setNetworkGate(NetworkGate *gate) { gate_ = gate; }
    // 访问门控授权表提供者（docs/design/module-ble-transport.md §4）：
    // 返回当前所有有效所有者/启用管理员/已批准请求者的授权数组，元素形如
    // {user_id, module_id, instance}。hello 成功后与权限变更时以 access.set
    // 推送给 daemon；daemon 端未收到授权表时 fail-closed，不做自动建议/入库。
    void setAccessGrantsProvider(std::function<QJsonArray()> provider);
    // 权限变更后由宿主调用（DeviceBindingManager::pendingChanged 等）。
    Q_INVOKABLE void refreshAccessGrants();
    // 方案 §4.5：L1-out 出端；未配置时 completed 会回退本地。
    void setL1OutConfig(const L1OutClient::Config &config);
    void start();
    void stop();


    QString status() const { return status_; }
    bool connected() const { return connected_; }
    bool busy() const { return busy_; }
    QString lastError() const { return lastError_; }
    QVariantList advice() const { return advice_; }
    int lastModuleId() const { return lastModuleId_; }
    QVariantMap l1outCertificate() const { return l1outCert_; }
    QVariantMap l1outStatus() const { return l1outStatus_; }
    bool l1outPending() const { return l1outPending_; }
    bool l1outConfigured() const { return l1out_ && l1out_->configured(); }
    QString cloudFallbackNotice() const { return cloudFallbackNotice_; }
    // 上一次 refresh 被拒的原因（refresh 返回 false 时有效）。
    Q_INVOKABLE QString lastRefreshError() const { return lastRefreshError_; }
    // 早上补报：把整晚数据（24h 窗口）送去边/云推理。
    // hour 是当前小时（0-23），窗口与当天去重都在实现里判。
    //
    // 注意：这条声明原来在类的 private 区（Q_OBJECT 之后、public: 之前）。
    // Q_INVOKABLE 在私有区照样会被 moc 注册，但 QML 调用会报
    // "Property 'reportMorningBatch' ... is not a function" —— 早上补报因此
    // 从未真正跑通过（只有整点报时开着的设备才会踩到，默认配置下无人发现）。
    Q_INVOKABLE void reportMorningBatch(int hour);
    QString adviceSource() const { return adviceSource_; }
    QString adviceOrigin() const { return adviceOrigin_; }
    QString modelStatus() const;
    bool adviceRequestByUser() const { return adviceRequestByUser_; }
    bool nightAdviceDaemonEnabled() const { return nightAdviceDaemonEnabled_; }
    bool adviceTextReady() const;
    QString adviceTextDegradedReason() const;
    int adviceUnreadCount() const;
    bool localInference() const { return localInference_; }
    QString adviceError() const { return adviceError_; }
    int adviceFeatureCount() const { return featureMetricCount_; }
    QVariantList adviceHistory() const { return adviceHistory_; }
    bool adviceHistoryLoading() const { return adviceHistoryLoading_; }
    QString adviceHistoryError() const { return adviceHistoryError_; }
    QVariantList nightAdvice() const { return nightAdvice_; }
    bool nightAdviceEnabled() const;
    // 夜间设置：enabled + 静默时段（分钟数，允许跨零点）。
    Q_INVOKABLE QVariantMap nightAdviceSettings() const;
    Q_INVOKABLE void setNightAdviceSettings(bool enabled, int startMin, int endMin);
    QStringList nightUserIds() const { return nightUserIds_; }
    void setNightUserIds(const QStringList &ids);
    // 勾选/取消一个用户（弹层里每行的开关用）。
    Q_INVOKABLE void toggleNightUser(const QString &userId, bool selected);
    QVariantMap health() const { return health_; }
    // 用户点「提建议」：只在无网/按需时调用，HV 侧跑规则 + 本地模型。
    Q_INVOKABLE QVariantMap requestLocalAdvice(bool userInitiated = true);
    // v2.3：模块页手动出网前逐次征询同意（不记住选择）。
    // maybeRequestL1Out 需要出网时先发 cloudConsentRequested，等这里回报。
    Q_INVOKABLE void respondCloudConsent(bool allow);
    bool cloudConsentPending() const { return consentPending_; }
    // 打开建议页时回显当前用户的历史建议。
    Q_INVOKABLE QVariantMap requestAdviceHistory();
    // 方案 §11.4：拉一次 daemon health（开发者面板/诊断用）。
    Q_INVOKABLE QVariantMap refreshHealth();
    Q_INVOKABLE void markAdviceRead();
    Q_INVOKABLE void ignoreAdvice(int moduleId, const QString &ruleId, const QString &risk);
    Q_INVOKABLE bool adviceIgnored(int moduleId, const QString &ruleId, const QString &risk) const;
    // 撤销忽略（模块管理页用）：删掉 advice/ignored/<模块>/<规则> 这一条。
    Q_INVOKABLE void unignoreAdvice(int moduleId, const QString &ruleId);
    // 已忽略规则清单 [{moduleId, ruleId, risk}]，供面板的「已忽略」区展示与撤销。
    Q_INVOKABLE QVariantList ignoredAdviceRules() const;

    // windowMs 只影响 L1-out 的 features 窗口；只接受 5m/1h/24h 三档。
    // 返回 false 表示没有真正受理（未连接 / 忙 / 库未开），调用方据此结束自己的
    // loading 状态；否则调用方会永远停在 refreshing（§4.8 要求可观测的降级）。
    Q_INVOKABLE bool refresh(int moduleId, int windowMs = 300000,
                             const QString &record = QString());
    // 方案 §4.2：模块写库后实时转发一条 record（不触发建议刷新）。
    void forwardRecord(const QVariantMap &row);
    // hello 前/断连期间的实时记录先缓存，握手成功后补发（容量上限 256）。
    void flushPendingRecords();
    // 方案 §4.4：导出建议报告。File 仍走宿主代理（FileApiBroker），
    // appRoot 固定 exports，写授权 24 h；HV 不直接 open() 用户目录。
    //
    // 信号驱动：写文件改走 FileApiBroker::writeAsync，结果经
    // exportFinished(ok, pathOrError) 回来。旧实现用 FileApiBroker::requestSync
    // 在 GUI 线程里最多等满 5 s（导出 L0 时 DB 查询还在前面），点击后界面冻死。
    Q_INVOKABLE void requestExportAdvice();
    // 方案 §8.3 可携带：导出当前用户 L0（测量 + 模块记录）JSON。
    Q_INVOKABLE void requestExportL0();
    // 方案 §8.3 删除权：按当前会话 subject 删除聚合贡献（不影响其他用户）。
    // 信号驱动：删除结果经 deleteAnalyticsFinished 回来。旧同步版本用栈上
    // QEventLoop + `[&]`，超时后回调仍留在 pending_ 里 → 迟到响应写已析构栈帧。
    Q_INVOKABLE void requestDeleteMyAnalytics();
    // 方案 §4.1 report.now：手动触发一次 5 min 批次上报。
    // 信号驱动：结果经 reportNowFinished 回来；`flushed`/`written`/`pruned`
    // 与旧同步返回值字段一致，QML 迁过去不用改解析。
    Q_INVOKABLE void requestReportNow();
    // 配对拿到新证书后让 daemon 立刻重连 MQTT 并补发 status（不等 60 s 心跳）。
    Q_INVOKABLE void reconnectEdge();
    // 最近一次 requestExportL0 是否触顶（UserDatabase::exportL0 的 5000 行上限）。
    // exportFinished 只有 (ok, pathOrError)，QML 需要它区分「导出完整」与「只导了前 N 条」。
    Q_INVOKABLE bool exportTruncated() const;
    // 方案 §0.2-12：立即提交一次证书续期（结果经 l1outStatus.renewal 回填）。
    // 自动续期的触发在 setL1OutConfig() + 每日定时器，QML 这个是手动入口。
    Q_INVOKABLE QVariantMap renewL1OutCertificate();

signals:
    void stateChanged();
    // 推理进行中开关的专用信号：属性 NOTIFY 仍是 stateChanged（历史包袱），
    // 但谁来监听「推理开始/结束」必须有粒度更细的通知，否则 QML 只能用
    // onStateChanged 承担一切状态变化（会过度触发）。
    void localInferenceChanged();
    void adviceModelVariantChanged();
    void showPastelLogoChanged();
    void cloudAdviceAutoChanged();
    void cloudAdviceIntervalChanged();
    void cloudAdviceStateChanged();
    void nightAdviceStateChanged();
    void morningCloudBatchChanged();
    void nightAdviceSpeechChanged();
    void pastelEggUnlockedChanged();
    void adviceChanged();
    void l1outPendingChanged();
    void adviceHistoryChanged();
    void adviceErrorChanged();
    // daemon 确认受理（status=pending）后才发：UI 据此才打开「推理中」弹窗，
    // 避免 NO_ADVICE 这类即时拒绝时弹窗一闪而过。
    void adviceGenerationStarted();
    void adviceFeatureCountChanged();
    void nightAdviceChanged();
    void nightAdviceSettingsChanged();
    // 未登录也弹通知：daemon 的广播建议（含静默时段的自动推理结果）。
    // v2.3：带上 module_id，宿主据此把模块中文名拼进播报文本
    // （夜间推理只取「所有模块里第一条命中的规则」，不说是哪个模块等于没说）。
    void nightAdviceReady(const QString &text, const QString &risk, bool edgeReachable,
                          int moduleId);
    void healthChanged();
    // advise 请求完成（成功或 NO_ADVICE/错误）；供模块页 appAdvice 使用。
    // source：local（规则/回退）| api（L1-out 边/云模型，方案 §4.5）。
    void adviceCompleted(int moduleId, const QVariantList &items, const QString &source,
                         const QString &errorCode);
    // v2.3：模块页手动出网前的逐次征询。QML 弹窗确认后调 respondCloudConsent()。
    void cloudConsentRequested(int moduleId);
    // 方案 §4.1 report.now 的异步结果（字段与旧同步返回值一致：
    // ok / flushed / written / pruned / error）。失败含超时（error="TIMEOUT"）。
    void reportNowFinished(const QVariantMap &result);
    // 方案 §8.3 privacy.delete 的异步结果：ok / removed / error。
    void deleteAnalyticsFinished(const QVariantMap &result);
    // 方案 §4.4/§8.3 导出的异步结果：成功 pathOrError 是文件路径，失败是原因。
    // L0 是否触顶另见 exportTruncated()。
    void exportFinished(bool ok, const QString &pathOrError);

private:
    using Callback = HypervisorRequestTable::Callback;

    void syncSession();
    void ensureProcess();
    void connectSocket();
    void scheduleReconnect();
    void sendHello();
    // 方案 §4.1：hello 的 exp 是 24 h；会话内必须定期重握手，否则 24 h 后全部 NO_SESSION。
    void startHelloRefresh();
    void ensureIdentity();
    // 方案 §4.2：hello 之后把当前用户的短时只读授权交给 daemon（mode=ro 补读）。
    void sendDbGrant();
    // 访问门控授权表（access.set）：按设备实例授予自动建议/夜间建议/入库范围。
    void sendAccessGrants();
    std::function<QJsonArray()> accessGrantsProvider_;
    // 方案 §0.2/§8.3：把宿主三个隐私开关下发给 daemon。
    // 群体分析默认关；关闭时 daemon 不产生、也不发送 L2 聚合。
    void pushPrivacy();
    // 发一个 IPC 请求并返回请求 id（空串 = 一帧都没发出去：socket 不可用/编码
    // 失败，此时 callback 已同步拿到失败响应）。
    // 请求带 deadline：超时后回调以 TIMEOUT 失败，**迟到的响应整帧丢弃**。
    // 任何调用方都不得再用嵌套事件循环等回调 —— 那正是 reportNow 的 UAF 来源。
    QString sendRequest(const QString &method, const QJsonObject &params, Callback callback,
                        int timeoutMs = HypervisorRequestTable::kDefaultTimeoutMs);
    // 主动放弃一个请求（不再等它的响应）。迟到响应同样按超时处理。
    void cancelRequest(const QString &id);
    // 每秒清扫：把已超时请求的回调以 TIMEOUT 收尾，防止请求表无界增长。
    void sweepPendingRequests();
    void onReadyRead();
    void onSocketConnected();
    void onSocketDisconnected(const QString &error);
    void setStatus(const QString &status, const QString &error = {});
    void refreshNext(int generation, int index, const QVariantList &rows);
    void requestAdvice(int generation);
    void maybeRequestL1Out(int generation);
    // 方案 §4.4：把导出内容异步写进 exports 根目录；完成经 FileApiBroker::writeFinished。
    void writeExportAsync(const QString &prefix, const QJsonObject &root,
                          const QString &auditTarget, bool l0);
    // requestExportL0 的下一轮事件循环体：先让 QML 的 loading 渲染，再做 DB 查询。
    void exportL0Now();
    void onExportWriteFinished(const QString &requestId, const QJsonObject &result);
    void auditExportResult(const QString &target, bool ok);
    // 方案 §0.2-12：证书续期触发点。启动时一次 + 每 24 h 重跑（"每天最多一次"
    // 靠 QSettings l1out/last-renewal-attempt 判定，不是靠本定时器）。
    void checkCertificateRenewal();
    void scheduleDailyRenewalCheck();

    security::SessionManager *session_ = nullptr;
    security::UserDatabase *database_ = nullptr;
    QProcess *process_ = nullptr;
    QLocalSocket *socket_ = nullptr;
    QTimer *reconnectTimer_ = nullptr;
    // 方案 §4.1：分片重组与 hello 签名（device-key 与 daemon 同源）。
    hypervisor::ipc::FragmentAssembler assembler_;
    hypervisor::DeviceIdentity identity_;
    FileApiBroker *fileBroker_ = nullptr;
    L1OutClient *l1out_ = nullptr;
    PrivacySettings *privacy_ = nullptr;
    NetworkGate *gate_ = nullptr;
    QByteArray deviceKey_;
    QString lastRecord_;
    // 方案 §4.5：L1-out 出端节流（相同指标不重复、至少 5 min 一次）。
    // 方案 §4.2：daemon 可能对 record 做 schema 复核并拒绝，宿主需要看到。
    int recordFailures_ = 0;
    QString recordError_;
    qint64 lastL1OutMs_ = 0;
    QByteArray lastL1OutSignature_;
    QVariantMap l1outCert_;
    QVariantMap l1outStatus_;
    bool l1outPending_ = false;
    // 云端优先：边可用时本地结果先暂存，云端回来再决定显示哪一批。
    bool deferLocalAdvice_ = false;
    QVariantList deferredLocalAdvice_;
    QVariantList deferredLocalAdviceExtra_;
    QString cloudFallbackNotice_;
    QString lastRefreshError_;
    // 每次「提建议」递增；超时兜底定时器据此判断自己是否属于当前这次请求。
    // 原先只判 localInference_，连点两次时上一次的定时器会误杀第二次。
    int adviceRequestSeq_ = 0;
    // 方案 §4.1：断线按 1 s / 5 s / 30 s 退避，连接成功后清零。
    int reconnectAttempts_ = 0;
    QByteArray buffer_;
    // 挂起请求表：带 deadline，超时条目由 sweepPendingRequests() 摘掉并进入
    // 「迟到」集合；迟到响应在 onReadyRead() 里整帧丢弃，不会执行任何回调。
    HypervisorRequestTable pending_;
    // 每秒清扫一次；只在本对象存活期间跑，代价可忽略。
    QTimer *pendingSweepTimer_ = nullptr;
    // 方案 §4.4：异步导出请求。requestId（FileApiBroker 的）→ 落盘目标与审计点。
    struct ExportRequest {
        QString path;
        QString auditTarget;
        bool l0 = false;
        bool truncated = false;
    };
    QHash<QString, ExportRequest> exportRequests_;
    bool exportTruncated_ = false;
    // 方案 §0.2-12：每 24 h 重跑一次证书续期检查（单触发，重排自己）。
    QTimer *renewalTimer_ = nullptr;
    // 方案 §4.3：文案模型异步生成时 daemon 先回 pending，结果用主动帧回推；
    // 这里记住待匹配的 request_id。
    QString pendingAdviceRequestId_;
    void applyAdvicePayload(const QJsonObject &advice);
    // v2.3：建议历史以用户库为唯一权威。宿主在拿到建议后写库（10 分钟同规则/指标去重）。
    void persistAdviceRows(const QVariantList &rows, const QString &source);
    // 登录后把夜间暂存（advice.staging）取走写进用户库，再清空暂存。
    void persistNightStaging();
    // record 响应里带出的规则建议（设备库已停写）写进用户库。
    void persistRecordAdvice(const QJsonObject &result);
    QString socketPath_;
    QString userId_;
    QString status_ = QStringLiteral("stopped");
    QString adviceSource_ = QStringLiteral("local");
    // 本地模型档位（full/fast），QSettings 持久化并在 hello 后同步给 daemon。
    QString adviceModelVariant_ = QStringLiteral("full");
    // 品牌图案开关，QSettings 持久化（advice/showPastelLogo）。
    bool showPastelLogo_ = true;
    // 云推理自动上报：默认开启（产品需求），间隔按分钟，默认 30 min。
    bool cloudAdviceAuto_ = true;
    // 早上第一次报时后补报整晚数据（QSettings advice/cloud/morningBatch）。
    bool morningCloudBatch_ = true;
    // 夜间推理语音播报，默认关（QSettings advice/night/speech）。
    bool nightAdviceSpeech_ = false;
    // v2.3：管理员指定的夜间推理用户（明文 userId，只存本机设置）。
    // 下发给守护进程时换算成假名，由守护进程负责。
    QStringList nightUserIds_;
    // 云端失败后补跑本地文案：跳过本轮出端，避免递归请求云端。
    bool skipCloudOnce_ = false;
    // v2.3：模块页手动出网的逐次确认状态。
    bool consentPending_ = false;
    // 等待确认的那次出端的签名与指标（用户同意后原样发出）。
    QByteArray consentSignature_;
    QJsonArray consentMetrics_;
    int consentGeneration_ = -1;
    int consentModuleId_ = 0;
    // 最近一次用户主动点建议的时间：自动定时器据此跳过刚跑过的那一轮。
    qint64 lastUserInitiatedMs_ = 0;
    // 当天是否已经补报过（按本地日期去重，进程内状态即可）。
    QDate lastMorningBatchDay_;
    int cloudAdviceIntervalMin_ = 30;
    qint64 lastAutoAdviceMs_ = 0;
    QTimer *autoAdviceTimer_ = nullptr;
    void tickAutoAdvice();
    // 云推理是否真的在用：端点已配 + 通道已授权 + 个性化开着 + 用户没关 +
    // 边在线（最近一次出端没有连续失败）。
    bool cloudAdviceInUse() const;
    bool edgeOnline() const;        // 给界面：真的成功过一次才算在线
    bool edgeProbablyOnline() const;  // 给调度：没失败过就允许试一次
    // pastel 彩蛋解锁状态，默认关闭，不持久化。
    bool pastelEggUnlocked_ = false;
    QString adviceOrigin_ = QStringLiteral("rule");
    QString lastError_;
    QVariantList advice_;
    QVariantList adviceHistory_;
    QVariantList nightAdvice_;
    QString adviceError_;
    int featureMetricCount_ = -1;   // -1 = 未知
    void refreshFeatureCount();
    void pushNightAdvice();
    bool adviceHistoryLoading_ = false;
    QString adviceHistoryError_;
    bool adviceRequestByUser_ = true;
    // 同一次推理里本地结果已经发过 adviceCompleted：云端改写回来只更新界面，
    // 不再发第二个「完成」事件（否则会连着播两遍语音）。
    bool adviceCompletedEmitted_ = false;
    // 上一次下发给 daemon 的「云端是否在用」快照，用于状态翻转时重推夜间开关。
    bool lastCloudInUseSent_ = false;
    bool nightAdviceDaemonEnabled_ = false;
    QVariantMap health_;
    bool started_ = false;
    QTimer *helloRefreshTimer_ = nullptr;
    // 边状态（health.outbox_mqtt）在界面上要可见：就绪后每 30 s 拉一次。
    QTimer *healthTimer_ = nullptr;
    QTimer *dbGrantRestoreTimer_ = nullptr;
    QVector<QJsonObject> pendingRecords_;
    bool localInference_ = false;
    bool stopping_ = false;
    bool connected_ = false;
    bool helloDone_ = false;
    bool busy_ = false;
    int lastModuleId_ = 83;
    int generation_ = 0;
    int lastWindowMs_ = 300000;
};

Q_DECLARE_METATYPE(HypervisorClient *)
