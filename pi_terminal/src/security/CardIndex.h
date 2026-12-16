#pragma once
#include <QByteArray>
#include <QString>
#include <QVector>

namespace security {


// T-08：桥板上报 UID 索引后的「选中哪个用户」匹配逻辑。
//
// 宿主不再接收或派生原始 UID：桥板用宿主在 PBR 认证后下发的 uid_index.key，
// 按与 pi_terminal/src/protocol/uid_index.cpp 相同的算法算出 32 字节索引再上报。
// 本文件只做索引 → 用户的查询/绑定/撤销；匹配结果不含原始 UID。
class UserDatabase;

// 匹配结果。raw UID 不出现在任何返回值里。
struct CardMatch {
    enum class Verdict {
        Matched,      // 找到唯一归属用户，只可跳到 PIN 页
        NoMatch,      // 索引不属于任何用户（或全部挂失）
        IndexRejected // 索引非法：长度不是 32 字节，失败关闭
    };
    Verdict verdict = Verdict::IndexRejected;
    QString userId;
};

// 绑卡窗口：已登录 + 重验 PIN 后开放 30 秒单次（f-day1 §2）。
class CardBindingWindow {
public:
    void open(qint64 nowMs);
    bool isOpen(qint64 nowMs) const;
    // 单次：消费后立即关闭，不能连绑两张。
    bool consume(qint64 nowMs);
    void close() { openedAtMs_ = -1; }

private:
    qint64 openedAtMs_ = -1;
    static constexpr qint64 kWindowMs = 30 * 1000;
};

}  // namespace security
