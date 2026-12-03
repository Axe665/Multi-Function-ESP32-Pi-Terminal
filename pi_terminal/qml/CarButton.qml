import QtQuick
import QtQuick.Window
import QtQuick.Controls
import QtQuick.Layouts

// 按钮两种形态：
// - 默认：胶囊底色 + 居中文字，用于短确认按钮与选项按钮。
// - compact：透明底、按内容收宽、左图标右描述，按下才浮出底色。
//   长条动作按钮（导出数据库、备份当前用户…）用这个，把整行胶囊收成「一个小图标 + 描述」。
// 图标槽 24dp、图文间距 Theme.gap，取自 docs/pi-ui-regression.md 的 M3 列表语义。
Button {
    id: control
    property bool accent: false
    property bool auditControl: true
    // 长条 → 轻量「图标 + 描述」。
    property bool compact: false
    // 危险操作：图标和文字一起染 Theme.danger。
    property bool danger: false
    // 留空时保持纯文字（居中，或 compact 下只有文字）。
    property string iconName: ""
    // 行尾第二图标（WiFi 列表的信号 + 加密锁这种双图标场景）。
    property string trailingIconName: ""
    property color buttonColor: !enabled ? Theme.disabledSurface
        : down ? Theme.pressed
        // checked 必须排在 compact 之前：分段/语言这类靠选中态做反馈的按钮，
        // 一旦被 compact 的淡底盖住，点了也看不出选没选中。
        : checked ? Theme.accent
        // compact 留一层淡底：触屏没有 hover，全透明看不出这里能点。
        // 用 surfaceContainerHigh 而不是 surfaceContainer，才比禁用态亮。
        : compact ? Theme.surfaceContainerHigh
        : accent ? Theme.accent : Theme.raised
    property color textColor: danger ? Theme.danger : Theme.textOn(buttonColor)
    property color iconTint: danger ? Theme.danger : "transparent"
    property real fontPixelSize: -1
    font.pointSize: fontPixelSize > 0
        ? Math.max(12, fontPixelSize) * 72 / (Screen.logicalPixelDensity * 25.4) : Theme.body
    // 有图标时左侧让出「图标 + 图文间距」，文字自己左对齐；没图标就正常居中。
    // compact 的横向内边距收到 12：视觉块 36 高，配 16 边距会显得空。
    leftPadding: compact ? (iconName !== "" ? 36 : 12)
                         : Theme.gap + (iconName !== "" ? Theme.icon + Theme.gap : 0)
    rightPadding: compact ? 12 : Theme.gap + (trailingIconName !== "" ? Theme.icon + Theme.gap : 0)
    // 上下不留 padding：内容项直接占满按钮高度，文字靠 verticalAlignment 居中。
    // 留 padding 的话，像计算器模式键那样被 Layout.preferredHeight 压到 40 的按钮，
    // 内容区只剩 6dp，文字必然上下溢出、看着往下掉。
    topPadding: 0; bottomPadding: 0
    // compact 的行高固定 48dp 起（不乘缩放、也不依赖 contentItem）：
    // 缩放后 36dp 会低于审计的触控下限；而让它读 contentItem.implicitHeight，
    // 在 Row + anchors.verticalCenter 的父项里会绕成 implicitHeight 绑定循环。
    implicitHeight: compact
        ? Math.max(48, 48 * Theme.scaleFactor)
        : Math.max(Theme.hit, contentItem.implicitHeight)
    implicitWidth: Math.max(compact ? 0 : Theme.hit,
                            contentItem.implicitWidth + leftPadding + rightPadding)
    focusPolicy: Qt.StrongFocus
    topInset:0;bottomInset:0;leftInset:0;rightInset:0
    Accessible.name: text
    // compact 的视觉高度收到 36，控件本身仍是 48：审计的触控下限按 item 高度算，
    // 而用户看到的是这块背景。两者脱钩后按钮不再占满整行、也不会顶到容器边框。
    readonly property real compactInkHeight: 36
    background: Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        height: control.compact ? control.compactInkHeight : parent.height
        radius: Theme.shapeFull; color: control.buttonColor
        border.width: control.activeFocus ? 2 : 0
        border.color: control.activeFocus ? Theme.accent : Theme.outline
        // 图标画在背景层：不参与 contentItem 的宽高协商，就不会和 implicitWidth 回灌。
        MaterialIcon {
            visible: control.iconName !== ""
            anchors.left: parent.left
            anchors.leftMargin: control.compact ? 12 : Theme.gap
            anchors.verticalCenter: parent.verticalCenter
            width: Theme.icon; height: width
            name: control.iconName
            tint: control.iconTint
            light: control.textColor.r > 0.5
        }
        MaterialIcon {
            visible: control.trailingIconName !== ""
            anchors.right: parent.right
            anchors.rightMargin: control.compact ? 12 : Theme.gap
            anchors.verticalCenter: parent.verticalCenter
            width: Theme.icon; height: width
            name: control.trailingIconName
            tint: control.iconTint
            light: control.textColor.r > 0.5
        }
    }
    contentItem: Text {
        text: control.text; font: control.font; color: control.textColor
        horizontalAlignment: control.iconName !== "" ? Text.AlignLeft : Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
    }
}
