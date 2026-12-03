import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「显示」分类（设置左栏第 2 项）——按 docs/design/settings-design-system.md 重做。
//
// 结构：
// - 只剩一个分段「缩放」（界面比例 + 大字号）；壁纸/语言已移到「个性化」，声音独立成分类。；
// - 原来整屏模态的 opacityDialog（Main.qml）取消，两个不透明度滑块直接落在
//   「壁纸」段的第二个分组里，拖一下就能看到主页卡片与模块窗口的变化；
// - 「恢复默认」这类不可逆操作不弹窗，就地展开「确认 / 取消」（SettingsRow 行内确认）；
//
// 与宿主的接口（全部可选，不传也能单独用）：
// - hostWindow：若传进来的窗口带 openWallpaperPicker()，就复用它已有的
//   wallpaperPicker 对话框；没带则用本页自带的简易选择器（同样落到
//   systemTools.setFileWallpaper，功能等价）。
// - active / uiScale：沿用旧内联实现的同名属性，接入点写法不用改。
SettingsSegmented {
    id: page
    objectName: "displaySettingsPage"

    property bool active: true
    property var hostWindow: null
    property real uiScale: 1

    // 行内二次确认：同一时刻最多展开一条，避免两条确认叠在一起。
    property bool confirmingWallpaperReset: false
    property bool confirmingOpacityReset: false

    readonly property bool hasWallpaper: systemTools.wallpaper.toString() !== ""

    // 分组里只显示文件名：完整路径在 800 宽的内容区放不下，也没人需要看。
    readonly property string wallpaperName: {
        const url = systemTools.wallpaper.toString()
        if (url === "")
            return I18n.t("默认背景")
        const parts = url.split("/")
        const name = parts.length > 0 ? parts[parts.length - 1] : ""
        if (name === "")
            return url
        try {
            return decodeURIComponent(name)
        } catch (error) {
            return name
        }
    }

    // 自带选择器当前的相对目录（与 Main.qml 的 wallpaperFolder 同语义）。
    property string wallpaperFolder: ""
    readonly property string wallpaperFolderLabel:
        wallpaperFolder === "" ? systemTools.filesRoot
                               : systemTools.filesRoot + "/" + wallpaperFolder

    function requestWallpaperPicker() {
        if (hostWindow && typeof hostWindow.openWallpaperPicker === "function") {
            hostWindow.openWallpaperPicker()
            return
        }
        fallbackPicker.open()
    }

    // 自带选择器里点一项：目录就进去，图片就设为壁纸。
    // 判断与 Main.qml 的 activateWallpaperEntry 一致，只是不依赖宿主 id。
    function activateWallpaperEntry(entry) {
        if (!entry)
            return
        const relative = (wallpaperFolder ? wallpaperFolder + "/" : "") + entry.name
        if (entry.directory) {
            wallpaperFolder = relative
        } else if (systemTools.setFileWallpaper(relative)) {
            fallbackPicker.close()
        }
    }

    // 只在选择器打开时才读目录：files() 是同步磁盘调用，常驻会拖慢设置页创建。
    function wallpaperEntries() {
        if (!fallbackPicker.opened)
            return []
        const rows = systemTools.files(wallpaperFolder)
        const imagePattern = /\.(png|jpe?g|webp|bmp|gif)$/i
        const result = []
        for (let i = 0; i < rows.length; ++i) {
            if (rows[i].directory || imagePattern.test(rows[i].name))
                result.push(rows[i])
        }
        result.sort(function(a, b) {
            if (a.directory !== b.directory)
                return a.directory ? -1 : 1
            return a.name.localeCompare(b.name)
        })
        return result
    }

    segments: [
        { key: "scale", title: I18n.t("界面比例"), icon: "zoom_in",   component: scaleSegment },
        { key: "text",  title: I18n.t("大字号"),   icon: "format_size", component: textSegment }
    ]


    // ------------------------------------------------------------ 设置页导航外观
    // 三行互斥选择，都写回 SettingsPage 的同名属性（它会自己持久化）。
    // 通过 hostWindow.settingsPageView 拿到设置页实例；测试/预览里可能没有宿主，此时置灰。
    readonly property var settingsShell:
        (page.hostWindow && page.hostWindow.settingsShellRef)
        ? page.hostWindow.settingsShellRef : null
    // 列表模式下没有左栏 → 「左栏默认」置灰。「列表项大小」始终可改（默认小）。
    readonly property bool shellPaneAvailable: settingsShell !== null && settingsShell.layoutMode !== "list"






    // ------------------------------------------------------------ 复用件

    // 一排胶囊选项（界面比例、语言）：整行铺开，不挤进 SettingsRow 的右侧槽。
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

    // 不透明度滑块：标题 + 百分比一行，下面通栏滑块。
    // 滑块没有塞进 SettingsRow 的右侧槽，因为规范把右侧槽限制在半宽以内，
    // 半宽拖起来精度不够；这里改成整行滑块，标题仍与其它行同一水平线。
    component OpacitySlider: Item {
        id: block
        property string title: ""
        // 滑块自己的 objectName：GUI 审计按这个找控件。
        property string sliderName: ""
        property real modelValue: 0.65
        signal movedTo(real value)

        width: parent ? parent.width : 0
        height: head.height + slider.height + Theme.gap / 2

        Item {
            id: head
            width: parent.width
            height: 32

            CarText {
                anchors.left: parent.left
                anchors.leftMargin: Theme.gap
                anchors.right: percentLabel.left
                anchors.rightMargin: Theme.gap
                anchors.verticalCenter: parent.verticalCenter
                maximumLineCount: 1
                elide: Text.ElideRight
                text: block.title
            }
            CarText {
                id: percentLabel
                anchors.right: parent.right
                anchors.rightMargin: Theme.gap
                anchors.verticalCenter: parent.verticalCenter
                fontPixelSize: Theme.fontState
                text: Math.round(block.modelValue * 100) + "%"
            }
        }

        Slider {
            id: slider
            objectName: block.sliderName
            // 左右各留 20：M3 滑块把手半径约 10，贴边会把把手压在卡片圆角上。
            x: 20
            y: head.height
            width: Math.max(0, block.width - 40)
            height: Theme.hit
            from: 0
            to: 1
            stepSize: 0.05
            value: block.modelValue
            Accessible.name: block.title
            onMoved: block.movedTo(value)
        }
    }

    // ------------------------------------------------------------ 宿主没接选择器时的兜底
    Popup {
        id: fallbackPicker
        objectName: "displayWallpaperPicker"
        parent: Overlay.overlay
        modal: true
        dim: true
        closePolicy: Popup.CloseOnEscape
        padding: Theme.gap
        width: Math.min(600 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 2)
        height: Math.min(520 * Theme.scaleFactor, (parent ? parent.height : 600) - Theme.gap * 2)
        x: parent ? (parent.width - width) / 2 : 0
        y: parent ? (parent.height - height) / 2 : 0
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: Theme.outline
            border.width: 1
        }

        contentItem: ColumnLayout {
            spacing: Theme.gap / 2

            CarText {
                Layout.fillWidth: true
                text: I18n.t("选择桌面壁纸")
                fontPixelSize: Theme.fontGroup
                font.weight: Font.DemiBold
            }
            CarText {
                Layout.fillWidth: true
                fontPixelSize: Theme.fontGroup
                subdued: true
                maximumLineCount: 1
                elide: Text.ElideMiddle
                text: page.wallpaperFolderLabel
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                IconButton {
                    onClicked: page.wallpaperFolder = ""
                    label: I18n.t("主目录")
                    iconName: "s_check"
                }
                IconButton {
                    enabled: page.wallpaperFolder !== ""
                    onClicked: page.wallpaperFolder =
                        page.wallpaperFolder.substring(0, Math.max(0, page.wallpaperFolder.lastIndexOf("/")))
                    label: I18n.t("上一级")
                    iconName: "s_check"
                }
                Item { Layout.fillWidth: true }
            }

            ListView {
                id: pickerList
                objectName: "displayWallpaperFileList"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: page.wallpaperEntries()

                delegate: Item {
                    required property var modelData
                    width: pickerList.width
                    height: Math.max(Theme.hit, 56 * Theme.scaleFactor)

                    Rectangle {
                        anchors.fill: parent
                        anchors.margins: 2
                        radius: Theme.shapeMedium
                        color: pickMouse.containsMouse ? Theme.surfaceContainerHigh : "transparent"
                    }
                    MaterialIcon {
                        id: entryIcon
                        anchors.left: parent.left
                        anchors.leftMargin: Theme.gap
                        anchors.verticalCenter: parent.verticalCenter
                        width: 20 * Theme.scaleFactor
                        height: width
                        name: modelData.directory ? "s_folder" : "s_image"
                        tint: Theme.onSurfaceVariant
                    }
                    CarText {
                        anchors.left: entryIcon.right
                        anchors.leftMargin: Theme.gap
                        anchors.right: parent.right
                        anchors.rightMargin: Theme.gap
                        anchors.verticalCenter: parent.verticalCenter
                        maximumLineCount: 1
                        elide: Text.ElideMiddle
                        text: modelData.name
                    }
                    MouseArea {
                        id: pickMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: page.activateWallpaperEntry(modelData)
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Item { Layout.fillWidth: true }
                IconButton {
                    onClicked: fallbackPicker.close()
                    label: I18n.t("取消")
                    iconName: "s_close"
                }
            }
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
