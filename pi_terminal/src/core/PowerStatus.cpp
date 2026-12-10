#include "core/PowerStatus.h"

#include <QDir>
#include <QFile>
#include <QTextStream>

#include <QSettings>

#include <chrono>

namespace Power {

QString Status::sourceName(Source value) {
    switch (value) {
    case Source::External: return QStringLiteral("external");
    case Source::Battery: return QStringLiteral("battery");
    case Source::Unknown: break;
    }
    return QStringLiteral("unknown");
}

QString Status::chargeName(ChargeState value) {
    switch (value) {
    case ChargeState::Charging: return QStringLiteral("charging");
    case ChargeState::Discharging: return QStringLiteral("discharging");
    case ChargeState::Full: return QStringLiteral("full");
    case ChargeState::Unknown: break;
    }
    return QStringLiteral("unknown");
}

int calibratePercent(int rawPercent) {
    if (rawPercent <= 0) return 0;
    if (rawPercent > 100) rawPercent = 100;
    // 四舍五入的线性映射：87 -> 100，44 -> 51，0 -> 0。
    const int mapped = (rawPercent * 100 + kRawFullPercent / 2) / kRawFullPercent;
    return mapped > 100 ? 100 : mapped;
}

bool Status::mayAutoShutdown() const {
    // §3.2：失联即未知，不能因未知电量自动关机。
    // 即使知道电量，也只有明确的电池供电且百分比可信时才允许。
    if (source != Source::Battery) return false;
    if (!hasPercent) return false;
    if (percent < 0 || percent > 100) return false;
    return true;
}

PowerStatus::PowerStatus(QObject *parent) : QObject(parent) {
    // 编辑/预览环境可能没有 sysfs，探测失败就安静地什么都不做。
    QTimer::singleShot(0, this, &PowerStatus::startAcpiPolling);
}

namespace {

QString readSysFile(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    return QString::fromUtf8(f.readAll()).trimmed();
}

}  // namespace

void PowerStatus::startAcpiPolling() {
    const QDir root(QStringLiteral("/sys/class/power_supply"));
    if (!root.exists()) return;
    bool found = false;
    for (const QString &name : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QDir node(root.filePath(name));
        if (readSysFile(node.filePath(QStringLiteral("type"))) == QLatin1String("Battery")) {
            found = true;
            break;
        }
    }
    if (!found) return;   // 台式机/无电池设备：保持「未检测到电池」
    acpiAvailable_ = true;
    acpiTimer_.setInterval(10000);   // 10 秒：容量与充电态都不需要更快
    connect(&acpiTimer_, &QTimer::timeout, this, &PowerStatus::pollAcpi);
    acpiTimer_.start();
    pollAcpi();
    emit changed();
}

void PowerStatus::pollAcpi() {
    const QDir root(QStringLiteral("/sys/class/power_supply"));
    for (const QString &name : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QDir node(root.filePath(name));
        if (readSysFile(node.filePath(QStringLiteral("type"))) != QLatin1String("Battery"))
            continue;
        const QString capacity = readSysFile(node.filePath(QStringLiteral("capacity")));
        if (capacity.isEmpty()) continue;
        const QString status = readSysFile(node.filePath(QStringLiteral("status")));
        // voltage_now 单位是微伏；有的驱动不提供，就保持未知。
        const QString microVolts = readSysFile(node.filePath(QStringLiteral("voltage_now")));

        Status next;
        bool ok = false;
        const int pct = capacity.toInt(&ok);
        if (!ok) continue;
        // ACPI 的 status 是内核给的，不是推断：charging/discharging/full 直接采信。
        if (status == QLatin1String("Charging")) {
            next.charge = ChargeState::Charging;
            next.source = Source::External;
        } else if (status == QLatin1String("Discharging")) {
            next.charge = ChargeState::Discharging;
            next.source = Source::Battery;
        } else if (status == QLatin1String("Full")) {
            next.charge = ChargeState::Full;
            next.source = Source::External;
        } else if (status == QLatin1String("Not charging")) {
            // 插着电但没在充：电源在线、充电态未知，别谎称「充电中」。
            next.charge = ChargeState::Unknown;
            next.source = Source::External;
        } else {
            next.charge = ChargeState::Unknown;
            next.source = Source::Unknown;
        }
        next.hasPercent = true;
        next.percent = qBound(0, pct, 100);
        if (!microVolts.isEmpty()) {
            bool vok = false;
            const double volts = microVolts.toDouble(&vok) / 1'000'000.0;
            if (vok && volts > 0.5 && volts < 30.0) {
                next.hasVoltage = true;
                next.voltage = volts;
            }
        }
        chargeInferred_ = false;   // ACPI 是实测值
        update(next);
        return;
    }
}

void PowerStatus::pushSample(double volts, int percent) {
    using namespace std::chrono;
    const qint64 now = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    samples_.append(Sample{now, volts, percent});
    // 只留窗口内的样本：老样本对推断没用，还会让 QVector 一直长。
    while (!samples_.isEmpty() && now - samples_.first().ms > kTrendWindowMs * 6 / 5)
        samples_.removeFirst();
}

Power::ChargeState PowerStatus::inferCharge() {
    if (samples_.size() < 2) return ChargeState::Unknown;
    const Sample &oldest = samples_.first();
    const Sample &newest = samples_.last();
    // 采样跨度不足窗口的 80%（刚启动、或桥板很久才报一次）时不下结论。
    if (newest.ms - oldest.ms < kTrendWindowMs * 8 / 10) return ChargeState::Unknown;
    const double dv = newest.volts - oldest.volts;
    const int dp = newest.percent - oldest.percent;
    if (dv >= kTrendRiseVolts && dp >= 0) return ChargeState::Charging;
    if (dv <= -kTrendRiseVolts || dp < 0) return ChargeState::Discharging;
    // 电压与电量都在抖但没方向：如实说未知，不要用「放电中」冒充。
    return ChargeState::Unknown;
}

void PowerStatus::update(const Status &next) {
    Status s = next;
    // ACPI 机器上没有桥板：不要让 ACPI 读数把 bridgePresent 打开，
    // 否则开发者页的「充电检测方式」会在笔记本上变成可点。
    const bool wasBridge = bridgePresent_;
    if (!acpiAvailable_ && s.hasVoltage) bridgePresent_ = true;
    // 充电方向的两个来源，优先级从高到低：
    //   1) 固件给的 CRATE（真信号，新固件才有）—— 只在开发者选项选了 crate 时用；
    //   2) 电压趋势推断（老固件/没读到时兜底）。
    const bool preferCrate =
        QSettings().value(QStringLiteral("chargeDetectMode"), QStringLiteral("trend")).toString()
        == QLatin1String("crate");
    bool chargeFromCrate = false;
    if (preferCrate && s.hasCrate) {
        // 0.1 %/hr 的死区：静置时 CRATE 会在 0 附近抖，不该来回跳充放电。
        if (s.crate > 0.1) s.charge = ChargeState::Charging;
        else if (s.crate < -0.1) s.charge = ChargeState::Discharging;
        else s.charge = ChargeState::Unknown;
        chargeFromCrate = true;
        chargeInferred_ = false;
    }
    // 先按真实电压推一次方向。硬件没有充电检测时，这是唯一的来源。
    if (!chargeFromCrate && s.hasPercent && s.percent >= 0 && s.percent <= 100 && s.hasVoltage) {
        pushSample(s.voltage, s.percent);
        const ChargeState inferred = inferCharge();
        chargeInferred_ = inferred != ChargeState::Unknown || chargeInferred_;
        if (s.charge == ChargeState::Unknown && inferred != ChargeState::Unknown)
            s.charge = inferred;
    } else if (!s.hasPercent) {
        // 电池被拔掉/电量计失联：历史样本不再代表当前，留着会让下次接上时
        // 拿一段旧电压去推断。
        samples_.clear();
        chargeInferred_ = false;
    }

    // 没有真实来源时拒绝把 unknown 变成具体值：那等于伪造遥测。
    if (s.source != Source::Unknown && s.source == status_.source
        && s.percent == status_.percent && s.charge == status_.charge
        && s.hasVoltage == status_.hasVoltage && s.voltage == status_.voltage
        && s.hasCrate == status_.hasCrate && s.crate == status_.crate)
        return;

    status_ = s;
    // 百分比越界视为无效，不显示假数字。
    if (status_.hasPercent && (status_.percent < 0 || status_.percent > 100))
        status_.hasPercent = false;
    Q_UNUSED(wasBridge);
    emit changed();
}

}  // namespace Power
