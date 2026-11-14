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
    if (session_) {
        connect(session_, &security::SessionManager::lockStateChanged,
                this, &ModuleDataApi::readyChanged, Qt::UniqueConnection);
        connect(session_, &security::SessionManager::changed,
                this, &ModuleDataApi::readyChanged, Qt::UniqueConnection);
    }
    emit readyChanged();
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
        lastError_ = QStringLiteral("RATE_LIMITED");
        emit lastErrorChanged();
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
    if (!checkReady() || instance_.isEmpty()) {
        lastError_ = QStringLiteral("NOT_READY");
        emit lastErrorChanged();
        return false;
    }
    if (writesBlocked()) {
        lastError_ = QStringLiteral("BUSY_BACKUP");
        emit lastErrorChanged();
        return false;
    }
    // 方案 §8.4：磁盘水位保护；低于阈值时明确返回 STORAGE_LOW。
    if (database_ && database_->storageLow()) {
        lastError_ = QStringLiteral("STORAGE_LOW");
        emit lastErrorChanged();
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
                lastError_ = QStringLiteral("SCHEMA_UNKNOWN_FIELD: ") + it.key();
                emit lastErrorChanged();
                return false;
            }
        }
        const QByteArray encoded =
            QJsonDocument(QJsonObject::fromVariantMap(fields)).toJson(QJsonDocument::Compact);
        if (encoded.size() > kMaxLegacyPayloadBytes) {
            lastError_ = QStringLiteral("SCHEMA_RECORD_TOO_LARGE");
            emit lastErrorChanged();
            return false;
        }
    }

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 recorded = recordedAt > 0 ? recordedAt : now;
    qint64 id = 0;
    if (!database_->appendModuleRecord(moduleId_, instance_, record, kind, schemaVersion,
                                       retentionDays, recorded, now, source,
                                       QJsonObject::fromVariantMap(fields), valid, &id)) {
        lastError_ = QStringLiteral("STORAGE_UNAVAILABLE");
        emit lastErrorChanged();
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
    if (!checkReady()) return {{QStringLiteral("ok"), false},
                               {QStringLiteral("error"), QStringLiteral("NOT_READY")}};
    if (!schema_.isValid()) return {{QStringLiteral("ok"), false},
                                     {QStringLiteral("error"), QStringLiteral("SCHEMA_UNAVAILABLE")}};
    const auto definition = schema_.record(record);
    if (!definition) return {{QStringLiteral("ok"), false},
                              {QStringLiteral("error"), QStringLiteral("SCHEMA_UNKNOWN_RECORD")}};

    QVariantMap data = fields;
    const QString source = data.contains(QStringLiteral("source"))
        ? data.take(QStringLiteral("source")).toString() : QStringLiteral("device.auto");
    const bool valid = data.contains(QStringLiteral("valid"))
        ? data.take(QStringLiteral("valid")).toBool() : true;
    qint64 recordedAt = data.contains(QStringLiteral("recorded_at"))
        ? data.take(QStringLiteral("recorded_at")).toLongLong() : 0;
    data.remove(QStringLiteral("invalid_reason"));

    const QJsonObject payload = QJsonObject::fromVariantMap(data);
    const QString validation = schema_.validateRecord(record, payload);
    if (!validation.isEmpty()) {
        lastError_ = validation;
        emit lastErrorChanged();
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), validation}};
    }
    if (recordedAt <= 0 && data.contains(QStringLiteral("measured_at")))
        recordedAt = data.value(QStringLiteral("measured_at")).toLongLong();

    qint64 id = 0;
    if (!appendRaw(record, definition->kind, schema_.version(), definition->retentionDays,
                   data, source, recordedAt, valid, &id)) {
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    }
    return {{QStringLiteral("ok"), true}, {QStringLiteral("id"), id}};
}

QVariantMap ModuleDataApi::appendBatch(const QString &record, const QVariantList &rows)
{
    if (!checkReady()) return {{QStringLiteral("ok"), false},
                               {QStringLiteral("error"), QStringLiteral("NOT_READY")}};
    if (!schema_.isValid()) return {{QStringLiteral("ok"), false},
                                     {QStringLiteral("error"), QStringLiteral("SCHEMA_UNAVAILABLE")}};
    const auto definition = schema_.record(record);
    if (!definition) return {{QStringLiteral("ok"), false},
                              {QStringLiteral("error"), QStringLiteral("SCHEMA_UNKNOWN_RECORD")}};
    if (rows.isEmpty() || rows.size() > 64) return {{QStringLiteral("ok"), false},
                                                     {QStringLiteral("error"), QStringLiteral("BATCH_LIMIT")}};
    if (writesBlocked()) return {{QStringLiteral("ok"), false},
                                  {QStringLiteral("error"), QStringLiteral("BUSY_BACKUP")}};
    // 方案 §8.4：批量写入也要走磁盘水位保护（单条路径已有）。
    if (database_ && database_->storageLow()) {
        lastError_ = QStringLiteral("STORAGE_LOW");
        emit lastErrorChanged();
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), lastError_}};
    }
    if (!allowWrite(rows.size())) return {{QStringLiteral("ok"), false},
                                           {QStringLiteral("error"), QStringLiteral("RATE_LIMITED")}};

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QVector<security::UserDatabase::ModuleRecord> records;
    records.reserve(rows.size());
    for (int index = 0; index < rows.size(); ++index) {
        const QVariantMap input = rows.at(index).toMap();
        QVariantMap data = input;
        const QString source = data.contains(QStringLiteral("source"))
            ? data.take(QStringLiteral("source")).toString() : QStringLiteral("device.auto");
        const bool valid = data.contains(QStringLiteral("valid"))
            ? data.take(QStringLiteral("valid")).toBool() : true;
        qint64 recordedAt = data.contains(QStringLiteral("recorded_at"))
            ? data.take(QStringLiteral("recorded_at")).toLongLong() : 0;
        data.remove(QStringLiteral("invalid_reason"));
        const QJsonObject payload = QJsonObject::fromVariantMap(data);
        const QString validation = schema_.validateRecord(record, payload);
        if (!validation.isEmpty()) {
            lastError_ = QStringLiteral("BATCH_ITEM_%1:%2").arg(index).arg(validation);
            emit lastErrorChanged();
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
        entry.receivedAt = now;
        entry.source = source;
        entry.payload = payload;
        entry.valid = valid;
        records.append(entry);
    }

    if (!database_->appendModuleRecords(records)) {
        lastError_ = QStringLiteral("STORAGE_UNAVAILABLE");
        emit lastErrorChanged();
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
    if (!schema_.isValid() || !schema_.record(record)) {
        const_cast<ModuleDataApi *>(this)->lastError_ = QStringLiteral("SCHEMA_UNKNOWN_RECORD");
        return out;
    }
    const qint64 from = options.value(QStringLiteral("from"), -1).toLongLong();
    const qint64 to = options.value(QStringLiteral("to"),
                                    QDateTime::currentMSecsSinceEpoch()).toLongLong();
    const int limit = qBound(1, options.value(QStringLiteral("limit"), 100).toInt(), 5000);
    // 方案 §3.3：读方向只返回声明内字段；迁移/legacy 行里的 device_id 等不回给模块。
    const auto definition = schema_.record(record);
    QSet<QString> declared;
    if (definition) {
        for (const QString &key : definition->fields.keys()) declared.insert(key);
    }
    for (const auto &entry : database_->queryModuleRecords(moduleId_, instance_, record,
                                                           from, to, limit)) {
        QVariantMap row = entry.payload.toVariantMap();
        if (!declared.isEmpty()) {
            for (auto it = row.begin(); it != row.end();) {
                if (!declared.contains(it.key()) && it.key() != QStringLiteral("measured_at"))
                    it = row.erase(it);
                else
                    ++it;
            }
        }
        // 方案 §3.2/§3.3：payload 里不写 device_id，读方向从 instance 补回，
        // 既保留白名单语义，又让调用方仍能区分设备。
        if (!row.contains(QStringLiteral("device_id")))
            row.insert(QStringLiteral("device_id"), entry.instance);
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
    if (!checkReady() || !schema_.isValid()) return out;
    const auto definition = schema_.record(record);
    if (!definition || !definition->fields.contains(field)) return out;
    const QString type = definition->fields.value(field).type;
    if (type != QLatin1String("int") && type != QLatin1String("double")) return out;

    const qint64 spanMs = options.value(QStringLiteral("spanMs"), 24LL * 3600 * 1000).toLongLong();
    const qint64 stepMs = options.value(QStringLiteral("stepMs"), 3600LL * 1000).toLongLong();
    if (spanMs <= 0 || stepMs <= 0) return out;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    struct Bucket { double sum = 0; double low = 0; double high = 0; int count = 0; };
    QMap<qint64, Bucket> buckets;
    for (const auto &entry : database_->queryModuleRecords(moduleId_, instance_, record,
                                                           now - spanMs, now, 10000)) {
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
    if (!checkReady()) return {{QStringLiteral("ok"), false},
                               {QStringLiteral("error"), QStringLiteral("NOT_READY")}};
    emit adviceRequested();
    return {{QStringLiteral("ok"), true}};
}

int ModuleDataApi::pruneRecords(int userRetentionDays)
{
    if (!checkReady() || !database_ || writesBlocked()) return 0;
    // 方案 §3.2/§12.1：用户选择"永久保留"（0）时不能按 schema retention 删。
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
    // 锁屏/恢复码待改 PIN 期间，模块写入同样失败关闭。
    if (session_ && (session_->locked() || session_->mustChangePin())) return false;
    return database_ && database_->isOpen();
}

bool ModuleDataApi::checkReady() const {
    // 未登录/库未打开：失败关闭，绝不落到临时文件或内存假存储。
    return ready();
}

bool ModuleDataApi::keyIsValid(const QString &key) {
    if (key.isEmpty() || key.size() > 64) return false;
    for (const QChar c : key) {
        if (!c.isLetterOrNumber() && c != QLatin1Char('_') && c != QLatin1Char('-')
            && c != QLatin1Char('.'))
            return false;
    }
    return true;
}

bool ModuleDataApi::appendSample(const QVariantMap &sample)
{
    if (!checkReady() || instance_.isEmpty()) return false;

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

    const QString source = sample.value(QStringLiteral("source")).toString();
    const bool valid = sample.value(QStringLiteral("valid"), true).toBool();
    return appendRaw(QStringLiteral("sample.environment"), QStringLiteral("sample"), 1, 365,
                     payload, source, QDateTime::currentMSecsSinceEpoch(), valid, nullptr, true);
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
    if (!checkReady()) return false;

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

    const QString source = measurement.value(QStringLiteral("source"), QStringLiteral("unknown")).toString();
    const bool valid = measurement.value(QStringLiteral("valid"), true).toBool();
    return appendRaw(QStringLiteral("measurement.blood_pressure"), QStringLiteral("measurement"), 1,
                     365, payload, source, recordedAt, valid, nullptr, true);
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
    if (!checkReady()) return false;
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

    const QString source = reading.value(QStringLiteral("source")).toString();
    const bool valid = reading.value(QStringLiteral("valid"), true).toBool();
    return appendRaw(QStringLiteral("reading.generic"), QStringLiteral("reading"), 1, 365,
                     payload, source, recordedAt, valid, nullptr, true);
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
    if (!checkReady() || writesBlocked() || !keyIsValid(key) || instance_.isEmpty()) return false;
    // 方案 §3.3：只允许 data_schema.kv_keys 内的键；未声明则全部拒绝。
    if (!schema_.kvKeys().contains(key)) {
        lastError_ = QStringLiteral("KV_UNDECLARED");
        emit lastErrorChanged();
        return false;
    }
    const QJsonValue json = QJsonValue::fromVariant(value);
    const QByteArray encoded = QJsonDocument(QJsonArray{json}).toJson(QJsonDocument::Compact);
    if (!database_->setModuleValue(moduleId_, instance_, key, encoded)) return false;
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
    if (!checkReady() || writesBlocked() || !keyIsValid(key)) return false;
    if (!schema_.kvKeys().contains(key)) return false;
    const bool ok = database_->removeModuleValue(moduleId_, instance_, key);
    if (ok) emit dataChanged();
    return ok;
}

QStringList ModuleDataApi::keys() const {
    if (!checkReady()) return {};
    return database_->moduleKeys(moduleId_, instance_);
}
