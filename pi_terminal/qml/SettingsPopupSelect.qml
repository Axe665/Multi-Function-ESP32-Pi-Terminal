import QtQuick
import QtQuick.Controls

// 设置行内的下拉选择：平时只显示当前值 + 下箭头，点击弹出浮层列表。
//
// 原来把几个互斥选项平铺成一排按钮（浏览器「启动时」四档），一行字就吃掉半屏；
// 收成一行后点开才展开，当前项右侧打勾，点选立刻生效并关闭。
//
// 不用 ComboBox：Material 的弹层皮肤和设置页的圆角卡片不是一套，
// 而且它的选中态是整行反色高亮，不是这里要的「打勾」；更要紧的一点是
// ComboBox 的 displayText 只改按钮上的字，弹层 delegate 仍然渲染原始 model——
// 静默时段 48 档写成 model: 48，弹层里就是 0、1、2…47 这样的裸下标，
// 用户根本看不出那对应几点（截图反馈过）。
Item {
    id: select

    // [{ label: "..." }, ...]，下标即写回的值。
    property var options: []
    property int currentIndex: 0
    // 只喂给无障碍。
    property string label: ""
    property real popupWidth: 260 * Theme.scaleFactor

    signal activated(int index)

    // 选项多时（静默时段 48 档 = 2688px）弹层只露这么多行，其余在内部滚动。
    property int maxVisibleRows: 7
    readonly property real rowHeight: 56

    readonly property string currentText:
        (options && currentIndex >= 0 && currentIndex < options.length)
        ? String(options[currentIndex].label) : ""

    // 左右内边距各半个 gap，中间半个 gap，箭头 18：文字加这些才不被省略。
    implicitWidth: Math.max(Theme.hit, triggerText.implicitWidth + Theme.gap * 3)
    implicitHeight: Theme.hit
    // Item 的 implicitHeight 只在布局管理器里才自动转成实际高度；放进普通 Row /
    // 裸 Item 时 height 仍是 0，MouseArea 的高度也就是 0，点一下毫无反应
    // （静默时段两个下拉原来就是 0 高，文字靠 verticalCenter 溢出才看得见）。
    // 这里把 height/width 显式绑到 implicit*，外部显式赋值仍会打断绑定、覆盖生效。
    width: implicitWidth
    height: implicitHeight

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

        // 可见行数取「选项数 / 上限 / 屏幕放得下几行」三者的最小值。
        // 选项少时（3～4 项的浏览器、安全、天气）结果就是全展开，和改动前一样。
        readonly property int visibleRows: {
            const ov = Overlay.overlay
            const room = ov ? ov.height - Theme.gap * 4 : 0
            const fit = room > 0 ? Math.floor(room / select.rowHeight)
                                 : select.maxVisibleRows
            return Math.max(1, Math.min(select.options.length,
                                      Math.min(select.maxVisibleRows,
                                               Math.max(1, fit))))
        }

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
        onAboutToShow: {
            place()
            // 弹层尺寸在 place() 之后才落定，布局完成后再滚到当前项。
            Qt.callLater(optionList.revealCurrent)
        }
        width: select.popupWidth
        height: visibleRows * select.rowHeight + padding * 2

        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surfaceContainerHigh
            border.color: Theme.outline
            border.width: 1
        }

        contentItem: Item {
            ListView {
                id: optionList
                anchors.fill: parent
                model: select.options
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                // 一屏放得下时不接管拖动，手感与改动前的静态列一致。
                interactive: contentHeight > height + 1
                spacing: 0

                // 打开时把当前项滚到中间。静默时段有 48 档，不这么做每次
                // 都得从 00:00 开始往下翻，选个 22:30 要滚二十多行。
                function revealCurrent() {
                    if (count <= 0)
                        return
                    positionViewAtIndex(Math.max(0, Math.min(count - 1, select.currentIndex)),
                                        ListView.Center)
                }
                onHeightChanged: if (height > 0) Qt.callLater(revealCurrent)

                delegate: Rectangle {
                    required property var modelData
                    required property int index

                    width: optionList.width
                    height: select.rowHeight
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

            // 可滚指示：细条覆盖在右边缘，与设置页的 content、左栏列表同一套
            // 轻量指示，不用 ScrollBar（它按主题占十几 px，会压缩选项文字）。
            // 48 档时只有这一条能提示「上面/下面还有」，所以比设置页的稍宽稍实。
            Rectangle {
                visible: optionList.contentHeight > optionList.height + 1
                width: 3
                radius: 1.5
                color: Theme.outline
                opacity: 0.5
                anchors.right: parent.right
                anchors.rightMargin: 2
                height: Math.max(24, optionList.height * optionList.height
                                     / Math.max(1, optionList.contentHeight))
                y: (optionList.height - height)
                   * Math.min(1, Math.max(0, optionList.contentY
                                             / Math.max(1, optionList.contentHeight
                                                              - optionList.height)))
            }
        }
    }
}
