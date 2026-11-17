// worker 路径的异步语义测试（T-11）。
//
// 与已删除的旧 session_test 的区别：那个测的是同进程 QLibrary 的同步回调，
// 这里测 worker 进程 IPC 的异步行为。
//
// §E-1 起宿主侧完全异步：start() 只提交请求，成败经 started 信号回传；
// 因此每个用例都必须用 QSignalSpy 等 started，不能再断言 start() 的返回值。
//
// 本机没有 systemd unit，所以走 degraded 路径（直接起二进制）。
// degraded 不得当作隔离证据 —— 只验证 IPC 与崩溃隔离。
#include "core/ModuleWorkerClient.h"
#include "core/WorkerIpc.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>


using namespace security;

class ModuleWorkerAsyncTest : public QObject {
    Q_OBJECT

private:
    QTemporaryDir dir_;

    // 每个用例独立 socket，避免 /run 路径互相覆盖。
    void useSession(const QString &name)
    {
        qputenv("ORANGE_PI_WORKER_SOCKET",
                dir_.filePath(name + QStringLiteral(".sock")).toUtf8());
        qputenv("ORANGE_PI_MODULE_WORKER", workerBinary().toUtf8());
    }

    QString workerBinary() const {
        return QCoreApplication::applicationDirPath() + QStringLiteral("/module_worker");
    }
    QString exampleLibrary() const {
        return QCoreApplication::applicationDirPath() + QStringLiteral("/modules/example/libexample_module.so");
    }

    // 提交 start 并等异步结果；返回 ok，失败时把 errorCode 写进 *error。
    bool startAndWait(ModuleWorkerClient *client, const QString &session,
                      const QString &library, QString *error) {
        QSignalSpy started(client, &ModuleWorkerClient::started);
        if (!client->start(session, library,
                           QJsonObject{{"transport_mode", "fixed_hotspot_lan"}}))
            return false;
        if (!started.wait(5000)) return false;
        const bool ok = started.last().at(0).toBool();
        if (error) *error = started.last().at(1).toString();
        return ok;
    }

private slots:
    void initTestCase() {
        // 单元测试不依赖已安装的 systemd 单元：强制走降级直连。
        qputenv("ORANGE_PI_WORKER_FORCE_DEGRADED", "1");
        if (!QFileInfo::exists(workerBinary())) QSKIP("module_worker not built");
    }

    void workerStartsAndLoadsModule() {
        ModuleWorkerClient client;
        useSession(QStringLiteral("t1"));
        QString error;
        QVERIFY2(startAndWait(&client, QStringLiteral("t1"), exampleLibrary(), &error),
                 qPrintable(error));
        QVERIFY(client.isRunning());
        // 本机没有 systemd unit：必须诚实标记 degraded，不能当作隔离证据。
        QVERIFY2(client.degraded(), "without systemd the client must report degraded");
        client.stop();
    }

    void missingLibraryFailsClosed() {
        ModuleWorkerClient client;
        useSession(QStringLiteral("t2"));
        // 不存在的库：start() 只负责提交，异步结果必须是失败。
        // 不能"连上了就算成功"，否则宿主会在没有可用模块时宣告 ready。
        QSignalSpy started(&client, &ModuleWorkerClient::started);
        QVERIFY(client.start(QStringLiteral("t2"), QStringLiteral("/nonexistent/lib.so"),
                             QJsonObject{}));
        QVERIFY2(started.wait(5000), "start did not finish");
        QCOMPARE(started.last().at(0).toBool(), false);
        QVERIFY(!client.isRunning());
        QVERIFY(!client.errorCode().isEmpty());
        client.stop();
    }

    void oversizedPayloadIsRejected() {
        ModuleWorkerClient client;
        useSession(QStringLiteral("t3"));
        QString error;
        QVERIFY2(startAndWait(&client, QStringLiteral("t3"), exampleLibrary(), &error),
                 qPrintable(error));
        QVERIFY2(!client.sendData(QByteArray(513, 'x')), "513 bytes must be rejected");
        QCOMPARE(client.errorCode(), QStringLiteral("INVALID_MESSAGE"));
        client.stop();
    }

    void processSurvivesWorkerStop() {
        // worker 停止不得影响宿主进程（这里就是测试进程本身）。
        ModuleWorkerClient client;
        useSession(QStringLiteral("t4"));
        QString error;
        QVERIFY2(startAndWait(&client, QStringLiteral("t4"), exampleLibrary(), &error),
                 qPrintable(error));
        client.stop();
        QVERIFY(!client.isRunning());
        // 还活着就说明没被 worker 带崩。
        QVERIFY(true);
    }

    void sendsDataWithinLimit() {
        ModuleWorkerClient client;
        useSession(QStringLiteral("t5"));
        QString error;
        QVERIFY2(startAndWait(&client, QStringLiteral("t5"), exampleLibrary(), &error),
                 qPrintable(error));
        // 512 字节边界内应当被接受（是否产生实际传感器数据由模块决定）。
        QVERIFY(client.sendData(QByteArray(512, 'x')));
        client.stop();
    }

    void restartAfterStopWorks() {
        ModuleWorkerClient client;
        useSession(QStringLiteral("t6"));
        QString error;
        QVERIFY2(startAndWait(&client, QStringLiteral("t6"), exampleLibrary(), &error),
                 qPrintable(error));
        client.stop();
        // 同一个 client 重新启动必须是干净状态。
        useSession(QStringLiteral("t6"));
        QVERIFY2(startAndWait(&client, QStringLiteral("t6"), exampleLibrary(), &error),
                 qPrintable(error));
        client.stop();
    }
};

QTEST_GUILESS_MAIN(ModuleWorkerAsyncTest)
#include "module_worker_async_test.moc"
