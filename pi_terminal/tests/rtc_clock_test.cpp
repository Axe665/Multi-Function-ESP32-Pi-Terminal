// 方案 §0.1「多源 NTP + RTC 回退」的 RTC 半边。
// 测的是只读读取与偏差计算；不改系统时钟（改时钟需要 root）。
#include <QtTest>

#include <QFile>
#include <QTemporaryDir>

#include "core/RtcClock.h"

class RtcClockTest : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QString writeRtc(const QByteArray &content)
    {
        const QString path = dir_.filePath(QStringLiteral("since_epoch"));
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly)) return {};
        file.write(content);
        file.close();
        return path;
    }

private slots:
    void initTestCase() { QVERIFY(dir_.isValid()); }

    void cleanup() { qunsetenv("ORPI_RTC_PATH"); }

    void readsEpochAndComputesSkew()
    {
        const qint64 rtcSeconds = 1794390142;
        const QString path = writeRtc(QByteArray::number(rtcSeconds) + "\n");
        QVERIFY(!path.isEmpty());
        qputenv("ORPI_RTC_PATH", path.toUtf8());

        // 系统时钟比 RTC 慢 90 s：skew = RTC - system = +90000（RTC 走得靠前）。
        const qint64 systemNowMs = rtcSeconds * 1000 - 90000;
        const RtcClock::Reading reading = RtcClock::readAt(systemNowMs);
        QVERIFY2(reading.available, qPrintable(reading.error));
        QCOMPARE(reading.epochMs, rtcSeconds * 1000);
        QCOMPARE(reading.skewMs, qint64(90000));
        QCOMPARE(reading.path, path);
    }

    void missingFileIsUnavailable()
    {
        qputenv("ORPI_RTC_PATH", dir_.filePath(QStringLiteral("nope")).toUtf8());
        const RtcClock::Reading reading = RtcClock::readAt(1000);
        QVERIFY(!reading.available);
        QVERIFY(!reading.error.isEmpty());
        QCOMPARE(reading.epochMs, qint64(0));
    }

    // 未初始化的 RTC 报 0，不能当成 1970 年 1 月 1 日这个"有效时间"。
    void zeroEpochIsUnavailable()
    {
        const QString path = writeRtc("0\n");
        QVERIFY(!path.isEmpty());
        qputenv("ORPI_RTC_PATH", path.toUtf8());
        const RtcClock::Reading reading = RtcClock::readAt(1000);
        QVERIFY(!reading.available);
        QCOMPARE(reading.error, QStringLiteral("rtc value invalid"));
    }

    void garbageContentIsUnavailable()
    {
        const QString path = writeRtc("not-a-number\n");
        QVERIFY(!path.isEmpty());
        qputenv("ORPI_RTC_PATH", path.toUtf8());
        QVERIFY(!RtcClock::readAt(1000).available);
    }

    // QML 入口返回的 key 是界面契约的一部分，改名要同步改 TimeSync.qml。
    void qmlMapCarriesContractKeys()
    {
        const QString path = writeRtc("1794390142\n");
        QVERIFY(!path.isEmpty());
        qputenv("ORPI_RTC_PATH", path.toUtf8());
        RtcClock clock;
        const QVariantMap map = clock.read();
        QVERIFY(map.value(QStringLiteral("available")).toBool());
        QVERIFY(map.contains(QStringLiteral("epochMs")));
        QVERIFY(map.contains(QStringLiteral("skewMs")));
        QVERIFY(map.contains(QStringLiteral("path")));
    }

    // 默认路径解析在未设置环境变量时也要返回一个可读字符串（真实设备上存在）。
    void resolvePathFallsBackToSysfs()
    {
        qunsetenv("ORPI_RTC_PATH");
        const QString path = RtcClock::resolvePath();
        QVERIFY2(path.startsWith(QStringLiteral("/sys/class/rtc/")),
                 qPrintable(path));
    }
};

QTEST_MAIN(RtcClockTest)
#include "rtc_clock_test.moc"
