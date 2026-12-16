#pragma once

#include <QObject>

#include <functional>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QElapsedTimer>

#include "core/DataSchema.h"
#include "security/ModuleUseGate.h"

namespace security {
class UserDatabase;
class SessionManager;
class DeviceBindingManager;
}

// 模块 QML 的用户数据接口（报告 §6.1 / §12.2）。
//
// 这是模块页面访问**当前登录用户数据**的唯一入口。设计约束来自报告：
//   - "worker/QML 不持有 DB 文件、key 或任意 SQL"
//   - "数据只写当前用户本机库"
//   - "当前用户在任务开始时绑定；切换用户不会串档"
//
// 因此本类给的是一组**语义化接口**，不是 SQL 也不是表句柄：
//   sensor.*     传感器样本的写入与查询
//   history.*    按时间窗聚合的曲线数据
//   readings.*   读数（血压等）的写入与查询
//   kv.*         模块自己的小状态（界面偏好、上次选择等）
//
// 作用域（moduleId + instance + 当前用户）由宿主编死，QML 无法越权。
// 未登录或库未打开时所有写操作失败关闭，读操作返回空。
class ModuleDataApi : public QObject
{
    Q_OBJECT
    Q_PROPERTY(int moduleId READ moduleId CONSTANT)
    Q_PROPERTY(QString scope READ scope CONSTANT)
    Q_PROPERTY(bool ready READ ready NOTIFY readyChanged)
    Q_PROPERTY(bool schemaReady READ schemaReady NOTIFY schemaChanged)
    Q_PROPERTY(QString lastError READ lastError NOTIFY lastErrorChanged)

public:
    ModuleDataApi(int moduleId, QString instance, QObject *parent = nullptr);

    // 由宿主在登录/切用户/会话重建时更新。nullptr = 未登录。
    void setDatabase(security::UserDatabase *database);
    void setSessionManager(security::SessionManager *session);
    // 访问门控上下文（docs/design/module-ble-transport.md §4）：未注入设备绑定
    // 管理器或 deviceUid 时一律拒绝（mtcli 等无批准上下文的调用方 fail-closed）。
    void setDeviceBinding(security::DeviceBindingManager *binding);
    void setDeviceUid(const QString &deviceUid);
    security::ModuleUseGate::Decision accessDecision(
        security::ModuleUseGate::Purpose purpose = security::ModuleUseGate::Purpose::Foreground) const;
    void setInstance(const QString &instance);
    // Manifest data_schema for this module; missing = legacy module.
    void setDataSchema(const DataSchema &schema);
    // 用户设置的天数；0 = 永久。只在 pruneRecords 时使用。
    void setRetentionDays(int days) { retentionDays_ = days; }

    int moduleId() const { return moduleId_; }
    QString scope() const;
    bool ready() const;
    bool schemaReady() const { return schema_.isValid(); }
    QString lastError() const { return lastError_; }

    // ---- 传感器样本 ----
    // sample 是模块 schema 的字段字典（temperature_c / humidity_rh / ...）。
    // 缺失字段按 null 写入，不用 0 伪造。
    // Validate a record against the manifest schema without writing.
    // Empty string = valid; otherwise a stable SCHEMA_* code (optionally :field).
    Q_INVOKABLE QString validateRecord(const QString &record, const QVariantMap &fields) const;

    // v3 API（P1）：只能写 data_schema 声明过的 record。
    // 返回 {ok:true,id} 或 {ok:false,error}；metadata 键 source/recorded_at/valid
    // 不进入 payload，避免和模块字段混淆。
    Q_INVOKABLE QVariantMap append(const QString &record, const QVariantMap &fields);
    // 批量写入（≤64 条/批，原子）：任一条校验失败则整批不写。
    // 文档 §3.4：recorded_at 由模块给（缺省用宿主接收时间），必须落在
    // [now-365d, now+5min]；越界拒绝 SCHEMA_TIMESTAMP_OUT_OF_RANGE（A-6：
    // 未来时间会让 retention_days 永远算不到）。
    Q_INVOKABLE QVariantMap appendBatch(const QString &record, const QVariantList &rows);
    // 调试用：往当前 record 里注入 count 条「过去 5 分钟内的递增样本」。
    // 存在的意义是让「建议链路 / 遥测上报」可以在没有真实传感器时序的情况下
    // 被端到端验证——否则只能干等 3 分钟才攒够 min_samples。
    // 返回 {ok, inserted, first_id, last_id}；只在开发者开关打开时可调用。
    Q_INVOKABLE QVariantMap injectTestSamples(const QString &record, int count = 12);
    // options: {from,to,limit}；返回扁平字段行 + id/record/recorded_at/received_at/source/valid。
    Q_INVOKABLE QVariantList query(const QString &record, const QVariantMap &options = {}) const;
    // options: {spanMs,stepMs}；返回 [{t,n,mean,min,max}]，空桶省略。
    // 文档 §3.5：spanMs ≤ 365 天、stepMs ≥ 1000、桶数 ≤ 10000（超限自动放大 step）；
    // 参数非法时返回空列表并置 lastError=INVALID_ARGUMENT[:字段]。
    // 文档 §3.3：valid=false 的行不进聚合（异常读数不能污染曲线）。
    Q_INVOKABLE QVariantList series(const QString &record, const QString &field,
                                    const QVariantMap &options = {}) const;
    // 按 schema 的 retention_days 与用户设置取更短者清理；返回删除行数。
    // 文档 §3.5：QML 表面只有 append/query/series/setValue 等数据接口，
    // pruneRecords 是宿主的保留期维护，不再暴露给模块页（第 6 条 P2：
    // 模块页可 Q_INVOKABLE 触发会误删自己的历史数据）。
    // 因此去掉 Q_INVOKABLE，仅保留 C++ 可见性给 TerminalApplication 调用。
    int pruneRecords(int userRetentionDays);
    // 方案 §4.3：模块页也可以触发一次按需建议（等同助手卡片的「提建议」）。
    Q_INVOKABLE QVariantMap requestAdvice();
    Q_INVOKABLE QStringList records() const { return schema_.recordNames(); }

    Q_INVOKABLE bool appendSample(const QVariantMap &sample);
    // 最近 N 条；每条含 received_at / source / valid 与各字段。
    Q_INVOKABLE QVariantList recentSamples(int limit = 50) const;

    // ---- 时间窗聚合 ----
    // 返回 [{t, sum, low, high, count}]，用于画曲线。
    Q_INVOKABLE QVariantList historySeries(qint64 spanMs, qint64 stepMs) const;

    // ---- 测量（血压等，多指标一次测量）----
    // measurement 形如 {systolic, diastolic, pulse, unit, source, device_model}。
    // 缺失指标不写 0；全部缺失则拒绝。
    Q_INVOKABLE bool appendMeasurement(const QVariantMap &measurement);
    Q_INVOKABLE QVariantList recentMeasurements(int limit = 50) const;

    // ---- 单值读数（兼容旧接口）----
    Q_INVOKABLE bool appendReading(const QVariantMap &reading);
    Q_INVOKABLE QVariantList recentReadings(int limit = 50) const;

    // ---- 模块私有键值 ----
    Q_INVOKABLE bool setValue(const QString &key, const QVariant &value);
    Q_INVOKABLE QVariant value(const QString &key, const QVariant &fallback = QVariant()) const;
    Q_INVOKABLE bool removeValue(const QString &key);
    // 只返回 data_schema.kv_keys 声明内的键（A-10）：schema 收缩后库里
    // 残留的历史键 value()/removeValue() 已不可访问，这里同样不可见。
    Q_INVOKABLE QStringList keys() const;

signals:
    void adviceRequested();
    void readyChanged();
    void schemaChanged();
    // append/query 失败时的最近错误码（QML 也可读 append 的返回对象）。
    void lastErrorChanged();
    // 任何写入成功后发出，模块页据此刷新自己的视图。
    void dataChanged();

public:
    // 方案 §4.2：实时 record 由宿主经 IPC 转发；写库成功后回调，
    // 由 TerminalApplication 接到 HypervisorClient::forwardRecord。
    using RecordSink = std::function<void(const QVariantMap &)>;
    void setRecordSink(RecordSink sink) { recordSink_ = std::move(sink); }

public:
    // 方案 §3.3：限流按 module_id 共享（同模块多实例共用 100 条/秒）。
    // 测试用：清空进程级计数。
    static void resetRateLimitsForTest();

private:
    static bool keyIsValid(const QString &key);
    // 第 9 条（P3）：错误处理唯一出口 —— 设置 lastError_ 并 emit lastErrorChanged()。
    // 之前 append 早退不设 lastError_、query 的 const_cast 写了却不发信号，
    // 于是 QML 绑定 lastError 时看到的是上一条错误。这里统一。
    // const：只读接口（query/series/value）也必须能把错误暴露给 QML；
    // 错误码是诊断元数据，不算逻辑状态，所以 lastError_ 声明为 mutable。
    void fail(const QString &code) const;
    // 读/前台入口用默认 Foreground；后台采集写入用 Background（锁屏时已批准
    // 用户继续采集，其余身份仍拒）。访问被拒时由 checkAccess 置稳定错误码。
    bool checkReady(security::ModuleUseGate::Purpose purpose =
                        security::ModuleUseGate::Purpose::Foreground) const;
    bool checkAccess(security::ModuleUseGate::Purpose purpose) const;
    bool writesBlocked() const;
    bool allowWrite(int count = 1);
    // enforceLegacyFields 只给 appendSample/appendMeasurement/appendReading 这三个
    // 固定 record 名的旧入口用。v3 的 append/appendBatch 必须只走 data_schema
    // 校验，否则模块沿用文档里的内置 record 名时会被旧三表的固定列拦住。
    bool appendRaw(const QString &record, const QString &kind, int schemaVersion,
                   int retentionDays, const QVariantMap &fields, const QString &source,
                   qint64 recordedAt, bool valid, qint64 *idOut = nullptr,
                   bool enforceLegacyFields = false);

    security::UserDatabase *database_ = nullptr;
    security::SessionManager *session_ = nullptr;
    security::ModuleUseGate gate_;
    QString deviceUid_;
    int moduleId_ = 0;
    QString instance_;
    DataSchema schema_;
    int retentionDays_ = 0;
    // mutable：见 fail() 的说明（const 只读接口也要能报错）。
    mutable QString lastError_;
    RecordSink recordSink_;
};
