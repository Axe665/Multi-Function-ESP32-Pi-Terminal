import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 设置左栏：搜索 + 分类列表 + 折叠按钮。
// 展开 200（图标 + 文字），折叠 72（只留图标，图标带提示）。
Item {
    id:pane
    // [{ key:"network", icon:"wifi", title:"网络与连接" }, …]
    property var categories: []
    property int currentIndex: 0
    // 三档：expanded 图标+文字 / icons 只留图标 / hidden 整栏收起
    // 每档内容区依次变宽，最后一档把 200 或 72 全部让给右侧内容。
    property string mode: "expanded"
    signal categoryActivated(int index)
    signal modeCycleRequested()
    // 搜索框点一下要弹屏幕键盘；信号往上抛给 SettingsPage 再接 Main。
    signal keyboardRequested(var field)

    // 宽度按「图标 + 四字 + 内边距」实测：四字在 13.5pt 下约 72px，加图标与间距约 117px（物理）。
    readonly property real expandedWidth: 176 * Theme.scaleFactor
    readonly property real iconsWidth: 56 * Theme.scaleFactor
    readonly property bool collapsed: mode !== "expanded"
    implicitWidth: mode === "expanded" ? expandedWidth : mode === "icons" ? iconsWidth : 0
    // 列表模式下整个左栏让位给全屏分类列表，由宿主置 true。
    property bool suppressed: false
    visible: !suppressed && mode !== "hidden"

    Rectangle {
        anchors.fill: parent
        radius: Theme.shapeLarge
        color: Theme.surface
        border.color: Theme.outlineVariant
        border.width: 1
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.gap / 2
        spacing: Theme.gap / 2

        // 搜索：折叠时收成图标提示，不占高度。
        CarField {
            id:search
            objectName: "settingsSearch"
            Layout.fillWidth: true
            Layout.preferredHeight: Math.max(Theme.hit, 44 * Theme.scaleFactor)
            // 小屏上 ColumnLayout 会把没有下限的子项压到 0。
            Layout.minimumHeight: Theme.hit
            visible: !pane.collapsed
            leftPadding: 40 * Theme.scaleFactor
            // 搜索框是控件不是正文：176px 宽的左栏里要放下「搜索设置」四个字，
            // 走 CarField.fontPixelSize（直接写 font.pixelSize 会被它的 pointSize 绑定覆盖）。
            fontPixelSize: 16
            placeholderText: I18n.t("搜索设置")
            onKeyboardRequested: pane.keyboardRequested(search)
            background: Rectangle {
                radius: Theme.shapeFull
                color: Theme.background
                border.color: search.activeFocus ? Theme.accent : Theme.outline
            }
            MaterialIcon {
                anchors.left: parent.left
                anchors.leftMargin: Theme.gap
                anchors.verticalCenter: parent.verticalCenter
                width: 18 * Theme.scaleFactor
                height: width
                name: "s_search"
                tint: Theme.onSurfaceVariant
            }
        }

        // ListView 外面包一层，是为了让右边缘的可滚指示条能用 anchors 覆盖、
        // 不参与 ColumnLayout 的宽度分配（直接给 ListView 加 ScrollBar 会按主题
        // implicitWidth 占位，一栏本来就只有 176px 宽，太吃空间）。
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

        ListView {
            id:list
            objectName: "settingsCategoryList"
            anchors.fill: parent
            clip: true
            model: pane.categories
            // 左栏的「当前项」有两个消费者：行背景色（pane.currentIndex）和
            // ListView 自己的 currentIndex（键盘导航、无障碍、滚动可见性）。
            // 只绑前者会让后者的 currentIndex 永远是 0 —— 切换分类后视图中
            // 高亮的行和 ListView 的当前项对不上，也会被审计抓出来。
            currentIndex: pane.currentIndex
            boundsBehavior: Flickable.StopAtBounds
            // 不放滚动条：Qt 的 ScrollBar 即使把 contentItem 压到 4px，控件本身
            // 仍按主题的 implicitWidth 占位，在一栏本来就很窄的分类列表上很吃空间。
            // 13 项超出可视区的部分靠拖动/滚轮访问；左栏底部加了渐隐提示「下面还有」。
            ScrollBar.vertical: null

            delegate: Item {
                required property var modelData
                required property int index
                width: ListView.view ? ListView.view.width : 0
                height: Math.max(Theme.hit, 56 * Theme.scaleFactor)

                Rectangle {
                    anchors.fill: parent
                    anchors.margins: 2
                    radius: Theme.shapeMedium
                    color: pane.currentIndex === index ? Theme.surfaceContainerHigh : "transparent"
                }
                // 展开时左对齐、折叠时居中：用两个实例切换，条件 anchors 在 QML 里不成立。
                MaterialIcon {
                    id:itemIcon
                    visible: !pane.collapsed
                    x: Theme.gap
                    anchors.verticalCenter: parent.verticalCenter
                    width: Theme.icon
                    height: width
                    name: modelData.icon
                    tint: Theme.categoryAccents[modelData.key] || Theme.onSurfaceVariant
                }
                MaterialIcon {
                    visible: pane.collapsed
                    anchors.centerIn: parent
                    width: Theme.icon
                    height: width
                    name: modelData.icon
                    tint: Theme.categoryAccents[modelData.key] || Theme.onSurfaceVariant
                }
                CarText {
                    visible: !pane.collapsed
                    anchors.left: itemIcon.visible ? itemIcon.right : parent.left
                    anchors.leftMargin: Theme.gap
                    anchors.right: parent.right
                    anchors.rightMargin: Theme.gap / 2
                    anchors.verticalCenter: parent.verticalCenter
                    // 左栏展开只有 132px，五字分类名放不下；分类可以给一个短名，
                    // 列表模式与详情页仍用全名。
                    text: modelData.shortTitle !== undefined ? modelData.shortTitle
                                                             : modelData.title
                    maximumLineCount: 1
                    elide: Text.ElideRight
                }
                MouseArea {
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: pane.categoryActivated(index)
                }
                activeFocusOnTab: true
                Keys.onReturnPressed: pane.categoryActivated(index)
                Keys.onSpacePressed: pane.categoryActivated(index)
            }
        }

            // 底部渐隐：13 个分类在 1024×600 下放不下，2px 指示条太弱。
            // 只在还能往下滚时出现，滚到底自动消失。
            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 28
                visible: list.contentHeight > list.height + 1
                         && list.contentY < list.contentHeight - list.height - 1
                gradient: Gradient {
                    GradientStop { position: 0; color: Qt.rgba(Theme.surface.r, Theme.surface.g, Theme.surface.b, 0) }
                    GradientStop { position: 1; color: Theme.surface }
                }
            }

            // 右边缘可滚指示：2px 宽，anchors 覆盖在列表右侧，**不参与** ColumnLayout
            // 的宽度分配。删掉 ScrollBar 后用户仍能看出「下面还有分类」，但不吃一栏宽度。
            // 与右栏一致：滚动时 0.35，停手 700ms 后淡出。
            Rectangle {
                visible: list.contentHeight > list.height + 1
                width: 2
                radius: 1
                color: Theme.outline
                opacity: list.moving || list.flicking ? 0.35 : 0
                Behavior on opacity {
                    SequentialAnimation {
                        PauseAnimation { duration: list.moving || list.flicking ? 0 : 700 }
                        NumberAnimation { duration: 200 }
                    }
                }
                anchors.right: parent.right
                anchors.rightMargin: 1
                height: Math.max(20, list.height * list.height
                                     / Math.max(1, list.contentHeight))
                y: (list.height - height)
                   * Math.min(1, Math.max(0, list.contentY
                                             / Math.max(1, list.contentHeight - list.height)))
            }
        }

    }
}
