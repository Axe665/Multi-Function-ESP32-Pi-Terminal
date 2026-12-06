#include "hypervisor/TrendModelClient.h"

#include <QDateTime>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>

#ifdef Q_OS_UNIX
#include <csignal>
#include <unistd.h>
#endif

namespace hypervisor {

void TrendModelClient::setBackend(const QString &executable, const QString &modelPath)
{
    executable_ = executable;
    modelPath_ = modelPath;
    // 先停旧进程；新进程在首次推理时按需拉起（启动成本不落在这条路径上）。
    if (process_.state() != QProcess::NotRunning) {
        expectExit_ = true;
        process_.closeWriteChannel();
        if (!process_.waitForFinished(500)) killProcessTree();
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

void TrendModelClient::drainStderr()
{
    const QByteArray chunk = process_.readAllStandardError();
    if (chunk.isEmpty()) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const int lines = chunk.count('\n') + (chunk.endsWith('\n') ? 0 : 1);
    stderrLines_ += lines;
    // 限流转发：目的是读空管道，不是把日志刷满。
    if (lastStderrLogMs_ != 0 && now - lastStderrLogMs_ < 5000) {
        stderrDropped_ += lines;
        return;
    }
    lastStderrLogMs_ = now;
    QString text = QString::fromUtf8(chunk).trimmed();
    if (text.size() > 400) text = text.left(400) + QStringLiteral("…");
    qInfo("trend model backend stderr (+%d lines, dropped %d): %s",
          lines, stderrDropped_, qPrintable(text));
    stderrDropped_ = 0;
}

void TrendModelClient::killProcessTree(bool expectedExit)
{
    // expectedExit=true 时主动 kill 不参与熔断计数（3 次熔断只留给真崩溃）。
    expectExit_ = expectedExit;
    const qint64 pid = process_.processId();
#ifdef Q_OS_UNIX
    if (pid > 1) ::kill(static_cast<pid_t>(-pid), SIGKILL);
#endif
    process_.kill();
}

bool TrendModelClient::ensureStarted()
{
    if (process_.state() == QProcess::Running) return true;
    if (!ready()) {
        lastError_ = QStringLiteral("backend unavailable");
        return false;
    }
    expectExit_ = false;   // 上一次的预期退出标记不能跨进程泄漏
    process_.setProcessChannelMode(QProcess::SeparateChannels);
    // stderr 必须读掉：后端是 Python，异常时会打完整 traceback，只写不读
    // 会让 QProcess 内部缓冲无界增长（daemon 常驻，内存只增不减）。
    // TrendModelClient 不是 QObject：连接上下文只能给 &process_。
    QObject::disconnect(&process_, nullptr, &process_, nullptr);
    QObject::connect(&process_, &QProcess::readyReadStandardError, &process_,
                     [this] { drainStderr(); });
    // 方案 §4.8：两次请求之间自己退出的子进程也要计入熔断。
    // 主动 kill（超时/切后端）会先置 expectExit_，不在这里重复计数。
    QObject::connect(&process_, &QProcess::finished, &process_,
                     [this](int exitCode, QProcess::ExitStatus status) {
                         drainStderr();
                         if (expectExit_) {
                             expectExit_ = false;
                             return;
                         }
                         if (status == QProcess::CrashExit || exitCode != 0) {
                             qWarning("trend model backend exited unexpectedly (code %d)",
                                      exitCode);
                             noteCrash();
                         }
                     });
    QObject::connect(&process_, &QProcess::errorOccurred, &process_,
                     [this](QProcess::ProcessError error) {
                         if (error == QProcess::FailedToStart) return;
                         qWarning("trend model backend process error %d",
                                  static_cast<int>(error));
                         noteCrash();
                     });
#ifdef Q_OS_UNIX
    // 子进程自成一个进程组，killProcessTree() 才能整组清理。
    process_.setChildProcessModifier([] { ::setsid(); });
#endif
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
        // 写不进去说明后端真的不接收：按真崩溃处理，交给 finished 回调计一次，
        // 这里不重复 noteCrash（否则熔断会提前一格）。
        killProcessTree(false);
        process_.waitForFinished(200);
        process_.readAll();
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
            killProcessTree();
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
        expectExit_ = true;
        process_.closeWriteChannel();
        if (!process_.waitForFinished(500)) killProcessTree();
    }
}

}  // namespace hypervisor
