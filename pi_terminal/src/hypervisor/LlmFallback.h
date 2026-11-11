#pragma once

#include <QString>

namespace hypervisor {

// 方案 §4.3：低置信度/未知 metric 的本地 LLM 兜底（0.5B 量化模型）。
// 端侧不链接 llama.cpp，而是调用部署方提供的 llama-cli；模型缺失时整层禁用。
// 输出是不可信自由文本，调用方必须先过 redactText + 长度/白名单过滤。
class LlmFallback {
public:
    void setModelPath(const QString &path) { modelPath_ = path.trimmed(); }
    QString modelPath() const { return modelPath_; }

    bool available() const;

    // 同步调用；超时/失败返回空串。默认 8 s（Pi 3B 上 0.5B Q4 的保守上限）。
    QString generate(const QString &prompt, int timeoutMs = 8000) const;

private:
    QString modelPath_;
};

}  // namespace hypervisor
