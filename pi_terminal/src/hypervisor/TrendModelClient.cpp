#include "hypervisor/TrendModelClient.h"

#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>

namespace hypervisor {

void TrendModelClient::setBackend(const QString &executable, const QString &modelPath)
{
    executable_ = executable;
    modelPath_ = modelPath;
    // 先停旧进程；新进程在首次推理时按需拉起（启动成本不落在这条路径上）。
    if (process_.state() != QProcess::NotRunning) {
        process_.closeWriteChannel();
        if (!process_.waitForFinished(500)) process_.kill();
    }
}

void TrendModelClient::setInferTimeoutMs(int timeoutMs)
{
    // 下限 1 ms：0 会让 waitForReadyRead 变成非阻塞轮询，语义有歧义。
    inferTimeoutMs_ = qMax(1, timeoutMs);
}

bool TrendModelClient::ready() const
{
    return crashCount_ < 3 && !executable_.isEmpty() && QFileInfo(executable_).isExecutable();
}

void TrendModelClient::noteCrash()
{
    if (crashCount_ < 3) ++crashCount_;
    if (crashCount_ >= 3)
        qWarning("trend model backend disabled after %d consecutive failures", crashCount_);
}

bool TrendModelClient::ensureStarted()
{
    if (process_.state() == QProcess::Running) return true;
    if (!ready()) {
        lastError_ = QStringLiteral("backend unavailable");
        return false;
    }
    process_.setProcessChannelMode(QProcess::SeparateChannels);
    process_.start(executable_, {QStringLiteral("--model"), modelPath_});
    if (!process_.waitForStarted(kStartupTimeoutMs)) {
        lastError_ = QStringLiteral("cannot start %1").arg(executable_);
        noteCrash();
        return false;
    }
    return true;
}

double TrendModelClient::score(const QString &metric, int moduleId, const QJsonObject &windows)
{
    if (!ready()) return -1.0;
    if (!ensureStarted()) return -1.0;
    // 方案 §4.3「trend-mlp …<50 ms；崩溃或超时回规则路径」。
    // 每次请求带一个 id，后端必须回显；响应里的 id 与本轮不一致就是上一轮
    // 超时后迟到的结果，直接丢弃 —— 否则它会被当成本轮趋势分。
    const QString requestId = QStringLiteral("tm-%1").arg(++requestSeq_);
    const QJsonObject request{
        {QStringLiteral("op"), QStringLiteral("infer")},
        {QStringLiteral("id"), requestId},
        {QStringLiteral("model"), QStringLiteral("trend-mlp")},
        {QStringLiteral("input"), QJsonObject{{QStringLiteral("metric"), metric},
                                              {QStringLiteral("module_id"), moduleId},
                                              {QStringLiteral("windows"), windows}}},
    };
    QByteArray frame = QJsonDocument(request).toJson(QJsonDocument::Compact);
    frame.append('\n');
    process_.write(frame);
    if (!process_.waitForBytesWritten(inferTimeoutMs_)) {
        lastError_ = QStringLiteral("write timeout");
        process_.kill();
        process_.waitForFinished(200);
        process_.readAll();
        noteCrash();
        return -1.0;
    }
    // 读一行响应（跳过空行/残留的空行）；超时或进程退出都由调用处统一善后。
    auto readLineWithTimeout = [this](QByteArray *line) -> bool {
        int blanks = 0;
        for (;;) {
            while (!process_.canReadLine()) {
                if (process_.state() != QProcess::Running) {
                    lastError_ = QStringLiteral("backend exited");
                    return false;
                }
                if (!process_.waitForReadyRead(inferTimeoutMs_)) {
                    lastError_ = QStringLiteral("infer timeout");
                    return false;
                }
            }
            *line = process_.readLine().trimmed();
            // 空行是上一轮留下的残渣，跳过继续读（不能当成有效响应）。
            if (!line->isEmpty()) return true;
            // 防止后端病态刷空行时这里无限循环。
            if (++blanks > 8) {
                lastError_ = QStringLiteral("bad response");
                return false;
            }
        }
    };
    // 最多容忍 3 行：一次超时可能留下不止一条迟到响应。
    for (int attempt = 0; attempt < 3; ++attempt) {
        QByteArray line;
        if (!readLineWithTimeout(&line)) {
            // 旧实现超时只 return -1.0、进程保留：readLine() 留在管道里的响应
            // 会被下一次请求当成本次结果（响应错位）。这里 kill 并清空管道，
            // 下一次 score() 由 ensureStarted() 重新拉起一个新进程。
            process_.kill();
            process_.waitForFinished(200);
            process_.readAll();
            // 超时只杀进程重启、不计入 §4.8 的连续崩溃熔断：50 ms 预算很紧，
            // 偶发抖动不该让本会话永久失去 ONNX 路径。进程自己退出（真崩溃）
            // 和写失败仍然计数。
            if (lastError_ == QLatin1String("backend exited")) noteCrash();
            return -1.0;
        }
        QJsonParseError parseError;
        const QJsonDocument doc = QJsonDocument::fromJson(line, &parseError);
        if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
            lastError_ = QStringLiteral("bad response");
            continue;   // 可能是上一轮的半截输出，继续读下一行
        }
        const QJsonObject response = doc.object();
        // 没有 id 字段的是旧后端（未实现关联），按本轮结果处理以保持兼容；
        // 有 id 且不匹配的才是错位响应，丢弃后继续读。
        const QString echoed = response.value(QStringLiteral("id")).toString();
        if (!echoed.isEmpty() && echoed != requestId) continue;
        if (!response.value(QStringLiteral("ok")).toBool()) {
            lastError_ = response.value(QStringLiteral("reason")).toString();
            // 后端明确说没有模型/运行时：不再反复拉起。
            if (lastError_ == QLatin1String("model_missing")
                || lastError_ == QLatin1String("onnxruntime_missing")) {
                crashCount_ = 3;
            }
            return -1.0;
        }
        crashCount_ = 0;
        lastError_.clear();
        const double value = response.value(QStringLiteral("score")).toDouble(-1.0);
        return qBound(0.0, value, 1.0);
    }
    lastError_ = QStringLiteral("response_mismatch");
    return -1.0;
}

void TrendModelClient::shutdown()
{
    if (process_.state() != QProcess::NotRunning) {
        process_.closeWriteChannel();
        if (!process_.waitForFinished(500)) process_.kill();
    }
}

}  // namespace hypervisor
