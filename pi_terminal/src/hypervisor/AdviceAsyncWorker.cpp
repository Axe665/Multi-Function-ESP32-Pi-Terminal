#include "hypervisor/AdviceAsyncWorker.h"

#include <QMetaType>

namespace hypervisor {

AdviceAsyncWorker::AdviceAsyncWorker(QObject *parent) : QObject(parent) {}

void AdviceAsyncWorker::configure(const QString &executable, const QString &modelDir,
                                 const QString &variant)
{
    writer_.setBackend(executable, modelDir);
    writer_.setModelVariant(variant);
    emit availabilityChanged(writer_.available());
}

void AdviceAsyncWorker::generate(const QString &requestId, const QString &userKey,
                                 const QHash<QString, AdviceTextWriter::Input> &inputs,
                                 int timeoutMs)
{
    QHash<QString, AdviceTextWriter::Result> results;
    // metric 顺序固定，避免同一批请求出现两种文本顺序（便于测试复现）。
    QStringList metrics = inputs.keys();
    metrics.sort();
    for (const QString &metric : metrics) {
        // 单条失败只影响该条：writer 内部已回退成规则模板，不会抛。
        results.insert(metric, writer_.write(inputs.value(metric), timeoutMs));
    }
    emit availabilityChanged(writer_.available());
    emit finished(requestId, userKey, results);
}

void AdviceAsyncWorker::shutdown()
{
    writer_.shutdown();
}

}  // namespace hypervisor
