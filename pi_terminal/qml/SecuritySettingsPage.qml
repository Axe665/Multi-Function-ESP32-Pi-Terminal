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
            { key: "data", title: I18n.t("数据与保留"), icon: "s_database", component: dataSegment },
            { key: "edge", title: I18n.t("上报与证书"), icon: "s_shield", component: edgeSegment }
    ]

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

    Component {
        id: dataSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("数据与保留")
                iconName: "s_database"

                // 演示模式横幅：数据全部来自 mock，不能让用户误以为是真实记录。
                SettingsRow {
                    objectName: "settingsDemoBanner"
                    visible: demoMode.active
                    title: I18n.t("演示模式")
                    value: I18n.t("数据来自 mock")
                    valueColor: Theme.warning
                }

                // 五档同样收进下拉。
                SettingsRow {
                    iconName: "s_database"
                    title: I18n.t("保留期限")
                    SettingsPopupSelect {
                        objectName: "retentionSelect"
                        label: I18n.t("保留期限")
                        options: root.retentionSelectOptions
                        currentIndex: root.retentionOptionIndex
                        onActivated: function(index) {
                            root.selectRetention(root.retentionOptions[index].days)
                        }
                    }
                }

                SettingsRow {
                    showDivider: true
                    title: I18n.t("个性化分析")
                    Switch {
                        id: personalizationSwitch
                        objectName: "personalizationSwitch"
                        Binding {
                            target: personalizationSwitch
                            property: "checked"
                            value: privacySettings.personalizationEnabled
                        }
                        onClicked: privacySettings.personalizationEnabled =
                                   !privacySettings.personalizationEnabled
                    }
                }

                SettingsRow {
                    showDivider: true
                    title: I18n.t("群体匿名分析")
                    Switch {
                        id: groupAnalyticsSwitch
                        objectName: "groupAnalyticsSwitch"
                        Binding {
                            target: groupAnalyticsSwitch
                            property: "checked"
                            value: privacySettings.groupAnalyticsEnabled
                        }
                        onClicked: privacySettings.groupAnalyticsEnabled =
                                   !privacySettings.groupAnalyticsEnabled
                    }
                }

                SettingsRow {
                    showDivider: true
                    title: I18n.t("脱敏趋势上报")
                    description: I18n.t("关闭后不再上报")
                    Switch {
                        id: l1OutSwitch
                        objectName: "l1OutSwitch"
                        Binding {
                            target: l1OutSwitch
                            property: "checked"
                            value: privacySettings.l1OutEnabled
                        }
                        onClicked: privacySettings.l1OutEnabled =
                                   !privacySettings.l1OutEnabled
                    }
                }

                // 恢复默认：改的是三个隐私开关，属于「可一键改回去但要先问一句」的操作。
                SettingsRow {
                    showDivider: true
                    danger: true
                    title: I18n.t("恢复默认")
                    SettingsRowAction {
                        objectName: "privacyResetDefaults"
                        iconName: "s_refresh"
                        label: I18n.t("重置")
                        visible: !root.confirmingReset
                        onClicked: root.confirmingReset = true
                    }
                    SettingsRowAction {
                        iconName: "s_check_circle"
                        label: I18n.t("确认")
                        visible: root.confirmingReset
                        onClicked: root.resetPrivacy()
                    }
                    SettingsRowAction {
                        iconName: "s_close"
                        label: I18n.t("取消")
                        visible: root.confirmingReset
                        onClicked: root.confirmingReset = false
                    }
                }
            }

            SettingsHint {
                visible: true
                text: I18n.t("超期记录下次登录时清理")
            }
        }
    }

    Component {
        id: edgeSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("上报与证书")
                iconName: "s_shield"

                // 方案 §0.2-12：到期前 30 天告警，剩余天数与续期入口放在同一行。
                SettingsRow {
                    objectName: "l1outCertificate"
                    visible: root.certConfigured
                    danger: root.certWarning
                    title: I18n.t("设备证书")
                    value: root.certificateLine()
                    valueColor: root.certWarning ? Theme.danger
                              : (root.certDaysLeft >= 0 && root.certDaysLeft <= 30
                                 ? Theme.warning : Theme.foreground)
                    SettingsRowAction {
                        objectName: "renewL1outCertificate"
                        iconName: "s_refresh"
                        label: I18n.t("请求续期")
                        onClicked: root.renewCertificate()
                    }
                }

                // 方案 §11.1：连续失败要可见，否则用户只会看到「没有建议」。
                SettingsHint {
                    objectName: "l1outFailure"
                    visible: root.outboundFailures > 0
                    warning: true
                    iconName: "s_warning"
                    // Column 不参与 Layout，宽度和左右缩进要自己给，才和上下行对齐。
                    x: Theme.gap
                    width: Math.max(1, parent ? parent.width - Theme.gap * 2 : 0)
                    text: I18n.t("脱敏数据上报连续失败 %1 次").arg(root.outboundFailures)
                }

                SettingsHint {
                    objectName: "l1outRenewalStatus"
                    visible: root.renewalState === "ok" || root.renewalState === "failed"
                    warning: root.renewalState === "failed"
                    iconName: root.renewalState === "ok" ? "s_check_circle" : "s_warning"
                    x: Theme.gap
                    width: Math.max(1, parent ? parent.width - Theme.gap * 2 : 0)
                    text: root.renewalState === "ok"
                          ? I18n.t("新证书已保存（重启后生效）")
                          : I18n.t("续期失败：%1").arg(String(root.l1outStatus.renewal_error || ""))
                }

                // 导出建议报告：展开后就地列 U 盘，选盘即导出（不再有整屏跳转）。
                SettingsRow {
                    objectName: "exportAdviceReport"
                    showDivider: true
                    title: I18n.t("导出建议报告")
                    SettingsRowAction {
                        iconName: "s_chevron_right"
                        glyphRotation: root.usbExpanded ? -90 : 90
                        label: root.usbExpanded ? I18n.t("收起") : I18n.t("选择 U 盘")
                        onClicked: root.usbExpanded = !root.usbExpanded
                    }
                }

                EmptyState {
                    x: Theme.gap
                    width: Math.max(1, parent ? parent.width - Theme.gap * 2 : 0)
                    height: implicitHeight
                    visible: root.usbExpanded && root.usbDevices.length === 0
                    iconName: "s_storage"
                    title: I18n.t("没有检测到 U 盘")
                }

                UsbDevicePicker {
                    visible: root.usbExpanded && root.usbDevices.length > 0
                    x: Theme.gap
                    width: Math.max(1, parent ? parent.width - Theme.gap * 2 : 0)
                    devices: root.usbDevices
                    storage: root.storage
                    writableOnly: true
                    caption: I18n.t("导出到")
                    onPicked: function(id) { root.exportToUsb(id) }
                }

                SettingsHint {
                    visible: root.usbExportResult !== ""
                    warning: !root.usbExportOk
                    iconName: root.usbExportOk ? "s_check_circle" : "s_warning"
                    x: Theme.gap
                    width: Math.max(1, parent ? parent.width - Theme.gap * 2 : 0)
                    text: root.usbExportResult
                }

                // 删除我的分析数据：删的是服务端按假名聚合的贡献，删了回不来。
                SettingsRow {
                    objectName: "deleteMyAnalytics"
                    showDivider: true
                    danger: true
                    title: I18n.t("删除我的分析数据")
                    SettingsRowAction {
                        iconName: "s_trash"
                        label: I18n.t("删除")
                        visible: !root.confirmingDelete
                        enabled: !root.analyticsBusy
                        onClicked: root.confirmingDelete = true
                    }
                    SettingsRowAction {
                        iconName: "s_check_circle"
                        label: root.analyticsBusy ? I18n.t("删除中…") : I18n.t("确认")
                        visible: root.confirmingDelete
                        enabled: !root.analyticsBusy
                        onClicked: root.deleteMyAnalytics()
                    }
                    SettingsRowAction {
                        iconName: "s_close"
                        label: I18n.t("取消")
                        visible: root.confirmingDelete
                        onClicked: root.confirmingDelete = false
                    }
                }

                // 导出我的数据（JSON）：旧实现就是「先确认再写文件」，这里把确认收进行内。
                // 确认/取消和上一行「删除我的分析数据」同样用 SettingsRowAction：都是 48 方，
                // 三行按钮排在一条竖线上；包一层 Row 会让这行的控件槽多算一截宽度。
                SettingsRow {
                    objectName: "exportOwnData"
                    showDivider: true
                    title: I18n.t("导出我的数据")
                    SettingsRowAction {
                        iconName: "s_download"
                        label: I18n.t("导出")
                        visible: !root.confirmingExport
                        enabled: !root.exportBusy
                        onClicked: root.confirmingExport = true
                    }
                    SettingsRowAction {
                        objectName: "exportConfirmOk"
                        iconName: "s_check_circle"
                        label: root.exportBusy ? I18n.t("导出中…") : I18n.t("确认")
                        visible: root.confirmingExport
                        enabled: !root.exportBusy
                        onClicked: root.exportOwnData()
                    }
                    SettingsRowAction {
                        objectName: "exportConfirmCancel"
                        iconName: "s_close"
                        label: I18n.t("取消")
                        visible: root.confirmingExport
                        onClicked: root.confirmingExport = false
                    }
                }
            }

            SettingsHint {
                objectName: "exportConfirmHint"
                visible: root.confirmingExport
                text: I18n.t("将导出到本机导出目录")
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
