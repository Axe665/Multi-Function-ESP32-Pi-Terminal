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
    // 小尺寸用带底徽章：launcher / 抽屉 / 任务栏都在 40dp 上下，
    // 镂空绿线在这个尺寸下线宽不足 1px，会糊成一层淡色，认不出图形。
    // 大尺寸（页面里的 88dp 头像、空状态）仍用镂空线稿。
    Image {
        visible: root.pastelBadge
        // 徽章图自带描边与 4% 透明边距，直接 fill 会比其它实心图标小一圈。
        // 稍微外扩，让圆的直径和其它图标的容器圆对齐。
        anchors.fill: parent
        anchors.margins: -Math.max(1, root.width * 0.06)
        source: "qrc:/pastel/pastel-badge.png"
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

