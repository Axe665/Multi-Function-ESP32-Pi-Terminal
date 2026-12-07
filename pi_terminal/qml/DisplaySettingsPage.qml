import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「显示」分类（设置左栏第 2 项）——按 docs/design/settings-design-system.md 重做。
//
// 结构：只剩两个分段「界面比例」「大字号」。壁纸/不透明度、语言/声音都已搬到
// 「个性化」与「声音」两个分类，本页不再承担壁纸选择与整页透明度。
//
// 接入点：Main.qml 的 SettingsPage.pageComponents 第 2 项（索引 1），传 hostWindow。
// 返回键、页内标题、外层滚动都由设置页外壳负责，本页不自带。
SettingsSegmented {
    id: page
    objectName: "displaySettingsPage"

    // 下面两个属性沿用旧内联实现的同名属性，接入点写法不用改（外壳按 currentIndex
    // 装载，用不到它们，但删掉会让外部赋值报 non-existent）。
    property bool active: true
    property var hostWindow: null
    property real uiScale: 1

    segments: [
        { key: "scale", title: I18n.t("界面比例"), icon: "zoom_in",   component: scaleSegment },
        { key: "text",  title: I18n.t("大字号"),   icon: "format_size", component: textSegment }
    ]

    // ------------------------------------------------------------ 复用件

    // 一排胶囊选项（界面比例）：整行铺开，不挤进 SettingsRow 的右侧槽。
    component ChoiceRow: Item {
        id: choiceRow
        default property alias content: flow.data

        width: parent ? parent.width : 0
        height: flow.implicitHeight + Theme.gap

        Flow {
            id: flow
            x: Theme.gap
            y: Theme.gap / 2
            width: Math.max(0, choiceRow.width - Theme.gap * 2)
            spacing: Theme.gap / 2
        }
    }

    // ------------------------------------------------------------ 缩放
    Component {
        id: scaleSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("界面比例")

                // 三档是互斥选择，用一排胶囊按钮而不是三段内容，少一次翻页。
                ChoiceRow {
                    CarButton {
                        objectName: "interfaceScaleStandard"
                        text: I18n.t("标准")
                        checked: Math.abs(systemTools.interfaceScale - 1) < 0.001
                        compact: true
                        onClicked: systemTools.setInterfaceScale(1)
                    }
                    CarButton {
                        objectName: "interfaceScaleLarge"
                        text: I18n.t("大字")
                        checked: Math.abs(systemTools.interfaceScale - 1.25) < 0.001
                        compact: true
                        onClicked: systemTools.setInterfaceScale(1.25)
                    }
                    CarButton {
                        objectName: "interfaceScaleLarger"
                        text: I18n.t("更大")
                        checked: Math.abs(systemTools.interfaceScale - 1.5) < 0.001
                        compact: true
                        onClicked: systemTools.setInterfaceScale(1.5)
                    }
                }
            }
            SettingsHint {
                text: I18n.t("影响全局字号与控件尺寸")
            }
        }
    }

    // ------------------------------------------------------------ 大字号
    Component {
        id: textSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("大字号")

                SettingsRow {
                    title: I18n.t("大字号")
                    valueColor: systemTools.largeText ? Theme.foreground : Theme.onSurfaceVariant
                    Switch {
                        objectName: "largeTextSwitch"
                        checked: systemTools.largeText
                        Accessible.name: I18n.t("大字号")
                        onToggled: systemTools.setLargeText(checked)
                    }
                }
            }

            SettingsHint {
                text: I18n.t("在界面比例之上再放大一档")
            }
        }
    }
}
