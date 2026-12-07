import QtQuick

// 顶部线性进度 + “第 n 步，共 m 步”。
// 位置固定，不随步骤内容高度跳动；这是五步里唯一的全局导航提示。
// 高度跟字号一起走 token，600 高的屏幕上给内容卡片让位。
Item {
    id: header
    property int step: 0
    property int total: 5
    implicitHeight: track.height + Theme.space1 + label.implicitHeight

    Rectangle {
        id: track
        anchors.top: parent.top
        width: parent.width
        height: Math.max(3, 4 * Theme.scaleFactor)
        radius: height / 2
        color: Theme.surfaceContainerHigh
    }
    Rectangle {
        anchors.top: parent.top
        height: track.height
        radius: height / 2
        color: Theme.primary
        width: parent.width * Math.min(1, (header.step + 1) / Math.max(1, header.total))
        Behavior on width { NumberAnimation { duration: Theme.motionShort; easing.type: Easing.OutCubic } }
    }
    CarText {
        id: label
        anchors.top: track.bottom
        anchors.topMargin: Theme.space1
        width: parent.width
        text: I18n.english
              ? "Step " + (header.step + 1) + " of " + header.total
              : "第 " + (header.step + 1) + " 步，共 " + header.total + " 步"
        fontPixelSize: Theme.fontLabel
        subdued: true
        elide: Text.ElideRight
    }
}
