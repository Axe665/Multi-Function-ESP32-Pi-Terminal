#pragma once
#include <QStateMachine>
#include <QString>

class SessionStateMachine : public QObject {
    Q_OBJECT
public:
    // deviceDirect=true：设备直连模块（自带业务服务端）的会话，多一条
    // attached→ready（没有包要下载、没有插件要加载）。插件模块必须用默认值，
    // 否则「跳过验证直接 ready」会被状态机当成合法迁移放行。
    explicit SessionStateMachine(QObject *parent = nullptr, bool deviceDirect = false);
    // 把一次状态迁移请求投递给状态机。
    // 返回 false 表示**事件没有进入状态机**：目标态未注册，或从当前（含已排队）
    // 状态没有合法边。调用方必须显式处理这个结果（记日志/兜底），不得假定
    // 状态已经改变——QStateMachine 对无匹配转移的事件是静默丢弃的。
    bool request(const QString &state, const QString &message);
    // 已确认的当前状态（由 changed 信号同步维护）。
    QString currentState() const { return current_; }
signals:
    void changed(QString state, QString message);
private:
    QStateMachine machine_;
    QString current_ = QStringLiteral("attached");
    // 已投递但尚未被状态机确认的最后一个目标态。连续 request 时以它为基准
    // 做边检查，保证判定顺序与 QStateMachine 的事件处理顺序一致。
    QString queued_ = QStringLiteral("attached");
    bool deviceDirect_ = false;
};
