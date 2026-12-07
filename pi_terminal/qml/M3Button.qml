import QtQuick
import QtQuick.Controls

// M3 按钮四形：filled / tonal / outlined / text。
// 高度 40dp（1024×600 下 30px），外层热区仍由容器保证不小于 48。
Item {
    id:btn
    property string text: ""
    property string iconName: ""
    property string variant: "filled"
    property bool enabled: true
    property bool toggle: false
    property bool checked: false
    signal clicked()
    implicitWidth: Math.max(Theme.hit, content.implicitWidth + Theme.space5)
    implicitHeight: Math.max(Theme.hit, 40 * Theme.scaleFactor)

    readonly property color container: {
        if (variant === "filled") return checked || !toggle ? Theme.primary : Theme.surfaceContainerHigh
        if (variant === "tonal") return Theme.secondaryContainer
        return "transparent"
    }
    readonly property color ink: {
        if (variant === "filled") return checked || !toggle ? Theme.primaryInk : Theme.surfaceInk
        if (variant === "tonal") return Theme.surfaceInk
        if (variant === "outlined") return Theme.primary
        return Theme.primary
    }

    Rectangle {
        anchors.fill: parent
        radius: Theme.shapeFull
        color: btn.container
        border.width: btn.variant === "outlined" ? 1 : 0
        border.color: Theme.outline
        opacity: btn.enabled ? 1 : 0.38
    }
    Rectangle {
        anchors.fill: parent
        radius: Theme.shapeFull
        color: Theme.stateLayer(btn.ink, Theme.statePressed)
        visible: tap.pressed
    }
    Row {
        id:content
        anchors.centerIn: parent
        spacing: Theme.space2
        MaterialIcon {
            visible: btn.iconName.length > 0
            width: 18
            height: 18
            name: btn.iconName
            tint: btn.ink
            anchors.verticalCenter: parent.verticalCenter
        }
        Label {
            text: btn.text
            color: btn.ink
            font.pixelSize: Theme.fontState
            font.weight: Font.Medium
            anchors.verticalCenter: parent.verticalCenter
        }
    }
    MouseArea {
        id:tap
        anchors.fill: parent
        enabled: btn.enabled
        onClicked: { if (btn.toggle) btn.checked = !btn.checked; btn.clicked() }
    }
}
