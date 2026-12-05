#pragma once

#include "hypervisor/FeatureStore.h"
#include "hypervisor/HypervisorTypes.h"
#include "hypervisor/SharedStudentModel.h"

#include <QMap>
#include <QString>
#include <QVector>

namespace hypervisor {

// 方案 §4.3 / docs 61：Algorithm Layer 的 21 维 dimensionless_v1 特征 +
// shared student 推理。模型只输出 risk/confidence，不生成文本。
class SharedStudentAdvisor {
public:
    struct Result {
        bool valid = false;
        QString risk;        // info / watch / alert
        double confidence = 0.0;
        QVector<float> logits;
        QString error;
    };

    bool load(const QString &modelPath, const QString &metaPath, QString *error = nullptr);
    // docs 60：per-metric head 只替换最后一层；encoder 与 meta 不变。
    bool loadHead(const QString &headPath, QString *error = nullptr);
    bool ready() const { return model_.ready() && mean_.size() == 21; }

    // windows 用 "5m"/"1h"/"24h" 作 key；缺窗口时用零特征，不让整条建议失败。
    Result evaluate(const QMap<QString, WindowFeature> &windows) const;

    // 供单测：raw 21 维 -> dimensionless -> 归一化。
    static QVector<float> dimensionless(const QMap<QString, WindowFeature> &windows);
    QVector<float> normalize(const QVector<float> &features) const;

private:
    SharedStudentModel model_;
    QVector<float> mean_;
    QVector<float> std_;
};

}  // namespace hypervisor
