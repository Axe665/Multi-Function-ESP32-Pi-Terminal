#pragma once

#include <QObject>
#include <QString>
#include <QTimer>

class QProcess;

// 极轻量性能采样器：只读 /proc 与 /sys，树莓派上额外 fork 一次 vcgencmd 取 GPU 频率。
//
// 设计约束（验收线）：常驻内存 < 500KB，平均 CPU < 0.5%。
// 做法：
// - 关闭开关时**不启动任何定时器**，开销为零；
// - 打开后 1s 采一次 CPU/内存（三次小文件读，微秒级）；
// - GPU 频率只能靠外部命令（树莓派 vcgencmd）或 sysfs（x86 集显），
//   降到 5s 一次，且路径在构造时探测一次后缓存，避免每秒重复探测。
class PerformanceMonitor : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY changed)
    // 位置与尺寸是纯展示参数，跟开关一起存在设备级 QSettings 里（跨用户、跨会话）。
    Q_PROPERTY(QString corner READ corner WRITE setCorner NOTIFY changed)
    Q_PROPERTY(QString size READ size WRITE setSize NOTIFY changed)
    Q_PROPERTY(int cpuPercent READ cpuPercent NOTIFY changed)
    Q_PROPERTY(int cpuMHz READ cpuMHz NOTIFY changed)
    Q_PROPERTY(int memPercent READ memPercent NOTIFY changed)
    Q_PROPERTY(QString memText READ memText NOTIFY changed)
    Q_PROPERTY(QString gpuText READ gpuText NOTIFY changed)
    Q_PROPERTY(bool gpuAvailable READ gpuAvailable NOTIFY changed)
    // 平台名只用于开发者页显示（Raspberry Pi / 通用 Linux）。
    Q_PROPERTY(QString platformLabel READ platformLabel NOTIFY changed)

public:
    explicit PerformanceMonitor(QObject *parent = nullptr);
    ~PerformanceMonitor() override;

    bool enabled() const { return enabled_; }
    void setEnabled(bool enabled);

    QString corner() const { return corner_; }
    void setCorner(const QString &corner);
    QString size() const { return size_; }
    void setSize(const QString &size);

    int cpuPercent() const { return cpuPercent_; }
    int cpuMHz() const { return cpuMHz_; }
    int memPercent() const { return memPercent_; }
    QString memText() const { return memText_; }
    QString gpuText() const { return gpuText_; }
    bool gpuAvailable() const { return gpuSource_ != GpuSource::None; }
    QString platformLabel() const { return platformLabel_; }

signals:
    void changed();

private:
    void sampleFast();
    void sampleSlow();
    void probePlatform();
    void restoreSettings();
    void probeGpu();
    QString readFirstLine(const QString &path) const;
    int readCpuMHz() const;

    enum class GpuSource { None, VcGenCmd, IntelSysfs, AmdHwmon };

    QTimer fastTimer_;
    QTimer slowTimer_;
    bool enabled_ = false;
    QString corner_ = QStringLiteral("tl");
    QString size_ = QStringLiteral("small");

    int cpuPercent_ = 0;
    int cpuMHz_ = 0;
    int memPercent_ = 0;
    QString memText_;

    QString gpuText_;
    GpuSource gpuSource_ = GpuSource::None;
    QString gpuPath_;          // Intel / AMD 的 sysfs 文件
    QString vcgencmdPath_;     // 树莓派上的可执行文件路径
    QString platformLabel_ = QStringLiteral("Linux");
    // vcgencmd 的异步句柄：每次 tick 最多一个在途进程，上一拍没回来就跳过。
    // 旧实现在 GUI 线程 waitForFinished(800)，每 5 秒最多冻 0.8 秒。
    QProcess *gpuProcess_ = nullptr;

    // /proc/stat 上一帧，用来算差值。
    qint64 lastTotal_ = -1;
    qint64 lastIdle_ = 0;
};
