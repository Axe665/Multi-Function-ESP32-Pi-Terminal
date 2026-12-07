import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// M3 列表行：leading 图标 + 标题/说明 + trailing 槽。
// 单行 56dp、双行 72dp，1024×600 下分别渲染 42/54px，热区不小于 48。
Item {
    id:row
    property string iconName: ""
    property string title: ""
    property string description: ""
    property bool showChevron: false
    property bool danger: false
    property bool selected: false
    property bool enabled: true
    default property alias trailing: trailingRow.data
    signal clicked()
    readonly property bool twoLine: description.length > 0
    implicitHeight: Math.max(Theme.hit, (twoLine ? 72 : 56) * Theme.scaleFactor)

    Rectangle {
        anchors.fill: parent
        radius: Theme.shapeSmall
        color: row.selected ? Theme.secondaryContainer
                            : tap.pressed ? Theme.surfaceContainerHigh
                            : "transparent"
        opacity: row.enabled ? 1 : 0.38
    }
    MaterialIcon {
        id:lead
        visible: row.iconName.length > 0
        anchors.left: parent.left
        anchors.leftMargin: Theme.space3
        anchors.verticalCenter: parent.verticalCenter
        width: 24
        height: 24
        name: row.iconName
        tint: row.danger ? Theme.error : row.selected ? Theme.primary : Theme.onSurfaceVariant
    }
    Column {
        anchors.left: lead.visible ? lead.right : parent.left
        anchors.leftMargin: lead.visible ? Theme.space4 : Theme.space3
        anchors.right: trailingRow.left
        anchors.rightMargin: Theme.space2
        anchors.verticalCenter: parent.verticalCenter
        spacing: 2
        Label {
            width: parent.width
            text: row.title
            color: row.danger ? Theme.error : Theme.surfaceInk
            font.pixelSize: Theme.fontState
            elide: Text.ElideRight
        }
        Label {
            width: parent.width
            visible: row.twoLine
            text: row.description
            color: Theme.onSurfaceVariant
            font.pixelSize: Theme.fontDesc
            elide: Text.ElideRight
        }
    }
    Row {
        id:trailingRow
        anchors.right: parent.right
        anchors.rightMargin: Theme.space2
        anchors.verticalCenter: parent.verticalCenter
        spacing: Theme.space1
        MaterialIcon {
            visible: row.showChevron
            width: 20
            height: 20
            name: "s_chevron_right"
            tint: Theme.onSurfaceVariant
            anchors.verticalCenter: parent.verticalCenter
        }
    }
    MouseArea {
        id:tap
        anchors.fill: parent
        enabled: row.enabled
        onClicked: row.clicked()
    }
}
