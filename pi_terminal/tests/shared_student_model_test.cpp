#include "hypervisor/SharedStudentAdvisor.h"
#include "hypervisor/SharedStudentModel.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtTest>

#include <cmath>

using hypervisor::SharedStudentModel;

class SharedStudentModelTest : public QObject {
    Q_OBJECT

private slots:
    void loadsExportAndMatchesOnnxRuntime();
    void advisorMatchesDimensionlessReference();
    void genericHeadMatchesFullModel();
    void rejectsBadFile();
};

namespace {
QJsonObject loadReference()
{
    QFile file(QStringLiteral(ORPI_MODELS_DIR "/reference.json"));
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

QVector<float> jsonArrayToFloats(const QJsonArray &array)
{
    QVector<float> out;
    out.reserve(array.size());
    for (const QJsonValue &value : array) out.append(static_cast<float>(value.toDouble()));
    return out;
}
}  // namespace

void SharedStudentModelTest::loadsExportAndMatchesOnnxRuntime()
{
    const QJsonObject reference = loadReference();
    QVERIFY2(!reference.isEmpty(), "reference.json missing");
    SharedStudentModel model;
    QString error;
    QVERIFY2(model.load(QStringLiteral(ORPI_MODELS_DIR "/shared_student_int8.orpi"), &error),
             qPrintable(error));
    QCOMPARE(model.inputSize(), 21);
    QCOMPARE(model.outputSize(), 3);

    const QVector<float> features = jsonArrayToFloats(reference.value(QStringLiteral("features")).toArray());
    QCOMPARE(features.size(), 21);
    const QVector<float> expected = jsonArrayToFloats(reference.value(QStringLiteral("logits")).toArray());
    QCOMPARE(expected.size(), 3);

    const QVector<float> actual = model.predict(features);
    QCOMPARE(actual.size(), 3);
    // INT8 量化路径与 ONNX Runtime 的 DynamicQuantizeLinear/MatMulInteger 对齐；
    // 允许量化取整带来的小误差，但不允许类别翻转。
    for (int i = 0; i < 3; ++i) {
        QVERIFY2(std::fabs(actual[i] - expected[i]) < 0.05f,
                 qPrintable(QStringLiteral("logit %1: %2 vs %3").arg(i).arg(actual[i]).arg(expected[i])));
    }
    const auto argmax = [](const QVector<float> &v) {
        return int(std::distance(v.begin(), std::max_element(v.begin(), v.end())));
    };
    QCOMPARE(argmax(actual), argmax(expected));
}

void SharedStudentModelTest::advisorMatchesDimensionlessReference()
{
    const QJsonObject reference = loadReference();
    const QJsonObject dimensionless = reference.value(QStringLiteral("dimensionless")).toObject();
    QVERIFY2(!dimensionless.isEmpty(), "dimensionless reference missing");
    hypervisor::SharedStudentAdvisor advisor;
    QString error;
    QVERIFY2(advisor.load(QStringLiteral(ORPI_MODELS_DIR "/shared_student_int8.orpi"),
                          QStringLiteral(ORPI_MODELS_DIR "/reference.json"), &error),
             qPrintable(error));

    const QJsonArray raw = dimensionless.value(QStringLiteral("raw_features")).toArray();
    QCOMPARE(raw.size(), 21);
    QMap<QString, hypervisor::WindowFeature> windows;
    const QStringList keys{QStringLiteral("5m"), QStringLiteral("1h"), QStringLiteral("24h")};
    for (int i = 0; i < 3; ++i) {
        hypervisor::WindowFeature window;
        const int base = i * 7;
        // 训练数据每窗口 7 项：n, mean, slope, z, lo, hi, last。
        window.n = static_cast<int>(raw[base].toDouble());
        window.mean = raw[base + 1].toDouble();
        window.slope = raw[base + 2].toDouble();
        window.z = raw[base + 3].toDouble();
        window.min = raw[base + 4].toDouble();
        window.max = raw[base + 5].toDouble();
        window.last = raw[base + 6].toDouble();
        windows.insert(keys[i], window);
    }
    const auto result = advisor.evaluate(windows);
    QVERIFY2(result.valid, qPrintable(result.error));
    const QVector<float> expected = jsonArrayToFloats(dimensionless.value(QStringLiteral("logits")).toArray());
    QCOMPARE(expected.size(), 3);
    for (int i = 0; i < 3; ++i) {
        QVERIFY2(std::fabs(result.logits[i] - expected[i]) < 0.05f,
                 qPrintable(QStringLiteral("dimensionless logit %1: %2 vs %3")
                                .arg(i).arg(result.logits[i]).arg(expected[i])));
    }
    QVERIFY(result.risk == QStringLiteral("watch"));
    QVERIFY(result.confidence > 0.9);
}

void SharedStudentModelTest::genericHeadMatchesFullModel()
{
    const QJsonObject reference = loadReference();
    SharedStudentModel model;
    QString error;
    QVERIFY2(model.load(QStringLiteral(ORPI_MODELS_DIR "/shared_student_int8.orpi"), &error),
             qPrintable(error));
    const QVector<float> features = jsonArrayToFloats(reference.value(QStringLiteral("features")).toArray());
    const QVector<float> full = model.predict(features);
    QCOMPARE(full.size(), 3);

    // 只替换最后一层：encoder 不变，head 与原来一致时必须逐值相同。
    QVERIFY2(model.loadHead(QStringLiteral(ORPI_MODELS_DIR "/head_generic.orpi"), &error),
             qPrintable(error));
    const QVector<float> swapped = model.predict(features);
    QCOMPARE(swapped.size(), 3);
    for (int i = 0; i < 3; ++i) QCOMPARE(swapped[i], full[i]);
}

void SharedStudentModelTest::rejectsBadFile()
{
    SharedStudentModel model;
    QString error;
    QVERIFY(!model.load(QStringLiteral("/nonexistent/model.orpi"), &error));
    QVERIFY(error.startsWith(QStringLiteral("MODEL_MISSING")));
    QVERIFY(!model.ready());
}

QTEST_GUILESS_MAIN(SharedStudentModelTest)
#include "shared_student_model_test.moc"
