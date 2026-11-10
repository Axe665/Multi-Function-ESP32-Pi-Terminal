#include <QtTest>

#include <QDateTime>
#include <QElapsedTimer>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QProcess>
#include <QTemporaryDir>
#include <QtEndian>

#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <cstring>
#include <unistd.h>

#include "hypervisor/HypervisorIpc.h"
#include "hypervisor/HypervisorEngine.h"
#include "hypervisor/HypervisorServer.h"

using namespace hypervisor;

namespace {
QJsonObject recordParams(qint64 ts, int systolic)
{
    return {{QStringLiteral("record"), QStringLiteral("measurement.blood_pressure")},
            {QStringLiteral("module_id"), 83},
            {QStringLiteral("module_instance"), QStringLiteral("bp-1")},
            {QStringLiteral("ts_ms"), static_cast<double>(ts)},
            {QStringLiteral("source"), QStringLiteral("device")},
            {QStringLiteral("payload"), QJsonObject{{QStringLiteral("systolic"), systolic},
                                                     {QStringLiteral("diastolic"), 95},
                                                     {QStringLiteral("pulse"), 105}}}};
}

QByteArray frame(const QJsonObject &object)
{
    QString error;
    const QByteArray encoded = ipc::encode(object, &error);
    Q_ASSERT(error.isEmpty());
    return encoded;
}

QJsonObject readResponse(QLocalSocket *socket, int timeoutMs)
{
    QByteArray buffer;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        // systemdActivatedFd() 的 server/client 在同一线程，必须让 server 的
        // newConnection/readyRead 事件有机会跑；独立 daemon 测试不受影响。
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (buffer.size() >= 4) {
            const quint32 declared = qFromLittleEndian<quint32>(buffer.constData());
            if (buffer.size() >= static_cast<int>(declared) + 4) {
                QString error;
                const QJsonObject object = ipc::decode(buffer.left(declared + 4), &error);
                Q_ASSERT_X(!object.isEmpty(), "readResponse", qPrintable(error));
                return object;
            }
        }
        if (socket->bytesAvailable() == 0 && !socket->waitForReadyRead(100)) continue;
        buffer += socket->readAll();
    }
    return {};
}

QJsonObject call(QLocalSocket *socket, const QString &method, const QJsonObject &params)
{
    const QJsonObject request = ipc::request(ipc::newId(), method, params);
    socket->write(frame(request));
    socket->flush();
    return readResponse(socket, 5000);
}
}  // namespace

class HypervisorIntegrationTest : public QObject {
    Q_OBJECT
private slots:
    void daemonIpcRoundTrip()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("hv.sock"));
        QProcess process;
        process.setProgram(QString::fromUtf8(HYPERVISORD_PATH));
        process.setArguments({QStringLiteral("--socket"), socketPath});
        process.start();
        QVERIFY2(process.waitForStarted(5000), qPrintable(process.errorString()));

        QLocalSocket socket;
        QElapsedTimer connectTimer;
        connectTimer.start();
        while (!QFileInfo::exists(socketPath) && connectTimer.elapsed() < 5000) QTest::qWait(20);
        QVERIFY2(QFileInfo::exists(socketPath), qPrintable(process.readAllStandardError()));
        socket.connectToServer(socketPath);
        QVERIFY2(socket.waitForConnected(5000), qPrintable(socket.errorString()));

        const QJsonObject noSession = call(&socket, QStringLiteral("record"),
                                           recordParams(QDateTime::currentMSecsSinceEpoch(), 150));
        QVERIFY(!noSession.value(QStringLiteral("ok")).toBool());
        QCOMPARE(noSession.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("NO_SESSION"));

        const QJsonObject hello = call(&socket, QStringLiteral("hello"),
            {{QStringLiteral("user_id"), QStringLiteral("integration-user")},
             {QStringLiteral("protocol_versions"), QJsonArray{1}},
             {QStringLiteral("locale"), QStringLiteral("zh-CN")}});
        QVERIFY2(hello.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(hello).toJson(QJsonDocument::Compact)));
        QCOMPARE(hello.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("server")).toString(), QStringLiteral("hypervisord"));

        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QJsonObject last;
        for (int i = 2; i >= 0; --i) {
            last = call(&socket, QStringLiteral("record"), recordParams(now - i * 60000, 150));
            QVERIFY2(last.value(QStringLiteral("ok")).toBool(),
                     qPrintable(QJsonDocument(last).toJson(QJsonDocument::Compact)));
        }
        QVERIFY(last.value(QStringLiteral("result")).toObject().contains(QStringLiteral("advice")));

        const QJsonObject advise = call(&socket, QStringLiteral("advise"),
            {{QStringLiteral("module_id"), 83}});
        QVERIFY2(advise.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(advise).toJson(QJsonDocument::Compact)));

        struct stat info {};
        QCOMPARE(::stat(QFile::encodeName(socketPath).constData(), &info), 0);
        QCOMPARE(info.st_uid, ::getuid());
        QCOMPARE(info.st_mode & 0077, 0);

        socket.disconnectFromServer();
        process.terminate();
        QVERIFY(process.waitForFinished(5000));
    }

    void unknownMethodIsRejected()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("hv.sock"));
        QProcess process;
        process.setProgram(QString::fromUtf8(HYPERVISORD_PATH));
        process.setArguments({QStringLiteral("--socket"), socketPath});
        process.start();
        QVERIFY(process.waitForStarted(5000));
        QLocalSocket socket;
        QElapsedTimer timer;
        timer.start();
        while (!QFileInfo::exists(socketPath) && timer.elapsed() < 5000) QTest::qWait(20);
        socket.connectToServer(socketPath);
        QVERIFY(socket.waitForConnected(5000));
        const QJsonObject response = call(&socket, QStringLiteral("nope"), {});
        QVERIFY(!response.value(QStringLiteral("ok")).toBool());
        QCOMPARE(response.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("UNKNOWN_METHOD"));
        socket.disconnectFromServer();
        process.kill();
        process.waitForFinished(5000);
    }
};

QTEST_MAIN(HypervisorIntegrationTest)
#include "hypervisor_integration_test.moc"
