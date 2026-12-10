import QtQuick
import QtQuick.Controls

// 空状态：图标 + 一句主文案 + 一句说明 + 可选动作。
// 用普通 Column 而不是 ColumnLayout：它经常被放进 SettingsSection 的裸 Column 里，
// ColumnLayout 的隐式高度会和换行文本互相反馈，触发 layout polish loop。
//
// 2026-12：外壳从 Column 换成 Item，多一个 verticalPadding。
// 原因：直接塞进卡片时没有内边距，图标顶到卡片上沿、文字贴到底沿
// （设备与模块页的「还没有配对任何桥板 / 还没有绑定任何卡」就是这么贴着的）。
// 默认值 0，所以原有 20 处调用的高度与位置完全不变；
// 需要留白的调用点显式传 verticalPadding: Theme.gap * 1.5。
Item {
    id: root
    property string iconName: "s_extension"
    property string title: ""
    property string description: ""
    // 上下额外留白。0 = 与原行为一致（不改变其他页面的空态高度）。
    property real verticalPadding: 0
    default property alias actions: actionRow.data
    width: parent ? parent.width : 0
    implicitHeight: content.implicitHeight + verticalPadding * 2

    Column {
        id: content
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.verticalCenter: parent.verticalCenter
        width: parent.width
        spacing: Theme.space3

        MaterialIcon {
            anchors.horizontalCenter: parent.horizontalCenter
            width: 48
            height: 48
            name: root.iconName
            tint: Theme.onSurfaceVariant
            opacity: 0.7
        }
        Label {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            text: root.title
            color: Theme.surfaceInk
            font.pixelSize: Theme.fontState
        }
        Label {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            visible: text.length > 0
            text: root.description
            color: Theme.onSurfaceVariant
            font.pixelSize: Theme.fontDesc
            wrapMode: Text.Wrap
        }
        Row {
            id: actionRow
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: Theme.space2
        }
    }
}
