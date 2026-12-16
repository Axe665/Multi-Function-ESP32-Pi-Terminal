import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 设备绑定的三处弹窗（_feat-device-binding/设计.md §4.3 / §4.4 / §6）。
//
// 触发源：
//   - connectionManager.deviceBindingConflict → 「已被他人/管理员绑定」，只能发送绑定请求；
//   - connectionManager.deviceBindingGuestBlocked → 访客提示（访客不能使用模块数据）；
//   - deviceBindingUi.pendingBindingRequests 中的 pending 项（登录后）→ 有效所有者逐条审批。
//
// 三条硬约束：
//   1) 同一时刻只显示一个绑定弹窗：统一进 queue，由 presentNext() 串行弹出；
//   2) 不抢焦点、不打断正在进行的连接：Popup 不设 focus、不强制 activeFocus；
//      审批是使用前提：未审批时模块页/数据接口/动作由后端拒绝，不提供「仅本次使用」；
//   3) 不按时间戳判断「是否刚弹过」：历史上一闪而过的根因是把时间戳打在
//      Popup.onOpened 上，这里只在信号/属性变化时入队，不在 onOpened 里做判定。
Item {
    id: root
    objectName: "deviceBindingDialogs"

    // "" / "conflict" / "guest" / "approval"
    readonly property string activeDialog: conflictPopup.opened ? "conflict"
        : guestPopup.opened ? "guest"
        : approvalPopup.opened ? "approval" : ""
    property var queue: []
    property var conflictArgs: null
    property var guestArgs: null
    property var approvalRequests: []
    // 锁屏/未登录时到达的绑定信号先存着，登录解锁后再弹：锁屏上弹会把设备名
    // 与绑定归属暴露给路过的人。
    property var deferredConflict: null
    property var deferredGuest: null

    function enqueue(kind, args) {
        // 同一设备正在显示时不再排队：重复 attach 会再次触发 conflict，
        // 重复弹窗会打断用户正在做的那次选择。
        if (kind === "conflict" && args && conflictPopup.opened && conflictArgs
                && conflictArgs.deviceUid === args.deviceUid)
            return
        for (let i = 0; i < queue.length; ++i) {
            const queued = queue[i]
            if (queued.kind !== kind) continue
            // 访客/审批同类只排一次；冲突按设备去重（不同设备可以各弹一次）。
            if (kind === "conflict" && args && queued.args && queued.args.deviceUid === args.deviceUid)
                return
            if (kind !== "conflict") return
        }
        queue.push({ kind: kind, args: args })
        Qt.callLater(presentNext)
    }

    function presentNext() {
        if (activeDialog !== "") return
        while (queue.length > 0) {
            const item = queue.shift()
            if (item.kind === "conflict") {
                conflictArgs = item.args
                conflictPopup.open()
                return
            }
            if (item.kind === "guest") {
                guestArgs = item.args
                guestPopup.open()
                return
            }
            if (item.kind === "approval") {
                // 快照：处理期间 manager 可能又发 pendingChanged，不能把用户正在
                // 看的列表替换掉；已处理项从本地快照移除。
                // pendingBindingRequests 同时包含 approved（设置页里「撤销」用），
                // 审批弹窗只处理 status==="pending"。
                const snapshot = (deviceBindingUi.pendingBindingRequests || []).filter(
                    function(request) { return request.status === "pending" })
                if (snapshot.length === 0) continue
                approvalRequests = snapshot
                approvalPopup.open()
                return
            }
        }
    }

    function dialogClosed() {
        Qt.callLater(presentNext)
    }

    function handleConflict(args) {
        if (!sessionManager.loggedIn || sessionManager.locked) {
            deferredConflict = args
            return
        }
        // 访客不该收到 conflict（attach 判定应先给 GuestBlocked）；真收到时也
        // 不弹「已被他人绑定」——访客看到归属信息没有意义。
        if (sessionManager.guestSession) return
        enqueue("conflict", args)
    }

    function handleGuest(args) {
        if (!sessionManager.loggedIn || sessionManager.locked) {
            deferredGuest = args
            return
        }
        if (!sessionManager.guestSession) return
        enqueue("guest", args)
    }

    function flushDeferred() {
        if (!sessionManager.loggedIn || sessionManager.locked) return
        const conflict = deferredConflict
        deferredConflict = null
        if (conflict && !sessionManager.guestSession) enqueue("conflict", conflict)
        const guest = deferredGuest
        deferredGuest = null
        if (guest && sessionManager.guestSession) enqueue("guest", guest)
    }

    // 登录后（非访客、未锁屏）才能弹审批：锁屏上弹审批会把他人设备名暴露给
    // 路过的人，也不符合「登录时提示」的语义。登出/切访客/锁屏时收起未处理完的
    // 弹窗——请求仍在全局注册表里 pending，下次登录还会弹。
    function maybeShowApproval() {
        flushDeferred()
        if (!sessionManager.loggedIn || sessionManager.locked || sessionManager.guestSession) {
            if (approvalPopup.opened) approvalPopup.close()
            approvalRequests = []
            return
        }
        const pending = (deviceBindingUi.pendingBindingRequests || []).filter(
            function(request) { return request.status === "pending" })
        if (pending.length === 0) return
        if (approvalPopup.opened) return
        enqueue("approval", null)
    }

    function conflictMessage() {
        const args = conflictArgs || {}
        if (args.ownerIsAdmin)
            return I18n.t("此模块已被管理员绑定。发送绑定请求后，需管理员审批；审批通过前不能打开模块页面，也不能读写模块数据或执行动作。")
        const name = String(args.ownerDisplayName || "").trim()
        const who = name.length > 0 ? name : I18n.t("其他用户")
        return I18n.t("此模块已被 ") + who + I18n.t(" 绑定。发送绑定请求后，需对方审批；审批通过前不能打开模块页面，也不能读写模块数据或执行动作。")
    }

    function resolveRequest(requestId, approve) {
        if (approve) deviceBindingUi.approveBindingRequest(requestId)
        else deviceBindingUi.rejectBindingRequest(requestId)
        // 失败（requestId 过期/注册表被改）时保留该条并显示错误码，用户可重试。
        if (deviceBindingUi.lastActionError.length > 0) return
        const next = []
        for (let i = 0; i < approvalRequests.length; ++i)
            if (approvalRequests[i].id !== requestId) next.push(approvalRequests[i])
        approvalRequests = next
        if (approvalRequests.length === 0) approvalPopup.close()
    }

    Connections {
        target: connectionManager
        function onDeviceBindingConflict(deviceUid, ownerDisplayName, ownerIsAdmin, moduleId) {
            root.handleConflict({ deviceUid: deviceUid, ownerDisplayName: ownerDisplayName,
                                  ownerIsAdmin: ownerIsAdmin, moduleId: moduleId })
        }
        function onDeviceBindingGuestBlocked(deviceUid, moduleId) {
            root.handleGuest({ deviceUid: deviceUid, moduleId: moduleId })
        }
    }

    Connections {
        target: deviceBindingUi
        function onPendingBindingRequestsChanged() { root.maybeShowApproval() }
    }

    Connections {
        target: sessionManager
        // 登录/解锁/切用户后补弹一次：登录瞬间 QML 可能还在锁屏遮罩后面。
        function onChanged() { root.maybeShowApproval() }
    }

    // ---- 1. 已被他人绑定（§4.3）：只能发送绑定请求（审批是使用前提）----
    Popup {
        id: conflictPopup
        objectName: "deviceBindingConflictPopup"
        parent: Overlay.overlay
        anchors.centerIn: Overlay.overlay
        modal: true
        dim: true
        closePolicy: Popup.NoAutoClose
        padding: Theme.gap
        width: Math.min(560 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        // 显式高度：不设的话 Popup 会从 contentItem 的 implicitHeight 反推，
        // 而内容里有按宽度换行的说明文字，360×640 下报
        // "Popup: Binding loop detected for property implicitHeight"。
        // 标题 + 最多四行说明 + 按钮行，320 足够；更长的说明在 CarText 里 wrap。
        height: Math.min(parent ? parent.height - Theme.gap * 4 : 560,
                         320 * Theme.scaleFactor)
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: Theme.outline
            border.width: 1
        }
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            CarText {
                objectName: "deviceBindingConflictTitle"
                Layout.fillWidth: true
                heading: true
                text: I18n.t("设备绑定提醒")
            }
            CarText {
                objectName: "deviceBindingConflictMessage"
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                subdued: true
                fontPixelSize: Theme.fontLabel
                text: root.conflictMessage()
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Item { Layout.fillWidth: true }
                CarButton {
                    iconName: "close"
                    compact: true
                    objectName: "deviceBindingDismiss"
                    text: I18n.t("关闭")
                    onClicked: conflictPopup.close()
                }
                CarButton {
                    iconName: "send"
                    compact: true
                    objectName: "deviceBindingRequestAccess"
                    text: I18n.t("发送绑定请求")
                    accent: true
                    onClicked: {
                        const args = root.conflictArgs || {}
                        if (args.deviceUid)
                            connectionManager.requestModuleBinding(args.deviceUid, args.moduleId)
                        conflictPopup.close()
                    }
                }
            }
        }
        onClosed: root.dialogClosed()
    }

    // ---- 2. 访客提示（§6）：仅「知道了」 ----
    Popup {
        id: guestPopup
        objectName: "deviceBindingGuestPopup"
        parent: Overlay.overlay
        anchors.centerIn: Overlay.overlay
        modal: true
        dim: true
        closePolicy: Popup.NoAutoClose
        padding: Theme.gap
        width: Math.min(520 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: Theme.outline
            border.width: 1
        }
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            CarText {
                objectName: "deviceBindingGuestTitle"
                Layout.fillWidth: true
                heading: true
                text: I18n.t("访客模式无法保存设备绑定")
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                subdued: true
                fontPixelSize: Theme.fontLabel
                text: I18n.t("访客会话不能使用模块数据，也不会保存绑定记录。请登录后由设备所有者审批。")
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Item { Layout.fillWidth: true }
                CarButton {
                    objectName: "deviceBindingGuestAck"
                    text: I18n.t("知道了")
                    accent: true
                    onClicked: guestPopup.close()
                }
            }
        }
        onClosed: root.dialogClosed()
    }

    // ---- 3. 首位用户审批（§4.4）：逐条允许 / 拒绝 ----
    Popup {
        id: approvalPopup
        objectName: "deviceBindingApprovalPopup"
        parent: Overlay.overlay
        anchors.centerIn: Overlay.overlay
        modal: true
        dim: true
        closePolicy: Popup.NoAutoClose
        padding: Theme.gap
        width: Math.min(640 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: Theme.outline
            border.width: 1
        }
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            CarText {
                objectName: "deviceBindingApprovalTitle"
                Layout.fillWidth: true
                heading: true
                text: I18n.t("设备绑定请求")
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                subdued: true
                fontPixelSize: Theme.fontCaption
                text: I18n.t("以下用户请求使用你作为设备所有者/启用管理员可管理的设备。允许后，对方下次插入该设备时可自动连接；拒绝则保持未授权。")
            }
            Flickable {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(requestColumn.implicitHeight, 320 * Theme.scaleFactor)
                contentHeight: requestColumn.implicitHeight
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                flickableDirection: Flickable.VerticalFlick
                ColumnLayout {
                    id: requestColumn
                    width: parent.width
                    spacing: Theme.gap / 2
                    Repeater {
                        model: root.approvalRequests
                        delegate: Rectangle {
                            required property var modelData
                            Layout.fillWidth: true
                            implicitHeight: requestRow.implicitHeight + Theme.gap
                            radius: Theme.shapeMedium
                            color: Theme.surfaceContainer
                            RowLayout {
                                id: requestRow
                                anchors.fill: parent
                                anchors.margins: Theme.gap / 2
                                spacing: Theme.gap / 2
                                CarText {
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    fontPixelSize: Theme.fontLabel
                                    text: modelData.requesterDisplayName + I18n.t(" 请求绑定 ")
                                          + modelData.deviceLabel
                                }
                                CarButton {
                                    objectName: "deviceBindingReject"
                                    text: I18n.t("拒绝")
                                    onClicked: root.resolveRequest(modelData.id, false)
                                }
                                CarButton {
                                    objectName: "deviceBindingApprove"
                                    text: I18n.t("允许")
                                    accent: true
                                    onClicked: root.resolveRequest(modelData.id, true)
                                }
                            }
                        }
                    }
                }
            }
            CarText {
                Layout.fillWidth: true
                visible: deviceBindingUi.lastActionError.length > 0
                wrapMode: Text.Wrap
                color: Theme.warning
                fontPixelSize: Theme.fontCaption
                text: I18n.t("操作失败：") + deviceBindingUi.lastActionError
            }
        }
        onClosed: root.dialogClosed()
    }
}
