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
        { key: "scale", title: I18n.t("界面比例"), icon: "zoom_in",     component: scaleSegment },
        { key: "text",  title: I18n.t("大字号"),   icon: "format_size", component: textSegment },
        // 语言从「个性化」移来：它影响的是界面排版与字形，与显示更近。
        { key: "lang",  title: I18n.t("语言"),     icon: "s_language",  component: languageSegment }
    ]

    // ------------------------------------------------------------ 缩放
    Component {
        id: scaleSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("界面比例")
                iconName: "s_display_settings"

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
                iconName: "s_type"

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

    // ------------------------------------------------------------ 语言（原「个性化 → 语言」）
    Component {
        id: languageSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("语言 / Language")
                iconName: "s_language"

                ChoiceRow {
                    CarButton {
                        objectName: "chineseChoose"
                        text: I18n.t("简体中文")
                        checked: systemTools.uiLanguage === "zh"
                        compact: true
                        onClicked: systemTools.setUiLanguage("zh")
                    }
                    CarButton {
                        objectName: "englishChoose"
                        text: "English"
                        checked: systemTools.uiLanguage === "en"
                        compact: true
                        onClicked: systemTools.setUiLanguage("en")
                    }
                }
            }
        }
    }
}
