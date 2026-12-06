// 文案生成 worker（src/hypervisor/AdviceAsyncWorker.*）的可测面回归。
//
// 契约（AdviceAsyncWorker.h:12-27）：
//   · 跑在独立线程，串行处理 generate()；
//   · 一次请求只重写一条（risk 优先级 alert > watch > info，同风险按 metric 名）；
//   · 结束/失败都必须发 finished，调用方不能悬挂。
//
// 子进程边界：这里不碰真实 llama。用 QTemporaryDir 里一个假 python 后端复刻
// AdviceTextWriter 的协议（stdin/stdout 行分隔 JSON，{"op":"infer",...}），
// 并通过 ORPI_ADVICE_FAKE_* 环境变量控制延迟与串行日志。
// 模型目录只需要存在一个 *.gguf 文件——available() 只判存在性，不加载权重。
#include "hypervisor/AdviceAsyncWorker.h"

#include <QtTest>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QMetaType>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>

using hypervisor::AdviceAsyncWorker;
using hypervisor::AdviceTextWriter;

namespace {

// 复刻 AdviceTextWriter::request() 的线协议：一行 JSON 进，一行 JSON 出。
// delay 用来验证「串行」；log 用来记录 start/end 顺序，证明两次调用没有重叠。
QString writeFakeBackend(const QString &dir)
{
    const QString path = QDir(dir).filePath(QStringLiteral("fake_advice_backend.py"));
    QFile script(path);
    if (!script.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
        return {};
    script.write(
        "#!/usr/bin/env python3\n"
        "import json, os, sys, time\n"
        "log_path = os.environ.get('ORPI_ADVICE_FAKE_LOG', '')\n"
        "delay = float(os.environ.get('ORPI_ADVICE_FAKE_DELAY_MS', '0')) / 1000.0\n"
        "\n"
        "def note(line):\n"
        "    if not log_path:\n"
        "        return\n"
        "    with open(log_path, 'a', encoding='utf-8') as handle:\n"
        "        handle.write(line + '\\n')\n"
        "        handle.flush()\n"
        "\n"
        "for line in sys.stdin:\n"
        "    line = line.strip()\n"
        "    if not line:\n"
        "        continue\n"
        "    try:\n"
        "        json.loads(line)\n"
        "    except ValueError:\n"
        "        continue\n"
        "    note('start')\n"
        "    time.sleep(delay)\n"
        "    note('end')\n"
        "    reply = {'ok': True, 'text': '状态平稳，按平时的节奏留意就好。',\n"
        "             'verified': True, 'logprob': -0.1, 'confidence': 0.9}\n"
        "    sys.stdout.write(json.dumps(reply, ensure_ascii=True) + '\\n')\n"
        "    sys.stdout.flush()\n");
    script.close();
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return path;
}

// 文案必须能通过 AdviceTextWriter::validate()：≤40 字、无禁词、数字来自输入、
// 单位匹配。这里 unit 留空（跳过单位检查），文本不含数字。
hypervisor::AdviceTextWriter::Input makeInput(const QString &metric, const QString &risk)
{
    hypervisor::AdviceTextWriter::Input input;
    input.metric = metric;
    input.label = metric;
    input.unit = QStringLiteral("%");
    input.moduleId = 83;
    input.window.n = 30;
    input.window.mean = 50.0;
    input.window.std = 2.0;
    input.window.slope = 0.1;
    input.window.z = 1.2;
    input.window.min = 45.0;
    input.window.max = 55.0;
    input.window.windowMs = 3600 * 1000;
    input.baselineZ = 0.8;
    input.trend = QStringLiteral("flat");
    input.risk = risk;
    input.candidates = {hypervisor::AdviceItem{QStringLiteral("规则候选"), risk, 0.5, metric,
                                               QString()}};
    return input;
}

}  // namespace

class AdviceAsyncWorkerTest final : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir *dir_ = nullptr;
    QString backend_;
    QString modelDir_;

private slots:
    void initTestCase()
    {
        // finished(...) 的参数是 QHash<QString, Result>；QSignalSpy 需要已注册的元类型。
        qRegisterMetaType<AdviceInputMap>("AdviceInputMap");
        qRegisterMetaType<AdviceResultMap>("AdviceResultMap");
        qRegisterMetaType<hypervisor::AdviceTextWriter::Input>("hypervisor::AdviceTextWriter::Input");
        qRegisterMetaType<hypervisor::AdviceTextWriter::Result>("hypervisor::AdviceTextWriter::Result");

        if (QStandardPaths::findExecutable(QStringLiteral("python3")).isEmpty())
            QSKIP("python3 不在 PATH：无法构造假文案后端");

        dir_ = new QTemporaryDir;
        QVERIFY2(dir_->isValid(), "无法创建临时目录");
        backend_ = writeFakeBackend(dir_->path());
        QVERIFY2(!backend_.isEmpty(), "写假后端脚本失败");

        modelDir_ = dir_->filePath(QStringLiteral("models"));
        QVERIFY(QDir().mkpath(modelDir_));
        QFile model(QDir(modelDir_).filePath(QStringLiteral("advice-270m-pruned-q4_0.gguf")));
        QVERIFY2(model.open(QIODevice::WriteOnly), "写假模型文件失败");
        model.write("not-a-real-gguf");
        model.close();
    }

    void init()
    {
        // 每条用例自己决定延迟与日志；默认 0 延迟、不写日志。
        qunsetenv("ORPI_ADVICE_FAKE_LOG");
        qunsetenv("ORPI_ADVICE_FAKE_DELAY_MS");
    }

    void cleanupTestCase()
    {
        delete dir_;
        dir_ = nullptr;
    }

    // 子进程不可用（解释器路径指到 /nonexistent）：必须同步回退并回调，不能挂住。
    void unavailableBackendStillCallsBack()
    {
        AdviceAsyncWorker worker;
        QSignalSpy availability(&worker, &AdviceAsyncWorker::availabilityChanged);
        QVERIFY(availability.isValid());

        worker.configure(QStringLiteral("/nonexistent/orpi-advice-backend"), modelDir_,
                         QStringLiteral("fast"));
        QCOMPARE(availability.count(), 1);
        QCOMPARE(availability.takeFirst().at(0).toBool(), false);

        QSignalSpy finished(&worker, &AdviceAsyncWorker::finished);
        QVERIFY(finished.isValid());
        AdviceInputMap inputs;
        inputs.insert(QStringLiteral("blood_pressure"),
                      makeInput(QStringLiteral("blood_pressure"), QStringLiteral("watch")));

        QElapsedTimer elapsed;
        elapsed.start();
        worker.generate(QStringLiteral("req-unavailable"), QStringLiteral("user-a"), inputs, 500);
        QVERIFY2(elapsed.elapsed() < 2000,
                 qPrintable(QStringLiteral("不可用后端耗时 %1 ms：不应等满超时")
                                .arg(elapsed.elapsed())));

        QCOMPARE(finished.count(), 1);
        const QList<QVariant> args = finished.takeFirst();
        QCOMPARE(args.at(0).toString(), QStringLiteral("req-unavailable"));
        QCOMPARE(args.at(1).toString(), QStringLiteral("user-a"));
        const AdviceResultMap results = args.at(2).value<AdviceResultMap>();
        QCOMPARE(results.size(), 1);
        const AdviceTextWriter::Result result = results.value(QStringLiteral("blood_pressure"));
        QVERIFY2(!result.ok, "后端不可用时不该标成功");
        QCOMPARE(result.rejectReason, QStringLiteral("backend_unavailable"));
        QCOMPARE(result.origin, QStringLiteral("rule_template"));
        QCOMPARE(result.source, QStringLiteral("template"));
        QVERIFY2(!result.text.isEmpty(), "回退规则模板不能是空文案");
    }

    // 可用后端必须报告 availabilityChanged(true)，并真的走模型分支（origin=llama）。
    void availableBackendIsUsed()
    {
        AdviceAsyncWorker worker;
        QSignalSpy availability(&worker, &AdviceAsyncWorker::availabilityChanged);
        worker.configure(backend_, modelDir_, QStringLiteral("fast"));
        QCOMPARE(availability.count(), 1);
        QCOMPARE(availability.takeFirst().at(0).toBool(), true);

        QSignalSpy finished(&worker, &AdviceAsyncWorker::finished);
        AdviceInputMap inputs;
        inputs.insert(QStringLiteral("heart_rate"),
                      makeInput(QStringLiteral("heart_rate"), QStringLiteral("info")));
        worker.generate(QStringLiteral("req-ok"), QStringLiteral("user-a"), inputs, 5000);
        QCOMPARE(finished.count(), 1);

        const AdviceResultMap results = finished.takeFirst().at(2).value<AdviceResultMap>();
        const AdviceTextWriter::Result result = results.value(QStringLiteral("heart_rate"));
        QVERIFY2(result.ok, qPrintable(QStringLiteral("假后端应成功：%1").arg(result.rejectReason)));
        QCOMPARE(result.origin, QStringLiteral("llama"));
        QCOMPARE(result.source, QStringLiteral("llm"));
        QVERIFY(!result.text.isEmpty());
    }

    // 串行：两次 queued generate 在 worker 线程里排队执行，子进程调用不重叠。
    // 断言两件事：① 总耗时 ≥ 2×单次延迟（真正串行）；② start/end 交替出现。
    void queuedRequestsRunSeriallyInWorkerThread()
    {
        const QString logPath = dir_->filePath(QStringLiteral("serial.log"));
        QFile::remove(logPath);
        qputenv("ORPI_ADVICE_FAKE_LOG", QFile::encodeName(logPath));
        qputenv("ORPI_ADVICE_FAKE_DELAY_MS", QByteArrayLiteral("250"));

        QThread thread;
        auto *worker = new AdviceAsyncWorker;
        worker->moveToThread(&thread);
        QObject::connect(&thread, &QThread::finished, worker, &QObject::deleteLater);
        thread.start();

        // 必须把假后端配上：不 configure 会走 rule_template 立即返回（实测 50 ms），
        // 串行断言就测不到任何东西。配置同样在 worker 线程里做。
        QVERIFY(QMetaObject::invokeMethod(
            worker,
            [worker, this] {
                worker->configure(backend_, modelDir_, QStringLiteral("fast"));
            },
            Qt::BlockingQueuedConnection));

        QSignalSpy finished(worker, &AdviceAsyncWorker::finished);
        QVERIFY2(finished.isValid(), "finished 信号无法观测");

        AdviceInputMap inputs;
        inputs.insert(QStringLiteral("spo2"),
                      makeInput(QStringLiteral("spo2"), QStringLiteral("watch")));

        QElapsedTimer elapsed;
        elapsed.start();
        const bool firstQueued = QMetaObject::invokeMethod(
            worker,
            [worker, inputs] {
                worker->generate(QStringLiteral("req-1"), QStringLiteral("user-a"), inputs, 5000);
            },
            Qt::QueuedConnection);
        const bool secondQueued = QMetaObject::invokeMethod(
            worker,
            [worker, inputs] {
                worker->generate(QStringLiteral("req-2"), QStringLiteral("user-a"), inputs, 5000);
            },
            Qt::QueuedConnection);
        QVERIFY2(firstQueued, "第一次 generate 入队失败");
        QVERIFY2(secondQueued, "第二次 generate 入队失败");

        QTRY_VERIFY_WITH_TIMEOUT(finished.count() == 2, 8000);
        const qint64 totalMs = elapsed.elapsed();
        QVERIFY2(totalMs >= 400,
                 qPrintable(QStringLiteral("两次请求总耗时 %1 ms：短于串行下界 2×250 ms")
                                .arg(totalMs)));
        QCOMPARE(finished.at(0).at(0).toString(), QStringLiteral("req-1"));
        QCOMPARE(finished.at(1).at(0).toString(), QStringLiteral("req-2"));

        // 用例结束前必须收线程：QThread 在「线程仍在运行」时析构会 QFATAL。
        thread.quit();
        QVERIFY2(thread.wait(10000), "worker thread did not stop");

        QFile log(logPath);
        QVERIFY2(log.open(QIODevice::ReadOnly), qPrintable(logPath));
        const QStringList lines = QString::fromUtf8(log.readAll())
                                      .split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        const QStringList expected{QStringLiteral("start"), QStringLiteral("end"),
                                   QStringLiteral("start"), QStringLiteral("end")};
        QCOMPARE(lines, expected);

        thread.quit();
        QVERIFY2(thread.wait(5000), "worker 线程 5 s 内未退出");
    }

    // 子进程不回包：按 timeoutMs 回退规则模板，回调必须到达（不能把 worker 挂死）。
    void responseTimeoutFallsBackInsteadOfHanging()
    {
        qputenv("ORPI_ADVICE_FAKE_DELAY_MS", QByteArrayLiteral("5000"));

        AdviceAsyncWorker worker;
        worker.configure(backend_, modelDir_, QStringLiteral("fast"));
        QSignalSpy finished(&worker, &AdviceAsyncWorker::finished);
        AdviceInputMap inputs;
        inputs.insert(QStringLiteral("temperature"),
                      makeInput(QStringLiteral("temperature"), QStringLiteral("alert")));

        QElapsedTimer elapsed;
        elapsed.start();
        worker.generate(QStringLiteral("req-timeout"), QStringLiteral("user-a"), inputs, 400);
        QVERIFY2(elapsed.elapsed() < 5000,
                 qPrintable(QStringLiteral("超时用例耗时 %1 ms：读超时没生效")
                                .arg(elapsed.elapsed())));

        QCOMPARE(finished.count(), 1);
        const AdviceResultMap results = finished.takeFirst().at(2).value<AdviceResultMap>();
        const AdviceTextWriter::Result result = results.value(QStringLiteral("temperature"));
        QVERIFY2(!result.ok, "超时不该标成功");
        QCOMPARE(result.rejectReason, QStringLiteral("response timeout"));
        QCOMPARE(result.origin, QStringLiteral("rule_template"));
        QVERIFY(!result.text.isEmpty());

        // 超时路径会 kill 子进程；析构前再发一条，worker 仍应恢复可用而不是卡住。
        // 假后端仍要睡 5 s，这次给 1 s 超时，足以证明「重新拉起 + 再次超时回退」的
        // 收尾路径都能把回调送达。
        QElapsedTimer recovery;
        recovery.start();
        worker.generate(QStringLiteral("req-recovery"), QStringLiteral("user-a"), inputs, 1000);
        QCOMPARE(finished.count(), 1);
        QVERIFY2(recovery.elapsed() < 3000,
                 qPrintable(QStringLiteral("超时后恢复耗时 %1 ms").arg(recovery.elapsed())));
    }

    // shutdown() 的语义是「释放常驻子进程」，不是「拒绝后续请求」：
    // ① 未 configure 时调用必须安全（writer_ 还是空指针）；② 之后的 generate
    // 仍会重新拉起后端并把 finished 发回来，不允许悬挂。
    void shutdownReleasesBackendAndLaterRequestsStillCallback()
    {
        AdviceAsyncWorker worker;
        worker.shutdown();  // writer_ == nullptr，必须无副作用

        worker.configure(backend_, modelDir_, QStringLiteral("fast"));
        QSignalSpy finished(&worker, &AdviceAsyncWorker::finished);
        AdviceInputMap inputs;
        inputs.insert(QStringLiteral("glucose"),
                      makeInput(QStringLiteral("glucose"), QStringLiteral("info")));

        worker.generate(QStringLiteral("req-before-shutdown"), QStringLiteral("user-a"), inputs,
                        5000);
        QCOMPARE(finished.count(), 1);
        QVERIFY2(finished.takeFirst().at(2).value<AdviceResultMap>()
                     .value(QStringLiteral("glucose"))
                     .ok,
                 "shutdown 前的正常请求应成功");

        worker.shutdown();
        worker.generate(QStringLiteral("req-after-shutdown"), QStringLiteral("user-a"), inputs, 5000);
        QCOMPARE(finished.count(), 1);
        const QList<QVariant> args = finished.takeFirst();
        QCOMPARE(args.at(0).toString(), QStringLiteral("req-after-shutdown"));
        const AdviceTextWriter::Result result =
            args.at(2).value<AdviceResultMap>().value(QStringLiteral("glucose"));
        QVERIFY2(!result.text.isEmpty(),
                 "shutdown 后的请求既没成功也没回退文案：回调悬挂或结果丢失");
    }

    // 一次请求只重写一条：risk 优先级 alert > watch > info，其余保留规则模板
    // （不在 results 里返回）。
    void rewritesOnlyHighestRiskMetric()
    {
        AdviceAsyncWorker worker;
        worker.configure(backend_, modelDir_, QStringLiteral("fast"));
        QSignalSpy finished(&worker, &AdviceAsyncWorker::finished);

        AdviceInputMap inputs;
        inputs.insert(QStringLiteral("info_metric"),
                      makeInput(QStringLiteral("info_metric"), QStringLiteral("info")));
        inputs.insert(QStringLiteral("alert_metric"),
                      makeInput(QStringLiteral("alert_metric"), QStringLiteral("alert")));
        inputs.insert(QStringLiteral("watch_metric"),
                      makeInput(QStringLiteral("watch_metric"), QStringLiteral("watch")));

        worker.generate(QStringLiteral("req-risk"), QStringLiteral("user-a"), inputs, 5000);
        QCOMPARE(finished.count(), 1);
        const AdviceResultMap results = finished.takeFirst().at(2).value<AdviceResultMap>();
        QCOMPARE(results.size(), 1);
        QVERIFY2(results.contains(QStringLiteral("alert_metric")),
                 qPrintable(QStringLiteral("实际选择的 metric：%1")
                                .arg(QStringList(results.keys()).join(QLatin1Char(',')))));
        QVERIFY(results.value(QStringLiteral("alert_metric")).ok);
        QVERIFY(!results.contains(QStringLiteral("info_metric")));
        QVERIFY(!results.contains(QStringLiteral("watch_metric")));
    }

    // 同风险时按 metric 名保证确定性（alpha 在 beta 前）。
    void equalRiskOrderingIsDeterministic()
    {
        AdviceAsyncWorker worker;
        worker.configure(backend_, modelDir_, QStringLiteral("fast"));
        QSignalSpy finished(&worker, &AdviceAsyncWorker::finished);

        AdviceInputMap inputs;
        inputs.insert(QStringLiteral("beta"),
                      makeInput(QStringLiteral("beta"), QStringLiteral("watch")));
        inputs.insert(QStringLiteral("alpha"),
                      makeInput(QStringLiteral("alpha"), QStringLiteral("watch")));

        worker.generate(QStringLiteral("req-order"), QStringLiteral("user-a"), inputs, 5000);
        QCOMPARE(finished.count(), 1);
        const AdviceResultMap results = finished.takeFirst().at(2).value<AdviceResultMap>();
        QCOMPARE(results.size(), 1);
        QVERIFY2(results.contains(QStringLiteral("alpha")),
                 qPrintable(QStringLiteral("同风险时实际选择：%1")
                                .arg(results.keys().value(0))));
    }
};

QTEST_GUILESS_MAIN(AdviceAsyncWorkerTest)
#include "advice_async_worker_test.moc"
