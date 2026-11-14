#pragma once

#include <QJsonObject>
#include <QProcess>
#include <QString>

namespace hypervisor {

// 方案 §4.3「增强路径」：trend-mlp.onnx（24 窗口 → 未来 6 h 趋势分）。
//
// 实现边界：本类只负责任意后端可执行的行 JSON 协议与降级，不绑定 onnxruntime。
// 后端（scripts/trend_model_backend.py）在缺少 onnxruntime / 模型文件时返回
// ok=false，端侧按 §4.3 回退到规则 + 共享 student 判断，不影响主链路。
class TrendModelClient {
public:
    // 方案 §11.2：trend-mlp p95 <50 ms；首次拉起子进程不在这条预算里。
    static constexpr int kInferTimeoutMs = 50;
    static constexpr int kStartupTimeoutMs = 5000;

    void setBackend(const QString &executable, const QString &modelPath);
    bool configured() const { return !executable_.isEmpty(); }
    bool ready() const;
    QString lastError() const { return lastError_; }
    QString executable() const { return executable_; }
    // 单次推理的读等待上限（默认按 §11.2 的 <50 ms 预算）。
    // 仅供测试/现场诊断调大；生产不要改 —— 超时即回规则路径（§4.3）。
    void setInferTimeoutMs(int timeoutMs);
    int inferTimeoutMs() const { return inferTimeoutMs_; }

    // 返回 <0 表示不可用；否则是 0..1 的趋势分。
    double score(const QString &metric, int moduleId, const QJsonObject &windows);
    void shutdown();

private:
    bool ensureStarted();
    void noteCrash();

    QString executable_;
    QString modelPath_;
    QString lastError_;
    QProcess process_;
    int crashCount_ = 0;
    int inferTimeoutMs_ = kInferTimeoutMs;
    // 方案 §4.3：trend-mlp 超时/崩溃只能降级，不能让本轮迟到的响应被下一次
    // 请求当成本轮结果。请求体带 id，响应回显；不匹配即丢弃。
    int requestSeq_ = 0;
};

}  // namespace hypervisor
