#include "hypervisor/HypervisorEngine.h"
#include "hypervisor/DeviceAdvertiser.h"

#include "hypervisor/HypervisorIdentity.h"

#include "hypervisor/AdviceAsyncWorker.h"
#include "hypervisor/HypervisorIpc.h"
#include "hypervisor/HypervisorPaths.h"
#include "hypervisor/HypervisorTextFilter.h"

#include <QDateTime>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QSet>
#include <QMetaObject>
#include <QStorageInfo>
#include <QThread>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QRegularExpression>
#include <QStringList>
#include <QUuid>
#include <algorithm>
#include <chrono>
#include <cmath>

namespace hypervisor {

namespace {
// 2026-11-21：把「趋势」从文案模型手里拿回来。
//
// 训练数据里 trend 与 slope 严格对应（up=slope>0 / flat=slope==0 / down=slope<0），
// 但生产上 slope 是浮点、几乎不会恰好为 0，若照搬符号判定会导致几乎不出现 flat。
// 因此这里用｜z｜做显著性门限：偏离基线不足 1 个标准差的视为平稳，其余按 slope 符号定向。
// 训练分布窄于本判据（模型没见过「｜z｜<1 且 slope≠0」的 flat），所以 validate() 侧
// 仍保留方向一致性校验，冲突就回模板 —— 宁可保守，不让模型改写结论。
QString trendOf(double slope, double z)
{
    if (std::fabs(z) < 1.0) return QStringLiteral("flat");
    return slope >= 0.0 ? QStringLiteral("up") : QStringLiteral("down");
}

qint64 storageMinimumBytes()
{
    bool ok = false;
    const qint64 value = qEnvironmentVariableIntValue("ORPI_STORAGE_MIN_BYTES", &ok);
    return ok && value >= 0 ? value : 100LL * 1024 * 1024;
}

// 方案 §0.1「多源 NTP + RTC 回退」的 RTC 半边。
// HV 不依赖 terminal_core_base（依赖方向相反），所以这里直接读 sysfs；
// 与 core/RtcClock 保持同一路径约定：ORPI_RTC_PATH 可覆盖。
QJsonObject rtcStatus(qint64 nowMs)
{
    QString path = qEnvironmentVariable("ORPI_RTC_PATH").trimmed();
    if (path.isEmpty()) {
        path = QStringLiteral("/sys/class/rtc/rtc0/since_epoch");
        if (!QFileInfo::exists(path)) path = QStringLiteral("/sys/class/rtc/rtc1/since_epoch");
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return QJsonObject{{QStringLiteral("available"), false},
                           {QStringLiteral("path"), path},
                           {QStringLiteral("error"), file.errorString()}};
    }
    bool ok = false;
    const qint64 seconds = file.readAll().trimmed().toLongLong(&ok);
    // 未初始化的 RTC 报 0；当作不可用，别把 1970 年当成回退时间。
    if (!ok || seconds <= 0) {
        return QJsonObject{{QStringLiteral("available"), false},
                           {QStringLiteral("path"), path},
                           {QStringLiteral("error"), QStringLiteral("invalid")}};
    }
    const qint64 rtcMs = seconds * 1000;
    return QJsonObject{{QStringLiteral("available"), true},
                       {QStringLiteral("path"), path},
                       {QStringLiteral("epoch_ms"), static_cast<double>(rtcMs)},
                       {QStringLiteral("skew_ms"), static_cast<double>(rtcMs - nowMs)}};
}
}  // namespace

namespace {
const QRegularExpression kRecordRe(QStringLiteral("^[a-z][a-z0-9_]*(\\.[a-z][a-z0-9_]*)+$"));
const QRegularExpression kInstanceRe(QStringLiteral("^[A-Za-z0-9_.:-]{1,64}$"));
const QRegularExpression kSessionRe(QStringLiteral("^[A-Za-z0-9_.:-]{8,128}$"));
const QRegularExpression kSchemaVersionRe(QStringLiteral("^[0-9]{1,3}(\\.[0-9]{1,3})?$"));
// 方案 §3.4：legacy append* 按"内置 legacy schema"写入 module_records。
// 包内 data_schema 没有声明这些 record 时，HV 二验用这里的固定字段集，
// 而不是把示例模块的数据全拒掉。
QStringList legacyRecordFields(const QString &record)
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

// §3.2 的 kind 白名单必须覆盖 appendMeasurement 写入的 measurement，
// 否则血压记录会被 daemon 以 INVALID_ARGUMENT 静默拒绝。
const QStringList kRecordKinds{QStringLiteral("sample"), QStringLiteral("event"),
                               QStringLiteral("state"), QStringLiteral("measurement")};
const QStringList kReportReasons{QStringLiteral("manual"), QStringLiteral("timer"),
                                 QStringLiteral("retry"), QStringLiteral("shutdown")};
// 方案 §8.1：出端载荷里出现这些字段即视为事故（摄取侧拒收 + 计数）。
// 大小写不敏感；名单只收身份与直接标识，不收业务字段（如模块自定义的 name）。
const QSet<QString> kRawIdentityKeys{
    QStringLiteral("userid"),        QStringLiteral("user_id"),
    QStringLiteral("username"),      QStringLiteral("user_name"),
    QStringLiteral("user"),          QStringLiteral("subject"),
    QStringLiteral("realname"),      QStringLiteral("real_name"),
    QStringLiteral("idcard"),        QStringLiteral("id_card"),
    QStringLiteral("phone"),         QStringLiteral("mobile"),
    QStringLiteral("email"),         QStringLiteral("deviceserial"),
    QStringLiteral("device_serial"), QStringLiteral("serialnumber"),
    QStringLiteral("serial_number"),
};
// hello 允许 60 s 时钟偏差；有效期最长 24 h。
constexpr qint64 kHelloSkewMs = 60 * 1000;
constexpr qint64 kHelloMaxTtlMs = 24LL * 60 * 60 * 1000;

QString localeOf(const QJsonValue &value)
{
    const QString locale = value.toString().trimmed().toLower();
    return locale.startsWith(QLatin1String("en")) ? QStringLiteral("en") : QStringLiteral("zh");
}

// 方案 §4.2 第 1 条：daemon 侧再验一次 payload（不信任宿主已校验）。
// 记录载荷是扁平键值；嵌套对象/数组一律拒绝，避免结构膨胀与后续解析歧义。
bool validatePayload(const QString &record, const QJsonObject &payload, QString *error)
{
    const auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    if (payload.isEmpty()) return fail(QStringLiteral("payload required"));
    if (payload.size() > 32) return fail(QStringLiteral("payload has too many fields"));
    for (auto it = payload.constBegin(); it != payload.constEnd(); ++it) {
        if (it.key().isEmpty() || it.key().size() > 64)
            return fail(QStringLiteral("payload key length invalid"));
        const QJsonValue value = it.value();
        if (value.isObject() || value.isArray())
            return fail(QStringLiteral("payload must be flat"));
        if (value.isDouble()) {
            if (!std::isfinite(value.toDouble()))
                return fail(QStringLiteral("payload number is not finite"));
        } else if (value.isString()) {
            if (value.toString().size() > 512)
                return fail(QStringLiteral("payload string too long"));
        } else if (!value.isBool() && !value.isNull()) {
            return fail(QStringLiteral("payload value type unsupported"));
        }
    }
    // 已知记录：必填数值 + 生理范围（防脏数据进特征库）。
    if (record == QLatin1String("measurement.blood_pressure")) {
        for (const char *field : {"systolic", "diastolic"}) {
            const QJsonValue value = payload.value(QLatin1String(field));
            if (!value.isDouble())
                return fail(QStringLiteral("payload requires numeric %1").arg(QLatin1String(field)));
            const double number = value.toDouble();
            if (number < 20.0 || number > 300.0)
                return fail(QStringLiteral("payload %1 out of range").arg(QLatin1String(field)));
        }
        if (payload.contains(QLatin1String("pulse"))) {
            const QJsonValue value = payload.value(QLatin1String("pulse"));
            if (!value.isDouble() || value.toDouble() < 20.0 || value.toDouble() > 250.0)
                return fail(QStringLiteral("payload pulse out of range"));
        }
    }
    return true;
}
}  // namespace

HypervisorEngine::HypervisorEngine(QObject *parent) : QObject(parent),
                                                     startedAtMs_(QDateTime::currentMSecsSinceEpoch())
{
    // 方案 §4.8：启动时就钉住「墙钟起点 + 单调起点」。此后 currentTimeMs()
    // 只按 steady_clock 的增量推进，墙钟仅用于检测 >60 s 的跳变并重建基准。
    // 这样 ≤60 s 的 NTP 步进/慢速校正不会平移 5 min 窗口。
    wallBaseMs_ = startedAtMs_;
    monoBaseMs_ = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now().time_since_epoch()).count();
    // 方案 §4.3：文案子进程跨线程排队需要注册类型。
    qRegisterMetaType<AdviceTextWriter::Input>();
    qRegisterMetaType<AdviceTextWriter::Result>();
    qRegisterMetaType<QHash<QString, AdviceTextWriter::Input>>();
    qRegisterMetaType<QHash<QString, AdviceTextWriter::Result>>();
    startAdviceWorker();
    // 调试档：ORANGE_PI_AGG_MIN_K 能把群体上报的 k-匿名门限临时调低。
    //
    // 为什么需要它：单机单用户时桶里只有 1 个 subject，k=5 会让 telemetry 永远被
    // 抑制（`lastSuppressedReason_` 恒为 pending_too_small），端→边→云这条链路
    // 根本没法端到端验证。**但它只是调试档，不是产品口径**：
    //   · 契约 contracts/wire/telemetry.v1.json 的 k minimum 仍是 5；
    //   · 端降了必须把边的 EDGE_K_MIN 一起降，否则边按 K_BELOW_MIN 整批拒收；
    //   · 降档期间写进边库的 aggregates 行会永久带 k=1，改回 5 不会自动清除；
    //   · k=1 在语义上等于「这一行只有一个主体」，不具备匿名性。
    // 所以这里用 qWarning 而不是 qInfo：任何一次非生产门限启动都必须在日志里
    // 显眼可见，health 也会带 agg_k_override=true。
    if (qEnvironmentVariableIsSet("ORANGE_PI_AGG_MIN_K")) {
        bool ok = false;
        const int requested = qEnvironmentVariableIntValue("ORANGE_PI_AGG_MIN_K", &ok);
        if (ok && requested > 0) {
            serverSide_.setAnonymityK(requested);
            if (serverSide_.anonymityK() != ServerSideAggregator::kDefaultAnonymity) {
                aggKOverridden_ = true;
                qWarning("hypervisor: *** 群体上报门限被调成 k=%d（生产口径是 %d）*** "
                         "调试档，勿用于生产；端边必须同时降，且已落库的 k<5 行不可逆",
                         serverSide_.anonymityK(), ServerSideAggregator::kDefaultAnonymity);
            } else {
                qInfo("hypervisor: ORANGE_PI_AGG_MIN_K=%d 与生产口径一致，无副作用",
                      requested);
            }
        } else {
            qWarning("hypervisor: ORANGE_PI_AGG_MIN_K ignored (not a positive integer)");
        }
    }
    // 默认目录：ORANGE_PI_HV_STATE_DIR > XDG state。失败不阻塞启动，
    // hello 会回退旧 SHA-256，并在 health 标注 fallback-sha256。
    QString identityError;
    const QString stateDir = DeviceIdentity::defaultStateDir();
    if (identity_.loadOrCreate(stateDir, &identityError)) {
        QString keyError;
        if (!identity_.writeDeviceKeyFile(&keyError))
            qWarning("hypervisor: device-key unavailable: %s", qPrintable(keyError));
        if (!openAnalytics(stateDir))
            qWarning("hypervisor: analytics.db unavailable");
    } else {
        qWarning("hypervisor: device-salt unavailable: %s", qPrintable(identityError));
    }
}

bool HypervisorEngine::openAnalytics(const QString &stateDir)
{
    analytics_.close();
    if (!identity_.valid()) return false;
    const QString path = stateDir + QStringLiteral("/analytics.db");
    QString error;
    if (!analytics_.open(path, identity_.analyticsKey(), &error)) {
        // 方案 §4.8：聚合库损坏时重建空库并记审计；原始用户库不受影响。
        const QString lower = error.toLower();
        const bool corrupt = lower.contains("not a database") || lower.contains("malformed")
            || lower.contains("encrypted");
        if (!corrupt) {
            qWarning("hypervisor: analytics.db open failed: %s", qPrintable(error));
            return false;
        }
        const QString backup = path + QStringLiteral(".corrupt-")
            + QString::number(QDateTime::currentMSecsSinceEpoch());
        if (!QFile::rename(path, backup)) {
            qWarning("hypervisor: analytics.db corrupt but cannot rename: %s", qPrintable(path));
            return false;
        }
        QString rebuilt;
        if (!analytics_.open(path, identity_.analyticsKey(), &rebuilt)) {
            qWarning("hypervisor: analytics.db rebuild failed: %s", qPrintable(rebuilt));
            return false;
        }
        analyticsRecovered_ = true;
        ++analyticsRecoveryCount_;
        Session system;
        system.userKey = QStringLiteral("system");
        appendAudit(system, QStringLiteral("analytics.rebuild"), 0, 0,
                    QStringLiteral("corrupt-backup=") + QFileInfo(backup).fileName(),
                    QDateTime::currentMSecsSinceEpoch());
        qWarning("hypervisor: analytics.db rebuilt from scratch (backup %s)", qPrintable(backup));
    }
    serverSide_.setAnalytics(&analytics_);
    serverSide_.setOutboxQueue([this](const QJsonObject &batch, qint64 now) {
        return enqueueOutbox(batch, now);
    });
    return true;
}

bool HypervisorEngine::enqueueOutbox(const QJsonObject &batch, qint64 nowMs)
{
    // 关闭状态下直接丢弃入队请求：既不写 outbox，也不进内存队列。
    if (!groupAnalyticsEnabled_) return true;
    if (analytics_.enqueueOutbox(QStringLiteral("telemetry"), batch, nowMs)) return true;
    // 磁盘满/写失败：内存队列最多保留 1 h，超时丢弃并计数（方案 §4.8）。
    memoryOutbox_.append(qMakePair(nowMs, batch));
    return false;
}

void HypervisorEngine::tickOutbox(qint64 nowMs)
{
    // 方案 §4.2/§8.1：保留期清理不能依赖群体分析开关（默认关时也要跑）。
    if (analytics_.isOpen()
        && (lastOutboxPruneMs_ == 0 || nowMs - lastOutboxPruneMs_ >= 3600000LL)) {
        analytics_.prune(nowMs);
        lastOutboxPruneMs_ = nowMs;
    }
    // 方案 §4.8：关闭群体分析时不出端，但内存队列仍要按 1 h 超时丢弃并计数，
    // 否则「开→入队→关」后残留批次会无限期驻留。
    drainMemoryOutbox(nowMs);
    // 方案 §4.3：清理超时未回的待写文案请求（worker 崩溃/信号丢失时不会自己回）。
    // v2.3：超时按「本次请求下发的预算 + 宽限」判，而不是写死 15 秒——
    // 设置页可以调到 30/60/120 秒，写死会让长预算请求先被丢掉、worker 白算。
    if (!pendingAdvice_.isEmpty()) {
        for (auto it = pendingAdvice_.begin(); it != pendingAdvice_.end();) {
            const int budget = it->timeoutMs > 0 ? it->timeoutMs
                                                 : AdviceTextWriter::kDefaultTimeoutMs;
            if (nowMs - it->requestedAtMs
                <= static_cast<qint64>(budget) + kPendingAdviceGraceMs) {
                ++it;
                continue;
            }
            qWarning("advice: pending request %s timed out (metric pending, user=%s)",
                     qPrintable(it.key()), qPrintable(it->userKey.left(8)));
            emit adviceResultReady(it->userKey, ipc::failure(
                it->requestId, QStringLiteral("TIMEOUT"),
                QStringLiteral("advice text generation timed out")));
            it = pendingAdvice_.erase(it);
        }
    }
    // 方案 §5.2：status/cmd/ack 三条主题与群体分析开关无关，先保证 MQTT 在线。
    outboxSender_.tick(nowMs);
    if (!groupAnalyticsEnabled_) return;
    // v2.3：5 分钟结算不能只靠 record 到达触发。模块停报时最后一批桶原先会一直
    // 压在内存里，等不到新数据就永远出不了端；这里在 60 秒节拍里补一次到期结算
    // （flush 内部仍按 flushDue 做 5 分钟节流）。
    if (serverSide_.enabled()) serverSide_.flush(store_, nowMs, false);
    outboxSender_.flush(analytics_, nowMs);
}

void HypervisorEngine::dropSubjectFromMemoryOutbox(const QString &subject)
{
    const QString prefix = subject.left(16);
    for (auto it = memoryOutbox_.begin(); it != memoryOutbox_.end();) {
        // 方案 §8.3：_subjects 在 aggregates[] 里（根字段兼容旧批次），与磁盘 outbox 同一口径。
        bool hit = false;
        for (const QJsonValue &candidate : it->second.value(QStringLiteral("_subjects")).toArray()) {
            if (candidate.toString() == prefix) {
                hit = true;
                break;
            }
        }
        if (!hit) {
            for (const QJsonValue &aggregateValue :
                 it->second.value(QStringLiteral("aggregates")).toArray()) {
                for (const QJsonValue &candidate :
                     aggregateValue.toObject().value(QStringLiteral("_subjects")).toArray()) {
                    if (candidate.toString() == prefix) {
                        hit = true;
                        break;
                    }
                }
                if (hit) break;
            }
        }
        if (hit) {
            it = memoryOutbox_.erase(it);
            ++outboxDropped_;
        } else {
            ++it;
        }
    }
}

void HypervisorEngine::drainMemoryOutbox(qint64 nowMs)
{
    const qint64 cutoff = nowMs - 3600000LL;
    for (auto it = memoryOutbox_.begin(); it != memoryOutbox_.end();) {
        if (it->first < cutoff) {
            ++outboxDropped_;
            it = memoryOutbox_.erase(it);
            continue;
        }
        if (!groupAnalyticsEnabled_) {
            ++it;  // 关闭期间只保留，不回写表
            continue;
        }
        if (analytics_.enqueueOutbox(QStringLiteral("telemetry"), it->second, nowMs)) {
            it = memoryOutbox_.erase(it);
            continue;
        }
        ++it;
    }
}

void HypervisorEngine::setModulesDir(const QString &dir)
{
    modulesDir_ = dir;
    schemaCache_.clear();
    schemaPaths_.clear();
}

const DataSchema *HypervisorEngine::schemaForModule(int moduleId)
{
    if (moduleId <= 0 || moduleId > 255 || modulesDir_.isEmpty()) return nullptr;
    QString path = modulesDir_ + QStringLiteral("/%1/manifest.json").arg(moduleId);
    if (!QFileInfo::exists(path)) {
        const auto remembered = schemaPaths_.constFind(moduleId);
        if (remembered != schemaPaths_.constEnd() && QFileInfo::exists(*remembered)) {
            path = *remembered;
        } else {
            // 签名包按 <sha256>/ 安装（package_tool.py），manifest 不在 <moduleId>/ 下；
            // 扫一层按 module_id 匹配，找到后记住路径。
            path.clear();
            const QDir root(modulesDir_);
            for (const QString &dir : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                const QString candidate = root.filePath(dir + QStringLiteral("/manifest.json"));
                QFile manifestFile(candidate);
                if (!manifestFile.open(QIODevice::ReadOnly)) continue;
                const QJsonObject manifest =
                    QJsonDocument::fromJson(manifestFile.readAll()).object();
                if (manifest.value(QStringLiteral("module_id")).toInt() == moduleId) {
                    path = candidate;
                    schemaPaths_.insert(moduleId, path);
                    break;
                }
            }
            if (path.isEmpty()) {
                schemaCache_.remove(moduleId);
                schemaPaths_.remove(moduleId);
                return nullptr;
            }
        }
    }
    const QFileInfo info(path);
    if (!info.isFile()) {
        schemaCache_.remove(moduleId);
        return nullptr;
    }
    const qint64 mtime = info.lastModified().toMSecsSinceEpoch();
    const auto cached = schemaCache_.constFind(moduleId);
    if (cached != schemaCache_.constEnd() && cached->first == mtime) {
        return cached->second.isValid() ? &cached->second : nullptr;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        schemaCache_.insert(moduleId, qMakePair(mtime, DataSchema{}));
        return nullptr;
    }
    QJsonParseError parseError{};
    const QJsonObject manifest = QJsonDocument::fromJson(file.readAll(), &parseError).object();
    if (parseError.error != QJsonParseError::NoError) {
        qWarning("hypervisor: module %d manifest unreadable: %s", moduleId,
                 qPrintable(parseError.errorString()));
        schemaCache_.insert(moduleId, qMakePair(mtime, DataSchema{}));
        return nullptr;
    }
    QString schemaError;
    const DataSchema schema = DataSchema::parseManifest(manifest, &schemaError);
    if (!schema.isValid()) {
        qWarning("hypervisor: module %d data_schema invalid: %s", moduleId,
                 qPrintable(schemaError));
        schemaCache_.insert(moduleId, qMakePair(mtime, DataSchema{}));
        return nullptr;
    }
    schemaCache_.insert(moduleId, qMakePair(mtime, schema));
    return &schemaCache_[moduleId].second;
}

QString HypervisorEngine::schemaRejection(const RecordInput &input)
{
    const DataSchema *schema = schemaForModule(input.moduleId);
    const QStringList legacyFields = legacyRecordFields(input.record);
    const bool legacyRecord = !legacyFields.isEmpty();
    if (schema) {
        const auto record = schema->record(input.record);
        if (record) {
            const QString error = schema->validateRecord(input.record, input.payload);
            if (!error.isEmpty()) return error;
        } else if (legacyRecord) {
            for (auto it = input.payload.begin(); it != input.payload.end(); ++it) {
                if (!legacyFields.contains(it.key()))
                    return QStringLiteral("SCHEMA_UNKNOWN_FIELD:%1").arg(it.key());
            }
        } else {
            return QStringLiteral("SCHEMA_UNKNOWN_RECORD");
        }
    } else if (!legacyRecord && requireModuleSchema_) {
        // 生产 fail-closed：未安装/无法解析 manifest 的 module_id 不能跳过二验。
        return QStringLiteral("SCHEMA_UNAVAILABLE");
    }
    return {};
}

void HypervisorEngine::setAnalyticsPath(const QString &path)
{
    analytics_.close();
    if (path.isEmpty() || !identity_.valid()) return;
    QString error;
    if (!analytics_.open(path, identity_.analyticsKey(), &error))
        qWarning("hypervisor: analytics.db open failed: %s", qPrintable(error));
    serverSide_.setAnalytics(&analytics_);
}

bool HypervisorEngine::loadRulesFile(const QString &path, QString *error)
{
    return rules_.loadFile(path, error);
}

bool HypervisorEngine::loadRulesJson(const QJsonObject &root, QString *error)
{
    return rules_.loadJson(root, error);
}

bool HypervisorEngine::loadDefaultRules(QString *error)
{
    return rules_.loadJson(RuleEngine::defaultRulesJson(), error);
}

bool HypervisorEngine::configureIdentity(const QString &stateDir, QString *error)
{
    if (!identity_.loadOrCreate(stateDir, error)) return false;
    QString keyError;
    if (!identity_.writeDeviceKeyFile(&keyError))
        qWarning("hypervisor: device-key unavailable: %s", qPrintable(keyError));
    // 方案 §4.2：analytics.db 的密钥派生自 device_salt，salt 变了必须重开。
    openAnalytics(stateDir);
    // v2.3：夜间推理的最近登录用户假名持久化在 state-dir；重启后继续。
    loadNightUsers();
    // 方案 §4.3：模型层可选；缺模型只告警，不影响规则路径。
    const QString modelsDir = qEnvironmentVariable("ORPI_HV_MODELS_DIR").trimmed().isEmpty()
        ? QStringLiteral("/opt/orange-pi-terminal/share/orange-pi-terminal/models/shared_student")
        : qEnvironmentVariable("ORPI_HV_MODELS_DIR").trimmed();
    QString modelError;
    if (model_.load(modelsDir + QStringLiteral("/shared_student_int8.orpi"),
                    modelsDir + QStringLiteral("/reference.json"), &modelError)) {
        qInfo("hypervisor: model layer ready (%s)", qPrintable(modelsDir));
        // 可选 per-metric head：存在就替换最后一层，不存在沿用通用 head。
        QString headError;
        if (QFileInfo::exists(modelsDir + QStringLiteral("/head_generic.orpi")))
            model_.loadHead(modelsDir + QStringLiteral("/head_generic.orpi"), &headError);
    } else {
        qWarning("hypervisor: model layer disabled: %s", qPrintable(modelError));
    }
    return true;
}

void HypervisorEngine::setEdgeConfig(const QUrl &endpoint, const QString &caFile,
                                     const QString &certFile, const QString &keyFile,
                                     const QString &certificatePin)
{
    // 从现有配置出发：setEdgeMqttConfig() 可能已经设好了 MQTT broker，这里
    // 只补 HTTPS 兜底端点。旧实现 new 一个空的 Config 再 setConfig，会把
    // mqttHost / 主题 / 证书整组抹掉——/etc/orange-pi-terminal/edge.json 存在时
    // main 会走这个分支，实测就是 hypervisor 起来后 MQTT 永远不连。
    OutboxSender::Config config = outboxSender_.config();
    config.endpoint = endpoint;
    config.caFile = caFile;
    config.certFile = certFile;
    config.keyFile = keyFile;
    // §8.4 证书固定：HTTPS 兜底出端也要能 pin。不透传的话 send() 只能退回
    // CA 校验（甚至系统 CA），等于这条路径没有固定。
    config.certificatePin = certificatePin;
    outboxSender_.setConfig(config);
}

void HypervisorEngine::setEdgeMqttConfig(const QString &host, quint16 port, const QString &topic,
                                         const QString &caFile, const QString &certFile,
                                         const QString &keyFile,
                                         const QString &certificatePin,
                                         const QString &statusTopic, const QString &cmdTopic,
                                         const QString &ackTopic)
{
    OutboxSender::Config config = outboxSender_.config();
    // linkState() 要按「到边的实际出口」判链路，记住 broker 地址。
    edgeMqttHost_ = host;
    config.mqttHost = host;
    config.mqttPort = port == 0 ? 8883 : port;
    config.mqttTopic = topic.isEmpty() ? QStringLiteral("orpi/ingest") : topic;
    config.mqttCaFile = caFile;
    config.mqttCertFile = certFile;
    config.mqttKeyFile = keyFile;
    config.mqttCertificatePin = certificatePin;
    // 方案 v2.3(1) §5.2：status（端→边 retained）、cmd / ack（边→端）。
    config.mqttStatusTopic = statusTopic;
    config.mqttCmdTopic = cmdTopic;
    config.mqttAckTopic = ackTopic;
    outboxSender_.setStatusProvider([this](bool online) { return statusPayload(online); });
    // cmd 主题进来的命令交给引擎执行；ping 由发送器自己回 status。
    QObject::connect(&outboxSender_, &OutboxSender::commandReceived, &outboxSender_,
                     [this](const QJsonObject &command) { handleEdgeCommand(command); });
    outboxSender_.setConfig(config);
}

QString HypervisorEngine::linkState() const
{
    // 边按 link ∈ {wifi, ethernet, offline} 显示链路。
    // 先看「到边的流量实际走哪个接口」：真 Pi 上 wlan0 是本地热点（operstate 恒为
    // up），到边却走 eth0——旧实现按 wlan0 优先，把有线直连误报成 wifi。
    const auto carrier = [](const QString &ifname) {
        QFile file(QStringLiteral("/sys/class/net/%1/operstate").arg(ifname));
        if (!file.open(QIODevice::ReadOnly)) return false;
        return QString::fromLatin1(file.readAll()).trimmed() == QLatin1String("up");
    };
    const auto kindOf = [](const QString &ifname) {
        if (ifname.startsWith(QLatin1String("wl"))) return QStringLiteral("wifi");
        if (ifname.startsWith(QLatin1String("en")) || ifname.startsWith(QLatin1String("eth")))
            return QStringLiteral("ethernet");
        if (QFileInfo::exists(QStringLiteral("/sys/class/net/%1/wireless").arg(ifname)))
            return QStringLiteral("wifi");
        return QStringLiteral("ethernet");
    };
    if (!edgeMqttHost_.isEmpty()) {
        QProcess ip;
        ip.start(QStringLiteral("ip"),
                 {QStringLiteral("-o"), QStringLiteral("route"), QStringLiteral("get"),
                  edgeMqttHost_});
        if (ip.waitForFinished(300)) {
            // 输出形如 "192.168.77.2 dev eth0 src 192.168.77.1 uid 1000"
            const QString out = QString::fromUtf8(ip.readAllStandardOutput());
            const QRegularExpressionMatch match =
                QRegularExpression(QStringLiteral("\\bdev\\s+(\\S+)")).match(out);
            if (match.hasMatch()) {
                const QString ifname = match.captured(1);
                if (carrier(ifname)) return kindOf(ifname);
            }
        }
    }
    // 兜底：路由查不到（无 ip 命令 / 边地址是域名）时，按默认路由的两张网卡判。
    const QString wifi = qEnvironmentVariable("ORPI_HV_LINK_WIFI_IF",
                                              QStringLiteral("wlan0"));
    const QString eth = qEnvironmentVariable("ORPI_HV_LINK_ETH_IF",
                                             QStringLiteral("eth0"));
    if (carrier(eth)) return QStringLiteral("ethernet");
    if (carrier(wifi)) return QStringLiteral("wifi");
    return QStringLiteral("offline");
}

QByteArray HypervisorEngine::statusPayload(bool online)
{
    // 方案 §5.2 / 附录 C：orpi.status.v1 —— 在线、版本、模块列表、队列深度。
    // retained 发布，所以只放设备级信息，不含任何用户数据。
    const qint64 nowMs = currentTimeMs();
    QVector<int> moduleIds;
    for (const FeatureSnapshot &snapshot : store_.allSnapshots(nowMs)) {
        for (const MetricFeature &metric : snapshot.metrics) {
            if (metric.moduleId <= 0 || moduleIds.contains(metric.moduleId)) continue;
            moduleIds.append(metric.moduleId);
        }
    }
    std::sort(moduleIds.begin(), moduleIds.end());
    QJsonArray modules;
    for (const int id : moduleIds) modules.append(id);
    const OutboxSender::Config config = outboxSender_.config();
    const int queueDepth = analytics_.isOpen() ? analytics_.pendingOutboxCount(nowMs)
                                               : int(memoryOutbox_.size());
    const QString version = QCoreApplication::applicationVersion();
    const QJsonObject payload{
        {QStringLiteral("schema"), QStringLiteral("orpi.status.v1")},
        // 边仓 orpi.status.v1 的字段名是 fw / version / online / link / queue_depth / modules；
        // device_id / ts_ms 是端侧附加字段（边的 schema 允许额外字段，edge_id 由边自己按连接补）。
        {QStringLiteral("device_id"), config.deviceId},
        {QStringLiteral("online"), online},
        {QStringLiteral("fw"), version},
        {QStringLiteral("version"), version},
        {QStringLiteral("link"), linkState()},
        {QStringLiteral("modules"), modules},
        {QStringLiteral("queue_depth"), queueDepth},
        // 聚合器状态：让边解释「连上了但暂无数据」到底是聚合关闭、k 不足、
        // 样本不足还是根本没数据；只放计数与原因枚举，不含任何用户数据。
        // enabled 要连群体分析总开关一起看：outbox 路径存在不代表正在出数据。
        {QStringLiteral("agg"), QJsonObject{
            {QStringLiteral("enabled"), groupAnalyticsEnabled_ && serverSide_.enabled()},
            {QStringLiteral("k"), serverSide_.anonymityK()},
            {QStringLiteral("emitted"), serverSide_.emittedBatches()},
            {QStringLiteral("suppressed"), serverSide_.suppressedBuckets()},
            {QStringLiteral("reason"), groupAnalyticsEnabled_ && serverSide_.enabled()
                 ? serverSide_.lastSuppressedReason()
                 : QStringLiteral("disabled")},
        }},
        {QStringLiteral("uptime_s"),
         static_cast<double>((nowMs - (startedAtMs_ > 0 ? startedAtMs_ : nowMs)) / 1000)},
        {QStringLiteral("ts_ms"), static_cast<double>(nowMs)},
    };
    return QJsonDocument(payload).toJson(QJsonDocument::Compact);
}

void HypervisorEngine::shutdownEdge()
{
    outboxSender_.publishOfflineStatus();
    outboxSender_.setStatusProvider(nullptr);
}

void HypervisorEngine::handleEdgeCommand(const QJsonObject &command)
{
    const QString name = command.value(QStringLiteral("cmd")).toString();
    if (name == QLatin1String("report_now")) {
        const QString reason = command.value(QStringLiteral("reason"))
                                   .toString(QStringLiteral("manual")).trimmed().toLower();
        reportNow(reason.isEmpty() ? QStringLiteral("manual") : reason,
                  QDateTime::currentMSecsSinceEpoch());
        qInfo("hypervisor cmd: report_now executed");
        return;
    }
    if (name == QLatin1String("set_cadence")) {
        // 边仓 orpi.cmd.v1 的字段是 seconds；interval_s 是早期端侧草稿，保留兼容。
        int seconds = command.value(QStringLiteral("seconds")).toInt(0);
        if (seconds <= 0) seconds = command.value(QStringLiteral("interval_s")).toInt(0);
        if (seconds <= 0) {
            qWarning("hypervisor cmd: set_cadence without interval_s, ignored");
            return;
        }
        serverSide_.setFlushIntervalMs(qint64(seconds) * 1000);
        qInfo("hypervisor cmd: set_cadence %d s (clamped to %lld ms)", seconds,
              static_cast<long long>(serverSide_.flushIntervalMs()));
        return;
    }
    // ping 在发送器里已经用一次 status 应答，这里只记一行。
    if (name == QLatin1String("ping")) return;
    qWarning("hypervisor cmd: unknown command '%s'", qPrintable(name));
}

void HypervisorEngine::setDeviceIdentity(const QString &deviceId, const QString &edgeId)
{
    // 只影响 status/cmd/ack 与建议归属校验；聚合器的身份仍由 setServerSideOutbox 给。
    // edgeId 只在 --outbox 跟踪上云时才需要（telemetry 的 edge_id），由
    // setServerSideOutbox() 传下去；没有 --outbox 时这里用不到，保留参数是为了
    // 调用点语义完整（main 始终同时持有 deviceId/edgeId）。
    Q_UNUSED(edgeId);
    outboxSender_.setIdentity(deviceId);
}

void HypervisorEngine::setServerSideOutbox(const QString &path, const QString &deviceId,
                                           const QString &edgeId)
{
    serverSide_.setOutbox(path, deviceId, edgeId);
    // 明文 JSONL 仅联调时显式开启；默认只走 SQLCipher 的 outbox 表。
    serverSide_.setJsonlEnabled(qEnvironmentVariableIsSet("ORPI_HV_OUTBOX_JSONL"));
    // 方案 §4.6-4：MQTT/HTTPS 返回建议按同一身份校验。
    outboxSender_.setIdentity(deviceId);
    serverSide_.setAnalytics(&analytics_);
}

bool HypervisorEngine::hasRawIdentityField(const QJsonObject &payload, QString *field)
{
    // 递归检查：FeatureStore::flattenPayload() 会把嵌套对象展开成
    // "meta.userid"、"profile.phone" 这类度量名进入特征库，若只查顶层 key，
    // 身份数字会以均值/斜率形式进聚合并按 k≥5 出端（§8.1「0 漏网」不成立）。
    for (auto it = payload.constBegin(); it != payload.constEnd(); ++it) {
        const QString key = it.key().toLower();
        if (kRawIdentityKeys.contains(key)) {
            if (field) *field = it.key();
            return true;
        }
        if (it.value().isObject()) {
            if (hasRawIdentityField(it.value().toObject(), field)) return true;
        } else if (it.value().isArray()) {
            for (const QJsonValue &entry : it.value().toArray()) {
                if (entry.isObject() && hasRawIdentityField(entry.toObject(), field))
                    return true;
            }
        }
    }
    return false;
}

void HypervisorEngine::registerSubject(const QString &subject, const QString &userId)
{
    if (subject.isEmpty() || userId.isEmpty()) return;
    // 只留 userId 的二次摘要（SHA-256 前 8 字节），不存明文，碰撞检测同样有效。
    // 仅内存保存 subject→userId，供夜间自动建议向访问策略查询审批；不落盘。
    userIdBySubject_.insert(subject, userId);
    const QByteArray fingerprint =
        QCryptographicHash::hash(userId.toUtf8(), QCryptographicHash::Sha256).left(8);
    const auto it = subjectFingerprints_.constFind(subject);
    if (it == subjectFingerprints_.constEnd()) {
        subjectFingerprints_.insert(subject, fingerprint);
        quality_.subjectsSeen += 1;
        return;
    }
    if (it.value() != fingerprint) {
        quality_.subjectCollisions += 1;
        qWarning().noquote() << "hv subject collision: prefix maps to a second user";
    }
}

QString HypervisorEngine::accessError(const QString &userKey, const QString &userId,
                                      int moduleId, const QString &moduleInstance) const
{
    if (accessPolicy_) return accessPolicy_(userKey, userId, moduleId, moduleInstance).trimmed();
    if (!accessPolicyFromHost_) return {};
    // 主机通过 access.set 推送的授权表：按 userId + module_id + module_instance。
    // 夜间自动建议只带 userKey，用会话期间登记的内存映射找回 userId；找不到就
    // fail-closed（重启后该用户尚未登录过，无法确认审批状态）。
    QString principal = userId;
    if (principal.isEmpty()) principal = userIdBySubject_.value(userKey);
    if (principal.isEmpty()) return QStringLiteral("MODULE_ACCESS_UNBOUND");
    const auto grants = accessGrants_.constFind(principal);
    if (grants == accessGrants_.constEnd())
        return QStringLiteral("MODULE_ACCESS_NOT_APPROVED");
    const QString module = QString::number(moduleId);
    if (grants->contains(module + QLatin1Char('|') + moduleInstance)
        || grants->contains(module + QLatin1Char('|')))
        return {};
    return QStringLiteral("MODULE_ACCESS_NOT_APPROVED");
}

QJsonObject HypervisorEngine::accessSet(const QJsonObject &params, Session *session)
{
    if (!session || !session->bound)
        return ipc::failure(QString(), QStringLiteral("NO_SESSION"), QStringLiteral("hello required"));
    const QJsonValue grantsValue = params.value(QStringLiteral("grants"));
    if (!grantsValue.isArray())
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"),
                            QStringLiteral("grants must be an array"));
    const QJsonArray grantsArray = grantsValue.toArray();
    if (grantsArray.size() > 4096)
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"),
                            QStringLiteral("too many grants"));
    QHash<QString, QSet<QString>> next;
    int users = 0;
    int entries = 0;
    for (const QJsonValue &value : grantsArray) {
        if (!value.isObject())
            return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"),
                                QStringLiteral("grant must be an object"));
        const QJsonObject grant = value.toObject();
        const QString userId = grant.value(QStringLiteral("user_id")).toString().trimmed();
        const int moduleId = grant.value(QStringLiteral("module_id")).toInt();
        const QString instance = grant.value(QStringLiteral("instance")).toString().trimmed();
        if (userId.isEmpty() || userId.size() > 128 || moduleId <= 0 || moduleId > 255
            || (!instance.isEmpty() && !kInstanceRe.match(instance).hasMatch()))
            return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"),
                                QStringLiteral("invalid grant"));
        auto &bucket = next[userId];
        if (bucket.isEmpty()) ++users;
        bucket.insert(QString::number(moduleId) + QLatin1Char('|') + instance);
        ++entries;
    }
    accessGrants_ = next;
    accessPolicyFromHost_ = true;
    return ipc::success(QString(), QJsonObject{
        {QStringLiteral("users"), users},
        {QStringLiteral("grants"), entries},
    });
}

FeatureSnapshot HypervisorEngine::filterSnapshotForAccess(const QString &userKey,
                                                          const QString &userId,
                                                          const FeatureSnapshot &snapshot,
                                                          const QString &requiredInstance,
                                                          QString *firstError) const
{
    if (!accessPolicy_ && !accessPolicyFromHost_ && requiredInstance.isEmpty()) return snapshot;
    FeatureSnapshot out;
    out.userKey = snapshot.userKey;
    out.generatedAtMs = snapshot.generatedAtMs;
    for (const MetricFeature &metric : snapshot.metrics) {
        // 按设备实例限定：advise/record 的自动建议只使用该实例的特征，避免
        // 同一 module_id 的其它实例（可能已撤销授权）数据混入。
        if (!requiredInstance.isEmpty() && !metric.moduleInstance.isEmpty()
            && metric.moduleInstance != requiredInstance)
            continue;
        if (accessPolicy_ || accessPolicyFromHost_) {
            const QString error = accessError(userKey, userId, metric.moduleId,
                                              metric.moduleInstance);
            if (!error.isEmpty()) {
                if (firstError && firstError->isEmpty()) *firstError = error;
                continue;
            }
        }
        out.metrics.append(metric);
    }
    return out;
}

void HypervisorEngine::resetQualityCounters()
{
    quality_ = QualityCounters{};
    subjectFingerprints_.clear();
    serverSide_.resetQualityStats();
}

QJsonObject HypervisorEngine::qualityReport() const
{
    QJsonObject rejected;
    QStringList codes = quality_.rejected.keys();
    codes.sort();
    qint64 rejectedTotal = 0;
    for (const QString &code : codes) {
        const qint64 count = quality_.rejected.value(code);
        rejected.insert(code, static_cast<double>(count));
        rejectedTotal += count;
    }
    QJsonObject kDistribution;
    const QHash<int, int> histogram = serverSide_.kHistogram();
    QList<int> ks = histogram.keys();
    std::sort(ks.begin(), ks.end());
    for (int k : ks) kDistribution.insert(QString::number(k), histogram.value(k));
    return QJsonObject{
        {QStringLiteral("records"), QJsonObject{
            {QStringLiteral("accepted"), static_cast<double>(quality_.accepted)},
            {QStringLiteral("rejected_total"), static_cast<double>(rejectedTotal)},
            {QStringLiteral("rejected"), rejected},
        }},
        // 方案 §8.1：非 0 即为隐私事故，验收要求恒为 0。
        {QStringLiteral("raw_field_blocked"), static_cast<double>(quality_.rawFieldBlocked)},
        {QStringLiteral("subject"), QJsonObject{
            {QStringLiteral("seen"), static_cast<double>(quality_.subjectsSeen)},
            {QStringLiteral("collisions"), static_cast<double>(quality_.subjectCollisions)},
        }},
        // 方案 §11.4：k 值分布，验收要求 k≥5 的桶占比 ≥0.9。
        {QStringLiteral("k"), QJsonObject{
            {QStringLiteral("emitted_batches"), serverSide_.emittedBatches()},
            {QStringLiteral("suppressed_buckets"), serverSide_.suppressedBuckets()},
            // 方案 §11.4：空态 ratio=0 时用 decisions 区分「没数据」与「真的不达标」。
            {QStringLiteral("decisions"),
             serverSide_.emittedBatches() + serverSide_.suppressedBuckets()},
            {QStringLiteral("gte5_ratio"), serverSide_.kGte5Ratio()},
            {QStringLiteral("histogram"), kDistribution},
        }},
    };
}

QJsonObject HypervisorEngine::hello(const QJsonObject &params, Session *session, qint64 nowMs)
{
    if (!session) return ipc::failure(QString(), QStringLiteral("INTERNAL"), QStringLiteral("no session"));
    // 方案 §4.1：持连接方可以在 exp 到期前重发 hello 续期。
    // 旧实现直接 already bound，宿主 20 h 重握手必失败 → 24 h 后全链路 NO_SESSION。
    // 已绑定的会话可以被新的 hello 重新绑定（用户切换 / 迟到重连都靠它）。
    // 「无签名 hello 换掉已登录用户」已由上面的 requireHelloSignature_ 检查挡住：
    // 默认强制签名时，无签名的 hello 根本到不了这里。
    if (session->bound) *session = Session{};
    // 方案 §4.1：{session, uid, exp, sig}；旧宿主只发 user_id，未强制签名时继续接受。
    QString userId = params.value(QStringLiteral("uid")).toString().trimmed();
    if (userId.isEmpty()) userId = params.value(QStringLiteral("user_id")).toString().trimmed();
    if (userId.isEmpty() || userId.size() > 128)
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("uid required"));
    const QString sessionId = params.value(QStringLiteral("session")).toString().trimmed();
    const qint64 exp = static_cast<qint64>(params.value(QStringLiteral("exp")).toDouble(0));
    const QString sig = params.value(QStringLiteral("sig")).toString().trimmed().toLower();
    const bool signedHello = !sig.isEmpty();
    if (requireHelloSignature_ && !signedHello)
        return ipc::failure(QString(), QStringLiteral("NOT_AUTHORIZED"),
                            QStringLiteral("hello signature required"));
    if (signedHello) {
        if (!identity_.valid())
            return ipc::failure(QString(), QStringLiteral("NOT_AUTHORIZED"),
                                QStringLiteral("device key unavailable"));
        if (!kSessionRe.match(sessionId).hasMatch())
            return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"),
                                QStringLiteral("invalid session"));
        if (exp <= 0)
            return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"),
                                QStringLiteral("exp required"));
        if (exp < nowMs - kHelloSkewMs)
            return ipc::failure(QString(), QStringLiteral("NOT_AUTHORIZED"),
                                QStringLiteral("hello expired"));
        if (exp > nowMs + kHelloMaxTtlMs)
            return ipc::failure(QString(), QStringLiteral("NOT_AUTHORIZED"),
                                QStringLiteral("hello exp too far"));
        if (!DeviceIdentity::verifyHello(identity_.deviceKey(), sessionId, userId, exp, sig))
            return ipc::failure(QString(), QStringLiteral("NOT_AUTHORIZED"),
                                QStringLiteral("bad hello signature"));
    }
    const QJsonArray versions = params.value(QStringLiteral("protocol_versions")).toArray();
    bool supported = versions.isEmpty();
    for (const QJsonValue &version : versions)
        if (version.toInt() == ipc::kProtocolVersion) supported = true;
    if (!supported)
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"),
                            QStringLiteral("protocol version unsupported"));
    // 方案 §4.2/§8.2：subject = HMAC-SHA256(device_salt, userId)[0:8]（16 hex / 64-bit）。
    // device-salt 不可用时**不回退**：无盐 SHA-256(userId) 可被任何人反算，
    // 且三台设备对同一 userId 会得到相同假名，假名化等于失效。按 fail-closed
    // 拒绝绑定会话，让运维看到明确错误，而不是静默降级。
    if (!identity_.valid())
        return ipc::failure(QString(), QStringLiteral("NOT_AUTHORIZED"),
                            QStringLiteral("device-salt unavailable: refusing salted pseudonym fallback"));
    session->userKey = identity_.subjectFor(userId);
    // 夜间自动推理在没有新会话时沿用最近一次登录的 subject（只存假名，不存明文 userId）。
    lastUserKey_ = session->userKey;
    // v2.3：把最近登录用户假名持久化，重启后夜间推理仍能继续（多用户按最近优先）。
    rememberNightUser(session->userKey);
    // 方案 §11.4「subject 碰撞 0（64-bit）」：每次会话绑定登记一次，检测前缀冲突。
    registerSubject(session->userKey, userId);
    session->locale = localeOf(params.value(QStringLiteral("locale")));
    session->sessionId = sessionId.isEmpty() ? ipc::newId() : sessionId;
    session->userId = userId;
    // 只有签名会话按 exp 失效；旧形态（无签名）不引入 1 h 断连回归。
    session->expiresAtMs = signedHello ? exp : 0;
    session->signedHello = signedHello;
    session->bound = true;
    return ipc::success(QString(), QJsonObject{
        {QStringLiteral("server"), QStringLiteral("mt-hypervisor")},
        {QStringLiteral("protocol"), ipc::kProtocolVersion},
        {QStringLiteral("capabilities"),
         QJsonArray{QStringLiteral("record"), QStringLiteral("advise"),
                    QStringLiteral("advice.req"), QStringLiteral("advice.history"),
                    QStringLiteral("features.req"),
                    QStringLiteral("db.grant"), QStringLiteral("report.now"),
                    QStringLiteral("privacy.set"), QStringLiteral("privacy.delete"),
                    QStringLiteral("health"), QStringLiteral("hello.sig"),
                    QStringLiteral("frag")}},
        {QStringLiteral("locale"), session->locale},
        {QStringLiteral("session"), session->sessionId},
        {QStringLiteral("expires_at"), static_cast<double>(session->expiresAtMs)},
        {QStringLiteral("signed"), signedHello},
    });
}

QJsonObject HypervisorEngine::record(const QJsonObject &params, Session *session, qint64 nowMs)
{
    // 方案 §11.4：所有拒收按错误码计数，health 暴露给验收。
    const auto reject = [this](const QString &code, const QString &detail) {
        quality_.rejected[code] += 1;
        return ipc::failure(QString(), code, detail.isEmpty() ? code : detail);
    };
    if (!session || !session->bound)
        return reject(QStringLiteral("NO_SESSION"), QStringLiteral("hello required"));
    if (session->expiresAtMs > 0 && nowMs > session->expiresAtMs)
        return reject(QStringLiteral("NO_SESSION"), QStringLiteral("session expired"));
    if (rules_.ruleCount() == 0)
        return reject(QStringLiteral("INTERNAL"), QStringLiteral("rules not loaded"));
    RecordInput input;
    input.record = params.value(QStringLiteral("record")).toString().trimmed();
    input.moduleId = params.value(QStringLiteral("module_id")).toInt();
    // 方案 §4.1 用 instance；旧宿主写 module_instance，两者都接受。
    input.moduleInstance = params.value(QStringLiteral("instance")).toString().trimmed();
    if (input.moduleInstance.isEmpty())
        input.moduleInstance = params.value(QStringLiteral("module_instance")).toString().trimmed();
    input.source = params.value(QStringLiteral("source")).toString(QStringLiteral("host")).trimmed();
    if (!kRecordRe.match(input.record).hasMatch() || input.record.size() > 128)
        return reject(QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("invalid record name"));
    if (input.moduleId <= 0 || input.moduleId > 255)
        return reject(QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("invalid module_id"));
    if (!kInstanceRe.match(input.moduleInstance).hasMatch())
        return reject(QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("invalid instance"));
    // 访问门控（§4）：未获批准/已撤销/无主的设备实例不得写入特征库或产出自动建议。
    // 策略按 userKey + userId + module_id + module_instance 判定，不只 module_id。
    const QString recordAccess = accessError(session->userKey, session->userId,
                                              input.moduleId, input.moduleInstance);
    if (!recordAccess.isEmpty())
        return reject(recordAccess, QStringLiteral("module access denied"));
    // 方案 §4.1：kind 与 schema_version 必须随记录上报，daemon 侧再验一次。
    input.kind = params.value(QStringLiteral("kind")).toString(QStringLiteral("sample"))
                     .trimmed().toLower();
    if (!kRecordKinds.contains(input.kind))
        return reject(QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("invalid kind"));
    const QJsonValue schemaVersion = params.value(QStringLiteral("schema_version"));
    input.schemaVersion = schemaVersion.isDouble()
        ? QString::number(schemaVersion.toInt())
        : schemaVersion.toString(QStringLiteral("1")).trimmed();
    if (!kSchemaVersionRe.match(input.schemaVersion).hasMatch())
        return reject(QStringLiteral("INVALID_ARGUMENT"),
                            QStringLiteral("invalid schema_version"));
    // recorded_at 优先；兼容旧字段 ts_ms。
    const QJsonValue recordedAt = params.value(QStringLiteral("recorded_at"));
    if (recordedAt.isDouble())
        input.tsMs = static_cast<qint64>(recordedAt.toDouble());
    else if (params.value(QStringLiteral("ts_ms")).isDouble())
        input.tsMs = static_cast<qint64>(params.value(QStringLiteral("ts_ms")).toDouble());
    else
        return reject(QStringLiteral("INVALID_ARGUMENT"),
                            QStringLiteral("recorded_at required"));
    // 实时通道 24h；基线回填通道 7 天。窗口校验必须在调 FeatureStore 之前一致。
    const bool backfill = params.value(QStringLiteral("backfill")).toBool();
    const qint64 windowStart = nowMs - (backfill ? 7LL * 24 * 60 * 60 * 1000
                                                 : 24LL * 60 * 60 * 1000);
    if (input.tsMs <= 0 || input.tsMs > nowMs + 5LL * 60 * 1000 || input.tsMs < windowStart)
        return reject(QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("recorded_at outside window"));
    input.payload = params.value(QStringLiteral("payload")).toObject();
    qInfo().noquote() << "hv record in: module=" << input.moduleId << "record=" << input.record
                      << "ts=" << input.tsMs;
    // 方案 §8.1/§11.4「原始字段拦截 0 漏网」：身份/原始值字段一律在摄取侧拒收，
    // 即使包内 schema 声明了它们也不放行；计数供 health 的 quality 块断言。
    QString rawField;
    if (hasRawIdentityField(input.payload, &rawField)) {
        quality_.rawFieldBlocked += 1;
        qWarning().noquote() << "hv record raw identity field blocked:" << rawField;
        return reject(QStringLiteral("SCHEMA_RAW_IDENTITY_FIELD"), rawField);
    }
    // 方案 §4.2：按包内 schema 再验；§3.4：legacy record 用内置 legacy schema。
    const DataSchema *schema = schemaForModule(input.moduleId);
    const QStringList legacyFields = legacyRecordFields(input.record);
    const bool legacyRecord = !legacyFields.isEmpty();
    if (schema) {
        if (schema->record(input.record)) {
            const QString schemaError = schema->validateRecord(input.record, input.payload);
            if (!schemaError.isEmpty()) {
                const int separator = schemaError.indexOf(QLatin1Char(':'));
                const QString code = separator > 0 ? schemaError.left(separator) : schemaError;
                const QString detail = separator > 0 ? schemaError.mid(separator + 1) : QString();
                qInfo().noquote() << "hv record rejected:" << code << detail;
                return reject(code, detail);
            }
        } else if (legacyRecord) {
            for (auto it = input.payload.begin(); it != input.payload.end(); ++it) {
                if (!legacyFields.contains(it.key()))
                    return reject(QStringLiteral("SCHEMA_UNKNOWN_FIELD"),
                                        it.key());
            }
        } else {
            // 包内 schema 存在但没声明该 record：防篡改，必须拒绝。
            return reject(QStringLiteral("SCHEMA_UNKNOWN_RECORD"),
                                QStringLiteral("module schema does not declare record"));
        }
    } else if (!legacyRecord && requireModuleSchema_) {
        // 生产 fail-closed：未安装/无法解析 manifest 的 module_id 不能跳过二验。
        return reject(QStringLiteral("SCHEMA_UNAVAILABLE"),
                            QStringLiteral("module manifest not found"));
    }
    QString payloadError;
    if (!validatePayload(input.record, input.payload, &payloadError))
        return reject(QStringLiteral("INVALID_ARGUMENT"), payloadError);

    const FeatureStore::IngestResult ingested = store_.ingest(session->userKey, input, nowMs, backfill);
    if (!ingested.accepted)
        return reject(QStringLiteral("INVALID_ARGUMENT"), ingested.error);
    quality_.accepted += 1;

    QJsonObject result{{QStringLiteral("accepted"), true},
                       {QStringLiteral("record_id"), ipc::newId()},
                       {QStringLiteral("module_id"), input.moduleId},
                       {QStringLiteral("kind"), input.kind},
                       {QStringLiteral("schema_version"), input.schemaVersion},
                       {QStringLiteral("metrics"), QJsonArray::fromStringList(ingested.metrics)},
                       {QStringLiteral("inserted"), ingested.inserted},
                       {QStringLiteral("duplicates"), ingested.duplicates}};
    FeatureSnapshot snapshot = store_.snapshotForModule(session->userKey, input.moduleId, nowMs);
    QString recordPolicyError;
    snapshot = filterSnapshotForAccess(session->userKey, session->userId, snapshot,
                                       input.moduleInstance, &recordPolicyError);
    // 方案 §4.3 + 端侧性能约束：record 路径只跑规则；
    // 本地模型只在用户点「提建议」时经 advise 触发，避免 Pi 3B 被推理拖垮。
    const QVector<AdviceItem> items = rules_.evaluate(snapshot, input.moduleId, nowMs, session->locale, true);
    const int ruleCount = items.size();
    // record 路径只走规则（方案 §4.3：规则路径默认、纯 C++、<5 ms），模型判定在
    // user-side 的 advise() 里才参与。原来这里留了个恒空的 modelItems 和恒为
    // "rule" 的三元表达式，容易让人误以为模型建议会从这里落库。
    Q_UNUSED(ruleCount);
    if (!items.isEmpty()) {
        result.insert(QStringLiteral("advice"),
                      adviceFor(QString(), input.moduleId, items, nowMs, QStringLiteral("rule")));
        // v2.3：建议历史迁用户库后，设备库 advice 表停写。record 命中的规则建议
        // 由宿主在 record 响应里写进当前用户的用户库（去重口径在宿主侧）。
        // 设备库只保留「夜间未登录」的暂存（insertStagingAdvice）。
    }
    if (groupAnalyticsEnabled_ && serverSide_.enabled()) serverSide_.flush(store_, nowMs, false);
    return ipc::success(QString(), withAck(result));
}

void HypervisorEngine::onAdviceGenerated(const QString &requestId, const QString &userKey,
                                         const QHash<QString, AdviceTextWriter::Result> &results)
{
    Q_UNUSED(userKey);
    // 先记录本次真实结果，再处理业务——pending 可能已因超时被清掉（那时上面会
    // 早退），但 health 仍应反映「这个后端到底能不能写出文案」。
    QString textOrigin = QStringLiteral("rule_template");
    QString textReject;
    for (auto r = results.constBegin(); r != results.constEnd(); ++r) {
        if (r->ok && r->origin == QLatin1String("llama")) {
            textOrigin = QStringLiteral("llama");
            textReject.clear();
            break;
        }
        if (textReject.isEmpty()) textReject = r->rejectReason;
    }
    lastTextOrigin_ = textOrigin;
    lastTextReject_ = textReject;
    lastTextAtMs_ = currentTimeMs();
    if (textOrigin != QLatin1String("llama")) ++textFallbackCount_;

    auto it = pendingAdvice_.find(requestId);
    if (it == pendingAdvice_.end()) return;
    PendingAdvice pending = it.value();
    pendingAdvice_.erase(it);
    int rewritten = 0;
    for (AdviceItem &item : pending.items) {
        const auto result = results.constFind(item.metric);
        if (result == results.constEnd() || !result->ok) continue;
        item.text = result->text;
        // §4.3：领域建议是「低置信度补充」，不能被模型自己抬到规则建议之上。
        item.confidence = item.ruleId == QStringLiteral("model.domain")
                              ? qMin(result->confidence, 0.35)
                              : result->confidence;
        ++rewritten;
    }
    const qint64 nowMs = currentTimeMs();
    QJsonObject payload = ipc::success(
        ipc::newId(),
        withAck(QJsonObject{
            {QStringLiteral("status"), QStringLiteral("ok")},
            {QStringLiteral("request_id"), requestId},
            {QStringLiteral("advice"),
             adviceFor(requestId, pending.moduleId, pending.items, nowMs, pending.origin)},
            {QStringLiteral("rewritten"), rewritten},
            {QStringLiteral("elapsed_ms"), static_cast<double>(nowMs - pending.requestedAtMs)},
        }));
    emit adviceResultReady(pending.userKey, payload);
}

void HypervisorEngine::setNightAdvice(bool enabled, int startMinute, int endMinute)
{
    nightEnabled_ = enabled;
    // 允许跨零点（23:00 → 07:00）；非法输入回默认值，不拒绝调用。
    nightStartMinute_ = qBound(0, startMinute, 24 * 60 - 1);
    nightEndMinute_ = qBound(0, endMinute, 24 * 60 - 1);
    // 配置变化立即生效：清掉上一次的 30 min 节流窗口，用户打开开关马上能测到。
    lastNightRunMs_ = 0;
    lastNightResultMsByUser_.clear();
    lastNightTextByUser_.clear();
}

void HypervisorEngine::setNightUsers(int users)
{
    nightUsers_ = qBound(1, users, 5);
}

void HypervisorEngine::setNightUserKeys(const QStringList &userIds)
{
    nightUserKeys_.clear();
    if (!identity_.valid()) {
        // 没有 device-salt 就无法做假名，不下发也不猜：保持空 = 回退最近登录。
        saveNightUsers();
        return;
    }
    for (const QString &userId : userIds) {
        const QString key = identity_.subjectFor(userId);
        if (key.isEmpty()) continue;
        userIdBySubject_.insert(key, userId);
        if (nightUserKeys_.contains(key)) continue;
        nightUserKeys_.append(key);
        if (nightUserKeys_.size() >= 32) break;   // 防御上限
    }
    saveNightUsers();
}

QString HypervisorEngine::nightUsersPath() const
{
    if (!identity_.valid()) return {};
    return QFileInfo(identity_.saltPath()).absolutePath()
           + QStringLiteral("/night_users.json");
}

void HypervisorEngine::loadNightUsers()
{
    const QString path = nightUsersPath();
    if (path.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    nightUserKeys_.clear();
    for (const QJsonValue &value :
         doc.object().value(QStringLiteral("users")).toArray()) {
        const QString key = value.toString();
        if (key.isEmpty() || nightUserKeys_.contains(key)) continue;
        if (nightUserKeys_.size() >= 5) break;
        nightUserKeys_.append(key);
    }
}

void HypervisorEngine::saveNightUsers()
{
    const QString path = nightUsersPath();
    if (path.isEmpty()) return;
    QDir().mkpath(QFileInfo(path).absolutePath());
    QJsonArray array;
    for (const QString &key : nightUserKeys_) array.append(key);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    file.write(QJsonDocument(QJsonObject{{QStringLiteral("users"), array}})
                   .toJson(QJsonDocument::Compact));
    file.close();
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

void HypervisorEngine::rememberNightUser(const QString &userKey)
{
    if (userKey.isEmpty()) return;
    nightUserKeys_.removeAll(userKey);
    nightUserKeys_.prepend(userKey);
    while (nightUserKeys_.size() > 5) nightUserKeys_.removeLast();
    saveNightUsers();
}

bool HypervisorEngine::inQuietWindow(qint64 nowMs) const
{
    const QDateTime local = QDateTime::fromMSecsSinceEpoch(nowMs);
    const int minute = local.time().hour() * 60 + local.time().minute();
    // start == end 视为**空窗口**（夜间推理关闭），不是全天。
    // 原实现返回 true：用户在设置里把起止都填 23:00（想关掉或只想留一个时间点）
    // 会变成「全天都在做夜间推理并广播」，既耗电又刷建议。
    if (nightStartMinute_ == nightEndMinute_) return false;
    if (nightStartMinute_ < nightEndMinute_)
        return minute >= nightStartMinute_ && minute < nightEndMinute_;
    // 跨零点：23:00–07:00 视为 [23:00,24:00) ∪ [00:00,07:00)
    return minute >= nightStartMinute_ || minute < nightEndMinute_;
}

void HypervisorEngine::tickNightAdvice(qint64 nowMs)
{
    if (!nightEnabled_) return;
    if (!inQuietWindow(nowMs)) return;

    // v2.3：默认只服务最近登录用户；设置页可放宽到 3/5 个（按最近登录顺序）。
    // 没有持久化记录时退回 lastUserKey_（兼容旧行为）。
    const int limit = qBound(1, nightUsers_,
                             nightUserKeys_.isEmpty() ? 1 : nightUserKeys_.size());
    QStringList targets;
    if (nightUserKeys_.isEmpty()) {
        if (lastUserKey_.isEmpty()) return;
        targets.append(lastUserKey_);
    } else {
        for (int i = 0; i < nightUserKeys_.size() && targets.size() < limit; ++i)
            targets.append(nightUserKeys_.at(i));
    }
    if (targets.isEmpty()) return;

    // 静默时段内全局 30 min 一次：足够发现趋势，又不会把库刷满/反复弹通知。
    if (lastNightRunMs_ > 0 && nowMs - lastNightRunMs_ < 30LL * 60 * 1000) return;

    bool produced = false;
    for (const QString &userKey : targets) {
        FeatureSnapshot snapshot = store_.snapshotForModule(userKey, 0, nowMs);
        if (accessPolicy_ || accessPolicyFromHost_) {
            // 夜间没有登录会话：用内存里的 subject→userId（重启后可能为空）让
            // 策略按当前审批状态判定；被撤销/未批准的实例不产出自动建议。
            const QString userId = userIdBySubject_.value(userKey);
            snapshot = filterSnapshotForAccess(userKey, userId, snapshot, QString(), nullptr);
            if (snapshot.metrics.isEmpty()) continue;
        }
        QVector<AdviceItem> items =
            rules_.evaluate(snapshot, 0, nowMs, QStringLiteral("zh"), false, {});
        // 夜间也跑本地小模型判定（shared_student / trend-mlp），
        // 不再只有规则；模型可用时 result.risk/confidence 来自模型。
        const QVector<AdviceItem> modelItems = modelAdvice(snapshot, 0, nowMs, items, nullptr);
        items += modelItems;
        if (items.isEmpty()) continue;

        // 一个用户可能同时命中多个模块（盆栽 80 / 护栏 81）。旧实现只发
        // items.first()，双模块夜里永远只看到一条；这里每个模块各取第一条。
        QMap<int, AdviceItem> perModule;
        for (const AdviceItem &item : items) {
            int itemModuleId = 0;
            for (const MetricFeature &metric : snapshot.metrics) {
                if (metric.metric == item.metric) { itemModuleId = metric.moduleId; break; }
            }
            if (itemModuleId <= 0) continue;
            if (!perModule.contains(itemModuleId))
                perModule.insert(itemModuleId, item);
        }
        if (perModule.isEmpty()) continue;

        for (auto it = perModule.constBegin(); it != perModule.constEnd(); ++it) {
            const int moduleId = it.key();
            const AdviceItem &item = it.value();
            const QString dedupeKey = userKey + QLatin1Char('|') + QString::number(moduleId);
            const qint64 lastResult = lastNightResultMsByUser_.value(dedupeKey, 0);
            if (item.text == lastNightTextByUser_.value(dedupeKey) && lastResult > 0
                && nowMs - lastResult < 6LL * 60 * 60 * 1000) {
                continue;
            }
            lastNightTextByUser_.insert(dedupeKey, item.text);
            lastNightResultMsByUser_.insert(dedupeKey, nowMs);

            const double confidence = item.confidence > 0.0 ? item.confidence : 0.6;
            const QString ruleId = item.ruleId.isEmpty()
                ? QStringLiteral("night.auto") : item.ruleId;
            // 夜间推理在未登录时无法访问用户库，先写暂存；宿主登录后取走写用户库。
            AdviceItem stored;
            stored.text = item.text;
            stored.risk = item.risk;
            stored.confidence = confidence;
            stored.ruleId = ruleId;
            stored.metric = item.metric;
            if (analytics_.isOpen())
                analytics_.insertStagingAdvice(userKey, moduleId, stored,
                                               QStringLiteral("rule"), nowMs);

            QJsonArray adviceItems;
            adviceItems.append(QJsonObject{
                {QStringLiteral("text"), item.text},
                {QStringLiteral("risk"), item.risk},
                {QStringLiteral("confidence"), confidence},
                {QStringLiteral("metric"), item.metric},
                {QStringLiteral("rule_id"), ruleId},
                {QStringLiteral("generated_at"), static_cast<double>(nowMs)},
            });
            const QJsonObject advice{
                {QStringLiteral("schema"), QStringLiteral("orpi.advice.v1")},
                {QStringLiteral("module_id"), moduleId},
                {QStringLiteral("request_id"), ipc::newId()},
                {QStringLiteral("items"), adviceItems},
                {QStringLiteral("source"), QStringLiteral("local")},
                {QStringLiteral("origin"), QStringLiteral("night")},
                {QStringLiteral("night"), true},
                {QStringLiteral("generated_at"), static_cast<double>(nowMs)},
            };
            qInfo("night advice: broadcast module=%d risk=%s user=%s rule=%s",
                  moduleId, qPrintable(item.risk), qPrintable(userKey.left(8)),
                  qPrintable(ruleId));
            emit adviceBroadcast(userKey, ipc::success(
                ipc::newId(),
                withAck(QJsonObject{
                    {QStringLiteral("status"), QStringLiteral("ok")},
                    {QStringLiteral("night"), true},
                    {QStringLiteral("advice"), advice},
                    {QStringLiteral("edge_reachable"), outboxSender_.mqttSubscribed()},
                })));
            produced = true;
        }
    }
    // 必须放在「确认有结果」之后：否则启动早期无数据的那次 tick 会把窗口占满。
    if (produced) lastNightRunMs_ = nowMs;
}

QJsonObject HypervisorEngine::adviceStaging(const QJsonObject &params, Session *session)
{
    if (!session || !session->bound)
        return ipc::failure(QString(), QStringLiteral("NO_SESSION"),
                            QStringLiteral("hello required"));
    const int limit = qBound(1, params.value(QStringLiteral("limit")).toInt(50), 200);
    QJsonArray items;
    if (analytics_.isOpen()) {
        for (const QVariantMap &row : analytics_.stagingAdvice(session->userKey, limit)) {
            items.append(QJsonObject{
                {QStringLiteral("module_id"),
                 row.value(QStringLiteral("module_id")).toInt()},
                {QStringLiteral("text"), row.value(QStringLiteral("text")).toString()},
                {QStringLiteral("risk"), row.value(QStringLiteral("risk")).toString()},
                {QStringLiteral("confidence"),
                 row.value(QStringLiteral("confidence")).toDouble()},
                {QStringLiteral("generated_at"),
                 row.value(QStringLiteral("generated_at")).toDouble()},
                {QStringLiteral("source"),
                 row.value(QStringLiteral("source"), QStringLiteral("rule")).toString()},
                {QStringLiteral("rule_id"), row.value(QStringLiteral("rule_id")).toString()},
                {QStringLiteral("metric"), row.value(QStringLiteral("metric")).toString()},
            });
        }
    }
    return ipc::success(QString(), QJsonObject{
        {QStringLiteral("schema"), QStringLiteral("orpi.advice.v1")},
        {QStringLiteral("items"), items},
    });
}

QJsonObject HypervisorEngine::clearAdviceStaging(const QJsonObject &params, Session *session)
{
    Q_UNUSED(params);
    if (!session || !session->bound)
        return ipc::failure(QString(), QStringLiteral("NO_SESSION"),
                            QStringLiteral("hello required"));
    const int removed =
        analytics_.isOpen() ? analytics_.clearStagingAdvice(session->userKey) : 0;
    return ipc::success(QString(), QJsonObject{{QStringLiteral("removed"), removed}});
}

QJsonObject HypervisorEngine::adviceHistory(const QJsonObject &params, Session *session)
{
    if (!session || !session->bound)
        return ipc::failure(QString(), QStringLiteral("NO_SESSION"), QStringLiteral("hello required"));
    // limit 只做上限裁剪，不报错：客户端传大值也只会拿到 200 条。
    const int limit = qBound(1, params.value(QStringLiteral("limit")).toInt(50), 200);
    QJsonArray items;
    for (const QVariantMap &row : analytics_.recentAdvice(session->userKey, limit)) {
        items.append(QJsonObject{
            {QStringLiteral("module_id"), row.value(QStringLiteral("module_id")).toInt()},
            {QStringLiteral("text"), row.value(QStringLiteral("text")).toString()},
            {QStringLiteral("risk"), row.value(QStringLiteral("risk")).toString()},
            {QStringLiteral("confidence"), row.value(QStringLiteral("confidence")).toDouble()},
            {QStringLiteral("generated_at"), row.value(QStringLiteral("generated_at")).toDouble()},
            {QStringLiteral("source"), row.value(QStringLiteral("source")).toString()},
        });
    }
    // v2.3 §2.2/§4.6：server-side 的建议只上行给边，端侧没有「集体建议」回显口径。
    return ipc::success(QString(), QJsonObject{
        {QStringLiteral("schema"), QStringLiteral("orpi.advice.v1")},
        {QStringLiteral("items"), items},
        {QStringLiteral("limit"), limit},
    });
}

QJsonObject HypervisorEngine::advise(const QJsonObject &params, Session *session, qint64 nowMs)
{
    if (!session || !session->bound)
        return ipc::failure(QString(), QStringLiteral("NO_SESSION"), QStringLiteral("hello required"));
    if (session->expiresAtMs > 0 && nowMs > session->expiresAtMs)
        return ipc::failure(QString(), QStringLiteral("NO_SESSION"), QStringLiteral("session expired"));
    if (rules_.ruleCount() == 0)
        return ipc::failure(QString(), QStringLiteral("INTERNAL"), QStringLiteral("rules not loaded"));
    const int moduleId = params.value(QStringLiteral("module_id")).toInt();
    if (moduleId <= 0 || moduleId > 255)
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("invalid module_id"));
    // 方案 §4.1 advice.req：{request_id, module_id, record, window_ms}。
    QString requestId = params.value(QStringLiteral("request_id")).toString().trimmed();
    if (!requestId.isEmpty() && !ipc::validId(requestId))
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"),
                            QStringLiteral("invalid request_id"));
    const QString record = params.value(QStringLiteral("record")).toString().trimmed();
    if (!record.isEmpty() && (!kRecordRe.match(record).hasMatch() || record.size() > 128))
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("invalid record"));
    // 按设备实例请求建议（可选）：实例授权不同，不能只按 module_id 判定。
    QString scopeInstance = params.value(QStringLiteral("instance")).toString().trimmed();
    if (scopeInstance.isEmpty())
        scopeInstance = params.value(QStringLiteral("module_instance")).toString().trimmed();
    if (!scopeInstance.isEmpty() && !kInstanceRe.match(scopeInstance).hasMatch())
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"),
                            QStringLiteral("invalid instance"));
    const qint64 windowMs = static_cast<qint64>(params.value(QStringLiteral("window_ms")).toDouble(0));
    // 方案 §4.5 的请求示例用 7 天窗口（604800000）。规则只定义 5m/1h/24h，
    // 非三档窗口按「参考窗口」处理：接受、但不据此收窄规则。
    if (windowMs < 0 || windowMs > 7LL * 24 * 60 * 60 * 1000)
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"),
                            QStringLiteral("window_ms must be 0..604800000"));
    // 文案模型的预算与开关由宿主随请求下发（daemon 不读 QSettings）。
    // 缺省 15 s 是为了兼容旧宿主；上限 300 s 防止一条请求长期占住 worker。
    const int textTimeoutMs = qBound(5000, params.value(QStringLiteral("timeout_ms")).toInt(30000), 300000);
    lastTextTimeoutMs_ = textTimeoutMs;
    // rewrite=false 表示用户在设置里关掉了文案模型：连子进程都不要拉。
    const bool rewriteText = params.value(QStringLiteral("rewrite")).toBool(true);
    AdviceFilter filter;
    filter.windowMs = windowMs;
    filter.recordPrefix = record;
    FeatureSnapshot snapshot = store_.snapshotForModule(session->userKey, moduleId, nowMs);
    QString advicePolicyError;
    snapshot = filterSnapshotForAccess(session->userKey, session->userId, snapshot,
                                       scopeInstance, &advicePolicyError);
    if (snapshot.metrics.isEmpty() && !advicePolicyError.isEmpty())
        return ipc::failure(QString(), advicePolicyError, QStringLiteral("module access denied"));
    QVector<AdviceItem> items =
        rules_.evaluate(snapshot, moduleId, nowMs, session->locale, false, filter);
    const int ruleCount = items.size();
    // 方案 §4.3/§11.2：文案模型可用时，规则候选与模型判断都交给 worker 线程重写，
    // 主线程立即回 pending，不再同步等 llama-cli。
    const bool asyncText = rewriteText && adviceAsyncReady();
    QHash<QString, AdviceTextWriter::Input> deferred;
    const QVector<AdviceItem> modelItems =
        modelAdvice(snapshot, moduleId, nowMs, items, asyncText ? &deferred : nullptr);
    items += modelItems;
    // 方案 §4.3 第 3 条：规则候选为空时，文案模型可以补一条低置信度领域建议。
    // 这条建议是模板 + 阈值生成的，不是 ONNX 判定，所以**不参与 origin 判定**
    // （见下面 origin 的注释）。
    if (items.isEmpty()) {
        AdviceItem domain;
        if (domainAdvice(snapshot, moduleId, &domain, asyncText ? &deferred : nullptr))
            items.append(domain);
    }
    if (items.isEmpty())
        return ipc::failure(QString(), QStringLiteral("NO_ADVICE"), QStringLiteral("no matching rule"));
    if (requestId.isEmpty()) requestId = ipc::newId();
    if (asyncText) {
        // 规则候选也要走文案模型（§4.3 输入 = 特征 + 规则候选）；
        // modelAdvice/domainAdvice 已经收集过的 metric 不重复投递。
        const QVector<AdviceItem> snapshotItems = items;
        for (const AdviceItem &item : snapshotItems) {
            if (deferred.contains(item.metric)) continue;
            WindowFeature window;
            for (const MetricFeature &metric : snapshot.metrics) {
                if (metric.moduleId != moduleId || metric.metric != item.metric) continue;
                window = metric.windows.value(QStringLiteral("5m"));
                break;
            }
            if (window.n <= 0) continue;
            AdviceTextWriter::Input input;
            input.metric = item.metric;
            input.moduleId = moduleId;
            input.window = window;
            input.baselineZ = window.z;
            input.candidates = snapshotItems;
            // 判断与措辞分离：规则/ONNX 已经定好 risk 与 trend，这里显式注入，
            // 文案模型只负责换措辞（10M 迷你模型实测：不喂 trend 方向正确率 39.2%，
            // 喂了升到 67.5%）。
            input.risk = item.risk;
            input.trend = trendOf(window.slope, window.z);
            const QPair<QString, QString> labelUnit = schemaLabelUnit(moduleId, item.metric);
            input.label = labelUnit.first;
            input.unit = labelUnit.second;
            input.locale = session->locale;
            deferred.insert(item.metric, input);
        }
    }
    // 建议落库只走 record 路径（同一命中不重复写 SQLCipher）；advice.req 保持只读，
    // 端到端延迟预算 §11.2 p95 <50 ms。
    //
    // 方案 §4.3：LLM 只负责写文案，不能成为建议来源；§4.5 的 origin 只区分
    // 「规则判定」与「模型判定」。domainAdvice() 产出的是**模板文本**（不是 ONNX
    // 判定结果），因此不能把 origin 抬成 model —— 原实现会让「没有任何规则/模型
    // 判定、LLM 后端还不可用」的场景也标成 origin=model。
    const QString origin = ruleCount == 0 && !modelItems.isEmpty() ? QStringLiteral("model")
                                                                   : QStringLiteral("rule");
    if (!deferred.isEmpty() && adviceWorker_) {
        if (pendingAdvice_.size() >= kMaxPendingAdvice) {
            // worker 长期异常时不再接新请求，避免 QHash 无界增长。
            return ipc::failure(QString(), QStringLiteral("BUSY"),
                                QStringLiteral("too many pending advice requests"));
        }
        PendingAdvice pending;
        pending.userKey = session->userKey;
        pending.requestId = requestId;
        pending.moduleId = moduleId;
        pending.items = items;
        pending.requestedAtMs = nowMs;
        pending.timeoutMs = textTimeoutMs;
        pending.origin = origin;
        pendingAdvice_.insert(requestId, pending);
        emit adviceGenerationRequested(requestId, session->userKey, deferred,
                                       textTimeoutMs);
        return ipc::success(QString(), withAck(QJsonObject{
            {QStringLiteral("status"), QStringLiteral("pending")},
            {QStringLiteral("request_id"), requestId},
            {QStringLiteral("window_ms"), static_cast<double>(windowMs)},
        }));
    }
    const QJsonObject advice = adviceFor(requestId, moduleId, items, nowMs, origin);
    return ipc::success(QString(), withAck(QJsonObject{
        {QStringLiteral("status"), QStringLiteral("ok")},
        {QStringLiteral("request_id"), requestId},
        {QStringLiteral("window_ms"), static_cast<double>(windowMs)},
        {QStringLiteral("advice"), advice},
    }));
}

QJsonObject HypervisorEngine::health(qint64 nowMs) const
{
    const QString statePath = QFileInfo(identity_.saltPath()).absolutePath();
    const QStorageInfo storage(statePath);
    const qint64 storageAvailable = (storage.isValid() && storage.isReady())
                                        ? storage.bytesAvailable() : -1;
    return ipc::success(QString(), QJsonObject{
        {QStringLiteral("status"), QStringLiteral("ok")},
        {QStringLiteral("protocol"), ipc::kProtocolVersion},
        {QStringLiteral("rules"), rules_.ruleCount()},
        {QStringLiteral("series"), store_.seriesCount()},
        {QStringLiteral("uptime_ms"), static_cast<double>(nowMs - startedAtMs_)},
        {QStringLiteral("identity"), QJsonObject{
            {QStringLiteral("ready"), identity_.valid()},
            {QStringLiteral("kind"), identity_.valid() ? QStringLiteral("hmac16") : QStringLiteral("fallback-sha256")},
            {QStringLiteral("salt_path"), identity_.saltPath()},
        }},
        {QStringLiteral("outbox"), serverSide_.enabled()},
        {QStringLiteral("trend_model"), QJsonObject{
            {QStringLiteral("configured"), trendModel_.configured()},
            {QStringLiteral("ready"), trendModel_.ready()},
            {QStringLiteral("error"), trendModel_.lastError()},
        }},
        {QStringLiteral("agg_suppressed"), serverSide_.suppressedBuckets()},
        {QStringLiteral("agg_suppressed_reason"), serverSide_.lastSuppressedReason()},
        {QStringLiteral("agg_k"), serverSide_.anonymityK()},
        {QStringLiteral("agg_k_override"), aggKOverridden_},
        {QStringLiteral("group_analytics"), groupAnalyticsEnabled_},
        {QStringLiteral("outbox_pending"), analytics_.pendingOutboxCount(nowMs)},
        {QStringLiteral("outbox_sent"), outboxSender_.delivered()},
        {QStringLiteral("outbox_failed"), outboxSender_.failed()},
        {QStringLiteral("outbox_memory"), memoryOutbox_.size()},
        {QStringLiteral("outbox_mqtt"), QJsonObject{
            {QStringLiteral("configured"), outboxSender_.mqttConfigured()},
            {QStringLiteral("ready"), outboxSender_.mqttReady()},
            {QStringLiteral("last_error"), outboxSender_.mqttLastError()},
            {QStringLiteral("subscribed"), outboxSender_.mqttSubscribed()},
            {QStringLiteral("keepalive_misses"), outboxSender_.mqttKeepAliveMisses()},
            // 方案 v2.3(1) §5.2：三条主题的配置与自证计数。
            {QStringLiteral("status_topic"), outboxSender_.mqttStatusTopic()},
            {QStringLiteral("cmd_topic"), outboxSender_.mqttCmdTopic()},
            {QStringLiteral("ack_topic"), outboxSender_.mqttAckTopic()},
            {QStringLiteral("status_published"), outboxSender_.statusPublished()},
            {QStringLiteral("commands"), outboxSender_.commandsHandled()},
            {QStringLiteral("ack_accepted"), outboxSender_.ackAccepted()},
            {QStringLiteral("ack_rejected"), outboxSender_.ackRejected()},
        }},
        {QStringLiteral("outbox_dropped"), outboxDropped()},
        {QStringLiteral("clock"), QJsonObject{
            {QStringLiteral("source"), QStringLiteral("steady_clock")},
            {QStringLiteral("jumps"), clockJumps_},
            {QStringLiteral("wall_ms"), static_cast<double>(nowMs)},
            // 方案 §0.1：RTC 回退。available=false 时端侧只剩"墙钟 + 单调时钟"。
            {QStringLiteral("rtc"), rtcStatus(nowMs)},
        }},
        {QStringLiteral("hello_signature"),
         requireHelloSignature_ ? QStringLiteral("required") : QStringLiteral("optional")},
        {QStringLiteral("analytics"), QJsonObject{
            {QStringLiteral("ready"), analytics_.isOpen()},
            {QStringLiteral("recovered"), analyticsRecovered_},
            {QStringLiteral("recoveries"), analyticsRecoveryCount_},
            {QStringLiteral("agg"), analytics_.count(QStringLiteral("agg"))},
            {QStringLiteral("advice"), analytics_.count(QStringLiteral("advice"))},
            {QStringLiteral("outbox"), analytics_.count(QStringLiteral("outbox"))},
            // 队列深度：还没发出去的批次（sent_at IS NULL 且到期），给 UI 看"待上送"。
            {QStringLiteral("outbox_pending"),
             analytics_.isOpen() ? analytics_.pendingOutboxCount(nowMs)
                                 : static_cast<int>(memoryOutbox_.size())},
            // 方案 §5.2：边可用 cmd.set_cadence 调整出端节奏（端点内限幅）。
            {QStringLiteral("flush_interval_s"),
             static_cast<double>(serverSide_.flushIntervalMs() / 1000)},
        }},
        {QStringLiteral("storage"), QJsonObject{
            {QStringLiteral("path"), QFileInfo(identity_.saltPath()).absolutePath()},
            {QStringLiteral("available_bytes"), static_cast<double>(storageAvailable)},
            {QStringLiteral("minimum_bytes"), static_cast<double>(storageMinimumBytes())},
            {QStringLiteral("low"), storageAvailable >= 0 && storageAvailable < storageMinimumBytes()},
        }},
        {QStringLiteral("read_db"), [this, nowMs] {
            // 授权按会话隔离，health 汇总：任一开放 + 最晚过期 + 累计回填。
            bool granted = false;
            qint64 latestExpiry = 0;
            int backfilled = 0;
            for (const auto &grant : readGrants_) {
                if (!grant) continue;
                if (grant->db && grant->db->isOpen()
                    && (grant->expiresAtMs == 0 || nowMs <= grant->expiresAtMs)) {
                    granted = true;
                    latestExpiry = qMax(latestExpiry, grant->expiresAtMs);
                }
                backfilled += grant->backfilledRows;
            }
            return QJsonObject{{QStringLiteral("granted"), granted},
                               {QStringLiteral("expires_at"), static_cast<double>(latestExpiry)},
                               {QStringLiteral("backfilled"), backfilled},
                               {QStringLiteral("sessions"), readGrants_.size()}};
        }()},
        // 方案 §11.4：端内可自证的数据质量指标（批次到达率/补传完整率需边侧对账）。
        // 方案 §4.3：文案后端的可用性与实际加载的模型文件，便于验收定位。
        // 方案 §5.9：端侧 mDNS 广播（_orpi-device._tcp）是否在跑。
        {QStringLiteral("mdns"), QJsonObject{
            {QStringLiteral("service"), QStringLiteral("_orpi-device._tcp")},
            {QStringLiteral("advertising"), advertiser_ && advertiser_->advertising()},
            {QStringLiteral("error"), advertiser_ ? advertiser_->lastError() : QString()},
        }},
        {QStringLiteral("advice_text"), QJsonObject{
            // available 只表示「可执行文件在」，不代表能出文案（见 last_origin）。
            {QStringLiteral("available"), adviceTextAvailable_},
            {QStringLiteral("model"), QFileInfo(writer_.modelPath()).fileName()},
            {QStringLiteral("max_chars"), AdviceTextWriter::kMaxChars},
            // 回显**实际生效**的预算（设置页下发），而不是代码里的缺省常量：
            // 验收时要能一眼看出「用户选了多少、daemon 用的是多少」。
            {QStringLiteral("timeout_ms"), lastTextTimeoutMs_},
            {QStringLiteral("last_origin"), lastTextOrigin_},
            {QStringLiteral("last_reject"), lastTextReject_},
            {QStringLiteral("last_ok_ms"), static_cast<double>(lastTextAtMs_)},
            {QStringLiteral("fallbacks"), static_cast<double>(textFallbackCount_)},
        }},
        // 方案 §4.3 的判断层（shared student）：与文案层是两条独立的链，
        // 它决定 risk/confidence，不产文本。UI 需要分别如实显示。
        {QStringLiteral("model_layer"), QJsonObject{
            {QStringLiteral("shared_student_ready"), model_.ready()},
            {QStringLiteral("trend_ready"), trendModel_.ready()},
        }},
        {QStringLiteral("quality"), qualityReport()},
    });
}

QJsonObject HypervisorEngine::reportNow(const QString &reason, qint64 nowMs)
{
    // 方案 §4.1 report.now：{reason: "manual"}；未知原因不消费队列。
    if (!kReportReasons.contains(reason))
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("invalid reason"));
    QString error;
    int written = 0;
    if (groupAnalyticsEnabled_) {
        written = serverSide_.flush(store_, nowMs, true, &error);
    }
    if (!error.isEmpty())
        return ipc::failure(QString(), QStringLiteral("INTERNAL"), error);
    // 方案 §4.6：报告后顺带尝试出端；无 endpoint/离线时队列保留并按退避重试。
    // 群体分析关闭时不出端（§0.2）。
    if (groupAnalyticsEnabled_) {
        drainMemoryOutbox(nowMs);
        outboxSender_.flush(analytics_, nowMs);
    }
    const int pruned = analytics_.prune(nowMs);
    return ipc::success(QString(), withAck(QJsonObject{
        {QStringLiteral("written"), written},
        {QStringLiteral("pruned"), pruned},
        {QStringLiteral("reason"), reason},
    }));
}

qint64 HypervisorEngine::currentTimeMs()
{
    // 方案 §4.8「时钟跳变→单调时钟对齐窗口」。
    //
    // 为什么不能直接用墙钟：5 min 窗口、7 天基线同时段对齐、建议冷却都按
    // 时间差计算。NTP 平时以 slewing 方式微调（内核上限 500 ppm，即 0.5 ms/s），
    // 一天累计可达数十秒且**不会**触发下面 60 s 的跳变检测；如果窗口直接用
    // 墙钟，每次校正都会把窗口整体平移一次，同一份数据会在两个相邻窗口里重复
    // 计入（或漏计），baseline 也跟着漂。更小步的 NTP 步进（≤60 s）则更隐蔽：
    // 窗口被平移，而 60 s 门限又认为"不算跳变"。
    //
    // 因此这里采用「墙钟起点 + 单调时钟增量」：
    //   now = wallBaseMs_ + (monoNow - monoBaseMs_)
    // 墙钟只在两个时刻被读取：启动时取一次起点；以及下面用来检测大跳变。
    // steady_clock 的增量不受 NTP/手动改时间影响，窗口因此始终等宽、等距。
    // 返回值仍然是毫秒级 Unix 时间（函数签名与调用方语义不变），只是它由
    // 单调时钟推进，可能比 QDateTime::currentMSecsSinceEpoch() 慢/快几 ms
    // 到几百 ms（取决于累计漂移）。
    const auto steady = std::chrono::steady_clock::now().time_since_epoch();
    const qint64 mono = std::chrono::duration_cast<std::chrono::milliseconds>(steady).count();
    const qint64 wall = QDateTime::currentMSecsSinceEpoch();
    if (monoBaseMs_ == 0) {
        // 防御：构造函数已建立基准（steady_clock 的 ms 值正常不会为 0），
        // 这里只在基准缺失时补建，保证函数不会返回 0 时间。
        monoBaseMs_ = mono;
        wallBaseMs_ = wall;
        return wall;
    }
    const qint64 projected = wallBaseMs_ + (mono - monoBaseMs_);
    if (std::llabs(wall - projected) > 60000) {
        // 墙钟跳变超过 60 s（NTP 大校正/手动改时间）：以新墙钟为新基准。
        // 这里必须重新对齐而不是继续用投影，因为模块上报的 recorded_at 来自
        // 墙钟：不重建基准的话，跳变后所有新记录都会被判为"未来"而永久拒绝，
        // 不会自愈。只重建基准、不改变窗口的相对推进方式。
        ++clockJumps_;
        monoBaseMs_ = mono;
        wallBaseMs_ = wall;
        return wall;
    }
    // 常态：只按单调时钟推进，墙钟的慢速校正不会平移窗口。
    return projected;
}

QJsonObject HypervisorEngine::features(const QJsonObject &params, Session *session, qint64 nowMs)
{
    if (!session || !session->bound)
        return ipc::failure(QString(), QStringLiteral("NO_SESSION"), QStringLiteral("hello required"));
    if (session->expiresAtMs > 0 && nowMs > session->expiresAtMs)
        return ipc::failure(QString(), QStringLiteral("NO_SESSION"), QStringLiteral("session expired"));
    const int moduleId = params.value(QStringLiteral("module_id")).toInt();
    if (moduleId <= 0 || moduleId > 255)
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("invalid module_id"));
    const qint64 windowMs =
        static_cast<qint64>(params.value(QStringLiteral("window_ms")).toDouble(300000));
    QString window;
    if (windowMs == 5LL * 60 * 1000) window = QStringLiteral("5m");
    else if (windowMs == 60LL * 60 * 1000) window = QStringLiteral("1h");
    else if (windowMs == 24LL * 60 * 60 * 1000) window = QStringLiteral("24h");
    else
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"),
                            QStringLiteral("window_ms must be 300000/3600000/86400000"));

    const FeatureSnapshot snapshot = store_.snapshotForModule(session->userKey, moduleId, nowMs);
    QJsonArray metrics;
    for (const MetricFeature &metric : snapshot.metrics) {
        const WindowFeature feature = metric.windows.value(window);
        if (feature.n <= 0) continue;
        // 只出 L1-out 字段：没有 min/max、没有 subject、没有原始序列。
        metrics.append(QJsonObject{
            {QStringLiteral("metric"), metric.metric},
            {QStringLiteral("window_ms"), static_cast<double>(windowMs)},
            {QStringLiteral("window_start_ms"), static_cast<double>(feature.windowStartMs)},
            {QStringLiteral("n"), feature.n},
            {QStringLiteral("mean"), feature.mean},
            {QStringLiteral("slope"), feature.slope},
            {QStringLiteral("z"), feature.z},
        });
    }
    if (metrics.isEmpty())
        return ipc::failure(QString(), QStringLiteral("NO_DATA"), QStringLiteral("no features"));
    return ipc::success(QString(), withAck(QJsonObject{
        {QStringLiteral("data_class"), QStringLiteral("L1-out")},
        {QStringLiteral("locale"), session->locale},
        {QStringLiteral("metrics"), metrics},
    }));
}

QJsonObject HypervisorEngine::deleteAnalytics(Session *session, qint64 nowMs)
{
    if (!session || !session->bound)
        return ipc::failure(QString(), QStringLiteral("NO_SESSION"), QStringLiteral("hello required"));
    if (session->expiresAtMs > 0 && nowMs > session->expiresAtMs)
        return ipc::failure(QString(), QStringLiteral("NO_SESSION"), QStringLiteral("session expired"));
    const int removed = analytics_.deleteSubject(session->userKey);
    // 方案 §8.3：只删库不够——内存里的 5m 特征和未出端的小时桶也要清，
    // 否则下一个 5 min 窗口会把这个 subject 重新聚合成批次。
    store_.erase(session->userKey);
    serverSide_.eraseSubject(session->userKey);
    dropSubjectFromMemoryOutbox(session->userKey);
    appendAudit(*session, QStringLiteral("privacy.delete"), 0, removed, QStringLiteral("OK"), nowMs);
    return ipc::success(QString(), withAck(QJsonObject{
        {QStringLiteral("removed"), removed},
        {QStringLiteral("subject"), session->userKey.left(8)},
    }));
}

QJsonObject HypervisorEngine::setPrivacy(const QJsonObject &params, Session *session)
{
    if (!session || !session->bound)
        return ipc::failure(QString(), QStringLiteral("NO_SESSION"), QStringLiteral("hello required"));
    // 三开关都由宿主下发；daemon 只对 group_analytics 有实际行为。
    // 提供的字段必须是 bool：拼写错误/类型错误要显式拒绝，不能被静默忽略。
    for (const char *key : {"personalization", "group_analytics", "l1_out"}) {
        const QString name = QLatin1String(key);
        if (params.contains(name) && !params.value(name).isBool())
            return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"), name + QStringLiteral(" must be bool"));
    }
    if (params.contains(QStringLiteral("group_analytics")))
        setGroupAnalyticsEnabled(params.value(QStringLiteral("group_analytics")).toBool());
    // 只回显本次下发的字段 + daemon 的实际群体开关状态。
    QJsonObject result{{QStringLiteral("group_analytics"), groupAnalyticsEnabled_}};
    for (const char *key : {"personalization", "l1_out"}) {
        const QString name = QLatin1String(key);
        if (params.contains(name)) result.insert(name, params.value(name).toBool());
    }
    return ipc::success(QString(), withAck(result));
}

void HypervisorEngine::setGroupAnalyticsEnabled(bool enabled)
{
    if (groupAnalyticsEnabled_ == enabled) return;
    groupAnalyticsEnabled_ = enabled;
    // 方案 §0.2：关闭即停止产生新的 L2 聚合；已经生成的 outbox 行保留但不再发送。
    if (!enabled) serverSide_.reset();
}

QJsonObject HypervisorEngine::withAck(QJsonObject result)
{
    // 方案 §4.1 的 ack / error：同步应答用 ok/error 表达，ack 显式回执。
    // ack 载荷是 {code, message}（§4.1 表格），message 给人读的原因。
    result.insert(QStringLiteral("ack"), QJsonObject{
        {QStringLiteral("code"), QStringLiteral("OK")},
        {QStringLiteral("message"), QStringLiteral("ok")},
    });
    return result;
}

void HypervisorEngine::appendAudit(const Session &session, const QString &event, int moduleId,
                                   int rows, const QString &result, qint64 nowMs)
{
    if (auditPath_.isEmpty()) return;
    const QJsonObject entry{
        {QStringLiteral("ts"), static_cast<double>(nowMs)},
        {QStringLiteral("event"), event},
        {QStringLiteral("subject"), session.userKey.left(8)},
        {QStringLiteral("module_id"), moduleId},
        {QStringLiteral("rows"), rows},
        {QStringLiteral("result"), result},
    };
    QFile file(auditPath_);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) return;
    // 方案 §8.3：审计行里有 subject 前缀，文件不能全局可读（默认 umask 会给 0644）。
    QFile::setPermissions(auditPath_, QFile::ReadOwner | QFile::WriteOwner);
    file.write(QJsonDocument(entry).toJson(QJsonDocument::Compact));
    file.write("\n");
}

void HypervisorEngine::expireGrant(qint64 nowMs, const Session *session)
{
    // 只清理**该会话自己的**授权。原来这里操作引擎级单值，B 的任何请求都会
    // 顺手把 A 的只读连接关掉（10 用户轮换时 A 的补读被打断）。
    if (!session || session->userKey.isEmpty()) return;
    const auto it = readGrants_.find(session->userKey);
    if (it == readGrants_.end() || !*it) return;
    ReadGrant &grant = **it;
    if (grant.expiresAtMs <= 0 || nowMs <= grant.expiresAtMs) return;
    if (grant.db && grant.db->isOpen())
        appendAudit(*session, QStringLiteral("db.grant.expire"), 0, grant.backfilledRows,
                    QStringLiteral("expired"), nowMs);
    if (grant.db) grant.db->close();
    readGrants_.erase(it);
}

HypervisorEngine::ReadGrant *HypervisorEngine::grantFor(const QString &userKey) const
{
    const auto it = readGrants_.constFind(userKey);
    return it == readGrants_.constEnd() || !*it ? nullptr : it->get();
}

QJsonObject HypervisorEngine::dbGrant(const QJsonObject &params, Session *session, qint64 nowMs)
{
    if (!session || !session->bound)
        return ipc::failure(QString(), QStringLiteral("NO_SESSION"), QStringLiteral("hello required"));
    if (session->expiresAtMs > 0 && nowMs > session->expiresAtMs)
        return ipc::failure(QString(), QStringLiteral("NO_SESSION"), QStringLiteral("session expired"));
    const QString dbPath = params.value(QStringLiteral("db_path")).toString().trimmed();
    const QString keyBase64 = params.value(QStringLiteral("key_b64")).toString().trimmed();
    const qint64 ttlMs = static_cast<qint64>(params.value(QStringLiteral("ttl_ms")).toDouble(300000));
    if (dbPath.isEmpty() || !QFileInfo(dbPath).isAbsolute()
        || dbPath.contains(QLatin1String("..")) || !dbPath.endsWith(QLatin1String("/data.db")))
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("invalid db_path"));
    // 归属校验：<root>/<uid>/data.db 的 uid 必须与 hello 绑定的一致。
    if (QFileInfo(dbPath).dir().dirName() != session->userId)
        return ipc::failure(QString(), QStringLiteral("NOT_AUTHORIZED"),
                            QStringLiteral("db owner mismatch"));
    // 方案 §4.4：用户库固定在同一数据根下的 <root>/<uid>/data.db，不接受任意
    // 绝对路径。原来是「系统目录黑名单」，/tmp/<uid>/data.db、/srv/<uid>/data.db
    // 都能通过 —— 一旦宿主被替换，daemon 会以 root 打开任意 SQLCipher 库。
    // 默认根是系统级部署路径；用户级/开发部署可用 ORANGE_PI_HV_DB_ROOT 显式改根。
    QString userDataRoot = QStringLiteral("/var/lib/orange-pi-terminal/users");
    const QString rootOverride = qEnvironmentVariable("ORANGE_PI_HV_DB_ROOT").trimmed();
    if (!rootOverride.isEmpty()) userDataRoot = rootOverride;
    while (userDataRoot.endsWith(QLatin1Char('/'))) userDataRoot.chop(1);
    const QString expectedPath =
        userDataRoot + QLatin1Char('/') + session->userId + QStringLiteral("/data.db");
    const QString canonicalExpected = QFileInfo(expectedPath).canonicalFilePath();
    const QString canonicalActual = QFileInfo(dbPath).canonicalFilePath();
    if (canonicalExpected.isEmpty() || canonicalActual != canonicalExpected)
        return ipc::failure(QString(), QStringLiteral("NOT_AUTHORIZED"),
                            QStringLiteral("db_path outside user data root"));
    if (!QFileInfo::exists(dbPath))
        return ipc::failure(QString(), QStringLiteral("STORAGE_UNAVAILABLE"),
                            QStringLiteral("database not found"));
    QByteArray key = QByteArray::fromBase64(keyBase64.toLatin1());
    if (key.size() != 32)
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"),
                            QStringLiteral("key must be 32 bytes"));
    if (ttlMs < 60000 || ttlMs > 600000)
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"),
                            QStringLiteral("ttl_ms must be 60s..600s"));

    // 每个会话一份授权：B 的 db.grant 不再关掉 A 的连接。
    auto &slot = readGrants_[session->userKey];
    if (!slot) slot = std::make_shared<ReadGrant>();
    ReadGrant &grant = *slot;
    grant.userId = session->userId;
    if (grant.db && grant.db->isOpen()) {
        appendAudit(*session, QStringLiteral("db.grant.revoke"), 0, grant.backfilledRows,
                    QStringLiteral("replaced"), nowMs);
        grant.db->close();
    }
    QString error;
    grant.db = std::make_unique<ReadOnlyDb>();
    if (!grant.db->open(dbPath, key, &error)) {
        key.fill('\0');
        grant.db.reset();
        readGrants_.remove(session->userKey);
        appendAudit(*session, QStringLiteral("db.grant"), 0, 0, error, nowMs);
        return ipc::failure(QString(), QStringLiteral("STORAGE_UNAVAILABLE"), error);
    }
    key.fill('\0');
    grant.expiresAtMs = nowMs + ttlMs;
    grant.backfilledRows = 0;
    // 方案 §4.2 的“补读/对账”：只读直连拉近 7 天，全部走回填通道进特征库。
    // 方案 §4.2：授权可限定到单个模块（module_id），未指定才回填该用户全部模块。
    const int grantModuleId = params.value(QStringLiteral("module_id")).toInt();
    // 按设备实例授权（§4）：db.grant 除 module_id 外还可限定 instance；
    // 回填的每条记录也过访问策略，避免把未批准/已撤销实例的数据灌进特征库。
    QString grantInstance = params.value(QStringLiteral("instance")).toString().trimmed();
    if (grantInstance.isEmpty())
        grantInstance = params.value(QStringLiteral("module_instance")).toString().trimmed();
    if (!grantInstance.isEmpty() && !kInstanceRe.match(grantInstance).hasMatch())
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"),
                            QStringLiteral("invalid instance"));
    const ReadOnlyDb::QueryResult rows = grant.db->recordsSince(
        nowMs - 7LL * 24 * 60 * 60 * 1000, nowMs + 5LL * 60 * 1000, 2000,
        (grantModuleId > 0 && grantModuleId <= 255) ? grantModuleId : 0, grantInstance);
    if (!rows.ok) {
        appendAudit(*session, QStringLiteral("db.read"), 0, 0, rows.error, nowMs);
        grant.db->close();
        grant.expiresAtMs = 0;
        return ipc::failure(QString(), QStringLiteral("STORAGE_UNAVAILABLE"), rows.error);
    }
    // 方案 §4.2：补读同样要过包内 schema —— 否则被篡改的宿主可以经只读通道
    // 把任意字段灌进聚合库。原始身份字段也在这一层拦，计数进 quality。
    QHash<int, int> backfilledByModule;
    int skipped = 0;
    QString lastRejection;
    for (const RecordInput &record : rows.records) {
        QString rawField;
        if (hasRawIdentityField(record.payload, &rawField)) {
            ++quality_.rawFieldBlocked;
            ++skipped;
            lastRejection = QStringLiteral("SCHEMA_RAW_IDENTITY_FIELD");
            continue;
        }
        const QString recordAccess = accessError(session->userKey, session->userId,
                                                  record.moduleId, record.moduleInstance);
        if (!recordAccess.isEmpty()) {
            ++skipped;
            lastRejection = recordAccess;
            // 审计只记错误码（不含用户数据）；被撤销/未批准的实例不得回填。
            qInfo().noquote() << "hv backfill rejected by access policy:" << recordAccess;
            continue;
        }
        const QString rejection = schemaRejection(record);
        if (!rejection.isEmpty()) {
            ++skipped;
            lastRejection = rejection;
            qInfo().noquote() << "hv backfill rejected:" << rejection;
            continue;
        }
        if (store_.ingest(session->userKey, record, nowMs, true).accepted) {
            ++grant.backfilledRows;
            ++backfilledByModule[record.moduleId];
        }
    }
    appendAudit(*session, QStringLiteral("db.grant"), 0, rows.records.size(),
                skipped > 0 ? QStringLiteral("OK,skipped=%1,%2").arg(skipped).arg(lastRejection)
                            : QStringLiteral("OK"),
                nowMs);
    // 方案 §8.3/§11.4：审计要能按模块定位（原来 module_id 恒 0）。
    for (auto it = backfilledByModule.constBegin(); it != backfilledByModule.constEnd(); ++it) {
        appendAudit(*session, QStringLiteral("db.read.module"), it.key(), it.value(),
                    QStringLiteral("OK"), nowMs);
    }
    return ipc::success(QString(), withAck(QJsonObject{
        {QStringLiteral("grant_id"), ipc::newId()},
        {QStringLiteral("expires_at"), static_cast<double>(grant.expiresAtMs)},
        {QStringLiteral("readable"), true},
        {QStringLiteral("backfilled"), grant.backfilledRows},
    }));
}

HypervisorEngine::~HypervisorEngine()
{
    if (!adviceThread_) return;
    if (adviceThread_->isRunning()) {
        // 让 worker 自己收掉常驻子进程，再退出线程循环。
        //
        // 这里用 QueuedConnection 而不是 BlockingQueuedConnection：后者会排在
        // 正在执行的 write() 之后，最坏阻塞一整个文案超时（15 s），
        // 关机/退出时表现为「卡十几秒」。
        if (adviceWorker_)
            QMetaObject::invokeMethod(adviceWorker_, "shutdown", Qt::QueuedConnection);
        adviceThread_->quit();
        if (!adviceThread_->wait(5000)) {
            // worker 卡在子进程读写上：只能强制结束，好过让进程挂着不退出。
            qWarning("hypervisor: advice worker thread did not stop in 5 s, terminating");
            adviceThread_->terminate();
            adviceThread_->wait(1000);
        }
    }
    // QThread 原先只置空不 delete（`new QThread` 无 parent），每次构造/析构
    // 泄漏一个线程对象及其事件分发器。
    delete adviceThread_;
    adviceThread_ = nullptr;
    adviceWorker_ = nullptr;   // worker 由 adviceThread_->finished → deleteLater 回收
}

void HypervisorEngine::startAdviceWorker()
{
    if (adviceThread_) return;
    adviceThread_ = new QThread;
    adviceThread_->setObjectName(QStringLiteral("advice-text"));
    adviceWorker_ = new AdviceAsyncWorker;
    adviceWorker_->moveToThread(adviceThread_);
    connect(adviceThread_, &QThread::finished, adviceWorker_, &QObject::deleteLater);
    connect(adviceWorker_, &AdviceAsyncWorker::finished, this,
            &HypervisorEngine::onAdviceGenerated, Qt::QueuedConnection);
    // 后端可用性由 worker 线程发出，主线程缓存一份供 health / adviceTextReady 使用。
    connect(adviceWorker_, &AdviceAsyncWorker::availabilityChanged, this,
            [this](bool available) { adviceTextAvailable_ = available; },
            Qt::QueuedConnection);
    connect(this, &HypervisorEngine::adviceGenerationRequested, adviceWorker_,
            &AdviceAsyncWorker::generate, Qt::QueuedConnection);
    adviceThread_->start();
    // configure 在 worker 线程启动后由 adviceSetModel 触发，这里先按部署情况
    // 给一个初值（与 worker 里的 available() 判定一致：可执行文件存在）。
    adviceTextAvailable_ = !writer_.executable().isEmpty() && QFileInfo::exists(writer_.executable());
    // 启动后预热一次：llama-server 首次加载 81 MB q4 约 5.6 s，不该让用户
    // 第一条建议替这份冷启动买单。延迟 20 s 是等 daemon 自己启动完成、
    // 别和首轮特征扫描抢 CPU；失败只记日志，规则链路不受影响。
    QTimer::singleShot(20000, this, [this] {
        if (!adviceWorker_) return;
        QMetaObject::invokeMethod(adviceWorker_, "warmUp", Qt::QueuedConnection);
    });
}

void HypervisorEngine::setAdviceTextBackend(const QString &executable, const QString &modelDir)
{
    writer_.setBackend(executable, modelDir);
    adviceExecutable_ = executable;
    adviceModelDir_ = modelDir;
    if (adviceWorker_) {
        QMetaObject::invokeMethod(adviceWorker_, "configure", Qt::QueuedConnection,
                                  Q_ARG(QString, executable), Q_ARG(QString, modelDir),
                                  Q_ARG(QString, writer_.modelVariant()));
    }
}

bool HypervisorEngine::adviceAsyncReady() const
{
    return adviceWorker_ && adviceThread_ && adviceThread_->isRunning() && adviceTextAvailable_;
}

namespace {
QJsonObject windowsToJson(const QMap<QString, WindowFeature> &windows)
{
    QJsonObject out;
    for (auto it = windows.constBegin(); it != windows.constEnd(); ++it) {
        const WindowFeature &window = it.value();
        out.insert(it.key(), QJsonObject{
            {QStringLiteral("n"), window.n},
            {QStringLiteral("mean"), window.mean},
            {QStringLiteral("std"), window.std},
            {QStringLiteral("slope"), window.slope},
            {QStringLiteral("z"), window.z},
            {QStringLiteral("window_ms"), static_cast<double>(window.windowMs)},
        });
    }
    return out;
}
}  // namespace

QVector<AdviceItem> HypervisorEngine::modelAdvice(const FeatureSnapshot &snapshot, int moduleId,
                                                  qint64 nowMs,
                                                  const QVector<AdviceItem> &ruleCandidates,
                                                  QHash<QString, AdviceTextWriter::Input> *deferred)
{
    Q_UNUSED(nowMs);
    QVector<AdviceItem> out;
    if (!model_.ready()) return out;
    for (const MetricFeature &metric : snapshot.metrics) {
        if (moduleId > 0 && metric.moduleId != moduleId) continue;
        const SharedStudentAdvisor::Result prediction = model_.evaluate(metric.windows);
        qInfo("model advice: metric=%s valid=%d conf=%.2f risk=%s err=%s",
              qPrintable(metric.metric), prediction.valid, prediction.confidence,
              qPrintable(prediction.risk), qPrintable(prediction.error));
        // 方案 §4.3 增强路径：shared student 不可用时，trend-mlp 的趋势分也能补一条。
        double trendScore = -1.0;
        if (!prediction.valid && trendModel_.ready())
            trendScore = trendModel_.score(metric.metric, metric.moduleId,
                                           windowsToJson(metric.windows));
        if (!prediction.valid && trendScore < 0.65) continue;
        if (prediction.valid) {
            // 低置信度不再用 LLM 兜底：方案 §4.3 把「判断」留给规则/ONNX。
            if (prediction.confidence < 0.6) continue;
            if (prediction.risk == QLatin1String("info")) continue;
        }

        AdviceItem item;
        item.risk = prediction.valid ? prediction.risk : QStringLiteral("watch");
        item.confidence = prediction.valid ? prediction.confidence : trendScore;
        item.metric = metric.metric;
        item.ruleId = prediction.valid ? QStringLiteral("model.shared_student")
                                       : QStringLiteral("model.trend_mlp");

        // 文案阶段：把窗口特征 + 7 天基线 + 规则候选交给文案模型重写；
        // 不可用或校验不过时 writer 内部已经回退成规则模板。
        AdviceTextWriter::Input input;
        input.metric = metric.metric;
        input.moduleId = metric.moduleId;
        input.window = metric.windows.value(QStringLiteral("5m"));
        input.baselineZ = input.window.z;
        input.candidates = ruleCandidates;
        const QPair<QString, QString> labelUnit = schemaLabelUnit(metric.moduleId, metric.metric);
        input.label = labelUnit.first;
        input.unit = labelUnit.second;

        if (deferred) {
            // 异步模式：主线程只放规则模板占位，文案交给 worker 线程重写，
            // daemon 主线程不再等 llama-cli（方案 §4.3 / §11.2）。
            deferred->insert(metric.metric, input);
            item.text = AdviceTextWriter::ruleTemplate(input);
        } else {
            // 文案 worker 未就绪（启动窗口）或后端不可用时，只用规则模板。
            // 绝不在这里调 writer_.write()：那是同步 QProcess，一次 15 s 超时
            // 会把 daemon 主线程上所有 IPC 会话一起卡住（F-19）。
            item.text = AdviceTextWriter::ruleTemplate(input);
        }
        out.append(item);
    }
    return out;
}

bool HypervisorEngine::domainAdvice(const FeatureSnapshot &snapshot, int moduleId, AdviceItem *out,
                                    QHash<QString, AdviceTextWriter::Input> *deferred)
{
    if (!out) return false;
    // 规则与模型都没有候选时，允许文案模型补一条「低置信度领域建议」，
    // 但要求更高的置信度才发（§4.3），且必须过同一套校验。
    for (const MetricFeature &metric : snapshot.metrics) {
        if (moduleId > 0 && metric.moduleId != moduleId) continue;
        const WindowFeature window = metric.windows.value(QStringLiteral("5m"));
        if (window.n <= 0) continue;
        // 电量字段的 0 是「没有读数」而不是「没电了」：模块没接电量计时常报 0，
        // 直接放行会生成一条「电量偏低」的假建议，还会占掉唯一一次模型改写名额。
        if (metric.metric.endsWith(QStringLiteral(".battery_percent"))
            && window.mean <= 0.0) continue;

        AdviceTextWriter::Input input;
        input.metric = metric.metric;
        input.moduleId = metric.moduleId;
        input.window = window;
        input.baselineZ = window.z;
        const QPair<QString, QString> labelUnit = schemaLabelUnit(metric.moduleId, metric.metric);
        input.label = labelUnit.first;
        input.unit = labelUnit.second;

        AdviceTextWriter::Result written;
        if (deferred) {
            deferred->insert(metric.metric, input);
            written.ok = true;
            written.text = AdviceTextWriter::ruleTemplate(input);
            written.source = QStringLiteral("template");
            written.confidence = 0.5;
        } else {
            // 没有可用的文案后端时，「让模型补一条领域建议」没有合法来源，
            // 直接放弃（返回 false → 调用方回 NO_ADVICE），不在主线程同步等。
            continue;
        }

        AdviceItem item;
        item.text = written.text;
        item.risk = QStringLiteral("info");
        // 方案 §4.3：这条是「低置信度领域建议」，不该再要求高置信度门槛；
        // 置信度压到 0.35 以下，明确低于规则建议，文本仍走同一套校验。
        item.confidence = qMin(written.confidence, 0.35);
        item.metric = metric.metric;
        item.ruleId = QStringLiteral("model.domain");
        *out = item;
        return true;
    }
    return false;
}

QPair<QString, QString> HypervisorEngine::schemaLabelUnit(int moduleId, const QString &metric)
{
    // metric 形如 measurement.blood_pressure.systolic：最后一段是字段，前面是 record。
    const int lastDot = metric.lastIndexOf(QLatin1Char('.'));
    if (lastDot <= 0) return {};
    const QString recordName = metric.left(lastDot);
    const QString fieldName = metric.mid(lastDot + 1);
    const DataSchema *schema = schemaForModule(moduleId);
    if (!schema) return {};
    const std::optional<DataSchema::Record> record = schema->record(recordName);
    if (!record) return {};
    QString unit;
    const auto fieldIt = record->fields.constFind(fieldName);
    if (fieldIt != record->fields.constEnd()) unit = fieldIt->unit;
    return {record->label.isEmpty() ? recordName : record->label, unit};
}

QJsonObject HypervisorEngine::adviceFor(const QString &requestId, int moduleId,
                                         const QVector<AdviceItem> &items, qint64 nowMs,
                                         const QString &origin) const
{
    QString id = requestId;
    if (!ipc::validId(id)) id = ipc::newId();
    QJsonArray array;
    for (const AdviceItem &item : items) {
        QJsonObject entry{{QStringLiteral("text"), redactText(item.text)},
                          // 开发者页要求全英文：规则模板的英文版随同一条建议下发，
                          // 模型改写的条目为空串（端侧模型只按会话语言写一版）。
                          {QStringLiteral("text_en"), redactText(item.textEn)},
                          {QStringLiteral("risk"), item.risk},
                          {QStringLiteral("confidence"), item.confidence},
                          {QStringLiteral("metric"), item.metric},
                          {QStringLiteral("rule_id"), item.ruleId},
                          {QStringLiteral("generated_at"), static_cast<double>(nowMs)}};
        array.append(entry);
    }
    return {{QStringLiteral("schema"), QStringLiteral("orpi.advice.v1")},
            {QStringLiteral("module_id"), moduleId},
            {QStringLiteral("request_id"), id},
            {QStringLiteral("items"), array},
            {QStringLiteral("source"), QStringLiteral("local")},
            // 方案 §4.5：origin=rule|model|offline，混合时以规则为准。
            {QStringLiteral("origin"), origin},
            {QStringLiteral("generated_at"), static_cast<double>(nowMs)}};
}

QJsonObject HypervisorEngine::handle(const QJsonObject &request, Session *session, qint64 nowMs)
{
    const QString id = request.value(QStringLiteral("id")).toString();
    const QString responseId = ipc::validId(id) ? id : ipc::newId();
    if (request.value(QStringLiteral("schema")).toString() != QLatin1String(ipc::Schema))
        return ipc::failure(responseId, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("bad schema"));
    const QString method = request.value(QStringLiteral("method")).toString();
    const QJsonObject params = request.value(QStringLiteral("params")).toObject();
    // 只读授权到期即销毁连接（方案 §4.2：密钥退出即销毁）。
    expireGrant(nowMs, session);
    QJsonObject response;
    if (method == QLatin1String("hello")) {
        response = hello(params, session, nowMs);
    } else if (method == QLatin1String("record")) {
        response = record(params, session, nowMs);
    } else if (method == QLatin1String("advise") || method == QLatin1String("advice.req")) {
        response = advise(params, session, nowMs);
    } else if (method == QLatin1String("advice.set_model")) {
        // 方案 §4.3：本地模型档位（full=高质量慢速 / fast=裁剪版快速）。
        if (!session || !session->bound)
            response = ipc::failure(QString(), QStringLiteral("NO_SESSION"),
                                    QStringLiteral("hello required"));
        else if (session->expiresAtMs > 0 && nowMs > session->expiresAtMs)
            response = ipc::failure(QString(), QStringLiteral("NO_SESSION"),
                                    QStringLiteral("session expired"));
        else {
            const QString variant =
                params.value(QStringLiteral("variant")).toString().trimmed().toLower();
            writer_.setModelVariant(variant);
            if (adviceWorker_) {
                // 档位切换要同时换 worker 线程里真正执行的子进程。
                QMetaObject::invokeMethod(adviceWorker_, "configure", Qt::QueuedConnection,
                                          Q_ARG(QString, adviceExecutable_),
                                          Q_ARG(QString, adviceModelDir_),
                                          Q_ARG(QString, writer_.modelVariant()));
            }
            response = ipc::success(QString(), QJsonObject{
                {QStringLiteral("variant"), writer_.modelVariant()},
                {QStringLiteral("available"), adviceTextAvailable_},
            });
        }
    } else if (method == QLatin1String("advice.night")) {
        // 夜间自动推理：开关 + 静默时段（分钟数，允许跨零点）。
        if (!session || !session->bound)
            response = ipc::failure(QString(), QStringLiteral("NO_SESSION"),
                                    QStringLiteral("hello required"));
        else {
            const bool enabled = params.value(QStringLiteral("enabled")).toBool();
            const int startMin = params.value(QStringLiteral("start_min")).toInt(23 * 60);
            const int endMin = params.value(QStringLiteral("end_min")).toInt(7 * 60);
            int users = params.value(QStringLiteral("users")).toInt(1);
            // v2.3：管理员指定的用户列表（明文 userId，只在本次调用内换算成假名）。
            // 字段存在但为空数组 = 显式“不指定”，要清回最近登录回退。
            const bool hasIds = params.contains(QStringLiteral("user_ids"));
            QStringList ids;
            if (hasIds) {
                for (const QJsonValue &v : params.value(QStringLiteral("user_ids")).toArray())
                    ids.append(v.toString());
                // 兼容只传 user_ids 的旧客户端：勾选了几个人就处理几个人，
                // 不再因为 users 缺省=1 而只跑第一个。
                users = qMax(users, static_cast<int>(ids.size()));
            }
            setNightAdvice(enabled, startMin, endMin);
            setNightUsers(users);
            if (hasIds) setNightUserKeys(ids);
            response = ipc::success(QString(), QJsonObject{
                {QStringLiteral("enabled"), nightAdviceEnabled()},
                {QStringLiteral("start_min"), startMin},
                {QStringLiteral("end_min"), endMin},
                {QStringLiteral("users"), nightUsers()},
            });
        }
    } else if (method == QLatin1String("advice.staging")) {
        response = adviceStaging(params, session);
    } else if (method == QLatin1String("advice.staging.clear")) {
        response = clearAdviceStaging(params, session);
    } else if (method == QLatin1String("advice.history")) {
        response = adviceHistory(params, session);
    } else if (method == QLatin1String("report.now")) {
        const QString reason = params.value(QStringLiteral("reason")).toString(QStringLiteral("manual"))
                                   .trimmed().toLower();
        if (!session || !session->bound)
            response = ipc::failure(QString(), QStringLiteral("NO_SESSION"), QStringLiteral("hello required"));
        else if (session->expiresAtMs > 0 && nowMs > session->expiresAtMs)
            response = ipc::failure(QString(), QStringLiteral("NO_SESSION"), QStringLiteral("session expired"));
        else
            response = reportNow(reason, nowMs);
    } else if (method == QLatin1String("edge.reconnect")) {
        // 配对拿到新证书后由 GUI 触发：立刻用新证书重连 MQTT 并补一条 status，
        // 不等下一次 60 s 心跳；不重启 hypervisor（那会打断模块会话）。
        outboxSender_.reconnectMqtt();
        response = ipc::success(responseId, QJsonObject{{QStringLiteral("ok"), true}});
    } else if (method == QLatin1String("access.set")) {
        // 主机推送当前审批状态（§4）：由 HypervisorClient 在 hello 后以及设备
        // 授权变化时发送；覆盖 record/advise/夜间自动建议/db.grant 的访问策略。
        response = accessSet(params, session);
    } else if (method == QLatin1String("privacy.delete")) {
        response = deleteAnalytics(session, nowMs);
    } else if (method == QLatin1String("privacy.set")) {
        response = setPrivacy(params, session);
    } else if (method == QLatin1String("features.req") || method == QLatin1String("features")) {
        response = features(params, session, nowMs);
    } else if (method == QLatin1String("db.grant")) {
        response = dbGrant(params, session, nowMs);
    } else if (method == QLatin1String("health")) {
        response = health(nowMs);
    } else {
        return ipc::failure(responseId, QStringLiteral("UNKNOWN_METHOD"), method);
    }
    // 引擎内部 failure() 用的是空 id；这里统一投影为请求 id。
    if (response.value(QStringLiteral("id")).toString().isEmpty())
        response.insert(QStringLiteral("id"), responseId);
    return response;
}

}  // namespace hypervisor
