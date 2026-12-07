import QtQuick

// 第 1 步：欢迎 + 语言。
// 语言写全局 uiLanguage：OOBE 与桌面同时切换，避免进桌面后“变脸”。
Item {
    id: step
    property var wizard
    property string primaryLabel: I18n.t("开始")
    property bool primaryEnabled: true
    property bool canGoBack: false

    signal primaryAction()
    onPrimaryAction: wizard.goTo(1)

    Column {
        width: parent.width
        spacing: Theme.space5

        CarText {
            width: parent.width
            text: I18n.t("开始使用")
            hero: true
            color: Theme.foreground
            wrapMode: Text.WordWrap
        }
        CarText {
            width: parent.width
            text: I18n.t("这台终端还没有管理员。接下来四步，设置 PIN、保存恢复码，就完成了。")
            subdued: true
            wrapMode: Text.WordWrap
        }

        // 语言切换：两个并列的选项胶囊（选中态同时靠底色和描边表达）。
        Row {
            spacing: Theme.space2
            Repeater {
                model: [{ id: "zh", label: "中文" }, { id: "en", label: "English" }]
                delegate: Rectangle {
                    id: langChip
                    required property var modelData
                    readonly property bool picked: systemTools.uiLanguage === langChip.modelData.id
                    width: 148 * Theme.scaleFactor
                    height: Theme.hit
                    radius: Theme.shapeFull
                    color: langChip.picked ? Theme.primary : "transparent"
                    border.width: 1
                    border.color: langChip.picked ? Theme.primary : Theme.outline
                    CarText {
                        anchors.centerIn: parent
                        text: langChip.modelData.label
                        color: langChip.picked ? Theme.primaryInk : Theme.foreground
                        fontPixelSize: Theme.fontState
                    }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: systemTools.setUiLanguage(langChip.modelData.id)
                    }
                }
            }
        }
    }
}
