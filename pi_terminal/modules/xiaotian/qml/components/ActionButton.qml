import QtQuick

// 模块页动作按钮。不继承 QtQuick.Controls.Button：默认 Material 背景
// 与模块页的深色主视觉不统一，而且不同主题下会冒出意外的白底。
//
// 配色只从宿主主题派生；主按钮用模块自己的琥珀色（红外光束），
// 与 Hero / 建议入口保持同一套语言。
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

    implicitWidth: label.implicitWidth + 36 * u
    implicitHeight: 42 * u
    radius: height / 2
    opacity: interactive ? 1 : 0.45
    color: !interactive
           ? Qt.rgba(foreground.r, foreground.g, foreground.b, 0.05)
           : primary
             ? (danger ? alert : amber)
             : Qt.rgba(foreground.r, foreground.g, foreground.b, 0.08)
    border.width: primary ? 0 : 1
    border.color: Qt.rgba(foreground.r, foreground.g, foreground.b, 0.18)

    Text {
        id: label
        anchors.centerIn: parent
        text: button.text
        color: button.primary ? "#0e1a22" : button.foreground
        font.pixelSize: 14 * button.u
        font.bold: button.primary
    }

    MouseArea {
        anchors.fill: parent
        enabled: button.interactive
        cursorShape: Qt.PointingHandCursor
        onClicked: button.clicked()
    }
}
