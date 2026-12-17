// 开发期明文桥板的电量遥测白名单（P2 路线）。
//
// 这里只验证"未认证通道能进什么、不能进什么"；它不是 pbr-secure-v1 的
// 替代品——生产通道仍然只走 AEAD，attach/detach 永远不在白名单内。
#include "protocol/control_event.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QtTest>

namespace {
QJsonObject batteryEvent(const QJsonObject &battery)
{
    return QJsonObject{{QStringLiteral("event"), QStringLiteral("battery")},
                       {QStringLiteral("uptime_ms"), 1234},
                       {QStringLiteral("battery"), battery}};
}
QJsonObject validBattery()
{
    return QJsonObject{{QStringLiteral("valid"), true},
                       {QStringLiteral("volts"), 3.82},
                       {QStringLiteral("percent"), 45},
                       {QStringLiteral("source"), QStringLiteral("battery")}};
}
}

class BridgeBatteryTest : public QObject {
    Q_OBJECT

private slots:
    // 正常电量：通过，且字段范围合理。
    void validBatteryIsAccepted()
    {
        QVERIFY(PbrControl::plaintextTelemetryEvent(batteryEvent(validBattery())));
    }

    // 明确"无电池"也必须能上报，否则上层无法区分"没数据"和"没电池"。
    void invalidBatteryIsAccepted()
    {
        QVERIFY(PbrControl::plaintextTelemetryEvent(
            batteryEvent(QJsonObject{{QStringLiteral("valid"), false}})));
    }

    // 缺 battery 对象 → 拒绝。
    void missingBatteryObjectIsRejected()
    {
        QVERIFY(!PbrControl::plaintextTelemetryEvent(
            QJsonObject{{QStringLiteral("event"), QStringLiteral("battery")}}));
    }

    // valid 不是布尔 → 拒绝（避免把缺失字段当 true）。
    void nonBooleanValidIsRejected()
    {
        QJsonObject battery = validBattery();
        battery[QStringLiteral("valid")] = QStringLiteral("true");
        QVERIFY(!PbrControl::plaintextTelemetryEvent(batteryEvent(battery)));
    }

    // 百分比越界 / 非整数 → 拒绝。
    void outOfRangePercentIsRejected()
    {
        for (const double percent : {-1.0, 101.0, 45.5}) {
            QJsonObject battery = validBattery();
            battery[QStringLiteral("percent")] = percent;
            QVERIFY2(!PbrControl::plaintextTelemetryEvent(batteryEvent(battery)),
                     qPrintable(QStringLiteral("percent=%1 应被拒绝").arg(percent)));
        }
    }

    // 电压越界 → 拒绝（2.0–4.5 V 是单节锂电的合理窗口）。
    void outOfRangeVoltsIsRejected()
    {
        for (const double volts : {0.0, 1.9, 4.6, 12.0}) {
            QJsonObject battery = validBattery();
            battery[QStringLiteral("volts")] = volts;
            QVERIFY2(!PbrControl::plaintextTelemetryEvent(batteryEvent(battery)),
                     qPrintable(QStringLiteral("volts=%1 应被拒绝").arg(volts)));
        }
    }

    // 诊断回复可以过；模块事件不行。
    void moduleEventsAreNotTelemetry()
    {
        QVERIFY(PbrControl::plaintextTelemetryEvent(
            QJsonObject{{QStringLiteral("event"), QStringLiteral("pong")}}));
        QVERIFY(PbrControl::plaintextTelemetryEvent(
            QJsonObject{{QStringLiteral("event"), QStringLiteral("bridge_status")}}));
        for (const QString kind : {QStringLiteral("attach"), QStringLiteral("detach"),
                                   QStringLiteral("rfid_card"), QStringLiteral("rfid_status"),
                                   QStringLiteral("ack")}) {
            QVERIFY2(!PbrControl::plaintextTelemetryEvent(
                         QJsonObject{{QStringLiteral("event"), kind}}),
                     qPrintable(kind + QStringLiteral(" 不应进入明文遥测通道")));
        }
    }

    // 原始字节层：重复键必须被拒（Qt 解析器会静默保留最后一个）。
    void duplicateKeysAreRejected()
    {
        const QByteArray payload =
            "{\"event\":\"battery\",\"battery\":{\"valid\":true,\"percent\":5,\"percent\":95}}";
        QVERIFY(!PbrControl::payloadAcceptable(payload));
        QVERIFY(PbrControl::payloadAcceptable(
            "{\"event\":\"battery\",\"battery\":{\"valid\":true,\"percent\":5}}"));
    }
};

QTEST_GUILESS_MAIN(BridgeBatteryTest)
#include "bridge_battery_test.moc"
