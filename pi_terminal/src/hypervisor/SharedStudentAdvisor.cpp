#include "hypervisor/SharedStudentAdvisor.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cmath>

namespace hypervisor {

namespace {
double clampd(double value, double low, double high)
{
    return std::max(low, std::min(high, value));
}

// 与模型仓 training/train_shared_student_large.py 的 generic_features 逐行一致。
void appendDimensionless(const WindowFeature &window, QVector<float> *out)
{
    const double n = std::max(0.0, static_cast<double>(window.n));
    const double mean = window.mean;
    const double scale = std::fabs(mean) + 1e-6;
    out->append(static_cast<float>(std::log1p(n) / 6.0));
    out->append(static_cast<float>(clampd(window.z, -3.0, 3.0) / 3.0));
    out->append(static_cast<float>(clampd(window.slope * 3600.0 / scale, -5.0, 5.0)));
    out->append(static_cast<float>(clampd((window.max - window.min) / scale, 0.0, 10.0)));
    out->append(static_cast<float>(clampd(window.last / scale, -10.0, 10.0)));
    out->append(static_cast<float>(clampd((window.max - window.min) / (std::fabs(mean) + std::sqrt(scale)),
                                         0.0, 10.0)));
    out->append(static_cast<float>(clampd(n / 300.0, 0.0, 1.0)));
}
}  // namespace

bool SharedStudentAdvisor::load(const QString &modelPath, const QString &metaPath, QString *error)
{
    mean_.clear();
    std_.clear();
    if (!model_.load(modelPath, error)) return false;
    QFile file(metaPath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("META_MISSING: %1").arg(metaPath);
        return false;
    }
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    const QJsonObject normalization = root.value(QStringLiteral("normalization")).toObject();
    for (const QJsonValue &value : normalization.value(QStringLiteral("mean")).toArray())
        mean_.append(static_cast<float>(value.toDouble()));
    for (const QJsonValue &value : normalization.value(QStringLiteral("std")).toArray())
        std_.append(static_cast<float>(value.toDouble()));
    if (mean_.size() != 21 || std_.size() != 21) {
        mean_.clear();
        std_.clear();
        if (error) *error = QStringLiteral("META_BAD_NORMALIZATION");
        return false;
    }
    return true;
}

bool SharedStudentAdvisor::loadHead(const QString &headPath, QString *error)
{
    return model_.loadHead(headPath, error);
}

QVector<float> SharedStudentAdvisor::dimensionless(const QMap<QString, WindowFeature> &windows)
{
    QVector<float> out;
    out.reserve(21);
    appendDimensionless(windows.value(QStringLiteral("5m")), &out);
    appendDimensionless(windows.value(QStringLiteral("1h")), &out);
    appendDimensionless(windows.value(QStringLiteral("24h")), &out);
    return out;
}

QVector<float> SharedStudentAdvisor::normalize(const QVector<float> &features) const
{
    if (features.size() != mean_.size()) return {};
    QVector<float> out;
    out.reserve(features.size());
    for (int i = 0; i < features.size(); ++i) {
        const float denominator = std_[i] > 1e-6f ? std_[i] : 1.0f;
        out.append((features[i] - mean_[i]) / denominator);
    }
    return out;
}

SharedStudentAdvisor::Result SharedStudentAdvisor::evaluate(
    const QMap<QString, WindowFeature> &windows) const
{
    Result result;
    if (!ready()) {
        result.error = QStringLiteral("MODEL_UNAVAILABLE");
        return result;
    }
    const QVector<float> normalized = normalize(dimensionless(windows));
    if (normalized.size() != 21) {
        result.error = QStringLiteral("FEATURE_DIMENSION_MISMATCH");
        return result;
    }
    const QVector<float> logits = model_.predict(normalized);
    if (logits.size() != 3) {
        result.error = QStringLiteral("MODEL_OUTPUT_MISMATCH");
        return result;
    }
    // softmax：模型只给风险等级与置信度，不生成自由文本。
    const float maxLogit = *std::max_element(logits.begin(), logits.end());
    double sum = 0.0;
    QVector<double> probabilities(3, 0.0);
    for (int i = 0; i < 3; ++i) {
        probabilities[i] = std::exp(static_cast<double>(logits[i] - maxLogit));
        sum += probabilities[i];
    }
    int best = 0;
    for (int i = 1; i < 3; ++i) {
        if (probabilities[i] > probabilities[best]) best = i;
    }
    static const char *const kClasses[] = {"info", "watch", "alert"};
    result.valid = true;
    result.logits = logits;
    result.risk = QString::fromLatin1(kClasses[best]);
    result.confidence = sum > 0.0 ? probabilities[best] / sum : 0.0;
    return result;
}

}  // namespace hypervisor
