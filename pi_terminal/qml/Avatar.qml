import QtQuick

// 圆形头像：服务端已经把选中的图片裁成圆形 PNG，这里只负责尺寸与回退。
// 没有头像（或文件损坏）时显示显示名首字母，保持列表布局稳定。
Item {
    id: root
    property string source: ""
    property string displayName: ""
    property real size: 64

    readonly property string initial: {
        const name = (root.displayName || "").trim()
        // 没有显示名时留空，不画问号：界面上一个孤立的「?」没有任何信息量，
        // 看起来像渲染错误（用户页头像行就是这么被误认的）。
        return name.length > 0 ? name.charAt(0).toUpperCase() : ""
    }

    implicitWidth: size
    implicitHeight: size
    Accessible.ignored: true

    Rectangle {
        anchors.fill: parent
        radius: width / 2
        color: Theme.primaryContainer
        border.width: 1
        border.color: Theme.outlineVariant
    }

    // 有名字用首字，没名字画人形图标——不再画问号占位。
    CarText {
        anchors.centerIn: parent
        visible: image.status !== Image.Ready && root.initial.length > 0
        text: root.initial
        color: Theme.accent
        fontPixelSize: Math.max(Theme.fontLabel, root.size * 0.4)
        horizontalAlignment: Text.AlignHCenter
    }

    MaterialIcon {
        anchors.centerIn: parent
        visible: image.status !== Image.Ready && root.initial.length === 0
        width: Math.max(12, parent.width * 0.52)
        height: width
        name: "manage_accounts"
        tint: Theme.accent
    }

    Image {
        id: image
        anchors.fill: parent
        source: root.source
        asynchronous: true
        autoTransform: true
        sourceSize: Qt.size(Math.ceil(root.size * 2), Math.ceil(root.size * 2))
        fillMode: Image.PreserveAspectCrop
        visible: status === Image.Ready
    }

    // 环形描边压在最上层，图片透明区域之外也能看出头像边界。
    Rectangle {
        anchors.fill: parent
        radius: width / 2
        color: "transparent"
        border.width: 1
        border.color: Theme.outlineVariant
    }
}
