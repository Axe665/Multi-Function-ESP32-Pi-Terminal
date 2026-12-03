import QtQuick
import QtQuick.Controls

// 设置行内的下拉选择：平时只显示当前值 + 下箭头，点击弹出浮层列表。
//
// 原来把几个互斥选项平铺成一排按钮（浏览器「启动时」四档），一行字就吃掉半屏；
// 收成一行后点开才展开，当前项右侧打勾，点选立刻生效并关闭。
//
// 不用 ComboBox：Material 的弹层皮肤和设置页的圆角卡片不是一套，
// 而且它的选中态是整行反色高亮，不是这里要的「打勾」。
Item {
    id: select

    // [{ label: "..." }, ...]，下标即写回的值。
    property var options: []
    property int currentIndex: 0
    // 只喂给无障碍。
    property string label: ""
    property real popupWidth: 260 * Theme.scaleFactor

    signal activated(int index)

    readonly property string currentText:
        (options && currentIndex >= 0 && currentIndex < options.length)
        ? String(options[currentIndex].label) : ""

    // 左右内边距各半个 gap，中间半个 gap，箭头 18：文字加这些才不被省略。
    implicitWidth: Math.max(Theme.hit, triggerText.implicitWidth + Theme.gap * 3)
    implicitHeight: Theme.hit

    Rectangle {
        anchors.fill: parent
        radius: Theme.shapeMedium
        color: triggerArea.pressed ? Theme.pressed : "transparent"
    }
    CarText {
        id: triggerText
        anchors.left: parent.left
        anchors.leftMargin: Theme.gap / 2
        anchors.right: arrow.left
        anchors.rightMargin: Theme.gap / 2
        anchors.verticalCenter: parent.verticalCenter
        text: select.currentText
        fontPixelSize: Theme.fontState
        // 禁用时文字与箭头一起变灰：行 enabled=false 会让子项收不到事件，
        // 但 Item.enabled 不会自己改颜色。
        color: select.enabled ? Theme.foreground : Theme.outlineVariant
        elide: Text.ElideRight
        maximumLineCount: 1
    }
    MaterialIcon {
        id: arrow
        anchors.right: parent.right
        anchors.rightMargin: Theme.gap / 2
        anchors.verticalCenter: parent.verticalCenter
        width: 18
        height: 18
        name: "s_chevron_right"
        // 朝右的箭头转 90° 就是「展开」。
        rotation: 90
        tint: select.enabled ? Theme.onSurfaceVariant : Theme.outlineVariant
    }
    MouseArea {
        id: triggerArea
        anchors.fill: parent
        onClicked: menu.open()
    }
    Accessible.role: Accessible.Button
    Accessible.name: select.label !== "" ? select.label : select.currentText

    Popup {
        id: menu
        parent: Overlay.overlay
        modal: true
        dim: true
        padding: Theme.gap / 2
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        // 位置在弹出前现算：mapToItem 不是响应式的，写成绑定只会在控件还没
        // 排好版时求值一次（那时它还在行的左上角），之后弹层一直停在错的地方。
        function place() {
            const ov = Overlay.overlay
            if (!ov)
                return
            const p = select.mapToItem(null, 0, 0)
            x = Math.max(Theme.gap,
                         Math.min(ov.width - width - Theme.gap,
                                  p.x + select.width - width))
            y = Math.max(Theme.gap,
                         Math.min(p.y + select.height + 4,
                                  ov.height - height - Theme.gap))
        }
        onAboutToShow: place()
        width: select.popupWidth
        height: listColumn.implicitHeight + padding * 2

        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surfaceContainerHigh
            border.color: Theme.outline
            border.width: 1
        }

        contentItem: Column {
            id: listColumn
            width: menu.availableWidth
            spacing: 0

            Repeater {
                model: select.options
                delegate: Rectangle {
                    required property var modelData
                    required property int index

                    width: listColumn.width
                    height: 56
                    radius: Theme.shapeMedium
                    color: rowArea.pressed ? Theme.pressed : "transparent"

                    CarText {
                        anchors.left: parent.left
                        anchors.leftMargin: Theme.gap
                        anchors.right: checkMark.left
                        anchors.rightMargin: Theme.gap
                        anchors.verticalCenter: parent.verticalCenter
                        text: String(modelData.label)
                        fontPixelSize: Theme.fontState
                        color: Theme.foreground
                        elide: Text.ElideRight
                        maximumLineCount: 1
                    }
                    MaterialIcon {
                        id: checkMark
                        visible: index === select.currentIndex
                        anchors.right: parent.right
                        anchors.rightMargin: Theme.gap
                        anchors.verticalCenter: parent.verticalCenter
                        width: 20
                        height: 20
                        name: "s_check"
                        tint: Theme.accent
                    }
                    MouseArea {
                        id: rowArea
                        anchors.fill: parent
                        onClicked: {
                            menu.close()
                            select.activated(index)
                        }
                    }
                }
            }
        }
    }
}
