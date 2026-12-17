#pragma once

#include <QString>

#include "security/DeviceBinding.h"
#include "security/SessionManager.h"

namespace security {

// 模块访问门控（docs/design/module-ble-transport.md §4）。
//
// 这是主机侧**唯一**的“当前用户能不能使用这台设备实例”判定入口：
//   - 授权范围是 deviceUid + module_instance，不是 module_id；
//   - 审批是使用前提：未审批/待审批/已撤销/无主都拒绝；
//   - 锁屏对前台请求一律拒绝；后台采集与自动建议走 Purpose::Background，
//     已批准用户继续、其余身份仍然拒绝（未登录/访客/mustChangePin 永不采集）；
//   - 每次调用都重新读取全局 device-registry，撤权后无需等缓存失效。
//
// 本头文件刻意做成 header-only：新文件不必改 CMakeLists.txt 的源文件清单，
// 现有 terminal_security / terminal_core 的使用方直接 include 即可得到实现。
class ModuleUseGate {
public:
    enum class State {
        Allowed,
        NotLoggedIn,       // SESSION_REQUIRED
        Guest,             // MODULE_ACCESS_GUEST
        Locked,            // SESSION_LOCKED（仅前台；后台采集对已批准用户继续）
        MustChangePin,     // SESSION_PIN_CHANGE_REQUIRED
        NotApproved,       // MODULE_ACCESS_NOT_APPROVED
        Pending,           // MODULE_ACCESS_PENDING
        Unbound,           // MODULE_ACCESS_UNBOUND
        OwnerUnavailable,  // MODULE_ACCESS_OWNER_UNAVAILABLE
        Revoked            // MODULE_ACCESS_REVOKED
    };

    enum class Purpose {
        Foreground,  // 打开页面、读写页面数据、用户触发的动作/建议
        Background   // 模块后台采集、自动建议（锁屏时已批准用户继续）
    };

    struct Decision {
        State state = State::Unbound;
        QString errorCode;

        bool allowed() const { return state == State::Allowed; }
        bool pending() const { return state == State::Pending; }
        // 是否可以发出/重新发出绑定申请（而不是直接拒绝）。
        bool canRequestAccess() const
        {
            return state == State::NotApproved || state == State::Revoked
                   || state == State::Unbound;
        }
    };

    ModuleUseGate() = default;
    ModuleUseGate(SessionManager *session, DeviceBindingManager *binding)
        : session_(session), binding_(binding)
    {
    }

    void setSessionManager(SessionManager *session) { session_ = session; }
    void setDeviceBinding(DeviceBindingManager *binding) { binding_ = binding; }
    SessionManager *sessionManager() const { return session_; }
    DeviceBindingManager *deviceBinding() const { return binding_; }

    // 按“当前登录用户 + 设备实例”判定一次。没有注入会话/绑定管理器时默认拒绝：
    // 这是 mtcli 等没有批准上下文的调用方必须 fail-closed 的原因。
    Decision check(const QString &deviceUid, int moduleId, const QString &moduleInstance,
                   Purpose purpose = Purpose::Foreground) const
    {
        Decision decision;
        if (!session_ || !binding_) {
            decision.state = State::Unbound;
            decision.errorCode = errorCodeFor(decision.state);
            return decision;
        }
        if (!session_->loggedIn()) {
            decision.state = State::NotLoggedIn;
        } else if (session_->isGuest()) {
            decision.state = State::Guest;
        } else if (purpose == Purpose::Foreground && session_->locked()) {
            decision.state = State::Locked;
        } else if (session_->mustChangePin()) {
            decision.state = State::MustChangePin;
        } else {
            const DeviceBinding::AccessEvaluation access = binding_->evaluateAccess(
                deviceUid, moduleId, moduleInstance, session_->activeUserId(), false);
            switch (access.verdict) {
            case DeviceBinding::AccessVerdict::Allowed:
                decision.state = State::Allowed;
                break;
            case DeviceBinding::AccessVerdict::Pending:
                decision.state = State::Pending;
                break;
            case DeviceBinding::AccessVerdict::Revoked:
                decision.state = State::Revoked;
                break;
            case DeviceBinding::AccessVerdict::Unbound:
                decision.state = State::Unbound;
                break;
            case DeviceBinding::AccessVerdict::OwnerUnavailable:
                decision.state = State::OwnerUnavailable;
                break;
            case DeviceBinding::AccessVerdict::NotApproved:
                decision.state = State::NotApproved;
                break;
            }
        }
        decision.errorCode = errorCodeFor(decision.state);
        return decision;
    }

    // 后台采集/自动建议入口（等价于 Purpose::Background）。
    Decision checkCollection(const QString &deviceUid, int moduleId,
                             const QString &moduleInstance) const
    {
        return check(deviceUid, moduleId, moduleInstance, Purpose::Background);
    }

    // 稳定错误码（契约 §4）。
    static QString errorCodeFor(State state)
    {
        switch (state) {
        case State::Allowed: return {};
        case State::NotLoggedIn: return QStringLiteral("SESSION_REQUIRED");
        case State::Guest: return QStringLiteral("MODULE_ACCESS_GUEST");
        case State::Locked: return QStringLiteral("SESSION_LOCKED");
        case State::MustChangePin: return QStringLiteral("SESSION_PIN_CHANGE_REQUIRED");
        case State::NotApproved: return QStringLiteral("MODULE_ACCESS_NOT_APPROVED");
        case State::Pending: return QStringLiteral("MODULE_ACCESS_PENDING");
        case State::Unbound: return QStringLiteral("MODULE_ACCESS_UNBOUND");
        case State::OwnerUnavailable: return QStringLiteral("MODULE_ACCESS_OWNER_UNAVAILABLE");
        case State::Revoked: return QStringLiteral("MODULE_ACCESS_REVOKED");
        }
        return QStringLiteral("MODULE_ACCESS_UNBOUND");
    }

    static QString stateName(State state)
    {
        switch (state) {
        case State::Allowed: return QStringLiteral("Allowed");
        case State::NotLoggedIn: return QStringLiteral("NotLoggedIn");
        case State::Guest: return QStringLiteral("Guest");
        case State::Locked: return QStringLiteral("Locked");
        case State::MustChangePin: return QStringLiteral("MustChangePin");
        case State::NotApproved: return QStringLiteral("NotApproved");
        case State::Pending: return QStringLiteral("Pending");
        case State::Unbound: return QStringLiteral("Unbound");
        case State::OwnerUnavailable: return QStringLiteral("OwnerUnavailable");
        case State::Revoked: return QStringLiteral("Revoked");
        }
        return QStringLiteral("Unknown");
    }

    // 面向日志/兜底提示的中文原文；QML 侧仍应按错误码本地化。
    static QString messageFor(State state)
    {
        switch (state) {
        case State::Allowed: return {};
        case State::NotLoggedIn: return QStringLiteral("请先登录");
        case State::Guest: return QStringLiteral("访客模式不能使用模块数据");
        case State::Locked: return QStringLiteral("已锁屏，解锁后才能继续");
        case State::MustChangePin: return QStringLiteral("请先修改 PIN");
        case State::NotApproved: return QStringLiteral("该模块尚未获得使用批准");
        case State::Pending: return QStringLiteral("等待设备所有者审批");
        case State::Unbound: return QStringLiteral("该模块实例尚未绑定到任何账户");
        case State::OwnerUnavailable: return QStringLiteral("设备所有者不可用，请联系管理员");
        case State::Revoked: return QStringLiteral("该模块的使用授权已被撤销");
        }
        return QStringLiteral("模块访问被拒绝");
    }

private:
    SessionManager *session_ = nullptr;
    DeviceBindingManager *binding_ = nullptr;
};

}  // namespace security
