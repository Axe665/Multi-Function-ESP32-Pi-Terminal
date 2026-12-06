// 方案 §4.3「trend-mlp …<50 ms；崩溃或超时回规则路径」。
//
// 回归用例：旧实现超时只 return -1.0、进程保留，readLine() 留在管道里的
// 响应会被下一次请求当成本轮结果（响应错位）。本测试断言：
//   1) 第一次请求超时 → 返回 -1.0（回规则路径），且进程被 kill；
//   2) 下一次请求拿到的必须是自己的结果（0.42），不是上一轮迟到的 0.9；
//   3) 后续请求仍然稳定可用（一次超时不会把后端打死）。
//
// 超时阈值用 setInferTimeoutMs 调大：默认 50 ms 是生产预算，但子进程
// 重启（python 解释器冷启动）本身可能吃掉几十毫秒，用它当判定边界会让
// 测试随机失败。超时点由假后端的 3 s 延迟决定，与启动开销无关。
#include <QtTest>

#include <QElapsedTimer>
#include <QFile>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QVector>
#include <algorithm>
#include <cmath>

#include "hypervisor/TrendModelClient.h"

using namespace hypervisor;

namespace {
QByteArray fakeBackendScript()
{
    return R"PY(#!/usr/bin/env python3
import json
import sys
import time

for line in sys.stdin:
    line = line.strip()
    if not line:
        continue
    req = json.loads(line)
    rid = str(req.get("id", ""))
    if rid.endswith("-1"):
        # 第一次请求：拖过测试设定的超时阈值，触发宿主超时。
        time.sleep(3.0)
        out = {"ok": True, "id": rid, "score": 0.9}
    else:
        # 后续请求：先吐一条上一轮迟到的响应（模拟管道残留/错位），
        # 再给出本轮的真实结果。宿主必须丢弃第一条。
        sys.stdout.write(json.dumps({"ok": True, "id": "tm-1", "score": 0.9}) + "\n")
        sys.stdout.flush()
        out = {"ok": True, "id": rid, "score": 0.42}
    sys.stdout.write(json.dumps(out) + "\n")
    sys.stdout.flush()
)PY";
}

// 可控延迟的假后端：metric 含 "slow" 时睡 400 ms（专测读超时路径），
// 其余请求睡 delayMs（用于测量客户端往返开销）。
// 生产后端是 onnxruntime 推理，这里用「固定 sleep」把模型耗时从 IPC 抖动里隔离出来。
QByteArray latencyBackendScript(int delayMs)
{
    return QStringLiteral(R"PY(#!/usr/bin/env python3
import json
import sys
import time

DELAY = %1 / 1000.0
for line in sys.stdin:
    line = line.strip()
    if not line:
        continue
    req = json.loads(line)
    rid = str(req.get("id", ""))
    metric = ((req.get("input") or {}).get("metric") or "")
    if "slow" in metric:
        time.sleep(0.4)
    else:
        time.sleep(DELAY)
    sys.stdout.write(json.dumps({"ok": True, "id": rid, "score": 0.42}) + "\n")
    sys.stdout.flush()
)PY").arg(delayMs).toUtf8();
}

// 样本分位：与 performance_budget_test 同一口径（排序后取索引）。
qint64 percentile(QVector<qint64> samples, double ratio)
{
    if (samples.isEmpty()) return 0;
    std::sort(samples.begin(), samples.end());
    const int index = qBound(0, static_cast<int>(samples.size() * ratio), samples.size() - 1);
    return samples.at(index);
}
}  // namespace

class TrendModelClientTest : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QString backend_;
    QString latencyBackend_;

private slots:
    void initTestCase()
    {
        QVERIFY(dir_.isValid());
        const QString script = dir_.filePath(QStringLiteral("fake-trend-mlp.py"));
        QFile file(script);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(fakeBackendScript());
        file.close();
        QVERIFY(file.setPermissions(file.permissions() | QFileDevice::ExeOwner));
        backend_ = script;

        // 延迟版：正常请求 2 ms、slow 请求 400 ms。
        const QString latencyScript = dir_.filePath(QStringLiteral("fake-trend-mlp-latency.py"));
        QFile latencyFile(latencyScript);
        QVERIFY(latencyFile.open(QIODevice::WriteOnly));
        latencyFile.write(latencyBackendScript(2));
        latencyFile.close();
        QVERIFY(latencyFile.setPermissions(latencyFile.permissions() | QFileDevice::ExeOwner));
        latencyBackend_ = latencyScript;
    }

    void timeoutThenNextRequestGetsItsOwnResult()
    {
        TrendModelClient client;
        client.setBackend(backend_, dir_.filePath(QStringLiteral("trend-mlp.onnx")));
        // 见文件头：调大只是让「重启子进程」的耗时不计入超时判定。
        client.setInferTimeoutMs(1500);
        QVERIFY(client.ready());

        const QJsonObject windows{
            {QStringLiteral("5m"), QJsonObject{{QStringLiteral("n"), 3},
                                               {QStringLiteral("mean"), 120.0}}}};

        // 1) 超时：必须回规则路径，而不是等一个永远到不了的分数。
        QCOMPARE(client.score(QStringLiteral("demo.value"), 7, windows), -1.0);
        QCOMPARE(client.lastError(), QStringLiteral("infer timeout"));

        // 2) 下一次请求必须拿到自己的 0.42，而不是上一轮迟到的 0.9。
        const double second = client.score(QStringLiteral("demo.value"), 7, windows);
        QVERIFY2(std::fabs(second - 0.42) < 1e-9,
                 qPrintable(QStringLiteral("second=%1 err=%2")
                                .arg(second, 0, 'g', 12).arg(client.lastError())));

        // 3) 后续请求继续可用：超时只降级，不把后端打死。
        const double third = client.score(QStringLiteral("demo.value"), 7, windows);
        QVERIFY2(std::fabs(third - 0.42) < 1e-9,
                 qPrintable(QStringLiteral("third=%1").arg(third, 0, 'g', 12)));
        client.shutdown();
    }

    // D-01（§11.2「trend-mlp 推理 p95 < 50 ms」）：读超时路径必须由「预算内」的
    // 超时阈值触发，而不是靠 1.5 s 的宽松阈值。这里把客户端超时压到 120 ms、
    // 假后端固定睡 400 ms，断言：
    //   1) 返回 -1.0 回规则路径，lastError 是 infer timeout（不是 backend exited）；
    //   2) 耗时受超时预算约束（不会卡到 15 s 的文案超时级别）；
    //   3) 超时不熔断：下一次请求重新拉起进程并拿到自己的结果。
    void readTimeoutWithinBudgetFallsBack()
    {
        TrendModelClient client;
        client.setBackend(latencyBackend_, dir_.filePath(QStringLiteral("trend-mlp.onnx")));
        // 生产预算 50 ms；测试取 120 ms（仍有 3× 于假后端 400 ms 的差距）——
        // 不直接写 50 ms 是为了避免「python 冷启动 / 调度抖动」把用例变成随机失败。
        client.setInferTimeoutMs(120);
        QVERIFY(client.ready());

        const QJsonObject windows{
            {QStringLiteral("5m"), QJsonObject{{QStringLiteral("n"), 3},
                                               {QStringLiteral("mean"), 120.0}}}};

        QElapsedTimer timer;
        timer.start();
        const double slow = client.score(QStringLiteral("demo.slow"), 7, windows);
        const qint64 slowMs = timer.elapsed();

        QCOMPARE(slow, -1.0);
        QCOMPARE(client.lastError(), QStringLiteral("infer timeout"));
        QVERIFY2(slowMs < 3000,
                 qPrintable(QStringLiteral("timeout path took %1 ms (should be bounded by budget)")
                                .arg(slowMs)));

        // 超时只降级、不熔断：新请求由 ensureStarted() 重新拉起进程。
        const double recovered = client.score(QStringLiteral("demo.fast"), 7, windows);
        QVERIFY2(std::fabs(recovered - 0.42) < 1e-9,
                 qPrintable(QStringLiteral("recovered=%1 err=%2")
                                .arg(recovered, 0, 'g', 12).arg(client.lastError())));
        client.shutdown();
    }

    // D-01 配套：**性能记录**（不是真机门禁）。
    // 假后端固定 2 ms 延迟，测客户端「写帧 + 读一行」的往返开销，把 p50/p95/max
    // 打印出来供 Pi 3B 对照；x86 上只锁「数量级不劣化」的松弛阈值 250 ms。
    // 真机 50 ms 预算必须在 Pi 3B 的 job 上判（x86 读数不能当达标证据）。
    void inferLatencyRecordedAgainstBudget()
    {
        TrendModelClient client;
        client.setBackend(latencyBackend_, dir_.filePath(QStringLiteral("trend-mlp.onnx")));
        // 测量期间不希望单次抖动直接杀进程，故放宽到 1000 ms；它不是预算判定值。
        client.setInferTimeoutMs(1000);
        QVERIFY(client.ready());

        const QJsonObject windows{
            {QStringLiteral("5m"), QJsonObject{{QStringLiteral("n"), 3},
                                               {QStringLiteral("mean"), 120.0}}}};

        // 预热：首次调用含子进程拉起（§4.3 明确「启动成本不落在这条路径上」）。
        for (int i = 0; i < 3; ++i) {
            const double warm = client.score(QStringLiteral("demo.warm"), 7, windows);
            QVERIFY2(std::fabs(warm - 0.42) < 1e-9, qPrintable(client.lastError()));
        }

        QVector<qint64> samples;
        samples.reserve(50);
        for (int i = 0; i < 50; ++i) {
            QElapsedTimer timer;
            timer.start();
            const double value = client.score(QStringLiteral("demo.fast"), 7, windows);
            samples.append(timer.elapsed());
            QVERIFY2(std::fabs(value - 0.42) < 1e-9,
                     qPrintable(QStringLiteral("i=%1 err=%2").arg(i).arg(client.lastError())));
        }

        const qint64 p50 = percentile(samples, 0.50);
        const qint64 p95 = percentile(samples, 0.95);
        const qint64 worst = percentile(samples, 1.0);
        qInfo() << "[x86 代理指标] trend-mlp client round-trip ms: p50=" << p50
                << "p95=" << p95 << "max=" << worst
                << "（真机预算 §11.2 p95<50 ms，需 Pi 3B 另行验收）";
        if (p95 >= 50) {
            qWarning() << "trend-mlp client p95 =" << p95
                       << "ms 已越过 §11.2 预算 50 ms（x86 代理值，仅提示）";
        }
        // 松弛阈值：只拦「数量级劣化」（例如误加 sleep/同步 IO），不作为达标证据。
        QVERIFY2(p95 < 250,
                 qPrintable(QStringLiteral("x86 代理 p95=%1 ms >= 250 ms，客户端往返开销异常")
                                .arg(p95)));
        client.shutdown();
    }

    // 未配置/不可执行时直接返回 -1.0，不阻塞主链路（§4.3 只降级）。
    void unconfiguredReturnsFallback()
    {
        TrendModelClient client;
        QVERIFY(!client.ready());
        QCOMPARE(client.score(QStringLiteral("demo.value"), 7, QJsonObject{}), -1.0);
    }
};

QTEST_MAIN(TrendModelClientTest)
#include "trend_model_client_test.moc"
