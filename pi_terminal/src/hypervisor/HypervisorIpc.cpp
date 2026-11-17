#include "hypervisor/HypervisorIpc.h"

#include <QDateTime>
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
    // 线上帧 = 4 字节长度前缀 + payload；上限与 encode() 的 payload 口径对齐。
    if (frame.size() < 4 || frame.size() > kMaxWireFrameBytes) {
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

QVector<QByteArray> encodeFragments(const QJsonObject &message, QString *error)
{
    if (error) error->clear();
    if (message.isEmpty()) {
        if (error) *error = QStringLiteral("empty message");
        return {};
    }
    const QByteArray payload = QJsonDocument(message).toJson(QJsonDocument::Compact);
    if (payload.size() <= kMaxFrameBytes) {
        const QByteArray frame = encode(message, error);
        if (frame.isEmpty()) return {};
        return {frame};
    }
    if (payload.size() > kMaxMessageBytes) {
        if (error) *error = QStringLiteral("message too large");
        return {};
    }
    const int total = (payload.size() + kFragmentDataBytes - 1) / kFragmentDataBytes;
    if (total > kMaxFragments) {
        if (error) *error = QStringLiteral("too many fragments");
        return {};
    }
    const QString msgId = newId();
    QVector<QByteArray> frames;
    frames.reserve(total);
    for (int index = 0; index < total; ++index) {
        const QByteArray chunk = payload.mid(index * kFragmentDataBytes, kFragmentDataBytes);
        const QJsonObject fragment{
            {QStringLiteral("schema"), QLatin1String(Schema)},
            {QStringLiteral("id"), newId()},
            {QStringLiteral("frag"), QJsonObject{
                {QStringLiteral("msg"), msgId},
                {QStringLiteral("seq"), index},
                {QStringLiteral("total"), total},
                {QStringLiteral("data"), QString::fromLatin1(chunk.toBase64())},
            }},
        };
        const QByteArray frame = encode(fragment, error);
        if (frame.isEmpty()) return {};
        frames.append(frame);
    }
    return frames;
}

QJsonObject FragmentAssembler::feed(const QJsonObject &frame, bool *done, QString *error)
{
    if (done) *done = false;
    if (error) error->clear();
    const QJsonValue fragValue = frame.value(QStringLiteral("frag"));
    if (!fragValue.isObject()) {
        if (done) *done = true;
        return frame;
    }
    const QJsonObject frag = fragValue.toObject();
    const QString msgId = frag.value(QStringLiteral("msg")).toString();
    const int seq = frag.value(QStringLiteral("seq")).toInt(-1);
    const int total = frag.value(QStringLiteral("total")).toInt(-1);
    const QString data = frag.value(QStringLiteral("data")).toString();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    // 半成品 30 s 后丢弃，避免对端断线留下永久内存。
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (now - it->startedAtMs > 30000)
            it = pending_.erase(it);
        else
            ++it;
    }
    if (!validId(msgId) || total < 2 || total > kMaxFragments || seq < 0 || seq >= total
        || data.isEmpty()) {
        if (error) *error = QStringLiteral("invalid fragment");
        pending_.remove(msgId);
        return {};
    }
    if (!pending_.contains(msgId) && pending_.size() >= 64) {
        if (error) *error = QStringLiteral("too many fragmented messages");
        return {};
    }
    Partial &partial = pending_[msgId];
    if (partial.total == 0) {
        partial.total = total;
        partial.startedAtMs = now;
        partial.parts.resize(total);
    } else if (partial.total != total) {
        if (error) *error = QStringLiteral("fragment total mismatch");
        pending_.remove(msgId);
        return {};
    }
    const QByteArray chunk = QByteArray::fromBase64(data.toLatin1());
    if (chunk.isEmpty()) {
        if (error) *error = QStringLiteral("invalid fragment data");
        pending_.remove(msgId);
        return {};
    }
    partial.parts[seq] = chunk;
    int filled = 0;
    for (const QByteArray &part : partial.parts)
        if (!part.isEmpty()) ++filled;
    if (filled < total) return {};

    QByteArray joined;
    for (const QByteArray &part : partial.parts) joined.append(part);
    pending_.remove(msgId);
    if (joined.size() > kMaxMessageBytes) {
        if (error) *error = QStringLiteral("reassembled message too large");
        return {};
    }
    QJsonParseError parse{};
    const QJsonDocument document = QJsonDocument::fromJson(joined, &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject()) {
        if (error) *error = QStringLiteral("invalid fragmented JSON");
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
    if (done) *done = true;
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
    if (code == QLatin1String("NO_DATA")) return QStringLiteral("no data");
    if (code == QLatin1String("BUSY")) return QStringLiteral("busy");
    return QStringLiteral("internal error");
}

}  // namespace hypervisor::ipc
