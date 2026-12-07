import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 空状态：图标 + 一句主文案 + 一句说明 + 可选动作。
ColumnLayout {
    id:root
    property string iconName: "s_inbox"
    property string title: ""
    property string description: ""
    default property alias actions: actionRow.data
    spacing: Theme.space3
    Layout.alignment: Qt.AlignHCenter

    MaterialIcon {
        Layout.alignment: Qt.AlignHCenter
        width: 48
        height: 48
        name: root.iconName
        tint: Theme.onSurfaceVariant
        opacity: 0.7
    }
    Label {
        Layout.alignment: Qt.AlignHCenter
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignHCenter
        text: root.title
        color: Theme.surfaceInk
        font.pixelSize: Theme.fontState
    }
    Label {
        Layout.alignment: Qt.AlignHCenter
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignHCenter
        visible: text.length > 0
        text: root.description
        color: Theme.onSurfaceVariant
        font.pixelSize: Theme.fontDesc
        wrapMode: Text.Wrap
    }
    RowLayout {
        id:actionRow
        Layout.alignment: Qt.AlignHCenter
        spacing: Theme.space2
    }
}
