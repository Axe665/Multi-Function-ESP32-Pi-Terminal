import QtQuick

// 指标卡：标签 + 读数 + 单位 + 一行说明，左侧一条竖向强调条。
//
// 强调条是这套页面的信息层级手段：同一个页面里读数只有三档语义——正常
// （强调色）、警示（红）、中性（前景低透明度），颜色只从 hostTheme 派生，
// 不引入主题外的色值。
Rectangle {
    id: tile
    property var theme: ({})
    property string label: ""
    property string value: "--"
    property string unit: ""
    property string note: ""
    // "normal" | "alert" | "idle"
    property string tone: "normal"

    readonly property real u: (theme.scale > 0) ? theme.scale : 1
    readonly property color foreground: theme.foreground || "#ffffff"
    readonly property color accent: theme.accent || "#85deff"
    readonly property color muted: Qt.rgba(foreground.r, foreground.g, foreground.b, 0.50)
    readonly property color barColor: tone === "alert" ? Qt.rgba(1, 0.42, 0.42, 0.95)
                                     : tone === "idle" ? Qt.rgba(foreground.r, foreground.g,
                                                                foreground.b, 0.20)
                                     : accent
    readonly property color valueColor: tone === "alert" ? Qt.rgba(1, 0.52, 0.52, 1)
                                      : tone === "idle" ? Qt.rgba(foreground.r, foreground.g,
                                                                 foreground.b, 0.72)
                                      : foreground

    implicitWidth: 160 * u
    implicitHeight: 78 * u
    radius: 14 * u
    color: Qt.rgba(foreground.r, foreground.g, foreground.b, 0.06)
    border.width: 1
    border.color: Qt.rgba(foreground.r, foreground.g, foreground.b, 0.09)

    Rectangle {
        id: bar
        width: 3 * tile.u
        radius: width / 2
        color: tile.barColor
        x: 0
        y: 14 * tile.u
        height: parent.height - 28 * tile.u
    }

    Column {
        x: 14 * tile.u + bar.width
        y: 10 * tile.u
        width: parent.width - (26 * tile.u + bar.width)
        spacing: 3 * tile.u

        Text {
            text: tile.label
            color: tile.muted
            font.pixelSize: 11.5 * tile.u
            elide: Text.ElideRight
            width: parent.width
        }
        Row {
            spacing: 3 * tile.u
            Text {
                text: tile.value
                color: tile.valueColor
                font.pixelSize: 22 * tile.u
                font.bold: true
            }
            Text {
                text: tile.unit
                color: Qt.rgba(tile.valueColor.r, tile.valueColor.g, tile.valueColor.b, 0.6)
                font.pixelSize: 11 * tile.u
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 3 * tile.u
            }
        }
        Text {
            width: parent.width
            text: tile.note
            color: tile.muted
            font.pixelSize: 10.5 * tile.u
            elide: Text.ElideRight
            maximumLineCount: 1
        }
    }
}
