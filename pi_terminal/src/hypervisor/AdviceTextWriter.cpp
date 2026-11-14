#include "hypervisor/AdviceTextWriter.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStandardPaths>

#include <cmath>

namespace hypervisor {

namespace {

// 每轮请求给进程的读等待上限；超时直接判失败并丢弃进程，交给上层降级。
constexpr int kResponseTimeoutMs = 15000;

QString numberToken(double value)
{
    // 模型只能引用输入里出现过的数字；统一按「最多 1 位小数」输出，避免
    // 132.4000001 与 132.4 被判成不一致。
    const double rounded = std::round(value * 10.0) / 10.0;
    QString text = QString::number(rounded, 'f', 1);
    while (text.endsWith(QLatin1Char('0')) && text.contains(QLatin1Char('.')))
        text.chop(1);
    if (text.endsWith(QLatin1Char('.'))) text.chop(1);
    return text;
}

QStringList allowedNumbers(const AdviceTextWriter::Input &input)
{
    QStringList out;
    out << QString::number(input.window.n)
        << numberToken(input.window.mean)
        << numberToken(input.window.std)
        << numberToken(input.window.slope)
        << numberToken(input.baselineZ)
        << numberToken(input.window.z)
        << numberToken(input.window.min)
        << numberToken(input.window.max);
    out.removeDuplicates();
    return out;
}

// 单位只认这几种出现在文本里；用于「单位不匹配」检查。
const QStringList &knownUnits()
{
    static const QStringList units{
        QStringLiteral("mmHg"), QStringLiteral("bpm"), QStringLiteral("%"),
        QStringLiteral("°C"), QStringLiteral("℃"), QStringLiteral("mg/dL"),
        QStringLiteral("mmol/L"), QStringLiteral("kg"), QStringLiteral("cm"),
        QStringLiteral("次/分"), QStringLiteral("度"), QStringLiteral("lux"),
        QStringLiteral("hPa"), QStringLiteral("V"), QStringLiteral("mAh"),
    };
    return units;
}

}  // namespace

void AdviceTextWriter::setBackend(const QString &executable, const QString &modelDir)
{
    executable_ = executable;
    modelDir_ = modelDir;
    bool ok = false;
    const double configured = qEnvironmentVariable("ORPI_ADVICE_MIN_LOGPROB").toDouble(&ok);
    if (ok) minLogprob_ = configured;
}

void AdviceTextWriter::setModelVariant(const QString &variant)
{
    const QString next = variant == QStringLiteral("fast") ? QStringLiteral("fast")
                                                            : QStringLiteral("full");
    if (next == modelVariant_) return;
    modelVariant_ = next;
    // 换模型必须重启子进程（可执行只在 ensureStarted 用 --model 拉起一次）。
    if (process_.state() != QProcess::NotRunning) {
        process_.closeWriteChannel();
        if (!process_.waitForFinished(1000)) process_.kill();
    }
}

QString AdviceTextWriter::modelPath() const
{
    if (modelDir_.isEmpty()) return {};
    const QDir dir(modelDir_);
    // 模型目录约定：
    //   full -> advice-270m-q4_0.gguf（239 MB）
    //   fast -> advice-270m-pruned-q4_0.gguf（81 MB，词表裁剪版）
    const QString preferred = modelVariant_ == QStringLiteral("fast")
        ? QStringLiteral("advice-270m-pruned-q4_0.gguf")
        : QStringLiteral("advice-270m-q4_0.gguf");
    if (QFileInfo::exists(dir.filePath(preferred))) return dir.filePath(preferred);
    const QStringList entries = dir.entryList({QStringLiteral("*.gguf")}, QDir::Files, QDir::Name);
    if (entries.isEmpty()) return {};
    return dir.filePath(entries.first());
}

bool AdviceTextWriter::available() const
{
    if (crashCount_ >= kMaxCrashes) return false;   // 本会话已熔断
    if (executable_.isEmpty() || !QFileInfo(executable_).isExecutable()) return false;
    return !modelPath().isEmpty();
}

void AdviceTextWriter::noteCrash()
{
    // 方案 §4.8：崩溃/超时只降级，但连续 3 次就不再拉起，避免每条建议都卡在
    // 一个起不来的子进程上。成功响应会把它清零。
    if (crashCount_ < kMaxCrashes) ++crashCount_;
    if (crashCount_ >= kMaxCrashes)
        qWarning("advice text backend disabled after %d consecutive crashes", crashCount_);
}

void AdviceTextWriter::shutdown()
{
    if (process_.state() != QProcess::NotRunning) {
        process_.closeWriteChannel();
        if (!process_.waitForFinished(1000)) process_.kill();
    }
}

bool AdviceTextWriter::ensureStarted(QString *error)
{
    if (process_.state() == QProcess::Running) return true;
    if (!available()) {
        if (error) *error = QStringLiteral("backend unavailable");
        return false;
    }
    // 约定：可执行读 stdin 行分隔 JSON，模型路径由第一个参数给出。
    process_.setProcessChannelMode(QProcess::SeparateChannels);
    process_.start(executable_, {QStringLiteral("--model"), modelPath()});
    if (!process_.waitForStarted(5000)) {
        if (error) *error = QStringLiteral("cannot start %1").arg(executable_);
        noteCrash();
        return false;
    }
    return true;
}

QJsonObject AdviceTextWriter::request(const QJsonObject &message, int timeoutMs, QString *error)
{
    QByteArray frame = QJsonDocument(message).toJson(QJsonDocument::Compact);
    frame.append('\n');
    process_.write(frame);
    if (!process_.waitForBytesWritten(timeoutMs)) {
        if (error) *error = QStringLiteral("write timeout");
        process_.kill();
        noteCrash();
        return {};
    }
    // 行分隔：读到第一个换行为止。
    QByteArray line;
    while (!process_.canReadLine()) {
        if (!process_.waitForReadyRead(qMin(timeoutMs, kResponseTimeoutMs))) {
            if (error) *error = QStringLiteral("response timeout");
            process_.kill();
            noteCrash();
            return {};
        }
    }
    line = process_.readLine().trimmed();
    if (line.isEmpty()) {
        if (error) *error = QStringLiteral("empty response");
        return {};
    }
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(line, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) *error = QStringLiteral("bad response json");
        return {};
    }
    return doc.object();
}

namespace {
// 方案 §0.2「提示注入：分隔/转义、字段白名单」。输入是结构化 JSON，候选文案
// 来自规则或上游模型；仍按不可信文本处理，去掉换行/反引号/尖括号，
// 避免拼接时越出字段边界。
QString sanitizeForPrompt(const QString &value)
{
    QString out = value;
    out.remove(QLatin1Char('\n'));
    out.remove(QLatin1Char('\r'));
    out.remove(QLatin1Char('`'));
    out.remove(QLatin1Char('<'));
    out.remove(QLatin1Char('>'));
    if (out.size() > 500) out = out.left(500);
    return out;
}
}  // namespace

QJsonObject AdviceTextWriter::inputToJson(const Input &input)
{
    QJsonArray candidates;
    for (const AdviceItem &item : input.candidates) {
        candidates.append(QJsonObject{{QStringLiteral("text"), sanitizeForPrompt(item.text)},
                                      {QStringLiteral("risk"), item.risk}});
    }
    return QJsonObject{
        {QStringLiteral("metric"), input.metric},
        {QStringLiteral("label"), sanitizeForPrompt(input.label.isEmpty() ? input.metric : input.label)},
        {QStringLiteral("unit"), input.unit},
        {QStringLiteral("module_id"), input.moduleId},
        // 方案 §4.3 输入：{metric, label, unit, n, mean, std, slope, z, window_ms}
        {QStringLiteral("n"), input.window.n},
        {QStringLiteral("mean"), input.window.mean},
        {QStringLiteral("std"), input.window.std},
        {QStringLiteral("slope"), input.window.slope},
        {QStringLiteral("z"), input.window.z},
        {QStringLiteral("window_ms"), static_cast<double>(input.window.windowMs)},
        // 个人近 7 天基线（prompt 注入，不改权重，§4.3）
        {QStringLiteral("baseline"), QJsonObject{{QStringLiteral("days"), 7},
                                                 {QStringLiteral("z"), input.baselineZ}}},
        {QStringLiteral("candidates"), candidates},
        {QStringLiteral("locale"), input.locale},
        {QStringLiteral("max_chars"), kMaxChars},
    };
}

QStringList AdviceTextWriter::forbiddenWords()
{
    // §4.3「禁止诊断、用药、剂量措辞」。命中即回规则模板。
    return {QStringLiteral("诊断"), QStringLiteral("确诊"), QStringLiteral("处方"),
            QStringLiteral("用药"), QStringLiteral("服药"), QStringLiteral("剂量"),
            QStringLiteral("治疗"), QStringLiteral("疾病"), QStringLiteral("病症"),
            QStringLiteral("癌症"), QStringLiteral("医嘱"), QStringLiteral("吃药")};
}

QString AdviceTextWriter::validate(const QString &text, const Input &input)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) return QStringLiteral("empty");
    // 1) 长度：按字符数（中文一字算一个）。
    if (trimmed.size() > kMaxChars) return QStringLiteral("too_long");

    // 2) 禁词。
    for (const QString &word : forbiddenWords()) {
        if (trimmed.contains(word)) return QStringLiteral("forbidden_word");
    }

    // 3) 数字必须来自输入：模型最常见的问题是把 132 写成 131。
    static const QRegularExpression kNumber(QStringLiteral("(\\d+(?:\\.\\d+)?)"));
    const QStringList allowed = allowedNumbers(input);
    auto it = kNumber.globalMatch(trimmed);
    while (it.hasNext()) {
        const QString token = it.next().captured(1);
        // 「7 天」「1 小时」这类窗口描述不算指标数值，放行。
        if (token == QLatin1String("7") || token == QLatin1String("1")
            || token == QLatin1String("24") || token == QLatin1String("5")) {
            continue;
        }
        if (!allowed.contains(token) && !allowed.contains(numberToken(token.toDouble())))
            return QStringLiteral("number_mismatch");
    }

    // 4) 单位：文本里出现的单位必须是本指标的单位（输入没给单位时跳过）。
    if (!input.unit.isEmpty()) {
        for (const QString &unit : knownUnits()) {
            if (unit.compare(input.unit, Qt::CaseInsensitive) == 0) continue;
            if (trimmed.contains(unit, Qt::CaseInsensitive))
                return QStringLiteral("unit_mismatch");
        }
    }
    return {};
}

QString AdviceTextWriter::ruleTemplate(const Input &input)
{
    const QString name = input.label.isEmpty() ? input.metric : input.label;
    // 5 句模板，按「偏离程度 → 趋势 → 波动 → 平稳」的顺序挑。
    if (std::fabs(input.baselineZ) >= 2.0)
        return QStringLiteral("「%1」较近 7 天基线明显偏离，建议尽快复测确认。").arg(name);
    if (std::fabs(input.baselineZ) >= 1.0)
        return QStringLiteral("「%1」较近 7 天基线有偏离，建议留意趋势并复测。").arg(name);
    if (std::fabs(input.window.slope) >= 0.5)
        return QStringLiteral("「%1」近 1 小时呈持续变化，建议复测并观察。").arg(name);
    if (input.window.std > 0 && input.window.mean != 0
        && input.window.std / std::fabs(input.window.mean) >= 0.15)
        return QStringLiteral("「%1」波动较大，建议在安静状态下重测。").arg(name);
    return QStringLiteral("「%1」目前平稳，继续保持日常监测。").arg(name);
}

AdviceTextWriter::Result AdviceTextWriter::write(const Input &input, int timeoutMs)
{
    Result result;
    // 方案 §4.3：判断归规则/ONNX，模型只负责写文案。因此「模型写了」与
    // 「回退模板」必须在返回值里可分辨：默认先按回退标注，只有模型文案
    // 真正通过全部校验（含 logprob 阈值）时才改写成 llama + ok=true。
    // 不允许出现 ok=true 但 source 仍是模板的组合（旧实现靠 confidence 兜底）。
    result.source = QStringLiteral("template");
    result.origin = QStringLiteral("rule_template");
    if (!available()) {
        result.text = ruleTemplate(input);
        result.rejectReason = QStringLiteral("backend_unavailable");
        return result;
    }

    QString error;
    const QJsonObject message{
        {QStringLiteral("op"), QStringLiteral("infer")},
        {QStringLiteral("model"), QString::fromLatin1(kModelName)},
        // 后端按**请求体**里的 variant 选模型文件（advice_backend.py:111,163），
        // 它不解析 argv。此前只把路径塞进被忽略的 --model，切换 fast 档后
        // 推理仍跑 239 MB 的 full 模型，用户切档没有任何性能收益。
        {QStringLiteral("variant"), modelVariant_},
        {QStringLiteral("input"), inputToJson(input)},
    };
    const QJsonObject response = ensureStarted(&error) ? request(message, timeoutMs, &error)
                                                       : QJsonObject{};
    if (response.isEmpty()) {
        result.text = ruleTemplate(input);
        result.rejectReason = error.isEmpty() ? QStringLiteral("no_response") : error;
        return result;
    }
    crashCount_ = 0;   // 收到合法响应即清零
    if (!response.value(QStringLiteral("ok")).toBool()) {
        result.text = ruleTemplate(input);
        result.rejectReason = QStringLiteral("backend_error");
        return result;
    }
    const QString text = response.value(QStringLiteral("text")).toString().trimmed();
    const QString reject = validate(text, input);
    if (!reject.isEmpty()) {
        result.text = ruleTemplate(input);
        result.rejectReason = reject;
        return result;
    }
    // 方案 §4.3「模型 logprob 低于阈值，或数字与输入不一致、单位不匹配、
    // 命中禁词、超过 40 字，一律回规则模板」。
    //
    // 旧实现在 logprob 为 null 时**跳过**阈值检查、改用后端自报的
    // confidence=0.8 直接判 ok —— 这条路径等于「无验证即发布」：拿不到 token
    // 概率就无法证明这句话不是幻觉。现在按校验不通过处理。
    // 后端显式声明 verified=false（例如 llama-cli 拿不到 logprob）时同样回退。
    const QJsonValue verifiedValue = response.value(QStringLiteral("verified"));
    if (verifiedValue.isBool() && !verifiedValue.toBool()) {
        result.text = ruleTemplate(input);
        result.rejectReason = QStringLiteral("unverified");
        return result;
    }
    const QJsonValue logprobValue = response.value(QStringLiteral("logprob"));
    if (logprobValue.isNull()) {
        result.text = ruleTemplate(input);
        result.rejectReason = QStringLiteral("logprob_missing");
        return result;
    }
    // 只有老后端（协议里既没有 logprob 也没有 verified 字段）才走这条兼容
    // 分支：它必须显式给出 confidence，否则同样按未验证回退。
    double reported = response.value(QStringLiteral("confidence")).toDouble(0.0);
    if (logprobValue.isUndefined() && reported <= 0) {
        result.text = ruleTemplate(input);
        result.rejectReason = QStringLiteral("unverified");
        return result;
    }
    if (!logprobValue.isUndefined()) {
        const double logprob = logprobValue.toDouble(0.0);
        if (logprob < minLogprob_) {
            result.text = ruleTemplate(input);
            result.rejectReason = QStringLiteral("low_logprob");
            return result;
        }
        // 平均 logprob → 概率；与模型自报值取小，避免后端虚高。
        const double fromLogprob = std::exp(logprob);
        reported = reported > 0 ? qMin(reported, fromLogprob) : fromLogprob;
    }
    result.ok = true;
    result.source = QStringLiteral("llm");
    result.origin = QStringLiteral("llama");
    result.text = text;
    result.confidence = reported > 0 ? reported : 0.5;
    if (result.confidence <= 0) result.confidence = 0.5;
    return result;
}

}  // namespace hypervisor
