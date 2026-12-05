#pragma once

#include "hypervisor/AdviceTextWriter.h"

#include <QHash>
#include <QMetaType>
#include <QObject>
#include <QString>

namespace hypervisor {

// 方案 §4.3 / §11.2：文案子进程是同步阻塞调用（Pi 3B 上 fast≈15 s、full≈43 s），
// daemon 单线程 IPC 等不起。本 worker 跑在独立线程，串行处理生成请求；
// 主线程只负责判断（规则 + shared student）与组装，拿到结果后主动推送。
class AdviceAsyncWorker : public QObject {
    Q_OBJECT
public:
    explicit AdviceAsyncWorker(QObject *parent = nullptr);
    ~AdviceAsyncWorker() override;

public slots:
    void configure(const QString &executable, const QString &modelDir, const QString &variant);
    // 一次请求内按 metric 串行重写文案；返回每个 metric 的结果。
    void generate(const QString &requestId, const QString &userKey,
                  const QHash<QString, hypervisor::AdviceTextWriter::Input> &inputs,
                  int timeoutMs);
    void shutdown();
    // 预热文案后端：只启动子进程并等它 ready，不产生建议。
    void warmUp();

signals:
    void finished(const QString &requestId, const QString &userKey,
                  const QHash<QString, hypervisor::AdviceTextWriter::Result> &results);
    void availabilityChanged(bool available);

private:
    // QProcess 必须在它所属的线程里构造：worker 对象是先在主线程 new、再
    // moveToThread 过去的，值成员会在主线程创建，跨线程使用会让 QSocketNotifier
    // 报 "cannot be enabled or disabled from another thread" 并崩溃（Pi 上实测）。
    AdviceTextWriter *ensureWriter();

    AdviceTextWriter *writer_ = nullptr;
};

}  // namespace hypervisor

// 模板里有逗号，先起别名再声明，避免宏把逗号当参数分隔。
using AdviceInputMap = QHash<QString, hypervisor::AdviceTextWriter::Input>;
using AdviceResultMap = QHash<QString, hypervisor::AdviceTextWriter::Result>;
Q_DECLARE_METATYPE(hypervisor::AdviceTextWriter::Input)
Q_DECLARE_METATYPE(hypervisor::AdviceTextWriter::Result)
Q_DECLARE_METATYPE(AdviceInputMap)
Q_DECLARE_METATYPE(AdviceResultMap)
