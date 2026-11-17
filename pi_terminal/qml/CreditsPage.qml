import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「开发者与感谢」二级页（2026-11-15 重写）。
//
// 一级分两块：「向个人，团体与组织」与「向开源」。向开源不再一长条竖排，而是先给分类网格，
// 点进某一类才看条目——40+ 条平铺会让页面长得没法看。
//
// 收录原则：
// - 只写来源与授权能确认的。来源不明的资源（例如 qml/assets/pastel/ 四个文件、
//   browser-new-tab.svg）一律不写，宁可缺一条也不编一条。
// - 许可证一栏写的是该项目自己的授权方式；仓库里缺许可证文本属于分发问题，
//   记在 docs/THIRD-PARTY-CREDITS.md，不在这里用「未确认」占位。
// - 人名/组织名属于「向个人，团体与组织」，开源项目属于「向开源」，两者不混。
RightSlidePage {
    id: root
    objectName: "creditsPage"

    // ---- 向个人，团体与组织：开发者 / 致谢者 / 素材与内容创作者 ----
    property var peopleGroups: [
        {
            key: "developers", name: I18n.t("开发者"), icon: "developer_board", color: "#4c9dff",
            rows: [
                { name: "范姜赫", badge: "范", tag: I18n.t("开发") },
                { name: "李思源", badge: "李", tag: I18n.t("开发") },
                { name: "庄燊镕", badge: "庄", tag: I18n.t("开发") },
                { name: "丁嘉霖", badge: "丁", tag: I18n.t("开发") }
            ]
        },
        {
            key: "thanks", name: I18n.t("指导老师"), icon: "person_add", color: "#ad8cff",
            rows: [
                { name: "李大琳", badge: "李", tag: I18n.t("指导") },
                { name: "梁艳春", badge: "梁", tag: I18n.t("指导") },
                { name: "朱天元", badge: "朱", tag: I18n.t("指导") }
            ]
        },
        {
            key: "material", name: I18n.t("素材与内容创作者"), icon: "image", color: "#ff9d37",
            rows: [
                { name: I18n.t("上海鹰角网络科技有限公司"), badge: "方", tag: I18n.t("桌宠角色") },
                { name: I18n.t("《うちゅうのふしぎ》原曲作者及权利方"), badge: "音", tag: I18n.t("测试铃声") },
                { name: I18n.t("Microsoft"), badge: "语", tag: I18n.t("合成语音") },
                { name: I18n.t("角色音色各权利方"), badge: "声", tag: I18n.t("克隆音色") }
            ]
        }
    ]

    // ---- 向开源：按类别分二级 ----
    property var openSourceGroups: [
        {
            key: "platform", name: I18n.t("平台与框架"), icon: "memory", color: "#4c9dff",
            items: [
                { name: "Qt 6", version: "6.5.3", license: "LGPLv3", note: I18n.t("全部界面、网络、媒体与蓝牙") },
                { name: "Qt WebEngine", version: "6.5.3", license: "LGPLv3", note: I18n.t("内置浏览器与网页渲染（含 Chromium）") },
                { name: "ESP-IDF", version: "5.5.4", license: "Apache-2.0", note: I18n.t("模块固件构建框架") },
                { name: "FreeRTOS", version: "IDF", license: "MIT", note: I18n.t("模块固件实时调度") },
                { name: "lwIP", version: "IDF", license: "BSD-3", note: I18n.t("模块固件网络协议栈") },
                { name: "NimBLE", version: "IDF", license: "Apache-2.0", note: I18n.t("模块蓝牙业务面") },
                { name: "LVGL", version: "8.4.0", license: "MIT", note: I18n.t("模块屏幕界面") },
                { name: "cJSON", version: "IDF", license: "MIT", note: I18n.t("模块 JSON 编解码") },
                { name: "mbedTLS", version: "固件侧", license: "Apache-2.0", note: I18n.t("模块 TLS 与协议向量") }
            ]
        },
        {
            key: "libraries", name: I18n.t("开源库"), icon: "extension", color: "#4fd4a4",
            items: [
                { name: "Viper-Browser", version: "1.0.0", license: "GPL-3.0", note: I18n.t("浏览器内核：请求过滤、书签、历史") },
                { name: "CMU Flite", version: "2.2", license: "BSD", note: I18n.t("中文语音合成引擎") },
                { name: "llama.cpp", version: "0.9.0", license: "MIT", note: I18n.t("端侧推理运行时") },
                { name: "SQLite", version: "3.50.4", license: "公共领域", note: I18n.t("浏览器内置数据库") },
                { name: "SQLCipher", version: "3.4.1", license: "BSD-3", note: I18n.t("加密用户库与审计日志") },
                { name: "OpenSSL", version: "3.0.13", license: "Apache-2.0", note: I18n.t("加密、密钥派生与证书") },
                { name: "mbedTLS", version: "2.28.8", license: "Apache-2.0", note: I18n.t("主机身份与设备配对") },
                { name: "GStreamer", version: "1.22 / 1.24", license: "LGPL-2.0+", note: I18n.t("音视频解码管线") },
                { name: "GLib", version: "2.80.0", license: "LGPL-2.1+", note: I18n.t("GStreamer 底层依赖") },
                { name: "libvlc", version: "3.x", license: "LGPL-2.1+", note: I18n.t("本地视频播放后端") },
                { name: "@neteaseapireborn/api", version: "4.29.7", license: "MIT", note: I18n.t("本地音乐 API 服务") }
            ]
        },
        {
            key: "data", name: I18n.t("数据与词典"), icon: "text_snippet", color: "#ffbd54",
            items: [
                { name: "Rime pinyin-simp", version: "—", license: "Apache-2.0", note: I18n.t("拼音字表（源自 Android 拼音输入法）") },
                { name: "PyPinyin", version: "0.55.0", license: "MIT", note: I18n.t("词组拼音表") },
                { name: "jieba", version: "—", license: "MIT", note: I18n.t("词频排序数据") },
                { name: "pinyin-data", version: "—", license: "MIT", note: I18n.t("单字读音与常用音") },
                { name: "phrase-pinyin-data", version: "—", license: "MIT", note: I18n.t("词组读音与纠正") },
                { name: "Gemma 3 270M", version: "270M", license: "Gemma 条款", note: I18n.t("建议文案的语言模型底座") }
            ]
        },
        {
            key: "assets", name: I18n.t("字体与图标"), icon: "image", color: "#d889e8",
            items: [
                { name: "Google Sans", version: "—", license: "OFL 1.1", note: I18n.t("终端主字体") },
                { name: "Roboto", version: "—", license: "Apache-2.0", note: I18n.t("模块屏幕数字字体") },
                { name: "Noto Sans CJK SC", version: "2.004", license: "OFL 1.1", note: I18n.t("模块屏幕中文字体") },
                { name: "Material Icons Round", version: "205 枚", license: "Apache-2.0", note: I18n.t("界面与状态图标") }
            ]
        },
        {
            key: "services", name: I18n.t("外部服务"), icon: "cloud", color: "#35a9ff",
            items: [
                { name: "Open-Meteo", version: "—", license: "CC BY 4.0", note: I18n.t("天气数据（默认）") },
                { name: "MET Norway", version: "—", license: "CC BY 4.0", note: I18n.t("天气数据（默认备选）") },
                { name: "OpenWeatherMap", version: "—", license: "CC BY-SA 4.0", note: I18n.t("天气数据（可选，需密钥）") },
                { name: "百度", version: "—", license: I18n.t("服务条款"), note: I18n.t("浏览器默认首页与搜索") },
                { name: "worldtimeapi.org", version: "—", license: I18n.t("公开服务"), note: I18n.t("网络校时") },
                { name: "timeapi.io", version: "—", license: I18n.t("公开服务"), note: I18n.t("网络校时备选") },
                { name: "best-fan/iptv-sources", version: "—", license: I18n.t("第三方聚合"), note: I18n.t("网络电视源（非官方授权，仅个人使用）") },
                { name: "网易云音乐", version: "—", license: I18n.t("服务条款"), note: I18n.t("在线音乐内容") }
            ]
        },
        {
            key: "tools", name: I18n.t("工具与参考"), icon: "build", color: "#8f7bff",
            items: [
                { name: "Anatomy", version: "—", license: "MIT", note: I18n.t("展示图的等轴测几何生成") },
                { name: "YesPlayMusic", version: "0.4.11", license: "MIT", note: I18n.t("播放器交互参考（不参与构建）") },
                { name: "Spine Runtime", version: "3.8.99", license: I18n.t("商业授权"), note: I18n.t("桌宠图集离线导出") },
                { name: "libGDX", version: "1.12.1", license: "Apache-2.0", note: I18n.t("桌宠导出工具") }
            ]
        }
    ]

    // 0 =「向个人，团体与组织」，1 =「向开源」。-1 表示还没进任何分类（显示网格）。
    property int tab: 0
    property int openGroup: -1
    readonly property color groupColor: tab === 0 ? "#4c9dff" : "#ad8cff"
    readonly property var activeGroup: (tab === 1 && openGroup >= 0 && openGroup < openSourceGroups.length)
                                       ? openSourceGroups[openGroup] : null

    signal cancelRequested()

    onOpenChanged: {
        if (open) {
            tab = 0
            openGroup = -1
            Qt.callLater(function() { pageFlick.contentY = 0 })
        }
    }

    Shortcut {
        sequence: "Escape"
        enabled: root.open
        onActivated: {
            // 先退出二级分类，再关页面：和系统返回键的层级一致。
            if (root.tab === 1 && root.openGroup >= 0) root.openGroup = -1
            else root.closeRequested()
        }
    }

    // 外层直角底防漏色，内层圆角面板画边框（与「关于本机」同一套外壳）。
    Rectangle {
        anchors.fill: parent
        radius: Theme.shapeLarge
        color: Theme.surfaceContainer
        antialiasing: true
    }

    Rectangle {
        anchors.fill: parent
        anchors.margins: Theme.gap
        radius: Theme.shapeLarge
        color: Theme.surface
        border.color: Theme.outlineVariant
        border.width: 1
        clip: true

        Column {
            id: header
            x: Theme.gap
            y: Theme.gap
            width: Math.max(1, parent.width - Theme.gap * 2)
            spacing: Theme.gap

            Row {
                width: header.width
                height: Math.max(Theme.hit, backButton.height)

                IconButton {
                    id: backButton
                    objectName: "creditsBack"
                    iconName: "arrow_back"
                    label: (root.tab === 1 && root.openGroup >= 0) ? I18n.t("返回分类") : I18n.t("返回")
                    onClicked: {
                        if (root.tab === 1 && root.openGroup >= 0) root.openGroup = -1
                        else root.closeRequested()
                    }
                }
                CarText {
                    width: Math.max(1, header.width - backButton.width - cancelButton.width)
                    height: parent.height
                    leftPadding: Theme.gap / 2
                    verticalAlignment: Text.AlignVCenter
                    heading: true
                    text: root.activeGroup ? root.activeGroup.name : I18n.t("开发者与感谢")
                    elide: Text.ElideRight
                }
                CarButton {
                    id: cancelButton
                    objectName: "creditsCancel"
                    text: I18n.t("取消")
                    onClicked: root.cancelRequested()
                }
            }

            // M3 分段控件：胶囊底槽 + 两个等宽分段。
            Rectangle {
                id: segmented
                width: header.width
                height: 56 * Theme.scaleFactor
                radius: height / 2
                color: Theme.surfaceContainer
                border.width: 1
                border.color: Theme.outlineVariant

                Row {
                    anchors.fill: parent
                    anchors.margins: 5 * Theme.scaleFactor
                    spacing: 5 * Theme.scaleFactor

                    Repeater {
                        model: [I18n.t("向个人，团体与组织"), I18n.t("向开源")]
                        delegate: Rectangle {
                            id: segment
                            required property string modelData
                            required property int index
                            width: (segmented.width - 15 * Theme.scaleFactor) / 2
                            height: parent.height
                            radius: height / 2
                            color: root.tab === index ? root.groupColor : "transparent"
                            Behavior on color {
                                ColorAnimation { duration: 160; easing.type: Easing.OutCubic }
                            }
                            CarText {
                                anchors.centerIn: parent
                                text: segment.modelData
                                fontPixelSize: Theme.fontLabel
                                color: root.tab === index ? Theme.textOn(root.groupColor) : Theme.outline
                            }
                            MouseArea {
                                anchors.fill: parent
                                onClicked: {
                                    if (root.tab === segment.index) return
                                    root.tab = segment.index
                                    root.openGroup = -1
                                    pageFlick.contentY = 0
                                }
                            }
                        }
                    }
                }
            }
        }

        Flickable {
            id: pageFlick
            objectName: "creditsFlick"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: header.bottom
            anchors.bottom: parent.bottom
            anchors.margins: Theme.gap
            anchors.topMargin: Theme.gap / 2
            clip: true
            contentWidth: width
            contentHeight: Math.max(pageFlick.height, content.implicitHeight)
            boundsBehavior: Flickable.StopAtBounds
            flickableDirection: Flickable.VerticalFlick
            ScrollBar.vertical: ScrollBar {
                objectName: "creditsScrollBar"
                policy: ScrollBar.AsNeeded
                visible: pageFlick.contentHeight > pageFlick.height + 1
                implicitWidth: 12 * Theme.scaleFactor
                contentItem: Rectangle {
                    implicitWidth: 4 * Theme.scaleFactor
                    radius: Theme.shapeFull
                    color: Theme.outline
                }
            }

            Behavior on contentY { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }

            Column {
                id: content
                width: pageFlick.width
                spacing: Theme.gap

                CarText {
                    width: content.width
                    subdued: true
                    fontPixelSize: Theme.fontCaption
                    wrapMode: Text.Wrap
                    text: root.tab === 0
                          ? I18n.t("感谢参与开发、测试与素材创作的人，排名不分先后。")
                          : (root.activeGroup
                             ? I18n.t("共 COUNT 项，排名不分先后").replace("COUNT", String(root.activeGroup.items.length))
                             : I18n.t("按类别查看本项目所使用的第三方项目与数据来源，排名不分先后。"))
                }

                // ---------- 向个人，团体与组织：每类一张卡片 ----------
                Column {
                    id: peopleLayer
                    width: content.width
                    spacing: Theme.gap
                    // 一级切换用淡入，不用横向滑动：横向留给二级分类，两级都用同一种
                    // 方向会让人分不清自己退的是哪一层。
                    opacity: root.tab === 0 ? 1 : 0
                    visible: opacity > 0.01
                    Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }

                    Repeater {
                        model: root.peopleGroups
                        delegate: Rectangle {
                            id: peopleCard
                            required property var modelData
                            required property int index
                            width: content.width
                            height: peopleInner.implicitHeight + Theme.gap * 2
                            radius: Theme.shapeLarge
                            color: Theme.surfaceContainer
                            border.width: 1
                            border.color: Theme.outlineVariant

                            Column {
                                id: peopleInner
                                x: Theme.gap
                                y: Theme.gap
                                width: Math.max(1, peopleCard.width - Theme.gap * 2)
                                spacing: 0

                                Row {
                                    width: parent.width
                                    height: 44 * Theme.scaleFactor
                                    spacing: Theme.gap / 2
                                    // Row 会接管子项的 x，只能用 y 做垂直居中，
                                    // 在 Row 里写 anchors 会触发 QML 警告并抢布局。
                                    MaterialIcon {
                                        name: peopleCard.modelData.icon
                                        width: 22 * Theme.scaleFactor
                                        height: width
                                        y: (parent.height - height) / 2
                                        opacity: 0.85
                                    }
                                    CarText {
                                        height: parent.height
                                        verticalAlignment: Text.AlignVCenter
                                        text: peopleCard.modelData.name
                                        fontPixelSize: Theme.fontStrong
                                        color: peopleCard.modelData.color
                                    }
                                }

                                Repeater {
                                    model: peopleCard.modelData.rows
                                    delegate: Item {
                                        id: personRow
                                        required property var modelData
                                        required property int index
                                        width: peopleInner.width
                                        height: 64 * Theme.scaleFactor

                                        Rectangle {
                                            id: badge
                                            width: 40 * Theme.scaleFactor
                                            height: width
                                            anchors.left: parent.left
                                            anchors.verticalCenter: parent.verticalCenter
                                            radius: width / 2
                                            color: Qt.darker(peopleCard.modelData.color, 2.6)
                                            border.width: 1
                                            border.color: peopleCard.modelData.color
                                            CarText {
                                                anchors.centerIn: parent
                                                text: personRow.modelData.badge
                                                fontPixelSize: Theme.fontCaption
                                                color: peopleCard.modelData.color
                                            }
                                        }
                                        CarText {
                                            anchors.left: badge.right
                                            anchors.leftMargin: Theme.gap
                                            anchors.right: personTag.left
                                            anchors.rightMargin: Theme.gap
                                            anchors.verticalCenter: parent.verticalCenter
                                            text: personRow.modelData.name
                                            fontPixelSize: Theme.fontStrong
                                            color: Theme.foreground
                                            elide: Text.ElideRight
                                        }
                                        CarText {
                                            id: personTag
                                            anchors.right: parent.right
                                            anchors.verticalCenter: parent.verticalCenter
                                            text: personRow.modelData.tag
                                            fontPixelSize: Theme.fontCaption
                                            color: Theme.outline
                                        }
                                        Rectangle {
                                            visible: personRow.index < peopleCard.modelData.rows.length - 1
                                            anchors.left: badge.right
                                            anchors.leftMargin: Theme.gap
                                            anchors.right: parent.right
                                            anchors.bottom: parent.bottom
                                            height: 1
                                            color: Theme.outlineVariant
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // ---------- 向开源：网格 ↔ 分类列表（横向滑入滑出） ----------
                // 与设置里的二级页同一套手感：进入 240ms OutCubic 从右侧推入，
                // 返回时往右侧退。用两层叠放 + x 动画，而不是瞬间换内容。
                Item {
                    id: openSourceArea
                    width: content.width
                    opacity: root.tab === 1 ? 1 : 0
                    visible: opacity > 0.01
                    Behavior on opacity { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
                    // 高度跟随当前那一层。取两层最大值会在滑出后底部留一大片空白，
                    // 直接影响 Flickable 的 contentHeight。
                    height: root.openGroup < 0 ? gridLayer.implicitHeight : listLayer.implicitHeight
                    clip: true

                    Column {
                        id: gridLayer
                        width: parent.width
                        x: root.openGroup < 0 ? 0 : -width
                        // 完全滑出后不再参与命中测试，避免点穿到看不见的网格。
                        visible: x > -width + 1
                        Behavior on x { NumberAnimation { duration: 240; easing.type: Easing.OutCubic } }

                Grid {
                    id: groupGrid
                    width: parent.width
                    spacing: Theme.gap
                    // 宽屏两列、窄屏一列；不写死列数，避免 360 宽下挤成一条。
                    columns: Math.max(1, Math.floor((width + spacing) / (280 * Theme.scaleFactor + spacing)))
                    readonly property real cellWidth: Math.max(1, (width - spacing * (columns - 1)) / columns)

                    Repeater {
                        model: root.openSourceGroups
                        delegate: Rectangle {
                            id: groupTile
                            required property var modelData
                            required property int index
                            width: groupGrid.cellWidth
                            height: 104 * Theme.scaleFactor
                            radius: Theme.shapeMedium
                            color: Theme.surfaceContainer
                            border.width: 1
                            border.color: Theme.outlineVariant

                            Row {
                                anchors.fill: parent
                                anchors.margins: Theme.gap
                                spacing: Theme.gap / 2

                                Rectangle {
                                    width: 44 * Theme.scaleFactor
                                    height: width
                                    radius: Theme.shapeSmall
                                    y: (parent.height - height) / 2
                                    color: Qt.darker(groupTile.modelData.color, 2.8)
                                    MaterialIcon {
                                        anchors.centerIn: parent
                                        name: groupTile.modelData.icon
                                        width: 22 * Theme.scaleFactor
                                        height: width
                                    }
                                }

                                Column {
                                    width: Math.max(1, parent.width - 44 * Theme.scaleFactor - Theme.gap)
                                    y: (parent.height - height) / 2
                                    spacing: 2
                                    CarText {
                                        width: parent.width
                                        text: groupTile.modelData.name
                                        fontPixelSize: Theme.fontStrong
                                        color: Theme.foreground
                                        elide: Text.ElideRight
                                    }
                                    CarText {
                                        width: parent.width
                                        text: I18n.t("COUNT 项").replace("COUNT", String(groupTile.modelData.items.length))
                                        fontPixelSize: Theme.fontCaption
                                        color: Theme.outline
                                    }
                                }
                            }

                            MouseArea {
                                anchors.fill: parent
                                onClicked: {
                                    root.openGroup = groupTile.index
                                    pageFlick.contentY = 0
                                }
                            }
                        }
                    }
                }

                    }

                    Column {
                        id: listLayer
                        width: parent.width
                        x: root.openGroup >= 0 ? 0 : width
                        visible: x < width - 1
                        Behavior on x { NumberAnimation { duration: 240; easing.type: Easing.OutCubic } }

                // ---------- 向开源：某个分类下的条目 ----------
                Rectangle {
                    width: content.width
                    height: itemColumn.implicitHeight + Theme.gap * 2
                    radius: Theme.shapeLarge
                    color: Theme.surfaceContainer
                    border.width: 1
                    border.color: Theme.outlineVariant

                    Column {
                        id: itemColumn
                        x: Theme.gap
                        y: Theme.gap
                        width: Math.max(1, parent.width - Theme.gap * 2)
                        spacing: 0

                        Repeater {
                            model: root.activeGroup ? root.activeGroup.items : []
                            delegate: Item {
                                id: creditRow
                                required property var modelData
                                required property int index
                                width: itemColumn.width
                                height: 78 * Theme.scaleFactor

                                Column {
                                    anchors.left: parent.left
                                    anchors.right: licenseBadge.left
                                    anchors.rightMargin: Theme.gap
                                    anchors.verticalCenter: parent.verticalCenter
                                    spacing: 2

                                    CarText {
                                        width: parent.width
                                        text: creditRow.modelData.name
                                        fontPixelSize: Theme.fontStrong
                                        color: Theme.foreground
                                        elide: Text.ElideRight
                                    }
                                    CarText {
                                        width: parent.width
                                        // 版本与用途同一行：Row 里两个 elide 文本在窄屏下
                                        // 互相挤压，直接拼成一句更稳。
                                        text: (creditRow.modelData.version !== "—"
                                               ? creditRow.modelData.version + " · " : "")
                                              + creditRow.modelData.note
                                        fontPixelSize: Theme.fontCaption
                                        color: Theme.outline
                                        elide: Text.ElideRight
                                    }
                                }

                                Rectangle {
                                    id: licenseBadge
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: licenseText.implicitWidth + Theme.gap
                                    height: 26 * Theme.scaleFactor
                                    radius: height / 2
                                    color: Qt.rgba(root.groupColor.r, root.groupColor.g, root.groupColor.b, 0.14)
                                    border.width: 1
                                    border.color: Qt.rgba(root.groupColor.r, root.groupColor.g, root.groupColor.b, 0.5)
                                    CarText {
                                        id: licenseText
                                        anchors.centerIn: parent
                                        text: creditRow.modelData.license
                                        fontPixelSize: Theme.fontCaption
                                        color: root.groupColor
                                    }
                                }

                                Rectangle {
                                    visible: creditRow.index < (root.activeGroup ? root.activeGroup.items.length - 1 : 0)
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.bottom: parent.bottom
                                    height: 1
                                    color: Theme.outlineVariant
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
