#pragma once

#include <QDeadlineTimer>
#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QVector>

#include <functional>
#include <utility>

// 方案 §4.1：宿主侧 HyperVisor IPC 的挂起请求表。
//
// 为什么单独抽出来：这张表原来直接存 `std::function`，而调用方（report.now /
// privacy.delete）用**栈上**的 QEventLoop + `[&]` 捕获本地变量等结果。5 s 超时后
// 函数返回、栈帧销毁，回调却还躺在成员表里 —— 迟到的响应通过 `[&]` 写已析构的
// 栈内存（UAF，P1）。修法有两层，这一层负责「请求本身有生命周期」：
//
//   - 每个请求带 deadline（QDeadlineTimer，单调时钟；墙钟跳变不影响判定）；
//   - take() 取出前先判过期：过期条目被移除、记入「迟到 id」集合，返回 false，
//     调用方必须丢弃该响应而不是执行回调；
//   - 迟到 id 有界（kMaxLateIds）：onReadyRead 必须先问 consumeLate()，否则超时
//     响应会被当成 daemon 的主动推送帧（night advice / advice push）处理；
//   - takeExpired() 供宿主定时清扫，把过期回调以 TIMEOUT 收尾，避免在 daemon
//     静默（不响应）时请求表无界增长、并把 busy_ 之类的调用方状态永久卡住。
//
// 只依赖 Qt Core，hypervisor_test 可以直接对「超时后迟到响应被忽略」做回归，
// 不需要构造完整 HypervisorClient（那要起 socket 与整个 core 库）。
class HypervisorRequestTable {
public:
    using Callback = std::function<void(const QJsonObject &)>;

    // 迟到 id 的保留上限：只需覆盖「超时之后响应仍在路上」的短窗口。
    static constexpr int kMaxLateIds = 64;
    // 调用方不指定时的默认等待时间，与旧实现里 reportNow 的 5 s 口径一致。
    static constexpr int kDefaultTimeoutMs = 5000;

    // 开始计时。timeoutMs <= 0 时用 kDefaultTimeoutMs。
    void insert(const QString &id, Callback callback, int timeoutMs = kDefaultTimeoutMs);

    // 未过期：取出回调并返回 true（此后 id 不再属于本表）。
    // 已过期：移除条目、记入迟到集合、返回 false —— 调用方必须丢弃该响应。
    bool take(const QString &id, Callback *callback);

    // 清扫：移除并返回所有已过期请求的回调（由宿主以 TIMEOUT 失败收尾）。
    QVector<Callback> takeExpired();

    // 响应到达时先问：这个 id 是不是「已超时摘掉」的？是则整帧丢弃。
    bool consumeLate(const QString &id);

    void erase(const QString &id);
    void clear();
    int size() const { return entries_.size(); }

private:
    struct Entry {
        Callback callback;
        QDeadlineTimer deadline;
    };

    void rememberLate(const QString &id);

    QHash<QString, Entry> entries_;
    // 有界 FIFO：容量上限足够覆盖「超时 → 响应到达」的窗口，又不会无界增长。
    QVector<QString> lateIds_;
};

inline void HypervisorRequestTable::insert(const QString &id, Callback callback, int timeoutMs)
{
    if (id.isEmpty()) return;
    const int ms = timeoutMs > 0 ? timeoutMs : kDefaultTimeoutMs;
    // 同一 id 不会重复插入（hypervisor::ipc::newId 唯一），但迟到集合里若恰好
    // 有同名 id（调用方复用 id 的极端情况）必须先清掉，否则新请求的首个响应
    // 会被 consumeLate() 误吞。
    lateIds_.removeAll(id);
    entries_.insert(id, Entry{std::move(callback), QDeadlineTimer(ms)});
}

inline bool HypervisorRequestTable::take(const QString &id, Callback *callback)
{
    if (callback) *callback = Callback{};
    auto it = entries_.find(id);
    if (it == entries_.end()) return false;
    if (it->deadline.hasExpired()) {
        entries_.erase(it);
        rememberLate(id);
        return false;
    }
    if (callback) *callback = std::move(it->callback);
    entries_.erase(it);
    return true;
}

inline QVector<HypervisorRequestTable::Callback> HypervisorRequestTable::takeExpired()
{
    QVector<Callback> expired;
    QVector<QString> ids;
    ids.reserve(entries_.size());
    for (auto it = entries_.cbegin(); it != entries_.cend(); ++it) {
        if (it->deadline.hasExpired()) ids.append(it.key());
    }
    for (const QString &id : ids) {
        auto it = entries_.find(id);
        if (it == entries_.end()) continue;
        rememberLate(id);
        expired.append(std::move(it->callback));
        entries_.erase(it);
    }
    return expired;
}

inline bool HypervisorRequestTable::consumeLate(const QString &id)
{
    const qsizetype index = lateIds_.indexOf(id);
    if (index < 0) return false;
    lateIds_.removeAt(index);
    return true;
}

inline void HypervisorRequestTable::erase(const QString &id)
{
    entries_.remove(id);
}

inline void HypervisorRequestTable::clear()
{
    entries_.clear();
    lateIds_.clear();
}

inline void HypervisorRequestTable::rememberLate(const QString &id)
{
    if (id.isEmpty()) return;
    lateIds_.removeAll(id);
    lateIds_.append(id);
    while (lateIds_.size() > kMaxLateIds) lateIds_.removeFirst();
}
