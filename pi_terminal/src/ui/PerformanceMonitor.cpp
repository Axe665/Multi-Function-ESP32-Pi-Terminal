#include "PerformanceMonitor.h"
#include "i18n/Translations.h"

#include <QDir>
#include <QtMath>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTextStream>

namespace {

// 一次只读一个小文件，用完就关：不常驻 fd，设备号变化时也不会读到陈旧句柄。
QString readAll(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QString::fromLatin1(file.readAll());
}

} // namespace

PerformanceMonitor::PerformanceMonitor(QObject *parent)
    : QObject(parent)
{
    fastTimer_.setInterval(1000);
    fastTimer_.setTimerType(Qt::VeryCoarseTimer);
    connect(&fastTimer_, &QTimer::timeout, this, &PerformanceMonitor::sampleFast);

    slowTimer_.setInterval(5000);
    slowTimer_.setTimerType(Qt::VeryCoarseTimer);
    connect(&slowTimer_, &QTimer::timeout, this, &PerformanceMonitor::sampleSlow);

    probePlatform();
    restoreSettings();
}

PerformanceMonitor::~PerformanceMonitor()
{
    // 在途的 vcgencmd 直接收掉：QProcess 析构时子进程还在跑会打警告，
    // 而且关闭浮层后也不该再有任何后台动作。
    if (gpuProcess_) {
        gpuProcess_->disconnect(this);
        if (gpuProcess_->state() != QProcess::NotRunning) gpuProcess_->kill();
        gpuProcess_->deleteLater();
        gpuProcess_ = nullptr;
    }
}

void PerformanceMonitor::restoreSettings()
{
    QSettings settings;
    enabled_ = settings.value(QStringLiteral("dev/perfMonitor"), false).toBool();
    const QString corner = settings.value(QStringLiteral("dev/perfMonitorCorner"), QStringLiteral("tl")).toString();
    const QString size = settings.value(QStringLiteral("dev/perfMonitorSize"), QStringLiteral("small")).toString();
    if (QStringList{QStringLiteral("tl"), QStringLiteral("tr"), QStringLiteral("bl"), QStringLiteral("br")}.contains(corner))
        corner_ = corner;
    if (QStringList{QStringLiteral("small"), QStringLiteral("large")}.contains(size))
        size_ = size;
    // 上次退出时开关是开的：直接把定时器拉起来，不经过 setEnabled 的 emit。
    if (enabled_) {
        lastTotal_ = -1;
        // 先把第一帧采出来，否则浮层要空白 1~5 秒才出数。
        // sampleFast 只读 /proc，微秒级；sampleSlow 的 vcgencmd 是异步的，
        // 但按「启动路径不阻塞」的约定，两个都推到事件循环之后跑。
        sampleFast();
        QTimer::singleShot(0, this, &PerformanceMonitor::sampleSlow);
        fastTimer_.start();
        slowTimer_.start();
    }
}

void PerformanceMonitor::setCorner(const QString &corner)
{
    if (corner_ == corner)
        return;
    if (!QStringList{QStringLiteral("tl"), QStringLiteral("tr"), QStringLiteral("bl"), QStringLiteral("br")}.contains(corner))
        return;
    corner_ = corner;
    QSettings().setValue(QStringLiteral("dev/perfMonitorCorner"), corner_);
    emit changed();
}

void PerformanceMonitor::setSize(const QString &size)
{
    if (size_ == size)
        return;
    if (!QStringList{QStringLiteral("small"), QStringLiteral("large")}.contains(size))
        return;
    size_ = size;
    QSettings().setValue(QStringLiteral("dev/perfMonitorSize"), size_);
    emit changed();
}

void PerformanceMonitor::setEnabled(bool enabled)
{
    if (enabled_ == enabled)
        return;
    enabled_ = enabled;
    QSettings().setValue(QStringLiteral("dev/perfMonitor"), enabled_);
    if (enabled_) {
        // 先把上一帧清掉：停用期间 /proc/stat 已经走过很多，差值算出来会失真。
        lastTotal_ = -1;
        sampleFast();
        // GPU 首次采样推到事件循环之后；关闭路径里若还有在途进程也一并收掉。
        QTimer::singleShot(0, this, &PerformanceMonitor::sampleSlow);
        fastTimer_.start();
        slowTimer_.start();
    } else {
        fastTimer_.stop();
        slowTimer_.stop();
        if (gpuProcess_) {
            gpuProcess_->disconnect(this);
            if (gpuProcess_->state() != QProcess::NotRunning) gpuProcess_->kill();
            gpuProcess_->deleteLater();
            gpuProcess_ = nullptr;
        }
    }
    emit changed();
}

QString PerformanceMonitor::readFirstLine(const QString &path) const
{
    return readAll(path).section(QLatin1Char('\n'), 0, 0).trimmed();
}

int PerformanceMonitor::readCpuMHz() const
{
    // 树莓派与多数 x86 都走 cpufreq；单位 kHz。
    const QString khz = readFirstLine(QStringLiteral("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq"));
    bool ok = false;
    const int value = khz.toInt(&ok);
    if (ok && value > 0)
        return qRound(value / 1000.0);

    // 兜底：/proc/cpuinfo 的 "cpu MHz : 4446.150"（部分 x86 没有 cpufreq 目录）。
    const QString info = readAll(QStringLiteral("/proc/cpuinfo"));
    static const QRegularExpression re(QStringLiteral("^cpu MHz\\s*:\\s*([0-9.]+)"),
                                       QRegularExpression::MultilineOption);
    const auto match = re.match(info);
    if (match.hasMatch())
        return qRound(match.captured(1).toDouble());
    return 0;
}

void PerformanceMonitor::probePlatform()
{
    // 设备树里的 model 带尾随 \0：从 QByteArray 的 constData() 转，转换时自然截断。
    QString model;
    QFile modelFile(QStringLiteral("/proc/device-tree/model"));
    if (modelFile.open(QIODevice::ReadOnly))
        model = QString::fromLatin1(modelFile.readAll().constData()).trimmed();
    if (model.contains(QStringLiteral("Raspberry Pi"), Qt::CaseInsensitive)) {
        platformLabel_ = model.isEmpty() ? QStringLiteral("Raspberry Pi") : model;
        vcgencmdPath_ = QStandardPaths::findExecutable(QStringLiteral("vcgencmd"));
        gpuSource_ = vcgencmdPath_.isEmpty() ? GpuSource::None : GpuSource::VcGenCmd;
        return;
    }
    platformLabel_ = model.isEmpty() ? i18n::t(QStringLiteral("通用 Linux")) : model;
    probeGpu();
}

void PerformanceMonitor::probeGpu()
{
    // x86 集显：Intel 的 gt_cur_freq_mhz，AMD 的 hwmon freq1_input（Hz）。
    // 只在构造时扫一遍，命中后缓存路径。
    const QDir drm(QStringLiteral("/sys/class/drm"));
    const QStringList cards = drm.entryList({QStringLiteral("card*")}, QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &card : cards) {
        const QString base = drm.filePath(card);
        const QString intel = base + QStringLiteral("/gt_cur_freq_mhz");
        if (QFileInfo::exists(intel)) {
            gpuSource_ = GpuSource::IntelSysfs;
            gpuPath_ = intel;
            return;
        }
        const QString device = base + QStringLiteral("/device");
        const QDir hwmon(device + QStringLiteral("/hwmon"));
        const QStringList monitors = hwmon.entryList({QStringLiteral("hwmon*")}, QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QString &monitor : monitors) {
            const QString freq = hwmon.filePath(monitor) + QStringLiteral("/freq1_input");
            if (QFileInfo::exists(freq)) {
                gpuSource_ = GpuSource::AmdHwmon;
                gpuPath_ = freq;
                return;
            }
        }
    }
    gpuSource_ = GpuSource::None;
}

void PerformanceMonitor::sampleFast()
{
    if (!enabled_)
        return;

    // ---- CPU 占用：/proc/stat 首行两帧差分 ----
    const QString statLine = readFirstLine(QStringLiteral("/proc/stat"));
    if (statLine.startsWith(QStringLiteral("cpu"))) {
        const QStringList fields = statLine.simplified().split(QLatin1Char(' '));
        qint64 total = 0;
        qint64 idle = 0;
        // fields[0] = "cpu"，后面依次 user nice system idle iowait irq softirq steal ...
        for (int i = 1; i < fields.size() && i <= 8; ++i) {
            const qint64 value = fields.at(i).toLongLong();
            total += value;
            if (i == 4 || i == 5)   // idle + iowait
                idle += value;
        }
        if (lastTotal_ >= 0 && total > lastTotal_) {
            const qint64 dTotal = total - lastTotal_;
            const qint64 dIdle = idle - lastIdle_;
            if (dTotal > 0)
                cpuPercent_ = qBound(0, int(qRound((dTotal - dIdle) * 100.0 / dTotal)), 100);
        }
        lastTotal_ = total;
        lastIdle_ = idle;
    }

    cpuMHz_ = readCpuMHz();

    // ---- 内存：MemTotal - MemAvailable ----
    qint64 totalKb = 0;
    qint64 availableKb = 0;
    const QString meminfo = readAll(QStringLiteral("/proc/meminfo"));
    for (const QString &line : meminfo.split(QLatin1Char('\n'))) {
        if (line.startsWith(QLatin1String("MemTotal:")))
            totalKb = line.simplified().section(QLatin1Char(' '), 1, 1).toLongLong();
        else if (line.startsWith(QLatin1String("MemAvailable:")))
            availableKb = line.simplified().section(QLatin1Char(' '), 1, 1).toLongLong();
    }
    if (totalKb > 0) {
        const qint64 usedKb = totalKb - availableKb;
        memPercent_ = qBound(0, int(qRound(usedKb * 100.0 / totalKb)), 100);
        // 紧凑到一行放得下：0.4/0.9G（Pi 3B 只有 1GB，用 G 不会丢精度）
        memText_ = QStringLiteral("%1/%2G")
                       .arg(usedKb / 1048576.0, 0, 'f', 1)
                       .arg(totalKb / 1048576.0, 0, 'f', 1);
    } else {
        memPercent_ = 0;
        memText_ = QString();
    }

    emit changed();
}

void PerformanceMonitor::sampleSlow()
{
    if (!enabled_)
        return;

    switch (gpuSource_) {
    case GpuSource::VcGenCmd: {
        // "frequency(45)=400000000" → 400 MHz。fork 一次约 5–15ms，所以放 5 秒一档。
        //
        // 异步：旧实现每 5 秒在 GUI 线程 waitForFinished(800)，树莓派上挖矿时
        // 这就是每 5 秒一次可感知的卡顿。现在只发进程，结果经 finished 回来。
        // 上一拍还没回来就跳过这一拍（不排队、不堆积）。
        if (!gpuProcess_) {
            gpuProcess_ = new QProcess(this);
            connect(gpuProcess_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
                    [this](int exitCode, QProcess::ExitStatus status) {
                if (!gpuProcess_) return;
                const QString out = QString::fromLatin1(gpuProcess_->readAllStandardOutput());
                gpuProcess_->deleteLater();
                gpuProcess_ = nullptr;
                // 关闭太碍事：浮层已关时不更新，也不再发信号。
                if (!enabled_) return;
                if (status != QProcess::NormalExit || exitCode != 0) {
                    gpuText_.clear();
                    emit changed();
                    return;
                }
                static const QRegularExpression re(QStringLiteral("=(\\d+)"));
                const auto match = re.match(out);
                gpuText_ = match.hasMatch()
                               ? QStringLiteral("%1 MHz")
                                     .arg(match.captured(1).toLongLong() / 1000000)
                               : QString();
                emit changed();
            });
            connect(gpuProcess_, &QProcess::errorOccurred, this,
                    [this](QProcess::ProcessError error) {
                if (!gpuProcess_ || error != QProcess::FailedToStart) return;
                gpuProcess_->deleteLater();
                gpuProcess_ = nullptr;
                gpuText_.clear();
                emit changed();
            });
            // 800ms 上限；超时 kill 后 finished 仍会到，由上面的回调收尾。
            QTimer::singleShot(800, this, [this] {
                if (!gpuProcess_ || gpuProcess_->state() == QProcess::NotRunning) return;
                gpuProcess_->kill();
            });
            gpuProcess_->start(vcgencmdPath_,
                               {QStringLiteral("measure_clock"), QStringLiteral("core")});
        }
        break;
    }
    case GpuSource::IntelSysfs: {
        const int mhz = readFirstLine(gpuPath_).toInt();
        gpuText_ = mhz > 0 ? QStringLiteral("%1 MHz").arg(mhz) : QString();
        break;
    }
    case GpuSource::AmdHwmon: {
        const qint64 hz = readFirstLine(gpuPath_).toLongLong();
        gpuText_ = hz > 0 ? QStringLiteral("%1 MHz").arg(hz / 1000000) : QString();
        break;
    }
    case GpuSource::None:
        gpuText_.clear();
        break;
    }
}
