#pragma once

#include "hypervisor/HypervisorTypes.h"

#include <QJsonObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

namespace hypervisor {

// 方案 §4.3「文案生成」：判断由规则/ONNX 负责，LLM 只把候选建议写成一句中文。
//
// 本类只做端内能自证的部分，不训练、不下载模型：
//   · 输入契约（metric/label/unit/n/mean/std/slope/z/window + 7 天基线 + 规则候选）
//   · 子进程协议（stdin/stdout 行分隔 JSON，{"op":"infer","model":"advice-270m",...}）
//   · 输出校验（40 字 / 数字一致 / 单位匹配 / 禁词；logprob 需真实模型，另计）
//   · 规则模板回退（§10「文案兜底：规则模板（5 句）」）
// 模型文件（Gemma 3 270M Q4_0）与可执行都由部署提供；缺失时 available()=false，
// 调用方直接走模板，不影响 daemon 主循环。
class AdviceTextWriter {
public:
    AdviceTextWriter();
    // 预热：把后端子进程（以及它拉起的 llama-server）提前拉起来。
    // 首次推理的冷启动（加载 81 MB q4 约 5.6 s）不应该算在用户等待里。
    // 由 worker 线程调用；失败只返回 false，不影响规则链路。
    bool warmUp(QString *error = nullptr);
    // 方案 §4.3：端侧输出 ≤40 字、p95 ≤15 s。
    static constexpr int kMaxChars = 40;
    // 方案 §11.2：文案生成 p95 ≤15 s。生成跑在 worker 线程（AdviceAsyncWorker），
    // 主线程不再被阻塞，所以这里按规格给满 15 s；超时才回规则模板。
    // 方案 §11.2 的性能预算是「端侧文案生成（Gemma 3 270M，40 字）p95 ≤ 15 s」。
    // 原值 60 s 是预算的 4 倍：一次卡住的调用会把模型子进程占满一分钟，
    // 夜间批量推理时直接排队。
    // 注意：代码注释曾记录 Pi 3B 实测 17–45 s（UI 全速渲染时 CPU 争抢），
    // 那是**超出预算**的实测，不是可以放宽超时的理由 —— 按文档取 15 s，
    // 超时即回退规则模板（§4.3「超时按取消处理，回退规则建议」）。
    // 若现场确实需要更长时间，应优化模型/降低渲染占用，而不是抬高这个值。
    static constexpr int kDefaultTimeoutMs = 15000;
    // 空候选时模型补的领域建议要求更高的置信度才发（§4.3）。
    // 方案 §4.3：模型 logprob 低于阈值一律回规则模板。
    // 取生成 token 的平均 logprob；exp(-1.2)≈0.30，即平均置信度不足三成不发。
    static constexpr double kDefaultMinLogprob = -1.2;
    static constexpr auto kModelName = "advice-270m";
    // 方案 §4.8：连续 3 次崩溃后本会话不再拉起子进程。
    static constexpr int kMaxCrashes = 3;
    // 方案 §4.1：模型子进程空闲 60 s 退出（mt-hypervisor-model 的形态约定）。
    // 空闲退出：原值 60 s 意味着用户每分钟来一条建议就要重新冷启动
    // （llama-server 加载 81 MB q4 约 5.6 s），叠在推理上就是十几秒起步。
    // 拉到 10 分钟：常驻代价是一份 270M q4 的内存，换来的是连续使用时不冷启动。
    static constexpr int kIdleExitMs = 600000;

    struct Input {
        QString metric;
        QString label;      // 来自 data_schema；缺失时退回 metric
        QString unit;       // 来自 data_schema；缺失时为空（单位校验随之跳过）
        int moduleId = 0;
        WindowFeature window;
        // 个人近 7 天基线：直接用已算好的 z（§4.2 的基线对比结果）。
        double baselineZ = 0.0;
        // 规则候选；为空表示「需要模型补一条领域建议」。
        QVector<AdviceItem> candidates;
        QString locale = QStringLiteral("zh");
        // 2026-11-21：判断与措辞分离。规则/ONNX 已经定好「方向」和「风险等级」，
        // 这里显式喂给文案模型，只让它换措辞，不让它从 slope/z 自己推断方向。
        //
        // 依据（10M 迷你模型真机实测）：不喂 trend 时方向正确率 39.2%（基线 32.5%，
        // 等于没学会读 slope）；显式喂 trend+risk 后升到 67.5%，表态样本里 81.8% 正确。
        // 详见 mini-advice-model/_learn/mini-model-2026-11-21.md §13.3。
        //
        // trend 取值与训练数据一致："up" / "down" / "flat"；risk："info" / "watch" / "alert"。
        QString trend;
        QString risk;
    };

    struct Result {
        bool ok = false;
        QString text;
        double confidence = 0.0;
        // ok=false 时的原因，便于 health/审计定位是「后端不可用」还是「校验拒绝」。
        QString rejectReason;
        // 粗粒度来源（既有契约，保留原值以免破坏 AdviceAsyncWorker 日志与既有测试）：
        //   "llm"      = 模型真的写了这句，且通过了 validate() 与 logprob 阈值；
        //   "template" = 任何回退分支（不可用/超时/后端报错/校验拒绝/未验证）。
        QString source;
        // 方案 §4.3「规则 + ONNX 负责判断，LLM 只负责写文案，不能成为建议来源」：
        // 来源必须从返回结构里就能分辨，不能让调用方靠 ok 反推。
        //   "llama"         = 文案确由模型写出（此时 ok=true）；
        //   "rule_template" = 回退规则模板（此时 ok=false，rejectReason 给出原因）。
        // 与 source 的区别：string 值更精确、语义不再与历史取值耦合，用于审计/健康上报。
        QString origin;
    };

    void setBackend(const QString &executable, const QString &modelDir);
    QString executable() const { return executable_; }
    // 本地模型档位："fast"（裁剪版 81 MB，默认）或 "full"（高质量慢速 238 MB）。
    // 默认 fast 的理由：附录 G 的体积区间是「裁剪后 60–90 MB」，full 超出 66%，
    // 且 mt-hypervisor 的 MemoryMax=320M 下 full 首次加载容易触 OOM。
    // 切换会重启常驻子进程；UI 在「智能建议助手 → 本地推理」里改。
    void setModelVariant(const QString &variant);
    QString modelVariant() const { return modelVariant_; }
    // 按档位挑*.gguf；找不到对应文件时退回目录里第一个（兼容旧部署）。
    QString modelPath() const;

    // 可执行存在、且模型目录下有 *.gguf 才算可用。
    // 方案 §4.8：连续 3 次崩溃后，本会话不再拉起子进程。
    bool available() const;
    int crashCount() const { return crashCount_; }
    // 释放常驻子进程（daemon 退出/测试清理用）。
    void shutdown();

    // 一次生成：不可用或校验不过时自动回退模板，Result 里会写明是哪一种。
    Result write(const Input &input, int timeoutMs = kDefaultTimeoutMs);

    // 方案 §4.3 的四条非 logprob 校验；空字符串＝通过，否则返回拒绝原因。
    static QString validate(const QString &text, const Input &input);
    // 方案 §10「规则模板（5 句）」：按 z / slope / 波动挑一句。
    static QString ruleTemplate(const Input &input);
    // 把输入拼成协议里的 input 对象（便于测试与契约核对）。
    static QJsonObject inputToJson(const Input &input);
    // 禁词：诊断、用药、剂量等（§4.3「禁止诊断、用药、剂量措辞」）。
    static QStringList forbiddenWords();

private:
    bool ensureStarted(QString *error);
    // write() 的包装：请求期间停掉空闲计时器，返回后重新计时，
    // 避免「正在推理时被空闲退出打断」。
    Result writeInternal(const Input &input, int timeoutMs);
    QString modelVariant_ = QStringLiteral("fast");
    QJsonObject request(const QJsonObject &message, int timeoutMs, QString *error);

    void noteCrash();
    // 子进程 stderr 必须持续读掉：llama.cpp 每次推理都往 stderr 打日志，
    // 只写不读会让 QProcess 内部缓冲无界增长（长时间运行必然 OOM）。
    // 日志按「行数 + 时间窗」双重限流后转发，避免把 daemon 日志刷满。
    void drainStderr();
    // 杀整个进程组：后端会再拉起 llama-server 之类的孙子进程，
    // 只 kill 直接子进程会把它们留成孤儿（并占住固定端口）。
    void killProcessTree();
    // 空闲 60 s 后优雅退出子进程（方案 §4.1），下次请求由 ensureStarted 重新拉起。
    void armIdleTimer();
    void stopForIdle();

    QString executable_;
    QString modelDir_;
    // 方案 §4.3：可按部署覆盖的 logprob 阈值（ORPI_ADVICE_MIN_LOGPROB）。
    double minLogprob_ = kDefaultMinLogprob;
    QProcess process_;
    int crashCount_ = 0;
    // 子进程已退出但尚未被 waitForFinished 回收时，finished 信号会异步到达；
    // 自己在 kill 前置位，避免「主动 kill」被记成一次崩溃（重复计熔断）。
    bool expectExit_ = false;
    int stderrLines_ = 0;
    int stderrDropped_ = 0;
    qint64 lastStderrLogMs_ = 0;
    QTimer idleTimer_;
};

}  // namespace hypervisor
