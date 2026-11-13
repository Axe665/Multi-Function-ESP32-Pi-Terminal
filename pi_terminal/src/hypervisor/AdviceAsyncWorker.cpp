#include "hypervisor/AdviceAsyncWorker.h"

#include <QMetaType>

namespace hypervisor {

AdviceAsyncWorker::AdviceAsyncWorker(QObject *parent) : QObject(parent) {}

AdviceTextWriter *AdviceAsyncWorker::ensureWriter()
{
    if (!writer_) writer_ = new AdviceTextWriter();
    return writer_;
}

AdviceAsyncWorker::~AdviceAsyncWorker()
{
    delete writer_;
    writer_ = nullptr;
}

void AdviceAsyncWorker::configure(const QString &executable, const QString &modelDir,
                                 const QString &variant)
{
    AdviceTextWriter *writer = ensureWriter();
    writer->setBackend(executable, modelDir);
    writer->setModelVariant(variant);
    emit availabilityChanged(writer->available());
}

void AdviceAsyncWorker::generate(const QString &requestId, const QString &userKey,
                                 const QHash<QString, AdviceTextWriter::Input> &inputs,
                                 int timeoutMs)
{
    AdviceTextWriter *writer = ensureWriter();
    QHash<QString, AdviceTextWriter::Result> results;
    // metric 顺序固定，避免同一批请求出现两种文本顺序（便于测试复现）。
    // Pi 3B 上单次 llama 调用已接近 20 s；逐条重写会串行到分钟级，
    // 因此一次请求只重写排序后的第一条（通常是主指标），其余保留规则模板。
    QStringList metrics = inputs.keys();
    metrics.sort();
    if (metrics.size() > 1) metrics = QStringList{metrics.first()};
    for (const QString &metric : metrics) {
        // 单条失败只影响该条：writer 内部已回退成规则模板，不会抛。
        const AdviceTextWriter::Result result = writer->write(inputs.value(metric), timeoutMs);
        qInfo("advice text: metric=%s ok=%d source=%s reject=%s",
              qPrintable(metric), result.ok, qPrintable(result.source),
              qPrintable(result.rejectReason));
        results.insert(metric, result);
    }
    emit availabilityChanged(writer->available());
    emit finished(requestId, userKey, results);
}

void AdviceAsyncWorker::shutdown()
{
    if (writer_) writer_->shutdown();
}

}  // namespace hypervisor
