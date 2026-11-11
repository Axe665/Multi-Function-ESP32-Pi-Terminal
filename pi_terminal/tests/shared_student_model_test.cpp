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
