#pragma once

#include <QString>
#include <QVector>

#include <cstdint>
#include <vector>

namespace hypervisor {

// 方案 §4.3 / docs 61：算法层之后的单一 shared student（21 → 6144 → 3072 → 3）。
// 端侧只加载 INT8 权重（19 MB，满足 Pi 3B 50 MB 上限），推理是纯 CPU int8
// MatMulInteger + per-tensor scale，与 ONNX Runtime 的量化算子逐值对齐。
class SharedStudentModel {
public:
    struct Layer {
        int rows = 0;   // out
        int cols = 0;   // in
        bool relu = false;
        float weightScale = 1.0f;
        int weightZeroPoint = 0;
        std::vector<int8_t> weights;  // [rows][cols]
        std::vector<float> bias;      // [rows]
    };

    bool load(const QString &path, QString *error = nullptr);
    // docs 60：共享 encoder + per-metric head。head 是单层 .orpi（3×3072），
    // 只替换最后一层；encoder 仍来自 load()。
    bool loadHead(const QString &path, QString *error = nullptr);
    bool ready() const { return !layers_.empty(); }
    int inputSize() const;
    int outputSize() const;

    // features 必须是 inputSize() 维；返回 logits（info/watch/alert 顺序）。
    QVector<float> predict(const QVector<float> &features) const;
    // 方案 docs 60：共享 encoder + per-metric head。
    // 返回最后一层之前的隐层（3072 维），供 head 使用。
    QVector<float> predictHidden(const QVector<float> &features) const;
    // 只用最后一层（head）算 logits；输入必须是 predictHidden 的输出。
    QVector<float> predictHead(const QVector<float> &hidden) const;

private:
    std::vector<Layer> layers_;
};

}  // namespace hypervisor
