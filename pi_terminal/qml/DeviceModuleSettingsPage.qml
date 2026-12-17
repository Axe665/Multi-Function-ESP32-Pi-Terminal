import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「设备与模块」设置分类页：模块 / 配对 / 绑定 / 诊断 四段。
//
// 内容来自三处旧界面（整页重写，后端调用原样迁移）：
// - 连接管理 → 连接设置 →「模块认证」：securityService.requestedCapabilities /
//   grantCapability / revokeCapability；
// - 连接管理 → 连接设置 →「设备配对与授权」：trustedBridges / revokeBridge、
//   boundCards / revokeCard / revokeAllCards、绑卡窗口与最近操作；
// - 连接管理 → 设备配对绑定：deviceBindingUi.boundDevices / setDeviceAutoConnect /
//   unbindDevice；
// - 用户 → 高级 →「安全状态」里的信任库与槽位：securityStatus.*。
//
// 为什么合并：这四块讲的都是「插在这台机器上的硬件归谁、能做什么」，
// 分成三个整页 + 两个图标入口后，插拔模块的人要在三个页面之间来回跳。
// 运行时操作（打开模块 / 断开 / 重试）仍然留在主界面的「连接管理」，
// 设置页只管授权与归属，两处不重复。
//
// 本页不缓存授权结论：securityService / connectionManager / deviceBindingUi
// 任一变更都整块重建对应段的模型。
ColumnLayout {
    id: root
    objectName: "deviceModuleSettingsPage"

    // 分段数据交给 SettingsPage 的顶部固定栏渲染，这里只负责按 currentIndex 装载内容。
    readonly property var segments: [
        { key: "modules", title: I18n.t("模块"), icon: "s_extension", component: modulesSegment },
        { key: "pairing", title: I18n.t("配对"), icon: "s_shield", component: pairingSegment },
        { key: "bindings", title: I18n.t("绑定"), icon: "s_link", component: bindingsSegment },
        { key: "diag", title: I18n.t("诊断"), icon: "s_activity", component: diagSegment }
    ]

    property alias currentIndex: segmented.currentIndex
    signal segmentActivated(int index)
    onSegmentActivated: function(index) { segmented.currentIndex = index }
    property int segment: 0
    onSegmentChanged: segmented.currentIndex = segment

    // 宿主窗口（Main）：状态文案、错误翻译与「打开模块」都复用主界面的实现。
    property var hostWindow: null
    // 页面是否在前台：只用来开关绑卡倒计时的 Timer。
    property bool active: true
    // 绑卡要输入 PIN，键盘归宿主窗口（Main 的 screenKeyboard）。
    signal keyboardRequested()
    signal keyboardDismissed()

    spacing: Theme.gap

    // 空态行：56 高，文字退一档灰；放在 SettingsSection 里也不会把卡片撑坏。
    component EmptyLine: Item {
        id: empty
        property string text: ""
        width: parent ? parent.width : 0
        implicitHeight: 56
        CarText {
            x: Theme.gap
            anchors.verticalCenter: parent.verticalCenter
            width: empty.width - Theme.gap * 2
            text: empty.text
            color: Theme.onSurfaceVariant
            elide: Text.ElideRight
        }
    }

    // ---------------------------------------------------------------- 后端能力

    // 预览、单测里不一定有这些上下文对象；缺一个就退化成空列表，不报错。
    readonly property bool hasConn: typeof connectionManager !== "undefined" && connectionManager
    readonly property bool hasSecurity: typeof securityService !== "undefined" && securityService
    readonly property bool hasStatus: typeof securityStatus !== "undefined" && securityStatus
    readonly property bool hasBindingUi: typeof deviceBindingUi !== "undefined" && deviceBindingUi
    readonly property bool demoDebug: (typeof demoMode !== "undefined" && demoMode)
                                      ? demoMode.active === true : false
    readonly property bool isAdmin: typeof sessionManager !== "undefined" && sessionManager
                                    && sessionManager.isAdmin
    readonly property bool loggedIn: typeof sessionManager !== "undefined" && sessionManager
                                     && sessionManager.loggedIn

    // ---------------------------------------------------------------- 数据模型

    // 每个模块一项：{ title, stateText, moduleId, caps: [{ capability, granted, moduleId }] }
    property var moduleCards: []
    property var bridgeRows: []
    property var cardRows: []
    property var auditRows: []
    property var slotRows: []
    property string slotStatsText: ""

    // 操作失败就写这里，同一时刻只留一条。
    property string actionMessage: ""

    readonly property int sessionCount: hasConn ? (connectionManager.cards || []).length : 0
    readonly property var devices: hasBindingUi ? deviceBindingUi.boundDevices : []
    readonly property int deviceCount: devices ? devices.length : 0
    // 已批准的其他用户（有效所有者可撤销）：C++ 把 approved 项也放进
    // pendingBindingRequests（带 status 字段），审批弹窗只显示 pending，这里显示 approved。
    readonly property var approvedGrants: {
        var out = []
        if (!root.hasBindingUi) return out
        var rows = deviceBindingUi.pendingBindingRequests || []
        for (var i = 0; i < rows.length; ++i)
            if (rows[i].status === "approved") out.push(rows[i])
        return out
    }

    readonly property var trustRows: hasStatus ? securityStatus.trustRecords : []
    readonly property bool trustHealthy: hasStatus ? securityStatus.trustStoreHealthy : false
    readonly property int trustCount: trustRows ? trustRows.length : 0

    // 行内二次确认：撤销桥板 / 挂失卡片 / 全部挂失 / 解绑设备共用一个待确认键。
    property string pendingAction: ""

    // 绑卡窗口：PIN 确认后打开，刷卡自动关闭。
    property bool bindWindowOpen: false
    property int bindTick: 0

    Component.onCompleted: {
        root.refreshModules()
        root.refreshAuth()
        root.refreshStatus()
        root.syncBindWindow()
    }

    onActiveChanged: if (root.active) {
        root.refreshModules()
        root.refreshAuth()
        root.refreshStatus()
        root.syncBindWindow()
    }

    Connections {
        target: root.hasSecurity ? securityService : null
        function onChanged() {
            root.refreshModules()
            root.refreshAuth()
            root.syncBindWindow()
        }
    }

    Connections {
        target: root.hasConn ? connectionManager : null
        function onCardsChanged() { root.refreshModules() }
    }

    // ---------------------------------------------------------------- 数据读取

    function moduleStateText(card) {
        if (!card) return I18n.t("未认证")
        if (root.hasConn && typeof connectionManager.stateLabel === "function")
            return I18n.t(connectionManager.stateLabel(card.state))
        return I18n.t(card.state || "连接中")
    }

    function refreshModules() {
        if (!root.hasConn) {
            root.moduleCards = []
            return
        }
        var out = []
        var cards = connectionManager.cards || []
        for (var i = 0; i < cards.length; ++i) {
            var card = cards[i]
            var caps = []
            try {
                caps = root.hasSecurity ? securityService.requestedCapabilities(card.moduleId) : []
            } catch (e) {
                console.warn("DeviceModuleSettingsPage: requestedCapabilities failed", e)
                caps = []
            }
            var capRows = []
            for (var c = 0; c < caps.length; ++c) {
                capRows.push({
                    capability: String(caps[c].capability),
                    granted: !!caps[c].granted,
                    moduleId: Number(caps[c].moduleId !== undefined ? caps[c].moduleId : card.moduleId)
                })
            }
            var instance = String(card.instance || "")
            out.push({
                title: String(card.title || I18n.t("模块")) + (instance.length > 0 ? " · " + instance : ""),
                stateText: root.moduleStateText(card),
                moduleId: Number(card.moduleId),
                caps: capRows
            })
        }
        root.moduleCards = out
    }

    function refreshAuth() {
        if (!root.hasSecurity) {
            root.bridgeRows = []
            root.cardRows = []
            root.auditRows = []
            return
        }
        var bridges = []
        var trusted = securityService.trustedBridges() || []
        for (var b = 0; b < trusted.length; ++b) {
            bridges.push({
                bridgeId: String(trusted[b].bridgeId || ""),
                fingerprint: String(trusted[b].fingerprint || "")
            })
        }
        root.bridgeRows = bridges

        var cards = []
        var bound = securityService.boundCards() || []
        for (var c = 0; c < bound.length; ++c) {
            cards.push({
                label: String(bound[c].label || ""),
                // 只拿伪名索引（不是原始 UID）；挂失按索引定位，不涉及卡号明文。
                uidIndexHex: String(bound[c].uidIndexHex || "")
            })
        }
        root.cardRows = cards

        var audits = []
        var recent = securityService.recentAudit(20) || []
        for (var a = 0; a < recent.length && a < 5; ++a) {
            audits.push({
                action: String(recent[a].action || ""),
                result: String(recent[a].result || "")
            })
        }
        root.auditRows = audits
    }

    function refreshStatus() {
        if (!root.hasStatus) {
            root.slotRows = []
            root.slotStatsText = ""
            return
        }
        securityStatus.refresh()
        var rows = []
        var snapshot = securityStatus.slotSnapshot() || []
        for (var i = 0; i < snapshot.length; ++i) {
            var slot = snapshot[i]
            rows.push({
                slotId: slot.slot,
                label: slot.bound ? (slot.deviceId + " · " + slot.generation) : I18n.t("未绑定")
            })
        }
        root.slotRows = rows
        var stats = securityStatus.slotStats()
        if (stats) {
            root.slotStatsText = I18n.t("接受 ") + stats.accepted + " " + I18n.t("拒绝 ") + stats.rejected
                                 + (stats.lastRejection ? " " + stats.lastRejection : "")
        } else {
            root.slotStatsText = ""
        }
    }

    function sessionStateText(card) {
        if (!card) return ""
        var text = (root.hostWindow && typeof root.hostWindow.stateText === "function")
                 ? root.hostWindow.stateText(card.state)
                 : (root.hasConn ? I18n.t(connectionManager.stateLabel(card.state))
                                 : I18n.t(card.state || ""))
        if (card.state === "contact_detached") return text
        return text + (card.contact ? I18n.t("，触点已接入") : I18n.t("，无线会话"))
    }
    function sessionErrorText(card) {
        if (!card || !card.message) return ""
        if (root.hostWindow && typeof root.hostWindow.moduleErrorText === "function")
            return root.hostWindow.moduleErrorText(card.message)
        return card.message
    }

    // ---------------------------------------------------------------- 操作

    function setCapability(moduleId, capability, granted) {
        if (!root.hasSecurity) return
        var ok = granted
                ? securityService.revokeCapability(sessionManager.activeUserId, moduleId, capability)
                : securityService.grantCapability(sessionManager.activeUserId, moduleId, capability)
        if (!ok)
            root.actionMessage = securityService.lastMessage || I18n.t("操作失败")
        else
            root.actionMessage = ""
        root.refreshModules()
    }

    function confirmAction() {
        if (root.pendingAction === "") return
        var key = root.pendingAction
        root.pendingAction = ""
        if (key.indexOf("bridge:") === 0) {
            if (!root.hasSecurity) return
            var fingerprint = key.substring(7)
            if (!securityService.revokeBridge(fingerprint))
                root.actionMessage = securityService.lastMessage || I18n.t("操作失败")
            else
                root.actionMessage = ""
            root.refreshAuth()
        } else if (key.indexOf("card:") === 0) {
            if (!root.hasSecurity) return
            securityService.revokeCard(key.substring(5))
            root.refreshAuth()
        } else if (key === "allcards") {
            if (!root.hasSecurity) return
            securityService.revokeAllCards()
            root.refreshAuth()
        } else if (key.indexOf("unbind:") === 0) {
            if (!root.hasBindingUi) return
            // unbindDevice 是 void：旧代码写 if (!deviceBindingUi.unbindDevice(...))
            // 永远成立，导致解绑成功也报「解除绑定失败」。结果以 C++ 写入的
            // lastActionError / lastActionMessage 为准，列表由 C++ refresh 信号刷新。
            deviceBindingUi.unbindDevice(key.substring(7))
            root.actionMessage = deviceBindingUi.lastActionError.length > 0
                    ? I18n.t("解除绑定失败：") + deviceBindingUi.lastActionError
                    : deviceBindingUi.lastActionMessage
        }
    }

    function syncBindWindow() {
        if (!root.hasSecurity) {
            root.bindWindowOpen = false
            return
        }
        root.bindWindowOpen = securityService.cardBindingRemainingMs() > 0
    }

    function bindRemainingText() {
        // 读一下 tick，让绑定随倒计时刷新。
        var tick = root.bindTick
        if (!root.hasSecurity) return ""
        var ms = securityService.cardBindingRemainingMs()
        return ms > 0 ? I18n.t("剩余 %1 秒").arg(Math.ceil(ms / 1000)) : ""
    }

    function relativeTime(ms) {
        if (!ms || ms <= 0) return I18n.t("从未")
        var diff = Math.max(0, Date.now() - ms)
        if (diff < 60 * 1000) return I18n.t("刚刚")
        if (diff < 3600 * 1000) return Math.floor(diff / 60000) + I18n.t(" 分钟前")
        if (diff < 24 * 3600 * 1000) return Math.floor(diff / 3600000) + I18n.t(" 小时前")
        return Math.floor(diff / (24 * 3600 * 1000)) + I18n.t(" 天前")
    }

    // 250ms 推进绑卡倒计时；窗口过期就把等待弹窗收掉。
    Timer {
        interval: 250
        repeat: true
        running: root.active && root.bindWindowOpen
        onTriggered: {
            root.bindTick += 1
            if (!root.hasSecurity) return
            if (root.bindWindowOpen && securityService.cardBindingRemainingMs() <= 0) {
                root.bindWindowOpen = false
                if (bindWaitingDialog.opened) bindWaitingDialog.close()
            }
        }
    }

    // ---------------------------------------------------------------- 段一：模块

    Component {
        id: modulesSegment
        ColumnLayout {
            spacing: Theme.gap

            // 模块会话：从主页「连接管理」整块搬来（2026-12）。插着/正在连的模块
            // 状态、进度、断开与重试都在这里；「打开模块」仍切到模块应用。
            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("模块会话")
                iconName: "s_extension"

                Repeater {
                    model: root.hasConn ? connectionManager.cardModel : 0
                    delegate: Item {
                        id: sessionCard
                        required property var cardData
                        width: parent ? parent.width : 0
                        implicitHeight: sessionInner.implicitHeight + Theme.gap * 1.5

                        Column {
                            id: sessionInner
                            x: Theme.gap
                            y: Theme.gap * 0.75
                            width: parent.width - Theme.gap * 2
                            spacing: Theme.gap / 2

                            CarText {
                                width: parent.width
                                text: sessionCard.cardData.title || sessionCard.cardData.instance
                                fontPixelSize: Theme.fontState
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                            CarText {
                                width: parent.width
                                text: root.sessionStateText(sessionCard.cardData)
                                fontPixelSize: Theme.fontDesc
                                color: Theme.onSurfaceVariant
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                            CarText {
                                width: parent.width
                                visible: sessionCard.cardData.state === "error"
                                         && root.sessionErrorText(sessionCard.cardData) !== ""
                                text: root.sessionErrorText(sessionCard.cardData)
                                color: Theme.warning
                                fontPixelSize: Theme.fontDesc
                                wrapMode: Text.Wrap
                                maximumLineCount: 3
                                elide: Text.ElideRight
                            }
                            ProgressBar {
                                width: parent.width
                                // 只在「连接中」显示进度：ready / error 时那条满格
                                // 进度条会被误读成"还在加载"。
                                visible: sessionCard.cardData.state !== "ready"
                                         && sessionCard.cardData.state !== "error"
                                value: Math.max(0, Math.min(1,
                                               (sessionCard.cardData.progress || 0) / 100))
                                contentItem: Rectangle {
                                    implicitHeight: 6
                                    radius: 3
                                    color: Theme.raised
                                    Rectangle {
                                        width: parent.width * parent.parent.position
                                        height: parent.height
                                        radius: 3
                                        color: Theme.accent
                                    }
                                }
                            }
                            Row {
                                spacing: Theme.gap / 2
                                SettingsRowAction {
                                    iconName: "s_extension"
                                    label: I18n.t("打开模块")
                                    enabled: sessionCard.cardData.ready === true
                                    onClicked: {
                                        if (root.hostWindow
                                            && typeof root.hostWindow.openModule === "function")
                                            root.hostWindow.openModule(sessionCard.cardData.instance)
                                    }
                                }
                                SettingsRowAction {
                                    iconName: "s_unlink"
                                    label: I18n.t("断开")
                                    // 手动断开后卡片仍保留，改为显示“连接”；连接会走
                                    // connectModule() 恢复自动重连并重新完成当前 lane 认证。
                                    visible: sessionCard.cardData.state !== "manual_disconnected"
                                    onClicked: {
                                        if (root.hasConn)
                                            connectionManager.disconnectModule(
                                                        sessionCard.cardData.instance)
                                    }
                                }
                                SettingsRowAction {
                                    iconName: "s_link"
                                    label: I18n.t("连接")
                                    visible: sessionCard.cardData.state === "manual_disconnected"
                                    onClicked: {
                                        if (root.hasConn)
                                            connectionManager.connectModule(
                                                        sessionCard.cardData.instance)
                                    }
                                }
                                SettingsRowAction {
                                    iconName: "s_refresh"
                                    label: I18n.t("重试")
                                    visible: sessionCard.cardData.state === "error"
                                    onClicked: {
                                        if (root.hasConn)
                                            connectionManager.retry(
                                                        sessionCard.cardData.instance)
                                    }
                                }
                            }
                        }
                    }
                }

                EmptyLine {
                    visible: root.sessionCount === 0
                    text: I18n.t("当前无模块连接")
                }
            }

            SettingsHint {
                visible: root.sessionCount === 0
                iconName: "s_extension"
                text: I18n.t("插上模块后可在这里授权")
            }

            // --demo：模拟模块插拔链路，和原来连接管理页顶部那三个按钮一致。
            SettingsSection {
                Layout.fillWidth: true
                visible: root.demoDebug
                title: I18n.t("调试")
                iconName: "s_terminal"

                SettingsRow {
                    title: I18n.t("插入示例")
                    SettingsRowAction {
                        iconName: "s_add"
                        label: I18n.t("插入")
                        onClicked: if (root.hasConn)
                                       connectionManager.attach({event: "attach",
                                                                 module_id: 80,
                                                                 module_instance: "desktop-demo"})
                    }
                }
                SettingsRow {
                    showDivider: true
                    title: I18n.t("拔出触点")
                    SettingsRowAction {
                        iconName: "s_remove"
                        label: I18n.t("拔出")
                        onClicked: if (root.hasConn)
                                       connectionManager.attach({event: "detach",
                                                                 module_id: 80,
                                                                 module_instance: "desktop-demo"})
                    }
                }
                SettingsRow {
                    showDivider: true
                    title: I18n.t("结束会话")
                    SettingsRowAction {
                        iconName: "s_close"
                        label: I18n.t("结束")
                        onClicked: if (root.hasConn)
                                       connectionManager.disconnectModule("desktop-demo")
                    }
                }
            }

            SettingsHint {
                visible: root.moduleCards.length > 0 && !root.isAdmin
                iconName: "s_lock"
                text: I18n.t("需要管理员权限")
            }

            SettingsHint {
                visible: root.actionMessage !== ""
                warning: true
                iconName: "s_warning"
                text: root.actionMessage
            }

            Repeater {
                model: root.moduleCards
                delegate: SettingsSection {
                    required property var modelData
                    Layout.fillWidth: true
                    iconName: "s_extension"
                    title: modelData.title

                    SettingsRow {
                        title: I18n.t("连接状态")
                        value: modelData.stateText
                    }

                    Repeater {
                        model: modelData.caps
                        delegate: SettingsRow {
                            required property var modelData
                            showDivider: true
                            title: modelData.capability
                            // 管理员有开关，状态由开关表达；非管理员看不到开关，
                            // 这时才需要一行文字说明已授予 / 未授予。
                            value: root.isAdmin
                                   ? ""
                                   : (modelData.granted ? I18n.t("已授予") : I18n.t("未授予"))
                            valueColor: modelData.granted ? Theme.foreground : Theme.warning

                            Switch {
                                objectName: "capabilitySwitch_" + modelData.moduleId
                                            + "_" + modelData.capability
                                implicitHeight: Theme.hit
                                visible: root.isAdmin
                                checked: modelData.granted
                                onClicked: root.setCapability(modelData.moduleId,
                                                              modelData.capability,
                                                              modelData.granted)
                            }
                        }
                    }

                    EmptyState {
                        width: parent ? parent.width : 0
                        height: implicitHeight
                        visible: modelData.caps.length === 0
                        iconName: "s_lock"
                        title: I18n.t("该模块未声明任何能力请求")
                    }
                }
            }
        }
    }

    // ---------------------------------------------------------------- 段二：配对

    Component {
        id: pairingSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsHint {
                visible: !root.isAdmin
                iconName: "s_lock"
                text: I18n.t("需要管理员权限")
            }

            SettingsSection {
                Layout.fillWidth: true
                visible: root.isAdmin
                title: I18n.t("已配对桥板")
                iconName: "s_link"

                Repeater {
                    model: root.bridgeRows
                    delegate: SettingsRow {
                        id: bridgeRow
                        required property var modelData
                        // 声明了 required property 之后，Qt 6 不再提供隐式 index，
                        // 下面的 showDivider 会报 "index is not defined"。
                        required property int index
                        readonly property string actionKey: "bridge:" + modelData.fingerprint
                        showDivider: index > 0
                        title: modelData.bridgeId
                        value: modelData.fingerprint

                        SettingsRowAction {
                            iconName: "s_unlink"
                            label: I18n.t("撤销")
                            visible: root.pendingAction !== bridgeRow.actionKey
                            onClicked: root.pendingAction = bridgeRow.actionKey
                        }
                        SettingsRowAction {
                            iconName: "s_check_circle"
                            label: I18n.t("确认撤销")
                            visible: root.pendingAction === bridgeRow.actionKey
                            onClicked: root.confirmAction()
                        }
                        SettingsRowAction {
                            iconName: "s_close"
                            label: I18n.t("取消")
                            visible: root.pendingAction === bridgeRow.actionKey
                            onClicked: root.pendingAction = ""
                        }
                    }
                }

                EmptyState {
                    width: parent ? parent.width : 0
                    height: implicitHeight
                    visible: root.bridgeRows.length === 0
                    iconName: "s_link"
                    verticalPadding: Theme.gap * 1.5
                    title: I18n.t("还没有配对任何桥板")
                }
            }

            SettingsSection {
                Layout.fillWidth: true
                visible: root.isAdmin
                title: I18n.t("卡片")

                Repeater {
                    model: root.cardRows
                    delegate: SettingsRow {
                        id: cardRow
                        required property var modelData
                        readonly property string actionKey: "card:" + modelData.uidIndexHex
                        showDivider: index > 0
                        title: modelData.label

                        SettingsRowAction {
                            iconName: "s_unlink"
                            label: I18n.t("挂失")
                            visible: root.pendingAction !== cardRow.actionKey
                            onClicked: root.pendingAction = cardRow.actionKey
                        }
                        SettingsRowAction {
                            iconName: "s_check_circle"
                            label: I18n.t("确认挂失")
                            visible: root.pendingAction === cardRow.actionKey
                            onClicked: root.confirmAction()
                        }
                        SettingsRowAction {
                            iconName: "s_close"
                            label: I18n.t("取消")
                            visible: root.pendingAction === cardRow.actionKey
                            onClicked: root.pendingAction = ""
                        }
                    }
                }

                EmptyState {
                    width: parent ? parent.width : 0
                    height: implicitHeight
                    visible: root.cardRows.length === 0
                    iconName: "tag"
                    verticalPadding: Theme.gap * 1.5
                    title: I18n.t("还没有绑定任何卡")
                }

                SettingsRow {
                    objectName: "revokeAllCardsRow"
                    visible: root.cardRows.length > 0
                    showDivider: true
                    danger: true
                    title: I18n.t("全部挂失")

                    SettingsRowAction {
                        iconName: "s_trash"
                        label: I18n.t("全部挂失")
                        visible: root.pendingAction !== "allcards"
                        onClicked: root.pendingAction = "allcards"
                    }
                    SettingsRowAction {
                        iconName: "s_check_circle"
                        label: I18n.t("确认全部挂失")
                        visible: root.pendingAction === "allcards"
                        onClicked: root.confirmAction()
                    }
                    SettingsRowAction {
                        iconName: "s_close"
                        label: I18n.t("取消")
                        visible: root.pendingAction === "allcards"
                        onClicked: root.pendingAction = ""
                    }
                }

                SettingsRow {
                    objectName: "bindCardRow"
                    showDivider: true
                    title: I18n.t("绑定卡片")
                    value: root.bindRemainingText()
                    valueColor: Theme.accent

                    CarButton {
                        objectName: "bindCardButton"
                        compact: true
                        auditControl: false
                        text: I18n.t("绑定")
                        enabled: root.hasSecurity
                                 && securityService.cardBindingRemainingMs() <= 0
                        onClicked: {
                            bindPinField.text = ""
                            bindPinError.text = ""
                            bindPinDialog.open()
                        }
                    }
                }
            }

            SettingsHint {
                visible: root.actionMessage !== ""
                warning: true
                iconName: "s_warning"
                text: root.actionMessage
            }
        }
    }

    // ---------------------------------------------------------------- 段三：绑定

    Component {
        id: bindingsSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("我的设备")

                SettingsRow {
                    objectName: "deviceBindingsSummary"
                    title: I18n.t("已绑定设备")
                    value: root.deviceCount > 0 ? root.deviceCount + " " + I18n.t("台")
                                                : I18n.t("未绑定")

                    SettingsRowAction {
                        objectName: "deviceBindingsRefresh"
                        iconName: "s_refresh"
                        label: I18n.t("刷新")
                        onClicked: {
                            if (root.hasBindingUi) deviceBindingUi.refresh()
                        }
                    }
                }

                Repeater {
                    model: root.devices
                    delegate: SettingsRow {
                        id: deviceRow
                        required property var modelData
                        readonly property string actionKey: "unbind:" + modelData.deviceUid
                        showDivider: true
                        title: modelData.displayName
                        description: I18n.t("模块标识 %1").arg(modelData.moduleId)
                                     + (String(modelData.moduleInstance).length > 0
                                        ? " · " + modelData.moduleInstance : "")
                                     + " · " + (modelData.recent
                                                ? I18n.t("最近在位")
                                                : root.relativeTime(modelData.lastSeenMs))

                        Switch {
                            objectName: "deviceAutoConnect_" + modelData.deviceUid
                            implicitHeight: Theme.hit
                            visible: root.pendingAction !== deviceRow.actionKey
                            checked: modelData.autoConnect
                            onClicked: deviceBindingUi.setDeviceAutoConnect(
                                           modelData.deviceUid, checked)
                        }
                        SettingsRowAction {
                            objectName: "deviceBindingUnbind_" + modelData.deviceUid
                            iconName: "s_unlink"
                            label: I18n.t("解除绑定")
                            visible: root.pendingAction !== deviceRow.actionKey
                            onClicked: root.pendingAction = deviceRow.actionKey
                        }
                        SettingsRowAction {
                            objectName: "deviceBindingConfirmUnbind_" + modelData.deviceUid
                            iconName: "s_check_circle"
                            label: I18n.t("确认解除")
                            visible: root.pendingAction === deviceRow.actionKey
                            onClicked: root.confirmAction()
                        }
                        SettingsRowAction {
                            iconName: "s_close"
                            label: I18n.t("取消")
                            visible: root.pendingAction === deviceRow.actionKey
                            onClicked: root.pendingAction = ""
                        }
                    }
                }

                EmptyState {
                    width: parent ? parent.width : 0
                    height: implicitHeight
                    visible: root.deviceCount === 0
                    iconName: "s_extension"
                    verticalPadding: Theme.gap * 1.5
                    title: I18n.t("还没有绑定任何模块")
                }
            }

            SettingsSection {
                Layout.fillWidth: true
                visible: root.approvedGrants.length > 0
                title: I18n.t("已批准的其他用户")

                Repeater {
                    model: root.approvedGrants
                    delegate: SettingsRow {
                        required property var modelData
                        showDivider: true
                        title: modelData.requesterDisplayName
                        description: I18n.t("可使用 ") + modelData.deviceLabel
                        SettingsRowAction {
                            objectName: "deviceBindingRevoke_" + modelData.id
                            iconName: "s_close"
                            label: I18n.t("撤销")
                            onClicked: {
                                deviceBindingUi.rejectBindingRequest(modelData.id)
                                root.actionMessage = deviceBindingUi.lastActionError.length > 0
                                        ? I18n.t("撤销失败：") + deviceBindingUi.lastActionError
                                        : deviceBindingUi.lastActionMessage
                            }
                        }
                    }
                }
            }

            SettingsHint {
                visible: root.deviceCount > 0
                iconName: "s_link"
                text: I18n.t("绑定并审批通过后插上即自动连接；未审批只能查看卡片与提交申请")
            }

            SettingsHint {
                visible: root.actionMessage !== ""
                warning: true
                iconName: "s_warning"
                text: root.actionMessage
            }
        }
    }

    // ---------------------------------------------------------------- 段四：诊断

    Component {
        id: diagSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("安全状态")
                iconName: "s_shield"

                SettingsRow {
                    objectName: "refreshSecurityStatusRow"
                    title: I18n.t("信任库")
                    value: !root.hasStatus ? I18n.t("不可用")
                         : (root.trustHealthy ? I18n.t("正常") : I18n.t("异常"))
                           + " · " + root.trustCount + " " + I18n.t("台")
                    valueColor: !root.hasStatus ? Theme.warning
                                : (root.trustHealthy ? Theme.foreground : Theme.danger)

                    SettingsRowAction {
                        objectName: "refreshSecurityStatusButton"
                        iconName: "s_refresh"
                        label: I18n.t("刷新")
                        onClicked: {
                            root.refreshStatus()
                            root.refreshAuth()
                        }
                    }
                }

                SettingsRow {
                    title: I18n.t("槽位")
                    value: root.slotRows.length + " " + I18n.t("个")
                }

                SettingsRow {
                    showDivider: true
                    visible: root.slotStatsText !== ""
                    title: I18n.t("槽位事件")
                    value: root.slotStatsText
                }

                Repeater {
                    model: root.slotRows
                    delegate: SettingsRow {
                        required property var modelData
                        showDivider: true
                        title: I18n.t("槽 ") + modelData.slotId
                        value: modelData.label
                    }
                }
            }

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("最近操作")
                iconName: "s_history"

                Repeater {
                    model: root.auditRows
                    delegate: SettingsRow {
                        required property var modelData
                        showDivider: index > 0
                        title: modelData.action
                        value: modelData.result
                        valueColor: modelData.result === "ok" ? Theme.foreground : Theme.warning
                    }
                }

                EmptyState {
                    width: parent ? parent.width : 0
                    height: implicitHeight
                    visible: root.auditRows.length === 0
                    iconName: "s_history"
                    title: I18n.t("暂无记录")
                }
            }
        }
    }

    // ---------------------------------------------------------------- 绑卡弹窗

    // 绑卡前重验 PIN：不消耗登录尝试次数（sessionManager.verifyPin）。
    Popup {
        id: bindPinDialog
        objectName: "bindPinDialog"
        parent: Overlay.overlay
        // 位置在弹出前现算：mapToItem 不是响应式的，写成绑定只会在页面尚未排好版时
        // 求值一次。内容区取最近的可滚动视口（左栏与标题栏之外）居中。
        readonly property var hostWindow: root.Window.window
        readonly property var vk: hostWindow ? hostWindow.virtualKeyboard : null
        readonly property bool keyboardVisible: vk !== null && vk !== undefined
                                                   && vk.visible === true
        onKeyboardVisibleChanged: if (opened) place()
        function place() {
            const ov = Overlay.overlay
            if (!ov)
                return
            let view = root
            while (view && view.contentY === undefined)
                view = view.parent
            const area = view || root
            const origin = area.mapToItem(ov, 0, 0)
            x = Math.max(Theme.gap, Math.min(ov.width - width - Theme.gap,
                                             origin.x + (area.width - width) / 2))
            let bottom = ov.height - height - Theme.gap
            if (keyboardVisible)
                bottom = Math.min(bottom,
                                  hostWindow.height - vk.y - height - Theme.gap)
            y = Math.max(Theme.gap, Math.min(bottom,
                                             origin.y + (area.height - height) / 2))
        }
        onAboutToShow: place()
        modal: true
        dim: true
        closePolicy: Popup.CloseOnEscape
        padding: Theme.gap
        width: Math.min(420 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: Theme.outline
            border.width: 1
        }
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            CarText {
                Layout.fillWidth: true
                text: I18n.t("绑定卡片前请重新输入 PIN")
                fontPixelSize: Theme.fontGroup
                font.weight: Font.DemiBold
                color: Theme.foreground
                wrapMode: Text.WordWrap
            }
            CarField {
                id: bindPinField
                kind: "pin"
                objectName: "bindPinField"
                Layout.fillWidth: true
                echoMode: TextInput.Password
                placeholderText: I18n.t("PIN")
                onActiveFocusChanged: if (activeFocus) root.keyboardRequested()
                onAccepted: bindPinConfirm.clicked()
            }
            CarText {
                id: bindPinError
                Layout.fillWidth: true
                color: Theme.warning
                fontPixelSize: Theme.fontDesc
                wrapMode: Text.WordWrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Item { Layout.fillWidth: true }
                IconButton {
                    iconName: "s_close"
                    label: I18n.t("取消")
                    onClicked: bindPinDialog.close()
                }
                IconButton {
                    id: bindPinConfirm
                    objectName: "bindPinConfirm"
                    onClicked: {
                        if (!sessionManager.verifyPin(bindPinField.text)) {
                            bindPinError.text = I18n.t("PIN 不正确")
                            return
                        }
                        if (securityService.openCardBindingWindow()) {
                            root.bindWindowOpen = true
                            bindPinDialog.close()
                            bindWaitingDialog.open()
                        } else {
                            bindPinError.text = securityService.lastMessage || I18n.t("操作失败")
                        }
                    }
                    label: I18n.t("确认")
                    iconName: "s_check"
                }
            }
        }
        onClosed: root.keyboardDismissed()
    }

    // 刷卡指引：PIN 确认后弹出，明确告诉用户现在刷卡、还剩多久，并可取消。
    Popup {
        id: bindWaitingDialog
        objectName: "bindWaitingDialog"
        parent: Overlay.overlay
        // 位置在弹出前现算；内容区取最近的可滚动视口（左栏与标题栏之外）居中。
        function place() {
            const ov = Overlay.overlay
            if (!ov)
                return
            let view = root
            while (view && view.contentY === undefined)
                view = view.parent
            const area = view || root
            const origin = area.mapToItem(ov, 0, 0)
            x = Math.max(Theme.gap, Math.min(ov.width - width - Theme.gap,
                                             origin.x + (area.width - width) / 2))
            y = Math.max(Theme.gap, Math.min(ov.height - height - Theme.gap,
                                             origin.y + (area.height - height) / 2))
        }
        onAboutToShow: place()
        modal: true
        dim: true
        closePolicy: Popup.NoAutoClose
        padding: Theme.gap
        width: Math.min(420 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: Theme.accent
            border.width: 1
        }
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            MaterialIcon {
                name: "s_shield"
                Layout.preferredWidth: 40 * Theme.scaleFactor
                Layout.preferredHeight: 40 * Theme.scaleFactor
                Layout.alignment: Qt.AlignHCenter
            }
            CarText {
                Layout.fillWidth: true
                text: I18n.t("请将 NFC 卡贴近读卡器")
                fontPixelSize: Theme.fontGroup
                font.weight: Font.DemiBold
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
            }
            CarText {
                Layout.fillWidth: true
                text: root.bindRemainingText()
                color: Theme.accent
                fontPixelSize: Theme.fontState
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
            }
            IconButton {
                Layout.fillWidth: true
                onClicked: {
                    if (root.hasSecurity) securityService.closeCardBindingWindow()
                    root.bindWindowOpen = false
                    bindWaitingDialog.close()
                }
                label: I18n.t("取消")
                iconName: "s_close"
            }
        }
    }

    SettingsSegmented {
        id: segmented
        Layout.fillWidth: true
        segments: root.segments
        onSegmentActivated: function(index) { root.segment = index }
    }
}
