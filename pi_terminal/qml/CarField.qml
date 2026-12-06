import QtQuick
import QtQuick.Window
import QtQuick.Controls
import QtQuick.Layouts

TextField {
    id: field
    property bool auditControl: true
    // 兼容旧调用点：属性保留，但提示行为已统一（见下）。
    property bool plainHint: false
    // 输入框类别，决定弹哪套键盘：
    // "text" 普通文字（全键盘）、"password" 含字母的密码（全键盘 + 掩码）、
    // "pin" 纯数字密码（九宫格数字键盘）、"quick" 功能页里的临时输入。
    property string kind: "text"
    readonly property bool digitOnly: kind === "pin"
    readonly property bool masked: kind === "password" || kind === "pin"
    // 控件字号：默认跟随正文。font.pixelSize 和 font.pointSize 互斥，
    // 外部想改字号必须走这个属性，直接写 font.pixelSize 会被这里的绑定覆盖。
    property real fontPixelSize: -1
    font.pointSize: fontPixelSize > 0
        ? Math.max(11, fontPixelSize) * 72 / (Screen.logicalPixelDensity * 25.4)
        : Theme.body
    color: Theme.textOn(Theme.background)
    // 一律关掉 Material 的上浮标签：聚焦时提示文字不许“跑到上面”，
    // 由下面那个 Text 固定在框内居中显示，输入第一个字符才消失。
    placeholderTextColor: "transparent"
    selectionColor: Theme.accent; selectedTextColor: Theme.textOn(selectionColor)
    padding: Theme.gap
    implicitHeight: Math.max(Theme.hit, contentHeight + padding * 2)

    // ── 三段式动态宽度（可选，默认关）────────────────────────────────
    // 静息：统一 320dp，设置页看起来是一列等宽的框；
    // 聚焦：展开到内容所需宽度，最少一个静息长度；
    // 输入：随内容继续变长，封顶父容器宽度的 80%。
    // 只给独占一行的输入框用：同一行还有按钮时，展开会把按钮挤走。
    property bool autoWidth: false
    readonly property real autoWidthRest: 320 * Theme.scaleFactor
    readonly property real autoWidthMaxRatio: 0.8
    // 关掉 fillWidth 后 ColumnLayout 默认居中，动态宽度要左对齐才和标题成一条线。
    Layout.alignment: Qt.AlignLeft

    TextMetrics {
        id: autoWidthMeasure
        font: field.font
        text: field.text.length > 0 ? field.text : field.placeholderText
    }

    implicitWidth: {
        // TextField 没有 implicitContentWidth；用 TextMetrics 量到的内容/占位宽度
        if (!autoWidth) return autoWidthMeasure.width + leftPadding + rightPadding
        if (!activeFocus) return autoWidthRest
        const need = autoWidthMeasure.width + leftPadding + rightPadding
        const limit = parent ? parent.width * autoWidthMaxRatio : autoWidthRest * 2
        return Math.min(Math.max(need, autoWidthRest), limit)
    }
    background: Rectangle {
        color: Theme.background; radius: Theme.shapeMedium
        border.color: field.activeFocus ? Theme.accent : Theme.outline
        border.width: field.activeFocus ? 3 : 1
    }
    Accessible.name: placeholderText

    // 点击输入框才请求虚拟键盘。不能用 onActiveFocusChanged：键盘收起时
    // Qt 会把焦点还给输入框，焦点变化又请求弹出，表现为"关不掉、循环开启"。
    // TapHandler 是 passive 的，不影响输入框自己的光标定位与选择。
    signal keyboardRequested()
    TapHandler {
        // Handler 挂在 contentItem 上，边界是文字区；margin 扩到 padding 外沿，
        // 点输入框任意位置（含左右留白）都能唤起键盘。
        margin: field.padding
        onTapped: {
            // 先把焦点落到自己身上：Main 靠 activeFocusItem 判断该弹数字键盘
            // 还是全键盘，焦点晚一步就会先弹一次全键盘再收起来（闪一下）。
            field.forceActiveFocus()
            field.keyboardRequested()
        }
    }

    // 与输入文字同基线、同字号；只做提示，不接收鼠标。
    // 聚焦且为空时仍留在框内（不再失焦才出现），也不上浮成标签。
    Text {
        objectName: "carFieldHint"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: field.leftPadding
        anchors.rightMargin: field.rightPadding
        anchors.verticalCenter: parent.verticalCenter
        visible: field.length === 0 && field.placeholderText.length > 0
        text: field.placeholderText
        color: Theme.outline
        font: field.font
        elide: Text.ElideRight
        maximumLineCount: 1
        z: 1
        Accessible.ignored: true
    }
}
