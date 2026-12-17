#include "hypervisor/RuleEngine.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <cmath>
#include <QRegularExpression>
#include <QSet>
#include <QPair>
#include <QtMath>
#include <algorithm>

namespace hypervisor {

namespace {
const QString kRuleSchema = QStringLiteral("orpi.hv.rules.v1");

bool riskValid(const QString &risk)
{
    return risk == QLatin1String("info") || risk == QLatin1String("watch")
        || risk == QLatin1String("alert");
}

bool opValid(const QString &op)
{
    return op == QLatin1String("gt") || op == QLatin1String("gte")
        || op == QLatin1String("lt") || op == QLatin1String("lte")
        || op == QLatin1String("range") || op == QLatin1String("outside");
}
}  // namespace

bool RuleEngine::loadFile(const QString &path, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("cannot open rules file: %1").arg(path);
        return false;
    }
    QJsonParseError parse{};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject()) {
        if (error) *error = QStringLiteral("invalid rules JSON: %1").arg(parse.errorString());
        return false;
    }
    return loadJson(document.object(), error);
}

bool RuleEngine::parseRule(const QJsonObject &object, Rule *rule, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    if (!rule) return false;
    Rule parsed;
    parsed.id = object.value(QStringLiteral("id")).toString().trimmed();
    parsed.metric = object.value(QStringLiteral("metric")).toString().trimmed();
    if (parsed.id.isEmpty() || parsed.id.size() > 64) return fail(QStringLiteral("rule id invalid"));
    static const QRegularExpression metricRe(QStringLiteral("^[a-z][a-z0-9_]*(\\.[a-z][a-z0-9_]*)+$"));
    if (!metricRe.match(parsed.metric).hasMatch() || parsed.metric.size() > 128)
        return fail(QStringLiteral("rule metric invalid: %1").arg(parsed.id));
    parsed.windowMs = object.value(QStringLiteral("window_ms")).toInteger(300000);
    if (windowName(parsed.windowMs).isEmpty())
        return fail(QStringLiteral("unsupported window_ms in %1").arg(parsed.id));
    parsed.op = object.value(QStringLiteral("op")).toString();
    if (!opValid(parsed.op)) return fail(QStringLiteral("unsupported op in %1").arg(parsed.id));
    parsed.threshold = object.value(QStringLiteral("threshold")).toDouble();
    parsed.thresholdHigh = object.value(QStringLiteral("threshold_high")).toDouble(0.0);
    if (parsed.op == QLatin1String("range") || parsed.op == QLatin1String("outside")) {
        if (!object.contains(QStringLiteral("threshold_high")) || parsed.thresholdHigh <= parsed.threshold)
            return fail(QStringLiteral("threshold_high must be greater in %1").arg(parsed.id));
    }
    parsed.minSamples = object.value(QStringLiteral("min_samples")).toInt(3);
    if (parsed.minSamples < 1 || parsed.minSamples > 10000)
        return fail(QStringLiteral("min_samples invalid in %1").arg(parsed.id));
    // 方案 §4.3：规则可以针对趋势（slope）或偏离度（z / robust_z）判断。
    parsed.field = object.value(QStringLiteral("field")).toString(QStringLiteral("last"));
    static const QStringList kFields{QStringLiteral("last"), QStringLiteral("slope"),
                                     QStringLiteral("z"), QStringLiteral("robust_z"),
                                     QStringLiteral("mean"), QStringLiteral("std")};
    if (!kFields.contains(parsed.field))
        return fail(QStringLiteral("unsupported field in %1").arg(parsed.id));
    parsed.consecutive = object.value(QStringLiteral("consecutive")).toInt(1);
    if (parsed.consecutive < 1 || parsed.consecutive > 10)
        return fail(QStringLiteral("consecutive must be 1..10 in %1").arg(parsed.id));
    parsed.risk = object.value(QStringLiteral("risk")).toString();
    if (!riskValid(parsed.risk)) return fail(QStringLiteral("risk invalid in %1").arg(parsed.id));
    parsed.confidence = object.value(QStringLiteral("confidence")).toDouble(-1.0);
    if (parsed.confidence < 0.0 || parsed.confidence > 1.0)
        return fail(QStringLiteral("confidence invalid in %1").arg(parsed.id));
    const QJsonObject text = object.value(QStringLiteral("text")).toObject();
    parsed.textZh = text.value(QStringLiteral("zh")).toString().trimmed();
    parsed.textEn = text.value(QStringLiteral("en")).toString().trimmed();
    if (parsed.textZh.isEmpty() || parsed.textEn.isEmpty())
        return fail(QStringLiteral("text.zh/text.en required in %1").arg(parsed.id));
    if (parsed.textZh.size() > 500 || parsed.textEn.size() > 500)
        return fail(QStringLiteral("text too long in %1").arg(parsed.id));
    parsed.cooldownMs = object.value(QStringLiteral("cooldown_ms")).toInteger(0);
    if (parsed.cooldownMs < 0 || parsed.cooldownMs > 7LL * 24 * 60 * 60 * 1000)
        return fail(QStringLiteral("cooldown_ms invalid in %1").arg(parsed.id));
    *rule = parsed;
    return true;
}

bool RuleEngine::loadJson(const QJsonObject &root, QString *error)
{
    if (error) error->clear();
    if (root.value(QStringLiteral("schema")).toString() != kRuleSchema) {
        if (error) *error = QStringLiteral("rules schema must be %1").arg(kRuleSchema);
        return false;
    }
    const QJsonValue rulesValue = root.value(QStringLiteral("rules"));
    if (!rulesValue.isArray() || rulesValue.toArray().isEmpty()) {
        if (error) *error = QStringLiteral("rules must be a non-empty array");
        return false;
    }
    QVector<Rule> parsed;
    QSet<QString> ids;
    for (const QJsonValue &value : rulesValue.toArray()) {
        if (!value.isObject()) {
            if (error) *error = QStringLiteral("rule must be an object");
            return false;
        }
        Rule rule;
        if (!parseRule(value.toObject(), &rule, error)) return false;
        if (ids.contains(rule.id)) {
            if (error) *error = QStringLiteral("duplicate rule id: %1").arg(rule.id);
            return false;
        }
        ids.insert(rule.id);
        parsed.append(rule);
    }
    rules_ = parsed;
    disclaimer_ = root.value(QStringLiteral("disclaimer")).toString().trimmed();
    description_ = root.value(QStringLiteral("description")).toString().trimmed();
    cooldownUntil_.clear();
    return true;
}

QString RuleEngine::windowName(qint64 windowMs)
{
    if (windowMs == 5LL * 60 * 1000) return QStringLiteral("5m");
    if (windowMs == 60LL * 60 * 1000) return QStringLiteral("1h");
    if (windowMs == 24LL * 60 * 60 * 1000) return QStringLiteral("24h");
    return {};
}

double RuleEngine::fieldValue(const Rule &rule, const WindowFeature &feature)
{
    if (rule.field == QLatin1String("slope")) return feature.slope;
    if (rule.field == QLatin1String("z")) return feature.z;
    if (rule.field == QLatin1String("robust_z")) return feature.robustZ;
    if (rule.field == QLatin1String("mean")) return feature.mean;
    if (rule.field == QLatin1String("std")) return feature.std;
    return feature.last;
}

bool RuleEngine::hit(const Rule &rule, const WindowFeature &feature)
{
    if (feature.n < rule.minSamples) return false;
    const double value = fieldValue(rule, feature);
    if (rule.op == QLatin1String("gt")) return value > rule.threshold;
    if (rule.op == QLatin1String("gte")) return value >= rule.threshold;
    if (rule.op == QLatin1String("lt")) return value < rule.threshold;
    if (rule.op == QLatin1String("lte")) return value <= rule.threshold;
    if (rule.op == QLatin1String("range"))
        return value >= rule.threshold && value < rule.thresholdHigh;
    if (rule.op == QLatin1String("outside"))
        return value < rule.threshold || value >= rule.thresholdHigh;
    return false;
}

QString RuleEngine::formatText(const QString &text, const Rule &rule, const WindowFeature &feature)
{
    QString out = text;
    out.replace(QStringLiteral("{value}"), QString::number(fieldValue(rule, feature), 'f', 2));
    out.replace(QStringLiteral("{metric}"), rule.metric);
    out.replace(QStringLiteral("{n}"), QString::number(feature.n));
    return out;
}

QVector<QPair<RuleEngine::Rule, WindowFeature>> RuleEngine::matching(
    const FeatureSnapshot &snapshot, int moduleId, qint64 nowMs, bool useCooldown,
    const AdviceFilter &filter)
{
    QVector<QPair<Rule, WindowFeature>> hits;
    // 方案 §4.5 示例给的是 7 天窗口，但规则只定义 5m/1h/24h。
    // 窗口不在三档之内时按「参考窗口」处理：不按窗口收窄，返回所有窗口的规则。
    const bool narrowByWindow = filter.windowMs > 0 && !windowName(filter.windowMs).isEmpty();
    for (const Rule &rule : rules_) {
        if (narrowByWindow && rule.windowMs != filter.windowMs) continue;
        if (!filter.recordPrefix.isEmpty()) {
            if (rule.metric != filter.recordPrefix
                && !rule.metric.startsWith(filter.recordPrefix + QLatin1Char('.')))
                continue;
        }
        const QString window = windowName(rule.windowMs);
        for (const MetricFeature &metric : snapshot.metrics) {
            if (metric.metric != rule.metric) continue;
            if (moduleId > 0 && metric.moduleId != moduleId) continue;
            const auto it = metric.windows.constFind(window);
            if (it == metric.windows.constEnd()) continue;
            if (!hit(rule, it.value())) continue;
            const QString key = snapshot.userKey + QLatin1Char('|') + QString::number(metric.moduleId)
                + QLatin1Char('|') + rule.id;
            if (useCooldown && cooldownUntil_.value(key, 0) > nowMs) continue;
            hits.append(qMakePair(rule, it.value()));
        }
    }
    return hits;
}

QVector<AdviceItem> RuleEngine::evaluate(const FeatureSnapshot &snapshot, int moduleId, qint64 nowMs,
                                         const QString &locale, bool updateCooldown,
                                         const AdviceFilter &filter)
{
    QVector<AdviceItem> out;
    const auto hits = matching(snapshot, moduleId, nowMs, updateCooldown, filter);

    // 方案 §4.3「稳健异常：连续 N 窗口」：先按窗口推进连续计数，再决定是否出建议。
    // 同一窗口内 record 路径可能多次 evaluate，用 windowMark 保证只计一次。
    QSet<QString> hitRuleKeys;
    for (const auto &pair : hits) {
        const QString key = snapshot.userKey + QLatin1Char('|') + QString::number(moduleId)
            + QLatin1Char('|') + pair.first.id;
        hitRuleKeys.insert(key);
        Streak &streak = streaks_[key];
        const qint64 mark = pair.second.windowStartMs > 0
            ? pair.second.windowStartMs
            : nowMs / qMax<qint64>(1, pair.first.windowMs);
        if (streak.windowMark != mark) {
            streak.windowMark = mark;
            ++streak.count;
        }
    }
    for (const auto &pair : hits) {
        const Rule &rule = pair.first;
        const WindowFeature &feature = pair.second;
        const QString streakKey = snapshot.userKey + QLatin1Char('|') + QString::number(moduleId)
            + QLatin1Char('|') + rule.id;
        if (streaks_.value(streakKey).count < rule.consecutive) continue;
        AdviceItem item;
        // 两种语言都按同一份特征格式化：text 按会话 locale 选，textEn 供开发者页
        // （全英文）直接展示；占位符两边都已经替换掉。
        const QString zhText = formatText(rule.textZh, rule, feature);
        const QString enText = formatText(rule.textEn, rule, feature);
        item.text = locale.startsWith(QLatin1String("en"), Qt::CaseInsensitive) ? enText : zhText;
        item.textEn = enText;
        if (!disclaimer_.isEmpty() && !item.text.contains(disclaimer_))
            item.text += QLatin1Char('\n') + disclaimer_;
        if (item.text.size() > 500) item.text = item.text.left(500);
        item.risk = rule.risk;
        item.confidence = rule.confidence;
        item.metric = rule.metric;
        item.ruleId = rule.id;
        out.append(item);
        if (updateCooldown && rule.cooldownMs > 0) {
            const QString key = snapshot.userKey + QLatin1Char('|') + QString::number(moduleId)
                + QLatin1Char('|') + rule.id;
            cooldownUntil_.insert(key, nowMs + rule.cooldownMs);
        }
        if (out.size() >= 32) break;
    }
    // 方案 §4.3：异常检测 = 稳健 z（基线 std 近似 MAD）+ 连续 N 窗口。
    // 规则表只覆盖绝对阈值，异常要单独用偏离度判断。
    //
    // 原实现直接遍历全部 metrics：既不遵守 advice.req 的 filter（record 前缀、
    // window），也不看冷却，还不要求连续窗口 —— 单点抖动就产出 alert 并写进
    // 365 天保留的 advice 表（历史页刷屏），且按 record 过滤的请求会返回别的
    // record 的异常项。
    const qint64 anomalyWindowMs = filter.windowMs > 0 ? filter.windowMs : 300000LL;
    QString anomalyWindow = RuleEngine::windowName(anomalyWindowMs);
    if (anomalyWindow.isEmpty()) anomalyWindow = QStringLiteral("5m");
    const qint64 anomalyWindowSlot = nowMs / qMax<qint64>(1, anomalyWindowMs);
    for (const MetricFeature &metric : snapshot.metrics) {
        if (moduleId > 0 && metric.moduleId != moduleId) continue;
        if (!filter.recordPrefix.isEmpty() && !metric.metric.startsWith(filter.recordPrefix))
            continue;
        const auto it = metric.windows.constFind(anomalyWindow);
        if (it == metric.windows.constEnd()) continue;
        const WindowFeature &feature = it.value();
        // 方案 §4.3：优先用稳健 z（MAD）；基线 MAD 为 0 时回退到普通 z。
        const double deviation = std::fabs(feature.robustZ) > 1e-9 ? feature.robustZ : feature.z;
        const QString anomalyKey =
            QStringLiteral("%1|%2|anomaly.z").arg(metric.moduleId).arg(metric.metric);
        // 本轮评估过的异常指标必须进活跃集合：函数末尾的清理只保留「本轮命中过」
        // 的 streak，少了这一句，异常 streak 会在下一次评估开始前被清空，连续 N
        // 窗口永远停在 1，§4.3 的「连续 2 个窗口才告警」永不触发。
        hitRuleKeys.insert(anomalyKey);
        if (feature.n < 3 || std::fabs(deviation) < 3.0) {
            // 偏离回落就清零，避免「历史上抖过一次」永久累计。
            if (updateCooldown) streaks_.remove(anomalyKey);
            continue;
        }
        // 连续窗口计数：同一窗口内重复评估不重复计数。
        Streak &streak = streaks_[anomalyKey];
        if (streak.windowMark != anomalyWindowSlot) {
            streak.windowMark = anomalyWindowSlot;
            ++streak.count;
        }
        // 连续 2 个窗口都超阈值才算异常（方案 §4.3「连续 N 窗口」，默认 N=2）。
        if (streak.count < 2) continue;
        if (updateCooldown && nowMs < cooldownUntil_.value(anomalyKey, 0)) continue;
        AdviceItem item;
        const QString enText = QStringLiteral("%1 deviates %.1fσ from the 7-day baseline; recheck and watch the trend.")
                                   .arg(metric.metric).arg(deviation);
        item.text = locale == QLatin1String("en")
            ? enText
            : QStringLiteral("%1 相对 7 天基线偏离 %2σ，建议复测并关注趋势。")
                  .arg(metric.metric).arg(deviation, 0, 'f', 1);
        item.textEn = enText;
        if (!disclaimer_.isEmpty() && !item.text.contains(disclaimer_))
            item.text += QLatin1Char('\n') + disclaimer_;
        item.risk = QStringLiteral("alert");
        item.confidence = 0.7;
        item.metric = metric.metric;
        item.ruleId = QStringLiteral("anomaly.z");
        out.append(item);
        if (updateCooldown) cooldownUntil_.insert(anomalyKey, nowMs + 30LL * 60 * 1000);
        if (out.size() >= 32) break;
    }
    // 本轮没命中的计数清零：连续必须是「连续命中」，中间断一次就重来。
    // 放在所有评估（普通规则 + 异常检测）之后，否则异常 streak 会在计数之前被清掉。
    for (auto it = streaks_.begin(); it != streaks_.end();) {
        if (!hitRuleKeys.contains(it.key())) it = streaks_.erase(it);
        else ++it;
    }
    return out;
}

QJsonObject RuleEngine::defaultRulesJson()
{
    const auto text = [](const QString &zh, const QString &en) {
        return QJsonObject{{QStringLiteral("zh"), zh}, {QStringLiteral("en"), en}};
    };
    QJsonArray rules;
    // minSamples 默认 3：连续测量类指标（血压）单点抖动不该出建议。
    // 但累计计数类指标（护栏 changes）本身就是「这段时间发生了多少次」，
    // 1 条样本就有意义——否则用户刚打开页面点「生成建议」永远拿不到建议。
    const auto add = [&rules, &text](const QString &id, const QString &metric, const QString &op,
                                     double threshold, double high, const QString &risk,
                                     double confidence, const QString &zh, const QString &en,
                                     int minSamples = 3, qint64 windowMs = 300000) {
        QJsonObject rule{{QStringLiteral("id"), id},
                         {QStringLiteral("metric"), metric},
                         {QStringLiteral("window_ms"), windowMs},
                         {QStringLiteral("op"), op},
                         {QStringLiteral("threshold"), threshold},
                         {QStringLiteral("min_samples"), minSamples},
                         {QStringLiteral("risk"), risk},
                         {QStringLiteral("confidence"), confidence},
                         {QStringLiteral("text"), text(zh, en)},
                         {QStringLiteral("cooldown_ms"), 600000}};
        if (op == QLatin1String("range") || op == QLatin1String("outside"))
            rule.insert(QStringLiteral("threshold_high"), high);
        rules.append(rule);
    };
    add(QStringLiteral("bp-systolic-watch"), QStringLiteral("measurement.blood_pressure.systolic"),
        QStringLiteral("range"), 140.0, 180.0, QStringLiteral("watch"), 0.60,
        QStringLiteral("收缩压偏高。请静坐后复测；本建议仅供参考，不构成诊断。"),
        QStringLiteral("Systolic pressure is elevated. Rest and measure again; this is not a diagnosis."));
    add(QStringLiteral("bp-systolic-alert"), QStringLiteral("measurement.blood_pressure.systolic"),
        QStringLiteral("gte"), 180.0, 0.0, QStringLiteral("alert"), 0.85,
        QStringLiteral("收缩压明显偏高。若伴随不适请及时就医；本建议不构成诊断。"),
        QStringLiteral("Systolic pressure is markedly high. Seek care if unwell; this is not a diagnosis."));
    add(QStringLiteral("bp-diastolic-watch"), QStringLiteral("measurement.blood_pressure.diastolic"),
        QStringLiteral("range"), 90.0, 120.0, QStringLiteral("watch"), 0.60,
        QStringLiteral("舒张压偏高。请静坐后复测；本建议仅供参考，不构成诊断。"),
        QStringLiteral("Diastolic pressure is elevated. Rest and measure again; this is not a diagnosis."));
    add(QStringLiteral("bp-diastolic-alert"), QStringLiteral("measurement.blood_pressure.diastolic"),
        QStringLiteral("gte"), 120.0, 0.0, QStringLiteral("alert"), 0.85,
        QStringLiteral("舒张压明显偏高。若伴随不适请及时就医；本建议不构成诊断。"),
        QStringLiteral("Diastolic pressure is markedly high. Seek care if unwell; this is not a diagnosis."));
    add(QStringLiteral("bp-pulse-watch"), QStringLiteral("measurement.blood_pressure.pulse"),
        QStringLiteral("range"), 100.0, 130.0, QStringLiteral("watch"), 0.55,
        QStringLiteral("脉搏偏快。请静坐后复测；本建议仅供参考，不构成诊断。"),
        QStringLiteral("Pulse is elevated. Rest and measure again; this is not a diagnosis."));
    add(QStringLiteral("bp-pulse-alert"), QStringLiteral("measurement.blood_pressure.pulse"),
        QStringLiteral("gte"), 130.0, 0.0, QStringLiteral("alert"), 0.80,
        QStringLiteral("脉搏明显偏快。若伴随不适请及时就医；本建议不构成诊断。"),
        QStringLiteral("Pulse is markedly high. Seek care if unwell; this is not a diagnosis."));
    // 方案 §4.3「趋势判断」：field=slope 的规则，阈值单位是「值/小时」。
    const auto addTrend = [&rules, &text](const QString &id, const QString &metric,
                                          const QString &op, double threshold,
                                          const QString &risk, double confidence,
                                          const QString &zh, const QString &en) {
        rules.append(QJsonObject{
            {QStringLiteral("id"), id},
            {QStringLiteral("metric"), metric},
            {QStringLiteral("window_ms"), 300000},
            {QStringLiteral("field"), QStringLiteral("slope")},
            {QStringLiteral("op"), op},
            {QStringLiteral("threshold"), threshold},
            {QStringLiteral("min_samples"), 3},
            {QStringLiteral("risk"), risk},
            {QStringLiteral("confidence"), confidence},
            {QStringLiteral("text"), text(zh, en)},
            {QStringLiteral("cooldown_ms"), 600000},
        });
    };
    addTrend(QStringLiteral("bp-systolic-rising"),
             QStringLiteral("measurement.blood_pressure.systolic"), QStringLiteral("gte"), 15.0,
             QStringLiteral("watch"), 0.55,
             QStringLiteral("收缩压在近 5 分钟持续上升（约 {value}/小时）。建议静坐后复测并记录晨间读数。"),
             QStringLiteral("Systolic pressure is rising (about {value}/hour over the last 5 minutes). Rest and re-measure."));
    addTrend(QStringLiteral("bp-systolic-falling"),
             QStringLiteral("measurement.blood_pressure.systolic"), QStringLiteral("lte"), -15.0,
             QStringLiteral("info"), 0.45,
             QStringLiteral("收缩压呈下降趋势（约 {value}/小时）。如无不适可继续观察。"),
             QStringLiteral("Systolic pressure is trending down (about {value}/hour). Keep observing if you feel well."));

    // 红外护栏（module_id 81，record sample.ir_fence）。
    // 没有这条规则时，护栏的入库样本永远匹配不到任何 metric，advice.req 会被
    // daemon 判成 "no matching rule" → 助手页一片「暂无建议」。
    // 口径：changes 是设备本次启动以来的累计触发次数；5 分钟窗口内取到 ≥3 就
    // 认为「这段时间被挡了不止一次」，冷却 10 分钟避免刷屏。
    // 电量规则故意不加：模块目前上报 battery_percent=0（未知），lte 20 会恒真。
    // 智能盆栽（module_id 80，record sample.environment）。
    // 花盆上报的是真实环境读数，阈值取「人待着不舒服」的一档，不做医疗/农艺断言。
    add(QStringLiteral("env-temperature-high"), QStringLiteral("sample.environment.temperature_c"),
        QStringLiteral("gte"), 30.0, 0.0, QStringLiteral("watch"), 0.55,
        QStringLiteral("环境温度偏高（{value}℃），建议开窗或开风扇。"),
        QStringLiteral("Ambient temperature is high ({value} C); consider ventilation."));
    add(QStringLiteral("env-humidity-low"), QStringLiteral("sample.environment.humidity_rh"),
        QStringLiteral("lte"), 30.0, 0.0, QStringLiteral("watch"), 0.50,
        QStringLiteral("空气偏干（{value}%RH），植物和人都会不舒服，建议加湿。"),
        QStringLiteral("Humidity is low ({value}%RH); consider humidifying."));
    add(QStringLiteral("env-light-low"), QStringLiteral("sample.environment.light_lux"),
        QStringLiteral("lte"), 100.0, 0.0, QStringLiteral("info"), 0.45,
        QStringLiteral("光照偏弱（{value} lx），如果这是白天，盆栽可能被遮住了。"),
        QStringLiteral("Light level is low ({value} lx); the plant may be shaded."));

    add(QStringLiteral("ir-fence-changes"), QStringLiteral("sample.ir_fence.changes"),
        QStringLiteral("gte"), 3.0, 0.0, QStringLiteral("watch"), 0.55,
        QStringLiteral("护栏近 5 分钟记录到 {value} 次遮挡，建议确认是人员通行还是环境干扰。"),
        QStringLiteral("The fence recorded {value} triggers in the last 5 minutes; check traffic versus interference."),
        /*minSamples=*/1);
    // 护栏模块页「生成建议」用的是 1h 窗口（ModulePage.qml request windowMs=3600000）；
    // RuleEngine 会按请求窗口收窄规则，5m 规则永远匹配不到 1h 请求 → 手动恒 NO_ADVICE。
    // 这里补一条同口径 1h 规则，保持模块页 UI 与请求窗口不变。
    add(QStringLiteral("ir-fence-changes-1h"), QStringLiteral("sample.ir_fence.changes"),
        QStringLiteral("gte"), 3.0, 0.0, QStringLiteral("watch"), 0.55,
        QStringLiteral("护栏近 1 小时记录到 {value} 次遮挡，建议确认是人员通行还是环境干扰。"),
        QStringLiteral("The fence recorded {value} triggers in the last hour; check traffic versus interference."),
        /*minSamples=*/1, /*windowMs=*/3600000);

    return {{QStringLiteral("schema"), kRuleSchema},
            {QStringLiteral("description"), QStringLiteral("HyperVisor demo rules; not medical advice")},
            {QStringLiteral("disclaimer"), QStringLiteral("本建议仅供参考，不构成诊断。")},
            {QStringLiteral("rules"), rules}};
}

}  // namespace hypervisor
