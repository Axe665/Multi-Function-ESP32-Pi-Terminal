#pragma once

#include <QTimer>

#include <QObject>
#include <QVariantList>
#include <QVariantMap>

#include "security/ModuleUseGate.h"

class HypervisorClient;

namespace security {
class SessionManager;
class DeviceBindingManager;
}

// 模块页的 user-side 建议入口（方案 §4.5）。
//
// 模块页拿到的只有这个对象：不能接触数据库、user_id、subjects 或 IPC。
// 作用域固定为“当前登录用户 + 本模块 module_id”，由宿主在加载页面时绑定。
//
// QML 用法：
//   appAdvice.request({ record: "measurement.blood_pressure", windowMs: 86400000 })
//   Connections { target: appAdvice; function onAdviceReady(requestId, items) { ... } }
class ModuleAdviceApi : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool ready READ ready NOTIFY stateChanged)
    Q_PROPERTY(QString status READ status NOTIFY stateChanged)
    Q_PROPERTY(QString lastError READ lastError NOTIFY stateChanged)
    Q_PROPERTY(int moduleId READ moduleId NOTIFY stateChanged)
    // 当前模块的历史建议（只读，按 module_id 过滤；数据来自 daemon advice.history）。
    Q_PROPERTY(QVariantList history READ history NOTIFY historyChanged)

public:
    explicit ModuleAdviceApi(HypervisorClient *client, QObject *parent = nullptr);

    bool ready() const { return ready_; }
    QString status() const { return status_; }
    QString lastError() const { return lastError_; }
    int moduleId() const { return moduleId_; }

    // 由 ModulePageHost 在加载页面时绑定当前模块。
    Q_INVOKABLE void setModuleId(int moduleId);
    // 登录/锁屏切换时由宿主更新；ready=false 时 request 一律失败。
    void setSessionReady(bool ready);
    // 访问门控上下文（§4）：未注入时默认拒绝；按 deviceUid + module_instance 授权。
    void setSessionManager(security::SessionManager *session);
    void setDeviceBinding(security::DeviceBindingManager *binding);
    void setDeviceUid(const QString &deviceUid);
    void setModuleInstance(const QString &instance);
    security::ModuleUseGate::Decision accessDecision(
        security::ModuleUseGate::Purpose purpose = security::ModuleUseGate::Purpose::Foreground) const;

    // options: { record: QString, windowMs: int }；windowMs 只接受 5m/1h/24h，
    // 其他值退回 5m（方案 §4.5 的 7 天示例是基线口径，不是窗口本身）。
    Q_INVOKABLE void request(const QVariantMap &options);
    Q_INVOKABLE void clear();

    // 方案 §4.5：payload = {items:[...], source:"local"|"api"}。
    static QVariantMap advicePayload(const QVariantList &items, const QString &source);

    QVariantList history() const { return history_; }
    // 从 daemon 拉一次历史（宿主会按 module_id 过滤后写入 history）。
    Q_INVOKABLE void loadHistory();

signals:
    void stateChanged();
    void adviceReady(const QString &requestId, const QVariantMap &payload);
    void adviceFailed(const QString &requestId, const QString &errorCode);
    void historyChanged();

private:
    void onAdviceCompleted(int moduleId, const QVariantList &items, const QString &source,
                           const QString &errorCode);
    void finishPending(const QString &requestId, const QString &errorCode);
    void refreshHistoryFromClient();
    void setState(const QString &status, const QString &error = {});
    bool accessAllowed() const;
    // 授权被撤销/锁屏等门控变化时重新计算 ready 并结束在途请求。
    void refreshAccessState();

    HypervisorClient *client_ = nullptr;
    security::ModuleUseGate gate_;
    QString deviceUid_;
    QString moduleInstance_;
    int moduleId_ = 0;
    bool sessionReady_ = false;
    bool pending_ = false;
    bool ready_ = false;
    QString status_ = QStringLiteral("unavailable");
    QString lastError_;
    QString pendingRequestId_;
    QString pendingRecord_;
    QVariantList history_;
    // 请求超时兜底：老实现里「生成中…」没有出口，上游一旦不回调（daemon 忙、
    // 建议为空、事件被过滤）页面就永久停在加载态。
    QTimer requestTimeout_;
};
