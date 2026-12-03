import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「个性化」设置页：外观类的三块内容，原先散在「显示」分类里。
//
// 三段：
//   1. 导航 —— 设置页自己的布局（左右分栏 / 全屏列表）、左栏默认形态、列表项大小
//   2. 字体与缩放 —— 界面比例三档 + 大字号开关
//   3. 壁纸与不透明度 —— 桌面壁纸、两个不透明度滑块
//
// 结构与其他分类页一致：页面把 segments / currentIndex / segmentActivated 交给
// SettingsPage 顶栏渲染按钮，本页只按 currentIndex 装载内容。
Item {
    id: page
    objectName: "personalizationSettingsPage"

    property var hostWindow: null
    property bool active: true
    property real uiScale: 1

    // 指针表盘配色：auto / light / dark。状态与持久化都还在 Main（time/clock-face），
    // 本页只负责画出选项并把选择回传，不另存副本。
    property string clockFace: "auto"
    signal clockFaceRequested(string mode)

    // 壁纸重置的二次确认（从「显示」分类沿用过来的状态）
    property bool confirmingWallpaperReset: false
    property bool confirmingOpacityReset: false
    // 壁纸状态：从「显示」页搬过来后这两个属性没跟着搬，`page.wallpaperName`
    // 一直是未定义，壁纸名与「恢复默认」的可用性都不对。
    readonly property bool hasWallpaper: systemTools.wallpaper.toString() !== ""
    readonly property string wallpaperName: {
        const url = systemTools.wallpaper.toString()
        if (url === "")
            return I18n.t("默认")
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

    signal keyboardRequested()
    signal keyboardDismissed()
    // 本页没有自己的壁纸选择器：优先借宿主那个已有的 wallpaperPicker。
    // 页面从「显示」分类搬过来时只搬了按钮，这个入口函数漏了，
    // 「选择壁纸」的 onClicked 调一个不存在的名字，点下去既没反应也不报错。
    signal wallpaperPickerRequested()
    function requestWallpaperPicker() {
        if (hostWindow && typeof hostWindow.openWallpaperPicker === "function") {
            hostWindow.openWallpaperPicker()
            return
        }
        wallpaperPickerRequested()
    }

    // 桌宠彩蛋入口：旧「个性化」卡片（SettingsGroup）的标题连点 5 次随旧设置栈
    // 一起被删掉，彩蛋菜单因此没有任何 UI 入口。这里在「设置样式」分组标题上
    // 重建同样的入口：连点 5 次、2 秒内有效，超时重新计数。
    property int titleTapCount: 0
    property double titleTapLastMs: 0
    readonly property int titleTapTarget: 5
    function registerTitleTap() {
        const now = Date.now()
        if (now - titleTapLastMs > 2000)
            titleTapCount = 0
        titleTapLastMs = now
        titleTapCount += 1
        if (titleTapCount < titleTapTarget)
            return
        titleTapCount = 0
        if (hostWindow && typeof hostWindow.openPetEasterEggMenu === "function")
            hostWindow.openPetEasterEggMenu()
    }
    // 助手面板的打开动画：slide = 从左侧滑入，zoom = 左下角等比放大。
    // 存 systemTools 设置，宿主 Main 接这个信号同步它的 advicePanelAnimation。
    signal panelAnimationPicked(string style)

    property string panelAnimation: (typeof systemTools !== "undefined" && systemTools)
                                    ? (systemTools.settingsRead("advice/panelAnimation", "zoom")
                                       || "zoom")
                                    : "zoom"

    function setPanelAnimation(style) {
        panelAnimation = style
        if (typeof systemTools !== "undefined" && systemTools)
            systemTools.settingsWrite("advice/panelAnimation", style)
        panelAnimationPicked(style)
    }

    // 设置页导航的三项都写在 SettingsPage 上，通过宿主暴露的实例读写。
    readonly property var settingsShell:
        (page.hostWindow && page.hostWindow.settingsShellRef)
        ? page.hostWindow.settingsShellRef : null
    // 列表模式下没有左栏 → 「左栏默认」置灰。「列表项大小」始终可改（默认小）。
    readonly property bool shellPaneAvailable: settingsShell !== null && settingsShell.layoutMode !== "list"

    readonly property var segments: [
        { key: "nav",  title: I18n.t("导航"),         icon: "s_layout",           component: navSegment  },
        { key: "wall", title: I18n.t("壁纸与不透明度"), icon: "s_image",          component: wallSegment },
        { key: "lang", title: I18n.t("语言"),         icon: "s_language",        component: languageSegment },
        { key: "anim", title: I18n.t("动画"),         icon: "s_sparkles",        component: animSegment },
        { key: "color", title: I18n.t("颜色"),        icon: "s_palette",         component: colorSegment }
    ]
    property alias currentIndex: segmented.currentIndex
    signal segmentActivated(int index)

    implicitHeight: segmented.implicitHeight

    SettingsSegmented {
        id: segmented
        objectName: "personalizationSegmented"
        width: page.width
        segments: page.segments
    }

    // ---------- 段一：导航 ----------
    Component {
        id: navSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("设置样式")
                // 彩蛋入口（桌宠菜单）：连点标题 5 次，见 page.registerTitleTap()。
                titleClickable: true
                onTitleClicked: page.registerTitleTap()

                // 布局：决定整个设置页是左右分栏还是全屏列表
                SettingsRow {
                    title: I18n.t("布局")
                    // 当前项由下面预览图的选中圆点表达，这里不再重复一遍文字。
                }
                SettingsPreviewChoice {
                    width: parent ? parent.width : 0
                    options: [
                        { key: "split", label: I18n.t("左右分栏"), kind: "split" },
                        { key: "list",  label: I18n.t("列表"),     kind: "list"  }
                    ]
                    currentKey: page.settingsShell ? page.settingsShell.layoutMode : ""
                    onPicked: function(key) {
                        if (page.settingsShell) page.settingsShell.layoutMode = key
                    }
                }

                // 左栏默认：只在左右分栏下有意义，列表模式没有左栏 → 置灰
                SettingsRow {
                    showDivider: true
                    title: I18n.t("左栏默认")
                    enabled: page.shellPaneAvailable
                }
                SettingsPreviewChoice {
                    width: parent ? parent.width : 0
                    enabled: page.shellPaneAvailable
                    options: [
                        { key: "expanded", label: I18n.t("完整"),   kind: "pane-text"  },
                        { key: "icons",    label: I18n.t("仅图标"), kind: "pane-icons" }
                    ]
                    currentKey: page.settingsShell ? page.settingsShell.defaultPane : ""
                    onPicked: function(key) {
                        if (page.settingsShell) page.settingsShell.defaultPane = key
                    }
                }

                // 列表项大小：只影响列表模式 → 左右分栏下置灰
                SettingsRow {
                    showDivider: true
                    title: I18n.t("列表项大小")
                }
                Row {
                    width: parent ? parent.width : 0
                    leftPadding: Theme.gap
                    topPadding: Theme.gap * 0.5
                    bottomPadding: Theme.gap

                    ChoiceRow {
                        CarButton {
                            objectName: "settingsRowSmall"
                            compact: true
                            text: I18n.t("小")
                            checked: page.settingsShell && page.settingsShell.listRowSize !== "large"
                            onClicked: if (page.settingsShell) page.settingsShell.listRowSize = "small"
                        }
                        CarButton {
                            objectName: "settingsRowLarge"
                            compact: true
                            text: I18n.t("大")
                            checked: page.settingsShell && page.settingsShell.listRowSize === "large"
                            onClicked: if (page.settingsShell) page.settingsShell.listRowSize = "large"
                        }
                    }
                }
            }
        }
    }


    // ---------- 段三：壁纸与不透明度 ----------
    Component {
        id: wallSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("桌面壁纸")

                // 动作都在这一行右侧：选图 / 恢复默认，不再另起一行。
                SettingsRow {
                    iconName: "s_image"
                    title: I18n.t("当前壁纸")
                    value: page.wallpaperName !== "" ? page.wallpaperName : I18n.t("默认")

                    IconButton {
                        objectName: "wallpaperChoose"
                        iconName: "s_folder"
                        label: I18n.t("选择图片")
                        onClicked: page.requestWallpaperPicker()
                    }
                    IconButton {
                        objectName: "wallpaperReset"
                        iconName: "s_refresh"
                        label: I18n.t("恢复默认")
                        enabled: page.hasWallpaper
                        onClicked: page.confirmingWallpaperReset = true
                    }
                }

                // 恢复默认会把当前图片丢掉，先就地确认一次。
                SettingsRow {
                    visible: page.confirmingWallpaperReset
                    showDivider: true
                    danger: true
                    iconName: "s_warning"
                    title: I18n.t("恢复默认壁纸？")
                    IconButton {
                        objectName: "wallpaperResetConfirm"
                        iconName: "s_check"
                        label: I18n.t("确认恢复")
                        onClicked: {
                            systemTools.setWallpaper("")
                            page.confirmingWallpaperReset = false
                        }
                    }
                    IconButton {
                        objectName: "wallpaperResetCancel"
                        iconName: "s_close"
                        label: I18n.t("取消")
                        onClicked: page.confirmingWallpaperReset = false
                    }
                }
            }

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("界面不透明度")

                OpacitySlider {
                    title: I18n.t("主页卡片不透明度")
                    sliderName: "launcherOpacitySlider"
                    modelValue: systemTools.launcherOpacity
                    onMovedTo: function(value) { systemTools.setLauncherOpacity(value) }
                }
                OpacitySlider {
                    title: I18n.t("模块界面不透明度")
                    sliderName: "moduleOpacitySlider"
                    modelValue: systemTools.moduleOpacity
                    onMovedTo: function(value) { systemTools.setModuleOpacity(value) }
                }

                SettingsRow {
                    title: I18n.t("恢复默认值")
                    // 65% 是目标值、不是动作：留在 value 位，动作本身收成行尾图标。
                    value: "65%"
                    SettingsRowAction {
                        objectName: "opacityReset"
                        iconName: "s_refresh"
                        label: I18n.t("恢复默认值")
                        onClicked: page.confirmingOpacityReset = true
                    }
                }

                SettingsRow {
                    visible: page.confirmingOpacityReset
                    showDivider: true
                    danger: true
                    iconName: "s_warning"
                    title: I18n.t("两项都改回 65%？")
                    IconButton {
                        objectName: "opacityResetConfirm"
                        iconName: "s_check"
                        label: I18n.t("确认")
                        onClicked: {
                            systemTools.setLauncherOpacity(0.65)
                            systemTools.setModuleOpacity(0.65)
                            page.confirmingOpacityReset = false
                        }
                    }
                    IconButton {
                        objectName: "opacityResetCancel"
                        iconName: "s_close"
                        label: I18n.t("取消")
                        onClicked: page.confirmingOpacityReset = false
                    }
                }
            }
        }
    }
    // ---------- 段三：语言 ----------
    Component {
        id: languageSegment

            ColumnLayout {
                spacing: Theme.gap

                SettingsSection {
                    Layout.fillWidth: true
                    title: I18n.t("语言 / Language")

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

    // ---------- 段四：动画 ----------
    Component {
        id: animSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("界面动效")

                SettingsRow {
                    iconName: "s_sparkles"
                    title: I18n.t("打开动画")
                    // 选中态由胶囊自己表达（checked 反色），不再在右边重复一遍当前值。
                    CarButton {
                        objectName: "advicePanelAnimSlide"
                        compact: true
                        text: I18n.t("滑入")
                        checked: page.panelAnimation === "slide"
                        onClicked: page.setPanelAnimation("slide")
                    }
                    CarButton {
                        objectName: "advicePanelAnimZoom"
                        compact: true
                        text: I18n.t("放大")
                        checked: page.panelAnimation !== "slide"
                        onClicked: page.setPanelAnimation("zoom")
                    }
                }
            }

            SettingsHint {
                text: I18n.t("助手面板滑出时的入场效果")
            }
        }
    }

    // ---------- 段五：颜色 ----------
    // 从「时间 → 表盘」整段搬过来：段名是「颜色」，表盘是段内的块标题。
    Component {
        id: colorSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("表盘")

                ChoiceRow {
                    CarButton {
                        objectName: "clockFaceLight"
                        compact: true
                        text: I18n.t("白")
                        checked: page.clockFace === "light"
                        Accessible.name: I18n.t("指针表盘配色") + " " + I18n.t("白")
                        onClicked: page.clockFaceRequested("light")
                    }
                    CarButton {
                        objectName: "clockFaceDark"
                        compact: true
                        text: I18n.t("黑")
                        checked: page.clockFace === "dark"
                        Accessible.name: I18n.t("指针表盘配色") + " " + I18n.t("黑")
                        onClicked: page.clockFaceRequested("dark")
                    }
                    CarButton {
                        objectName: "clockFaceAuto"
                        compact: true
                        text: I18n.t("跟随昼夜")
                        checked: page.clockFace === "auto"
                        Accessible.name: I18n.t("指针表盘配色") + " " + I18n.t("跟随昼夜")
                        onClicked: page.clockFaceRequested("auto")
                    }
                }
            }

            // 自动挡按当地小时切盘面，这条后果不直观，留一句。
            SettingsHint {
                visible: page.clockFace === "auto"
                text: I18n.t("6–18 点用浅色盘面")
            }
        }
    }
}
