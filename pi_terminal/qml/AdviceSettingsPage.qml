import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 智能建议与模型的设置页：从「设置」主页的分类卡打开，或从建议助手面板底部入口进来。
//
// 三级结构：分类列表（4 张卡）→ 点卡进详情 → 各自带返回。
//
// 【这一版修的真 bug】上一版根 Item 写的是 `id: layer`。`layer` 是 QQuickItem 的
// 内置组属性（QQuickItemLayer），在 `Repeater.delegate`、`Loader.sourceComponent`
// 这类**内联组件作用域**里，标识符 `layer` 会先解析成那个内置对象，于是
// `layer.pickedSection = index` 静默写到 QQuickItemLayer 的 JS 扩展属性上——
// 读回还是 index（所以日志看起来"状态改了"），但页面真属性永远是 -1，详情页
// 因此永不显示，且没有任何报错。用 C++ setProperty 改同一属性却正常，正是因为
// 那条路径绕过了 QML 标识符解析。改名成 pageRoot 后问题消失。
// 由此定一条规矩：根 id 不要叫 layer / parent / anchors / state / opacity /
// x / y / width / height / visible / enabled / clip / scale 这些内置名字。
//
// 结构上也顺带简化：只有一层「面」（surface）负责整页滑入滑出，可见性由 open 显式
// 驱动，不再用「x 是否还在屏幕内」反推 visible；列表与详情是同一容器里的两个叠放
// 层，靠 x + opacity 交叉过渡，enabled 跟着 opacity 走，不存在「谁盖住谁」。
// 分类列表内置在本文件里（原来的 AdviceSettings.qml 已删除）。
Item {
    id: pageRoot
    objectName: "adviceSettingsPage"

    property bool open: false
    property real uiScale: 1
    // -1 = 分类列表；>=0 = 该分类详情。
    property int pickedSection: -1
    // 详情打开过一次就一直保留内容：否则点「返回分类」的瞬间 Loader 被卸载，
    // 240ms 滑出过程里只剩一块空底色。
    property bool detailOpenedOnce: false
    onPickedSectionChanged: if (pickedSection >= 0) detailOpenedOnce = true
    // 关闭时保留一小段滑出动画：visible 由这个显式状态控制，不从 x 推导。
    property bool slidingOut: false

    signal keyboardRequested()
    signal notifyRequested(string title, string message, bool important)
    // 详情页里切换了助手面板动画，往上冒泡到 Main（它持有实际生效的属性）。
    signal panelAnimationPicked(string style)
    // 外层靠这个信号关闭页面（Main.qml 里接 onCloseRequested）。
    signal closeRequested()

    readonly property int slideMs: 240

    readonly property var cards: [
        {
            icon: "developer_board",
            color: "#5ec9a0",
            title: I18n.t("运行状态"),
            subtitle: I18n.t("建议链路与端侧模型")
        },
        {
            icon: "memory",
            color: "#8f7bff",
            title: I18n.t("本地 AI"),
            subtitle: I18n.t("等待时间与后台暂停")
        },
        {
            icon: "wifi",
            color: "#35a9ff",
            title: I18n.t("网络与接入"),
            subtitle: I18n.t("WiFi 与配对状态（在设置里修改）")
        },
        {
            icon: "info",
            color: "#4c9dff",
            title: I18n.t("来源说明"),
            subtitle: I18n.t("建议从哪来、忽略规则")
        }
    ]
    readonly property var cardTitles: [I18n.t("运行状态"), I18n.t("本地 AI"), I18n.t("网络与接入"), I18n.t("来源说明")]

    // 详情层的 SettingsGroup 在 0 宽会触发 polish loop；宽度够了再创建。
    readonly property bool contentReady: open && width >= 240

    onOpenChanged: {
        if (open) {
            slidingOut = false
        } else if (width > 1) {
            // 只有确实滑出去过才需要补滑出动画；宽度异常时直接收掉，不要卡在可见态。
            slidingOut = true
        }
    }
    Timer {
        id: slideOutTimer
        interval: pageRoot.slideMs + 40
        onTriggered: pageRoot.slidingOut = false
    }
    Connections {
        target: pageRoot
        function onSlidingOutChanged() {
            if (pageRoot.slidingOut) slideOutTimer.restart()
        }
    }

    // ------------------------------------------------------ 单层面：整页滑入 / 滑出
    Rectangle {
        id: surface
        objectName: "adviceSettingsSurface"
        width: pageRoot.width
        height: pageRoot.height
        radius: Theme.shapeLarge
        color: Theme.surface
        border.color: Theme.outlineVariant
        border.width: 1
        // 可见性只由 open / 滑出状态决定，不从 x 反推。
        visible: pageRoot.open || pageRoot.slidingOut
        x: pageRoot.open ? 0 : pageRoot.width
        Behavior on x {
            NumberAnimation { duration: pageRoot.slideMs; easing.type: Easing.OutCubic }
        }
        clip: true

        Item {
            id: contentHost
            anchors.fill: parent
            anchors.margins: Theme.gap
            clip: true

            // ---------------------------------------- 二级：分类列表
            // 列表层固定归位、不参与切换动画：详情层整页从右侧滑入盖住它，
            // 与设置二级页（RightSlidePage）、关于本机、开发者选项同一套观感。
            Item {
                id: listView
                objectName: "adviceSettingsListView"
                anchors.fill: parent
                enabled: pageRoot.pickedSection < 0

                ColumnLayout {
                    anchors.fill: parent
                    spacing: Theme.gap

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.gap / 2
                        // 返回键固定在最左，与关于本机、致谢、用户与权限等页面同一侧。
                        IconButton {
                            objectName: "adviceSettingsBack"
                            iconName: "arrow_back"
                            label: I18n.t("返回设置")
                            onClicked: pageRoot.closeRequested()
                        }
                        CarText {
                            Layout.fillWidth: true
                            heading: true
                            elide: Text.ElideRight
                            text: I18n.t("智能建议与模型")
                        }
                    }

                    Flickable {
                        id: cardScroll
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        contentWidth: width
                        contentHeight: cardGrid.implicitHeight
                        boundsBehavior: Flickable.StopAtBounds
                        flickableDirection: Flickable.VerticalFlick
                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                        GridLayout {
                            id: cardGrid
                            width: cardScroll.width
                            // 与设置主页同一套断点：一栏两列，窄了退成一列。
                            columns: cardScroll.width >= 520 * pageRoot.uiScale ? 2 : 1
                            columnSpacing: Theme.gap
                            rowSpacing: Theme.gap

                            Repeater {
                                model: pageRoot.cards
                                delegate: Rectangle {
                                    id: card
                                    required property var modelData
                                    required property int index
                                    objectName: "adviceSettingsCard" + index
                                    Layout.fillWidth: true
                                    // 与「设置」主页分类卡同一套尺寸/间距/字号：
                                    // docs/devdocs/30-settings-redesign 的
                                    // Material Round 图标 + 132dp 卡高。
                                    Layout.preferredHeight: 132 * Theme.scaleFactor
                                    radius: Theme.shapeLarge
                                    color: cardMouse.containsMouse ? Theme.surfaceContainerHigh : Theme.surfaceContainer
                                    border.width: 1
                                    border.color: cardMouse.containsMouse ? Theme.accent : Theme.outlineVariant

                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.margins: Theme.gap
                                        spacing: Theme.gap

                                        // 圆形底座 + 压暗底色 + 提亮描边，与设置主页一致。
                                        Rectangle {
                                            Layout.preferredWidth: 48 * Theme.scaleFactor
                                            Layout.preferredHeight: width
                                            radius: width / 2
                                            color: Qt.darker(card.modelData.color, 2.1)
                                            border.color: Qt.lighter(card.modelData.color, 1.15)
                                            MaterialIcon {
                                                anchors.centerIn: parent
                                                width: 25 * Theme.scaleFactor
                                                height: width
                                                name: card.modelData.icon
                                                light: true
                                            }
                                        }
                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: 4
                                            CarText {
                                                Layout.fillWidth: true
                                                text: card.modelData.title
                                                fontPixelSize: Theme.fontStrong
                                                color: Theme.foreground
                                                elide: Text.ElideRight
                                                maximumLineCount: 1
                                            }
                                            CarText {
                                                Layout.fillWidth: true
                                                text: card.modelData.subtitle
                                                fontPixelSize: Theme.fontCaption
                                                color: Theme.outline
                                                wrapMode: Text.WordWrap
                                                maximumLineCount: 2
                                                elide: Text.ElideRight
                                            }
                                        }
                                        MaterialIcon {
                                            Layout.preferredWidth: Theme.icon
                                            Layout.preferredHeight: Theme.icon
                                            name: "chevron_right"
                                            light: true
                                        }
                                    }

                                    MouseArea {
                                        id: cardMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        onClicked: {
                                            console.log("ADVICE_CARD_CLICK index=" + card.index)
                                            pageRoot.pickedSection = card.index
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // ---------------------------------------- 三级：分类详情
            Item {
                id: detailView
                objectName: "adviceSettingsDetailView"
                // 显式尺寸 + x 绑定。不要用 anchors.fill：锚点会把 x 一起锁到 0，
                // 滑入动画只剩"瞬间出现"（实测动画中途采样 x 恒为 0）。
                width: parent.width
                height: parent.height
                y: 0
                // 整页从右侧滑入 / 滑出（240ms OutCubic），与设置二级页同一套观感。
                // 不用 opacity 判定可见性：滑到位就盖住列表，滑出去被外层 clip 裁掉，
                // 动画每一帧都真的在画。
                x: pageRoot.pickedSection >= 0 ? 0 : width
                enabled: pageRoot.pickedSection >= 0
                Behavior on x {
                    NumberAnimation { duration: pageRoot.slideMs; easing.type: Easing.OutCubic }
                }
                // 不透明底色：滑入过程中不能让下面的列表透出来。
                Rectangle {
                    anchors.fill: parent
                    color: Theme.surface
                }

                ColumnLayout {
                    anchors.fill: parent
                    spacing: Theme.gap

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.gap / 2
                        IconButton {
                            objectName: "adviceSettingsDetailBack"
                            iconName: "arrow_back"
                            label: I18n.t("返回分类")
                            onClicked: pageRoot.pickedSection = -1
                        }
                        CarText {
                            objectName: "adviceSettingsDetailTitle"
                            Layout.fillWidth: true
                            heading: true
                            elide: Text.ElideRight
                            text: (pageRoot.pickedSection >= 0 && pageRoot.pickedSection < pageRoot.cardTitles.length)
                                  ? pageRoot.cardTitles[pageRoot.pickedSection] : ""
                        }
                    }

                    Flickable {
                        id: detailScroll
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        contentWidth: width
                        contentHeight: detailContent.implicitHeight
                        boundsBehavior: Flickable.StopAtBounds
                        flickableDirection: Flickable.VerticalFlick
                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                        Item {
                            id: detailContent
                            width: detailScroll.width
                            implicitHeight: detailLoader.item ? detailLoader.item.implicitHeight : 0
                            Loader {
                                id: detailLoader
                                width: parent.width
                                active: pageRoot.contentReady && pageRoot.detailOpenedOnce
                                sourceComponent: Component {
                                    AdviceSettingsDetail {
                                        width: detailLoader.width
                                        uiScale: pageRoot.uiScale
                                        section: Math.max(0, pageRoot.pickedSection)
                                        onKeyboardRequested: pageRoot.keyboardRequested()
                                        onNotifyRequested: function(title, message, important) {
                                            pageRoot.notifyRequested(title, message, important)
                                        }
                                        onPanelAnimationPicked: function(style) {
                                            pageRoot.panelAnimationPicked(style)
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
