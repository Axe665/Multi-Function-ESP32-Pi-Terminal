#include "core/ModuleDataApi.h"

#include <QHash>

#include "security/UserDatabase.h"
#include "security/SessionManager.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>

namespace {

// 方案 §3.4：旧方法（appendSample/appendMeasurement/appendReading）没有包内
// schema 可依，按内置 legacy 字段表校验；8 KiB 上限与 DataSchema 保持一致。
QStringList legacyFieldsFor(const QString &record)
{
    if (record == QLatin1String("sample.environment"))
        return {QStringLiteral("temperature_c"), QStringLiteral("humidity_rh"),
                QStringLiteral("pressure_hpa"), QStringLiteral("light_lux"),
                QStringLiteral("battery_v"), QStringLiteral("battery_pct")};
    if (record == QLatin1String("measurement.blood_pressure"))
        return {QStringLiteral("systolic"), QStringLiteral("diastolic"),
                QStringLiteral("pulse"), QStringLiteral("unit"),
                QStringLiteral("device_model"), QStringLiteral("measured_at")};
    if (record == QLatin1String("reading.generic"))
        return {QStringLiteral("metric"), QStringLiteral("value"), QStringLiteral("unit"),
                QStringLiteral("device_model"), QStringLiteral("measured_at")};
    return {};
}
constexpr int kMaxLegacyPayloadBytes = 8192;

// 文档 §3.3：kv 值 ≤ 64 KiB、键长 ≤ 64（键长由 keyIsValid 管）。
// 超限必须在 API 层就给出明确错误码，不能只返回 false ——
// 模块无法区分「键未声明」「值太大」「库未就绪」，只能猜。
constexpr int kMaxKvValueBytes = 64 * 1024;

// 文档 §3.5 / §3.3 的 series 边界：
//   - spanMs ≤ 365 天：超过会让 now - spanMs 溢出 qint64（spanMs=LLONG_MAX 直接 UB 级错误）；
//   - stepMs 下限 1 秒：stepMs=1 时 1 天窗口要造 8640 万个桶；
//   - 桶数上限 10000：超了自动放大 step（模块页「7 天 + 1 分钟」= 10080 桶，不该直接失败）。
constexpr qint64 kMaxSeriesSpanMs = 365LL * 24 * 60 * 60 * 1000;
constexpr qint64 kMinSeriesStepMs = 1000;
constexpr qint64 kMaxSeriesBuckets = 10000;

// A-6：recorded_at 允许范围。太远的过去会在下次 prune 时立刻删除；未来时间
// 会让 retention_days 永远算不到（数据留存被模块绕过）。文档 §3.4 的
// recorded_at 是「模块给的测量时间」，5 分钟足够覆盖时钟漂移。
constexpr qint64 kMaxRecordAgeMs = 365LL * 24 * 60 * 60 * 1000;
constexpr qint64 kMaxRecordFutureMs = 5LL * 60 * 1000;

bool timestampInRange(qint64 recordedAt, qint64 now)
{
    return recordedAt >= now - kMaxRecordAgeMs && recordedAt <= now + kMaxRecordFutureMs;
}

// 文档 §3.2 / UserDatabase.cpp 的建表注释：source 是**宿主元数据**。
// 第 5 条（P2）：模块自填 source 可伪造来源（例如把手工录入标成 device.auto），
// 因此改由宿主按调用路径赋固定值，模块传入的 source 一律丢弃。
//   v3 写接口（append/appendBatch） -> module.append
//   legacy 写接口（appendSample 等）-> module.legacy
const QString &hostSourceV3()
{
    static const QString value = QStringLiteral("module.append");
    return value;
}
const QString &hostSourceLegacy()
{
    static const QString value = QStringLiteral("module.legacy");
    return value;
}

QString sourceName(security::SampleSource source) {
    switch (source) {
    case security::SampleSource::DeviceAuto: return QStringLiteral("device.auto");
    case security::SampleSource::DeviceManual: return QStringLiteral("device.manual");
    case security::SampleSource::UserEntry: return QStringLiteral("user.entry");
    case security::SampleSource::Unknown: break;
    }
    return QStringLiteral("unknown");
}

}  // namespace

ModuleDataApi::ModuleDataApi(int moduleId, QString instance, QObject *parent)
    : QObject(parent), moduleId_(moduleId), instance_(std::move(instance)) {}

void ModuleDataApi::setDatabase(security::UserDatabase *database) {
    if (database_ == database) return;
    database_ = database;
    emit readyChanged();
}

void ModuleDataApi::setSessionManager(security::SessionManager *session) {
    if (session_ == session) return;
    if (session_) disconnect(session_, nullptr, this, nullptr);
    session_ = session;
    gate_.setSessionManager(session);
    if (session_) {
        connect(session_, &security::SessionManager::lockStateChanged,
                this, &ModuleDataApi::readyChanged, Qt::UniqueConnection);
        connect(session_, &security::SessionManager::changed,
                this, &ModuleDataApi::readyChanged, Qt::UniqueConnection);
    }
    emit readyChanged();
}

void ModuleDataApi::setDeviceBinding(security::DeviceBindingManager *binding) {
    if (security::DeviceBindingManager *previous = gate_.deviceBinding()) {
        if (previous != binding) disconnect(previous, nullptr, this, nullptr);
    }
    gate_.setDeviceBinding(binding);
    if (binding) {
        // 审批通过/撤销/管理员变化都会发 pendingChanged：ready 是门控结果，
        // 必须立刻通知 QML 重新求值，不能只在登录或切库时刷新（与 ModuleAdviceApi 一致）。
        connect(binding, &security::DeviceBindingManager::pendingChanged, this,
                &ModuleDataApi::readyChanged, Qt::UniqueConnection);
    }
    emit readyChanged();
}

void ModuleDataApi::setDeviceUid(const QString &deviceUid) {
    if (deviceUid_ == deviceUid) return;
    deviceUid_ = deviceUid;
    emit readyChanged();
}

security::ModuleUseGate::Decision ModuleDataApi::accessDecision(
    security::ModuleUseGate::Purpose purpose) const
{
    // 旧调用方没有 deviceUid/绑定管理器：默认拒绝（不能因为没有上下文就放行）。
    return gate_.check(deviceUid_, moduleId_, instance_, purpose);
}

bool ModuleDataApi::checkAccess(security::ModuleUseGate::Purpose purpose) const {
    const security::ModuleUseGate::Decision decision = accessDecision(purpose);
    if (decision.allowed()) return true;
    const QString code = decision.errorCode.isEmpty()
        ? QStringLiteral("MODULE_ACCESS_UNBOUND") : decision.errorCode;
    fail(code);
    return false;
}

void ModuleDataApi::setInstance(const QString &instance) {
    if (instance_ == instance) return;
    instance_ = instance;
    emit readyChanged();
}

void ModuleDataApi::setDataSchema(const DataSchema &schema)
{
    schema_ = schema;
    emit schemaChanged();
}

void ModuleDataApi::fail(const QString &code) const
{
    // 第 9 条（P3）：设 lastError_ 与 emit 必须成对出现，否则 QML 的
    // lastError 绑定会一直停在上一条错误上（读接口尤其明显）。
    // 错误码格式统一为 CODE[:detail]，与 DataSchema 的
    // SCHEMA_UNKNOWN_FIELD:<field> 一致（空格会让日志/断言split失败）。
    lastError_ = code;
    // 信号在 Qt 里不是 const 成员；这里只发通知、不改逻辑状态，
    // 因此用 const_cast 让 const 只读接口也能报错。
    emit const_cast<ModuleDataApi *>(this)->lastErrorChanged();
}

QString ModuleDataApi::validateRecord(const QString &record, const QVariantMap &fields) const
{
    return schema_.validateRecord(record, QJsonObject::fromVariantMap(fields));
}

namespace {
struct RateWindow {
    // -1 表示未开始；用 0 作哨兵会在 elapsed()==0 时每次重置计数。
    qint64 startMs = -1;
    int count = 0;
};
QHash<int, RateWindow> &rateWindows()
{
    static QHash<int, RateWindow> table;
    return table;
}
QElapsedTimer &rateClock()
{
    static QElapsedTimer clock;
    return clock;
}
qint64 rateWindowMs()
{
    bool ok = false;
    const qint64 value = qgetenv("ORPI_RATE_WINDOW_MS").toLongLong(&ok);
    return ok && value > 0 ? value : 1000;
}
}  // namespace

void ModuleDataApi::resetRateLimitsForTest()
{
    rateWindows().clear();
    rateClock().invalidate();
}

bool ModuleDataApi::allowWrite(int count)
{
    if (count <= 0) return false;
    if (!rateClock().isValid()) rateClock().start();
    const qint64 now = rateClock().elapsed();
    RateWindow &window = rateWindows()[moduleId_];
    if (window.startMs < 0 || now - window.startMs >= rateWindowMs()) {
        window.startMs = now;
        window.count = 0;
    }
    if (window.count + count > 100) {
        fail(QStringLiteral("RATE_LIMITED"));
        return false;
    }
    window.count += count;
    return true;
}

bool ModuleDataApi::appendRaw(const QString &record, const QString &kind, int schemaVersion,
                              int retentionDays, const QVariantMap &fields,
                              const QString &source, qint64 recordedAt, bool valid,
                              qint64 *idOut, bool enforceLegacyFields)
{
    if (!checkReady(security::ModuleUseGate::Purpose::Background)) return false;
    if (instance_.isEmpty()) {
        fail(QStringLiteral("NOT_READY"));
        return false;
    }
    if (writesBlocked()) {
        fail(QStringLiteral("BUSY_BACKUP"));
        return false;
    }
    // 方案 §8.4：磁盘水位保护；低于阈值时明确返回 STORAGE_LOW。
    if (database_ && database_->storageLow()) {
        fail(QStringLiteral("STORAGE_LOW"));
        return false;
    }
    // A-6：recorded_at 越界（太旧/未来）会让 retention 失效。范围检查放在
    // 限流之前 —— 非法时间不消耗写入配额。
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 recorded = recordedAt > 0 ? recordedAt : now;
    if (!timestampInRange(recorded, now)) {
        fail(QStringLiteral("SCHEMA_TIMESTAMP_OUT_OF_RANGE"));
        return false;
    }
    if (!allowWrite()) return false;

    // 方案 §3.3/§3.4：旧 API 也必须过字段白名单与 8 KiB 上限，
    // 之前 appendSample 等直接 appendRaw，schema 校验被整体绕开。
    //
    // 反过来，v3 的 append()/appendBatch() 不能再套这张表：它们已经过了
    // data_schema 的 validateRecord，而 legacyFieldsFor() 是按 record 名字
    // （sample.environment / measurement.blood_pressure / reading.generic）
    // 匹配的 —— 模块只要沿用这些文档内置名，就会被固定列拦住，
    // 契约示例里的 spo2 会直接报 SCHEMA_UNKNOWN_FIELD。
    const QStringList legacyFields =
        enforceLegacyFields ? legacyFieldsFor(record) : QStringList{};
    if (!legacyFields.isEmpty()) {
        for (auto it = fields.begin(); it != fields.end(); ++it) {
            if (!legacyFields.contains(it.key())) {
                // 第 9 条：错误码统一 CODE[:detail]，不再带空格
                // （DataSchema 自己的格式是 SCHEMA_UNKNOWN_FIELD:<field>）。
                fail(QStringLiteral("SCHEMA_UNKNOWN_FIELD:") + it.key());
                return false;
            }
        }
        const QByteArray encoded =
            QJsonDocument(QJsonObject::fromVariantMap(fields)).toJson(QJsonDocument::Compact);
        if (encoded.size() > kMaxLegacyPayloadBytes) {
            fail(QStringLiteral("SCHEMA_RECORD_TOO_LARGE"));
            return false;
        }
    }

    qint64 id = 0;
    if (!database_->appendModuleRecord(moduleId_, instance_, record, kind, schemaVersion,
                                       retentionDays, recorded, now, source,
                                       QJsonObject::fromVariantMap(fields), valid, &id)) {
        fail(QStringLiteral("STORAGE_UNAVAILABLE"));
        return false;
    }
    if (idOut) *idOut = id;
    lastError_.clear();
    emit lastErrorChanged();
    emit dataChanged();
    // 方案 §4.2：写库成功后立即把这条 record 交给宿主转发给 HyperVisor，
    // 不再等 appAdvice/refresh 才把 7 天历史批量重放。
    // 方案 §4.2：无效记录不进特征/建议，和 refresh() 的 valid 过滤保持一致。
    if (recordSink_ && valid) {
        QVariantMap row;
        row.insert(QStringLiteral("record"), record);
        row.insert(QStringLiteral("moduleId"), moduleId_);
        row.insert(QStringLiteral("instance"), instance_);
        row.insert(QStringLiteral("ts"), recorded);
        row.insert(QStringLiteral("source"), source);
        row.insert(QStringLiteral("kind"), kind);
        row.insert(QStringLiteral("schemaVersion"), schemaVersion);
        row.insert(QStringLiteral("payload"), fields);
        recordSink_(row);
    }
    return true;
}

QVariantMap ModuleDataApi::append(const QString &record, const QVariantMap &fields)
{
    // 第 9 条：早退也必须置 lastError_ 并通知，否则 QML 只看到上一条错误。
    if (!checkReady(security::ModuleUseGate::Purpose::Background)) {
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    }
    if (!schema_.isValid()) {
        fail(QStringLiteral("SCHEMA_UNAVAILABLE"));
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    }
    const auto definition = schema_.record(record);
    if (!definition) {
        fail(QStringLiteral("SCHEMA_UNKNOWN_RECORD"));
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    }

    QVariantMap data = fields;
    const QString source = hostSourceV3();
    const bool valid = data.contains(QStringLiteral("valid"))
        ? data.take(QStringLiteral("valid")).toBool() : true;
    qint64 recordedAt = data.contains(QStringLiteral("recorded_at"))
        ? data.take(QStringLiteral("recorded_at")).toLongLong() : 0;
    data.remove(QStringLiteral("invalid_reason"));
    // 第 5 条：source 由宿主赋值后，模块传的 source 不能再原样当元数据用。
    // 但若 data_schema 显式声明了 source 字段，它就是业务字段（受类型/范围校验），
    // 保留在 payload 里；没声明则丢弃，避免被当成「声明外字段」整条拒绝。
    if (!definition->fields.contains(QStringLiteral("source")))
        data.remove(QStringLiteral("source"));

    const QJsonObject payload = QJsonObject::fromVariantMap(data);
    const QString validation = schema_.validateRecord(record, payload);
    if (!validation.isEmpty()) {
        fail(validation);
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), validation}};
    }
    if (recordedAt <= 0 && data.contains(QStringLiteral("measured_at")))
        recordedAt = data.value(QStringLiteral("measured_at")).toLongLong();

    qint64 id = 0;
    if (!appendRaw(record, definition->kind, schema_.version(), definition->retentionDays,
                   data, source, recordedAt, valid, &id)) {
        qWarning("module data append FAILED record=%s error=%s",
                 qPrintable(record), qPrintable(lastError_));
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    }
    // 入库是「建议链路有没有数据」的唯一判据：不打印的话，页面上「暂无建议」
    // 没法区分「没写进去」和「写进去了但规则没命中」。
    qInfo("module data append ok record=%s id=%lld source=%s",
          qPrintable(record), static_cast<long long>(id), qPrintable(source));
    return {{QStringLiteral("ok"), true}, {QStringLiteral("id"), id}};
}

QVariantMap ModuleDataApi::injectTestSamples(const QString &record, int count)
{
    // 只允许在开发者开关下注入：这是造假数据的口子，不能默认可达。
    if (qEnvironmentVariableIntValue("ORANGE_PI_ALLOW_SAMPLE_INJECT") != 1) {
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("NOT_ALLOWED")}};
    }
    if (count < 1) count = 1;
    if (count > 200) count = 200;
    const auto definition = schema_.record(record);
    if (!definition) {
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("SCHEMA_UNKNOWN_RECORD")}};
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    // 均匀铺在过去 4 分钟内：既落在 5 分钟窗口里，又留出 1 分钟余量避免边界抖动。
    const qint64 spanMs = 4LL * 60 * 1000;
    int inserted = 0;
    qint64 firstId = 0, lastId = 0;
    for (int i = 0; i < count; ++i) {
        const qint64 at = now - spanMs + (spanMs * i) / qMax(1, count - 1);
        QVariantMap fields;
        // 按 schema 给每个字段一个合理值：数值字段取基础值 + 轻微上行趋势，
        // 让 slope/规则都有东西可看；bool 给 true，string 给固定标记。
        double seq = double(i);
        for (auto it = definition->fields.constBegin(); it != definition->fields.constEnd(); ++it) {
            const QString type = it.value().type;
            const QString name = it.key();
            if (type == QLatin1String("bool")) {
                fields.insert(name, true);
            } else if (type == QLatin1String("int") || type == QLatin1String("number")
                       || type == QLatin1String("double") || type == QLatin1String("float")) {
                double base = 1.0 + seq;      // 默认呈上升趋势，够触发 slope 类规则
                if (name.contains(QLatin1String("temperature"), Qt::CaseInsensitive)) base = 24.0 + seq * 0.8;
                else if (name.contains(QLatin1String("humidity"), Qt::CaseInsensitive)) base = 60.0 - seq * 1.5;
                else if (name.contains(QLatin1String("light"), Qt::CaseInsensitive)) base = 300.0 + seq * 10.0;
                else if (name.contains(QLatin1String("pressure"), Qt::CaseInsensitive)) base = 1013.0 + seq * 0.2;
                else if (name.contains(QLatin1String("systolic"), Qt::CaseInsensitive)) base = 128.0 + seq * 2.0;
                else if (name.contains(QLatin1String("diastolic"), Qt::CaseInsensitive)) base = 82.0 + seq * 1.2;
                else if (name.contains(QLatin1String("pulse"), Qt::CaseInsensitive)) base = 72.0 + seq;
                else if (name.contains(QLatin1String("changes"), Qt::CaseInsensitive)) base = 1.0 + seq;
                else if (name.contains(QLatin1String("battery"), Qt::CaseInsensitive)) base = 88.0;
                fields.insert(name, type == QLatin1String("int") ? QVariant(int(base)) : QVariant(base));
            } else {
                fields.insert(name, QStringLiteral("injected"));
            }
        }
        fields.insert(QStringLiteral("recorded_at"), double(at));
        const QVariantMap result = append(record, fields);
        if (!result.value(QStringLiteral("ok")).toBool()) {
            return {{QStringLiteral("ok"), false},
                    {QStringLiteral("error"), result.value(QStringLiteral("error"))},
                    {QStringLiteral("inserted"), inserted}};
        }
        const qint64 id = result.value(QStringLiteral("id")).toLongLong();
        if (i == 0) firstId = id;
        lastId = id;
        ++inserted;
    }
    qInfo("module data inject: record=%s inserted=%d", qPrintable(record), inserted);
    return {{QStringLiteral("ok"), true},
            {QStringLiteral("inserted"), inserted},
            {QStringLiteral("first_id"), firstId},
            {QStringLiteral("last_id"), lastId}};
}

QVariantMap ModuleDataApi::appendBatch(const QString &record, const QVariantList &rows)
{
    if (!checkReady(security::ModuleUseGate::Purpose::Background)) {
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    }
    if (!schema_.isValid()) {
        fail(QStringLiteral("SCHEMA_UNAVAILABLE"));
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    }
    const auto definition = schema_.record(record);
    if (!definition) {
        fail(QStringLiteral("SCHEMA_UNKNOWN_RECORD"));
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    }
    if (rows.isEmpty() || rows.size() > 64) {
        fail(QStringLiteral("BATCH_LIMIT"));
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    }
    if (writesBlocked()) {
        fail(QStringLiteral("BUSY_BACKUP"));
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    }
    // 方案 §8.4：批量写入也要走磁盘水位保护（单条路径已有）。
    if (database_ && database_->storageLow()) {
        fail(QStringLiteral("STORAGE_LOW"));
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    }
    if (!allowWrite(rows.size())) {
        // allowWrite 内部已通过 fail() 置 RATE_LIMITED。
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    }

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QVector<security::UserDatabase::ModuleRecord> records;
    records.reserve(rows.size());
    for (int index = 0; index < rows.size(); ++index) {
        const QVariantMap input = rows.at(index).toMap();
        QVariantMap data = input;
        // 第 5 条：整批都用宿主赋的来源，模块每行自填的 source 不再进库。
        const QString source = hostSourceV3();
        const bool valid = data.contains(QStringLiteral("valid"))
            ? data.take(QStringLiteral("valid")).toBool() : true;
        qint64 recordedAt = data.contains(QStringLiteral("recorded_at"))
            ? data.take(QStringLiteral("recorded_at")).toLongLong() : 0;
        data.remove(QStringLiteral("invalid_reason"));
        if (!definition->fields.contains(QStringLiteral("source")))
            data.remove(QStringLiteral("source"));
        const QJsonObject payload = QJsonObject::fromVariantMap(data);
        const QString validation = schema_.validateRecord(record, payload);
        if (!validation.isEmpty()) {
            fail(QStringLiteral("BATCH_ITEM_%1:%2").arg(index).arg(validation));
            return {{QStringLiteral("ok"), false},
                    {QStringLiteral("error"), lastError_},
                    {QStringLiteral("index"), index}};
        }
        if (recordedAt <= 0 && data.contains(QStringLiteral("measured_at")))
            recordedAt = data.value(QStringLiteral("measured_at")).toLongLong();
        security::UserDatabase::ModuleRecord entry;
        entry.moduleId = moduleId_;
        entry.instance = instance_;
        entry.record = record;
        entry.kind = definition->kind;
        entry.schemaVersion = schema_.version();
        entry.retentionDays = definition->retentionDays;
        entry.recordedAt = recordedAt > 0 ? recordedAt : now;
        // A-6：整批任一行的测量时间越界就拒整批（与字段校验的原子语义一致）。
        if (!timestampInRange(entry.recordedAt, now)) {
            fail(QStringLiteral("SCHEMA_TIMESTAMP_OUT_OF_RANGE:%1").arg(index));
            return {{QStringLiteral("ok"), false},
                    {QStringLiteral("error"), lastError_},
                    {QStringLiteral("index"), index}};
        }
        entry.receivedAt = now;
        entry.source = source;
        entry.payload = payload;
        entry.valid = valid;
        records.append(entry);
    }

    if (!database_->appendModuleRecords(records)) {
        fail(QStringLiteral("STORAGE_UNAVAILABLE"));
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    }
    // 方案 §4.2：批量写入同样实时转发，不能只覆盖 appendRaw。
    if (recordSink_) {
        for (const auto &entry : records) {
            if (!entry.valid) continue;
            QVariantMap row;
            row.insert(QStringLiteral("record"), entry.record);
            row.insert(QStringLiteral("moduleId"), entry.moduleId);
            row.insert(QStringLiteral("instance"), entry.instance);
            row.insert(QStringLiteral("ts"), entry.recordedAt);
            row.insert(QStringLiteral("source"), entry.source);
            row.insert(QStringLiteral("kind"), entry.kind);
            row.insert(QStringLiteral("schemaVersion"), entry.schemaVersion);
            row.insert(QStringLiteral("payload"), entry.payload.toVariantMap());
            recordSink_(row);
        }
    }
    lastError_.clear();
    emit lastErrorChanged();
    emit dataChanged();
    return {{QStringLiteral("ok"), true}, {QStringLiteral("count"), records.size()}};
}

QVariantList ModuleDataApi::query(const QString &record, const QVariantMap &options) const
{
    QVariantList out;
    if (!checkReady()) return out;
    // A-11：schema 未就绪与「记录类型未声明」是两种错误，QML 需要区分
    // 「模块包缺/坏了 schema」与「写错 record 名」。
    if (!schema_.isValid()) {
        fail(QStringLiteral("SCHEMA_UNAVAILABLE"));
        return out;
    }
    const auto definition = schema_.record(record);
    if (!definition) {
        fail(QStringLiteral("SCHEMA_UNKNOWN_RECORD"));
        return out;
    }
    const qint64 from = options.value(QStringLiteral("from"), -1).toLongLong();
    const qint64 to = options.value(QStringLiteral("to"),
                                    QDateTime::currentMSecsSinceEpoch()).toLongLong();
    const int limit = qBound(1, options.value(QStringLiteral("limit"), 100).toInt(), 5000);
    QSet<QString> declared;
    for (const QString &key : definition->fields.keys()) declared.insert(key);
    for (const auto &entry : database_->queryModuleRecords(moduleId_, instance_, record,
                                                           from, to, limit)) {
        QVariantMap row = entry.payload.toVariantMap();
        // 第 7 条（P2）：文档 §3.3「读方向只返回声明内字段」。
        // 原来对 measured_at 单独放行，等于给所有 record 多开一个声明外字段；
        // 现在一律以 schema 声明为准（声明了 measured_at 的模块照常拿到）。
        for (auto it = row.begin(); it != row.end();) {
            if (!declared.contains(it.key()))
                it = row.erase(it);
            else
                ++it;
        }
        // 第 7 条：instance 是宿主元数据，作为**顶层**键返回，不再塞进 payload
        // 字段（原实现插入 device_id，既超出「只返回声明内字段」，也可能与
        // 模块自己声明的 device_id 同名冲突）。scope 与 ModuleDataApi::scope()
        // 一致（module-<id>/<instance>），便于调用方直接归属。
        row.insert(QStringLiteral("instance"), entry.instance);
        row.insert(QStringLiteral("scope"), scope());
        row.insert(QStringLiteral("id"), entry.id);
        row.insert(QStringLiteral("record"), entry.record);
        row.insert(QStringLiteral("kind"), entry.kind);
        row.insert(QStringLiteral("recorded_at"), entry.recordedAt);
        row.insert(QStringLiteral("received_at"), entry.receivedAt);
        row.insert(QStringLiteral("source"), entry.source);
        row.insert(QStringLiteral("valid"), entry.valid);
        out.append(row);
    }
    return out;
}

QVariantList ModuleDataApi::series(const QString &record, const QString &field,
                                   const QVariantMap &options) const
{
    QVariantList out;
    if (!checkReady()) return out;
    if (!schema_.isValid()) {
        fail(QStringLiteral("SCHEMA_UNAVAILABLE"));
        return out;
    }
    const auto definition = schema_.record(record);
    if (!definition) {
        fail(QStringLiteral("SCHEMA_UNKNOWN_RECORD"));
        return out;
    }
    if (!definition->fields.contains(field)) {
        fail(QStringLiteral("SCHEMA_UNKNOWN_FIELD:") + field);
        return out;
    }
    const QString type = definition->fields.value(field).type;
    if (type != QLatin1String("int") && type != QLatin1String("double")) {
        fail(QStringLiteral("SCHEMA_TYPE_MISMATCH:") + field);
        return out;
    }

    // 第 2 条（P2）：参数必须先收敛再用于 SQL/除法。
    // 原实现直接用调用方给的 spanMs/stepMs：stepMs=1 时 1 天窗口要造 8640 万桶，
    // spanMs=LLONG_MAX 时 now - spanMs 直接溢出成负数。
    qint64 spanMs = options.value(QStringLiteral("spanMs"), 24LL * 3600 * 1000).toLongLong();
    qint64 stepMs = options.value(QStringLiteral("stepMs"), 3600LL * 1000).toLongLong();
    if (spanMs <= 0 || spanMs > kMaxSeriesSpanMs) {
        fail(QStringLiteral("INVALID_ARGUMENT:spanMs"));
        return out;
    }
    if (stepMs <= 0) {
        fail(QStringLiteral("INVALID_ARGUMENT:stepMs"));
        return out;
    }
    // stepMs 物理下限 1 秒：再细没有意义（模块写入限流本身就是 100 条/秒）。
    stepMs = qMax(stepMs, kMinSeriesStepMs);
    if (spanMs / stepMs > kMaxSeriesBuckets) {
        // 桶数超限：自动放大 step 而不是拒绝。模块页的常见请求是
        // 「7 天 + 1 分钟」= 10080 桶，直接报错会让曲线整段空掉。
        stepMs = qMax((spanMs + kMaxSeriesBuckets - 1) / kMaxSeriesBuckets, kMinSeriesStepMs);
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    struct Bucket { double sum = 0; double low = 0; double high = 0; int count = 0; };
    QMap<qint64, Bucket> buckets;
    for (const auto &entry : database_->queryModuleRecords(moduleId_, instance_, record,
                                                           now - spanMs, now, 10000)) {
        // 第 1 条（P2）：valid=false 是异常读数（§12.1 标无效但不删），
        // 不能参与 mean/min/max，否则模块页曲线会被异常值污染。
        if (!entry.valid) continue;
        const QJsonValue value = entry.payload.value(field);
        if (!value.isDouble()) continue;
        const double number = value.toDouble();
        const qint64 key = entry.recordedAt / stepMs * stepMs;
        Bucket &bucket = buckets[key];
        bucket.sum += number;
        bucket.count++;
        if (bucket.count == 1) { bucket.low = number; bucket.high = number; }
        else { bucket.low = qMin(bucket.low, number); bucket.high = qMax(bucket.high, number); }
    }
    for (auto it = buckets.cbegin(); it != buckets.cend(); ++it) {
        QVariantMap item;
        item.insert(QStringLiteral("t"), it.key());
        item.insert(QStringLiteral("n"), it.value().count);
        item.insert(QStringLiteral("mean"), it.value().sum / it.value().count);
        item.insert(QStringLiteral("min"), it.value().low);
        item.insert(QStringLiteral("max"), it.value().high);
        out.append(item);
    }
    return out;
}

QVariantMap ModuleDataApi::requestAdvice()
{
    if (!checkReady()) {
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    }
    emit adviceRequested();
    return {{QStringLiteral("ok"), true}};
}

int ModuleDataApi::pruneRecords(int userRetentionDays)
{
    if (!checkReady() || writesBlocked()) return 0;
    // 第 6 条：本方法已从 QML 表面移除（不再是 Q_INVOKABLE），只由宿主的
    // TerminalApplication 在登录/切换用户时调用。
    // 第 8 条：保留期口径**保持不变** —— 用户选择优先于模块声明。
    // 用户选"永久保留"（<=0）时不能按 schema 的 retention_days 删；
    // 所以下面 UserDatabase::pruneModuleRecords 的 else 分支当前无可达调用方。
    if (userRetentionDays <= 0) return 0;
    const int days = userRetentionDays;
    retentionDays_ = days;
    // 方案 §3.3：模块只能清理自己的记录，不能跨模块删除。
    return database_->pruneModuleRecords(QDateTime::currentMSecsSinceEpoch(), days,
                                          moduleId_, instance_);
}

bool ModuleDataApi::writesBlocked() const {
    return database_ && database_->externalWritesBlocked();
}

QString ModuleDataApi::scope() const {
    return QStringLiteral("module-%1/%2").arg(moduleId_).arg(instance_);
}

bool ModuleDataApi::ready() const {
    // 前台就绪：门控（含锁屏/待改 PIN/未审批/访客）通过且库已打开。
    if (!database_ || !database_->isOpen()) return false;
    return accessDecision(security::ModuleUseGate::Purpose::Foreground).allowed();
}

bool ModuleDataApi::checkReady(security::ModuleUseGate::Purpose purpose) const {
    // 未登录/未审批/库未打开：失败关闭，绝不落到临时文件或内存假存储。
    // 先判访问（错误码稳定），再判库；失败时 lastError 已置为错误码。
    if (!checkAccess(purpose)) return false;
    if (!database_ || !database_->isOpen()) {
        fail(QStringLiteral("NOT_READY"));
        return false;
    }
    return true;
}

bool ModuleDataApi::keyIsValid(const QString &key) {
    if (key.isEmpty() || key.size() > 64) return false;
    for (const QChar c : key) {
        // 与 DataSchema::kvKeyIsValid 逐字一致（两处改动必须同步）：只允许 ASCII。
        const ushort u = c.unicode();
        const bool asciiAlnum = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z')
                                || (u >= '0' && u <= '9');
        if (!asciiAlnum && c != QLatin1Char('_') && c != QLatin1Char('-')
            && c != QLatin1Char('.'))
            return false;
    }
    return true;
}

bool ModuleDataApi::appendSample(const QVariantMap &sample)
{
    if (!checkReady(security::ModuleUseGate::Purpose::Background)) return false;
    if (instance_.isEmpty()) {
        fail(QStringLiteral("NOT_READY"));
        return false;
    }

    QVariantMap payload;
    const auto putNumber = [&sample, &payload](const char *source, const char *target) {
        const QVariant value = sample.value(QString::fromLatin1(source));
        if (!value.isValid() || value.isNull()) return;
        bool ok = false;
        const double number = value.toDouble(&ok);
        if (!ok || !std::isfinite(number)) return;
        payload.insert(QString::fromLatin1(target), number);
    };
    putNumber("temperature_c", "temperature_c");
    putNumber("temperature_C", "temperature_c");
    putNumber("humidity_rh", "humidity_rh");
    putNumber("humidity_RH", "humidity_rh");
    putNumber("pressure_hpa", "pressure_hpa");
    putNumber("pressure_hPa", "pressure_hpa");
    putNumber("light_lux", "light_lux");
    putNumber("battery_v", "battery_v");
    putNumber("battery_pct", "battery_pct");
    // 方案 §3.2/§3.4：payload 只放 schema 字段；device_id 由 module_records.instance
    // 表达，sample_seq/invalid_reason 不是 data_schema 字段，不能进 payload
    // （否则 HV 二验会按包内 schema 拒掉整条）。

    // 第 5 条：legacy 写入口的 source 同样由宿主赋值（module.legacy），
    // 模块传入的 sample.source 丢弃 —— 否则可把手工录入标成 device.auto。
    const bool valid = sample.value(QStringLiteral("valid"), true).toBool();
    return appendRaw(QStringLiteral("sample.environment"), QStringLiteral("sample"), 1, 365,
                     payload, hostSourceLegacy(), QDateTime::currentMSecsSinceEpoch(), valid,
                     nullptr, true);
}

QVariantList ModuleDataApi::recentSamples(int limit) const
{
    QVariantList out;
    if (!checkReady()) return out;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const auto rows = database_->queryModuleRecords(moduleId_, instance_,
                                                    QStringLiteral("sample.environment"),
                                                    -1, now, limit);
    if (!rows.isEmpty()) {
        for (const auto &entry : rows) {
            QVariantMap item = entry.payload.toVariantMap();
            item.insert(QStringLiteral("received_at"), entry.receivedAt);
            item.insert(QStringLiteral("source"), entry.source);
            item.insert(QStringLiteral("valid"), entry.valid);
            // payload 不再带 device_id（不是 schema 字段），UI 仍从 instance 拿到。
            if (!item.contains(QStringLiteral("device_id")))
                item.insert(QStringLiteral("device_id"), entry.instance);
            out.append(item);
        }
        return out;
    }

    // 旧库还没迁移时仍能读：老 API 只读兜底，不再写旧表。
    for (const auto &record : database_->queryRecent(limit)) {
        QVariantMap item;
        item.insert(QStringLiteral("received_at"), record.receivedAtMs);
        item.insert(QStringLiteral("sample_seq"), record.sampleSeq);
        item.insert(QStringLiteral("source"), sourceName(record.source));
        item.insert(QStringLiteral("valid"), record.valid);
        if (record.hasTemperature) item.insert(QStringLiteral("temperature_c"), record.temperatureC);
        out.append(item);
    }
    return out;
}

QVariantList ModuleDataApi::historySeries(qint64 spanMs, qint64 stepMs) const {
    QVariantList out;
    if (!checkReady() || spanMs <= 0 || stepMs <= 0) return out;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (const auto &bucket : database_->historySeries(now, spanMs, stepMs)) {
        QVariantMap item;
        item.insert(QStringLiteral("t"), bucket.bucketMs);
        item.insert(QStringLiteral("sum"), bucket.sum);
        item.insert(QStringLiteral("low"), bucket.low);
        item.insert(QStringLiteral("high"), bucket.high);
        item.insert(QStringLiteral("count"), bucket.count);
        out.append(item);
    }
    return out;
}

bool ModuleDataApi::appendMeasurement(const QVariantMap &measurement)
{
    if (!checkReady(security::ModuleUseGate::Purpose::Background)) return false;

    QVariantMap payload;
    const auto take = [&measurement, &payload](const char *key) {
        const QVariant value = measurement.value(QString::fromLatin1(key));
        if (!value.isValid() || value.isNull()) return false;
        bool ok = false;
        const double number = value.toDouble(&ok);
        if (!ok || !std::isfinite(number)) return false;
        payload.insert(QString::fromLatin1(key), number);
        return true;
    };
    const bool hasSystolic = take("systolic");
    const bool hasDiastolic = take("diastolic");
    const bool hasPulse = take("pulse");
    if (!hasSystolic && !hasDiastolic && !hasPulse) return false;

    const QString unit = measurement.value(QStringLiteral("unit"), QStringLiteral("mmHg")).toString();
    const QString model = measurement.value(QStringLiteral("device_model")).toString();
    if (!unit.isEmpty()) payload.insert(QStringLiteral("unit"), unit);
    if (!model.isEmpty()) payload.insert(QStringLiteral("device_model"), model);
    const QVariant measured = measurement.value(QStringLiteral("measured_at"));
    qint64 recordedAt = measured.isValid() && !measured.isNull() ? measured.toLongLong() : 0;
    if (recordedAt > 0) payload.insert(QStringLiteral("measured_at"), double(recordedAt));

    // 第 5 条：来源由宿主按调用路径赋值，模块自填的 source 不再写库。
    const bool valid = measurement.value(QStringLiteral("valid"), true).toBool();
    return appendRaw(QStringLiteral("measurement.blood_pressure"), QStringLiteral("measurement"), 1,
                     365, payload, hostSourceLegacy(), recordedAt, valid, nullptr, true);
}

QVariantList ModuleDataApi::recentMeasurements(int limit) const
{
    QVariantList out;
    if (!checkReady()) return out;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const auto rows = database_->queryModuleRecords(moduleId_, instance_,
                                                    QStringLiteral("measurement.blood_pressure"),
                                                    -1, now, limit);
    if (!rows.isEmpty()) {
        for (const auto &entry : rows) {
            QVariantMap item = entry.payload.toVariantMap();
            item.insert(QStringLiteral("received_at"), entry.receivedAt);
            item.insert(QStringLiteral("source"), entry.source);
            item.insert(QStringLiteral("valid"), entry.valid);
            if (!item.contains(QStringLiteral("measured_at")))
                item.insert(QStringLiteral("measured_at"), entry.recordedAt);
            if (!item.contains(QStringLiteral("unit")))
                item.insert(QStringLiteral("unit"), QString());
            if (!item.contains(QStringLiteral("device_model")))
                item.insert(QStringLiteral("device_model"), QString());
            out.append(item);
        }
        return out;
    }

    for (const auto &m : database_->queryMeasurements(limit)) {
        QVariantMap item;
        item.insert(QStringLiteral("received_at"), m.receivedAtMs);
        item.insert(QStringLiteral("measured_at"), m.measuredAtMs);
        item.insert(QStringLiteral("source"), m.source);
        item.insert(QStringLiteral("device_model"), m.deviceModel);
        item.insert(QStringLiteral("unit"), m.unit);
        if (m.hasSystolic) item.insert(QStringLiteral("systolic"), m.systolic);
        if (m.hasDiastolic) item.insert(QStringLiteral("diastolic"), m.diastolic);
        if (m.hasPulse) item.insert(QStringLiteral("pulse"), m.pulse);
        item.insert(QStringLiteral("valid"), m.valid);
        if (!m.invalidReason.isEmpty())
            item.insert(QStringLiteral("invalid_reason"), m.invalidReason);
        out.append(item);
    }
    return out;
}

bool ModuleDataApi::appendReading(const QVariantMap &reading)
{
    if (!checkReady(security::ModuleUseGate::Purpose::Background)) return false;
    const QVariant rawValue = reading.value(QStringLiteral("value"));
    if (!rawValue.isValid() || rawValue.isNull()) return false;
    bool ok = false;
    const double value = rawValue.toDouble(&ok);
    if (!ok || !std::isfinite(value)) return false;

    QVariantMap payload;
    payload.insert(QStringLiteral("metric"),
                   reading.value(QStringLiteral("metric"), QStringLiteral("reading")).toString());
    payload.insert(QStringLiteral("value"), value);
    payload.insert(QStringLiteral("unit"), reading.value(QStringLiteral("unit")).toString());
    const QString model = reading.value(QStringLiteral("device_model")).toString();
    if (!model.isEmpty()) payload.insert(QStringLiteral("device_model"), model);
    const QVariant measured = reading.value(QStringLiteral("measured_at"));
    qint64 recordedAt = measured.isValid() && !measured.isNull() ? measured.toLongLong() : 0;
    if (recordedAt > 0) payload.insert(QStringLiteral("measured_at"), double(recordedAt));

    // 第 5 条：来源由宿主赋值，模块自填的 source 不再写库。
    const bool valid = reading.value(QStringLiteral("valid"), true).toBool();
    return appendRaw(QStringLiteral("reading.generic"), QStringLiteral("reading"), 1, 365,
                     payload, hostSourceLegacy(), recordedAt, valid, nullptr, true);
}

QVariantList ModuleDataApi::recentReadings(int limit) const
{
    QVariantList out;
    if (!checkReady()) return out;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const auto rows = database_->queryModuleRecords(moduleId_, instance_,
                                                    QStringLiteral("reading.generic"),
                                                    -1, now, limit);
    if (!rows.isEmpty()) {
        for (const auto &entry : rows) {
            QVariantMap item = entry.payload.toVariantMap();
            item.insert(QStringLiteral("received_at"), entry.receivedAt);
            if (!item.contains(QStringLiteral("measured_at")))
                item.insert(QStringLiteral("measured_at"), entry.recordedAt);
            item.insert(QStringLiteral("source"), entry.source);
            item.insert(QStringLiteral("valid"), entry.valid);
            item.insert(QStringLiteral("has_value"), item.contains(QStringLiteral("value")));
            if (!item.contains(QStringLiteral("metric")))
                item.insert(QStringLiteral("metric"), QStringLiteral("reading"));
            if (!item.contains(QStringLiteral("unit")))
                item.insert(QStringLiteral("unit"), QString());
            if (!item.contains(QStringLiteral("device_model")))
                item.insert(QStringLiteral("device_model"), QString());
            out.append(item);
        }
        return out;
    }

    for (const auto &reading : database_->queryReadings(limit)) {
        QVariantMap item;
        item.insert(QStringLiteral("received_at"), reading.receivedAtMs);
        item.insert(QStringLiteral("measured_at"), reading.measuredAtMs);
        item.insert(QStringLiteral("source"), reading.source);
        item.insert(QStringLiteral("device_model"), reading.deviceModel);
        item.insert(QStringLiteral("metric"), reading.metric);
        item.insert(QStringLiteral("has_value"), reading.hasValue);
        if (reading.hasValue) item.insert(QStringLiteral("value"), reading.value);
        item.insert(QStringLiteral("unit"), reading.unit);
        item.insert(QStringLiteral("valid"), reading.valid);
        if (!reading.invalidReason.isEmpty())
            item.insert(QStringLiteral("invalid_reason"), reading.invalidReason);
        out.append(item);
    }
    return out;
}

bool ModuleDataApi::setValue(const QString &key, const QVariant &value) {
    // 第 9 条：每个失败分支都要有明确错误码，模块才能区分
    // 「键未声明」「值太大」「库未就绪」，而不是只拿到 false。
    if (!checkReady(security::ModuleUseGate::Purpose::Background)) return false;
    if (writesBlocked()) {
        fail(QStringLiteral("BUSY_BACKUP"));
        return false;
    }
    if (!keyIsValid(key)) {
        fail(QStringLiteral("KV_INVALID_KEY"));
        return false;
    }
    if (instance_.isEmpty()) {
        fail(QStringLiteral("NOT_READY"));
        return false;
    }
    // 方案 §3.3：只允许 data_schema.kv_keys 内的键；未声明则全部拒绝。
    if (!schema_.kvKeys().contains(key)) {
        fail(QStringLiteral("KV_UNDECLARED"));
        return false;
    }
    const QJsonValue json = QJsonValue::fromVariant(value);
    const QByteArray encoded = QJsonDocument(QJsonArray{json}).toJson(QJsonDocument::Compact);
    // 文档 §3.3：kv 值 ≤ 64 KiB。原来只在 UserDatabase 里静默失败，
    // 模块无法区分「太大」和「没声明」，这里在 API 层先给明确码。
    if (encoded.size() > kMaxKvValueBytes) {
        fail(QStringLiteral("KV_TOO_LARGE"));
        return false;
    }
    if (!database_->setModuleValue(moduleId_, instance_, key, encoded)) {
        fail(QStringLiteral("STORAGE_UNAVAILABLE"));
        return false;
    }
    lastError_.clear();
    emit lastErrorChanged();
    emit dataChanged();
    return true;
}

QVariant ModuleDataApi::value(const QString &key, const QVariant &fallback) const {
    // 读同样只看声明内的键：未声明的键不存在，返回 fallback。
    if (!checkReady() || !keyIsValid(key) || !schema_.kvKeys().contains(key)) return fallback;
    const QByteArray encoded = database_->moduleValue(moduleId_, instance_, key);
    if (encoded.isEmpty()) return fallback;
    const QJsonDocument document = QJsonDocument::fromJson(encoded);
    if (!document.isArray() || document.array().isEmpty()) return fallback;
    return document.array().first().toVariant();
}

bool ModuleDataApi::removeValue(const QString &key) {
    if (!checkReady(security::ModuleUseGate::Purpose::Background)) return false;
    if (writesBlocked()) {
        fail(QStringLiteral("BUSY_BACKUP"));
        return false;
    }
    if (!keyIsValid(key)) {
        fail(QStringLiteral("KV_INVALID_KEY"));
        return false;
    }
    if (!schema_.kvKeys().contains(key)) {
        fail(QStringLiteral("KV_UNDECLARED"));
        return false;
    }
    const bool ok = database_->removeModuleValue(moduleId_, instance_, key);
    if (ok) {
        lastError_.clear();
        emit lastErrorChanged();
        emit dataChanged();
    } else {
        fail(QStringLiteral("STORAGE_UNAVAILABLE"));
    }
    return ok;
}

QStringList ModuleDataApi::keys() const {
    if (!checkReady()) return {};
    // A-10：只返回声明内的键。schema 收缩/改名后，库里残留的历史键
    // value()/removeValue() 已读不到，keys() 也必须一致，否则模块页会
    // 列出「看得见读不到」的键。
    const QStringList stored = database_->moduleKeys(moduleId_, instance_);
    QStringList declared;
    for (const QString &key : stored) {
        if (schema_.kvKeys().contains(key)) declared.append(key);
    }
    return declared;
}
