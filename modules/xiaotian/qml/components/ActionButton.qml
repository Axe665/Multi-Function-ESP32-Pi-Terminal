import QtQuick

// 模块页动作按钮。不继承 QtQuick.Controls.Button：默认 Material 背景
// 与模块页的深色主视觉不统一，而且不同主题下会冒出意外的白底。
//
// 配色只从宿主主题派生；主按钮用模块自己的琥珀色（红外光束），
// 与 Hero / 建议入口保持同一套语言。
// 2026-12 重做：主按钮琥珀底深字，次按钮改成透明底 + 半透明琥珀描边
// （原来填 8% 白底，叠在 wall 上几乎看不出来）；高度保持 ≥48dp。
Rectangle {
    id: button

    property var theme: ({})
    property string text: ""
    property bool primary: false
    property bool danger: false
    property bool interactive: true
    signal clicked()

    readonly property real u: (theme.scale > 0) ? theme.scale : 1
    readonly property color foreground: theme.foreground || "#ffffff"
    readonly property color amber: "#ffb454"
    readonly property color alert: "#ff6b5a"

    implicitWidth: label.implicitWidth + Math.max(24, 36 * u)
    // 触摸目标 ≥48dp：u=0.75 时 42u≈31px，手指点不中。
    implicitHeight: Math.max(48, 48 * u)
    radius: height / 2
    opacity: interactive ? 1 : 0.45
    color: !interactive
           ? Qt.rgba(foreground.r, foreground.g, foreground.b, 0.05)
           : primary
             ? (danger ? alert : (pointer.pressed ? "#e8a03f" : amber))
             : Qt.rgba(amber.r, amber.g, amber.b, pointer.pressed ? 0.20 : 0.10)
    border.width: primary ? 0 : 1
    border.color: Qt.rgba(amber.r, amber.g, amber.b, 0.45)

    Text {
        id: label
        anchors.centerIn: parent
        text: button.text
        color: button.primary ? "#231804" : button.foreground
        font.pixelSize: Math.max(14, button.theme.fontDesc || 0)
        font.bold: button.primary
    }

    MouseArea {
        id: pointer
        anchors.fill: parent
        enabled: button.interactive
        cursorShape: Qt.PointingHandCursor
        onClicked: button.clicked()
    }
}
