// 小天红外护栏控制器（src/ui/xiaotian/controller.*）的设备通道回归。
//
// 能测的面（不启动 GUI、不起真实 TLS 对端）：
//   · 证书指纹格式门禁：start() 只接受 64 个 hex 字符（32 字节），拒空/长度不对/
//     非 hex/大小写混合均按「有效指纹」处理。decodePin() 在 .cpp 的匿名命名空间，
//     只能通过 start() 的可观测结果（running()/message()）间接覆盖；
//   · 失败分类：127.0.0.1:1 无对端时，轮询必须落到「不可达/超时」而不是永远挂着；
//   · demo 自有数据、recording 的认证前置、placement 钳制与持久化、电量钳制；
//   · 未拿到 boot_id 时 setEnabled 不盲发命令。
//
// 不测：HTTP-RPC 请求体构造（send() 是私有，且只有拿到设备 status 后才可达）、
// PIN_MISMATCH/CN_MISMATCH（需要本地 TLS 服务；HttpDeviceClient 已在
// tests/http_device_client_test.cpp 覆盖失败关闭与指纹约定）。
//
// QSettings 隔离：setTestModeEnabled + 每条用例唯一 applicationName。
#include "ui/xiaotian/controller.h"

#include <QtTest>

#include <QCoreApplication>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>

#include <cmath>
#include <limits>

namespace {

// 32 字节 = 64 hex。用小写/大写/混合三种写法验证大小写不敏感。
QString hexPin()
{
    return QStringLiteral("0123456789abcdef").repeated(4);
}

}  // namespace

class XiaotianControllerTest final : public QObject
{
    Q_OBJECT

private:
    int caseIndex_ = 0;

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
    }

    void init()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("orpi-tests"));
        QCoreApplication::setApplicationName(
            QStringLiteral("xiaotian-controller-%1").arg(++caseIndex_));
        QSettings().clear();
    }

    // 指纹门禁：非 64 hex 一律拒绝启动，且提示明确（空指纹 = 不校验，必须失败关闭）。
    void invalidPinsAreRejectedBeforeConnecting()
    {
        IRController controller(false);
        QCOMPARE(controller.running(), false);
        QSignalSpy changed(&controller, &IRController::changed);
        QVERIFY2(changed.isValid(), "changed 信号无法观测");

        QString spaced = hexPin();
        spaced[17] = QLatin1Char(' ');
        QString newline = hexPin();
        newline[0] = QLatin1Char('\n');

        const QStringList invalidPins{
            QString(),                                             // 空
            QString(63, QLatin1Char('a')),                          // 少 1 字节
            QString(65, QLatin1Char('a')),                          // 多 1 字符
            QString(64, QLatin1Char('g')),                          // 非 hex
            spaced,                                                 // 中间有空格
            newline,                                                // 带换行
            QStringLiteral("0x") + QString(62, QLatin1Char('a')),   // 0x 前缀
            QStringLiteral("-") + QString(63, QLatin1Char('a')),    // 前导 -
            QString(32, QChar(0x4E2D)),                             // 32 个中文字符
        };

        for (const QString &pin : invalidPins) {
            controller.start(QStringLiteral("127.0.0.1"), 1, pin, QStringLiteral("token"));
            QVERIFY2(!controller.running(),
                     qPrintable(QStringLiteral("非法指纹被接受（长度 %1）：%2")
                                    .arg(pin.size())
                                    .arg(pin.left(16))));
            QCOMPARE(controller.message(), QStringLiteral("配对文件缺少有效的证书指纹"));
        }
        QCOMPARE(changed.count(), invalidPins.size());
    }

    // 合法指纹（小写/大写/混合）必须通过 decodePin 并进入 running。
    // 端口 1 无对端，析构时 abort 掉在途连接即可，不等待网络。
    void lowerUpperAndMixedCasePinsAreAccepted()
    {
        const QString flash = hexPin();
        for (const QString &pin : {flash.toLower(), flash.toUpper(), flash}) {
            IRController controller(false);
            controller.start(QStringLiteral("127.0.0.1"), 1, pin, QStringLiteral("token"));
            QVERIFY2(controller.running(),
                     qPrintable(QStringLiteral("合法指纹被拒绝：%1").arg(pin.left(16))));
            QVERIFY(controller.message() != QStringLiteral("配对文件缺少有效的证书指纹"));
        }
    }

    // 无对端：连接失败必须分类成「不可达」或「超时」，不能停在「正在连接」。
    void unreachableDeviceReportsFailure()
    {
        IRController controller(false);
        QSignalSpy changed(&controller, &IRController::changed);
        controller.start(QStringLiteral("127.0.0.1"), 1, hexPin(), QStringLiteral("token"));
        QVERIFY(controller.running());
        QVERIFY(!controller.online());

        // 端口 1 通常立刻 ECONNREFUSED → NETWORK；被防火墙丢弃则 4 s 后 TIMEOUT。
        QTRY_VERIFY_WITH_TIMEOUT(controller.message().contains(QStringLiteral("不可达"))
                                     || controller.message().contains(QStringLiteral("超时")),
                                 6000);
        QVERIFY2(!controller.online(), "连接失败后 online 仍为 true");
        QVERIFY2(changed.count() >= 2, "连接失败没有发出 changed（UI 收不到状态）");
    }

    // demo 模式：全部数据本地生成，start() 不建通道，命令只改本地状态。
    void demoModeIsSelfContained()
    {
        IRController controller(true);
        QVERIFY(controller.demo());
        QVERIFY(controller.online());
        QCOMPARE(controller.data().value(QStringLiteral("device_id")).toString(),
                 QStringLiteral("demo"));
        QCOMPARE(controller.data().value(QStringLiteral("enabled")).toBool(), true);
        QCOMPARE(controller.message(), QStringLiteral("演示数据 · 未连接真实设备"));

        controller.start(QStringLiteral("127.0.0.1"), 1, hexPin(), QStringLiteral("token"));
        QVERIFY2(!controller.running(), "demo 模式不该建立真实通道");

        controller.setEnabled(false);
        QCOMPARE(controller.data().value(QStringLiteral("enabled")).toBool(), false);
        QCOMPARE(controller.data().value(QStringLiteral("mode")).toString(),
                 QStringLiteral("standby"));

        // 停用状态下光束命令不生效。
        const int changesBefore = controller.data().value(QStringLiteral("changes")).toInt();
        controller.demoToggleBeam();
        QCOMPARE(controller.data().value(QStringLiteral("changes")).toInt(), changesBefore);

        controller.setEnabled(true);
        QCOMPARE(controller.data().value(QStringLiteral("mode")).toString(),
                 QStringLiteral("monitoring"));
        controller.demoToggleBeam();
        QCOMPARE(controller.data().value(QStringLiteral("changes")).toInt(), changesBefore + 1);
        QCOMPARE(controller.data().value(QStringLiteral("state")).toString(),
                 QStringLiteral("blocked"));
        controller.demoToggleBeam();
        QCOMPARE(controller.data().value(QStringLiteral("state")).toString(),
                 QStringLiteral("clear"));

        const bool wired = controller.data().value(QStringLiteral("pogo")).toMap()
                               .value(QStringLiteral("wired")).toBool();
        controller.demoTogglePogo();
        QCOMPARE(controller.data().value(QStringLiteral("pogo")).toMap()
                     .value(QStringLiteral("wired")).toBool(),
                 !wired);
    }

    // 记录是宿主侧语义：未认证必须拒绝；认证被清空时必须强制关掉记录的界面态。
    void recordingRequiresAuthenticatedUser()
    {
        IRController controller(true);
        QVERIFY(!controller.authenticated());

        controller.setRecording(true);
        QCOMPARE(controller.data().value(QStringLiteral("recording")).toBool(), false);
        QCOMPARE(controller.message(), QStringLiteral("请先通过终端完成身份认证"));

        controller.setAuthenticatedUser(QStringLiteral("user-key"));
        QVERIFY(controller.authenticated());
        controller.setRecording(true);
        QCOMPARE(controller.data().value(QStringLiteral("recording")).toBool(), true);

        controller.setRecording(false);
        QCOMPARE(controller.data().value(QStringLiteral("recording")).toBool(), false);
        QCOMPARE(controller.message(), QStringLiteral("已停止记录"));

        controller.setRecording(true);
        controller.setAuthenticatedUser(QString());
        QVERIFY(!controller.authenticated());
        QVERIFY2(!controller.data().value(QStringLiteral("recording")).toBool(),
                 "认证被清空后 recording 仍为 true");
    }

    // placement：默认值来自 QSettings；越界钳制；非有限值整条忽略；跨实例持久化。
    void placementClampsAndPersists()
    {
        IRController first(false);
        const QVariantMap defaults = first.placement();
        QCOMPARE(defaults.value(QStringLiteral("name")).toString(),
                 QStringLiteral("实验室入口"));
        QCOMPARE(defaults.value(QStringLiteral("x")).toDouble(), 0.5);
        QCOMPARE(defaults.value(QStringLiteral("y")).toDouble(), 0.5);
        QCOMPARE(defaults.value(QStringLiteral("angle")).toDouble(), 0.0);
        QCOMPARE(defaults.value(QStringLiteral("length")).toDouble(), 0.45);

        first.setPlacement(QStringLiteral("走廊"), 0.7, 0.3, 45.0, 0.5);
        QCOMPARE(first.placement().value(QStringLiteral("name")).toString(),
                 QStringLiteral("走廊"));
        QVERIFY(qAbs(first.placement().value(QStringLiteral("x")).toDouble() - 0.7) < 1e-9);
        QVERIFY(qAbs(first.placement().value(QStringLiteral("y")).toDouble() - 0.3) < 1e-9);
        QVERIFY(qAbs(first.placement().value(QStringLiteral("angle")).toDouble() - 45.0) < 1e-9);
        QVERIFY(qAbs(first.placement().value(QStringLiteral("length")).toDouble() - 0.5) < 1e-9);

        // 越界全部钳制：x/y ∈ [0.05,0.95]，angle ∈ [-180,180]，length ∈ [0.15,0.7]，
        // name 截到 64 字符。
        first.setPlacement(QString(100, QLatin1Char('x')), 2.0, -1.0, 999.0, 5.0);
        QCOMPARE(first.placement().value(QStringLiteral("name")).toString().size(), 64);
        QCOMPARE(first.placement().value(QStringLiteral("x")).toDouble(), 0.95);
        QCOMPARE(first.placement().value(QStringLiteral("y")).toDouble(), 0.05);
        QCOMPARE(first.placement().value(QStringLiteral("angle")).toDouble(), 180.0);
        QCOMPARE(first.placement().value(QStringLiteral("length")).toDouble(), 0.7);

        // 非有限值：整条命令丢弃，不污染当前布局。
        const double nan = std::numeric_limits<double>::quiet_NaN();
        first.setPlacement(QStringLiteral("ignored"), nan, 0.5, 0.0, 0.5);
        QCOMPARE(first.placement().value(QStringLiteral("name")).toString().size(), 64);
        QCOMPARE(first.placement().value(QStringLiteral("x")).toDouble(), 0.95);

        // 写盘后新实例（同一 device layout = "unbound"）必须读回。
        IRController second(false);
        QCOMPARE(second.placement().value(QStringLiteral("name")).toString().size(), 64);
        QCOMPARE(second.placement().value(QStringLiteral("x")).toDouble(), 0.95);
        QCOMPARE(second.placement().value(QStringLiteral("y")).toDouble(), 0.05);
        QCOMPARE(second.placement().value(QStringLiteral("angle")).toDouble(), 180.0);
        QCOMPARE(second.placement().value(QStringLiteral("length")).toDouble(), 0.7);
    }

    // 电量只接受 0..100；越界一律当「无效」(-1)，不能把 101% 显示给用户。
    void batteryIsClampedToValidRange()
    {
        IRController controller(false);
        QVERIFY(!controller.hostBatteryValid());
        QCOMPARE(controller.hostBatteryPercent(), -1);

        controller.setHostBattery(80);
        QVERIFY(controller.hostBatteryValid());
        QCOMPARE(controller.hostBatteryPercent(), 80);

        controller.setHostBattery(101);
        QVERIFY(!controller.hostBatteryValid());
        QCOMPARE(controller.hostBatteryPercent(), -1);

        controller.setHostBattery(0);
        QVERIFY(controller.hostBatteryValid());
        QCOMPARE(controller.hostBatteryPercent(), 0);

        controller.setHostBattery(-7);
        QVERIFY(!controller.hostBatteryValid());
        QCOMPARE(controller.hostBatteryPercent(), -1);
    }

    // 还没拿到设备 status（boot_id 为空）时，setEnabled 不能凭旧状态盲发命令，
    // 而是补一次状态读取并提示重试。
    void enablingWithoutDeviceStatusAsksForRetry()
    {
        IRController controller(false);
        QCOMPARE(controller.running(), false);

        controller.setEnabled(true);
        QCOMPARE(controller.message(), QStringLiteral("正在读取设备状态，请稍后重试"));
        QVERIFY(!controller.online());
        QCOMPARE(controller.running(), false);
    }
};

QTEST_GUILESS_MAIN(XiaotianControllerTest)
#include "xiaotian_controller_test.moc"
