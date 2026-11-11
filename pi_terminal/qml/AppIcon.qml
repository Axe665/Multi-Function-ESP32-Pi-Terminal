import QtQuick

// One Material-themed icon container shared by launcher, drawer and taskbar.
Item {
    id: root
    property string iconName: "apps"
    property real iconScale: 0.52
    property color accentColor: Theme.accent
    readonly property color containerColor: Qt.darker(accentColor, 2.35)
    // Pastel 徽章自带圆底与白色线稿，所以这里不再叠一层容器圆，
    // 否则会出现「双圈」——与页面里品牌位只放一枚徽章的处理同一原因。
    readonly property bool pastelBadge: root.iconName === "pastel"
    Rectangle {
        anchors.fill: parent
        radius: width / 2
        visible: !root.pastelBadge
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
    // 应用图标用镂空线稿（pastel-logo）：透明底、绿线条，一直就是这个标。
    // 线稿靠线条本身成形，所以不叠容器圆底（会变成「双圈」）。
    // 小尺寸下细线最容易被糊掉：按 3 倍目标尺寸采样并关掉 mipmap，
    // mipmap 会把单像素宽的线条混成半透明，看起来就是「发暗」。
    Image {
        visible: root.pastelBadge
        anchors.fill: parent
        source: "qrc:/pastel/pastel-logo.png"
        sourceSize.width: Math.max(1, width * 3)
        sourceSize.height: Math.max(1, height * 3)
        fillMode: Image.PreserveAspectFit
        smooth: true
        mipmap: false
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

