import QtQuick
import QtQuick.Controls

// M3 分段按钮：整组一个胶囊，选中段用 secondary-container。
// model: [{ key, title }]，1024×600 下每段高 32px、整组热区 48。
Item {
    id:root
    property var model: []
    property int currentIndex: 0
    property bool fullWidth: true
    property real segmentMinWidth: 96
    signal activated(int index)
    implicitHeight: Math.max(Theme.hit, 40 * Theme.scaleFactor)

    Rectangle {
        anchors.fill: parent
        radius: Theme.shapeFull
        color: Theme.surfaceContainerHigh
        border.width: 1
        border.color: Theme.outlineVariant
    }
    Row {
        anchors.fill: parent
        anchors.margins: 4
        spacing: 2
        Repeater {
            model: root.model
            delegate: Item {
                required property var modelData
                required property int index
                width: root.fullWidth
                       ? Math.max(0, (root.width - 8 - (root.model.length - 1) * 2) / Math.max(1, root.model.length))
                       : Math.max(root.segmentMinWidth, label.implicitWidth + Theme.space4)
                height: parent.height
                Rectangle {
                    anchors.fill: parent
                    radius: Theme.shapeFull
                    color: root.currentIndex === index ? Theme.secondaryContainer : "transparent"
                }
                Label {
                    id:label
                    anchors.centerIn: parent
                    text: modelData.title
                    color: root.currentIndex === index ? Theme.surfaceInk : Theme.onSurfaceVariant
                    font.pixelSize: Theme.fontState
                    font.weight: root.currentIndex === index ? Font.Medium : Font.Normal
                }
                MouseArea {
                    anchors.fill: parent
                    onClicked: root.activated(index)
                }
            }
        }
    }
}
