import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 智能建议助手的二级页：只做导航。
// 排列与交互照抄「设置」应用的主页——分类卡片网格，点一张从右侧滑进分类页；
// 具体开关与诊断都在三级页（AdviceSettingsDetail），这里不放任何设置项。
ColumnLayout {
    id: root
    objectName: "adviceSettings"

    property real uiScale: 1
    signal keyboardRequested()
    // 子页面不能直接调 Main.qml 的 notify()（不是 context property）。
    signal notifyRequested(string title, string message, bool important)
    // 卡片被点中：交给页面开三级页。
    signal cardActivated(int index)

    spacing: Theme.gap

    // 分类与设置主页同一套写法：图标 + 颜色 + 标题 + 副标题。
    // 颜色取自应用卡片已有的那组 accentColor，不新造色。
    readonly property var cards: [
        { icon: "developer_board", color: "#5ec9a0",
          title: I18n.t("运行状态"), subtitle: I18n.t("建议链路与端侧模型") },
        { icon: "memory", color: "#8f7bff",
          title: I18n.t("本地 AI"), subtitle: I18n.t("等待时间与后台暂停") },
        { icon: "wifi", color: "#35a9ff",
          title: I18n.t("网络与接入"), subtitle: I18n.t("WiFi 与配对状态（在设置里修改）") },
        { icon: "info", color: "#4c9dff",
          title: I18n.t("来源说明"), subtitle: I18n.t("建议从哪来、忽略规则") }
    ]

    // 设置层视口不高（目标屏约 300dp）：一栏两列，矮屏退成一列。
    readonly property int columns: root.width >= 520 * root.uiScale ? 2 : 1

    GridLayout {
        Layout.fillWidth: true
        columns: root.columns
        columnSpacing: Theme.gap
        rowSpacing: Theme.gap

        Repeater {
            model: root.cards
            delegate: Rectangle {
                id: card
                required property var modelData
                required property int index
                Layout.fillWidth: true
                Layout.preferredHeight: 84 * root.uiScale
                radius: Theme.shapeLarge
                color: cardMouse.containsMouse ? Theme.surfaceContainerHigh : Theme.surface
                border.width: 1
                border.color: cardMouse.containsMouse ? Theme.accent : Theme.outlineVariant

                RowLayout {
                    anchors.fill: parent
                    anchors.margins: Theme.gap
                    spacing: Theme.gap

                    Rectangle {
                        Layout.preferredWidth: 44 * root.uiScale
                        Layout.preferredHeight: Layout.preferredWidth
                        radius: width / 2
                        color: Qt.darker(card.modelData.color, 2.1)
                        border.color: Qt.lighter(card.modelData.color, 1.15)
                        MaterialIcon {
                            anchors.centerIn: parent
                            width: 23 * root.uiScale
                            height: width
                            name: card.modelData.icon
                            light: true
                        }
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2 * Theme.scaleFactor
                        CarText {
                            Layout.fillWidth: true
                            fontPixelSize: Theme.fontStrong
                            elide: Text.ElideRight
                            maximumLineCount: 1
                            text: card.modelData.title
                        }
                        CarText {
                            Layout.fillWidth: true
                            fontPixelSize: Theme.fontCaption
                            color: Theme.outline
                            elide: Text.ElideRight
                            maximumLineCount: 1
                            text: card.modelData.subtitle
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
                    onClicked: root.cardActivated(card.index)
                }
            }
        }
    }

    Item { Layout.fillWidth: true; Layout.fillHeight: true }
}
