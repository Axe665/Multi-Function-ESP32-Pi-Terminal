import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 数字密码键盘：3×4 九宫格 + 确认键，只出数字。
//
// 与登录页的 PinPad 是两份实现：PinPad 固定 6 位、输满必须点确认、不知道
// 目标输入框；这里是任意长度、把值交回给发起它的输入框。视觉参数
// （圆形键、Theme 圆角、48 下限热区）与 PinPad 保持一致。
//
// 它不在页面布局里，由 Main 作为浮层放在底部居中，位置与文字键盘同一套
// 避让逻辑。
Item {
    id: pad

    // 当前值。外部读写；提交后清空。
    property string value: ""
    property int maxLength: 32
    // 标题：写明正在输入哪一项（"WiFi 密码"、"管理员 PIN"）。
    property string title: ""
    // 有确认键可点才允许提交。
    readonly property bool ready: value.length > 0
    // 键盘上的「避让」开关状态由宿主管理，这里只发信号。
    property bool avoidEnabled: true

    signal submitted(string value)
    signal closed()
    signal avoidToggled()

    readonly property real keySize: 64 * Theme.scaleFactor
    readonly property real keyGap: Theme.gap / 2

    implicitWidth: keySize * 3 + keyGap * 2 + Theme.gap * 2
    implicitHeight: bar.height + keySize * 4 + keyGap * 3 + Theme.gap * 2

    function append(digit) {
        if (value.length >= maxLength) return
        value += digit
    }
    function backspace() { if (value.length > 0) value = value.slice(0, -1) }
    function clearAll() { value = "" }
    function confirm() {
        if (!ready) return
        const v = value
        value = ""
        submitted(v)
    }

    Rectangle {
        anchors.fill: parent
        radius: Theme.shapeLarge
        color: Theme.surfaceContainerHigh
        border.width: 1
        border.color: Theme.outlineVariant

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: Theme.gap
            spacing: pad.keyGap

            // 顶部拖动条：标题 + 避让开关 + 关闭。
            RowLayout {
                id: bar
                Layout.fillWidth: true
                spacing: pad.keyGap
                CarText {
                    Layout.fillWidth: true
                    text: pad.title !== "" ? pad.title : I18n.t("输入密码")
                    fontPixelSize: Theme.fontLabel
                    color: Theme.foreground
                    elide: Text.ElideRight
                }
                IconButton {
                    objectName: "numberPadAvoid"
                    iconName: pad.avoidEnabled ? "vertical_align_top" : "vertical_align_bottom"
                    label: pad.avoidEnabled ? I18n.t("关闭键盘避让") : I18n.t("开启键盘避让")
                    onClicked: pad.avoidToggled()
                }
                IconButton {
                    objectName: "numberPadClose"
                    iconName: "close"
                    label: I18n.t("收起键盘")
                    onClicked: pad.closed()
                }
            }

            GridLayout {
                Layout.alignment: Qt.AlignHCenter
                columns: 3
                rowSpacing: pad.keyGap
                columnSpacing: pad.keyGap

                Repeater {
                    model: ["1", "2", "3", "4", "5", "6", "7", "8", "9"]
                    delegate: padKey

                    Component.onCompleted: {}
                }

                // 第四行：退格 / 0 / 确认。
                Rectangle {
                    Layout.preferredWidth: pad.keySize
                    Layout.preferredHeight: pad.keySize
                    radius: width / 2
                    color: Theme.surfaceContainer
                    MaterialIcon { anchors.centerIn: parent; width: 26 * Theme.scaleFactor; height: width; name: "backspace"; light: true }
                    MouseArea { anchors.fill: parent; onClicked: pad.backspace() }
                }
                Rectangle {
                    Layout.preferredWidth: pad.keySize
                    Layout.preferredHeight: pad.keySize
                    radius: width / 2
                    color: Theme.surfaceContainer
                    CarText { anchors.centerIn: parent; text: "0"; fontPixelSize: Theme.fontTitle }
                    MouseArea { anchors.fill: parent; onClicked: pad.append("0") }
                }
                Rectangle {
                    objectName: "numberPadConfirm"
                    Layout.preferredWidth: pad.keySize
                    Layout.preferredHeight: pad.keySize
                    radius: width / 2
                    color: pad.ready ? Theme.accent : Theme.surfaceContainer
                    opacity: pad.ready ? 1 : 0.5
                    MaterialIcon { anchors.centerIn: parent; width: 26 * Theme.scaleFactor; height: width; name: "check"; light: true }
                    MouseArea { anchors.fill: parent; onClicked: pad.confirm() }
                }
            }
        }
    }

    Component {
        id: padKey
        Rectangle {
            required property string modelData
            Layout.preferredWidth: pad.keySize
            Layout.preferredHeight: pad.keySize
            radius: width / 2
            color: keyMouse.containsMouse ? Theme.surfaceContainer : Theme.surface
            border.width: 1
            border.color: Theme.outlineVariant
            CarText { anchors.centerIn: parent; text: modelData; fontPixelSize: Theme.fontTitle }
            MouseArea {
                id: keyMouse
                anchors.fill: parent
                hoverEnabled: true
                onClicked: pad.append(modelData)
            }
        }
    }
}
