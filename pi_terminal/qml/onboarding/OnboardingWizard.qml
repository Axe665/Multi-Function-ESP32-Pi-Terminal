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

    readonly property real contentWidth: Math.min(720, width - Theme.margin * 2)
    readonly property var stepFiles: [
        "WelcomeStep.qml", "AdminStep.qml", "RecoveryStep.qml", "NetworkStep.qml", "DoneStep.qml"
    ]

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

    ProgressHeader {
        id: header
        anchors.horizontalCenter: parent.horizontalCenter
        // 全屏向导按屏幕高度定位，不乘界面缩放：缩放只影响字号与热区，
        // 若纵向坐标也乘 0.75，底部按钮会被顶到软键盘（y≈256-524）里。
        y: 28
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

    // 内容区可滚动：NetworkStep 这类步骤的内容本来就超过可视高度，
    // 原来没有 clip，溢出的部分会直接画到外面压住底部按钮。
    Flickable {
        id: stepScroll
        anchors.horizontalCenter: parent.horizontalCenter
        // 键盘弹出时把整块内容上移，保证内容底部露在键盘上方。
        // 不用 stepAvoid.shift：那个引擎按「输入框底边」算，实测在向导里
        // baseBottom 量出来只有 181（实际约 600），判定成不重叠、shift 归零。
        // 向导只有一个输入框且内容比视口矮，直接按内容底部算稳定得多。
        readonly property real keyboardTopY: onboardKeyboard.visible ? onboardKeyboard.y : 1e9
        y: (keyboardTopY >= 1e9 || !wizard.keyboardAvoidEnabled)
           ? 88
           : Math.min(88, 88 - Math.max(0, 88 + contentHeight - keyboardTopY + 12))

        width: wizard.contentWidth
        height: Math.max(320, wizard.height - 88 - Theme.hit - Theme.margin * 2)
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

    RowLayout {
        anchors.horizontalCenter: parent.horizontalCenter
        y: wizard.height - Theme.hit - Theme.margin
        width: wizard.contentWidth
        height: Theme.hit
        spacing: Theme.gap

        CarButton {
            text: I18n.t("返回")
            visible: stepLoader.item ? stepLoader.item.canGoBack : false
            onClicked: wizard.goTo(wizard.step - 1)
        }
        Item { Layout.fillWidth: true }
        CarButton {
            text: stepLoader.item ? stepLoader.item.primaryLabel : ""
            accent: true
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
            Text {
                width: parent.width
                text: I18n.t("电源")
                color: Theme.foreground
                font.pointSize: Theme.title
            }
            Text {
                width: parent.width
                text: I18n.t("设置尚未完成，现在关机不会创建管理员。")
                color: Theme.secondary
                opacity: 0.78
                font.pointSize: Theme.body * 0.9
                lineHeight: 1.35
                wrapMode: Text.WordWrap
            }
            Row {
                spacing: Theme.gap
                CarButton {
                    text: I18n.t("关机")
                    onClicked: {
                        powerDialog.close()
                        systemTools.requestPowerAction("poweroff")
                    }
                }
                CarButton {
                    text: I18n.t("重启")
                    onClicked: {
                        powerDialog.close()
                        systemTools.requestPowerAction("reboot")
                    }
                }
                CarButton {
                    text: I18n.t("取消")
                    accent: true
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

        Rectangle {
            anchors.centerIn: parent
            width: Math.min(460 * Theme.scaleFactor, Math.max(240, parent.width - Theme.gap * 4))
            height: ackColumn.implicitHeight + Theme.gap * 2
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: Theme.outline
            border.width: 1

            ColumnLayout {
                id: ackColumn
                x: Theme.gap
                y: Theme.gap
                width: Math.max(240, parent.width - Theme.gap * 2)
                spacing: Theme.gap / 2

                // ColumnLayout 里要给 Layout.fillWidth + preferredWidth 0，
                // 只写 width 会被布局忽略，长句不换行、直接冲出卡片。
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: I18n.t("确认已保存恢复码？")
                    color: Theme.foreground
                    font.pointSize: Theme.title
                    font.weight: Font.Medium
                    wrapMode: Text.WordWrap
                }
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: I18n.t("关闭后恢复码不会再次显示。请确认已经抄写，或已经导出到 U 盘。")
                    color: Theme.warning
                    font.pointSize: Theme.body * 0.85
                    wrapMode: Text.WordWrap
                }
                Text {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    text: recoveryAck.cooldown > 0
                          ? I18n.t("请确认已保存") + " " + recoveryAck.cooldown + " " + I18n.t("秒")
                          : I18n.t("可以确认了")
                    color: recoveryAck.cooldown > 0 ? Theme.warning : Theme.secondary
                    font.pointSize: Theme.body * 0.78
                    wrapMode: Text.WordWrap
                }
                // 普通 Row + 显式半宽：ColumnLayout 会覆盖子 RowLayout 的 width，
                // 按钮按 implicitWidth 撑出去，直接压到卡片边框外（真机截图可见）。
                Row {
                    width: ackColumn.width
                    spacing: Theme.gap / 2
                    CarButton {
                        width: (ackColumn.width - Theme.gap / 2) / 2
                        text: I18n.t("返回")
                        onClicked: recoveryAck.close()
                    }
                    CarButton {
                        objectName: "onboardingRecoveryAckConfirm"
                        width: (ackColumn.width - Theme.gap / 2) / 2
                        text: I18n.t("确认已保存")
                        accent: true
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
