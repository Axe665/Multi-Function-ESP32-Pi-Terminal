#include "hypervisor/SharedStudentModel.h"

#include <QFile>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace hypervisor {

namespace {
constexpr char kMagic[8] = {'O', 'R', 'P', 'I', 'M', 'L', 'P', '1'};

template <typename T>
bool readValue(QFile &file, T *out)
{
    return file.read(reinterpret_cast<char *>(out), sizeof(T)) == sizeof(T);
}

float dequantizeWork(int32_t acc, float inputScale, const SharedStudentModel::Layer &layer)
{
    return static_cast<float>(acc) * inputScale * layer.weightScale;
}
}  // namespace

bool SharedStudentModel::load(const QString &path, QString *error)
{
    layers_.clear();
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("MODEL_MISSING: %1").arg(path);
        return false;
    }
    char magic[8] = {};
    if (file.read(magic, sizeof(magic)) != sizeof(magic) || std::memcmp(magic, kMagic, sizeof(magic)) != 0) {
        if (error) *error = QStringLiteral("MODEL_BAD_MAGIC");
        return false;
    }
    uint32_t count = 0;
    if (!readValue(file, &count) || count == 0 || count > 16) {
        if (error) *error = QStringLiteral("MODEL_BAD_LAYERS");
        return false;
    }
    std::vector<Layer> layers;
    layers.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        Layer layer;
        uint32_t rows = 0;
        uint32_t cols = 0;
        uint8_t relu = 0;
        int32_t zeroPoint = 0;
        if (!readValue(file, &rows) || !readValue(file, &cols) || !readValue(file, &relu)
            || !readValue(file, &layer.weightScale) || !readValue(file, &zeroPoint)) {
            if (error) *error = QStringLiteral("MODEL_TRUNCATED");
            return false;
        }
        if (rows == 0 || cols == 0 || rows > 65536 || cols > 65536) {
            if (error) *error = QStringLiteral("MODEL_BAD_SHAPE");
            return false;
        }
        layer.rows = static_cast<int>(rows);
        layer.cols = static_cast<int>(cols);
        layer.relu = relu != 0;
        layer.weightZeroPoint = zeroPoint;
        layer.weights.resize(static_cast<size_t>(rows) * cols);
        layer.bias.resize(rows);
        const qint64 weightBytes = static_cast<qint64>(rows) * cols;
        if (file.read(reinterpret_cast<char *>(layer.weights.data()), weightBytes) != weightBytes) {
            if (error) *error = QStringLiteral("MODEL_TRUNCATED");
            return false;
        }
        const qint64 biasBytes = static_cast<qint64>(rows) * static_cast<qint64>(sizeof(float));
        if (file.read(reinterpret_cast<char *>(layer.bias.data()), biasBytes) != biasBytes) {
            if (error) *error = QStringLiteral("MODEL_TRUNCATED");
            return false;
        }
        layers.push_back(std::move(layer));
    }
    layers_ = std::move(layers);
    return true;
}

bool SharedStudentModel::loadHead(const QString &path, QString *error)
{
    if (layers_.size() < 2) {
        if (error) *error = QStringLiteral("MODEL_ENCODER_MISSING");
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("HEAD_MISSING: %1").arg(path);
        return false;
    }
    char magic[8] = {};
    if (file.read(magic, sizeof(magic)) != sizeof(magic) || std::memcmp(magic, kMagic, sizeof(magic)) != 0) {
        if (error) *error = QStringLiteral("HEAD_BAD_MAGIC");
        return false;
    }
    uint32_t count = 0;
    if (!readValue(file, &count) || count != 1) {
        if (error) *error = QStringLiteral("HEAD_BAD_LAYERS");
        return false;
    }
    Layer layer;
    uint32_t rows = 0;
    uint32_t cols = 0;
    uint8_t relu = 0;
    int32_t zeroPoint = 0;
    if (!readValue(file, &rows) || !readValue(file, &cols) || !readValue(file, &relu)
        || !readValue(file, &layer.weightScale) || !readValue(file, &zeroPoint)) {
        if (error) *error = QStringLiteral("HEAD_TRUNCATED");
        return false;
    }
    if (rows != 3 || cols != static_cast<uint32_t>(layers_.back().cols)) {
        if (error) *error = QStringLiteral("HEAD_SHAPE_MISMATCH");
        return false;
    }
    layer.rows = static_cast<int>(rows);
    layer.cols = static_cast<int>(cols);
    layer.relu = relu != 0;
    layer.weightZeroPoint = zeroPoint;
    layer.weights.resize(static_cast<size_t>(rows) * cols);
    layer.bias.resize(rows);
    const qint64 weightBytes = static_cast<qint64>(rows) * cols;
    const qint64 biasBytes = static_cast<qint64>(rows) * static_cast<qint64>(sizeof(float));
    if (file.read(reinterpret_cast<char *>(layer.weights.data()), weightBytes) != weightBytes
        || file.read(reinterpret_cast<char *>(layer.bias.data()), biasBytes) != biasBytes) {
        if (error) *error = QStringLiteral("HEAD_TRUNCATED");
        return false;
    }
    layers_.back() = std::move(layer);
    return true;
}

int SharedStudentModel::inputSize() const
{
    return layers_.empty() ? 0 : layers_.front().cols;
}

int SharedStudentModel::outputSize() const
{
    return layers_.empty() ? 0 : layers_.back().rows;
}

QVector<float> SharedStudentModel::predictHidden(const QVector<float> &features) const
{
    if (layers_.size() < 2 || features.size() != inputSize()) return {};
    std::vector<float> current(features.begin(), features.end());
    for (size_t index = 0; index + 1 < layers_.size(); ++index) {
        const Layer &layer = layers_[index];
        if (static_cast<int>(current.size()) != layer.cols) return {};
        const auto [minIt, maxIt] = std::minmax_element(current.begin(), current.end());
        const float inputScale = (*maxIt - *minIt) / 255.0f;
        const float effectiveScale = inputScale > 0.0f ? inputScale : 1.0f;
        int inputZeroPoint = static_cast<int>(std::lround(-(*minIt) / effectiveScale));
        inputZeroPoint = std::clamp(inputZeroPoint, 0, 255);
        std::vector<int> quantized(current.size());
        for (size_t i = 0; i < current.size(); ++i) {
            int value = static_cast<int>(std::lround(current[i] / effectiveScale)) + inputZeroPoint;
            quantized[i] = std::clamp(value, 0, 255);
        }
        std::vector<float> next(static_cast<size_t>(layer.rows));
        for (int row = 0; row < layer.rows; ++row) {
            int32_t acc = 0;
            const int8_t *weights = layer.weights.data() + static_cast<size_t>(row) * layer.cols;
            for (int col = 0; col < layer.cols; ++col)
                acc += (quantized[static_cast<size_t>(col)] - inputZeroPoint)
                       * (static_cast<int>(weights[col]) - layer.weightZeroPoint);
            float value = dequantizeWork(acc, effectiveScale, layer) + layer.bias[static_cast<size_t>(row)];
            if (layer.relu && value < 0.0f) value = 0.0f;
            next[static_cast<size_t>(row)] = value;
        }
        current = std::move(next);
    }
    return QVector<float>(current.begin(), current.end());
}

QVector<float> SharedStudentModel::predictHead(const QVector<float> &hidden) const
{
    if (layers_.empty()) return {};
    const Layer &layer = layers_.back();
    if (static_cast<int>(hidden.size()) != layer.cols) return {};
    const auto [minIt, maxIt] = std::minmax_element(hidden.begin(), hidden.end());
    const float inputScale = (*maxIt - *minIt) / 255.0f;
    const float effectiveScale = inputScale > 0.0f ? inputScale : 1.0f;
    int inputZeroPoint = static_cast<int>(std::lround(-(*minIt) / effectiveScale));
    inputZeroPoint = std::clamp(inputZeroPoint, 0, 255);
    std::vector<float> logits(static_cast<size_t>(layer.rows));
    for (int row = 0; row < layer.rows; ++row) {
        int32_t acc = 0;
        const int8_t *weights = layer.weights.data() + static_cast<size_t>(row) * layer.cols;
        for (int col = 0; col < layer.cols; ++col)
            acc += (std::clamp(static_cast<int>(std::lround(hidden[static_cast<size_t>(col)] / effectiveScale))
                                   + inputZeroPoint, 0, 255) - inputZeroPoint)
                   * (static_cast<int>(weights[col]) - layer.weightZeroPoint);
        logits[static_cast<size_t>(row)] = dequantizeWork(acc, effectiveScale, layer)
                                           + layer.bias[static_cast<size_t>(row)];
    }
    return QVector<float>(logits.begin(), logits.end());
}

QVector<float> SharedStudentModel::predict(const QVector<float> &features) const
{
    const QVector<float> hidden = predictHidden(features);
    if (hidden.isEmpty()) return {};
    return predictHead(hidden);
}

}  // namespace hypervisor
