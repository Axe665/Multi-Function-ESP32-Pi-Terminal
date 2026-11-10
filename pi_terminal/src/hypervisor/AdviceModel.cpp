#include "hypervisor/AdviceModel.h"

#include "hypervisor/RuleEngine.h"

namespace hypervisor {

RuleAdviceModel::RuleAdviceModel(RuleEngine *rules) : rules_(rules) {}

QVector<MetricPrediction> RuleAdviceModel::infer(const FeatureSnapshot &snapshot)
{
    if (!rules_) return {};
    // advise 是查询，不消耗 cooldown；record 路径由 HypervisorEngine 直接 evaluate。
    return rules_->predict(snapshot, 0, snapshot.generatedAtMs, false);
}

}  // namespace hypervisor
