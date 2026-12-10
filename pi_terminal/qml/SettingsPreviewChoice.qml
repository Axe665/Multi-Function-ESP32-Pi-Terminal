import QtQuick
import QtQuick.Layouts

// 带示意图的单选组：每个选项上面画一张缩略示意，下面一个圆点 + 名称。
// 示意图是用方块拼的，不是截图 —— 只表达「布局长什么样」，不涉及任何具体内容。
//
// options: [{ key:"split", label:"左右分栏", kind:"split" }, …]
//   kind 决定画哪种示意：
//     split       左侧窄栏 + 右侧内容行（左右分栏）
//     list        一列通栏行（列表模式）
//     card        两列小卡片、每行两块（分类导航的卡片模式）
//     pane-text   侧栏展开、每项有文字
//     pane-icons  侧栏只留图标
// 选中项：缩略图描边用 accent，圆点变实心。
Item {
    id: root
    property var options: []
    property string currentKey: ""
    property int previewWidth: 168
    property int previewHeight: 112
    signal picked(string key)

    implicitHeight: previewHeight + 40
    implicitWidth: content.implicitWidth
    // 不可用时整组淡出（子项的 enabled 由父级继承，点击自然失效）
    opacity: enabled ? 1 : 0.38

    Row {
        id: content
        anchors.horizontalCenter: parent.horizontalCenter
        spacing: Theme.gap * 1.5

        Repeater {
            model: root.options
            delegate: Column {
                required property var modelData
                spacing: Theme.gap * 0.75

                readonly property bool picked: root.currentKey === modelData.key

                // ---- 缩略示意 ----
                Rectangle {
                    width: root.previewWidth
                    height: root.previewHeight
                    radius: Theme.shapeMedium
                    color: Theme.surfaceContainerLow !== undefined
                           ? Theme.surfaceContainerLow : Theme.surface
                    border.width: picked ? 2 : 1
                    border.color: picked ? Theme.accent : Theme.outlineVariant
                    clip: true

                    // 左右分栏：左侧一条竖栏，右侧三行内容
                    Item {
                        visible: modelData.kind === "split"
                        anchors.fill: parent
                        anchors.margins: Theme.gap / 2

                        Rectangle {
                            id: splitRail
                            width: parent.width * 0.3
                            height: parent.height
                            radius: 4
                            color: Theme.surfaceContainerHigh
                        }
                        Column {
                            anchors.left: splitRail.right
                            anchors.leftMargin: 6
                            anchors.right: parent.right
                            spacing: 6
                            Repeater {
                                model: 3
                                delegate: Rectangle {
                                    width: parent.width
                                    height: 10
                                    radius: 3
                                    color: Theme.outlineVariant
                                }
                            }
                        }
                    }

                    // 列表模式：一列通栏行
                    Item {
                        visible: modelData.kind === "list"
                        anchors.fill: parent
                        anchors.margins: Theme.gap / 2

                        Column {
                            anchors.fill: parent
                            spacing: 6
                            Repeater {
                                model: 4
                                delegate: Rectangle {
                                    width: parent.width
                                    height: 16
                                    radius: 4
                                    color: Theme.surfaceContainerHigh
                                    Row {
                                        anchors.verticalCenter: parent.verticalCenter
                                        x: 8
                                        spacing: 6
                                        Rectangle {
                                            width: 8; height: 8; radius: 2
                                            color: Theme.outlineVariant
                                        }
                                        Rectangle {
                                            width: 28; height: 6; radius: 2
                                            color: Theme.outlineVariant
                                        }
                                    }
                                }
                            }
                        }
                    }

                    // 侧栏展开：宽栏 + 每项图标与短条
                    Item {
                        visible: modelData.kind === "pane-text"
                        anchors.fill: parent
                        anchors.margins: Theme.gap / 2

                        Rectangle {
                            width: parent.width * 0.44
                            height: parent.height
                            radius: 4
                            color: Theme.surfaceContainerHigh

                            Column {
                                anchors.centerIn: parent
                                spacing: 8
                                Repeater {
                                    model: 4
                                    delegate: Row {
                                        spacing: 5
                                        Rectangle {
                                            width: 8; height: 8; radius: 2
                                            color: Theme.outlineVariant
                                        }
                                        Rectangle {
                                            width: 26; height: 6; radius: 2
                                            color: Theme.outlineVariant
                                        }
                                    }
                                }
                            }
                        }
                        Column {
                            anchors.left: parent.left
                            anchors.leftMargin: parent.width * 0.44 + 8
                            anchors.right: parent.right
                            spacing: 6
                            Repeater {
                                model: 3
                                delegate: Rectangle {
                                    width: parent.width
                                    height: 10
                                    radius: 3
                                    color: Theme.outlineVariant
                                }
                            }
                        }
                    }

                    // 侧栏仅图标：窄栏 + 只有图标点
                    Item {
                        visible: modelData.kind === "pane-icons"
                        anchors.fill: parent
                        anchors.margins: Theme.gap / 2

                        Rectangle {
                            width: parent.width * 0.2
                            height: parent.height
                            radius: 4
                            color: Theme.surfaceContainerHigh

                            Column {
                                anchors.centerIn: parent
                                spacing: 8
                                Repeater {
                                    model: 4
                                    delegate: Rectangle {
                                        width: 8; height: 8; radius: 2
                                        color: Theme.outlineVariant
                                    }
                                }
                            }
                        }
                        Column {
                            anchors.left: parent.left
                            anchors.leftMargin: parent.width * 0.2 + 8
                            anchors.right: parent.right
                            spacing: 6
                            Repeater {
                                model: 3
                                delegate: Rectangle {
                                    width: parent.width
                                    height: 10
                                    radius: 3
                                    color: Theme.outlineVariant
                                }
                            }
                        }
                    }

                    // 卡片：两列小卡片，每行两块（分类导航的第三种布局）
                    Item {
                        visible: modelData.kind === "card"
                        anchors.fill: parent
                        anchors.margins: Theme.gap / 2

                        Grid {
                            anchors.fill: parent
                            columns: 2
                            columnSpacing: 6
                            rowSpacing: 6

                            Repeater {
                                model: 6
                                delegate: Rectangle {
                                    width: (parent.width - 6) / 2
                                    height: (parent.height - 12) / 3
                                    radius: 4
                                    color: Theme.surfaceContainerHigh

                                    Row {
                                        anchors.centerIn: parent
                                        spacing: 4
                                        Rectangle {
                                            width: 6; height: 6; radius: 1
                                            color: Theme.outlineVariant
                                        }
                                        Rectangle {
                                            width: 16; height: 5; radius: 1
                                            color: Theme.outlineVariant
                                        }
                                    }
                                }
                            }
                        }
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.picked(modelData.key)
                    }
                }

                // ---- 圆点 + 名称 ----
                Row {
                    anchors.horizontalCenter: parent.horizontalCenter
                    spacing: Theme.gap / 2

                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        width: 20
                        height: 20
                        radius: width / 2
                        color: "transparent"
                        border.width: 2
                        border.color: picked ? Theme.accent : Theme.outline

                        Rectangle {
                            anchors.centerIn: parent
                            width: 10
                            height: 10
                            radius: width / 2
                            color: Theme.accent
                            visible: picked
                        }
                    }
                    CarText {
                        anchors.verticalCenter: parent.verticalCenter
                        text: modelData.label
                        color: picked ? Theme.foreground : Theme.onSurfaceVariant
                    }
                }
            }
        }
    }
}
