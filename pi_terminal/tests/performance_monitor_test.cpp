// 极轻量性能采样器（src/ui/PerformanceMonitor.*）的状态机回归。
//
// 被测类的定时器是**值成员**（PerformanceMonitor.h:67-68），没有 parent 关系，
// 所以 findChildren<QTimer*>() 恒为空——不能拿它证明「没有定时器在跑」。
// 本文件改用它真正的可观测行为：关闭时 sampleFast() 直接 return、不 emit changed，
// 用 QSignalSpy 等过一个采样周期来断言「没有定时器在 tick」。
//
// QSettings 隔离：QStandardPaths::setTestModeEnabled(true) 把配置根指到测试目录，
// 每条用例再用唯一 applicationName 分文件，用例间不继承 enabled/corner/size。
//
// 采样周期是 1 s（fastTimer_）与 5 s（slowTimer_），用例里用 QTRY_VERIFY 等一次
// tick（上限 2.5–3 s），不直接调私有槽。
#include "ui/PerformanceMonitor.h"

#include <QtTest>

#include <QCoreApplication>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>

class PerformanceMonitorTest final : public QObject
{
    Q_OBJECT

private:
    int caseIndex_ = 0;

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("orpi-tests"));
    }

    void init()
    {
        // 唯一 applicationName = 唯一 QSettings 文件；必须在构造被测对象之前设置，
        // 否则 restoreSettings() 会读到上一条用例的 dev/perfMonitor。
        QCoreApplication::setApplicationName(
            QStringLiteral("performance-monitor-%1").arg(++caseIndex_));
        QSettings().clear();
    }

    // 默认关闭：构造后不启动定时器。
    // 断言方式：等 1.2 s（> 1 个 fastTimer_ 周期），changed 必须一次都不发。
    // 如果构造时误启动了 fastTimer_，sampleFast() 会每秒 emit 一次 changed。
    void disabledByDefaultAndNeverTicks()
    {
        PerformanceMonitor monitor;
        QCOMPARE(monitor.enabled(), false);
        QCOMPARE(monitor.corner(), QStringLiteral("tl"));
        QCOMPARE(monitor.size(), QStringLiteral("small"));

        QSignalSpy changed(&monitor, &PerformanceMonitor::changed);
        QVERIFY2(changed.isValid(), "changed 信号未注册，无法观察采样");

        QTest::qWait(1200);
        QVERIFY2(changed.count() == 0,
                 qPrintable(QStringLiteral("关闭状态下 %1 次采样信号：定时器不应启动")
                                .arg(changed.count())));

        // 关闭状态下不采样：内存/CPU 都保持初值，memText 为空。
        QCOMPARE(monitor.cpuPercent(), 0);
        QCOMPARE(monitor.memPercent(), 0);
        QVERIFY2(monitor.memText().isEmpty(),
                 qPrintable(QStringLiteral("关闭状态下 memText 已有值：%1").arg(monitor.memText())));
    }

    // setEnabled(true) 后：同步采一帧 + fastTimer_ 每秒 tick。
    void enablingSamplesWithinRangesAndTicksTimer()
    {
        PerformanceMonitor monitor;
        QSignalSpy changed(&monitor, &PerformanceMonitor::changed);
        QVERIFY(changed.isValid());

        monitor.setEnabled(true);
        QVERIFY(monitor.enabled());

        // setEnabled 内同步调用 sampleFast()：第一帧只建立 /proc/stat 基准，
        // cpuPercent 仍为 0；meminfo 是绝对值，必须立即有数。
        QVERIFY2(monitor.cpuPercent() >= 0 && monitor.cpuPercent() <= 100,
                 qPrintable(QStringLiteral("cpuPercent 越界：%1").arg(monitor.cpuPercent())));
        QVERIFY2(monitor.memPercent() >= 0 && monitor.memPercent() <= 100,
                 qPrintable(QStringLiteral("memPercent 越界：%1").arg(monitor.memPercent())));
        QVERIFY2(!monitor.memText().isEmpty(),
                 "memText 为空：/proc/meminfo 不可读或 MemTotal 缺失");
        static const QRegularExpression kMemText(QStringLiteral("^\\d+\\.\\d/\\d+\\.\\dG$"));
        QVERIFY2(kMemText.match(monitor.memText()).hasMatch(),
                 qPrintable(QStringLiteral("memText 格式不符：%1").arg(monitor.memText())));

        // 不调私有槽：等 fastTimer_ 自己 tick 一次，证明定时器真的起来了。
        const int before = changed.count();
        QTRY_VERIFY_WITH_TIMEOUT(changed.count() > before, 2500);

        monitor.setEnabled(false);
    }

    // setEnabled(false) 后：1 s 采样定时器停掉，不再有 changed。
    void disablingStopsSampling()
    {
        PerformanceMonitor monitor;
        QSignalSpy changed(&monitor, &PerformanceMonitor::changed);
        QVERIFY(changed.isValid());

        monitor.setEnabled(true);
        // setEnabled 同步发 2 次（setEnabled 末尾 + sampleFast 内），再等一次 tick 到 3。
        QTRY_VERIFY_WITH_TIMEOUT(changed.count() >= 3, 3000);

        monitor.setEnabled(false);
        QVERIFY(!monitor.enabled());

        changed.clear();
        QTest::qWait(1300);
        QVERIFY2(changed.count() == 0,
                 qPrintable(QStringLiteral("关闭后仍有 %1 次采样：定时器未停")
                                .arg(changed.count())));
    }

    // corner / size 只接受白名单；非法值必须被忽略（值不变、也不发 changed）。
    void cornerAndSizeOnlyAcceptWhitelist()
    {
        PerformanceMonitor monitor;
        QSignalSpy changed(&monitor, &PerformanceMonitor::changed);
        QVERIFY(changed.isValid());

        const QStringList invalidCorners{
            QStringLiteral("middle"), QStringLiteral("top-left"), QStringLiteral("TL"),
            QStringLiteral("br "), QStringLiteral("BR"), QStringLiteral("brr"), QString()};
        for (const QString &invalid : invalidCorners) {
            monitor.setCorner(invalid);
            QVERIFY2(monitor.corner() == QLatin1String("tl"),
                     qPrintable(QStringLiteral("非法 corner 被接受：\"%1\" → \"%2\"")
                                    .arg(invalid, monitor.corner())));
        }
        QVERIFY2(changed.count() == 0,
                 qPrintable(QStringLiteral("非法 corner 触发了 %1 次 changed")
                                .arg(changed.count())));

        monitor.setCorner(QStringLiteral("br"));
        QCOMPARE(monitor.corner(), QStringLiteral("br"));
        QCOMPARE(changed.count(), 1);
        // 相同值幂等：不重复 emit（QML 侧不该白重绘）。
        monitor.setCorner(QStringLiteral("br"));
        QCOMPARE(changed.count(), 1);

        const QStringList invalidSizes{
            QStringLiteral("medium"), QStringLiteral("huge"), QStringLiteral("Small"),
            QStringLiteral(" small"), QString()};
        for (const QString &invalid : invalidSizes) {
            monitor.setSize(invalid);
            QVERIFY2(monitor.size() == QLatin1String("small"),
                     qPrintable(QStringLiteral("非法 size 被接受：\"%1\" → \"%2\"")
                                    .arg(invalid, monitor.size())));
        }

        monitor.setSize(QStringLiteral("large"));
        QCOMPARE(monitor.size(), QStringLiteral("large"));
    }

    // 合法值落盘：同一 app 名下的新实例必须读回上一次的 corner/size。
    void acceptedLayoutPersistsAcrossInstances()
    {
        {
            PerformanceMonitor monitor;
            monitor.setCorner(QStringLiteral("bl"));
            monitor.setSize(QStringLiteral("large"));
            QCOMPARE(monitor.corner(), QStringLiteral("bl"));
            QCOMPARE(monitor.size(), QStringLiteral("large"));
        }

        PerformanceMonitor restored;
        QCOMPARE(restored.corner(), QStringLiteral("bl"));
        QCOMPARE(restored.size(), QStringLiteral("large"));
        // 只持久化了位置/尺寸，没有意外把开关也打开。
        QVERIFY(!restored.enabled());
    }

    // QSettings 里 enabled=true 时，构造必须直接进采样态（restoreSettings 的启动分支）。
    void restoredEnabledStateStartsSampling()
    {
        QSettings().setValue(QStringLiteral("dev/perfMonitor"), true);

        PerformanceMonitor monitor;
        QVERIFY2(monitor.enabled(), "QSettings 中的 enabled=true 未被构造恢复");

        QSignalSpy changed(&monitor, &PerformanceMonitor::changed);
        QVERIFY(changed.isValid());
        // 构造里的首帧同步采样发生在 spy 之前，这里等定时器自己 tick。
        QTRY_VERIFY_WITH_TIMEOUT(changed.count() >= 1, 3000);

        monitor.setEnabled(false);
    }
};

QTEST_GUILESS_MAIN(PerformanceMonitorTest)
#include "performance_monitor_test.moc"
