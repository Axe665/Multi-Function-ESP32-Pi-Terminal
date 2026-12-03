import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "TimeMath.js" as TimeMath

// 「时间 → 校时」整页（设置左栏第 3 项），按 docs/design/settings-design-system.md 重做。
//
// 三段：表盘 / 校时 / 报时。状态仍然归 TimeSync.qml 与 AlarmEngine.qml（Main.qml 各
// 实例化一次），本页只做呈现层重排，不在页面里留第二份状态。
//
// 与旧 TimeSyncSettings.qml 的差别（逐条对应改造要求）：
// - 长说明删掉。只留四句后果不直观的 SettingsHint：表盘昼夜、跨午夜、夜间建议时段、未校时。
// - 只读的「日期和时间」「时区」收进「本机时间」一张卡，可操作项收进「校时」一张卡。
// - 「立即校时」进行中不再整块消失：按钮留在原位，文案换「校时中…」并禁用。
// - 校时失败不再弹整屏 modal：失败原因落在状态行（danger 红字），「立即校时」原地重试。
// - 「恢复内置时区」改成行内二次确认：点一次在原行展开「确认 / 取消」，不弹对话框。
// - 自定义服务器地址边输边校验，非法时在输入框下面给一行警示。
// - HourStepper（起 / 止）保留，搬进独立的「时段」卡。
//
// 与宿主的接口沿用旧文件的同名属性，Main.qml 换成新页面时接入点不用改：
//   timeSync / alarmEngine / clockFace / timeFormat，
//   信号 clockFaceRequested / timeFormatRequested / keyboardRequested。
// onlySection 与 headerVisible 只为兼容旧的「一个组件切三段」装配：新装配应是
// 一个页面 + 三段内容，不再需要它们。
ColumnLayout {
    id: root
    objectName: "timeSyncSettingsPage"
    spacing: Theme.gap

    // ---------------------------------------------------------------- 宿主接口
    property var timeSync: null
    property var alarmEngine: null
    // 指针表盘配色：auto / light / dark，由 Main 持有并持久化。
    property string clockFace: "auto"
    // 时间格式：24 / 12（上午·下午），同样由 Main 持有。
    property string timeFormat: "24"
    signal clockFaceRequested(string mode)
    signal timeFormatRequested(string mode)
    signal keyboardRequested()

    // 兼容旧调用点：分栏后没有卡片头；只有一段的子页形态被三段内容取代。
    property bool headerVisible: false
    property string onlySection: ""

    // 只读信息：本页每秒刷新一次（旧实现同样在分区里跑 Timer）。
    property string nowText: ""
    property int localOffsetMinutes: 0

    // 危险操作的行内二次确认。
    property bool confirmingReset: false

    // ---------------------------------------------------------------- 状态读取
    readonly property bool hasSync: root.timeSync !== null && root.timeSync !== undefined
    readonly property bool hasAlarm: root.alarmEngine !== null && root.alarmEngine !== undefined
    readonly property bool online: systemTools.musicNetworkOnline
    readonly property bool syncingNow: root.hasSync && root.timeSync.syncing === true
    readonly property bool customMode: root.hasSync && root.timeSync.apiMode === "custom"
    readonly property bool syncedOnce: root.hasSync && root.timeSync.syncedOnce === true
    readonly property bool chimeOn: root.hasAlarm && root.alarmEngine.chimeEnabled === true

    // 时区只读值：终端不改系统时区，这里显示本机偏移；城市钟各按城市时区。
    readonly property string zoneText:
        TimeMath.formatOffset(root.localOffsetMinutes) + " · " + I18n.t("本机")

    // 自定义地址的实时校验：与 TimeSync.buildProviderQueue 的前缀判断保持一致。
    readonly property string customHostText: root.hasSync ? String(root.timeSync.customHost) : ""
    readonly property bool hostInvalid: root.customMode && root.customHostText.trim() !== ""
                                        && !/^https?:\/\//i.test(root.customHostText.trim())

    // 状态行：进行中 → 失败原因 → 上次结果。失败原因来自 TimeSync.alertText，
    // 旧实现用它弹整屏 modal，现在只落在这一行里。
    readonly property bool syncFailed: root.hasSync && !root.syncingNow
                                       && root.timeSync.alertText !== ""
    readonly property string statusLine: {
        if (!root.hasSync)
            return ""
        if (root.syncingNow)
            return I18n.t("校时中…")
        if (root.timeSync.alertText !== "")
            return root.timeSync.alertText
        if (root.timeSync.lastAttempt === "")
            return I18n.t("尚未校时")
        return (root.timeSync.lastAttemptOk ? I18n.t("上次校时 ")
                                            : I18n.t("上次校时未成功 "))
               + root.timeSync.lastAttempt
    }
    readonly property string statusIconName: root.syncingNow ? "s_sync"
                                             : root.syncFailed ? "s_warning"
                                             : root.hasSync && root.timeSync.lastAttemptOk ? "s_check_circle"
                                             : "s_info"
    readonly property color statusTint: root.syncFailed ? Theme.danger
                                        : root.syncingNow ? Theme.accent
                                        : Theme.onSurfaceVariant
    // 兼容旧审计/测试：旧实现是「失败弹窗是否在屏上」，现在语义等价于「失败提示是否可见」。
    readonly property bool alertPopupOpen: root.syncFailed

    // ---------------------------------------------------------------- 分段数据
    readonly property var allSegments: [
        { key: "appearance", title: I18n.t("表盘"), icon: "s_palette", component: appearanceSegment },
        { key: "sync", title: I18n.t("校时"), icon: "s_sync", component: syncSegment },
        { key: "chime", title: I18n.t("报时"), icon: "s_bell", component: chimeSegment }
    ]
    // onlySection 为空 = 正常的三段页；非空 = 旧装配里的单段子页，只留那一段。
    readonly property var segments: {
        if (root.onlySection === "")
            return root.allSegments
        const picked = []
        for (let i = 0; i < root.allSegments.length; ++i)
            if (root.allSegments[i].key === root.onlySection)
                picked.push(root.allSegments[i])
        return picked.length > 0 ? picked : root.allSegments
    }

    property alias currentIndex: segmented.currentIndex
    signal segmentActivated(int index)

    onOnlySectionChanged: if (segmented) segmented.currentIndex = 0

    // ---------------------------------------------------------------- 时间刷新
    function refreshNow() {
        const parts = TimeMath.localParts(Date.now())
        root.localOffsetMinutes = TimeMath.localOffsetMinutes(Date.now())
        const date = parts.year + I18n.t("年") + parts.month + I18n.t("月") + parts.day + I18n.t("日")
        const time = root.timeFormat === "12"
                     ? TimeMath.formatHm12(parts) + " " +
                       (TimeMath.isAfternoon(parts.hour) ? I18n.t("下午") : I18n.t("上午"))
                     : TimeMath.formatHms(parts, false)
        root.nowText = date + "  " + time
    }

    // 恢复内置时区：清掉已校时的城市偏移，城市选择保留。清之前先问一句。
    function resetZones() {
        root.confirmingReset = false
        if (root.hasSync)
            root.timeSync.resetZones()
    }

    onTimeFormatChanged: root.refreshNow()
    Component.onCompleted: root.refreshNow()

    Timer {
        interval: 1000
        running: true
        repeat: true
        onTriggered: root.refreshNow()
    }

    // ---------------------------------------------------------------- 页面主体
    SettingsSegmented {
        id: segmented
        Layout.fillWidth: true
        segments: root.segments
        onSegmentActivated: function(index) { root.segmentActivated(index) }
    }

    // ---------------------------------------------------------------- 表盘
    Component {
        id: appearanceSegment

        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("表盘")

                // 选项整行铺开、放不下自动换行：三个按钮塞进 SettingsRow 的右侧槽
                // （上限半宽）在高缩放下会压住标题。
                SettingsRow {
                    objectName: "clockFaceRow"
                    iconName: "s_palette"
                    title: I18n.t("指针表盘配色")
                }
                ChoiceFlow {
                    CarButton {
                        objectName: "clockFaceLight"
                        text: I18n.t("白")
                        checked: root.clockFace === "light"
                        Accessible.name: I18n.t("指针表盘配色") + " " + I18n.t("白")
                        onClicked: root.clockFaceRequested("light")
                    }
                    CarButton {
                        objectName: "clockFaceDark"
                        text: I18n.t("黑")
                        checked: root.clockFace === "dark"
                        Accessible.name: I18n.t("指针表盘配色") + " " + I18n.t("黑")
                        onClicked: root.clockFaceRequested("dark")
                    }
                    CarButton {
                        objectName: "clockFaceAuto"
                        text: I18n.t("跟随昼夜")
                        checked: root.clockFace === "auto"
                        Accessible.name: I18n.t("指针表盘配色") + " " + I18n.t("跟随昼夜")
                        onClicked: root.clockFaceRequested("auto")
                    }
                }

                SettingsRow {
                    objectName: "timeFormatRow"
                    showDivider: true
                    iconName: "s_schedule"
                    title: I18n.t("时间格式")
                }
                ChoiceFlow {
                    CarButton {
                        objectName: "timeFormat24"
                        text: I18n.t("24 小时")
                        checked: root.timeFormat === "24"
                        Accessible.name: I18n.t("时间格式") + " " + I18n.t("24 小时")
                        onClicked: root.timeFormatRequested("24")
                    }
                    CarButton {
                        objectName: "timeFormat12"
                        text: I18n.t("上午/下午")
                        checked: root.timeFormat === "12"
                        Accessible.name: I18n.t("时间格式") + " " + I18n.t("上午/下午")
                        onClicked: root.timeFormatRequested("12")
                    }
                }
            }

            // 自动挡按当地小时切盘面，这条后果不直观，留一句。
            SettingsHint {
                Layout.fillWidth: true
                visible: root.clockFace === "auto"
                iconName: "s_info"
                text: I18n.t("6–18 点用浅色盘面")
            }
        }
    }

    // ---------------------------------------------------------------- 校时
    Component {
        id: syncSegment

        ColumnLayout {
            spacing: Theme.gap

            // 只读信息单独一张卡：这两项都不接受操作，和开关混排会让人以为是可点的。
            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("本机时间")

                SettingsRow {
                    objectName: "timeNowRow"
                    iconName: "s_calendar"
                    title: I18n.t("日期和时间")
                    description: root.nowText
                }

                SettingsRow {
                    objectName: "timeZoneRow"
                    showDivider: true
                    iconName: "s_globe"
                    title: I18n.t("时区")
                    description: root.zoneText
                }
            }

            // 可操作项一张卡：自动校时 → 线路 → 自定义地址 → 状态 → 两个动作。
            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("校时")

                SettingsRow {
                    objectName: "timeAutoSyncRow"
                    iconName: "s_sync"
                    title: I18n.t("自动设置日期和时间")
                    Switch {
                        id: autoTimeSwitch
                        objectName: "timeAutoSyncSwitch"
                        implicitHeight: Theme.hit
                        // 没联网时置灰：开关本身就表达「当前不可用」，不再写长句。
                        enabled: root.online
                        Accessible.name: I18n.t("自动设置日期和时间")
                        Binding {
                            target: autoTimeSwitch
                            property: "checked"
                            value: root.hasSync ? root.timeSync.autoSync : true
                        }
                        onClicked: if (root.hasSync)
                                       root.timeSync.setAutoSync(!root.timeSync.autoSync)
                    }
                }

                SettingsRow {
                    objectName: "timeAutoRouteRow"
                    showDivider: true
                    iconName: "s_route"
                    title: I18n.t("自动选择校时线路")
                    Switch {
                        id: autoRouteSwitch
                        objectName: "timeAutoRouteSwitch"
                        implicitHeight: Theme.hit
                        Accessible.name: I18n.t("自动选择校时线路")
                        Binding {
                            target: autoRouteSwitch
                            property: "checked"
                            value: root.hasSync ? root.timeSync.apiMode === "auto" : true
                        }
                        onClicked: if (root.hasSync)
                                       root.timeSync.apiMode =
                                           root.timeSync.apiMode === "auto" ? "custom" : "auto"
                    }
                }

                // 自定义服务器：关掉自动选线路才出现；地址边输边校验。
                SettingsRow {
                    objectName: "timeSyncHostRow"
                    visible: root.customMode
                    showDivider: true
                    iconName: "s_server"
                    title: I18n.t("校时服务器")
                }

                Item {
                    objectName: "timeSyncHostSlot"
                    visible: root.customMode
                    width: parent ? parent.width : 0
                    height: hostField.implicitHeight + Theme.gap

                    CarField {
                        id: hostField
                        objectName: "timeSyncHostField"
                        x: Theme.gap
                        y: Theme.gap / 2
                        width: Math.max(1, parent.width - Theme.gap * 2)
                        // 右侧让出对勾的位置，文字不会压到它下面。
                        rightPadding: Theme.gap + (hostOk.visible ? 22 * Theme.scaleFactor : 0)
                        text: root.hasSync ? root.timeSync.customHost : ""
                        placeholderText: "https://time.example.com"
                        // 边输边存：TimeSync 的持久化挂在 customHost 变化上，改成失焦才存的话，
                        // 切到别的段时输入框被销毁，没失焦的内容会丢。校验提示仍然是实时的。
                        onTextEdited: if (root.hasSync) root.timeSync.customHost = text
                        onKeyboardRequested: root.keyboardRequested()
                    }
                    // 合法就给个对勾：进到这一段就知道地址能不能用，不用等点校时。
                    MaterialIcon {
                        id: hostOk
                        visible: root.customHostText.trim() !== "" && !root.hostInvalid
                        anchors.right: hostField.right
                        anchors.rightMargin: Theme.gap
                        anchors.verticalCenter: hostField.verticalCenter
                        width: 18 * Theme.scaleFactor
                        height: width
                        name: "s_check"
                    }
                }

                // 输入校验：旧实现要等到点「立即校时」才由后端报错，这里边输边提示。
                SettingsHint {
                    objectName: "timeSyncHostHint"
                    visible: root.customMode && root.hostInvalid
                    warning: true
                    iconName: "s_warning"
                    x: Theme.gap
                    width: Math.max(1, parent ? parent.width - Theme.gap * 2 : 0)
                    text: I18n.t("需以 http:// 或 https:// 开头")
                }

                // 状态行：进行中 / 失败红字 / 上次结果都落在触发点旁边。
                StatusLine {
                    objectName: "timeSyncStatus"
                    visible: root.statusLine !== ""
                    x: Theme.gap
                    width: Math.max(1, parent ? parent.width - Theme.gap * 2 : 0)
                    text: root.statusLine
                    iconName: root.statusIconName
                    tint: root.statusTint
                }

                SettingsRow {
                    objectName: "timeSyncStartRow"
                    showDivider: true
                    iconName: "s_refresh"
                    title: I18n.t("手动校时")
                    CarButton {
                        objectName: "timeSyncStart"
                        compact: true
                        // 进行态留在原位：只换文案并禁用，按钮不消失、行高不变。
                        text: root.syncingNow ? I18n.t("校时中…") : I18n.t("立即校时")
                        enabled: root.online && !root.syncingNow && !root.hostInvalid
                        onClicked: if (root.hasSync) root.timeSync.syncTime()
                    }
                }

                // 恢复内置时区会清掉已校时的城市偏移，属于「清了要重新校时」的危险操作。
                SettingsRow {
                    objectName: "timeSyncResetRow"
                    showDivider: true
                    visible: root.syncedOnce
                    iconName: "s_refresh"
                    danger: true
                    title: I18n.t("恢复内置时区")

                    CarButton {
                        objectName: "timeSyncReset"
                        compact: true
                        danger: true
                        text: I18n.t("恢复")
                        visible: !root.confirmingReset
                        onClicked: root.confirmingReset = true
                    }
                    Row {
                        objectName: "timeSyncResetConfirm"
                        visible: root.confirmingReset
                        spacing: Theme.gap / 2
                        IconButton {
                            objectName: "timeSyncResetConfirmYes"
                            iconName: "s_check"
                            label: I18n.t("确认恢复")
                            onClicked: root.resetZones()
                        }
                        IconButton {
                            objectName: "timeSyncResetConfirmNo"
                            iconName: "s_close"
                            label: I18n.t("取消")
                            onClicked: root.confirmingReset = false
                        }
                    }
                }
            }

            // 未校时按内置标准时区显示（伦敦/纽约可能有夏令时偏差），这条不直观。
            SettingsHint {
                Layout.fillWidth: true
                visible: !root.syncedOnce && !root.syncingNow
                iconName: "s_info"
                text: I18n.t("未校时用内置时区")
            }
        }
    }

    // ---------------------------------------------------------------- 报时
    Component {
        id: chimeSegment

        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true

                SettingsRow {
                    objectName: "chimeRow"
                    iconName: "s_bell"
                    title: I18n.t("整点报时")
                    Switch {
                        id: chimeSwitch
                        objectName: "chimeSwitch"
                        implicitHeight: Theme.hit
                        enabled: root.hasAlarm
                        Accessible.name: I18n.t("整点报时")
                        Binding {
                            target: chimeSwitch
                            property: "checked"
                            value: root.chimeOn
                        }
                        onClicked: if (root.hasAlarm)
                                       root.alarmEngine.setChime(!root.alarmEngine.chimeEnabled,
                                                                 root.alarmEngine.chimeFromHour,
                                                                 root.alarmEngine.chimeToHour)
                    }
                }
            }

            // 报时时段：起 / 止两个小时步进器。这是整点报时的时段设置，必须保留。
            // 关掉报时时整段置灰而不是隐藏，页面高度不跳。
            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("时段")
                enabled: root.chimeOn
                opacity: root.chimeOn ? 1 : 0.38

                Flow {
                    x: Theme.gap
                    y: Theme.gap / 2
                    width: Math.max(1, parent ? parent.width - Theme.gap * 2 : 0)
                    spacing: Theme.gap

                    HourStepper {
                        objectName: "chimeFromStepper"
                        caption: I18n.t("起")
                        value: root.hasAlarm ? root.alarmEngine.chimeFromHour : 8
                        onAdjusted: function(delta) {
                            if (root.hasAlarm)
                                root.alarmEngine.chimeFromHour =
                                    (root.alarmEngine.chimeFromHour + delta + 24) % 24
                        }
                    }
                    HourStepper {
                        objectName: "chimeToStepper"
                        caption: I18n.t("止")
                        value: root.hasAlarm ? root.alarmEngine.chimeToHour : 22
                        onAdjusted: function(delta) {
                            if (root.hasAlarm)
                                root.alarmEngine.chimeToHour =
                                    (root.alarmEngine.chimeToHour + delta + 24) % 24
                        }
                    }
                }
            }

            // 起晚于止表示跨午夜；整点报时只在 :00 触发（控件本身已表达，不写）。
            SettingsHint {
                Layout.fillWidth: true
                visible: root.chimeOn
                iconName: "s_info"
                text: I18n.t("起晚于止即跨午夜")
            }

            // 与智能建议的联动：夜间收到的建议不会立刻播，攒到早上第一次整点。
            SettingsHint {
                Layout.fillWidth: true
                visible: root.chimeOn
                iconName: "s_info"
                text: I18n.t("夜间建议攒到早上播")
            }
        }
    }

    // ---------------------------------------------------------------- 复用件

    // 一排选项（表盘配色、时间格式）：整行铺开，放不下自动换到下一行。
    // 选项不能塞进 SettingsRow 的右侧槽——那里限宽半行，高缩放下会压住标题。
    component ChoiceFlow: Item {
        id: choice
        default property alias content: flow.data

        width: parent ? parent.width : 0
        height: flow.implicitHeight + Theme.gap

        Flow {
            id: flow
            x: Theme.gap
            y: Theme.gap / 4
            width: Math.max(1, choice.width - Theme.gap * 2)
            spacing: Theme.gap / 2
        }
    }

    // 状态行：一行图标 + 一句说明，进行态 accent、失败态 danger，与「立即校时」同屏。
    component StatusLine: RowLayout {
        id: line
        property string text: ""
        property string iconName: "s_info"
        property color tint: Theme.onSurfaceVariant

        spacing: Theme.gap / 2

        MaterialIcon {
            Layout.preferredWidth: 18 * Theme.scaleFactor
            Layout.preferredHeight: 18 * Theme.scaleFactor
            name: line.iconName
            tint: line.tint
        }
        CarText {
            Layout.fillWidth: true
            fontPixelSize: Theme.fontNote
            color: line.tint
            wrapMode: Text.Wrap
            text: line.text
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
            heading: true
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
