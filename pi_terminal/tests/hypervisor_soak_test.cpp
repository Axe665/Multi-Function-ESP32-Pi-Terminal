// D-05 / R-03：§11.1「72 h 无崩溃、内存增长 ≤5%」与 §11.2「24 h 崩溃 0 次」的
// **可重复代理指标**。
//
// 真机 24–72 h 压测不可能进 CI（也没有第二台 Pi 3B），这里用「默认 60 s 持续 IPC +
// 数百次请求」把最容易回归的三件事锁进 ctest：
//   1) daemon 在持续流量下不退出（= 无崩溃、无重启）；
//   2) IPC 链路不断（socket 一直连着，不靠重连掩盖问题）；
//   3) 常驻内存不随请求数线性增长（= 无泄漏）。
//
// 口径说明（写进验收报告时照抄）：
//   · RSS 增长按「预热后的基线」算相对量，目标是 §11.1 的 5%；
//   · x86 分配器/页回收有抖动，另给 12 MiB 绝对下限，避免几十 MB 的基线被几 MB
//     抖动判红；真机验收仍应按纯 5% 判定；
//   · 时长可用 ORPI_SOAK_SECONDS 覆盖（5–180 s），仅供本机调试；CI 用默认 60 s。
#include <QtTest>

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QVector>
#include <QtEndian>
#include <algorithm>

#include "hypervisor/HypervisorIpc.h"

using namespace hypervisor;

namespace {
// /proc/<pid>/status 的 VmRSS（KiB）；读不到返回 -1。
qint64 procStatusKb(const char *key, const QString &statusPath)
{
    QFile file(statusPath);
    if (!file.open(QIODevice::ReadOnly)) return -1;
    const QString wanted = QString::fromLatin1(key);
    for (const QByteArray &line : file.readAll().split('\n')) {
        if (!line.startsWith(wanted.toUtf8())) continue;
        const QList<QByteArray> parts = line.simplified().split(' ');
        if (parts.size() >= 2) return parts.at(1).toLongLong();
    }
    return -1;
}

qint64 percentile(QVector<qint64> samples, double ratio)
{
    if (samples.isEmpty()) return 0;
    std::sort(samples.begin(), samples.end());
    const int index = qBound(0, static_cast<int>(samples.size() * ratio), samples.size() - 1);
    return samples.at(index);
}

QJsonObject recordParams(int moduleId, qint64 ts, int systolic)
{
    return {{QStringLiteral("record"), QStringLiteral("measurement.blood_pressure")},
            {QStringLiteral("module_id"), moduleId},
            {QStringLiteral("instance"), QStringLiteral("bp-1")},
            {QStringLiteral("kind"), QStringLiteral("measurement")},
            {QStringLiteral("schema_version"), 1},
            {QStringLiteral("recorded_at"), static_cast<double>(ts)},
            {QStringLiteral("source"), QStringLiteral("device")},
            {QStringLiteral("payload"),
             QJsonObject{{QStringLiteral("systolic"), systolic},
                         {QStringLiteral("diastolic"), 82},
                         {QStringLiteral("measured_at"), static_cast<double>(ts)}}}};
}

// 与 performance_budget_test 相同的同步 IPC 调用（一帧一响应，5 s 保护）。
// 按 request id 取响应，而不是「读到第一帧就返回」。
//
// 原来的实现不带 id 比对：daemon 若把上一条请求的响应留在缓冲里（压测时
// record 与 health 背靠背），这里就会把 record 的 result 当成 health 的，
// 于是 quality 恒为空、accepted 恒为 0 —— 测试看起来在跑，其实读错了帧。
// 这也是为什么 record_rtt_p95_ms 一直是 0：读到的都是已经到达的旧帧。
QJsonObject socketCall(QLocalSocket *socket, const QString &method, const QJsonObject &params)
{
    const QString requestId = ipc::newId();
    QString encodeError;
    const QByteArray frame = ipc::encode(ipc::request(requestId, method, params), &encodeError);
    if (frame.isEmpty()) return {};
    socket->write(frame);
    socket->flush();
    QByteArray buffer;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 5000) {
        while (buffer.size() >= 4) {
            const quint32 declared = qFromLittleEndian<quint32>(buffer.constData());
            if (buffer.size() < static_cast<int>(declared) + 4) break;
            const QByteArray one = buffer.left(static_cast<int>(declared) + 4);
            buffer.remove(0, static_cast<int>(declared) + 4);
            QString decodeError;
            const QJsonObject response = ipc::decode(one, &decodeError);
            if (response.value(QStringLiteral("id")).toString() == requestId) return response;
            // 过期帧（上一条请求的迟到响应）直接丢弃，继续等本次的。
        }
        if (socket->bytesAvailable() == 0 && !socket->waitForReadyRead(100)) continue;
        buffer += socket->readAll();
    }
    return {};
}
}  // namespace

class HypervisorSoakTest : public QObject {
    Q_OBJECT
private slots:
    // D-05：60 s / 约 660 次 IPC 的短时压测，断言「无崩溃 + RSS 增长在 5% 量级」。
    // 这是 24 h/72 h 验收的**代理**，不是替代；真机长时压测仍需 systemd 重启计数。
    void daemonSurvivesSustainedIpc()
    {
        const QString binary = QString::fromUtf8(HYPERVISORD_PATH);
        if (!QFileInfo::exists(binary)) QSKIP("mt-hypervisor binary missing");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString socketPath = dir.filePath(QStringLiteral("hv.sock"));

        QProcess process;
        process.setProcessChannelMode(QProcess::MergedChannels);
        process.setProgram(binary);
        process.setArguments({QStringLiteral("--socket"), socketPath,
                              QStringLiteral("--rules"), QString::fromUtf8(HYPERVISOR_RULES_FILE),
                              QStringLiteral("--state-dir"), dir.filePath(QStringLiteral("state")),
                              QStringLiteral("--modules-dir"),
                              dir.filePath(QStringLiteral("modules")),
                              // 压测不关心 hello 签名（生产默认强制签名）。
                              QStringLiteral("--allow-unsigned-hello")});

        // 任何 QVERIFY 提前返回都要收掉 daemon，避免把测试进程变成孤儿宿主。
        auto cleanup = qScopeGuard([&process] {
            if (process.state() != QProcess::NotRunning) {
                process.terminate();
                if (!process.waitForFinished(5000)) {
                    process.kill();
                    process.waitForFinished(5000);
                }
            }
        });

        process.start();
        QVERIFY2(process.waitForStarted(10000), qPrintable(process.errorString()));

        QElapsedTimer waitTimer;
        waitTimer.start();
        while (!QFileInfo::exists(socketPath) && process.state() == QProcess::Running
               && waitTimer.elapsed() < 15000)
            QTest::qWait(20);
        if (!QFileInfo::exists(socketPath)) {
            const QString output = QString::fromUtf8(process.readAll());
            QFAIL(qPrintable(QStringLiteral("daemon socket not ready: %1").arg(output.right(800))));
        }

        QLocalSocket socket;
        socket.connectToServer(socketPath);
        QVERIFY2(socket.waitForConnected(5000), qPrintable(socket.errorString()));
        const QJsonObject hello = socketCall(&socket, QStringLiteral("hello"),
            {{QStringLiteral("user_id"), QStringLiteral("soak-user")},
             {QStringLiteral("protocol_versions"), QJsonArray{1}},
             {QStringLiteral("locale"), QStringLiteral("zh-CN")}});
        QVERIFY2(hello.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(hello).toJson(QJsonDocument::Compact)));

        const QString statusPath = QStringLiteral("/proc/%1/status").arg(process.processId());

        // 预热：把会话、聚合窗口、规则与 analytics 句柄走热，再取基线。
        // 否则「空载启动 → 稳态」的内存增长会被误判成泄漏。
        const qint64 baseTs = QDateTime::currentMSecsSinceEpoch();
        for (int i = 0; i < 50; ++i) {
            const QJsonObject response = socketCall(
                &socket, QStringLiteral("record"),
                recordParams(83, baseTs - i * 1000, 120 + (i % 20)));
            QVERIFY2(response.value(QStringLiteral("ok")).toBool(),
                     qPrintable(QJsonDocument(response).toJson(QJsonDocument::Compact)));
        }
        QTest::qWait(200);
        const qint64 baselineKb = procStatusKb("VmRSS:", statusPath);
        QVERIFY2(baselineKb > 0,
                 qPrintable(QStringLiteral("cannot read %1").arg(statusPath)));

        int soakSeconds = 60;
        bool hasEnvSeconds = false;
        const int envSeconds = qEnvironmentVariableIntValue("ORPI_SOAK_SECONDS", &hasEnvSeconds);
        if (hasEnvSeconds && envSeconds > 0) soakSeconds = qBound(5, envSeconds, 180);

        // 10 Hz：每 tick 一条 record，每 10 tick 一条 health（≈600 + 60 次请求）。
        // 失败不立刻 QVERIFY（要先把 RSS/进程状态量完再判），只记下原因后跳出。
        QElapsedTimer soakTimer;
        soakTimer.start();
        QVector<qint64> rtts;
        int records = 0;
        int healths = 0;
        int tick = 0;
        QString failure;
        // MergedChannels 下 daemon 日志要持续读掉：否则 64 KiB 管道写满会让 daemon
        // 阻塞在 stderr 上，表现成「压测中途 IPC 卡死」而不是被测代码的问题。
        QByteArray outputTail;
        while (soakTimer.elapsed() < static_cast<qint64>(soakSeconds) * 1000) {
            const qint64 ts = QDateTime::currentMSecsSinceEpoch();
            QElapsedTimer rtt;
            rtt.start();
            const QJsonObject response = socketCall(&socket, QStringLiteral("record"),
                                                    recordParams(83, ts, 120 + (tick % 20)));
            rtts.append(rtt.elapsed());
            if (!response.value(QStringLiteral("ok")).toBool()) {
                failure = QStringLiteral("第 %1 条 record 失败：%2")
                              .arg(records + 1)
                              .arg(QString::fromUtf8(
                                  QJsonDocument(response).toJson(QJsonDocument::Compact)));
                break;
            }
            ++records;
            if (tick % 50 == 0) {
                outputTail += process.readAll();
                if (outputTail.size() > 4096) outputTail = outputTail.right(4096);
            }
            if (++tick % 10 == 0) {
                const QJsonObject health = socketCall(&socket, QStringLiteral("health"), {});
                if (!health.value(QStringLiteral("ok")).toBool()) {
                    failure = QStringLiteral("第 %1 次 health 失败").arg(healths + 1);
                    break;
                }
                ++healths;
            }
            QTest::qWait(100);
        }
        const qint64 elapsedMs = soakTimer.elapsed();

        // 先测量、后断言：进程是否还活着、链路是否还连着、压测末尾是否还能应答。
        const bool stillRunning = process.state() == QProcess::Running;
        const bool socketUp = socket.state() == QLocalSocket::ConnectedState;
        const qint64 finalKb = procStatusKb("VmRSS:", statusPath);
        QJsonObject tail;
        if (stillRunning && socketUp) tail = socketCall(&socket, QStringLiteral("health"), {});
        const QJsonObject result = tail.value(QStringLiteral("result")).toObject();
        const QJsonObject quality = result.value(QStringLiteral("quality")).toObject();
        // 对账失败时最需要知道的是「health 到底回了什么」——没有这行，
        // accepted=0 既可能是计数没加，也可能是读取路径错，排查只能靠猜。
        if (quality.isEmpty())
            qInfo().noquote() << "soak: health tail =" << QJsonDocument(tail).toJson(QJsonDocument::Compact);
        const int accepted =
            quality.value(QStringLiteral("records")).toObject().value(QStringLiteral("accepted")).toInt();

        const qint64 growthKb =
            (baselineKb > 0 && finalKb > 0) ? (finalKb - baselineKb) : -1;
        const qint64 recordP95Ms = percentile(rtts, 0.95);

        qInfo() << "[x86 代理指标] soak:" << elapsedMs / 1000 << "s, records=" << records
                << "health=" << healths << "rss_baseline_kib=" << baselineKb
                << "rss_final_kib=" << finalKb << "growth_kib=" << growthKb
                << "record_rtt_p95_ms=" << recordP95Ms
                << "（24h/72h 验收需真机长时压测 + systemd 重启计数）";

        if (!failure.isEmpty()) {
            // 失败时把 daemon 尾部日志一起打出来，便于定位。
            outputTail += process.readAll();
            failure += QStringLiteral("；daemon 日志尾部：")
                       + QString::fromUtf8(outputTail).right(600);
        }

        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QVERIFY2(stillRunning,
                 "压测期间 mt-hypervisor 退出（崩溃/重启）：24h 0 崩溃的代理指标不成立");
        QVERIFY2(socketUp, "压测期间 IPC 断链");
        QVERIFY2(records >= 300,
                 qPrintable(QStringLiteral("只完成 %1 次 record，压测样本不足").arg(records)));
        QVERIFY2(tail.value(QStringLiteral("ok")).toBool(),
                 "压测结束后 daemon 不再应答 health（疑似半死/死锁）");

        // §11.1 内存增长 ≤5%；x86 抖动给 12 MiB 绝对下限（真机按纯 5% 判）。
        // 下限只防「几十 MB 基线上的分配器碎片」误报，仍能拦下线性泄漏（60 s 几百次
        // 请求若真泄漏，增量是百 MB 级）。
        const qint64 limitKb = qMax(baselineKb / 20, qint64(12) * 1024);
        QVERIFY2(growthKb >= 0,
                 qPrintable(QStringLiteral("RSS 读不到：baseline=%1 final=%2")
                                .arg(baselineKb).arg(finalKb)));
        QVERIFY2(growthKb <= limitKb,
                 qPrintable(QStringLiteral("RSS 增长 %1 KiB 超过上限 %2 KiB（基线 %3 KiB）")
                                .arg(growthKb).arg(limitKb).arg(baselineKb)));

        // 与 quality 计数对账：入库条数应与发出的 record 数同量级（差 10% 容差）。
        QVERIFY2(accepted >= records * 9 / 10,
                 qPrintable(QStringLiteral("quality.accepted=%1 与 record=%2 明显不符")
                                .arg(accepted).arg(records)));
    }
};

QTEST_MAIN(HypervisorSoakTest)
#include "hypervisor_soak_test.moc"
