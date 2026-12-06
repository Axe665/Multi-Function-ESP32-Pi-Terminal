import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 数字密码键盘：3×4 九宫格 + 确认键，只出数字。
//
// 用 Popup 而不是普通 Item：Popup 在 overlay 上有自己的层级与事件路由，
// 不会被后打开的浮动键盘盖住（上一版是 Item，结果点关闭没反应、点避让
// 也被盖住）。closePolicy 设 NoAutoClose，点空白不收起。
Popup {
    id: pad

    property string value: ""
    property int maxLength: 32
    property string title: ""
    readonly property bool ready: value.length > 0
    property bool avoidEnabled: true

    signal submitted(string value)
    signal closed()
    signal avoidToggled()

    parent:Overlay.overlay
    modal:false;dim:false;focus:false
    closePolicy:Popup.NoAutoClose
    padding:0;margins:8
    width:implicitWidth
    height:implicitHeight

    readonly property real keySize: 64 * Theme.scaleFactor
    readonly property real keyGap: Theme.gap / 2

    // 只用常量算尺寸：上一版 implicitHeight 依赖 contentItem 里的 bar.height，
    // Popup 的 contentItem 又依赖 Popup 尺寸，互相等成 0，键盘就"看不见"。
    readonly property real barHeight: 56 * Theme.scaleFactor
    implicitWidth: keySize * 3 + keyGap * 2 + Theme.gap * 2
    implicitHeight: barHeight + keySize * 4 + keyGap * 3 + Theme.gap * 2

    // 打开时贴底居中，并让调用方知道该把键盘上沿算进避让。
    function openFor(item) {
        targetField = item
        title = (item && item.placeholderText !== undefined && item.placeholderText !== "")
                ? item.placeholderText : I18n.t("输入密码")
        value = ""
        // 从空开始：PIN 类输入不该继承上一次留在框里的内容。
        if (item) item.text = ""
        positionBottom()
        open()
    }
    function positionBottom() {
        const host = pad.parent
        if (!host) return
        pad.x = Math.max(8, (host.width - pad.width) / 2)
        pad.y = Math.max(8, host.height - pad.height - 46)
    }
    function closePad() {
        // 先把焦点从 PIN 框上摘掉再关：宿主的 onActiveFocusItemChanged 一看到
        // activeFocusItem 还是 digitOnly 就会立刻再 open 一次，表现成
        //「点取消闪一下又弹回来、关不掉」。
        const field = targetField
        close()
        targetField = null
        if (field && field.activeFocus) field.focus = false
        pad.closed()
    }
    // 逐键写回目标输入框：用户能看到掩码实时变长，
    // 确认键只负责把键盘收起来，不再等一次性回填。
    function syncField() {
        if (targetField) targetField.text = value
    }
    function append(digit) {
        if (value.length >= maxLength) return
        value += digit
        syncField()
    }
    function backspace() {
        if (value.length > 0) value = value.slice(0, -1)
        syncField()
    }
    function confirm() {
        if (!ready) return
        syncField()
        const v = value
        value = ""
        submitted(v)
    }

    property Item targetField: null


    Rectangle {
        anchors.fill: parent
        radius: Theme.shapeLarge
        color: Theme.surfaceContainerHigh
        border.width: 1
        border.color: Theme.outlineVariant
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.gap
        spacing: pad.keyGap

        RowLayout {
            id: bar
            Layout.fillWidth: true
            Layout.preferredHeight: pad.barHeight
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
                iconName: pad.avoidEnabled ? "keyboard_avoid_on" : "keyboard_avoid_off"
                label: pad.avoidEnabled ? I18n.t("关闭键盘避让") : I18n.t("开启键盘避让")
                onClicked: pad.avoidToggled()
            }
            IconButton {
                objectName: "numberPadClose"
                iconName: "close"
                label: I18n.t("收起键盘")
                onClicked: pad.closePad()
            }
        }

        GridLayout {
            Layout.alignment: Qt.AlignHCenter
            columns: 3
            rowSpacing: pad.keyGap
            columnSpacing: pad.keyGap

            Repeater {
                model: ["1", "2", "3", "4", "5", "6", "7", "8", "9"]
                delegate: Rectangle {
                    required property string modelData
                    Layout.preferredWidth: pad.keySize
                    Layout.preferredHeight: pad.keySize
                    radius: width / 2
                    color: digitMouse.containsMouse ? Theme.surfaceContainer : Theme.surface
                    border.width: 1
                    border.color: Theme.outlineVariant
                    CarText { anchors.centerIn: parent; text: modelData; fontPixelSize: Theme.fontDisplay }
                    MouseArea {
                        id: digitMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: pad.append(modelData)
                    }
                }
            }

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
                CarText { anchors.centerIn: parent; text: "0"; fontPixelSize: Theme.fontDisplay }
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
