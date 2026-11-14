#pragma once

#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QVector>

namespace hypervisor {

// 一条宿主推送的归一化记录。HyperVisor 不打开用户库，只消费这份输入。
struct RecordInput {
    QString record;
    int moduleId = 0;
    // 方案 §4.1 的 instance；兼容旧字段名 module_instance。
    QString moduleInstance;
    // 方案 §4.1 的 kind：sample / event / state，缺省 sample。
    QString kind = QStringLiteral("sample");
    // 方案 §4.1 的 schema_version：记录载荷版本，缺省 "1"。
    QString schemaVersion = QStringLiteral("1");
    qint64 tsMs = 0;
    QString source;
    QJsonObject payload;
};

// 单个特征窗口。slope 的单位是「值/小时」；z 以「近 7 天同时段基线」为参照
// （方案 §4.2，见下面 z 字段的注释）。
struct WindowFeature {
    int n = 0;
    double mean = 0.0;
    double slope = 0.0;
    // z 以“近 7 天同时段基线”为参照（方案 §4.2）；基线不足 3 个样本时为 0。
    double z = 0.0;
    // 方案 §4.3「稳健 z」：用基线 MAD（转 std 尺度）代替 std，
    // 抗离群点；基线 MAD 为 0 时保持 0，调用方回退到 z。
    double robustZ = 0.0;
    double min = 0.0;
    double max = 0.0;
    double last = 0.0;
    // 窗口内标准差（方案 §4.2 要求 n/mean/min/max/std/slope）。
    double std = 0.0;
    qint64 windowStartMs = 0;
    qint64 windowMs = 0;
};

struct MetricFeature {
    QString metric;
    int moduleId = 0;
    QString moduleInstance;
    // key: "5m" / "1h" / "24h"
    QMap<QString, WindowFeature> windows;
};

struct FeatureSnapshot {
    QString userKey;   // SHA-256(user_id)，不含明文
    QVector<MetricFeature> metrics;
    qint64 generatedAtMs = 0;
};

struct AdviceItem {
    QString text;
    QString risk;      // info / watch / alert
    double confidence = 0.0;
    QString metric;
    QString ruleId;    // 内部使用；advice.v1 不输出
};

// ONNX 后端将来只返回这个粒度；文案仍由本地模板生成。
struct MetricPrediction {
    QString metric;
    int moduleId = -1;
    QString ruleId;
    QString risk;
    double confidence = 0.0;
};

}  // namespace hypervisor
