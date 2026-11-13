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
    const QJsonObject request{
        {QStringLiteral("op"), QStringLiteral("infer")},
        {QStringLiteral("model"), QStringLiteral("trend-mlp")},
        {QStringLiteral("input"), QJsonObject{{QStringLiteral("metric"), metric},
                                              {QStringLiteral("module_id"), moduleId},
                                              {QStringLiteral("windows"), windows}}},
    };
    QByteArray frame = QJsonDocument(request).toJson(QJsonDocument::Compact);
    frame.append('\n');
    process_.write(frame);
    if (!process_.waitForBytesWritten(kInferTimeoutMs)) {
        lastError_ = QStringLiteral("write timeout");
        process_.kill();
        noteCrash();
        return -1.0;
    }
    QByteArray line;
    while (!process_.canReadLine()) {
        if (!process_.waitForReadyRead(kInferTimeoutMs)) {
            lastError_ = QStringLiteral("infer timeout");
            // 单次超时不杀进程：50 ms 预算很紧，冷缓存会偶发。
            return -1.0;
        }
    }
    line = process_.readLine().trimmed();
    if (line.isEmpty()) return -1.0;
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(line, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        lastError_ = QStringLiteral("bad response");
        return -1.0;
    }
    const QJsonObject response = doc.object();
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
    const double value = response.value(QStringLiteral("score")).toDouble(-1.0);
    return qBound(0.0, value, 1.0);
}

void TrendModelClient::shutdown()
{
    if (process_.state() != QProcess::NotRunning) {
        process_.closeWriteChannel();
        if (!process_.waitForFinished(500)) process_.kill();
    }
}

}  // namespace hypervisor
