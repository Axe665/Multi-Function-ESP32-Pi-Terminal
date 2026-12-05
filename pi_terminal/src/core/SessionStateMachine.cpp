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

// 13 个状态与显式出边；每态另有一条自环（构造时统一追加）。
// 这是状态机的**单一真值源**：request() 的合法性判定与 QStateMachine 的
// 转移表都由它生成，避免「调用方状态集」与「状态机状态集」再次分叉。
// deviceDirect=true 的机器多一条 attached→ready：设备直连模块（自带业务
// 服务端）没有包要下载、没有插件要加载，attach 完成即可用。插件模块那条
// 路径**不能**开这条边——否则「跳过验证直接 ready」就成了合法迁移。
QHash<QString, QStringList> stateEdges(bool deviceDirect) {
    QHash<QString, QStringList> edges{
        {"attached", {"connecting", "error", "disconnecting"}},
        {"connecting", {"downloading_package", "awaiting_trust", "ready",
                        "contact_detached", "data_lost", "error", "disconnecting"}},
        {"downloading_package", {"verifying_package", "installing_package", "awaiting_trust",
                                 "loading_plugin", "data_lost", "error", "disconnecting"}},
        {"verifying_package", {"downloading_package", "installing_package", "awaiting_trust",
                               "loading_plugin", "data_lost", "error", "disconnecting"}},
        // 安装到只读模块目录（ConnectionManager::install() 调 package_tool/helper）。
        // 安装失败走 error、掉线走 data_lost、用户断开走 disconnecting。
        {"installing_package", {"loading_plugin", "awaiting_trust", "data_lost",
                                "error", "disconnecting"}},
        {"awaiting_trust", {"loading_plugin", "data_lost", "error", "disconnecting"}},
        {"loading_plugin", {"ready", "data_lost", "error", "disconnecting"}},
        {"ready", {"contact_detached", "data_lost", "error", "disconnecting"}},
        {"contact_detached", {"ready", "data_lost", "error", "disconnecting"}},
        {"data_lost", {"ready", "contact_detached", "downloading_package", "verifying_package",
                       "installing_package", "awaiting_trust", "loading_plugin", "error",
                       "disconnecting"}},
        // error 是「这一次尝试失败」，不是终态：重新 attach /
        // 重新给出已验签的包时，会话会直接从 error 走到 downloading_package
        // 或 awaiting_trust。少了这两条边，一次 ABI/manifest 失败就会把会话
        // 永久钉死在 error，连重试都进不去（只能重启宿主）。
        {"error", {"connecting", "downloading_package", "awaiting_trust",
                   "loading_plugin", "disconnecting"}},
        {"disconnecting", {"unloading"}}, {"unloading", {"closed"}}, {"closed", {}}
    };
    if (deviceDirect) {
        // 设备直连模块有两种收尾：没有插件包时直接 ready（宿主内置页面），
        // 有预装/下载的插件包时要经过标准加载链（loading_plugin → ready）。
        // 它不是「插件模块跳过验证」，因为包本身仍要过 manifest 校验。
        edges[QStringLiteral("attached")].append(QStringLiteral("ready"));
        edges[QStringLiteral("attached")].append(QStringLiteral("loading_plugin"));
        edges[QStringLiteral("attached")].append(QStringLiteral("awaiting_trust"));
    }
    return edges;
}
}  // namespace

SessionStateMachine::SessionStateMachine(QObject *parent, bool deviceDirect)
    : QObject(parent), deviceDirect_(deviceDirect) {
    // All transport callbacks are serialized onto this machine's event queue.
    const auto edges = stateEdges(deviceDirect_);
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
    const auto edges = stateEdges(deviceDirect_);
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
