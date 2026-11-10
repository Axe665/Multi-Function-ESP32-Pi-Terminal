#include "hypervisor/HypervisorIpc.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QUuid>
#include <QtEndian>

namespace hypervisor::ipc {

namespace {

int depthOf(const QJsonValue &value)
{
    if (value.isObject()) {
        int worst = 0;
        const QJsonObject object = value.toObject();
        for (auto it = object.constBegin(); it != object.constEnd(); ++it)
            worst = qMax(worst, depthOf(it.value()));
        return worst + 1;
    }
    if (value.isArray()) {
        int worst = 0;
        const QJsonArray array = value.toArray();
        for (const QJsonValue &item : array) worst = qMax(worst, depthOf(item));
        return worst + 1;
    }
    return 0;
}

}  // namespace

QString newId()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

bool validId(const QString &id)
{
    if (id.size() != 36) return false;
    const QUuid parsed(id);
    return !parsed.isNull();
}

QByteArray encode(const QJsonObject &message, QString *error)
{
    if (error) error->clear();
    if (message.isEmpty()) {
        if (error) *error = QStringLiteral("empty message");
        return {};
    }
    const QByteArray payload = QJsonDocument(message).toJson(QJsonDocument::Compact);
    if (payload.size() > kMaxFrameBytes) {
        if (error) *error = QStringLiteral("frame too large");
        return {};
    }
    QByteArray frame(4, Qt::Uninitialized);
    qToLittleEndian<quint32>(static_cast<quint32>(payload.size()), frame.data());
    frame.append(payload);
    return frame;
}

QJsonObject decode(const QByteArray &frame, QString *error)
{
    if (error) error->clear();
    if (frame.size() < 4 || frame.size() > kMaxFrameBytes + 4) {
        if (error) *error = QStringLiteral("invalid frame length");
        return {};
    }
    const quint32 declared = qFromLittleEndian<quint32>(frame.constData());
    if (static_cast<int>(declared) != frame.size() - 4) {
        if (error) *error = QStringLiteral("frame length mismatch");
        return {};
    }
    QJsonParseError parse{};
    const QJsonDocument document = QJsonDocument::fromJson(frame.mid(4), &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject()) {
        if (error) *error = QStringLiteral("invalid JSON");
        return {};
    }
    const QJsonObject object = document.object();
    if (object.value(QStringLiteral("schema")).toString() != QLatin1String(Schema)) {
        if (error) *error = QStringLiteral("unsupported schema");
        return {};
    }
    if (depthOf(object) > kMaxJsonDepth) {
        if (error) *error = QStringLiteral("JSON too deep");
        return {};
    }
    return object;
}

QJsonObject request(const QString &id, const QString &method, const QJsonObject &params)
{
    return {{QStringLiteral("schema"), QLatin1String(Schema)},
            {QStringLiteral("id"), id},
            {QStringLiteral("method"), method},
            {QStringLiteral("params"), params}};
}

QJsonObject success(const QString &id, const QJsonObject &result)
{
    return {{QStringLiteral("schema"), QLatin1String(Schema)},
            {QStringLiteral("id"), id},
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), result}};
}

QJsonObject failure(const QString &id, const QString &code, const QString &message)
{
    return {{QStringLiteral("schema"), QLatin1String(Schema)},
            {QStringLiteral("id"), id},
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QJsonObject{{QStringLiteral("code"), code},
                                                   {QStringLiteral("message"), message}}}};
}

QString errorCode(const QString &name)
{
    return name;
}

QString errorMessage(const QString &code)
{
    if (code == QLatin1String("INVALID_ARGUMENT")) return QStringLiteral("invalid argument");
    if (code == QLatin1String("NOT_AUTHORIZED")) return QStringLiteral("not authorized");
    if (code == QLatin1String("NO_SESSION")) return QStringLiteral("hello required");
    if (code == QLatin1String("UNKNOWN_METHOD")) return QStringLiteral("unknown method");
    if (code == QLatin1String("NO_ADVICE")) return QStringLiteral("no advice");
    if (code == QLatin1String("BUSY")) return QStringLiteral("busy");
    return QStringLiteral("internal error");
}

}  // namespace hypervisor::ipc
