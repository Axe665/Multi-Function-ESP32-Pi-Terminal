import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "TimeMath.js" as TimeMath

// 设置页的「时间与报时」分区：世界时钟校时 + 整点报时。
//
// 边界（与作者约定一致）：
// - 只做设置界面；校时状态归 TimeSync.qml，报时状态归 AlarmEngine.qml，两者都在
//   Main.qml 实例化一次，因此这里改完，时间页立刻是同一份状态。
// - 只有点「网络校时」才联网；失败如实显示，自定义模式不自动回退到公共接口。
// - 控件全部复用项目既有组件（CarButton / CarField / Switch / IconButton）与 Theme
//   token，热区不小于 Theme.hit（内部有 48px 下限），不引入新依赖。
SettingsGroup {
    id: settings

    property var timeSync: null
    property var alarmEngine: null
    // 指针表盘配色：auto / light / dark，由 Main 持有并持久化。
    property string clockFace: "auto"
    signal clockFaceRequested(string mode)
    // 时间格式：24 / 12（上午·下午），同样由 Main 持有。
    property string timeFormat: "24"
    signal timeFormatRequested(string mode)

    property string nowText: ""
    property int localOffsetMinutes: 0
    readonly property string statusText: {
        if (!timeSync) return ""
        if (timeSync.syncing) return I18n.t("正在校时") + "…"
        if (timeSync.lastAttempt === "") return I18n.t("尚未校时，世界时钟按内置标准时区显示")
        return (timeSync.lastAttemptOk ? I18n.t("上次校时 ") : I18n.t("上次校时未成功 "))
               + timeSync.lastAttempt
               + (timeSync.lastAttemptOk ? "" : I18n.t("，仍显示内置时区"))
    }

    function refreshNow() {
        const parts = TimeMath.localParts(Date.now())
        localOffsetMinutes = TimeMath.localOffsetMinutes(Date.now())
        const date = parts.year + I18n.t("年") + parts.month + I18n.t("月") + parts.day + I18n.t("日")
        const time = settings.timeFormat === "12"
                     ? TimeMath.formatHm12(parts) + " " +
                       (TimeMath.isAfternoon(parts.hour) ? I18n.t("下午") : I18n.t("上午"))
                     : TimeMath.formatHms(parts, false)
        nowText = date + "  " + time
    }

    Component.onCompleted: refreshNow()

    // 供页面/测试观察：线路失效弹窗是否在屏上。
    readonly property bool alertPopupOpen: syncAlert.visible

    iconName: "schedule"
    accentColor: "#8f7bff"
    title: I18n.t("时间与报时")
    subtitle: I18n.t("世界时钟校时与整点语音报时")
    // 空串 = 原来的整页（三段都显示）；"appearance"/"sync"/"chime" = 只显示一段。
    property string onlySection: ""
    signal keyboardRequested()

    // ------------------------------------------------------------ 表盘配色
    // 子页形态：只显示这一段（设置分类改成卡片后，一页只放一段）。
    ColumnLayout {
        Layout.fillWidth: true
        visible: settings.onlySection === "" || settings.onlySection === "appearance"
        spacing: Theme.gap / 2


    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.gap / 2
        CarText {
            Layout.fillWidth: true
            maximumLineCount: 1
            elide: Text.ElideRight
            text: I18n.t("指针表盘配色")
        }
        CarButton {
            objectName: "clockFaceLight"
            text: I18n.t("白")
            checked: settings.clockFace === "light"
            onClicked: settings.clockFaceRequested("light")
        }
        CarButton {
            objectName: "clockFaceDark"
            text: I18n.t("黑")
            checked: settings.clockFace === "dark"
            onClicked: settings.clockFaceRequested("dark")
        }
        CarButton {
            objectName: "clockFaceAuto"
            text: I18n.t("跟随白天夜晚")
            checked: settings.clockFace === "auto"
            onClicked: settings.clockFaceRequested("auto")
        }
    }
    CarText { fontPixelSize: Theme.fontNote;
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        subdued: true
        text: I18n.t("自动模式：06:00–17:59 用浅色盘面，其余时间用深色盘面；城市钟按各自城市的时间判断。")
    }
    }

    // ------------------------------------------------------------ 日期与时间（自动校时）
    // 子页形态：只显示这一段（设置分类改成卡片后，一页只放一段）。
    ColumnLayout {
        Layout.fillWidth: true
        visible: settings.onlySection === "" || settings.onlySection === "sync"
        spacing: Theme.gap / 2


    // 仿系统「日期和时间」设置：开关 + 只读值，用户不需要点「校时」。
    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.gap / 2
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 0
            CarText {
                Layout.fillWidth: true
                maximumLineCount: 1
                elide: Text.ElideRight
                text: I18n.t("自动设置日期和时间")
            }
        }
        Switch {
            id: autoTimeSwitch
            objectName: "timeAutoSyncSwitch"
            implicitHeight: Theme.hit
            // 没联网时置灰：不再用长说明提醒，开关本身表达“当前不可用”。
            enabled: systemTools.musicNetworkOnline
            opacity: enabled ? 1.0 : 0.45
            Accessible.name: I18n.t("自动设置日期和时间")
            Binding {
                target: autoTimeSwitch
                property: "checked"
                value: settings.timeSync ? settings.timeSync.autoSync : true
            }
            onClicked: if (settings.timeSync) settings.timeSync.setAutoSync(!settings.timeSync.autoSync)
        }
        // 方案 §0.1-21：系统 NTP 是基线，应用校时只做无 NTP/离线的兜底。
        CarText { fontPixelSize: Theme.fontNote;
            objectName: "timeSyncNote"
            text: I18n.t("系统时间由部署的 NTP（systemd-timesyncd / chrony）保证；此处自动校时用于无 NTP 或离线环境兜底。")
            subdued: true
            Layout.fillWidth: true
            wrapMode: Text.Wrap
        }
    }

    // 只读的当前日期与时间
    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.gap / 2
        CarText {
            Layout.fillWidth: true
            maximumLineCount: 1
            elide: Text.ElideRight
            text: I18n.t("日期和时间")
        }
        CarText { fontPixelSize: Theme.fontNote;
            objectName: "timeNowValue"
            maximumLineCount: 1
            elide: Text.ElideRight
            subdued: true
            text: settings.nowText
        }
    }
    Timer {
        interval: 1000
        running: true
        repeat: true
        onTriggered: settings.refreshNow()
    }

    // 自动选线路：开 = 线路一回退线路二，关 = 只用自定义服务器
    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.gap / 2
        CarText {
            Layout.fillWidth: true
            maximumLineCount: 1
            elide: Text.ElideRight
            text: I18n.t("自动选择校时线路")
        }
        Switch {
            id: autoRouteSwitch
            objectName: "timeAutoRouteSwitch"
            implicitHeight: Theme.hit
            Accessible.name: I18n.t("自动选择校时线路")
            Binding {
                target: autoRouteSwitch
                property: "checked"
                value: settings.timeSync ? settings.timeSync.apiMode === "auto" : true
            }
            onClicked: if (settings.timeSync)
                           settings.timeSync.apiMode =
                               settings.timeSync.apiMode === "auto" ? "custom" : "auto"
        }
    }
    CarField { plainHint: true
        objectName: "timeSyncHostField"
        autoWidth: true
        visible: settings.timeSync ? settings.timeSync.apiMode === "custom" : false
        text: settings.timeSync ? settings.timeSync.customHost : ""
        placeholderText: "https://time.example.com"
        onTextChanged: if (settings.timeSync) settings.timeSync.customHost = text
    }

    // 时区（只读）：终端不修改系统时区，这里显示本机偏移；城市钟各按城市时区
    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.gap / 2
        CarText {
            Layout.fillWidth: true
            maximumLineCount: 1
            elide: Text.ElideRight
            text: I18n.t("时区")
        }
        CarText { fontPixelSize: Theme.fontNote;
            objectName: "timeZoneValue"
            maximumLineCount: 1
            elide: Text.ElideRight
            subdued: true
            text: TimeMath.formatOffset(settings.localOffsetMinutes) + I18n.t("，") + I18n.t("本机")
        }
    }

    // 时间格式：24 小时 / 上午·下午
    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.gap / 2
        CarText {
            Layout.fillWidth: true
            maximumLineCount: 1
            elide: Text.ElideRight
            text: I18n.t("时间格式")
        }
        CarButton {
            objectName: "timeFormat24"
            text: I18n.t("24 小时")
            checked: settings.timeFormat === "24"
            onClicked: settings.timeFormatRequested("24")
        }
        CarButton {
            objectName: "timeFormat12"
            text: I18n.t("上午/下午")
            checked: settings.timeFormat === "12"
            onClicked: settings.timeFormatRequested("12")
        }
    }

    // 上次校时结果 + 手动入口（自动挡下平时不用点）
    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.gap / 2
        CarText { fontPixelSize: Theme.fontNote;
            objectName: "timeSyncStatus"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            subdued: true
            text: settings.statusText
        }
        CarButton {
            iconName: "refresh"
            compact: true
            objectName: "timeSyncReset"
            visible: settings.timeSync ? settings.timeSync.syncedOnce : false
            text: I18n.t("恢复内置时区")
            onClicked: if (settings.timeSync) settings.timeSync.resetZones()
        }
        CarButton {
            objectName: "timeSyncStart"
            visible: settings.timeSync ? !settings.timeSync.syncing : false
            enabled: systemTools.musicNetworkOnline
            text: I18n.t("立即校时")
            onClicked: if (settings.timeSync) settings.timeSync.syncTime()
            compact: true
            iconName: "schedule"
        }
    }
    }

    // ------------------------------------------------------------ 整点报时
    // 子页形态：只显示这一段（设置分类改成卡片后，一页只放一段）。
    ColumnLayout {
        Layout.fillWidth: true
        visible: settings.onlySection === "" || settings.onlySection === "chime"
        spacing: Theme.gap / 2


    Switch {
        id: chimeSwitch
        objectName: "chimeSwitch"
        Layout.fillWidth: true
        text: I18n.t("整点报时")
        font.pointSize: Theme.body
        implicitHeight: Theme.hit
        enabled: settings.alarmEngine !== null
        Binding {
            target: chimeSwitch
            property: "checked"
            value: settings.alarmEngine ? settings.alarmEngine.chimeEnabled : false
        }
        onClicked: if (settings.alarmEngine)
                       settings.alarmEngine.setChime(!settings.alarmEngine.chimeEnabled,
                                                     settings.alarmEngine.chimeFromHour,
                                                     settings.alarmEngine.chimeToHour)
    }
    // 与智能建议的联动需要在设置里讲清楚，否则用户会以为夜间建议丢了。
    // 字号与下面的说明行保持一致（默认 Theme.body）；之前用 fontCaption
    // 比其他说明小一档，读起来像脚注而不是设置项的解释。
    CarText { fontPixelSize: Theme.fontNote;
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        subdued: true
        text: I18n.t("仅在「夜间建议语音播报」开启后生效：开启报时则攒到早上（5–11 点）"
                     + "第一次整点报时一起播报，否则收到即播。")
    }
    RowLayout {
        Layout.fillWidth: true
        visible: settings.alarmEngine ? settings.alarmEngine.chimeEnabled : false
        spacing: Theme.gap / 2
        HourStepper {
            objectName: "chimeFromStepper"
            caption: I18n.t("起")
            value: settings.alarmEngine ? settings.alarmEngine.chimeFromHour : 8
            onAdjusted: function(delta) {
                if (settings.alarmEngine)
                    settings.alarmEngine.chimeFromHour =
                        (settings.alarmEngine.chimeFromHour + delta + 24) % 24
            }
        }
        Item { Layout.fillWidth: true }
        HourStepper {
            objectName: "chimeToStepper"
            caption: I18n.t("止")
            value: settings.alarmEngine ? settings.alarmEngine.chimeToHour : 22
            onAdjusted: function(delta) {
                if (settings.alarmEngine)
                    settings.alarmEngine.chimeToHour =
                        (settings.alarmEngine.chimeToHour + delta + 24) % 24
            }
        }
    }
    CarText { fontPixelSize: Theme.fontNote;
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        subdued: true
        text: I18n.t("起止按小时且含两端；起晚于止表示跨午夜。只在整点播报语音，闹钟响铃或再响等待期间跳过。")
    }
    CarText {
        Layout.fillWidth: true
        visible: settings.alarmEngine === null
        wrapMode: Text.Wrap
        text: I18n.t("闹钟引擎未连接，整点报时暂不可用。")
    }

    // 线路失效/校时失败必须弹出来看清：与闹钟响铃弹窗同一套 Popup 机制（挂在
    // Overlay.overlay 上，不新建 Window），换线路时也会弹，不会只在状态行里悄悄换。
    Popup {
        id: syncAlert
        objectName: "timeSyncAlert"
        parent: Overlay.overlay
        // 键盘可见时上移，避免弹窗里的输入框被挡。
        x: parent ? (parent.width - width) / 2 : 0
        y: {
            const host = parent ? parent.Window.window : null
            const kb = host ? host.virtualKeyboard : null
            const centered = parent ? Math.max(0, (parent.height - height) / 2) : 0
            if (!host || !kb || !kb.visible) return centered
            return Math.max(0, Math.min(centered, host.height - kb.y - height - Theme.gap))
        }
        modal: true
        dim: true
        closePolicy: Popup.CloseOnEscape
        // 声明式：有 alertText 就弹，清了就收（不再靠信号里手动 open/close）。
        visible: settings.timeSync ? settings.timeSync.alertText !== "" : false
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
                    heading: true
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
                text: settings.timeSync ? settings.timeSync.alertText : ""
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                CarButton {
                    objectName: "timeSyncAlertClose"
                    accent: true
                    text: I18n.t("知道了")
                    onClicked: {
                        if (settings.timeSync) settings.timeSync.clearAlert()
                        syncAlert.close()
                    }
                }
            }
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
}
