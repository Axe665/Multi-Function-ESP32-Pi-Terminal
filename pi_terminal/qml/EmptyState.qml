import QtQuick
import QtQuick.Controls

// 空状态：图标 + 一句主文案 + 一句说明 + 可选动作。
// 用普通 Column 而不是 ColumnLayout：它经常被放进 SettingsSection 的裸 Column 里，
// ColumnLayout 的隐式高度会和换行文本互相反馈，触发 layout polish loop。
Column {
    id:root
    property string iconName: "s_extension"
    property string title: ""
    property string description: ""
    default property alias actions: actionRow.data
    width: parent ? parent.width : 0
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
        id:actionRow
        anchors.horizontalCenter: parent.horizontalCenter
        spacing: Theme.space2
    }
}
