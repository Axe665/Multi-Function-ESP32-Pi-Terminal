#include <QtTest>

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QtEndian>

#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <cstring>
#include <unistd.h>

#include "hypervisor/HypervisorIpc.h"
#include "hypervisor/HypervisorEngine.h"
#include "hypervisor/HypervisorIdentity.h"

#include <sqlite3.h>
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

// 与 hypervisor_test 相同的加密库建法：schema 对齐 UserDatabase.module_records。
bool createUserDatabase(const QString &path, const QByteArray &key, int rows, qint64 nowMs)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    sqlite3 *db = nullptr;
    if (sqlite3_open(QFile::encodeName(path).constData(), &db) != SQLITE_OK) return false;
    sqlite3_key(db, key.constData(), key.size());
    static const char kSchema[] =
        "CREATE TABLE module_records("
        " id INTEGER PRIMARY KEY AUTOINCREMENT, module_id INTEGER NOT NULL,"
        " instance TEXT NOT NULL, record TEXT NOT NULL, kind TEXT NOT NULL,"
        " schema_version INTEGER NOT NULL, retention_days INTEGER NOT NULL DEFAULT 365,"
        " recorded_at INTEGER NOT NULL, received_at INTEGER NOT NULL,"
        " source TEXT NOT NULL DEFAULT 'unknown', payload TEXT NOT NULL,"
        " valid INTEGER NOT NULL DEFAULT 1)";
    bool ok = sqlite3_exec(db, kSchema, nullptr, nullptr, nullptr) == SQLITE_OK;
    static const char kInsert[] =
        "INSERT INTO module_records(module_id, instance, record, kind, schema_version,"
        " retention_days, recorded_at, received_at, source, payload, valid)"
        " VALUES(83,'bp-1','measurement.blood_pressure','sample',1,365,?,?,'device',?,1)";
    const QByteArray body = R"({"systolic":150,"diastolic":95,"pulse":105})";
    for (int i = 0; ok && i < rows; ++i) {
        sqlite3_stmt *stmt = nullptr;
        if (sqlite3_prepare_v2(db, kInsert, -1, &stmt, nullptr) != SQLITE_OK) { ok = false; break; }
        const qint64 ts = nowMs - i * 60000;
        sqlite3_bind_int64(stmt, 1, ts);
        sqlite3_bind_int64(stmt, 2, ts);
        sqlite3_bind_text(stmt, 3, body.constData(), body.size(), SQLITE_TRANSIENT);
        ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
    }
    sqlite3_close(db);
    return ok;
}

QByteArray frame(const QJsonObject &object)
{
    QString error;
    const QByteArray encoded = ipc::encode(object, &error);
    Q_ASSERT(error.isEmpty());
    return encoded;
}

// expectedId 为空时返回任意一帧（推送/广播测试用）；非空时只接受 id 匹配的响应，
// 其余帧丢弃。请求-响应场景必须传 id：daemon 的上一帧可能还留在缓冲里，
// 「读到第一帧就返回」会把 record 的响应当成 health 的（soak 测试踩过）。
QJsonObject readResponse(QLocalSocket *socket, int timeoutMs, const QString &expectedId = QString())
{
    QByteArray buffer;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        // systemdActivatedFd() 的 server/client 在同一线程，必须让 server 的
        // newConnection/readyRead 事件有机会跑；独立 daemon 测试不受影响。
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        while (buffer.size() >= 4) {
            const quint32 declared = qFromLittleEndian<quint32>(buffer.constData());
            if (buffer.size() < static_cast<int>(declared) + 4) break;
            const QByteArray one = buffer.left(static_cast<int>(declared) + 4);
            buffer.remove(0, static_cast<int>(declared) + 4);
            QString error;
            const QJsonObject object = ipc::decode(one, &error);
            Q_ASSERT_X(!object.isEmpty(), "readResponse", qPrintable(error));
            if (expectedId.isEmpty()
                || object.value(QStringLiteral("id")).toString() == expectedId)
                return object;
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
    return readResponse(socket, 5000, request.value(QStringLiteral("id")).toString());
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
        process.setArguments({QStringLiteral("--socket"), socketPath,
                              QStringLiteral("--allow-unsigned-hello")});
        // 关掉文案子进程，让 advise 走同步路径。否则当机器上装了 advice-270m 时
        // daemon 会回 status=pending 且不带 advice 字段，下面的 module_id 断言
        // 读到的是 0，测的就不是「载荷契约」而是「异步时序」了。
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("ORPI_ADVICE_TEXT_BIN"),
                   QStringLiteral("/nonexistent/advice-270m-for-integration-test"));
        process.setProcessEnvironment(env);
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
                     .value(QStringLiteral("server")).toString(), QStringLiteral("mt-hypervisor"));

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
        // module_id 在 advice 顶层（advice.v1 的 item 不含它）。宿主 refresh 路径
        // 曾经没把它拷进每条建议里，导致右栏显示「模块 0」、忽略键错位。
        // 这条断言把顶层字段固定下来，避免以后又被搬走。
        const QJsonObject adviseResult = advise.value(QStringLiteral("result")).toObject();
        QVERIFY2(adviseResult.value(QStringLiteral("status")).toString()
                     != QLatin1String("pending"),
                 "本用例要求同步路径（已禁用文案子进程），不应收到 pending");
        QCOMPARE(adviseResult.value(QStringLiteral("advice")).toObject()
                     .value(QStringLiteral("module_id")).toInt(), 83);

        struct stat info {};
        QCOMPARE(::stat(QFile::encodeName(socketPath).constData(), &info), 0);
        QCOMPARE(info.st_uid, ::getuid());
        QCOMPARE(info.st_mode & 0077, 0);

        socket.disconnectFromServer();
        process.terminate();
        QVERIFY(process.waitForFinished(5000));
    }

    // 方案 §4.3：health 必须报告「文案层是否真的写出了文案」，而不是
    // 「模型文件存在就算就绪」。原来只看 gguf 是否存在，缺少 llama-server 时
    // CLI 路径恒 verified=false、文案永远是规则模板，界面却显示「就绪 · LLM」。
    // 这条测试锁住字段契约：last_origin / last_reject / fallbacks 必须存在，
    // 且未跑过时 last_origin 为空串（而不是伪装成 llama）。
    void healthReportsModelState()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("hv.sock"));
        QProcess process;
        process.setProgram(QString::fromUtf8(HYPERVISORD_PATH));
        process.setArguments({QStringLiteral("--socket"), socketPath,
                              QStringLiteral("--allow-unsigned-hello")});
        process.start();
        QVERIFY2(process.waitForStarted(5000), qPrintable(process.errorString()));

        QLocalSocket socket;
        QElapsedTimer connectTimer;
        connectTimer.start();
        while (!QFileInfo::exists(socketPath) && connectTimer.elapsed() < 5000) QTest::qWait(20);
        QVERIFY2(QFileInfo::exists(socketPath), qPrintable(process.readAllStandardError()));
        socket.connectToServer(socketPath);
        QVERIFY2(socket.waitForConnected(5000), qPrintable(socket.errorString()));

        const QJsonObject health = call(&socket, QStringLiteral("health"), {});
        QVERIFY2(health.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(health).toJson(QJsonDocument::Compact)));
        const QJsonObject result = health.value(QStringLiteral("result")).toObject();
        const QJsonObject adviceText = result.value(QStringLiteral("advice_text")).toObject();
        QVERIFY2(adviceText.contains(QStringLiteral("last_origin")),
                 qPrintable(QJsonDocument(adviceText).toJson(QJsonDocument::Compact)));
        QVERIFY(adviceText.contains(QStringLiteral("last_reject")));
        QVERIFY(adviceText.contains(QStringLiteral("fallbacks")));
        // 还没跑过任何一次生成：必须是空串，不能预先宣称 llama。
        QCOMPARE(adviceText.value(QStringLiteral("last_origin")).toString(), QString());
        QCOMPARE(adviceText.value(QStringLiteral("fallbacks")).toInt(), 0);

        // 判断层与文案层是两条独立的链，状态要分开报。
        const QJsonObject modelLayer = result.value(QStringLiteral("model_layer")).toObject();
        QVERIFY2(modelLayer.contains(QStringLiteral("shared_student_ready")),
                 qPrintable(QJsonDocument(modelLayer).toJson(QJsonDocument::Compact)));
        QVERIFY(modelLayer.contains(QStringLiteral("trend_ready")));

        socket.disconnectFromServer();
        process.terminate();
        QVERIFY(process.waitForFinished(5000));
    }

    // 方案 §4.1：单帧 >64 KiB 的 record 走分片，daemon 重组后照常入库。
    void fragmentedRecordRoundTrip()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("hv.sock"));
        QProcess process;
        process.setProgram(QString::fromUtf8(HYPERVISORD_PATH));
        process.setArguments({QStringLiteral("--socket"), socketPath,
                              QStringLiteral("--allow-unsigned-hello")});
        process.start();
        QVERIFY(process.waitForStarted(5000));
        QElapsedTimer timer;
        timer.start();
        while (!QFileInfo::exists(socketPath) && timer.elapsed() < 5000) QTest::qWait(20);
        QLocalSocket socket;
        socket.connectToServer(socketPath);
        QVERIFY2(socket.waitForConnected(5000), qPrintable(socket.errorString()));

        QJsonObject helloParams{{QStringLiteral("uid"), QStringLiteral("frag-user")},
                                {QStringLiteral("protocol_versions"), QJsonArray{1}}};
        const QJsonObject hello = call(&socket, QStringLiteral("hello"), helloParams);
        QVERIFY2(hello.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(hello).toJson(QJsonDocument::Compact)));

        QJsonObject params = recordParams(QDateTime::currentMSecsSinceEpoch(), 150);
        // 分片靠消息总大小触发；payload 本身保持合法（daemon 会做 schema 复核），
        // 大字段放在 params 顶层的忽略字段里。
        params.insert(QStringLiteral("filler"), QString(80 * 1024, QLatin1Char('x')));
        params.insert(QStringLiteral("instance"), QStringLiteral("bp-frag"));
        params.remove(QStringLiteral("module_instance"));

        const QString id = ipc::newId();
        QString error;
        const QVector<QByteArray> frames =
            ipc::encodeFragments(ipc::request(id, QStringLiteral("record"), params), &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QVERIFY(frames.size() >= 2);
        for (const QByteArray &frame : frames) socket.write(frame);
        socket.flush();
        const QJsonObject response = readResponse(&socket, 5000);
        QVERIFY2(response.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(response).toJson(QJsonDocument::Compact)));
        QCOMPARE(response.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("ack")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("OK"));

        socket.disconnectFromServer();
        process.terminate();
        QVERIFY(process.waitForFinished(5000));
    }

    // 方案 §4.2：真实 daemon 以 mode=ro 打开加密用户库并补读 7 天。
    void dbGrantRoundTrip()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("hv.sock"));
        const QString statePath = dir.filePath(QStringLiteral("state"));
        QProcess process;
        process.setProgram(QString::fromUtf8(HYPERVISORD_PATH));
        process.setArguments({QStringLiteral("--socket"), socketPath,
                              QStringLiteral("--state-dir"), statePath,
                              QStringLiteral("--allow-unsigned-hello")});
        // db.grant 只接受固定用户数据根下的 <root>/<uid>/data.db（方案 §4.4），
        // 测试把根指到临时目录。
        QProcessEnvironment dbEnv = QProcessEnvironment::systemEnvironment();
        dbEnv.insert(QStringLiteral("ORANGE_PI_HV_DB_ROOT"), dir.path());
        process.setProcessEnvironment(dbEnv);
        process.start();
        QVERIFY(process.waitForStarted(5000));
        QElapsedTimer timer;
        timer.start();
        while (!QFileInfo::exists(socketPath) && timer.elapsed() < 5000) QTest::qWait(20);
        QLocalSocket socket;
        socket.connectToServer(socketPath);
        QVERIFY2(socket.waitForConnected(5000), qPrintable(socket.errorString()));

        const QString userId = QStringLiteral("db-user");
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const QString dbPath = dir.filePath(userId) + QStringLiteral("/data.db");
        const QByteArray key(32, 'K');
        QVERIFY(createUserDatabase(dbPath, key, 3, now));

        const QJsonObject hello = call(&socket, QStringLiteral("hello"),
            {{QStringLiteral("uid"), userId},
             {QStringLiteral("protocol_versions"), QJsonArray{1}}});
        QVERIFY2(hello.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(hello).toJson(QJsonDocument::Compact)));

        const QJsonObject granted = call(&socket, QStringLiteral("db.grant"),
            {{QStringLiteral("db_path"), dbPath},
             {QStringLiteral("key_b64"), QString::fromLatin1(key.toBase64())},
             {QStringLiteral("ttl_ms"), 300000}});
        QVERIFY2(granted.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(granted).toJson(QJsonDocument::Compact)));
        QCOMPARE(granted.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("backfilled")).toInt(), 3);

        // 补读的数据进入特征库后，advice.req 能命中血压规则。
        const QJsonObject advice = call(&socket, QStringLiteral("advice.req"),
            {{QStringLiteral("module_id"), 83},
             {QStringLiteral("record"), QStringLiteral("measurement.blood_pressure")},
             {QStringLiteral("window_ms"), 300000}});
        QVERIFY2(advice.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(advice).toJson(QJsonDocument::Compact)));

        // 方案 §4.2：analytics.db 随 daemon 启动创建并可用。
        QVERIFY2(QFileInfo::exists(statePath + QStringLiteral("/analytics.db")),
                 qPrintable(statePath));
        const QJsonObject health = call(&socket, QStringLiteral("health"), {});
        const QJsonObject analytics = health.value(QStringLiteral("result")).toObject()
                                          .value(QStringLiteral("analytics")).toObject();
        QVERIFY(analytics.value(QStringLiteral("ready")).toBool());

        // 审计跟随 --state-dir，且不写用户明文 ID。
        QFile audit(statePath + QStringLiteral("/audit.jsonl"));
        QVERIFY2(audit.open(QIODevice::ReadOnly), qPrintable(audit.fileName()));
        const QByteArray auditBody = audit.readAll();
        QVERIFY(auditBody.contains("db.grant"));
        QVERIFY(!auditBody.contains(userId.toUtf8()));

        socket.disconnectFromServer();
        process.terminate();
        QVERIFY(process.waitForFinished(5000));
    }

    // 方案 §4.1：hello 必须带 HMAC 会话签名才能绑定（daemon 默认行为）。
    void signedHelloIsRequired()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("hv.sock"));
        const QString statePath = dir.filePath(QStringLiteral("state"));
        QProcess process;
        process.setProgram(QString::fromUtf8(HYPERVISORD_PATH));
        // 方案 §4.1：hello 必须带 HMAC 会话签名，这已是 daemon 的默认行为
        // （旧的 --require-hello-sig 参数已移除，降级需要显式 --allow-unsigned-hello）。
        process.setArguments({QStringLiteral("--socket"), socketPath,
                              QStringLiteral("--state-dir"), statePath});
        process.start();
        QVERIFY(process.waitForStarted(5000));
        QElapsedTimer timer;
        timer.start();
        while (!QFileInfo::exists(socketPath) && timer.elapsed() < 5000) QTest::qWait(20);
        QLocalSocket socket;
        socket.connectToServer(socketPath);
        QVERIFY2(socket.waitForConnected(5000), qPrintable(socket.errorString()));

        // 无签名 hello：拒绝，但连接保持可用。
        const QJsonObject rejected = call(&socket, QStringLiteral("hello"),
            {{QStringLiteral("uid"), QStringLiteral("signed-user")}});
        QCOMPARE(rejected.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("NOT_AUTHORIZED"));

        // daemon 已在 statePath 生成 device-salt；宿主用同一份签 hello。
        DeviceIdentity identity;
        QVERIFY2(identity.loadOrCreate(statePath), "device-salt missing");
        const QString sessionId = ipc::newId();
        const qint64 exp = QDateTime::currentMSecsSinceEpoch() + 60000;
        const QString sig = DeviceIdentity::signHello(identity.deviceKey(), sessionId,
                                                       QStringLiteral("signed-user"), exp);
        QVERIFY(!sig.isEmpty());
        const QJsonObject accepted = call(&socket, QStringLiteral("hello"),
            {{QStringLiteral("uid"), QStringLiteral("signed-user")},
             {QStringLiteral("session"), sessionId},
             {QStringLiteral("exp"), static_cast<double>(exp)},
             {QStringLiteral("sig"), sig}});
        QVERIFY2(accepted.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(accepted).toJson(QJsonDocument::Compact)));
        QCOMPARE(accepted.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("signed")).toBool(), true);
        QCOMPARE(accepted.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("session")).toString(), sessionId);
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
        process.setArguments({QStringLiteral("--socket"), socketPath,
                              QStringLiteral("--allow-unsigned-hello")});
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

    // 方案 §4.3/§11.2：文案模型可用时 advice.req 立即回 pending，
    // 生成完成后 daemon 用服务端主动帧推送结果（主线程不被 llama 阻塞）。
    void asyncAdvicePush()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString backend = dir.filePath(QStringLiteral("fake-advice-backend.sh"));
        {
            QFile file(backend);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("#!/bin/sh\n"
                       "while IFS= read -r line; do\n"
                       "  printf '%s\\n' '{\"ok\":true,\"text\":\"建议复测并关注晨间读数\","
                       "\"verified\":true,\"confidence\":0.9,\"logprob\":-0.05}'\n"
                       "done\n");
            file.close();
            QVERIFY(QFile::setPermissions(backend, QFile::ReadOwner | QFile::WriteOwner
                                                       | QFile::ExeOwner));
        }
        const QString modelDir = dir.filePath(QStringLiteral("models"));
        QVERIFY(QDir().mkpath(modelDir));
        QFile dummy(modelDir + QStringLiteral("/advice-270m-q4_0.gguf"));
        QVERIFY(dummy.open(QIODevice::WriteOnly));
        dummy.write("x");
        dummy.close();

        const QString socketPath = dir.filePath(QStringLiteral("hv.sock"));
        QProcess process;
        process.setProgram(QString::fromUtf8(HYPERVISORD_PATH));
        process.setArguments({QStringLiteral("--socket"), socketPath,
                              QStringLiteral("--allow-unsigned-hello")});
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("ORPI_ADVICE_TEXT_BIN"), backend);
        env.insert(QStringLiteral("ORPI_ADVICE_TEXT_DIR"), modelDir);
        process.setProcessEnvironment(env);
        process.start();
        QVERIFY2(process.waitForStarted(5000), qPrintable(process.errorString()));

        QLocalSocket socket;
        QElapsedTimer connectTimer;
        connectTimer.start();
        while (!QFileInfo::exists(socketPath) && connectTimer.elapsed() < 5000) QTest::qWait(20);
        QVERIFY2(QFileInfo::exists(socketPath), qPrintable(process.readAllStandardError()));
        socket.connectToServer(socketPath);
        QVERIFY2(socket.waitForConnected(5000), qPrintable(socket.errorString()));

        const QJsonObject hello = call(&socket, QStringLiteral("hello"),
            {{QStringLiteral("user_id"), QStringLiteral("async-user")},
             {QStringLiteral("protocol_versions"), QJsonArray{1}},
             {QStringLiteral("locale"), QStringLiteral("zh-CN")}});
        QVERIFY2(hello.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(hello).toJson(QJsonDocument::Compact)));

        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (int i = 2; i >= 0; --i) {
            const QJsonObject recorded =
                call(&socket, QStringLiteral("record"), recordParams(now - i * 60000, 150));
            QVERIFY(recorded.value(QStringLiteral("ok")).toBool());
        }
        const QString asyncRequestId = ipc::newId();
        const QJsonObject advise = call(&socket, QStringLiteral("advice.req"),
            {{QStringLiteral("module_id"), 83},
             {QStringLiteral("request_id"), asyncRequestId}});
        QVERIFY2(advise.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(advise).toJson(QJsonDocument::Compact)));
        QCOMPARE(advise.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("status")).toString(), QStringLiteral("pending"));

        // 主动帧：没有发起对应请求，只能来自 adviceResultReady。
        const QJsonObject pushed = readResponse(&socket, 15000);
        QVERIFY2(pushed.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(pushed).toJson(QJsonDocument::Compact)));
        const QJsonObject result = pushed.value(QStringLiteral("result")).toObject();
        QCOMPARE(result.value(QStringLiteral("request_id")).toString(), asyncRequestId);
        const QJsonArray items = result.value(QStringLiteral("advice")).toObject()
                                     .value(QStringLiteral("items")).toArray();
        QVERIFY(!items.isEmpty());
        QVERIFY(items.first().toObject().value(QStringLiteral("text")).toString()
                    .contains(QStringLiteral("复测")));

        socket.disconnectFromServer();
        process.terminate();
        QVERIFY(process.waitForFinished(5000));
    }
};

QTEST_MAIN(HypervisorIntegrationTest)
#include "hypervisor_integration_test.moc"
