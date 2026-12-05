// 方案 §4.3「文案生成」端内部分：输入契约、子进程协议、输出校验、模板回退。
// 不测模型质量（那需要真实 Gemma 3 270M 产物），只测这条链路的结构与降级行为。
#include <QtTest>

#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QVector>
#include <algorithm>

#include "hypervisor/AdviceTextWriter.h"

using namespace hypervisor;

namespace {

AdviceTextWriter::Input makeInput(const QString &metric = QStringLiteral("bp.systolic"))
{
    AdviceTextWriter::Input input;
    input.metric = metric;
    input.label = QStringLiteral("收缩压");
    input.unit = QStringLiteral("mmHg");
    input.moduleId = 83;
    input.window.n = 12;
    input.window.mean = 132.4;
    input.window.std = 8.1;
    input.window.slope = 0.31;
    input.window.z = 1.8;
    input.window.windowMs = 300000;
    input.baselineZ = 1.8;
    return input;
}

// 假后端：读一行 JSON，按 metric 决定返回什么，覆盖「合法」与四种校验失败。
// 合法响应带 verified/logprob：协议里这两个字段才是「可发布」的凭据，
// 只在 confidence 上打转等于「无验证即发布」（§4.3）。
QByteArray fakeBackendScript()
{
    return R"PY(#!/usr/bin/env python3
import sys, json, time
for line in sys.stdin:
    line = line.strip()
    if not line:
        continue
    req = json.loads(line)
    metric = (req.get("input") or {}).get("metric", "")
    if "long" in metric:
        out = {"ok": True, "text": "这是一段明显超过四十个字的建议文案用来验证长度校验确实会把它拦下来回退到规则模板而不是直接发给用户", "confidence": 0.7}
    elif "word" in metric:
        out = {"ok": True, "text": "建议按医嘱调整用药剂量后复测。", "confidence": 0.7}
    elif "num" in metric:
        out = {"ok": True, "text": "收缩压 199 mmHg，建议复测。", "confidence": 0.7}
    elif "unit" in metric:
        out = {"ok": True, "text": "收缩压 132.4 bpm，建议复测。", "confidence": 0.7}
    elif "crash" in metric:
        sys.exit(3)          # 模拟子进程崩溃
    elif "boom" in metric:
        out = {"ok": False}
    elif "slow" in metric:
        # D-02 超时路径：睡过调用方给的超时预算，宿主必须回规则模板。
        time.sleep(0.4)
        out = {"ok": True, "text": "收缩压 132.4 mmHg 偏高，建议静坐后复测。",
               "verified": True, "logprob": -0.05}
    elif "unverified" in metric:
        # 后端明确声明「拿不到 token logprob」：必须按校验不通过回退。
        out = {"ok": True, "text": "收缩压 132.4 mmHg 偏高，建议静坐后复测。",
               "verified": False, "logprob": None}
    elif "lowlp" in metric:
        # 平均 logprob 远低于阈值（默认 -1.2）：必须回退。
        out = {"ok": True, "text": "收缩压 132.4 mmHg 偏高，建议静坐后复测。",
               "verified": True, "logprob": -5.0}
    else:
        out = {"ok": True, "text": "收缩压 132.4 mmHg 偏高，建议静坐后复测。",
               "verified": True, "logprob": -0.05, "confidence": 0.72}
    sys.stdout.write(json.dumps(out, ensure_ascii=False) + "\n")
    sys.stdout.flush()
)PY";
}

// 样本分位：与 performance_budget_test 同一口径。
qint64 percentile(QVector<qint64> samples, double ratio)
{
    if (samples.isEmpty()) return 0;
    std::sort(samples.begin(), samples.end());
    const int index = qBound(0, static_cast<int>(samples.size() * ratio), samples.size() - 1);
    return samples.at(index);
}

}  // namespace

class AdviceTextWriterTest : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QString backend_;
    QString modelDir_;

private slots:
    void initTestCase()
    {
        QVERIFY(dir_.isValid());
        // logprob 阈值可被 ORPI_ADVICE_MIN_LOGPROB 覆盖；用例里 "bp.lowlp" 依赖默认
        // 阈值 -1.2，这里显式清掉，避免开发机/验收环境的环境变量让断言变成随机。
        qunsetenv("ORPI_ADVICE_MIN_LOGPROB");
        const QString modelDir = dir_.filePath(QStringLiteral("models"));
        QVERIFY(QDir().mkpath(modelDir));
        QFile model(modelDir + QStringLiteral("/advice-270m.gguf"));
        QVERIFY(model.open(QIODevice::WriteOnly));
        model.write("stub");
        model.close();

        const QString script = dir_.filePath(QStringLiteral("fake-advice-270m.py"));
        QFile file(script);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(fakeBackendScript());
        file.close();
        QVERIFY(file.setPermissions(file.permissions() | QFileDevice::ExeOwner));
        backend_ = script;
        modelDir_ = modelDir;
    }

    // §4.3 输入契约：字段与含义都要在协议里出现。
    void inputContractCarriesRequiredFields()
    {
        const QJsonObject json = AdviceTextWriter::inputToJson(makeInput());
        for (const char *key : {"metric", "label", "unit", "n", "mean", "std",
                                "slope", "z", "window_ms", "baseline", "candidates",
                                "locale", "max_chars"}) {
            QVERIFY2(json.contains(QLatin1String(key)), key);
        }
        QCOMPARE(json.value(QStringLiteral("max_chars")).toInt(), AdviceTextWriter::kMaxChars);
        QCOMPARE(json.value(QStringLiteral("baseline")).toObject()
                     .value(QStringLiteral("days")).toInt(), 7);
    }

    void validateAcceptsPlainText()
    {
        QCOMPARE(AdviceTextWriter::validate(
                     QStringLiteral("收缩压 132.4 mmHg 偏高，建议静坐后复测。"), makeInput()),
                 QString());
    }

    // §4.3：超过 40 字一律回模板。
    void validateRejectsTooLong()
    {
        // 直接构造 42 个字符，避免手写句子长度算错。
        const QString text = QStringLiteral("建议复测").repeated(11);
        QVERIFY(text.size() > AdviceTextWriter::kMaxChars);
        QCOMPARE(AdviceTextWriter::validate(text, makeInput()), QStringLiteral("too_long"));
    }

    // §4.3：禁止诊断、用药、剂量措辞。
    void validateRejectsForbiddenWords()
    {
        QCOMPARE(AdviceTextWriter::validate(QStringLiteral("建议按医嘱调整用药剂量。"), makeInput()),
                 QStringLiteral("forbidden_word"));
        QCOMPARE(AdviceTextWriter::validate(QStringLiteral("可确诊为高血压。"), makeInput()),
                 QStringLiteral("forbidden_word"));
    }

    // §4.3：数字必须与输入一致。
    void validateRejectsNumberMismatch()
    {
        QCOMPARE(AdviceTextWriter::validate(QStringLiteral("收缩压 199 mmHg，建议复测。"), makeInput()),
                 QStringLiteral("number_mismatch"));
    }

    // §4.3：单位必须匹配。
    void validateRejectsUnitMismatch()
    {
        QCOMPARE(AdviceTextWriter::validate(QStringLiteral("收缩压 132.4 bpm，建议复测。"), makeInput()),
                 QStringLiteral("unit_mismatch"));
    }

    // §10：模板 5 句按基线偏离/斜率/波动/平稳分档。
    void ruleTemplateCoversFiveCases()
    {
        AdviceTextWriter::Input input = makeInput();
        input.baselineZ = 2.5;
        const QString far = AdviceTextWriter::ruleTemplate(input);
        input.baselineZ = 1.2;
        const QString near = AdviceTextWriter::ruleTemplate(input);
        input.baselineZ = 0.1;
        input.window.slope = 0.8;
        const QString trend = AdviceTextWriter::ruleTemplate(input);
        input.window.slope = 0.0;
        input.window.std = 40.0;
        input.window.mean = 100.0;
        const QString noisy = AdviceTextWriter::ruleTemplate(input);
        input.window.std = 1.0;
        const QString calm = AdviceTextWriter::ruleTemplate(input);
        QSet<QString> distinct{far, near, trend, noisy, calm};
        QCOMPARE(distinct.size(), 5);
        for (const QString &text : distinct) QVERIFY(text.contains(QStringLiteral("收缩压")));
    }

    // 没有可执行/模型时：直接给模板，不抛错。
    void unavailableFallsBackToTemplate()
    {
        AdviceTextWriter writer;
        QVERIFY(!writer.available());
        const AdviceTextWriter::Result result = writer.write(makeInput());
        QVERIFY(!result.ok);
        QCOMPARE(result.source, QStringLiteral("template"));
        QCOMPARE(result.rejectReason, QStringLiteral("backend_unavailable"));
        QCOMPARE(result.text, AdviceTextWriter::ruleTemplate(makeInput()));
    }

    // 协议走通 + 合法文案原样返回。
    void protocolRoundTrip()
    {
        AdviceTextWriter writer;
        writer.setBackend(backend_, modelDir_);
        QVERIFY(writer.available());
        const AdviceTextWriter::Result result = writer.write(makeInput());
        QVERIFY2(result.ok, qPrintable(result.rejectReason));
        QCOMPARE(result.source, QStringLiteral("llm"));
        QCOMPARE(result.text, QStringLiteral("收缩压 132.4 mmHg 偏高，建议静坐后复测。"));
        QCOMPARE(result.confidence, 0.72);
        writer.shutdown();
    }

    // §4.8：模型子进程连续 3 次崩溃后，本会话不再拉起。
    void crashCircuitBreaker()
    {
        AdviceTextWriter writer;
        writer.setBackend(backend_, modelDir_);
        QVERIFY(writer.available());
        AdviceTextWriter::Input input = makeInput(QStringLiteral("bp.crash"));
        for (int i = 0; i < AdviceTextWriter::kMaxCrashes; ++i) {
            const AdviceTextWriter::Result result = writer.write(input);
            QVERIFY2(!result.ok, qPrintable(QString::number(i)));
            QCOMPARE(result.source, QStringLiteral("template"));
        }
        // 连续第三次之后熔断：available() 变 false，不再尝试启动子进程。
        QVERIFY(!writer.available());
        QVERIFY(writer.crashCount() >= AdviceTextWriter::kMaxCrashes);
        const AdviceTextWriter::Result after = writer.write(input);
        QVERIFY(!after.ok);
        QCOMPARE(after.rejectReason, QStringLiteral("backend_unavailable"));
    }

    // D-02（§11.2「端侧文案生成 p95 ≤15 s」）：把超时预算压到 120 ms、假后端固定
    // 睡 400 ms，断言真正要锁的语义——
    //   1) 超时后回规则模板（ok=false / source=template / origin=rule_template）；
    //   2) rejectReason 是 response timeout，不是笼统的 backend_error；
    //   3) 耗时受预算约束（不会真等满 15 s）；
    //   4) 超时不熔断：下一次请求还能写成功。
    // 性能阈值本身不在这里硬断言（见 textLatencyRecordedAgainstBudget）。
    void textTimeoutFallsBackToTemplate()
    {
        AdviceTextWriter writer;
        writer.setBackend(backend_, modelDir_);
        QVERIFY(writer.available());

        const AdviceTextWriter::Input input = makeInput(QStringLiteral("bp.slow"));
        QElapsedTimer timer;
        timer.start();
        const AdviceTextWriter::Result result = writer.write(input, 120);
        const qint64 elapsedMs = timer.elapsed();

        QVERIFY2(!result.ok, "超时不允许把模型文案当成果发布");
        QCOMPARE(result.rejectReason, QStringLiteral("response timeout"));
        QCOMPARE(result.source, QStringLiteral("template"));
        QCOMPARE(result.origin, QStringLiteral("rule_template"));
        QCOMPARE(result.text, AdviceTextWriter::ruleTemplate(input));
        QVERIFY2(elapsedMs < 3000,
                 qPrintable(QStringLiteral("超时路径耗时 %1 ms，未受预算约束").arg(elapsedMs)));

        // 超时只降级：重新拉起子进程后仍能拿到模型文案。
        const AdviceTextWriter::Result after = writer.write(makeInput());
        QVERIFY2(after.ok, qPrintable(after.rejectReason));
        QCOMPARE(after.source, QStringLiteral("llm"));
        writer.shutdown();
    }

    // D-02 配套：**性能记录**（不是真机门禁）。
    // 假后端去掉延迟（本地实际 1–3 ms），测「写帧 + 读一行 + 四次校验」的端内开销，
    // 打印 p50/p95/max 供 Pi 3B 对照；x86 上只锁数量级阈值 1000 ms。
    // 真机 15 s 预算必须在 Pi 3B 上验收（x86 读数不能当达标证据）。
    void textLatencyRecordedAgainstBudget()
    {
        AdviceTextWriter writer;
        writer.setBackend(backend_, modelDir_);
        QVERIFY(writer.available());

        // 预热：首次调用含子进程拉起，不落在 §4.3 的推理预算里。
        for (int i = 0; i < 3; ++i) {
            const AdviceTextWriter::Result warm = writer.write(makeInput());
            QVERIFY2(warm.ok, qPrintable(warm.rejectReason));
        }

        QVector<qint64> samples;
        samples.reserve(20);
        for (int i = 0; i < 20; ++i) {
            QElapsedTimer timer;
            timer.start();
            const AdviceTextWriter::Result result = writer.write(makeInput());
            samples.append(timer.elapsed());
            QVERIFY2(result.ok, qPrintable(result.rejectReason));
        }

        const qint64 p50 = percentile(samples, 0.50);
        const qint64 p95 = percentile(samples, 0.95);
        const qint64 worst = percentile(samples, 1.0);
        qInfo() << "[x86 代理指标] advice text round-trip ms: p50=" << p50
                << "p95=" << p95 << "max=" << worst
                << "（真机预算 §11.2 p95<=15000 ms，需 Pi 3B 另行验收）";
        if (p95 >= 15000) {
            qWarning() << "advice text p95 =" << p95 << "ms 已越过 §11.2 预算（x86 代理值）";
        }
        QVERIFY2(p95 < 1000,
                 qPrintable(QStringLiteral("x86 代理 p95=%1 ms >= 1000 ms，端内开销异常")
                                .arg(p95)));
        writer.shutdown();
    }

    // 后端返回的内容过不了校验时，必须回模板而不是把脏文本发出去。
    void invalidBackendOutputFallsBack()
    {
        AdviceTextWriter writer;
        writer.setBackend(backend_, modelDir_);
        struct Case { const char *metric; const char *reason; };
        const Case cases[] = {
            {"bp.long", "too_long"},
            {"bp.word", "forbidden_word"},
            {"bp.num", "number_mismatch"},
            {"bp.unit", "unit_mismatch"},
            {"bp.boom", "backend_error"},
            // §4.3：日志概率拿不到（verified=false）或低于阈值时一律回模板。
            {"bp.unverified", "unverified"},
            {"bp.lowlp", "low_logprob"},
        };
        for (const Case &one : cases) {
            AdviceTextWriter::Input input = makeInput(QString::fromLatin1(one.metric));
            const AdviceTextWriter::Result result = writer.write(input);
            QVERIFY2(!result.ok, one.metric);
            QCOMPARE(result.source, QStringLiteral("template"));
            QCOMPARE(result.rejectReason, QString::fromLatin1(one.reason));
            QCOMPARE(result.text, AdviceTextWriter::ruleTemplate(input));
        }
        writer.shutdown();
    }
};

QTEST_MAIN(AdviceTextWriterTest)
#include "advice_text_writer_test.moc"
