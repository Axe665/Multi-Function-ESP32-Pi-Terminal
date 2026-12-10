import QtQuick

// 复制自 modules/smart-planter/qml/components/StateBadge.qml。
// 改动点：
//   · tone 表换成红外护栏配色：live 用琥珀（本模块唯一的强调色），
//     stale/loading 用暗金，error 用告警红，offline/empty 用灰；
//   · 文字颜色跟 tone 走，而不是固定读 theme.foreground —— 深色卡上
//     琥珀/灰/红三种文字都比纯白更能说明状态；
//   · 圆点 + 胶囊、32dp 高、宽度随文案的规则保持不变。
// kind: live / stale / offline / loading / error / empty
Rectangle {
    id: badge
    property var theme: ({})
    property string kind: "empty"
    property string text: ""

    readonly property real u: (theme.scale > 0) ? theme.scale : 1
    readonly property color tone: ({
        live: "#ffb454",
        stale: "#e0b980",
        offline: "#94a3b8",
        loading: "#ffd39a",
        error: "#ff6b5a",
        empty: "#94a3b8"
    })[kind] || "#94a3b8"

    implicitWidth: label.implicitWidth + 34 * u
    implicitHeight: Math.max(32, 32 * u)
    radius: height / 2
    color: Qt.rgba(tone.r, tone.g, tone.b, 0.16)
    border.width: 1
    border.color: Qt.rgba(tone.r, tone.g, tone.b, 0.55)

    Row {
        anchors.centerIn: parent
        spacing: 8 * badge.u
        Rectangle {
            width: 8 * badge.u; height: width; radius: width / 2
            color: badge.tone
            anchors.verticalCenter: parent.verticalCenter
        }
        Text {
            id: label
            text: badge.text
            color: badge.tone
            font.pixelSize: 14
            anchors.verticalCenter: parent.verticalCenter
        }
    }
}
