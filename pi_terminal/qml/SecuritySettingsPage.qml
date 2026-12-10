import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「安全与隐私」设置分类页：锁屏 / 数据与保留 / 上报与证书 三段。
//
// 只做呈现层重排，状态仍归各自的后端对象所有：
// - 锁屏时长：sessionManager.ownLockTimeoutMinutes / setOwnLockTimeout（每账户独立）；
// - 保留期限：systemTools.retentionDays / setRetentionDays；
// - 三个隐私开关与恢复默认：privacySettings；
// - 设备证书、续期、删除与导出：hypervisorClient。
//
// U 盘导出与全局通知落在宿主窗口上（adviceUsbExportExpanded / exportAdviceToUsb /
// notify），接入时传 hostWindow: win；为空时本页仍可读写设置，只是不弹全局通知。
//
// 危险操作（永不锁屏、恢复默认、删除分析数据、导出本机数据）一律行内二次确认：
// 点一次在原地换成「确认 / 取消」，不弹整屏对话框（同 HotspotSettings）。
ColumnLayout {
    id: root
    objectName: "securitySettingsPage"
    // 分段数据交给 SettingsPage 的顶部固定栏渲染，这里只负责按 currentIndex 装载内容。
    readonly property var segments: [
            { key: "lock", title: I18n.t("锁屏"), icon: "s_lock", component: lockSegment },
            // v2.3：联网权限从「网络」分类移到这里（与出端/证书同属访问控制）。
            // 「数据与保留」整段移到新的「数据」分类。
            { key: "permission", title: I18n.t("联网权限"), icon: "s_lan", component: permissionSegment }
    ]

    // 联网权限段要把「管理」与键盘交给宿主：这些能力在 Main 里。
    signal networkPermissionsManageRequested()
    signal keyboardRequested()
    signal keyboardDismissed()

    // 宿主窗口（Main）：notify() 与 exportAdviceToUsb() 定义在窗口上。
    property var hostWindow: null
    // 兼容旧调用点：分栏后没有卡片头，这个属性保留但不生效。
    property bool headerVisible: false

    // 顶部栏由 SettingsPage 渲染，它按 currentIndex 取当前段、按 segmentActivated 切段。
    property alias currentIndex: segmented.currentIndex
    signal segmentActivated(int index)
    onSegmentActivated: function(index) { segmented.currentIndex = index }
    property int segment: 0
    onSegmentChanged: segmented.currentIndex = segment

    // 行内二次确认：同一时刻只展开一条，避免两个「确认」按钮同屏。
    property bool confirmingNever: false
    property bool confirmingReset: false
    property bool confirmingDelete: false
    property bool confirmingExport: false

    // HypervisorClient 的删除/导出已改成信号驱动（旧同步 API 已删）：
    // 请求发出后置忙，结果经 deleteAnalyticsFinished / exportFinished 回来再恢复。
    property bool analyticsBusy: false
    property bool exportBusy: false

    // U 盘导出：展开态与结果显示都由本页持有，导出动作仍走宿主窗口的既有实现。
    property bool usbExpanded: false
    property string usbExportResult: ""
    property bool usbExportOk: false

    // 没有宿主窗口时（预览、单测）的兜底提示，有窗口时提示进通知中心。
    property string statusText: ""
    property bool statusError: false

    spacing: Theme.gap

    // ---------------------------------------------------------------- 数据源

    // 0 放最后：界面顺序是常用时长 → 永不。
    readonly property var lockOptions: [1, 2, 5, 10, 15, 30, 0]
    readonly property var retentionOptions: [
        { days: 30, label: I18n.t("30 天") },
        { days: 90, label: I18n.t("90 天") },
        { days: 180, label: I18n.t("180 天") },
        { days: 365, label: I18n.t("365 天") },
        { days: 0, label: I18n.t("永久") }
    ]

    readonly property int savedLockMinutes: sessionManager.ownLockTimeoutMinutes
    // 未登录/访客时可能是 -1；按应用默认的 5 分钟显示选中态。
    readonly property int currentLockMinutes: savedLockMinutes >= 0 ? savedLockMinutes : 5
    // 两串选项都超过三个：胶囊铺开会换行，改成下拉后由 SettingsPopupSelect 按标签渲染。
    readonly property var lockSelectOptions: {
        const list = []
        for (let i = 0; i < lockOptions.length; ++i)
            list.push({ label: durationLabel(lockOptions[i]) })
        return list
    }
    readonly property int lockOptionIndex: {
        const at = lockOptions.indexOf(currentLockMinutes)
        return at >= 0 ? at : 0
    }
    readonly property var retentionSelectOptions: {
        const list = []
        for (let i = 0; i < retentionOptions.length; ++i)
            list.push({ label: retentionOptions[i].label })
        return list
    }
    readonly property int retentionOptionIndex: {
        for (let i = 0; i < retentionOptions.length; ++i)
            if (retentionOptions[i].days === systemTools.retentionDays)
                return i
        return 0
    }
    readonly property int effectiveLockMinutes: Math.floor(sessionManager.autoLockSeconds / 60)

    readonly property var storage: (typeof systemTools !== "undefined" && systemTools) ? systemTools : null
    readonly property var usbDevices: storage ? storage.removableDevices : []

    // 一次取属性快照：既减少 getter 调用，也让绑定依赖 NOTIFY 而不是每次重读。
    readonly property var l1outCert: hypervisorClient.l1outCertificate
    readonly property var l1outStatus: hypervisorClient.l1outStatus
    readonly property bool certConfigured: l1outCert.configured === true
    readonly property bool certWarning: l1outCert.warning === true
    readonly property int certDaysLeft: l1outCert.days_left === undefined ? -1 : l1outCert.days_left
    readonly property int outboundFailures: l1outStatus.failures ? l1outStatus.failures : 0
    readonly property string renewalState: l1outStatus.renewal ? l1outStatus.renewal : ""

    // ---------------------------------------------------------------- 工具

    function durationLabel(minutes) {
        return minutes === 0 ? I18n.t("永不") : minutes + " " + I18n.t("分钟")
    }

    function retentionLabel(days) {
        for (let i = 0; i < retentionOptions.length; ++i)
            if (retentionOptions[i].days === days) return retentionOptions[i].label
        return days + " " + I18n.t("天")
    }

    function certificateLine() {
        if (certDaysLeft < 0) return I18n.t("到期时间未知")
        return I18n.t("剩余 %1 天").arg(certDaysLeft)
    }

    // 宿主窗口的通知中心（保留原来每条操作都留痕的行为）；窗口不可用时退回页内提示。
    function notifyUser(title, message, important, appName, iconName) {
        if (root.hostWindow && typeof root.hostWindow.notify === "function") {
            root.hostWindow.notify(title, message, important, appName, iconName)
            return
        }
        root.statusError = important === true
        root.statusText = message
    }

    // ---------------------------------------------------------------- 锁屏

    function selectLockMinutes(minutes) {
        if (minutes === 0) {
            // 永不锁屏是危险选项：先就地展开确认，确认前不落盘。
            root.confirmingNever = true
            return
        }
        root.confirmingNever = false
        root.statusText = sessionManager.setOwnLockTimeout(minutes) ? "" : I18n.t("保存失败")
    }

    function applyNeverLock() {
        root.confirmingNever = false
        root.statusText = sessionManager.setOwnLockTimeout(0) ? "" : I18n.t("保存失败")
    }

    // ---------------------------------------------------------------- 数据与保留

    function selectRetention(days) {
        systemTools.setRetentionDays(days)
    }

    function resetPrivacy() {
        root.confirmingReset = false
        privacySettings.resetToDefaults()
        root.notifyUser(I18n.t("已恢复默认"), I18n.t("个性化开、群体分析关、L1-out 开"),
                        false, I18n.t("隐私"), "s_shield")
    }

    // ---------------------------------------------------------------- 上报与证书

    function renewCertificate() {
        const result = hypervisorClient.renewL1OutCertificate()
        if (result.ok)
            root.notifyUser(I18n.t("续期已提交"), I18n.t("等待设备端签发新证书"),
                            false, I18n.t("证书"), "s_shield")
        else
            root.notifyUser(I18n.t("续期不可用"),
                            I18n.t("设备端续期接口尚未配置（%1）").arg(String(result.error || "")),
                            true, I18n.t("证书"), "s_shield")
    }

    function deleteMyAnalytics() {
        root.confirmingDelete = false
        if (root.analyticsBusy) return
        root.analyticsBusy = true
        // 结果经 deleteAnalyticsFinished(result) 回传（result.ok / removed / error）。
        hypervisorClient.requestDeleteMyAnalytics()
    }

    function onDeleteAnalyticsFinished(result) {
        root.analyticsBusy = false
        const ok = result && result.ok === true
        if (ok)
            root.notifyUser(I18n.t("已删除"), I18n.t("已按你的假名删除聚合贡献，其他用户不受影响"),
                            false, I18n.t("HyperVisor"), "s_shield")
        else
            root.notifyUser(I18n.t("删除失败"),
                            String((result && result.error) || I18n.t("不可用")),
                            true, I18n.t("HyperVisor"), "s_shield")
    }

    function exportOwnData() {
        root.confirmingExport = false
        if (root.exportBusy) return
        root.exportBusy = true
        // 结果经 exportFinished(ok, pathOrError) 回传；L0 是否触顶另查 exportTruncated()。
        hypervisorClient.requestExportL0()
    }

    function onExportFinished(ok, pathOrError) {
        root.exportBusy = false
        if (!ok) {
            root.notifyUser(I18n.t("导出失败"),
                            String(pathOrError || I18n.t("不可用")),
                            true, I18n.t("HyperVisor"), "s_shield")
            return
        }
        // 触顶标记在信号发出时已经写定（HypervisorClient 保留最近一次结果）。
        const truncated = hypervisorClient.exportTruncated()
        root.notifyUser(I18n.t("已导出"),
                        truncated ? I18n.t("仅导出前 5000 条：%1").arg(String(pathOrError))
                                  : String(pathOrError),
                        false, I18n.t("HyperVisor"), "s_shield")
    }

    // HypervisorClient 的异步结果入口（旧同步返回值已删）。
    Connections {
        target: typeof hypervisorClient !== "undefined" ? hypervisorClient : null
        function onDeleteAnalyticsFinished(result) { root.onDeleteAnalyticsFinished(result) }
        function onExportFinished(ok, pathOrError) { root.onExportFinished(ok, pathOrError) }
    }

    function exportToUsb(deviceId) {
        if (!root.hostWindow || typeof root.hostWindow.exportAdviceToUsb !== "function") {
            root.usbExportResult = I18n.t("导出不可用")
            root.usbExportOk = false
            return
        }
        // 实现在 Main：写文件、结果放在对话框属性上，本页只负责显示。
        root.hostWindow.exportAdviceToUsb(deviceId)
        root.usbExportResult = root.hostWindow.adviceUsbExportResult || ""
        root.usbExportOk = root.hostWindow.adviceUsbExportOk === true
    }

    // 展开态回写宿主窗口，保留原来 win.adviceUsbExportExpanded 的接入点。
    onUsbExpandedChanged: {
        if (root.hostWindow && typeof root.hostWindow.adviceUsbExportExpanded !== "undefined")
            root.hostWindow.adviceUsbExportExpanded = root.usbExpanded
    }

    // ---------------------------------------------------------------- 分段内容

    Component {
        id: lockSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("锁屏")
                iconName: "s_lock"

                // 七档收进一行下拉：胶囊铺开要换两三行，下拉只占一行。
                SettingsRow {
                    iconName: "s_lock"
                    title: I18n.t("自动锁屏")
                    SettingsPopupSelect {
                        objectName: "lockDurationSelect"
                        label: I18n.t("自动锁屏")
                        options: root.lockSelectOptions
                        currentIndex: root.lockOptionIndex
                        onActivated: function(index) {
                            root.selectLockMinutes(root.lockOptions[index])
                        }
                    }
                }

                // 锁屏前 15 秒提醒。默认开：提醒本身只是一条横幅，不打扰。
                // 语音行是它的下游：提醒关着时收起来（与「夜里自动检查」那套
                // 折叠规则一致：开关关掉 → 折叠它控制的行，摘要进 value）。
                SettingsRow {
                    showDivider: true
                    iconName: "s_bell"
                    title: I18n.t("锁屏前提醒")
                    // 提前量放在同一行的右侧：开关在槽里，下拉在它左边。
                    //
                    // 这里以前绑的是 systemTools.lockReminderEnabled —— 拿它自己的
                    // 开关状态去 disable 它自己所在的行，开关一关就再也点不开，
                    // 永远回不来（用户实测）。正确条件只跟「自动锁屏」有关：
                    // 选「永不」时提醒没有意义才置灰，改回来就恢复。
                    enabled: sessionManager.autoLockSeconds > 0
                    SettingsPopupSelect {
                        objectName: "lockReminderLeadSelect"
                        label: I18n.t("提前多久提醒")
                        enabled: systemTools.lockReminderEnabled
                        options: [
                            { label: I18n.t("15 秒") },
                            { label: I18n.t("30 秒") },
                            { label: I18n.t("60 秒") }
                        ]
                        currentIndex: systemTools.lockReminderSeconds === 30 ? 1
                                    : systemTools.lockReminderSeconds === 60 ? 2 : 0
                        onActivated: function(index) {
                            systemTools.setLockReminderSeconds(index === 1 ? 30
                                                              : index === 2 ? 60 : 15)
                        }
                    }
                    Switch {
                        objectName: "lockReminderSwitch"
                        checked: systemTools.lockReminderEnabled
                        Binding on checked {
                            value: systemTools.lockReminderEnabled
                            restoreMode: Binding.RestoreNone
                        }
                        onToggled: systemTools.setLockReminderEnabled(checked)
                        implicitHeight: Theme.hit
                    }
                }

                SettingsRow {
                    showDivider: true
                    iconName: "s_volume"
                    title: I18n.t("提醒语音")
                    visible: systemTools.lockReminderEnabled
                    enabled: sessionManager.autoLockSeconds > 0 && systemTools.speechEnabled
                    Switch {
                        objectName: "lockReminderSpeechSwitch"
                        checked: systemTools.lockReminderSpeech
                        Binding on checked {
                            value: systemTools.lockReminderSpeech
                            restoreMode: Binding.RestoreNone
                        }
                        onToggled: systemTools.setLockReminderSpeech(checked)
                        implicitHeight: Theme.hit
                    }
                }

                // 「永不」的二次确认：原地展开，点确认才真正落盘。
                SettingsRow {
                    visible: root.confirmingNever
                    showDivider: true
                    danger: true
                    title: I18n.t("永不自锁？")
                    description: I18n.t("公共场所不建议")
                    SettingsRowAction {
                        objectName: "lockNeverConfirm"
                        iconName: "s_check_circle"
                        label: I18n.t("确认")
                        onClicked: root.applyNeverLock()
                    }
                    SettingsRowAction {
                        objectName: "lockNeverCancel"
                        iconName: "s_close"
                        label: I18n.t("取消")
                        onClicked: root.confirmingNever = false
                    }
                }
            }

            SettingsHint {
                visible: sessionManager.autoLockSeconds === 0
                warning: true
                iconName: "s_warning"
                text: I18n.t("他人可直接看到界面")
            }

            SettingsHint {
                text: I18n.t("仅影响当前账户")
            }
        }
    }


    // ---- 联网权限（原「网络 → 权限」）----
    Component {
        id: permissionSegment
        ColumnLayout {
            spacing: Theme.gap
            NetworkPermissionsSettingsPage {
                Layout.fillWidth: true
                headerVisible: false
                petEnabled: root.hostWindow ? root.hostWindow.petEasterEggEnabled === true : false
                onManageRequested: root.networkPermissionsManageRequested()
                onKeyboardRequested: root.keyboardRequested()
                onKeyboardDismissed: root.keyboardDismissed()
            }
        }
    }

    // ---------------------------------------------------------------- 页面主体

    SettingsSegmented {
        id:segmented
        Layout.fillWidth: true
        onSegmentActivated: function(index) { root.segment = index }
        segments: root.segments
    }

    // 兜底提示：没有宿主窗口时（预览/单测）操作结果在这里显示。
    SettingsHint {
        Layout.fillWidth: true
        visible: root.statusText !== ""
        warning: root.statusError
        iconName: root.statusError ? "s_warning" : "s_check_circle"
        text: root.statusText
    }
}
