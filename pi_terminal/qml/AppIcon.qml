import QtQuick

// One Material-themed icon container shared by launcher, drawer and taskbar.
Item {
    id: root
    property string iconName: "apps"
    property real iconScale: 0.52
    property color accentColor: Theme.accent
    readonly property color containerColor: Qt.darker(accentColor, 2.35)
    // pastel 走和其它应用完全相同的容器：深色圆（accent 压暗）+ 亮色描边，
    // 只有中间那张图不同（白线稿）。这样它在应用板块里不会显得另类。
    readonly property bool pastelBadge: root.iconName === "pastel"
    Rectangle {
        anchors.fill: parent
        radius: width / 2
        color: root.containerColor
        border.width: Math.max(1, width * 0.025)
        border.color: Qt.lighter(root.accentColor, 1.18)
    }
    Image {
        visible:root.iconName==="extension"
        anchors.centerIn:parent
        width:Math.min(root.width,root.height)*0.76
        height:width
        source:"qrc:/icons/module-default.svg"
        sourceSize.width:width*2;sourceSize.height:height*2
        fillMode:Image.PreserveAspectFit
        smooth:true
    }
    // 白色细线稿：已在生成时按「头部居中、圆形裁切」处理过，
    // 所以这里直接铺满容器——外溢的部分（右上角蝴蝶结）本来就被裁掉了。
    Image {
        visible: root.pastelBadge
        anchors.fill: parent
        source: "qrc:/pastel/pastel-icon.png"
        sourceSize.width: Math.max(1, width * 2)
        sourceSize.height: Math.max(1, height * 2)
        fillMode: Image.PreserveAspectFit
        smooth: true
        mipmap: true
    }
    MaterialIcon {
        visible:root.iconName!=="extension" && !root.pastelBadge
        anchors.centerIn: parent
        width: Math.min(root.width, root.height) * root.iconScale
        height: width
        name: root.iconName
        light: true
    }
    Accessible.ignored: true
}

