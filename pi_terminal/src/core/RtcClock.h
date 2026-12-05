#pragma once

#include <QObject>
#include <QVariantMap>
#include <QtGlobal>

// 方案 §0.1「时间同步：多源 NTP + RTC 回退；边不可用不影响终端/云时钟」的 RTC 部分。
//
// 边界：
// - 只读 RTC，不改系统时钟（改时钟需要 root，由 systemd-timesyncd/chrony 负责）；
// - 用途是「网络校时全失败时给一个可用的近似时间」+「让偏差可观测」；
// - sysfs 的 since_epoch 是只读入口，普通用户可读；ORPI_RTC_PATH 可覆盖（测试用）。
class RtcClock : public QObject {
    Q_OBJECT
public:
    struct Reading {
        bool available = false;
        qint64 epochMs = 0;   // RTC 里的 Unix 毫秒（UTC）
        qint64 skewMs = 0;    // RTC - 系统墙钟；正值表示 RTC 走得靠前
        QString path;         // 实际读取的路径
        QString error;
    };

    explicit RtcClock(QObject *parent = nullptr);

    // QML/测试入口：按当前系统时间算一次偏差。
    Q_INVOKABLE QVariantMap read() const;
    static Reading readAt(qint64 systemNowMs);
    static QString resolvePath();
};
