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
    // 必须先把常驻子进程停掉再 delete：writer_ 里持有 QProcess（llama-server），
    // 进程仍在运行时析构 QProcess 会触发 Qt 的
    // "QProcess: Destroyed while process is still running" 并 abort ——
    // 退出路径直接崩在析构里，测试进程也是这么挂的。
    if (writer_) writer_->shutdown();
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
    // Pi 3B 上单次 llama 调用已接近 20 s，逐条重写会串行到分钟级，
    // 因此一次请求只重写一条，其余保留规则模板。
    //
    // 选哪一条按 risk 优先级（alert > watch > info），risk 相同再按 metric 名
    // 保证确定性。原实现直接 metric 字典序取首条，等于把「哪条建议被写成自然
    // 语言」交给字母表决定（anomaly 永远排最前），与 §4.3 的文案职责不符。
    QStringList metrics = inputs.keys();
    const auto riskRank = [](const AdviceTextWriter::Input &input) {
        int best = 0;
        for (const auto &candidate : input.candidates) {
            const int rank = candidate.risk == QLatin1String("alert") ? 3
                           : candidate.risk == QLatin1String("watch") ? 2 : 1;
            if (rank > best) best = rank;
        }
        return best;
    };
    std::stable_sort(metrics.begin(), metrics.end(),
                     [&inputs, &riskRank](const QString &a, const QString &b) {
                         const int ra = riskRank(inputs.value(a));
                         const int rb = riskRank(inputs.value(b));
                         if (ra != rb) return ra > rb;
                         return a < b;
                     });
    if (metrics.size() > 1) metrics = QStringList{metrics.first()};
    for (const QString &metric : metrics) {
        // 单条失败只影响该条：writer 内部已回退成规则模板，不会抛。
        const AdviceTextWriter::Result result = writer->write(inputs.value(metric), timeoutMs);
        // 方案 §4.3：来源必须可审计（规则模板 / 模型文案），否则「模型有没有
        // 真的参与」只能靠猜。origin 是 writer 给出的精确来源（llama /
        // rule_template），source 保留既有粗粒度取值。
        qInfo("advice text: metric=%s ok=%d source=%s origin=%s reject=%s",
              qPrintable(metric), result.ok, qPrintable(result.source),
              qPrintable(result.origin), qPrintable(result.rejectReason));
        results.insert(metric, result);
    }
    emit availabilityChanged(writer->available());
    emit finished(requestId, userKey, results);
}

void AdviceAsyncWorker::warmUp()
{
    AdviceTextWriter *writer = ensureWriter();
    if (!writer || !writer->available()) {
        emit availabilityChanged(writer && writer->available());
        return;
    }
    QString error;
    const bool ok = writer->warmUp(&error);
    if (!ok)
        qInfo("advice text warmup failed: %s", qPrintable(error));
    else
        qInfo("advice text warmup ready");
    emit availabilityChanged(writer->available());
}

void AdviceAsyncWorker::shutdown()
{
    if (writer_) writer_->shutdown();
}

}  // namespace hypervisor
