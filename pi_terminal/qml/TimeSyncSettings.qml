import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "TimeMath.js" as TimeMath

// 设置 → 时间：校时 / 报时两段，靠 Main 传进来的 onlySection 只展开一段。
// 表盘配色已移到「个性化 → 颜色」，这里不再有 appearance 段。
//
// 结构按 docs/design/settings-design-system.md：
// - 本页只有内容。页头、卡片底板、Flickable 都不在这里——滚动归 SettingsPage，
//   页头归 SettingsPage 顶栏。
// - 分组用 SettingsSection（标题在卡外），卡内只放 SettingsRow；选项与输入框铺整行。
// - 状态一律进 SettingsRow.value（异常传 valueColor），不再写成标题下的灰小字。
// - 说明只留「后果不直观」的一句短话（SettingsHint），解释原理与罗列步骤的整句删掉。
//
// 状态归属不变：校时归 TimeSync.qml，报时归 AlarmEngine.qml（Main.qml 各实例化一次），
// 这里改开关就是改同一份状态，不另存副本。
ColumnLayout {
    id: settings
    objectName: "timeSyncSettings"
    spacing: Theme.gap

    // ---------------------------------------------------------------- 宿主接口
    property var timeSync: null
    property var alarmEngine: null
    // 时间格式：24 / 12（上午·下午），同样由 Main 持有。
    property string timeFormat: "24"
    signal timeFormatRequested(string mode)
    signal keyboardRequested()

    // 兼容旧调用点：分栏后页头归 SettingsPage，这两个属性保留但不再产生视觉影响。
    property bool headerVisible: false
    // 空串 = 整页（两段都显示）；"sync" / "chime" = 只显示一段。
    property string onlySection: ""

    // 只读的本机时间：每秒刷新一次。
    property string nowText: ""
    property int localOffsetMinutes: 0
    // 「恢复内置时区」的行内二次确认。
    property bool confirmingReset: false

    readonly property bool hasSync: settings.timeSync !== null && settings.timeSync !== undefined
    readonly property bool hasAlarm: settings.alarmEngine !== null && settings.alarmEngine !== undefined
    readonly property bool online: systemTools.musicNetworkOnline
    readonly property bool syncingNow: settings.hasSync && settings.timeSync.syncing === true
    readonly property bool customMode: settings.hasSync && settings.timeSync.apiMode === "custom"
    readonly property bool syncedOnce: settings.hasSync && settings.timeSync.syncedOnce === true
    readonly property bool chimeOn: settings.hasAlarm && settings.alarmEngine.chimeEnabled === true
    readonly property bool syncVisible: settings.onlySection === "" || settings.onlySection === "sync"
    readonly property bool chimeVisible: settings.onlySection === "" || settings.onlySection === "chime"

    // 时区只读值：终端不改系统时区，显示本机偏移；城市钟各按城市时区。
    readonly property string zoneText: TimeMath.formatOffset(settings.localOffsetMinutes)
                                        + " · " + I18n.t("本机")

    // 校时状态：进行中 → 上次结果。失败详情由 alertText 弹窗给，这里只放短状态。
    readonly property string syncStatus: {
        if (!settings.hasSync)
            return I18n.t("不可用")
        if (settings.timeSync.syncing)
            return I18n.t("校时中…")
        if (settings.timeSync.lastAttempt === "")
            return I18n.t("尚未校时")
        return (settings.timeSync.lastAttemptOk ? I18n.t("上次校时 ")
                                                : I18n.t("上次校时未成功 "))
               + settings.timeSync.lastAttempt
    }
    readonly property color syncStatusColor: {
        if (!settings.hasSync)
            return Theme.warning
        if (settings.syncingNow)
            return Theme.foreground
        if (settings.timeSync.alertText !== "")
            return Theme.danger
        if (settings.timeSync.lastAttempt !== "" && !settings.timeSync.lastAttemptOk)
            return Theme.danger
        if (settings.timeSync.lastAttempt === "")
            return Theme.warning
        return Theme.foreground
    }

    function refreshNow() {
        const parts = TimeMath.localParts(Date.now())
        settings.localOffsetMinutes = TimeMath.localOffsetMinutes(Date.now())
        const date = parts.year + I18n.t("年") + parts.month + I18n.t("月") + parts.day + I18n.t("日")
        const time = settings.timeFormat === "12"
                     ? TimeMath.formatHm12(parts) + " " +
                       (TimeMath.isAfternoon(parts.hour) ? I18n.t("下午") : I18n.t("上午"))
                     : TimeMath.formatHms(parts, false)
        settings.nowText = date + "  " + time
    }

    Component.onCompleted: settings.refreshNow()
    onOnlySectionChanged: settings.confirmingReset = false

    Timer {
        interval: 1000
        running: true
        repeat: true
        onTriggered: settings.refreshNow()
    }

    // 表盘配色已移到「个性化 → 颜色」：本页只留校时与报时。

    // ---------------------------------------------------------------- 校时
    SettingsSection {
        Layout.fillWidth: true
        visible: settings.syncVisible
        title: I18n.t("校时")
        iconName: "s_sync"

        SettingsRow {
            title: I18n.t("自动设置日期和时间")
            Switch {
                id: autoTimeSwitch
                objectName: "timeAutoSyncSwitch"
                implicitHeight: Theme.hit
                // 没联网时置灰：开关本身表达「当前不可用」，不再用长句解释。
                enabled: settings.online
                opacity: enabled ? 1 : 0.45
                Accessible.name: I18n.t("自动设置日期和时间")
                Binding {
                    target: autoTimeSwitch
                    property: "checked"
                    value: settings.hasSync ? settings.timeSync.autoSync : true
                }
                onClicked: if (settings.hasSync)
                               settings.timeSync.setAutoSync(!settings.timeSync.autoSync)
            }
        }

        SettingsRow {
            showDivider: true
            title: I18n.t("自动选择校时线路")
            Switch {
                id: autoRouteSwitch
                objectName: "timeAutoRouteSwitch"
                implicitHeight: Theme.hit
                Accessible.name: I18n.t("自动选择校时线路")
                Binding {
                    target: autoRouteSwitch
                    property: "checked"
                    value: settings.hasSync ? settings.timeSync.apiMode === "auto" : true
                }
                onClicked: if (settings.hasSync)
                               settings.timeSync.apiMode =
                                   settings.timeSync.apiMode === "auto" ? "custom" : "auto"
            }
        }

        // 自定义服务器：关掉自动选线路才出现，输入框铺整行（右侧槽只有半行宽）。
        SettingsRow {
            showDivider: true
            visible: settings.customMode
            title: I18n.t("校时服务器")
        }
        FieldLine {
            visible: settings.customMode
            CarField {
                objectName: "timeSyncHostField"
                Layout.fillWidth: true
                text: settings.hasSync ? settings.timeSync.customHost : ""
                placeholderText: "https://time.example.com"
                // 边输边存：TimeSync 的持久化挂在 customHost 变化上，切段销毁后不丢。
                onTextEdited: if (settings.hasSync) settings.timeSync.customHost = text
                onKeyboardRequested: settings.keyboardRequested()
            }
        }

        // 上次校时结果 + 手动入口：进行态留在原位，图标变灰即表示不可点。
        StatusRow {
            objectName: "timeSyncStatus"
            showDivider: true
            iconName: "s_timer"
            title: I18n.t("手动校时")
            text: settings.syncStatus
            valueColor: settings.syncStatusColor
            SettingsRowAction {
                objectName: "timeSyncStart"
                iconName: "s_refresh"
                label: settings.syncingNow ? I18n.t("校时中…") : I18n.t("立即校时")
                enabled: settings.online && settings.hasSync && !settings.syncingNow
                onClicked: if (settings.hasSync) settings.timeSync.syncTime()
            }
        }

        // 恢复内置时区会清掉已校时的城市偏移：危险操作，行内二次确认。
        SettingsRow {
            showDivider: true
            visible: settings.syncedOnce
            danger: true
            title: I18n.t("恢复内置时区")
            SettingsRowAction {
                objectName: "timeSyncReset"
                iconName: "s_refresh"
                label: I18n.t("恢复")
                visible: !settings.confirmingReset
                onClicked: settings.confirmingReset = true
            }
            Row {
                objectName: "timeSyncResetConfirm"
                visible: settings.confirmingReset
                spacing: Theme.gap / 2
                SettingsRowAction {
                    objectName: "timeSyncResetConfirmYes"
                    iconName: "s_check"
                    label: I18n.t("确认恢复")
                    onClicked: {
                        settings.confirmingReset = false
                        if (settings.hasSync) settings.timeSync.resetZones()
                    }
                }
                SettingsRowAction {
                    objectName: "timeSyncResetConfirmNo"
                    iconName: "s_close"
                    label: I18n.t("取消")
                    onClicked: settings.confirmingReset = false
                }
            }
        }
    }

    // ---------------------------------------------------------------- 本机时间
    SettingsSection {
        Layout.fillWidth: true
        visible: settings.syncVisible
        title: I18n.t("本机时间")
        iconName: "s_schedule"

        // 状态值行：调用点写 text，内部即 SettingsRow.value（GUI 审计/测试按 text 读取）。
        StatusRow {
            objectName: "timeNowValue"
            title: I18n.t("日期和时间")
            text: settings.nowText
        }
        StatusRow {
            objectName: "timeZoneValue"
            showDivider: true
            title: I18n.t("时区")
            text: settings.zoneText
        }
    }

    // ---------------------------------------------------------------- 时间格式
    SettingsSection {
        Layout.fillWidth: true
        visible: settings.syncVisible
        title: I18n.t("时间格式")
        iconName: "s_type"

        FlowRow {
            CarButton {
                objectName: "timeFormat24"
                compact: true
                text: I18n.t("24 小时")
                checked: settings.timeFormat === "24"
                Accessible.name: I18n.t("时间格式") + " " + I18n.t("24 小时")
                onClicked: settings.timeFormatRequested("24")
            }
            CarButton {
                objectName: "timeFormat12"
                compact: true
                text: I18n.t("上午/下午")
                checked: settings.timeFormat === "12"
                Accessible.name: I18n.t("时间格式") + " " + I18n.t("上午/下午")
                onClicked: settings.timeFormatRequested("12")
            }
        }
    }

    // ---------------------------------------------------------------- 报时
    SettingsSection {
        Layout.fillWidth: true
        visible: settings.chimeVisible
        title: I18n.t("报时")
        iconName: "s_bell"

        SettingsRow {
            iconName: "s_bell"
            title: I18n.t("整点报时")
            Switch {
                id: chimeSwitch
                objectName: "chimeSwitch"
                implicitHeight: Theme.hit
                enabled: settings.hasAlarm
                // 行标题已经写了「整点报时」，控件自带的文字不再重复显示；
                // text 保留，旧测试/审计按它读取文案。
                text: I18n.t("整点报时")
                contentItem: Item {
                    implicitWidth: chimeSwitch.indicator
                                   ? chimeSwitch.indicator.width + chimeSwitch.spacing : 0
                    implicitHeight: 0
                }
                Accessible.name: I18n.t("整点报时")
                Binding {
                    target: chimeSwitch
                    property: "checked"
                    value: settings.chimeOn
                }
                onClicked: if (settings.hasAlarm)
                               settings.alarmEngine.setChime(!settings.alarmEngine.chimeEnabled,
                                                             settings.alarmEngine.chimeFromHour,
                                                             settings.alarmEngine.chimeToHour)
            }
        }
    }

    // 报时时段：起 / 止各一个整点步进器。关掉报时时整段置灰而不是消失，页面高度不跳。
    SettingsSection {
        Layout.fillWidth: true
        visible: settings.chimeVisible
        enabled: settings.chimeOn
        opacity: settings.chimeOn ? 1 : 0.38
        title: I18n.t("时段")
        iconName: "s_timer"

        FlowRow {
            HourStepper {
                objectName: "chimeFromStepper"
                caption: I18n.t("起")
                value: settings.hasAlarm ? settings.alarmEngine.chimeFromHour : 8
                onAdjusted: function(delta) {
                    if (settings.hasAlarm)
                        settings.alarmEngine.chimeFromHour =
                            (settings.alarmEngine.chimeFromHour + delta + 24) % 24
                }
            }
            HourStepper {
                objectName: "chimeToStepper"
                caption: I18n.t("止")
                value: settings.hasAlarm ? settings.alarmEngine.chimeToHour : 22
                onAdjusted: function(delta) {
                    if (settings.hasAlarm)
                        settings.alarmEngine.chimeToHour =
                            (settings.alarmEngine.chimeToHour + delta + 24) % 24
                }
            }
        }
    }

    // 结束时间早于开始时间表示跨过午夜；整点只在 :00 触发（控件本身已表达，不写）。
    SettingsHint {
        Layout.fillWidth: true
        visible: settings.chimeVisible && settings.chimeOn
        text: I18n.t("结束时间早于开始时间时，视为跨过午夜")
    }
    // 与智能建议的联动：夜间收到的建议攒到早上第一次整点再播。
    SettingsHint {
        Layout.fillWidth: true
        visible: settings.chimeVisible && settings.chimeOn
        text: I18n.t("夜间建议会在早上第一次报时时补播")
    }

    // 线路失效/校时失败必须看清：失败详情多行且要「知道了」才收，所以仍走弹窗；
    // 常规状态已经在「手动校时」行的 value 里。
    Popup {
        id: syncAlert
        objectName: "timeSyncAlert"
        parent: Overlay.overlay
        // 位置在弹出前现算：mapToItem 不是响应式的，写成绑定只会在页面尚未排好版时
        // 求值一次。内容区取最近的可滚动视口（左栏与标题栏之外）居中。
        readonly property var hostWindow: settings.Window.window
        readonly property var vk: hostWindow ? hostWindow.virtualKeyboard : null
        readonly property bool keyboardVisible: vk !== null && vk.visible === true
        onKeyboardVisibleChanged: if (opened) place()
        function place() {
            const ov = Overlay.overlay
            if (!ov)
                return
            let view = settings
            while (view && view.contentY === undefined)
                view = view.parent
            const area = view || settings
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
        // 声明式：有 alertText 就弹，清了就收。
        visible: settings.hasSync ? settings.timeSync.alertText !== "" : false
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
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap
                MaterialIcon {
                    name: "link_off"
                    Layout.preferredWidth: 28 * Theme.scaleFactor
                    Layout.preferredHeight: 28 * Theme.scaleFactor
                }
                CarText {
                    fontPixelSize: Theme.fontGroup
                font.weight: Font.DemiBold
                    Layout.fillWidth: true
                    maximumLineCount: 1
                    elide: Text.ElideRight
                    text: I18n.t("校时接口不可用")
                }
            }
            CarText {
                objectName: "timeSyncAlertText"
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: settings.hasSync ? settings.timeSync.alertText : ""
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                IconButton {
                    objectName: "timeSyncAlertClose"
                    onClicked: {
                        if (settings.hasSync) settings.timeSync.clearAlert()
                        syncAlert.close()
                    }
                    label: I18n.t("知道了")
                    iconName: "s_close"
                }
            }
        }
    }

    // 供页面/测试观察：失败提示是否在屏上。
    readonly property bool alertPopupOpen: syncAlert.visible

    // ---------------------------------------------------------------- 复用件

    // 只读状态行：状态进 value（右对齐、16px 主色），同时以 text 暴露，
    // 供 GUI 审计/测试按文本读取（旧实现是标题下的一行灰字 CarText）。
    component StatusRow: SettingsRow {
        id: statusRow
        property string text: ""
        value: statusRow.text
    }

    // 一排整行铺开的胶囊选项：放不下自动换行，不挤进 SettingsRow 的右侧槽
    // （槽按规范最多占半行，高缩放下会压到标题）。
    component FlowRow: Item {
        id: flowRow
        default property alias content: flow.data
        width: parent ? parent.width : 0
        height: flow.implicitHeight + Theme.gap
        Flow {
            id: flow
            x: Theme.gap
            y: Theme.gap / 2
            width: Math.max(1, flowRow.width - Theme.gap * 2)
            spacing: Theme.gap / 2
        }
    }

    // 一行表单：输入框铺整行，右侧可带一个保存按钮（右侧槽放不下 URL）。
    component FieldLine: Item {
        id: fieldLine
        default property alias content: line.data
        width: parent ? parent.width : 0
        height: line.implicitHeight + Theme.gap
        RowLayout {
            id: line
            x: Theme.gap
            y: Theme.gap / 2
            width: Math.max(1, fieldLine.width - Theme.gap * 2)
            spacing: Theme.gap / 2
        }
    }

    // 小时步进器：复用 IconButton 的 48px 热区，只调小时（报时本身只在 :00 触发）。
    component HourStepper: RowLayout {
        id: stepper
        property string caption: ""
        property int value: 0
        signal adjusted(int delta)
        spacing: Theme.gap / 2
        CarText {
            text: stepper.caption
            maximumLineCount: 1
            elide: Text.ElideRight
        }
        IconButton {
            iconName: "remove"
            label: I18n.t("减少") + " " + stepper.caption
            onClicked: stepper.adjusted(-1)
        }
        CarText {
            objectName: "chimeHourValue"
            maximumLineCount: 1
            elide: Text.ElideRight
            horizontalAlignment: Text.AlignHCenter
            Layout.preferredWidth: 76 * Theme.scaleFactor
            text: (stepper.value < 10 ? "0" : "") + stepper.value + ":00"
            Accessible.name: stepper.caption + " " + stepper.value + I18n.t(" 点")
        }
        IconButton {
            iconName: "add"
            label: I18n.t("增加") + " " + stepper.caption
            onClicked: stepper.adjusted(1)
        }
    }
}
