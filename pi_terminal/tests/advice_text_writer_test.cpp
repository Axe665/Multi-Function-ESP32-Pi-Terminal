// 方案 §4.3「文案生成」端内部分：输入契约、子进程协议、输出校验、模板回退。
// 不测模型质量（那需要真实 Gemma 3 270M 产物），只测这条链路的结构与降级行为。
#include <QtTest>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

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
QByteArray fakeBackendScript()
{
    return R"PY(#!/usr/bin/env python3
import sys, json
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
    else:
        out = {"ok": True, "text": "收缩压 132.4 mmHg 偏高，建议静坐后复测。", "confidence": 0.72}
    sys.stdout.write(json.dumps(out, ensure_ascii=False) + "\n")
    sys.stdout.flush()
)PY";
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
