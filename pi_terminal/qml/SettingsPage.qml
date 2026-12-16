import QtQuick
import QtQuick.Window
import QtQuick.Controls
import QtQuick.Layouts

// 设置页外壳：左栏分类 + 右栏内容。
// 右栏顶部是一条固定栏：左边放当前分类的分段按钮，右边放页面级操作图标和最右侧的收起/展开。
// 分段按钮必须在这一层渲染——放进内容区会和滚动容器抢手势，点了没反应。
Item {
    id:page
    // 列表模式下详情层停在屏外，必须裁剪，否则右边缘会漏一条内容。
    clip: true
    // 十六个一级分类，名称控制在四字以内，左栏才能收窄；五个字以上要给 shortTitle。
    // desc 是列表模式下每行右侧的摘要（和标题同字号，不是小字）。
    // descShort 是卡片模式（两列）专用的短摘要，4–6 字：卡片文本区只有约 380px，
    // desc 那样带顿号的长句会被截。两种摘要分开维护，别拿一个去兼另一个。
    readonly property var defaultCategories: [
        {key:"network",   icon:"s_wifi",             title:I18n.t("网络"),     desc:I18n.t("WiFi、热点与连通性"), descShort:I18n.t("WiFi 与热点")},
        // 蓝牙连接的短名放在左栏（两字），完整标题只用于列表/卡片总览。
        {key:"bluetooth", icon:"s_bluetooth",        title:I18n.t("蓝牙连接"), desc:I18n.t("适配器、扫描与配对"), descShort:I18n.t("扫描与配对"),
                                                      shortTitle:I18n.t("蓝牙")},
        {key:"display",   icon:"s_display_settings", title:I18n.t("显示"),     desc:I18n.t("比例、字号与语言"),   descShort:I18n.t("比例与字号")},
        {key:"personal",  icon:"s_palette",          title:I18n.t("个性化"),   desc:I18n.t("布局、壁纸与动画"),   descShort:I18n.t("壁纸与动画")},
        {key:"sound",     icon:"s_volume",           title:I18n.t("声音"),     desc:I18n.t("音量、播报与音色"),   descShort:I18n.t("音量与播报")},
        {key:"time",      icon:"s_schedule",         title:I18n.t("时间"),     desc:I18n.t("校时与报时"),         descShort:I18n.t("校时与报时")},
        {key:"weather",   icon:"s_cloud",            title:I18n.t("天气"),     desc:I18n.t("数据源与刷新"),       descShort:I18n.t("数据源")},
        {key:"browser",   icon:"s_language",         title:I18n.t("浏览器"),   desc:I18n.t("偏好、过滤与 Cookie"), descShort:I18n.t("偏好与过滤")},
        {key:"user",      icon:"s_manage_accounts",  title:I18n.t("用户"),     desc:I18n.t("账户与 PIN"),         descShort:I18n.t("账户与 PIN")},
        {key:"advice",    icon:"s_psychology",       title:I18n.t("智能建议"), desc:I18n.t("运行状态、模型与数据"), descShort:I18n.t("模型与状态")},
        {key:"security",  icon:"s_shield",           title:I18n.t("安全"),     desc:I18n.t("锁屏与权限"),         descShort:I18n.t("锁屏与权限")},
        // v2.3：数据相关项从安全/用户/智能建议三处集中到这一个分类。
        {key:"data",      icon:"s_database",         title:I18n.t("数据"),     desc:I18n.t("保留、导出与删除"),   descShort:I18n.t("保留与导出")},
        {key:"developer", icon:"s_code",             title:I18n.t("开发者"),   desc:I18n.t("运行时、日志与安全"), descShort:I18n.t("运行时与日志")},
        // 2026-12：电源相关的用户项集中到这一页（低电量提醒/语音/电压只读）。
        // 「充电检测方式」这种调试项仍留在开发者页，这里只展示结果。
        {key:"battery",   icon:"s_battery_low",      title:I18n.t("电池"),     desc:I18n.t("电量、电压与提醒"), descShort:I18n.t("电量与提醒")},
        {key:"devices",   icon:"s_extension",        title:I18n.t("设备与模块"), desc:I18n.t("桥板、模块与配对"), descShort:I18n.t("模块与配对"),
                                                      shortTitle:I18n.t("设备")},
        {key:"about",     icon:"s_info",             title:I18n.t("关于本机"), desc:I18n.t("设备信息与致谢"),     descShort:I18n.t("设备信息")}
    ]
    property var categories: defaultCategories
    // 访客会话只放行「设备与模块」：主页「连接管理」已下线，访客要断开/重试模块
    // 只能从这里进。左栏只显示这一项，其余分类对访客不可见。
    property bool guestOnly: false
    readonly property var activeCategories: {
        if (!guestOnly) return categories
        const out = []
        for (let i = 0; i < categories.length; ++i)
            if (categories[i].key === "devices") out.push(categories[i])
        return out
    }
    property int currentIndex: 0
    signal categorySelected(int index)
    signal keyboardRequested(var field)
    property var pageComponents: []
    property string manualMode: ""

    // ---- 两套导航外观（开关在「显示」分类里）----
    // 初值从用户设置读回；改动即写回，切用户/重启都保持。
    // layoutMode: split 左右分栏 / list 全屏列表 / card 两列卡片 —— 后两者都是全屏总览
    property string layoutMode: page.readSetting("layout/settings-mode", "split")
    // listRowSize: 列表模式下列表项的高度档位 small 56 / large 72
    property string listRowSize: page.readSetting("layout/settings-row", "small")
    // defaultPane: 左右模式下左栏默认展开成 图标+文字 还是仅图标
    property string defaultPane: page.readSetting("layout/settings-pane", "expanded")

    function readSetting(key, fallback) {
        return (typeof systemTools !== "undefined" && systemTools)
               ? systemTools.settingsRead(key, fallback) : fallback
    }
    onLayoutModeChanged: if (typeof systemTools !== "undefined" && systemTools)
                             systemTools.settingsWrite("layout/settings-mode", layoutMode)
    onListRowSizeChanged: if (typeof systemTools !== "undefined" && systemTools)
                              systemTools.settingsWrite("layout/settings-row", listRowSize)
    onDefaultPaneChanged: if (typeof systemTools !== "undefined" && systemTools)
                              systemTools.settingsWrite("layout/settings-pane", defaultPane)
    // 是否已经点进某个分类（内容页滑入后为 true）。列表与卡片两种总览共用。
    property bool listDetailOpen: false

    readonly property bool listMode: layoutMode === "list"
    // 卡片模式：分类以两列卡片展示，每行两块。
    // 它与列表模式共享同一套「总览 → 滑入详情」结构，只换总览那一层的排布。
    // 所以判断「现在是不是在总览层」一律看 overviewMode，不要再拿 listMode
    // 当同义词用——加第三种布局时那两个分支就漏了。
    readonly property bool cardMode: layoutMode === "card"
    readonly property bool overviewMode: listMode || cardMode
    // 左栏是否占位：只由模式决定，不看 visible —— visible 走 suppressed，切换时会晚一拍。
    readonly property bool paneShown: !overviewMode && pane.mode !== "hidden"
    readonly property real listRowHeight: listRowSize === "large" ? 72 : 56
    // 卡片总览的卡片高。104 逻辑像素：600 高减去顶栏 48 后约 552，
    // 再减去两圈 gap 与行距，正好看得到 4 行（8 个分类）。
    // 注意别在这里乘 Theme.scaleFactor —— 1024 下它是 0.75，乘完只剩 78，
    // 跟列表的 listRowHeight(56/72) 不同量纲，卡片会缩水。
    readonly property real cardRowHeight: 104

    readonly property real breakpointExpanded: 880 * Theme.scaleFactor
    readonly property string autoMode: width >= breakpointExpanded ? "expanded" : "icons"
    readonly property string paneMode: manualMode !== "" ? manualMode
                                     : (defaultPane !== "" ? defaultPane : autoMode)

    // 内容页通过这两个属性把顶部栏要显示的东西交上来。
    // 切分类时把内容区滚回顶部：content 是同一个 Flickable，换的只是 pageLoader
    // 的 item，contentY 会保留上一页的位置。新页比旧页短时 Flickable 会 clamp 到
    // 内容底部，看起来就是「新页面一打开就停在半空/末尾」。
    // 切分类后的一小段时间里，内容高度会随异步装载反复变化。Flickable 只要还
    // 留着上一次的 contentY，就会在新高度上被 clamp 出一个「半空」的位置
    // （实测：切到「安全 → 锁屏」后内容被推到下半屏）。所以用一个 500ms 的窗口
    // 盯着：窗口内任何高度变化都把滚动位置压回 0，同时停掉上一次的惯性。
    property bool scrollResetPending: false
    Timer {
        id: scrollResetTimer
        interval: 500
        repeat: false
        onTriggered: page.scrollResetPending = false
    }

    onCurrentIndexChanged: {
        scrollResetPending = true
        scrollResetTimer.restart()
        if (content.cancelFlick)
            content.cancelFlick()
        content.contentY = 0
        // 先把高度退回视口高：否则新页会继承旧页的内容高度，Flickable 在这一帧
        // 就有了错误的滚动范围，配合 clamp 会闪一下（实测「打开时先往上滑」）。
        pageLoader.height = content.height
        // 装载完成前不画中间态：旧页内容已卸载、新页还没量好高度，这一两帧的
        // 位置/高度差异就是用户看到的「抽搐」。淡入把这段藏在同一次透明度变化里。
        content.opacity = 0
        fadeFallback.restart()
    }

    // 切分类时的淡入：内容在装载完成前是隐藏的，量好高度后 120ms 浮上来，
    // 用户看不到「旧页卸载 → 新页量高」之间的位置差。
    NumberAnimation {
        id: fadeIn
        target: content
        property: "opacity"
        to: 1
        duration: 120
        easing.type: Easing.OutCubic
    }
    // 兜底：极端情况下（连续切分类、装载被取消）onLoaded 不一定会来，
    // 不能让内容永远停在透明白状态。
    Timer {
        id: fadeFallback
        interval: 1200
        onTriggered: if (content.opacity < 1) content.opacity = 1
    }

    readonly property var segmentModel: pageLoader.item && pageLoader.item.segments
                                       ? pageLoader.item.segments : []
    readonly property var actionModel: pageLoader.item && pageLoader.item.topActions
                                      ? pageLoader.item.topActions : []

    function cyclePane() {
        const order = ["expanded", "icons", "hidden"]
        const at = order.indexOf(paneMode)
        manualMode = order[(at + 1) % order.length]
    }
    // 返回值表示「这次真的切了」：页面内容是异步 Loader 装载的，item 未就绪时
    // 必须返回 false，让调用方（--preview-panel 的重试循环）继续等，
    // 否则它会以为成功、停在默认分段上（实测 settings-sub-advice-1 就这么失效）。
    function pickSegment(index) {
        if (!pageLoader.item) return false
        pageLoader.item.currentIndex = index
        if (pageLoader.item.segmentActivated) pageLoader.item.segmentActivated(index)
        return true
    }
    function runAction(action) {
        if (!pageLoader.item || !action || !action.method) return
        const fn = pageLoader.item[action.method]
        if (typeof fn === "function") fn()
    }

    SettingsPane {
        id:pane
        suppressed: page.overviewMode
        width: implicitWidth
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        mode: page.paneMode
        categories: page.activeCategories
        currentIndex: page.currentIndex
        onCategoryActivated: function(index) { page.categorySelected(index) }
        onKeyboardRequested: function(field) { page.keyboardRequested(field) }
        onModeCycleRequested: page.cyclePane()
    }

    // ---- 顶部固定栏 ----
    Item {
        id:topBar
        anchors.top: parent.top
        anchors.left: page.paneShown ? pane.right : parent.left
        // 顶栏左边缘必须和内容左边缘落在同一条线上：
        //   split + 左栏可见 → 内容从 pane.right + gap 起，这里同样 gap；
        //   list / card 总览   → 内容（listColumn / cardGrid）从 Theme.gap 起，
        //                        这里原来写 0，于是标题比卡片靠左 12px；
        //   split + 左栏收起   → 内容贴 0，这里也 0。
        anchors.leftMargin: (page.overviewMode || page.paneShown) ? Theme.gap : 0
        anchors.right: parent.right
        height: Theme.hit
        z: 10

        // 左：列表模式的返回键 + 标题，或当前分类的分段按钮。
        //
        // 必须用 RowLayout 而不是 Row：Row 是定位器，**子项不能用 anchors**，
        // 原来这里给标题写了 anchors.verticalCenter:parent.verticalCenter，
        // 会被定位器直接忽略（QML 明确不允许），标题于是从顶部起排；
        // 而药丸按自己的高度排 —— 结果两者视觉上永远差半个字。
        // RowLayout 用 Layout.alignment 才能真的垂直居中。
        RowLayout {
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            spacing: Theme.gap / 2

            IconButton {
                objectName: "settingsListBack"
                Layout.alignment: Qt.AlignVCenter
                visible: page.overviewMode && page.listDetailOpen
                iconName: "arrow_back"
                label: I18n.t("返回设置列表")
                onClicked: page.listDetailOpen = false
            }
            CarText {
                Layout.alignment: Qt.AlignVCenter
                visible: page.overviewMode
                text: (page.overviewMode && page.listDetailOpen
                       && page.activeCategories.length > page.currentIndex)
                      ? page.activeCategories[page.currentIndex].title : I18n.t("设置")
                font.pointSize: Theme.title
                font.weight: Font.DemiBold
            }
            Repeater {
                model: page.overviewMode && !page.listDetailOpen ? [] : page.segmentModel
                delegate: Rectangle {
                    Layout.alignment: Qt.AlignVCenter
                    required property var modelData
                    required property int index
                    readonly property bool picked: pageLoader.item
                                                   && pageLoader.item.currentIndex === index
                    // 页面可以把某一段标成 disabled（管理员专属之类）：
                    // 按钮仍在原位但置灰不可点，不再另写一行「需要权限」的说明。
                    readonly property bool unavailable: modelData.disabled === true

                    // 宽度直接用文本自身的 implicitWidth 算：Row.implicitWidth + centerIn
                    // 会形成「父宽←子宽、子居中于父」的循环，长段名会被算窄截断。
                    width: segText.implicitWidth
                           + (modelData.icon !== undefined && modelData.icon !== "" ? 22 : 0)
                           + Theme.gap * 2
                    height: Math.max(30, 40 * Theme.scaleFactor)
                    radius: Theme.shapeFull
                    // M3 分段按钮：选中用 secondary-container，不再用强调色实心。
                    color: picked ? Theme.primaryContainer : Theme.surface
                    border.color: Theme.outlineVariant
                    border.width: picked ? 0 : 1
                    opacity: unavailable ? 0.38 : 1

                    Row {
                        id:segLabel
                        anchors.centerIn: parent
                        spacing: Theme.gap / 2
                        MaterialIcon {
                            anchors.verticalCenter: parent.verticalCenter
                            visible: modelData.icon !== undefined && modelData.icon !== ""
                            width: 16
                            height: width
                            name: modelData.icon
                            tint: picked ? Theme.surfaceInk : Theme.onSurfaceVariant
                        }
                        CarText {
                            id: segText
                            anchors.verticalCenter: parent.verticalCenter
                            fontPixelSize: Theme.fontState
                            color: picked ? Theme.surfaceInk : Theme.foreground
                            text: modelData.title
                            maximumLineCount: 1
                            wrapMode: Text.NoWrap
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: unavailable ? Qt.ArrowCursor : Qt.PointingHandCursor
                        onClicked: if (!unavailable) page.pickSegment(index)
                    }
                }
            }
        }

        // 右：页面级操作图标 + 收起/展开
        Row {
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            spacing: Theme.gap / 2

            Repeater {
                model: page.actionModel
                delegate: IconButton {
                    required property var modelData
                    iconName: modelData.icon
                    label: modelData.label
                    onClicked: page.runAction(modelData)
                }
            }
            // 分类栏的收起/展开由左栏自己的控件负责（SettingsPane.onModeCycleRequested）。
            // 这里原来还有一个 arrow_back 的「收起分类栏」按钮，和顶部返回键长得一样，
            // 用户会当成两个返回键 —— 删掉这个重复入口。
            IconButton {
                objectName: "settingsPaneRestore"
                visible: !page.overviewMode && page.paneMode === "hidden"
                iconName: "s_chevron_right"
                label: I18n.t("展开分类")
                onClicked: page.manualMode = "expanded"
            }
        }
    }

    // ===== 列表模式：全屏分类列表 =====
    // 只在 layoutMode=list 且还没点进分类时出现；点进去后本层隐藏，
    // content 从右侧滑入（240ms），返回时反向滑出。行高由 listRowSize 决定（56 / 72）。
    Item {
        id: listOverview
        objectName: "settingsListOverview"
        anchors.top: topBar.bottom
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        visible: page.listMode && !page.listDetailOpen

        Flickable {
            id: listScroll
            anchors.fill: parent
            contentWidth: width
            contentHeight: listColumn.implicitHeight + Theme.gap * 2
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            flickableDirection: Flickable.VerticalFlick
            // 与分栏模式一致：不占宽度的滚动条，用右边缘 2px 指示。
            ScrollBar.vertical: null

            Column {
                id: listColumn
                x: Theme.gap
                y: Theme.gap
                width: Math.max(1, listScroll.width - Theme.gap * 2)
                spacing: Theme.gap / 2

                Repeater {
                    model: page.activeCategories
                    delegate: Rectangle {
                        required property var modelData
                        required property int index

                        width: listColumn.width
                        height: page.listRowHeight
                        radius: Theme.shapeMedium
                        color: listMouse.containsMouse ? Theme.surfaceContainerHigh : Theme.surface
                        border.color: Theme.outlineVariant
                        border.width: 1

                        MaterialIcon {
                            id: listItemIcon
                            anchors.left: parent.left
                            anchors.leftMargin: Theme.gap
                            anchors.verticalCenter: parent.verticalCenter
                            width: 28
                            height: width
                            name: modelData.icon
                            // 与左栏（SettingsPane）用同一份分类色：列表/卡片原先写死
                            // onSurfaceVariant，切过去就全变成一色白，看着像丢了状态。
                            tint: Theme.categoryAccents[modelData.key]
                                  || Theme.onSurfaceVariant
                        }
                        CarText {
                            anchors.left: listItemIcon.right
                            anchors.leftMargin: Theme.gap
                            anchors.right: listItemDesc.left
                            anchors.rightMargin: Theme.gap
                            anchors.verticalCenter: parent.verticalCenter
                            text: modelData.title
                            maximumLineCount: 1
                            elide: Text.ElideRight
                        }
                        // 摘要和标题同字号（18），靠右；不是小字，也不放到第二行。
                        CarText {
                            id: listItemDesc
                            anchors.right: listItemArrow.left
                            anchors.rightMargin: Theme.gap
                            anchors.verticalCenter: parent.verticalCenter
                            text: modelData.desc !== undefined ? modelData.desc : ""
                            color: Theme.onSurfaceVariant
                            maximumLineCount: 1
                        }
                        MaterialIcon {
                            id: listItemArrow
                            anchors.right: parent.right
                            anchors.rightMargin: Theme.gap
                            anchors.verticalCenter: parent.verticalCenter
                            width: 18
                            height: width
                            name: "s_chevron_right"
                            tint: Theme.onSurfaceVariant
                        }
                        MouseArea {
                            id: listMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            // 只发信号，由宿主写回 settingsCategory 再驱动 currentIndex。
                            // 直接给 currentIndex 赋值会断开 Main 那边的绑定，切回左右分栏后
                            // 左栏点了没反应就是这么来的。
                            onClicked: {
                                page.categorySelected(index)
                                page.listDetailOpen = true
                            }
                        }
                    }
                }
            }
        }
    }

    // ---- 卡片总览：两列分类卡片，每行两块（layoutMode = card）----
    // 和列表总览是同一层的两种排布：都占用整屏、点进去都走 listDetailOpen 滑入。
    // 卡片高度固定（page.cardRowHeight），宽度由 GridLayout 两列均分 —— 分类数量
    // 是奇数时最后一行左边一张、右边留白，不拉伸（尺寸一致比填满重要）。
    // 摘要用 descShort（4–6 字），列表模式的 desc 太长，两列下会被截。
    Item {
        id: cardOverview
        objectName: "settingsCardOverview"
        anchors.top: topBar.bottom
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        visible: page.cardMode && !page.listDetailOpen

        Flickable {
            id: cardScroll
            anchors.fill: parent
            contentWidth: width
            contentHeight: cardGrid.implicitHeight + Theme.gap * 2
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            flickableDirection: Flickable.VerticalFlick
            ScrollBar.vertical: null

            GridLayout {
                id: cardGrid
                x: Theme.gap
                y: Theme.gap
                width: Math.max(1, cardScroll.width - Theme.gap * 2)
                columns: 2
                columnSpacing: Theme.gap
                rowSpacing: Theme.gap

                Repeater {
                    model: page.activeCategories
                    delegate: Rectangle {
                        required property var modelData
                        required property int index

                        Layout.fillWidth: true
                        Layout.preferredHeight: page.cardRowHeight
                        radius: Theme.shapeLarge
                        color: cardMouse.containsMouse ? Theme.surfaceContainerHigh
                                                       : Theme.surface
                        border.color: Theme.outlineVariant
                        border.width: 1

                        // 图标 32：列表模式的分类图标是 28，卡片更高、面积更大，
                        // 28 在 104 高的卡片里显小，32 是折中值。
                        MaterialIcon {
                            id: cardIcon
                            anchors.left: parent.left
                            anchors.leftMargin: Theme.gap * 1.5
                            anchors.verticalCenter: parent.verticalCenter
                            width: 32
                            height: width
                            name: modelData.icon
                            tint: Theme.categoryAccents[modelData.key]
                                  || Theme.onSurfaceVariant
                        }
                        Column {
                            anchors.left: cardIcon.right
                            anchors.leftMargin: Theme.gap * 1.5
                            anchors.right: parent.right
                            anchors.rightMargin: Theme.gap
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: Theme.gap / 4

                            CarText {
                                width: parent.width
                                text: modelData.title
                                maximumLineCount: 1
                                elide: Text.ElideRight
                            }
                            // 摘要按规范走 fontDesc（说明文字），不用与标题同字号：
                            // 卡片里标题和摘要在同一块小面积里，同字号会糊成一片。
                            CarText {
                                width: parent.width
                                text: modelData.descShort !== undefined
                                      ? modelData.descShort : modelData.desc
                                fontPixelSize: Theme.fontDesc
                                color: Theme.onSurfaceVariant
                                maximumLineCount: 1
                                elide: Text.ElideRight
                            }
                        }
                        MouseArea {
                            id: cardMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            // 与列表模式同样的写法：只发信号，由宿主写回
                            // settingsCategory 再驱动 currentIndex，不直接赋值。
                            onClicked: {
                                page.categorySelected(index)
                                page.listDetailOpen = true
                            }
                        }
                    }
                }
            }
        }
    }

    Flickable {
        id:content
        objectName: "settingsPage"
        // 用显式几何而不是 anchors：anchors.left 会接管 x，滑入动画就没法做了。
        y: topBar.height
        height: parent.height - topBar.height
        readonly property real splitX: page.paneShown ? pane.width + Theme.gap : 0
        readonly property real splitWidth: parent.width - splitX
        x: (page.overviewMode && !page.listDetailOpen) ? parent.width : splitX
        width: page.overviewMode ? parent.width : splitWidth
        Behavior on x { NumberAnimation { duration: 240; easing.type: Easing.OutCubic } }
        // 内容高度在装载过程中会变几次；过渡窗口内一律回顶，避免 clamp 出半空位置。
        onContentHeightChanged: if (page.scrollResetPending) contentY = 0
        // 用户自己开始拖动就不再压位置：切完分类立刻滑一下也是正常操作。
        onMovementStarted: page.scrollResetPending = false
        clip: true
        contentWidth: width
        // 可视区尺寸变化（窗口缩放、左栏折叠）时要重新核对页面高度：
        // 填充型页面的高度跟视口走，内容型页面跟自己的内容走。
        onHeightChanged: pageLoader.measureHeight()
        contentHeight: Math.max(height, pageLoader.height + Theme.gap)
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick
        // 不放 ScrollBar：Qt 会按主题 implicitWidth 占十几 px，压缩内容宽度。
        // 右边缘用 2px 覆盖指示条（见文件末尾两条匿名 Rectangle 指示条）。
        ScrollBar.vertical: null

        Loader {
            id:pageLoader
            width: content.width
            // 高度**命令式**跟随页面内容，而不是写绑定。
            //
            // 为什么不用绑定：height 既要被 item.implicitHeight 驱动，item 又会被
            // Loader 反向 resize，Qt 6.5 会判「Binding loop detected for property
            // "height"」并把绑定**永久冻死**（实测冻在 626），之后切分类高度再也不
            // 更新，内容被推到底部、滚动范围也错。
            // 为什么必须跟着内容高：ColumnLayout 页面被拉得比内容高时，多余空间会
            // 被分散到子项之间，视觉上就是「页面打开后内容沉到下半屏」（实测差 ~160px）。
            // 填充型页面（用 anchors 铺满、implicitHeight 恒为 0）反过来要拿一屏高。
            property real measuredHeight: 0
            height: content.height
            function measureHeight() {
                const target = pageLoader.item
                const measured = target ? target.implicitHeight : 0
                measuredHeight = measured
                const next = measured > 0 ? measured : content.height
                // 差值小于半像素不写：避免同值反复赋值把绑定重新拉起来。
                if (Math.abs(height - next) >= 0.5) {
                    height = next
                    if (page.scrollResetPending)
                        content.contentY = 0
                }
            }
            onLoaded: Qt.callLater(function() {
                pageLoader.measureHeight()
                // 异步装载可能在切分类之后才完成，这里再保险复位一次，
                // 避免「上上页的滚动位置」在延迟加载时被继承过来。
                content.contentY = 0
                fadeIn.restart()
            })
            // 页面卸载（切分类途中 item 短暂为 null）时把测量值清掉，
            // 否则上一页的高度会撑着一屏空白。
            onItemChanged: if (!item) { measuredHeight = 0; height = content.height }
            // 装载失败或没有对应页面时不会触发 onLoaded，必须自己把透明度还原，
            // 否则这一页会永远空着（用户看到的是「设置页白屏」）。
            onStatusChanged: if (status === Loader.Error || status === Loader.Null)
                                 content.opacity = 1
            Connections {
                target: pageLoader.item
                function onImplicitHeightChanged() { pageLoader.measureHeight() }
            }
            // 外层壳已经是异步装载，内层也要异步：否则每次切分类都同步重建整页，
            // 切换会卡住一帧以上。
            asynchronous: true
            sourceComponent: page.pageComponents.length > page.currentIndex
                             ? page.pageComponents[page.currentIndex] : null
        }
    }

    // 可滚指示：2px 覆盖在右边缘，不参与布局宽度。
    // 分栏模式跟 content、列表模式跟 listScroll；高度按可视比例，位置按滚动进度。
    // 只在滚动时显示：opacity 绑 moving/flicking，停下 700ms 后才淡出（visible 只管溢出）。
    Rectangle {
        visible: content.contentHeight > content.height + 1
        width: 2
        radius: 1
        color: Theme.outline
        opacity: content.moving || content.flicking ? 0.35 : 0
        Behavior on opacity {
            SequentialAnimation {
                PauseAnimation { duration: content.moving || content.flicking ? 0 : 700 }
                NumberAnimation { duration: 200 }
            }
        }
        anchors.right: content.right
        anchors.rightMargin: 1
        height: Math.max(24, content.height * content.height
                             / Math.max(1, content.contentHeight))
        y: content.y + (content.height - height)
           * Math.min(1, Math.max(0, content.contentY
                                     / Math.max(1, content.contentHeight - content.height)))
    }
    Rectangle {
        visible: listScroll.contentHeight > listScroll.height + 1
        width: 2
        radius: 1
        color: Theme.outline
        opacity: listScroll.moving || listScroll.flicking ? 0.35 : 0
        Behavior on opacity {
            SequentialAnimation {
                PauseAnimation { duration: listScroll.moving || listScroll.flicking ? 0 : 700 }
                NumberAnimation { duration: 200 }
            }
        }
        // listScroll 在 listOverview 里面，和本条不是兄弟节点，不能写 anchors
        // （否则启动时刷 "Cannot anchor to an item that isn't a parent or sibling"）。
        // 它铺满 listOverview，所以右缘就是 listOverview 的右缘。
        x: listOverview.x + listOverview.width - width - 1
        height: Math.max(24, listScroll.height * listScroll.height
                             / Math.max(1, listScroll.contentHeight))
        y: listOverview.y + listScroll.y + (listScroll.height - height)
           * Math.min(1, Math.max(0, listScroll.contentY
                                     / Math.max(1, listScroll.contentHeight - listScroll.height)))
    }
}
