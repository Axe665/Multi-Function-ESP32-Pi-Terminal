#pragma once

#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>

// 电池/供电状态（报告 §13 + §3.2「失联即未知」）。
//
// P0 没有桥板遥测来源，因此这里**只做占位与语义**：
//   - 供电来源默认 unknown，绝不猜成"电池"或"外接"
//   - 电量未知时不得自动关机，也不显示假的百分比
//   - 桥板上报接口就位后，由 ESP 侧填 chargePercent / source
//
// 报告原文：电池电量计不能替代 USB/外部供电检测；无可靠检测接线时，
// 供电来源应保持 unknown。
namespace Power {

enum class Source {
    Unknown,      // 默认：没有可靠检测
    External,     // 明确检测到外部供电
    Battery,      // 明确检测到仅电池
};

enum class ChargeState {
    Unknown,
    Charging,
    Discharging,
    Full,
};

// 桥板 MAX17043 的 SOC 是芯片直接算的，但这块电池正常充满时它只报到 87%
// （此前看到的 100% 是把电池强行灌到过充才出现的读数）。以 87% 作为满电
// 标定，线性映射到 0..100；超过满电读数的按 100 处理。
//
// 标定放在 Pi 侧而不是桥板固件：改完不用重新烧板。将来若把标定挪进固件，
// 必须同时删掉这里的映射，否则会双重放大。
constexpr int kRawFullPercent = 87;
int calibratePercent(int rawPercent);

// 趋势推断的窗口与阈值（2026-12 定）：桥板没有 PG/VBUS，拿不到「正在充电」，
// 只能看电压走向。5 分钟里升了 0.02 V 且电量没掉，才认为在充电；掉 0.02 V
// 或电量下降认为在放电；不够明显就保持 Unknown（宁可不说，不要瞎说）。
constexpr qint64 kTrendWindowMs = 5 * 60 * 1000;
constexpr double kTrendRiseVolts = 0.02;

struct Status {
    Source source = Source::Unknown;
    ChargeState charge = ChargeState::Unknown;
    bool hasPercent = false;   // false 时 percent 无意义
    int percent = 0;
    // 电池电压（V）。桥板会报，端侧以前把它丢了；-1 表示未知。
    bool hasVoltage = false;
    double voltage = -1.0;
    // MAX17043 的 CRATE（%/hr）：正=充电、负=放电。桥板没有 PG/VBUS，
    // 这是唯一能直接给出充放电方向的硬件信号（新固件才会带这个字段）。
    bool hasCrate = false;
    double crate = 0.0;

    static QString sourceName(Source value);
    static QString chargeName(ChargeState value);
    // 是否允许基于电量触发关机。未知时一律 false。
    bool mayAutoShutdown() const;
};

// Pi 侧只读视图。数据来源未接入时全部保持 unknown。
class PowerStatus : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString source READ sourceName NOTIFY changed)
    Q_PROPERTY(QString charge READ chargeName NOTIFY changed)
    Q_PROPERTY(bool known READ known NOTIFY changed)
    Q_PROPERTY(int percent READ percent NOTIFY changed)
    // 电压（V），未知时为 -1。设置里的「电池」页要显示它，方便核对 87% 标定。
    Q_PROPERTY(double voltage READ voltage NOTIFY changed)
    // 充电态是不是推断出来的（而不是硬件直接给的）。UI 据此决定措辞：
    // 推断值不能说得像实测值一样肯定。
    Q_PROPERTY(bool chargeInferred READ chargeInferred NOTIFY changed)
    // 这台机器有没有标准 ACPI 电池（笔记本有，Pi 没有）。有的话充电态直接来自
    // 内核，不需要推断，也不该让用户看到「检测方式」这种选项。
    Q_PROPERTY(bool acpiAvailable READ acpiAvailable NOTIFY changed)
    // 桥板是否上报过电量（Pi 场景）。「充电检测方式」只有在这种设备上才有意义。
    Q_PROPERTY(bool bridgePresent READ bridgePresent NOTIFY changed)
    // 是否真的接了电池。台式机为 false，界面显示「未检测到电池」。
    Q_PROPERTY(bool hasBattery READ hasBattery NOTIFY changed)

public:
    explicit PowerStatus(QObject *parent = nullptr);

    const Status &status() const { return status_; }
    // 遥测未来接入时由 ESP 侧数据填；现在只允许置为 unknown。
    void update(const Status &next);

    QString sourceName() const { return Status::sourceName(status_.source); }
    QString chargeName() const { return Status::chargeName(status_.charge); }
    bool known() const { return status_.source != Source::Unknown; }
    int percent() const { return status_.hasPercent ? status_.percent : -1; }
    double voltage() const { return status_.hasVoltage ? status_.voltage : -1.0; }
    bool chargeInferred() const { return chargeInferred_; }
    bool acpiAvailable() const { return acpiAvailable_; }
    bool bridgePresent() const { return bridgePresent_; }
    // 给 QML 直接判断用：电池是否真的接上（没电池的台式机要显示「未检测到电池」）。
    bool hasBattery() const { return status_.hasPercent; }

signals:
    void changed();

private:
    struct Sample {
        qint64 ms = 0;
        double volts = 0.0;
        int percent = 0;
    };
    void pushSample(double volts, int percent);
    ChargeState inferCharge();
    // ACPI 电池：读 /sys/class/power_supply 下 type=Battery 的节点。
    // 台式机没有电池，这里探测不到就什么都不做（保持「未检测到电池」）。
    void startAcpiPolling();
    void pollAcpi();

    Status status_;
    QVector<Sample> samples_;      // 只保留最近一个窗口，最多十几条
    bool chargeInferred_ = false;  // 当前 charge 是否来自推断
    bool acpiAvailable_ = false;
    bool bridgePresent_ = false;
    QTimer acpiTimer_;
};

}  // namespace Power
