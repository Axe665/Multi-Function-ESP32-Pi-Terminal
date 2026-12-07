import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 首次开机向导（OOBE）。只在“注册表里一个用户都没有”时由 Main.qml 加载，
// 挂在 Overlay.overlay 的 Loader 上（z=50000），盖住 SessionGate（z=20000）。
//
// 数据流：WelcomeStep → AdminStep（名字 + PIN×2）→ RecoveryStep（恢复码）
//        → NetworkStep（只读状态）→ DoneStep（最后一次点击才落盘）。
// 所有“是否需要向导 / 恢复码 / 创建结果 / 自动登录”都在 OnboardingController，
// 本文件只做步骤编排与视觉。
//
// 版式：≥900 宽时左栏「品牌 + 步骤号」固定，右侧内容卡片；窄屏收成单列，
// 步骤号并到顶部进度条里。
Item {
    id: wizard
    objectName: "onboardingWizard"

    property int step: 0
    property string displayName: ""
    property string pin: ""
    property var hostWindow: null
    // 键盘避让开关：由键盘顶部那个按钮切换。与 Main.qml 的 win.keyboardAvoidEnabled
    // 同一套语义——向导以前没接这个信号，按钮点了既不关避让、图标也不变。
    property bool keyboardAvoidEnabled: true

    // 两栏判定：左栏固定宽度，右栏内容有上限，窄屏才退回单列。
    readonly property bool wide: wizard.width >= 900
    readonly property real railWidth: 250 * Theme.scaleFactor
    readonly property real cardPadding: wizard.wide ? Theme.space5 : Theme.space4
    readonly property real contentWidth: Math.max(0, wizard.wide
        ? Math.min(760, wizard.width - wizard.railWidth - Theme.margin * 3)
        : wizard.width - Theme.margin * 2)
    readonly property real contentX: wizard.wide
        ? Theme.margin * 2 + wizard.railWidth
        : (wizard.width - wizard.contentWidth) / 2

    readonly property var stepFiles: [
        "WelcomeStep.qml", "AdminStep.qml", "RecoveryStep.qml", "NetworkStep.qml", "DoneStep.qml"
    ]

    // 全屏向导按屏幕高度定位，不乘界面缩放：缩放只影响字号与热区，
    // 若纵向坐标也乘 0.75，底部按钮会被顶到软键盘（y≈256-524）里。
    readonly property real headerY: wizard.wide ? Theme.margin : Theme.space4
    readonly property real contentTop: wizard.headerY + header.implicitHeight + Theme.space4
    // 底部按钮占一条 48 高的带子，卡片与它之间留 Theme.margin。
    readonly property real contentBottom: wizard.height - Theme.hit - Theme.margin * 2
    readonly property real keyboardTopY: onboardKeyboard.visible ? onboardKeyboard.y : 1e9
    // 键盘上沿压到卡片底部时整块内容上移，最多移到标题下面。
    readonly property real contentShift: {
        if (wizard.keyboardTopY >= 1e9 || !wizard.keyboardAvoidEnabled) return 0
        const overlap = wizard.contentBottom - wizard.keyboardTopY + 12
        return Math.max(0, Math.min(wizard.contentTop, overlap))
    }

    function goTo(index) {
        if (index < 0 || index >= stepFiles.length) return
        hideKeyboard()
        clearKeyboardAvoid()
        step = index
    }
    function showKeyboard(chinese, upper) {
        onboardKeyboard.chineseMode = chinese
        onboardKeyboard.uppercase = upper
        onboardKeyboard.show()
    }
    function hideKeyboard() { onboardKeyboard.hide() }
    // 输入框获得焦点后调用：把控件交给避让引擎，它自己找可滚容器。
    function avoidKeyboard(item) {
        if (!item) return
        stepAvoid.report(item, Qt.rect(0, 0, item.width, item.height))
    }
    function clearKeyboardAvoid() { stepAvoid.clear() }

    // 底：纯色背景 + 吞掉点击，保证向导期间桌面收不到任何输入。
    Rectangle {
        anchors.fill: parent
        color: Theme.background
    }
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        hoverEnabled: true
        onWheel: function(wheel) { wheel.accepted = true }
    }

    // 左栏：品牌 + 步骤号。窄屏隐藏，步骤进度由顶部 ProgressHeader 承担。
    Item {
        id: rail
        visible: wizard.wide
        x: Theme.margin
        y: wizard.contentTop
        width: wizard.railWidth
        height: Math.max(0, wizard.contentBottom - wizard.contentTop)

        Column {
            width: parent.width
            spacing: Theme.space5

            RowLayout {
                width: parent.width
                spacing: Theme.space3

                MaterialIcon {
                    Layout.preferredWidth: 28 * Theme.scaleFactor
                    Layout.preferredHeight: 28 * Theme.scaleFactor
                    Layout.alignment: Qt.AlignVCenter
                    name: "s_terminal"
                    tint: Theme.primary
                }
                CarText {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignVCenter
                    text: I18n.t("树莓派终端")
                    fontPixelSize: Theme.fontState
                    color: Theme.foreground
                    elide: Text.ElideRight
                }
            }

            // 步骤号：一圈一个数字，当前实心、已完成描边、未开始灰底。
            Item {
                id: stepList
                width: parent.width
                implicitHeight: stepRows.implicitHeight
                height: implicitHeight

                Rectangle {
                    x: 14 * Theme.scaleFactor - width / 2
                    y: 14 * Theme.scaleFactor
                    width: 2
                    height: Math.max(0, stepList.height - 28 * Theme.scaleFactor)
                    color: Theme.outlineVariant
                }

                Column {
                    id: stepRows
                    width: parent.width
                    spacing: Theme.space4

                    Repeater {
                        model: wizard.stepFiles.length
                        delegate: Row {
                            id: stepRow
                            required property int index
                            readonly property bool current: stepRow.index === wizard.step
                            readonly property bool done: stepRow.index < wizard.step
                            spacing: Theme.space3

                            Rectangle {
                                width: 28 * Theme.scaleFactor
                                height: width
                                radius: width / 2
                                color: stepRow.current ? Theme.primary
                                     : stepRow.done ? Theme.primaryContainer
                                                    : Theme.surfaceContainerHigh
                                border.width: stepRow.done ? 1 : 0
                                border.color: Theme.primary

                                CarText {
                                    anchors.centerIn: parent
                                    text: String(stepRow.index + 1)
                                    fontPixelSize: Theme.fontLabel
                                    color: stepRow.current ? Theme.primaryInk
                                         : stepRow.done ? Theme.primary
                                                        : Theme.onSurfaceVariant
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    ProgressHeader {
        id: header
        x: wizard.contentX
        y: wizard.headerY
        width: wizard.contentWidth
        step: wizard.step
        total: wizard.stepFiles.length
    }

    // 向导自己的键盘实例：parent 设为向导根，让 Popup 的 z 在本层内比较，
    // 从而压在向导内容之上。不碰 Main.qml 里那个全局 screenKeyboard（z=2000）。
    FloatingKeyboard {
        id: onboardKeyboard
        parent: wizard
        // Popup 的 z 与 Overlay 下的普通 item 同层比较（项目里门禁/弹窗都靠
        // 这个规则），所以要压在 OOBE Loader(z=50000) 之上必须显式给 51000。
        z: 51000
        hostWindow: wizard.hostWindow
        uiScale: Theme.scaleFactor
        // 顶部那个「开启/关闭键盘避让」按钮：必须双向接上，否则点了既不改状态、
        // 图标也不会从 keyboard_avoid_on 切成 _off（向导以前整段没接）。
        avoidEnabled: wizard.keyboardAvoidEnabled
        onAvoidToggled: wizard.keyboardAvoidEnabled = !wizard.keyboardAvoidEnabled
    }
    // 键盘避让：向导用自己的 FloatingKeyboard，这里把它的上沿喂给引擎。
    KeyboardAvoid {
        id: stepAvoid
        anchors.fill: parent
        pageEnabled: wizard.keyboardAvoidEnabled
        keyboardTop: onboardKeyboard.visible ? onboardKeyboard.y : 1e9
        // 键盘的上沿是异步出现的（Popup 显示有动画），首次 report 时量到的 y
        // 往往比最终位置低，结果只把内容推了一半、输入框仍被盖住。
        // keyboardTop 一变就重新测一次，让 shift 追到最终位置。
        onKeyboardTopChanged: {
            if (target)
                report(target, Qt.rect(0, 0, target.width, target.height))
        }
    }

    // 内容区：一张 SurfaceCard 托底，里面是可滚动步骤页。
    // NetworkStep 这类步骤的内容本来就超过可视高度，没有 clip 会画到外面压住按钮。
    Item {
        id: contentArea
        x: wizard.contentX
        y: wizard.contentTop - wizard.contentShift
        width: wizard.contentWidth
        height: Math.max(240, wizard.contentBottom - wizard.contentTop)

        SurfaceCard {
            anchors.fill: parent
            padding: wizard.cardPadding
        }

        Flickable {
            id: stepScroll
            anchors.fill: parent
            anchors.margins: wizard.cardPadding
            clip: true
            contentWidth: width
            contentHeight: stepLoader.height
            boundsBehavior: Flickable.StopAtBounds
            flickableDirection: Flickable.VerticalFlick

            Loader {
                id: stepLoader
                width: stepScroll.width
                // 步骤内容多高就多高，最少撑满可视区。
                height: Math.max(stepScroll.height, item && item.implicitHeight ? item.implicitHeight : 0)
                source: wizard.stepFiles[wizard.step]
                onLoaded: {
                    if (item) item.wizard = wizard
                }
            }
        }
    }

    RowLayout {
        x: wizard.contentX
        y: wizard.height - Theme.hit - Theme.margin
        width: wizard.contentWidth
        height: Theme.hit
        spacing: Theme.gap

        M3Button {
            variant: "text"
            text: I18n.t("返回")
            visible: stepLoader.item ? stepLoader.item.canGoBack : false
            onClicked: wizard.goTo(wizard.step - 1)
        }
        Item { Layout.fillWidth: true }
        // 主操作：唯一的 filled 按钮。
        M3Button {
            variant: "filled"
            text: stepLoader.item ? stepLoader.item.primaryLabel : ""
            enabled: stepLoader.item ? stepLoader.item.primaryEnabled : false
            onClicked: {
                if (stepLoader.item) stepLoader.item.primaryAction()
            }
        }
    }

    // 电源入口：破坏性操作，二次确认；不打断当前步骤。
    IconButton {
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: Theme.margin
        iconName: "power"
        label: I18n.t("电源")
        onClicked: powerDialog.open()
    }

    Dialog {
        id: powerDialog
        parent: Overlay.overlay
        z: 60000
        modal: true
        closePolicy: Popup.NoAutoClose
        width: Math.min(460 * Theme.scaleFactor, wizard.width - Theme.gap * 2)
        height: powerColumn.implicitHeight + topPadding + bottomPadding
        x: (wizard.width - width) / 2
        y: (wizard.height - height) / 2
        padding: Theme.shapeExtraLarge
        background: Rectangle {
            color: Theme.surface
            radius: Theme.shapeExtraLarge
            border.width: 2
            border.color: Theme.warning
        }
        contentItem: Column {
            id: powerColumn
            spacing: Theme.gap
            CarText {
                width: parent.width
                text: I18n.t("电源")
                color: Theme.foreground
                fontPixelSize: Theme.title
                wrapMode: Text.WordWrap
            }
            CarText {
                width: parent.width
                text: I18n.t("设置尚未完成，现在关机不会创建管理员。")
                color: Theme.onSurfaceVariant
                fontPixelSize: Theme.fontDesc
                wrapMode: Text.WordWrap
            }
            Row {
                spacing: Theme.gap
                CarButton {
                    text: I18n.t("关机")
                    danger: true
                    onClicked: {
                        powerDialog.close()
                        systemTools.requestPowerAction("poweroff")
                    }
                }
                CarButton {
                    text: I18n.t("重启")
                    danger: true
                    onClicked: {
                        powerDialog.close()
                        systemTools.requestPowerAction("reboot")
                    }
                }
                M3Button {
                    variant: "text"
                    text: I18n.t("取消")
                    onClicked: powerDialog.close()
                }
            }
        }
    }

    // 恢复码确认层：放在向导根上天然全屏，不依赖步骤页（Loader 里的窄列）的定位。
    // 步骤页自己做遮罩会盖不满窗口：外围点不动、确认按钮又因倒计时不跑而灰着，
    // 两件事叠在一起就是"点已抄写卡死"。
    Item {
        id: recoveryAck
        objectName: "onboardingRecoveryAckLayer"
        anchors.fill: parent
        z: 20
        visible: false

        property int cooldown: 5
        property double startedAt: 0

        function open() {
            cooldown = 5
            startedAt = Date.now()
            visible = true
            ackTimer.start()
        }
        function close() {
            ackTimer.stop()
            visible = false
        }

        // 用时间戳算剩余，不用 Timer.running 绑定：旧写法在某些环境里
        // running 没被求值，cooldown 永远停在 5，确认按钮一直是灰的。
        Timer {
            id: ackTimer
            interval: 250
            repeat: true
            onTriggered: {
                const left = 5 - Math.floor((Date.now() - recoveryAck.startedAt) / 1000)
                recoveryAck.cooldown = Math.max(0, left)
                if (recoveryAck.cooldown <= 0) stop()
            }
        }

        Rectangle {
            anchors.fill: parent
            color: Qt.rgba(0, 0, 0, 0.55)
            MouseArea { anchors.fill: parent }
        }

        SurfaceCard {
            anchors.centerIn: parent
            width: Math.min(460 * Theme.scaleFactor, Math.max(240, recoveryAck.width - Theme.gap * 4))
            padding: Theme.space5

            ColumnLayout {
                id: ackColumn
                width: parent.width
                spacing: Theme.space3

                // ColumnLayout 里要给 Layout.fillWidth + preferredWidth 0，
                // 只写 width 会被布局忽略，长句不换行、直接冲出卡片。
                CarText {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: I18n.t("确认已保存恢复码？")
                    color: Theme.foreground
                    fontPixelSize: Theme.title
                    wrapMode: Text.WordWrap
                }
                CarText {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: I18n.t("关闭后恢复码不会再次显示。请确认已经抄写，或已经导出到 U 盘。")
                    color: Theme.warning
                    fontPixelSize: Theme.fontDesc
                    wrapMode: Text.WordWrap
                }
                CarText {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: recoveryAck.cooldown > 0
                          ? I18n.t("请确认已保存") + " " + recoveryAck.cooldown + " " + I18n.t("秒")
                          : I18n.t("可以确认了")
                    color: recoveryAck.cooldown > 0 ? Theme.warning : Theme.onSurfaceVariant
                    fontPixelSize: Theme.fontLabel
                    wrapMode: Text.WordWrap
                }
                // 普通 Row + 显式半宽：ColumnLayout 会覆盖子 RowLayout 的 width，
                // 按钮按 implicitWidth 撑出去，直接压到卡片边框外（真机截图可见）。
                Row {
                    width: ackColumn.width
                    spacing: Theme.space3
                    M3Button {
                        variant: "text"
                        width: (ackColumn.width - Theme.space3) / 2
                        text: I18n.t("返回")
                        onClicked: recoveryAck.close()
                    }
                    M3Button {
                        objectName: "onboardingRecoveryAckConfirm"
                        variant: "filled"
                        width: (ackColumn.width - Theme.space3) / 2
                        text: I18n.t("确认已保存")
                        enabled: recoveryAck.cooldown <= 0
                        onClicked: {
                            recoveryAck.close()
                            wizard.goTo(3)
                        }
                    }
                }
            }
        }
    }

    // 步骤页通过这个入口叫起确认层。
    function showRecoveryAck() { recoveryAck.open() }

}
