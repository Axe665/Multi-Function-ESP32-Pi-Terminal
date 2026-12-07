import QtQuick

// 复制自 modules/smart-planter/qml/components/MetricTile.qml（版式来源）。
// 改动点：
//   · 深色卡：底色取 theme.card（页面给 wallRaised），不再用前景色 6% 的半透明底；
//   · 强调方式改为顶部 3px 色条，颜色按 metric.tone（琥珀 / 告警 / 灰），
//     删掉花盆那套温度/湿度/光照/气压的 Canvas 图形（本模块四个指标用不上）；
//   · 单位 13px、说明 12px 在 1024×600 下低于 14px 下限，统一抬到 14px；
//   · 标签/数值/单位/说明的四级层次、内边距保持不变；高度改为定值，
//     保证同一行四张卡等高（原来按内容撑高，参差不齐、上下边对不齐）。
Rectangle {
    id: tile
    property var theme: ({})
    property var metric: ({})

    readonly property real u: (theme.scale > 0) ? theme.scale : 1
    readonly property color foreground: theme.foreground || "#f4ead8"
    readonly property color accent: theme.accent || "#ffb454"
    readonly property color muted: theme.muted || Qt.rgba(foreground.r, foreground.g, foreground.b, 0.66)
    readonly property color tone: metric.tone === "alert" ? "#ff6b5a"
                               : metric.tone === "idle" ? Qt.rgba(foreground.r, foreground.g, foreground.b, 0.28)
                               : accent

    // 定高：四张卡共用同一个值，同一行上下边对齐。来源是 label/数值/单位/说明
    // 四段文字 + 内边距，说明按最多两行折行算——不随实际内容撑高，否则同排参差。
    readonly property real tileHeight: Math.max(96 * u,
        Math.ceil(14 * 1.5) * 4 + Math.ceil(28 * 1.4) + 18 + 32 * u)
    height: tileHeight
    radius: 18
    color: theme.card || Qt.rgba(foreground.r, foreground.g, foreground.b, 0.06)
    border.width: 1
    border.color: Qt.rgba(foreground.r, foreground.g, foreground.b, 0.08)
    // 顶部色条贴着圆角，需要裁切，否则直角会露出卡角。
    clip: true

    Rectangle {
        anchors.top: parent.top
        width: parent.width
        height: 3
        color: tile.tone
    }

    Column {
        id: body
        x: 13
        y: 16
        width: parent.width - 26
        spacing: 6
        Text {
            width: parent.width
            text: tile.metric.label || ""
            color: tile.muted
            font.pixelSize: 14
            elide: Text.ElideRight
        }
        Text {
            width: parent.width
            text: tile.metric.value || "--"
            font.pixelSize: 28
            font.bold: true
            color: tile.metric.tone === "alert" ? "#ff6b5a" : tile.foreground
            elide: Text.ElideRight
        }
        Text {
            width: parent.width
            text: tile.metric.unit || ""
            color: tile.muted
            font.pixelSize: 14
            visible: text.length > 0
            elide: Text.ElideRight
        }
        Text {
            width: parent.width
            text: tile.metric.note || ""
            color: tile.muted
            font.pixelSize: 14
            wrapMode: Text.Wrap
            maximumLineCount: 2
            elide: Text.ElideRight
        }
    }
}
