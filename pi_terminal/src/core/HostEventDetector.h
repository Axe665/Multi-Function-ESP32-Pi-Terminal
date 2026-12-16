#pragma once

#include "i18n/Translations.h"
#include <QObject>
#include <QJsonObject>
#include <QRegularExpression>
#include <QHash>
#include <QDateTime>
#include <QDebug>

#include "protocol/control_event.h"

// Physical debounce belongs to ESP32. This layer validates bridge identity only.
class HostEventDetector : public QObject {
    Q_OBJECT
public:
    explicit HostEventDetector(QObject *parent = nullptr) : QObject(parent) {}
    static bool valid(const QJsonObject &event) {
        // p0-control-v1 events are validated field by field; the pre-P0
        // schema-less attach/detach is rejected since T-07.
        const auto result = PbrControl::validate(event);
        if (result.verdict == PbrControl::Verdict::Rejected) {
            // battery / pong / bridge_status / replay 是桥板级遥测与诊断应答，
            // 本来就不在 p0-control-v1 控制事件集里：前两者分别由
            // ConnectionManager 的电池通路与诊断通路消费，replay 是 transport
            // 自己的序号告警。它们被拒是正常行为，不该报成校验失败。
            const auto rejectedName = event.value("event").toString();
            const bool controlEvent = rejectedName != QLatin1String("battery")
                && rejectedName != QLatin1String("pong")
                && rejectedName != QLatin1String("bridge_status")
                && rejectedName != QLatin1String("replay");
            // 拒收原因是唯一能区分「桥板字段没补齐」与「事件本身非法」的线索。
            // 静默 return 会让「模块接不进来」完全无法诊断：桥板在正常发、
            // 串口在正常收、transport 也正常分派，却哪一层都没有错误。
            static qint64 lastRejectLog = 0;
            const qint64 nowReject = QDateTime::currentMSecsSinceEpoch();
            if (controlEvent && nowReject - lastRejectLog >= 2000) {
                lastRejectLog = nowReject;
                qWarning().noquote() << i18n::t(QStringLiteral("PBR event: p0-control-v1 校验拒绝")) << result.reason
                                     << "event=" << rejectedName
                                     << "event_id=" << event.value("event_id").toDouble()
                                     << "bridge_id=" << event.value("bridge_id").toString()
                                     << "boot_id=" << event.value("boot_id").toString()
                                     << "schema=" << event.value("schema").toString();
            }
            return false;
        }
        const auto kind = event.value("event").toString();

        // 报告 §5.1 / T-08：RC522 是**桥板级**事件，不带 module_id /
        // module_instance。新协议只带桥板算好的 uid_index（32 字节 HMAC，
        // 64 位小写 hex）；旧固件的 uid/uid_len 已删除，出现即拒绝。
        if (kind == QLatin1String("rfid_card")) {
            if (event.contains(QStringLiteral("uid")) || event.contains(QStringLiteral("uid_len")))
                return false;
            return QRegularExpression("^[0-9a-f]{64}$")
                .match(event.value(QStringLiteral("uid_index")).toString()).hasMatch();
        }
        // RC522 状态遥测也是桥板级事件，PbrControl::validate 已逐字段校验。
        if (kind == QLatin1String("rfid_status")) return true;

        const double id = event.value("module_id").toDouble(-1);
        return (kind == "attach" || kind == "detach") && id >= 1 && id <= 255 && id == int(id)
            && QRegularExpression("^[A-Za-z0-9_-]{1,64}$").match(event.value("module_instance").toString()).hasMatch();
    }

public slots:
    void reset() { last_.clear(); }
    void consume(const QJsonObject &event) {
        if (!valid(event)) return;
        // RFID（刷卡/状态遥测）是桥板级事件：直接上抛，不参与按 instance 的序号窗口。
        const QString eventName = event.value("event").toString();
        if (eventName == QLatin1String("rfid_card")
            || eventName == QLatin1String("rfid_status")) {
            emit detected(event);
            return;
        }
        const auto instance = event.value("module_instance").toString();
        if (event.value("_bridge_sequence").isDouble()) {
            const double number = event.value("_bridge_sequence").toDouble(-1);
            if (!(number >= 1 && number <= 4294967295.0)) return;
            const quint32 sequence = quint32(number);
            if (number != sequence) return;
            if (last_.contains(instance)
                && (sequence == last_.value(instance)
                    || sequence - last_.value(instance) >= 0x80000000u)) {
                // 桥板重启后 PBR 序号回到 1，而按 instance 的窗口还停在旧值：
                // 新会话的第一批事件会被判「回退」丢掉。串口重开时 reset()
                // 会清窗口，但桥板单独复位（USB 不掉）时不会——静默丢弃会让
                // 表现为「模块刚才还好、现在接不进来」。
                static qint64 lastSeqRejectLog = 0;
                const qint64 nowSeqReject = QDateTime::currentMSecsSinceEpoch();
                if (nowSeqReject - lastSeqRejectLog >= 2000) {
                    lastSeqRejectLog = nowSeqReject;
                    qWarning().noquote() << i18n::t(QStringLiteral("PBR event: 按 instance 的序号窗口拒绝"))
                                         << "instance=" << instance
                                         << "seq=" << sequence
                                         << "last=" << last_.value(instance);
                }
                return;
            }
            last_[instance] = sequence;
        }
        emit detected(event);
    }
signals:
    void detected(QJsonObject event);
private:
    QHash<QString, quint32> last_;
};
