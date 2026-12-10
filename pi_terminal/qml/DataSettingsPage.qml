import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「数据」设置分类（v2.3 新增）：把散落在安全/用户/智能建议里的数据相关项集中。
//
// 三段：
//   1. 保留期限——只留保留期（原「安全 → 数据与保留」；隐私开关已搬到智能建议）
//   2. 用户数据  ——导出/备份/恢复/清空（原「用户 → 数据」，整段搬到 DataUserSection.qml）
//   3. 建议数据  ——设备证书/导出建议报告/删除分析数据/导出我的数据（原「智能建议 → 建议数据」）
//
// 图标层级：分类用 s_database，三段分别用 s_timer / s_folder / s_shield，
// 避免分类与分段用同一个图标导致看不出层级（设计系统 §5.4）。
ColumnLayout {
    id: root
    objectName: "dataSettingsPage"

    property real uiScale: 1
    // SettingsPage.pickSegment() 写这里切段。
    property alias currentIndex: segmented.currentIndex
    // 顶栏分段按钮的数据源。
    readonly property var segments: segmented.segments

    // 宿主窗口：导出建议报告要调它的 notify / exportAdviceToUsb。
    property var hostWindow: null

    signal keyboardRequested()
    signal keyboardDismissed()

    // ------------------------------------------------------------ 保留期限（原「安全 → 数据与保留」）
    // 群体匿名分析 / 脱敏趋势上报 / 恢复默认已搬到「智能建议 → 本地 AI → 数据出网」。
    readonly property var retentionOptions: [
        { days: 30, label: I18n.t("30 天") },
        { days: 90, label: I18n.t("90 天") },
        { days: 180, label: I18n.t("180 天") },
        { days: 365, label: I18n.t("365 天") },
        { days: 0, label: I18n.t("永久") }
    ]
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
    function selectRetention(days) {
        systemTools.setRetentionDays(days)
    }

    // ------------------------------------------------------------ 建议数据（原智能建议页）
    property bool usbExpanded: false
    property string usbExportResult: ""
    property bool usbExportOk: false
    property bool exportBusy: false
    property bool analyticsBusy: false
    property bool confirmingDelete: false
    property bool confirmingExport: false
    property string statusText: ""
    property string statusError: ""

    readonly property var storage: (typeof systemTools !== "undefined" && systemTools) ? systemTools : null
    readonly property var usbDevices: storage ? storage.removableDevices : []
    readonly property var l1outCert: hypervisorClient.l1outCertificate
    readonly property var l1outStatus: hypervisorClient.l1outStatus
    readonly property bool certConfigured: l1outCert.configured === true
    readonly property bool certWarning: l1outCert.warning === true
    readonly property int certDaysLeft: l1outCert.days_left === undefined ? -1 : l1outCert.days_left
    readonly property int outboundFailures: l1outStatus.failures ? l1outStatus.failures : 0
    readonly property string renewalState: l1outStatus.renewal ? l1outStatus.renewal : ""

    function certificateLine() {
        if (certDaysLeft < 0) return I18n.t("到期时间未知")
        return I18n.t("剩余 %1 天").arg(certDaysLeft)
    }

    function notifyUser(title, message, important, appName, iconName) {
        if (root.hostWindow && typeof root.hostWindow.notify === "function")
            root.hostWindow.notify(title, message, important, appName, iconName)
    }

    function renewCertificate() {
        statusText = ""
        statusError = ""
        const out = hypervisorClient.renewL1OutCertificate()
        if (!out || out.ok !== true) {
            statusError = (out && out.error) ? out.error : I18n.t("续期请求未受理")
            return
        }
        notifyUser(I18n.t("设备证书"), I18n.t("已提交续期请求"), false,
                   I18n.t("数据"), "s_shield")
    }

    function deleteMyAnalytics() {
        analyticsBusy = true
        statusText = ""
        statusError = ""
        hypervisorClient.requestDeleteAnalytics()
    }

    function onDeleteAnalyticsFinished(result) {
        analyticsBusy = false
        confirmingDelete = false
        if (result && result.ok) statusText = I18n.t("已删除本机分析数据")
        else statusError = (result && result.error) ? result.error : I18n.t("删除失败")
    }

    function exportOwnData() {
        exportBusy = true
        statusText = ""
        statusError = ""
        hypervisorClient.requestExportAdvice()
    }

    function onExportFinished(ok, pathOrError) {
        exportBusy = false
        confirmingExport = false
        if (ok) statusText = I18n.t("已导出到 %1").arg(pathOrError)
        else statusError = pathOrError || I18n.t("导出失败")
    }

    function exportToUsb(deviceId) {
        if (!root.hostWindow || typeof root.hostWindow.exportAdviceToUsb !== "function") {
            statusError = I18n.t("当前环境不支持导出到 U 盘")
            return
        }
        usbExportResult = ""
        root.hostWindow.exportAdviceToUsb(deviceId)
    }

    Connections {
        target: typeof hypervisorClient !== "undefined" ? hypervisorClient : null
        function onDeleteAnalyticsFinished(result) { root.onDeleteAnalyticsFinished(result) }
        function onExportFinished(ok, pathOrError) { root.onExportFinished(ok, pathOrError) }
    }

    SettingsSegmented {
        id: segmented
        objectName: "dataSettingsSegmented"
        Layout.fillWidth: true
        segments: [
            { key: "retention", title: I18n.t("保留期限"), icon: "s_timer", component: retentionSegment },
            { key: "userdata",  title: I18n.t("用户数据"),   icon: "s_folder", component: userDataSegment },
            { key: "advicedata", title: I18n.t("建议数据"),  icon: "s_shield", component: adviceDataSegment }
        ]
    }

    // ---- 段一：保留期限 ----
    Component {
        id: retentionSegment
        ColumnLayout {
            spacing: Theme.gap
            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("保留期限")
                iconName: "s_timer"

                SettingsRow {
                    objectName: "settingsDemoBanner"
                    visible: demoMode.active
                    title: I18n.t("演示模式")
                    value: I18n.t("数据来自 mock")
                    valueColor: Theme.warning
                }

                SettingsRow {
                    iconName: "s_timer"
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
            }

            SettingsHint {
                text: I18n.t("超期记录下次登录时清理")
            }
        }
    }

    // ---- 段二：用户数据（整段来自 DataUserSection，含导出/备份/恢复/清空）----
    Component {
        id: userDataSegment
        ColumnLayout {
            spacing: Theme.gap
            DataUserSection {
                Layout.fillWidth: true
                section: 0
                embedded: true
                onKeyboardRequested: root.keyboardRequested()
                onKeyboardDismissed: root.keyboardDismissed()
            }
        }
    }

    // ---- 段三：建议数据 ----
    // ---- 建议数据（v2.3 从「安全 → 上报与证书」整段移来）----
    Component {
        id: adviceDataSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("建议数据")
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
}
