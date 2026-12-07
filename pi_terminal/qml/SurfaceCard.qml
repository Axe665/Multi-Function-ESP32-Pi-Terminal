import QtQuick

// M3 卡片：默认用 surface-container-low 的色调分层，不描边也不投影。
// outlined=true 时才加 1px outline-variant，用于需要边界的内容（表格/可选卡片）。
Rectangle {
    id:card
    property real padding: Theme.space4
    property bool outlined: false
    property bool interactive: false
    property color containerColor: Theme.surfaceContainerLow
    default property alias content: inner.data
    signal clicked()

    radius: Theme.shapeMedium
    color: interactive && tap.pressed ? Theme.surfaceContainerHigh : containerColor
    border.width: outlined ? 1 : 0
    border.color: Theme.outlineVariant
    implicitHeight: inner.implicitHeight + padding * 2
    implicitWidth: inner.implicitWidth + padding * 2

    Item {
        id:inner
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: card.padding
        implicitHeight: childrenRect.height
        implicitWidth: childrenRect.width
    }
    MouseArea {
        id:tap
        anchors.fill: parent
        enabled: card.interactive
        onClicked: card.clicked()
    }
}
