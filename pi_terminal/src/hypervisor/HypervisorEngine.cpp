#include "hypervisor/HypervisorEngine.h"

#include "hypervisor/HypervisorIdentity.h"

#include "hypervisor/AdviceModel.h"
#include "hypervisor/HypervisorIpc.h"
#include "hypervisor/HypervisorPaths.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonValue>
#include <QRegularExpression>
#include <QUuid>
#include <cmath>

namespace hypervisor {

namespace {
const QRegularExpression kRecordRe(QStringLiteral("^[a-z][a-z0-9_]*(\\.[a-z][a-z0-9_]*)+$"));
const QRegularExpression kInstanceRe(QStringLiteral("^[A-Za-z0-9_.:-]{1,64}$"));

QString localeOf(const QJsonValue &value)
{
    const QString locale = value.toString().trimmed().toLower();
    return locale.startsWith(QLatin1String("en")) ? QStringLiteral("en") : QStringLiteral("zh");
}
}  // namespace

HypervisorEngine::HypervisorEngine() : startedAtMs_(QDateTime::currentMSecsSinceEpoch())
{
    // 默认目录：ORANGE_PI_HV_STATE_DIR > XDG state。失败不阻塞启动，
    // hello 会回退旧 SHA-256，并在 health 标注 fallback-sha256。
    QString identityError;
    if (!identity_.loadOrCreate(DeviceIdentity::defaultStateDir(), &identityError))
        qWarning("hypervisor: device-salt unavailable: %s", qPrintable(identityError));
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
    return identity_.loadOrCreate(stateDir, error);
}

void HypervisorEngine::setServerSideOutbox(const QString &path, const QString &deviceId,
                                           const QString &edgeId)
{
    serverSide_.setOutbox(path, deviceId, edgeId);
}

QJsonObject HypervisorEngine::hello(const QJsonObject &params, Session *session)
{
    if (!session) return ipc::failure(QString(), QStringLiteral("INTERNAL"), QStringLiteral("no session"));
    if (session->bound)
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("already bound"));
    const QString userId = params.value(QStringLiteral("user_id")).toString().trimmed();
    if (userId.isEmpty() || userId.size() > 128)
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("user_id required"));
    const QJsonArray versions = params.value(QStringLiteral("protocol_versions")).toArray();
    bool supported = versions.isEmpty();
    for (const QJsonValue &version : versions)
        if (version.toInt() == ipc::kProtocolVersion) supported = true;
    if (!supported)
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"),
                            QStringLiteral("protocol version unsupported"));
    // 方案 §4.2：subject = HMAC-SHA256(device_salt, userId)[0:16]（32 hex）。
    // device-salt 不可用时回退旧 SHA-256，并在 health 标注 fallback。
    session->userKey = identity_.valid() ? identity_.subjectFor(userId) : userKeyForId(userId);
    session->locale = localeOf(params.value(QStringLiteral("locale")));
    session->bound = true;
    return ipc::success(QString(), QJsonObject{
        {QStringLiteral("server"), QStringLiteral("hypervisord")},
        {QStringLiteral("protocol"), ipc::kProtocolVersion},
        {QStringLiteral("capabilities"), QJsonArray{QStringLiteral("record"), QStringLiteral("advise"), QStringLiteral("advice.req"), QStringLiteral("report.now"), QStringLiteral("health")}},
        {QStringLiteral("locale"), session->locale},
    });
}

QJsonObject HypervisorEngine::record(const QJsonObject &params, Session *session, qint64 nowMs)
{
    if (!session || !session->bound)
        return ipc::failure(QString(), QStringLiteral("NO_SESSION"), QStringLiteral("hello required"));
    if (rules_.ruleCount() == 0)
        return ipc::failure(QString(), QStringLiteral("INTERNAL"), QStringLiteral("rules not loaded"));
    RecordInput input;
    input.record = params.value(QStringLiteral("record")).toString().trimmed();
    input.moduleId = params.value(QStringLiteral("module_id")).toInt();
    input.moduleInstance = params.value(QStringLiteral("module_instance")).toString().trimmed();
    input.source = params.value(QStringLiteral("source")).toString(QStringLiteral("host")).trimmed();
    if (!kRecordRe.match(input.record).hasMatch() || input.record.size() > 128)
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("invalid record name"));
    if (input.moduleId <= 0 || input.moduleId > 255)
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("invalid module_id"));
    if (!kInstanceRe.match(input.moduleInstance).hasMatch())
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("invalid module_instance"));
    if (!params.value(QStringLiteral("ts_ms")).isDouble())
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("ts_ms required"));
    input.tsMs = static_cast<qint64>(params.value(QStringLiteral("ts_ms")).toDouble());
    // 实时通道 24h；基线回填通道 7 天。窗口校验必须在调 FeatureStore 之前一致。
    const bool backfill = params.value(QStringLiteral("backfill")).toBool();
    const qint64 windowStart = nowMs - (backfill ? 7LL * 24 * 60 * 60 * 1000
                                                 : 24LL * 60 * 60 * 1000);
    if (input.tsMs <= 0 || input.tsMs > nowMs + 5LL * 60 * 1000 || input.tsMs < windowStart)
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("ts_ms outside window"));
    input.payload = params.value(QStringLiteral("payload")).toObject();
    if (input.payload.isEmpty())
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("payload required"));

    const FeatureStore::IngestResult ingested = store_.ingest(session->userKey, input, nowMs, backfill);
    if (!ingested.accepted)
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"), ingested.error);

    QJsonObject result{{QStringLiteral("accepted"), true},
                       {QStringLiteral("record_id"), ipc::newId()},
                       {QStringLiteral("module_id"), input.moduleId},
                       {QStringLiteral("metrics"), QJsonArray::fromStringList(ingested.metrics)},
                       {QStringLiteral("inserted"), ingested.inserted},
                       {QStringLiteral("duplicates"), ingested.duplicates}};
    const FeatureSnapshot snapshot = store_.snapshotForModule(session->userKey, input.moduleId, nowMs);
    const QVector<AdviceItem> items = rules_.evaluate(snapshot, input.moduleId, nowMs, session->locale, true);
    if (!items.isEmpty()) result.insert(QStringLiteral("advice"),
                                        adviceFor(QString(), input.moduleId, items, nowMs));
    if (serverSide_.enabled()) serverSide_.flush(store_, nowMs, false);
    return ipc::success(QString(), result);
}

QJsonObject HypervisorEngine::advise(const QJsonObject &params, Session *session, qint64 nowMs)
{
    if (!session || !session->bound)
        return ipc::failure(QString(), QStringLiteral("NO_SESSION"), QStringLiteral("hello required"));
    if (rules_.ruleCount() == 0)
        return ipc::failure(QString(), QStringLiteral("INTERNAL"), QStringLiteral("rules not loaded"));
    const int moduleId = params.value(QStringLiteral("module_id")).toInt();
    if (moduleId <= 0 || moduleId > 255)
        return ipc::failure(QString(), QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("invalid module_id"));
    const FeatureSnapshot snapshot = store_.snapshotForModule(session->userKey, moduleId, nowMs);
    const QVector<AdviceItem> items = rules_.evaluate(snapshot, moduleId, nowMs, session->locale, false);
    if (items.isEmpty())
        return ipc::failure(QString(), QStringLiteral("NO_ADVICE"), QStringLiteral("no matching rule"));
    const QString requestId = ipc::newId();
    return ipc::success(QString(), QJsonObject{{QStringLiteral("status"), QStringLiteral("ok")},
                                               {QStringLiteral("advice"),
                                                adviceFor(requestId, moduleId, items, nowMs)}});
}

QJsonObject HypervisorEngine::health(qint64 nowMs) const
{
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
    });
}

QJsonObject HypervisorEngine::reportNow(qint64 nowMs)
{
    QString error;
    const int written = serverSide_.flush(store_, nowMs, true, &error);
    if (!error.isEmpty())
        return ipc::failure(QString(), QStringLiteral("INTERNAL"), error);
    return ipc::success(QString(), QJsonObject{{QStringLiteral("written"), written}});
}

QJsonObject HypervisorEngine::adviceFor(const QString &requestId, int moduleId,
                                         const QVector<AdviceItem> &items, qint64 nowMs) const
{
    QString id = requestId;
    if (!ipc::validId(id)) id = ipc::newId();
    QJsonArray array;
    for (const AdviceItem &item : items) {
        QJsonObject entry{{QStringLiteral("text"), item.text},
                          {QStringLiteral("risk"), item.risk},
                          {QStringLiteral("confidence"), item.confidence},
                          {QStringLiteral("metric"), item.metric},
                          {QStringLiteral("generated_at"), static_cast<double>(nowMs)}};
        array.append(entry);
    }
    return {{QStringLiteral("schema"), QStringLiteral("orpi.advice.v1")},
            {QStringLiteral("module_id"), moduleId},
            {QStringLiteral("request_id"), id},
            {QStringLiteral("items"), array},
            {QStringLiteral("source"), QStringLiteral("local")},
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
    QJsonObject response;
    if (method == QLatin1String("hello")) {
        response = hello(params, session);
    } else if (method == QLatin1String("record")) {
        response = record(params, session, nowMs);
    } else if (method == QLatin1String("advise") || method == QLatin1String("advice.req")) {
        response = advise(params, session, nowMs);
    } else if (method == QLatin1String("report.now")) {
        response = session && session->bound
            ? reportNow(nowMs)
            : ipc::failure(QString(), QStringLiteral("NO_SESSION"), QStringLiteral("hello required"));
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
