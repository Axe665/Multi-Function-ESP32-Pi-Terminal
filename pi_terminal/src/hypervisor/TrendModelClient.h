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
    // 方案 §11.2 写的是「trend-mlp 推理 p95 < 50 ms」，但那条预算对应的是 C++ 常驻
    // 推理；本类接的是 Python 子进程（trend_model_backend.py），解释器启动 +
    // import onnxruntime + InferenceSession 是 10²–10³ ms 量级，50 ms 物理不可达。
    // 按 50 ms 判会让每轮都超时 kill 重拉、反而多付一次启动，所以按实现形态拆两段：
    //   - 首次加载：kStartupTimeoutMs（5 s），覆盖进程拉起与模型加载；
    //   - 稳态单次推理：kInferTimeoutMs，先给宽松默认值，真机实测 p95 后再收敛。
    static constexpr int kInferTimeoutMs = 800;
    static constexpr int kStartupTimeoutMs = 5000;

    void setBackend(const QString &executable, const QString &modelPath);
    bool configured() const { return !executable_.isEmpty(); }
    bool ready() const;
    QString lastError() const { return lastError_; }
    QString executable() const { return executable_; }
    // 单次推理（稳态）的读等待上限。§11.2 的 50 ms 对 Python 后端不可达，这里给
    // 宽松默认值，待真机实测 p95 后再收敛；超时即回规则路径（§4.3）。
    void setInferTimeoutMs(int timeoutMs);
    int inferTimeoutMs() const { return inferTimeoutMs_; }

    // 返回 <0 表示不可用；否则是 0..1 的趋势分。
    double score(const QString &metric, int moduleId, const QJsonObject &windows);
    void shutdown();

private:
    bool ensureStarted();
    void noteCrash();
    // 子进程 stderr 必须持续读掉，否则 QProcess 内部缓冲无界增长。
    void drainStderr();
    // 整组杀：后端子进程若再拉孙子进程，只 kill 直接子进程会留孤儿。
    // expectedExit=true 表示预期退出（超时/切后端/shutdown），不参与熔断；
    // false 表示按真崩溃处理，由 finished 回调统一计数（避免重复计入）。
    void killProcessTree(bool expectedExit = true);

    QString executable_;
    QString modelPath_;
    QString lastError_;
    QProcess process_;
    int crashCount_ = 0;
    int inferTimeoutMs_ = kInferTimeoutMs;
    // 主动 kill 前置位，避免 finished 回调把「预期退出」记成一次崩溃。
    bool expectExit_ = false;
    int stderrLines_ = 0;
    int stderrDropped_ = 0;
    qint64 lastStderrLogMs_ = 0;
    // 方案 §4.3：trend-mlp 超时/崩溃只能降级，不能让本轮迟到的响应被下一次
    // 请求当成本轮结果。请求体带 id，响应回显；不匹配即丢弃。
    int requestSeq_ = 0;
};

}  // namespace hypervisor
