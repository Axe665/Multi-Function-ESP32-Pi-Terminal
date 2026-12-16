// T-11：宿主 ↔ worker 的真实 IPC 端到端测试。
//
// 这里不 mock IPC：真的连 Unix socket、真的发 p0-worker-v1 帧、
// 真的加载 example_module.so 并让模块回业务数据。
// 用 degraded 模式（直接起 worker 二进制）跑，因为测试机不必装 systemd unit；
// 隔离声明本身由 worker_isolation_test 静态校验。
#include "core/ModuleWorkerClient.h"
#include "core/WorkerIpc.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

class ModuleWorkerIpcTest : public QObject {
    Q_OBJECT

private:
    QString workerBinary() const
    {
        // 优先用构建树里的 worker（ctest 的工作目录就是 build 根）。
        const QString local = QCoreApplication::applicationDirPath() + QStringLiteral("/module_worker");
        if (QFile::exists(local)) return local;
        return QStringLiteral("/opt/orange-pi-terminal/libexec/orange-pi-terminal/module_worker");
    }

private slots:
    void initTestCase()
    {
        // 单元测试不依赖已安装的 systemd 单元：强制走降级直连。
        qputenv("ORANGE_PI_WORKER_FORCE_DEGRADED", "1");
        QVERIFY2(QFile::exists(workerBinary()), qPrintable(workerBinary()));
    }

    // socket 路径与 unit 名必须由同一套规则推导，否则宿主永远连不上。
    void socketPathAndUnitNameAgree()
    {
        QCOMPARE(WorkerIpc::unitName(QStringLiteral("s1")),
                 QStringLiteral("orange-pi-worker@s1.service"));
        QCOMPARE(WorkerIpc::socketPath(QStringLiteral("s1")),
                 QStringLiteral("/run/orange-pi-worker-s1/ipc.sock"));
        // 非法字符被过滤，两处保持一致。
        QCOMPARE(WorkerIpc::safeToken(QStringLiteral("a/b..c")), QStringLiteral("abc"));
        QVERIFY(WorkerIpc::socketPath(QStringLiteral("../evil")).contains(QStringLiteral("..")) == false);
    }

    // 真实 IPC：起 worker、加载 example 模块、发业务数据、拿回 OK。
    void workerLoadsModuleAndAcceptsBusinessData()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("ipc.sock"));

        // example 模块的 .so 在构建树里（modules/example/），源码树只有 qml。
        const QString moduleDir = QDir(QCoreApplication::applicationDirPath())
            .filePath(QStringLiteral("modules/example"));
        QVERIFY2(QDir(moduleDir).exists(), qPrintable(moduleDir));
        const QString libraryPath = moduleDir + QStringLiteral("/libexample_module.so");
        QVERIFY2(QFile::exists(libraryPath), qPrintable(libraryPath));

        // 宿主与 worker 共用同一 socket 路径：显式覆盖到临时目录。
        qputenv("ORANGE_PI_WORKER_SOCKET", socketPath.toUtf8());
        qputenv("ORANGE_PI_MODULE_WORKER", workerBinary().toUtf8());

        security::ModuleWorkerClient client;

        const QJsonObject transport{{"transport_mode", "fixed_hotspot_lan"},
                                    {"token", "test-token"}};
        // §E-1：start() 只提交请求，成败经 started 信号回传。
        QSignalSpy started(&client, &security::ModuleWorkerClient::started);
        QVERIFY2(client.start(QStringLiteral("ipc-test"), libraryPath, transport),
                 qPrintable(client.errorCode() + QLatin1Char(' ') + client.lastError()));
        QVERIFY2(started.wait(5000), "start did not finish");
        QVERIFY2(started.last().at(0).toBool(),
                 qPrintable(started.last().at(1).toString()));
        QVERIFY(client.isRunning());
        QVERIFY2(client.degraded(), "tests must not require an installed systemd unit");

        // 业务数据：example 模块的 on_data 接受任意 payload 并回报。
        QVERIFY2(client.sendData(QByteArrayLiteral("{\"probe\":1}")),
                 qPrintable(client.errorCode()));

        // 超 512 字节必须在客户端就拒绝，不进 IPC。
        QVERIFY(!client.sendData(QByteArray(513, 'x')));
        QCOMPARE(client.errorCode(), QStringLiteral("INVALID_MESSAGE"));

        client.stop();
        QVERIFY(!client.isRunning());
    }

    // 模块库缺失时异步结果必须是失败（而不是"连上了就算成功"），
    // 否则宿主会在没有任何可用模块的情况下宣告 ready。
    void missingLibraryFailsClosed()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        qputenv("ORANGE_PI_WORKER_SOCKET", dir.filePath(QStringLiteral("ipc.sock")).toUtf8());
        qputenv("ORANGE_PI_MODULE_WORKER", workerBinary().toUtf8());

        security::ModuleWorkerClient client;
        QSignalSpy started(&client, &security::ModuleWorkerClient::started);
        QVERIFY(client.start(QStringLiteral("ipc-missing"),
                             dir.filePath(QStringLiteral("libmissing.so")), {}));
        QVERIFY2(started.wait(5000), "start did not finish");
        QCOMPARE(started.last().at(0).toBool(), false);
        QVERIFY(!client.errorCode().isEmpty());
        client.stop();
    }

    // §8.4：模块自定义动作必须能经 IPC 传到模块（自定义模块页的按钮）。
    void moduleActionReachesWorker()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        qputenv("ORANGE_PI_WORKER_SOCKET", dir.filePath(QStringLiteral("ipc.sock")).toUtf8());
        qputenv("ORANGE_PI_MODULE_WORKER", workerBinary().toUtf8());

        const QString moduleDir = QDir(QCoreApplication::applicationDirPath())
            .filePath(QStringLiteral("modules/example"));
        const QString libraryPath = moduleDir + QStringLiteral("/libexample_module.so");
        QVERIFY(QFile::exists(libraryPath));

        security::ModuleWorkerClient client;
        QSignalSpy started(&client, &security::ModuleWorkerClient::started);
        QVERIFY2(client.start(QStringLiteral("action-test"), libraryPath,
                              QJsonObject{{"transport_mode", "fixed_hotspot_lan"}}),
                 qPrintable(client.errorCode() + QLatin1Char(' ') + client.lastError()));
        QVERIFY2(started.wait(5000), "start did not finish");
        QVERIFY2(started.last().at(0).toBool(), qPrintable(started.last().at(1).toString()));

        // manifest 里声明的动作（example 模块有 "open"/"start"/"stop" 等）。
        QVERIFY2(client.invokeAction(QStringLiteral("start")),
                 qPrintable(client.errorCode()));

        // 非法动作名在客户端就被拒（不把任意字符串传进模块）。
        QVERIFY(!client.invokeAction(QString()));
        QCOMPARE(client.errorCode(), QStringLiteral("INVALID_MESSAGE"));
        QVERIFY(!client.invokeAction(QString(65, 'a')));

        client.stop();
    }

    // 宿主告知当前 lane（transportConnected）后，worker 调
    // pi_module_on_transport_connected，模块动作里的 send_data 应带实际 transport。
    // 此前 worker 固定按 2=LAN 传 on_data，BLE 会话上的模块动作会发错链路。
    void transportConnectedReachesModule()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        qputenv("ORANGE_PI_WORKER_SOCKET", dir.filePath(QStringLiteral("ipc.sock")).toUtf8());
        qputenv("ORANGE_PI_MODULE_WORKER", workerBinary().toUtf8());

        const QString moduleDir = QDir(QCoreApplication::applicationDirPath())
            .filePath(QStringLiteral("modules/example"));
        const QString libraryPath = moduleDir + QStringLiteral("/libexample_module.so");
        QVERIFY(QFile::exists(libraryPath));

        security::ModuleWorkerClient client;
        QSignalSpy started(&client, &security::ModuleWorkerClient::started);
        QVERIFY2(client.start(QStringLiteral("transport-test"), libraryPath,
                              QJsonObject{{"transport_mode", "dual_ble_first"}}),
                 qPrintable(client.errorCode() + QLatin1Char(' ') + client.lastError()));
        QVERIFY2(started.wait(5000), "start did not finish");
        QVERIFY2(started.last().at(0).toBool(), qPrintable(started.last().at(1).toString()));

        QSignalSpy downlink(&client, &security::ModuleWorkerClient::downlinkRequested);
        QVERIFY(client.notifyTransport(1));
        QVERIFY2(client.invokeAction(QStringLiteral("start")), qPrintable(client.errorCode()));
        QTRY_VERIFY(downlink.count() >= 1);
        QCOMPARE(downlink.at(0).at(0).toInt(), 1);

        QVERIFY(client.notifyTransport(2));
        QVERIFY2(client.invokeAction(QStringLiteral("start")), qPrintable(client.errorCode()));
        QTRY_VERIFY(downlink.count() >= 2);
        QCOMPARE(downlink.at(1).at(0).toInt(), 2);

        // 非法 lane（不是 1/2）必须被拒绝，不猜测。
        QVERIFY(!client.notifyTransport(3));
        QCOMPARE(client.errorCode(), QStringLiteral("INVALID_MESSAGE"));

        client.stop();
    }

};

QTEST_GUILESS_MAIN(ModuleWorkerIpcTest)
#include "module_worker_ipc_test.moc"
