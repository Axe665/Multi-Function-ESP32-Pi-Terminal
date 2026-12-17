#include "SessionStateMachine.h"
#include <QAbstractTransition>
#include <QState>
#include <QHash>
#include <QTimer>
#include <functional>

namespace {
const auto eventType = static_cast<QEvent::Type>(QEvent::registerEventType());
struct StateEvent : QEvent {
    QString target, message;
    StateEvent(QString target, QString message) : QEvent(eventType), target(target), message(message) {}
};
class Transition : public QAbstractTransition {
public:
    QString target;
    std::function<void(const StateEvent &)> apply;
    bool eventTest(QEvent *event) override {
        return event->type() == eventType && static_cast<StateEvent *>(event)->target == target;
    }
    void onTransition(QEvent *event) override { apply(*static_cast<StateEvent *>(event)); }
};

// 14 个状态与显式出边；每态另有一条自环（构造时统一追加）。
// 这是状态机的**单一真值源**：request() 的合法性判定与 QStateMachine 的
// 转移表都由它生成，避免「调用方状态集」与「状态机状态集」再次分叉。
QHash<QString, QStringList> stateEdges() {
    QHash<QString, QStringList> edges{
        {"attached", {"connecting", "error", "disconnecting", "manual_disconnected"}},
        {"connecting", {"downloading_package", "awaiting_trust", "ready",
                        "contact_detached", "data_lost", "error", "disconnecting",
                        "manual_disconnected"}},
        {"downloading_package", {"verifying_package", "installing_package", "awaiting_trust",
                                 "loading_plugin", "data_lost", "error", "disconnecting",
                                 "manual_disconnected"}},
        {"verifying_package", {"downloading_package", "installing_package", "awaiting_trust",
                               "loading_plugin", "data_lost", "error", "disconnecting",
                               "manual_disconnected"}},
        // 安装到只读模块目录（ConnectionManager::install() 调 package_tool/helper）。
        // 安装失败走 error、掉线走 data_lost、用户断开走 disconnecting。
        {"installing_package", {"loading_plugin", "awaiting_trust", "data_lost",
                                "error", "disconnecting", "manual_disconnected"}},
        {"awaiting_trust", {"loading_plugin", "data_lost", "error", "disconnecting",
                            "manual_disconnected"}},
        {"loading_plugin", {"ready", "data_lost", "error", "disconnecting",
                            "manual_disconnected"}},
        {"ready", {"contact_detached", "data_lost", "error", "disconnecting",
                   "manual_disconnected"}},
        {"contact_detached", {"ready", "data_lost", "error", "disconnecting",
                              "manual_disconnected"}},
        // data_lost → connecting：链路切换/重试时（如切到 LAN 需申请热点）允许显式
        // 回到“正在连接”，不必等 session_ready 才更新卡片。
        {"data_lost", {"ready", "contact_detached", "connecting", "downloading_package",
                       "verifying_package", "installing_package", "awaiting_trust",
                       "loading_plugin", "error", "disconnecting", "manual_disconnected"}},
        // error 是「这一次尝试失败」，不是永久终态：重新 attach /
        // 重新给出已验签的包时，会话会直接从 error 走到 downloading_package
        // 或 awaiting_trust。少了这两条边，一次 ABI/manifest 失败就会把会话
        // 永久钉死在 error，连重试都进不去（只能重启宿主）。
        // 物理重插时，如果插件已加载、无线会话仍活着，只被一次协议帧错误
        // （INVALID_MESSAGE）打断，则允许 error→ready 原地恢复，不重建会话。
        {"error", {"ready", "connecting", "downloading_package", "awaiting_trust",
                   "loading_plugin", "disconnecting", "manual_disconnected"}},
        // 手动断开（契约 §1.1）：卡片保留为「已断开」，直到用户点“连接”或物理
        // 重新插拔 → connecting；配置变更/停止会话走 disconnecting 才能卸载。
        {"manual_disconnected", {"connecting", "disconnecting"}},
        {"disconnecting", {"unloading"}}, {"unloading", {"closed"}}, {"closed", {}}
    };
    return edges;
}
}  // namespace

SessionStateMachine::SessionStateMachine(QObject *parent)
    : QObject(parent) {
    // All transport callbacks are serialized onto this machine's event queue.
    const auto edges = stateEdges();
    QHash<QString, QState *> states;
    for (auto it = edges.begin(); it != edges.end(); ++it) states[it.key()] = new QState(&machine_);
    for (auto it = edges.begin(); it != edges.end(); ++it) {
        auto targets = it.value(); targets.append(it.key());
        for (const auto &target : targets) {
            auto *transition = new Transition;
            transition->target = target; transition->setTargetState(states[target]);
            transition->apply = [this](const StateEvent &e) {
                current_ = e.target;
                queued_ = e.target;
                emit changed(e.target, e.message);
            };
            states[it.key()]->addTransition(transition);
        }
    }
    machine_.setInitialState(states["attached"]); machine_.start();
}

bool SessionStateMachine::request(const QString &state, const QString &message) {
    const auto edges = stateEdges();
    if (!edges.contains(state)) {
        qWarning().noquote() << "state machine: unknown state" << state << "-" << message;
        return false;
    }
    // 以「已排队的最后一个目标态」为基准做边检查：postEvent 是异步的，
    // 连续两次 request 之间 current_ 还没更新，用 current_ 会误拒合法边。
    const QString from = queued_.isEmpty() ? current_ : queued_;
    const bool selfLoop = (from == state);
    if (!selfLoop && !edges.value(from).contains(state)) {
        qWarning().noquote() << "state machine: illegal transition" << from << "->" << state
                             << "-" << message;
        return false;
    }
    if (!machine_.isRunning()) {
        // 构造函数 start() 之前的极端情况：下一轮事件循环再试，不丢请求。
        QTimer::singleShot(0, this, [this, state, message] { request(state, message); });
        return true;
    }
    queued_ = state;
    machine_.postEvent(new StateEvent(state, message));
    return true;
}
