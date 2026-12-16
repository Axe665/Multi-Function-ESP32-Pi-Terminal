#pragma once
#include <QByteArray>
#include <QJsonObject>
#include <QString>

// Validates a decrypted PBR control event against the schema in the early P0
// design notes (since removed) §4.2.
// "p0-control-v1" is the only trusted schema. Schema-less attach/detach is the
// pre-P0 bridge frame and is now rejected: PBR command AEAD made the old firmware
// incompatible anyway, so the temporary legacy branch is gone (T-07).
namespace PbrControl {
enum class Verdict { Rejected, Trusted };
struct Result {
    Verdict verdict = Verdict::Rejected;
    QString reason; // f-day1 §7 error code
};
Result validate(const QJsonObject &event);

// §6.4：事件里的 bridge_id 必须与**已认证身份**逐字节相等（不是"格式合法"）。
// expected 为空表示当前会话没有绑定身份（未认证期/未配对），此时不做比对。
// 单独抽出来是为了能单测——它是一条安全判定，不该只存在于串口状态机里。
bool bridgeIdMatches(const QString &expected, const QString &actual);

// f-day1 §4.2 requires rejecting duplicate JSON keys and nesting deeper than 8,
// but Qt's parser silently keeps the last duplicate and accepts any depth. This
// scans the raw bytes before parsing; validate() cannot see what was dropped.
bool payloadAcceptable(const QByteArray &payload);

// 开发期明文桥板（ORANGE_PI_PBR_PLAINTEXT，默认关闭）的白名单判定。
//
// 公开仓库的 S3_PiBridge_LinkIt_Host 只有明文 PBR1+CRC，不跑 pbr-secure-v1
// 握手。为了联调桥板电量，未认证通道只放行桥板级遥测：
//   - battery     电量为数值时必须通过范围检查，valid=false 允许
//   - bridge_status / pong 诊断回复，仅用于界面提示
//
// attach/detach/rfid_card/rfid_status 永远不在此列：未认证的串口输入不能伪造
// 模块接入、刷卡事件或读卡器状态（状态只走已认证会话的事件流）。该函数必须
// 是纯函数，便于单测。
bool plaintextTelemetryEvent(const QJsonObject &event);
}
