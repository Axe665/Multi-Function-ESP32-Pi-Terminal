#include "hypervisor/LlmFallback.h"

#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>

namespace hypervisor {

bool LlmFallback::available() const
{
    if (modelPath_.isEmpty()) return false;
    if (!QFileInfo(modelPath_).isFile()) return false;
    // 只认 PATH 里的 llama-cli；没有就明确禁用，不猜测其他运行时。
    return !QStandardPaths::findExecutable(QStringLiteral("llama-cli")).isEmpty();
}

QString LlmFallback::generate(const QString &prompt, int timeoutMs) const
{
    if (!available() || prompt.trimmed().isEmpty()) return {};
    QProcess process;
    process.start(QStringLiteral("llama-cli"),
                  {QStringLiteral("-m"), modelPath_,
                   QStringLiteral("-p"), prompt,
                   QStringLiteral("-n"), QStringLiteral("96"),
                   QStringLiteral("--temp"), QStringLiteral("0.2"),
                   QStringLiteral("--no-display-prompt"),
                   QStringLiteral("-t"), QStringLiteral("2")});
    if (!process.waitForFinished(timeoutMs)) {
        process.kill();
        return {};
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) return {};
    QString output = QString::fromUtf8(process.readAllStandardOutput()).trimmed();
    // 只取最后一段非空文本，避免 CLI 把统计/日志混进来。
    return output.section(QLatin1Char('\n'), -1).trimmed();
}

}  // namespace hypervisor
