#pragma once

#include "hypervisor/HypervisorTypes.h"

#include <QHash>
#include <QString>
#include <QVector>

namespace hypervisor {

// advice.req 的过滤条件（方案 §4.1）：record 限定指标前缀，window_ms 限定窗口。
struct AdviceFilter {
    qint64 windowMs = 0;
    QString recordPrefix;
};

class RuleEngine {
public:
    bool loadFile(const QString &path, QString *error = nullptr);
    bool loadJson(const QJsonObject &root, QString *error = nullptr);

    // 内置演示规则；文件加载失败时由 main 明确报错，不静默替换。
    static QJsonObject defaultRulesJson();

    QVector<AdviceItem> evaluate(const FeatureSnapshot &snapshot, int moduleId, qint64 nowMs,
                                 const QString &locale = QStringLiteral("zh"),
                                 bool updateCooldown = true, const AdviceFilter &filter = {});
    QVector<MetricPrediction> predict(const FeatureSnapshot &snapshot, int moduleId, qint64 nowMs,
                                      bool updateCooldown = false, const AdviceFilter &filter = {});

    int ruleCount() const { return rules_.size(); }
    QString disclaimer() const { return disclaimer_; }
    QString description() const { return description_; }

private:
    struct Rule {
        QString id;
        QString metric;
        qint64 windowMs = 300000;
        QString op;
        // 方案 §4.3「趋势判断（斜率 + 7 天基线 z）」：规则可以针对
        // last/slope/z/robust_z/mean/std 之一取值，默认 last（绝对阈值）。
        QString field = QStringLiteral("last");
        double threshold = 0.0;
        double thresholdHigh = 0.0;
        int minSamples = 3;
        // 方案 §4.3「连续 N 窗口」：命中需连续 N 个窗口，默认 1（不改变旧行为）。
        int consecutive = 1;
        QString risk;
        double confidence = 0.0;
        QString textZh;
        QString textEn;
        qint64 cooldownMs = 0;
    };

    static bool parseRule(const QJsonObject &object, Rule *rule, QString *error);
    static QString windowName(qint64 windowMs);
    static bool hit(const Rule &rule, const WindowFeature &feature);
    static double fieldValue(const Rule &rule, const WindowFeature &feature);
    static QString formatText(const QString &text, const Rule &rule, const WindowFeature &feature);
    QVector<QPair<Rule, WindowFeature>> matching(const FeatureSnapshot &snapshot, int moduleId,
                                                qint64 nowMs, bool useCooldown,
                                                const AdviceFilter &filter);

    struct Streak {
        qint64 windowMark = 0;
        int count = 0;
    };

    QVector<Rule> rules_;
    QString disclaimer_;
    QString description_;
    QHash<QString, qint64> cooldownUntil_;
    // 连续命中计数：key = userKey|moduleId|ruleId。
    QHash<QString, Streak> streaks_;
};

}  // namespace hypervisor
