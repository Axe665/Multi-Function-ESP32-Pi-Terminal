import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 设置分类页的卡片列表：两列、132 高、48 彩底圆图标。
//
// 子页不在这里——由 Main 里的共享子页面板承载，好让面板整屏覆盖设置详情页，
// 页头只有一份。如果在卡片列表内部再放一层 RightSlidePage，它会连同父页的
// 返回键一起显示，变成两个返回键。
Item {
    id: root

    // [{icon, color, title, desc}]
    property var cards: []
    // 当前打开的子页下标；-1 = 停在卡片列表。
    property int current: -1

    // 请求打开第 index 张卡对应的子页，由宿主接住。
    signal pageRequested(int index)

    function backToCards() {
        current = -1
    }

    GridLayout {
        anchors.fill: parent
        columns: 2
        rowSpacing: Theme.gap
        columnSpacing: Theme.gap
        visible: root.cards.length > 0

        Repeater {
            model: root.cards
            delegate: Rectangle {
                id: subCard
                required property var modelData
                required property int index
                Layout.fillWidth: true
                Layout.preferredHeight: 132 * Theme.scaleFactor
                radius: Theme.shapeLarge
                color: subCardMouse.containsMouse ? Theme.surfaceContainerHigh : Theme.surfaceContainer
                border.width: 1
                border.color: subCardMouse.containsMouse ? Theme.accent : Theme.outlineVariant

                RowLayout {
                    anchors.fill: parent
                    anchors.margins: Theme.gap
                    spacing: Theme.gap
                    Rectangle {
                        Layout.preferredWidth: 48 * Theme.scaleFactor
                        Layout.preferredHeight: width
                        radius: width / 2
                        color: Qt.darker(subCard.modelData.color, 2.1)
                        border.color: Qt.lighter(subCard.modelData.color, 1.15)
                        MaterialIcon {
                            anchors.centerIn: parent
                            width: 25 * Theme.scaleFactor; height: width
                            name: subCard.modelData.icon; light: true
                        }
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4
                        CarText {
                            Layout.fillWidth: true
                            text: subCard.modelData.title
                            fontPixelSize: Theme.fontStrong
                            color: Theme.foreground
                            elide: Text.ElideRight
                        }
                        CarText {
                            Layout.fillWidth: true
                            text: subCard.modelData.desc
                            fontPixelSize: Theme.fontCaption
                            color: Theme.outline
                            wrapMode: Text.WordWrap
                            maximumLineCount: 2
                            elide: Text.ElideRight
                        }
                    }
                    MaterialIcon { Layout.preferredWidth: Theme.icon; Layout.preferredHeight: Theme.icon; name: "chevron_right"; light: true }
                }

                MouseArea {
                    id: subCardMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    onClicked: {
                        root.current = subCard.index
                        root.pageRequested(subCard.index)
                    }
                }
            }
        }
    }
}
