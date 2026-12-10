import QtQuick
import QtQuick.Layouts

// 设置分组：标题 + 圆角卡内容区。
//
// 标题用 Theme.fontGroup（15px）DemiBold + onSurfaceVariant 色，不再用 14px 的
// subdued 灰字——灰字比正文弱一档就够，弱两档会像注释。层级靠字重区分，
// 字号只比行标题小 3px，扫读时不会觉得「上面是注释、里面才是正文」。
ColumnLayout {
    id:section
    property string title: ""
    property string iconName: ""
    // 彩蛋入口：允许把「连点标题若干次」接在分组标题上（旧的 SettingsGroup 有，
    // 重写成 SettingsSection 时丢了，声音页测音色那个彩蛋因此点不到）。
    property bool titleClickable: false
    // 最近一次点击标题的坐标（相对标题行）：彩蛋菜单要弹在手指旁边而不是固定位置。
    property point titleClickPoint: Qt.point(0, 0)
    signal titleClicked()
    // 标题行右侧的附加信息与动作（例如「可用网络」右边的「N 个网络」+ 刷新图标）。
    // 留空时标题行保持原来的 26 高。
    property string trailingText: ""
    property color trailingColor: Theme.foreground
    property string trailingIcon: ""
    property bool trailingEnabled: true
    // 标题行右侧图标的旋转角。折叠用的统一是 s_chevron_right：
    // 收起时 0（指向右），展开时 90（指向下）。规范 §6.3 里
    // SettingsRowAction 早就有 glyphRotation，分组标题行这个槽位之前没有，
    // 两边现在用同一个约定。
    property real trailingIconRotation: 0
    signal trailingClicked()
    default property alias content: body.data

    spacing: Theme.gap / 2

    Item {
        id: titleRow
        Layout.fillWidth: true
        Layout.preferredHeight: section.trailingText !== "" || section.trailingIcon !== ""
                                ? 48 : 26
        visible: section.title !== ""

        MaterialIcon {
            id: sectionIcon
            visible: section.iconName !== ""
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            width: 16
            height: width
            name: section.iconName
            tint: Theme.onSurfaceVariant
        }
        CarText {
            anchors.left: sectionIcon.visible ? sectionIcon.right : parent.left
            anchors.leftMargin: sectionIcon.visible ? 6 : 0
            anchors.verticalCenter: parent.verticalCenter
            fontPixelSize: Theme.fontGroup
            color: Theme.onSurfaceVariant
            font.weight: Font.DemiBold
            text: section.title
        }
        // 标题热区：只覆盖标题行本身，不影响卡片里的控件；声明在右侧槽之前，
        // 这样右侧的刷新图标仍能收到点击。
        MouseArea {
            visible: section.titleClickable
            anchors.fill: parent
            onClicked: { section.titleClickPoint = Qt.point(mouse.x, mouse.y); section.titleClicked() }
        }
        Item {
            id: titleTrailing
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            width: trailingLabel.implicitWidth + (trailingButton.visible ? 6 + 40 : 0)
            height: 40
            visible: section.trailingText !== "" || section.trailingIcon !== ""

            CarText {
                id: trailingLabel
                anchors.right: trailingButton.visible ? trailingButton.left : parent.right
                anchors.rightMargin: trailingButton.visible ? 6 : 0
                anchors.verticalCenter: parent.verticalCenter
                visible: section.trailingText !== ""
                text: section.trailingText
                fontPixelSize: Theme.fontGroup
                color: section.trailingColor
            }
            Item {
                id: trailingButton
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                width: 40
                height: 40
                visible: section.trailingIcon !== ""

                MaterialIcon {
                    anchors.centerIn: parent
                    width: 20
                    height: width
                    name: section.trailingIcon
                    rotation: section.trailingIconRotation
                    tint: section.trailingEnabled ? Theme.onSurfaceVariant
                                                  : Theme.outlineVariant
                }
                MouseArea {
                    anchors.fill: parent
                    enabled: section.trailingEnabled
                    cursorShape: section.trailingEnabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                    onClicked: section.trailingClicked()
                }
            }
        }
    }

    Rectangle {
        Layout.fillWidth: true
        Layout.preferredHeight: Math.max(1, body.implicitHeight)
        radius: Theme.shapeMedium
        color: Theme.surfaceContainerLow
        border.width: 0

        Column {
            id:body
            width: parent.width
        }
    }
}
