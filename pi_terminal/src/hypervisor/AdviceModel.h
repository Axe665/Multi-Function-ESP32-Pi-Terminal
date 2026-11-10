#pragma once

#include "hypervisor/HypervisorTypes.h"

#include <QVector>

namespace hypervisor {

class RuleEngine;

// ONNX 接入点：模型只输出 per-metric risk/confidence，不生成自由文本。
// 后续 OnnxAdviceModel 实现本接口；规则层仍可作为 fallback。
class IAdviceModel {
public:
    virtual ~IAdviceModel() = default;
    virtual QVector<MetricPrediction> infer(const FeatureSnapshot &snapshot) = 0;
};

// skeleton 的默认实现：把 RuleEngine 的命中结果投影成预测。
class RuleAdviceModel final : public IAdviceModel {
public:
    explicit RuleAdviceModel(RuleEngine *rules = nullptr);
    QVector<MetricPrediction> infer(const FeatureSnapshot &snapshot) override;

private:
    RuleEngine *rules_ = nullptr;
};

}  // namespace hypervisor
