#include "control_event.h"

#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QVarLengthArray>
#include <cmath>

namespace {
const QString kSchema = QStringLiteral("p0-control-v1");

bool integer(const QJsonValue &v, double low, double high, double *out = nullptr) {
    if (!v.isDouble()) return false;
    const double d = v.toDouble();
    if (!std::isfinite(d) || d < low || d > high || d != std::floor(d)) return false;
    if (out) *out = d;
    return true;
}
bool label(const QJsonValue &v) {
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9_-]{1,64}$"));
    return v.isString() && re.match(v.toString()).hasMatch();
}
// spec §2.1: 1 byte on the wire, 2 lowercase hex in JSON and event fields.
bool keyId(const QJsonValue &v) {
    static const QRegularExpression re(QStringLiteral("^[0-9a-f]{2}$"));
    return v.isString() && re.match(v.toString()).hasMatch();
}
bool hex128(const QJsonValue &v) {
    static const QRegularExpression re(QStringLiteral("^[0-9a-f]{32}$"));
    return v.isString() && re.match(v.toString()).hasMatch();
}
// 32 字节 UID 索引（HMAC-SHA256 输出）的线上形式：64 位小写 hex。
bool hex256(const QJsonValue &v) {
    static const QRegularExpression re(QStringLiteral("^[0-9a-f]{64}$"));
    return v.isString() && re.match(v.toString()).hasMatch();
}
// 旧固件的原始 UID 字段。新协议里宿主只接收 uid_index；这些字段一旦出现
// （即使同时带着合法 uid_index）也整条拒绝，避免回退到原始 UID 路径。
bool hasRawUidFields(const QJsonObject &event) {
    return event.contains(QStringLiteral("uid")) || event.contains(QStringLiteral("uid_len"));
}
PbrControl::Result fail(const QString &code) { return {PbrControl::Verdict::Rejected, code}; }
}

namespace PbrControl {
Result validate(const QJsonObject &event) {
    const auto name = event.value("event").toString();
    // pong/bridge_status are responses to kind=2 diagnostics keyed by
    // request_sequence; they carry no event_id/ttl/schema and belong to the
    // envelope layer (spec §6.5), never to this validator.
    static const QSet<QString> kinds{"attach", "status", "detach", "rfid_card", "rfid_status", "ack"};
    if (!kinds.contains(name)) return fail("INVALID_MESSAGE");

    // No schema = pre-P0 frame. It used to be accepted as "Legacy" for attach/
    // detach; command AEAD already breaks that firmware, so T-07 deletes the
    // unauthenticated compatibility branch entirely.
    if (!event.contains("schema")) return fail("INVALID_MESSAGE");
    if (event.value("schema").toString() != kSchema) return fail("UNSUPPORTED_VERSION");

    if (!label(event.value("bridge_id")) || !keyId(event.value("key_id"))) return fail("IDENTITY_REJECTED");
    if (!hex128(event.value("boot_id")) || !hex128(event.value("session_id"))) return fail("INVALID_MESSAGE");
    if (!integer(event.value("uptime_ms"), 0, 9e15)) return fail("INVALID_MESSAGE");

    if (name == "attach" || name == "status" || name == "detach") {
        // Module position events carry slot, binding generation and module ids.
        if (!label(event.value("module_instance")) ||
            !integer(event.value("module_id"), 1, 255)) return fail("INVALID_MESSAGE");
        if (!integer(event.value("slot_id"), 0, 1)) return fail("SLOT_MISMATCH");
        if (!hex128(event.value("binding_generation"))) return fail("INVALID_MESSAGE");
        // 模块设备绑定（设计 §3.1）：module_uid = SHA256(module_mac ‖ module_type)
        // 前 16 字节的 32 hex。**可选** —— 旧桥板不带该字段，必须完全退化为
        // 现行为（主机按「无指纹」处理，不参与设备表），所以缺失时什么都不做。
        // 出现则必须格式正确：伪造/截断的指纹会让绑定表指向另一台设备。
        const QJsonValue moduleUid = event.value("module_uid");
        if (!moduleUid.isUndefined() && !hex128(moduleUid)) return fail("INVALID_MESSAGE");
    }
    if (name == "rfid_card") {
        // RC522 is a bridge-level event: f-day1 §4.2 forbids inventing
        // slot_id/device_id/module_id here, and rfid_service.c sends none.
        if (!label(event.value("reader_id"))) return fail("INVALID_MESSAGE");
        // 旧固件的原始 UID 路径已删除。uid/uid_len 即使与合法索引同时出现也拒绝，
        // 防止降级回原始 UID；合法事件只带桥板算好的 32 字节 uid_index。
        if (hasRawUidFields(event)) return fail("INVALID_MESSAGE");
        if (!hex256(event.value("uid_index"))) return fail("INVALID_MESSAGE");
    }
    if (name == "rfid_status") {
        // RC522 状态遥测走同一条已认证控制事件流；只允许遥测字段，
        // 不含任何原始 UID / 索引。
        if (!label(event.value("reader_id"))) return fail("INVALID_MESSAGE");
        if (hasRawUidFields(event) || event.contains(QStringLiteral("uid_index")))
            return fail("INVALID_MESSAGE");
        if (!event.value("enabled").isBool() || !event.value("online").isBool()
            || !event.value("key_ready").isBool())
            return fail("INVALID_MESSAGE");
        if (!integer(event.value("version"), 0, 255)) return fail("INVALID_MESSAGE");
        if (!integer(event.value("reports"), 0, 4294967295.0)) return fail("INVALID_MESSAGE");
        if (!integer(event.value("read_errors"), 0, 4294967295.0)) return fail("INVALID_MESSAGE");
        if (!integer(event.value("tx_failures"), 0, 4294967295.0)) return fail("INVALID_MESSAGE");
        if (!integer(event.value("last_error"), 0, 4294967295.0)) return fail("INVALID_MESSAGE");
    }
    if (name == "ack") {
        if (!integer(event.value("ack_event_id"), 1, 4294967295.0)) return fail("INVALID_MESSAGE");
        static const QSet<QString> results{"accepted", "duplicate", "expired", "rejected"};
        if (!results.contains(event.value("result").toString())) return fail("INVALID_MESSAGE");
        return {Verdict::Trusted, {}}; // ACK carries no event_id/TTL of its own.
    }

    if (!integer(event.value("event_id"), 1, 4294967295.0)) return fail("INVALID_MESSAGE");
    double ttl = 0;
    if (!integer(event.value("ttl_ms"), 3000, 3000, &ttl)) return fail("EVENT_EXPIRED");
    return {Verdict::Trusted, {}};
}

bool bridgeIdMatches(const QString &expected, const QString &actual)
{
    if (expected.isEmpty()) return true;   // 没有已认证身份可比
    return expected == actual;
}

bool plaintextTelemetryEvent(const QJsonObject &event)
{
    static const QSet<QString> allowed{
        QStringLiteral("battery"),
        QStringLiteral("bridge_status"),
        QStringLiteral("pong"),
    };
    const QString name = event.value(QStringLiteral("event")).toString();
    if (!allowed.contains(name)) return false;
    if (name != QLatin1String("battery")) return true;

    // 电量必须是可判定的数值：valid 缺失或类型不对一律不放行，避免上层
    // 把"没读到字段"当成 true。
    const QJsonObject battery = event.value(QStringLiteral("battery")).toObject();
    if (battery.isEmpty()) return false;
    const QJsonValue valid = battery.value(QStringLiteral("valid"));
    if (!valid.isBool()) return false;
    if (!valid.toBool()) return true;   // 明确报"无电池"，由上层显示未知

    const QJsonValue percent = battery.value(QStringLiteral("percent"));
    if (!percent.isDouble()) return false;
    const double p = percent.toDouble();
    if (!std::isfinite(p) || p < 0 || p > 100 || p != std::floor(p)) return false;

    const QJsonValue volts = battery.value(QStringLiteral("volts"));
    if (!volts.isDouble()) return false;
    const double v = volts.toDouble();
    return std::isfinite(v) && v >= 2.0 && v <= 4.5;
}

bool payloadAcceptable(const QByteArray &payload) {
    // Qt's JSON parser is permissive in two ways f-day1 §4.2 forbids: duplicate
    // object keys silently keep the last value, and there is no depth limit
    // (verified: depth 100 parses fine). Both must be rejected at the raw byte
    // level, because a parsed object no longer shows what was discarded.
    //
    // Keys are compared after escape decoding: "\u0061" and "a" are the same key
    // to Qt, so comparing raw bytes here would let a duplicate through.
    constexpr int MaxDepth = 8;
    struct Frame { char bracket; bool expectKey; QSet<QString> keys; };
    QVarLengthArray<Frame, MaxDepth + 1> stack;
    QString token;
    QByteArray unicode;   // hex digits seen so far after \u
    int unicodeNeeded = 0; // >0 while collecting a \uXXXX escape
    bool quoted = false, escaped = false;
    bool capturing = false; // inside a string that may be an object key

    auto flushKey = [&]() -> bool {
        if (!capturing || stack.isEmpty() || !stack.last().expectKey) return true;
        if (stack.last().keys.contains(token)) return false; // duplicate key
        stack.last().keys.insert(token);
        stack.last().expectKey = false;
        return true;
    };

    for (const char ch : payload) {
        if (quoted) {
            if (unicodeNeeded > 0) {
                unicode.append(ch);
                if (--unicodeNeeded == 0) {
                    bool ok = false;
                    const uint code = unicode.toUInt(&ok, 16);
                    if (!ok) return false;
                    token.append(QChar(ushort(code)));
                    unicode.clear();
                }
                continue;
            }
            if (escaped) {
                escaped = false;
                if (capturing) {
                    switch (ch) {
                    case 'n': token.append('\n'); break;
                    case 't': token.append('\t'); break;
                    case 'r': token.append('\r'); break;
                    case 'b': token.append('\b'); break;
                    case 'f': token.append('\f'); break;
                    case 'u': unicodeNeeded = 4; unicode.clear(); break;
                    default: token.append(QLatin1Char(ch)); break; // \" \\ \/
                    }
                } else if (ch == 'u') {
                    unicodeNeeded = 4; // still must consume the digits
                    unicode.clear();
                }
                continue;
            }
            if (ch == '\\') { escaped = true; continue; }
            if (ch == '"') {
                quoted = false;
                if (!flushKey()) return false;
                token.clear();
                capturing = false;
                continue;
            }
            if (capturing) token.append(QLatin1Char(ch));
            continue;
        }
        switch (ch) {
        case '"':
            quoted = true;
            capturing = !stack.isEmpty() && stack.last().bracket == '{' && stack.last().expectKey;
            token.clear();
            unicode.clear();
            break;
        case '{': case '[':
            if (stack.size() + 1 > MaxDepth) return false;
            stack.append({ch, ch == '{', {}});
            break;
        case '}': case ']':
            if (stack.isEmpty()) return false;
            if ((ch == '}') != (stack.last().bracket == '{')) return false;
            stack.removeLast();
            break;
        case ',':
            if (!stack.isEmpty() && stack.last().bracket == '{') stack.last().expectKey = true;
            break;
        default:
            break;
        }
    }
    return !quoted && stack.isEmpty();
}
}
