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

#include <QFile>
#include <QJsonObject>
#include <QTemporaryDir>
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
}  // namespace

class TrendModelClientTest : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QString backend_;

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
