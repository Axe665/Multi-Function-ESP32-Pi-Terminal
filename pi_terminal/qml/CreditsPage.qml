import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「开源与致谢」二级页。
//
// 形态参考 AOSP 的「法律信息」与 GNOME 的 Credits：一页纵向滚到底，
// 分组标题 + 行，不堆圆角卡片。许可证只标 SPDX 标识，按授权族上色——
// 扫一眼能看出这台设备用了哪几类授权（GPL 族蓝、Apache 橙、MIT 绿、BSD 紫）。
//
// 收录原则不变：来源与授权可确认的才写；仓库缺许可证文本属于分发问题，
// 记在 docs/THIRD-PARTY-CREDITS.md，这里不用「未确认」占位。
RightSlidePage {
    id: root
    objectName: "creditsPage"

    // 兼容宿主：AboutDevicePage 用它把彩蛋入口一并收回。
    signal cancelRequested()

    // ---- 向个人，团体与组织：开发者 / 致谢者 / 素材与内容创作者 ----
    property var peopleGroups: [
        {
            key: "developers", name: I18n.t("开发者"), icon: "developer_board", color: "#4c9dff",
            rows: [
                // 2026-12-02：开发者名单改为 GitHub 账号形式（保留 @ 前缀，便于对上仓库）。
                // badge 取首字符，与原来中文姓氏取姓的做法一致。
                { name: "@Axe665", badge: "A", tag: I18n.t("开发") },
                { name: "@SomaRia-Meta", badge: "S", tag: I18n.t("开发") },
                { name: "@2644573550-code", badge: "2", tag: I18n.t("开发") },
                { name: "@gggitj", badge: "G", tag: I18n.t("开发") }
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
                { name: "mbedTLS", version: I18n.t("固件侧"), license: "Apache-2.0", note: I18n.t("模块 TLS 与协议向量") }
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
                { name: I18n.t("百度"), version: "—", license: I18n.t("服务条款"), note: I18n.t("浏览器默认首页与搜索") },
                { name: "timeapi.io", version: "—", license: I18n.t("公开服务"), note: I18n.t("网络校时") },
                { name: "Cloudflare", version: "—", license: I18n.t("服务条款"), note: I18n.t("网络校时备选") },
                { name: "best-fan/iptv-sources", version: "—", license: I18n.t("第三方聚合"), note: I18n.t("网络电视源（非官方授权，仅个人使用）") },
                { name: I18n.t("网易云音乐"), version: "—", license: I18n.t("服务条款"), note: I18n.t("在线音乐内容") }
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

    // SPDX 标识 → 颜色。同一授权族用同一个色，跨分组也能横向比较。
    function licenseColor(id) {
        const k = String(id || "").toLowerCase()
        if (k.indexOf("lgpl") >= 0 || k.indexOf("gpl") >= 0) return "#4c9dff"
        if (k.indexOf("apache") >= 0) return "#ff9d37"
        if (k.indexOf("mit") >= 0) return "#4fd4a4"
        if (k.indexOf("bsd") >= 0) return "#8f7bff"
        if (k.indexOf("isc") >= 0 || k.indexOf("zlib") >= 0) return "#27b7c5"
        return Theme.outline
    }
    function versionText() {
        return Qt.application.version !== "" ? Qt.application.version : "—"
    }

    Rectangle {
        anchors.fill: parent
        radius: Theme.shapeLarge
        color: Theme.surfaceContainer
        antialiasing: true
    }

    Flickable {
        anchors.fill: parent
        anchors.margins: Theme.gap
        clip: true
        contentWidth: width
        contentHeight: column.implicitHeight
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        ColumnLayout {
            id: column
            width: parent.width
            spacing: Theme.gap

            // ---- 返回 ----
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                IconButton {
                    objectName: "creditsBack"
                    iconName: "arrow_back"
                    label: I18n.t("返回")
                    // 现在这一页默认是游戏，列表是从游戏里点「查看致谢」进来的：
                    // 返回就是回游戏，关页由游戏的「退出」负责。
                    onClicked: breakout.opened = true
                }
                CarText { Layout.fillWidth: true; heading: true; text: I18n.t("开源与致谢"); elide: Text.ElideRight }
            }

            // ---- 应用信息 ----
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: Theme.gap / 2
                spacing: Theme.gap
                Rectangle {
                    Layout.preferredWidth: 64 * Theme.scaleFactor
                    Layout.preferredHeight: width
                    radius: Theme.shapeMedium
                    color: Qt.darker(Theme.accent, 2.4)
                    border.width: 1
                    border.color: Qt.lighter(Theme.accent, 1.2)
                    MaterialIcon {
                        anchors.centerIn: parent
                        width: 32 * Theme.scaleFactor; height: width
                        name: "settings"; light: true
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    CarText {
                        Layout.fillWidth: true
                        text: "Multi-Function ESP32 Pi Terminal"
                        fontPixelSize: Theme.fontStrong
                        elide: Text.ElideRight
                    }
                    CarText {
                        Layout.fillWidth: true
                        text: I18n.t("版本") + " " + root.versionText()
                        fontPixelSize: Theme.fontCaption
                        color: Theme.outline
                    }
                    CarText {
                        Layout.fillWidth: true
                        text: I18n.t("本机使用的开源组件与本机开发人员，排名不分先后。各组件按自己的许可证分发。")
                        fontPixelSize: Theme.fontCaption
                        color: Theme.outline
                        wrapMode: Text.Wrap
                    }
                }
            }

            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.outlineVariant }

            // ---- 本机开发 ----
            Repeater {
                model: root.peopleGroups
                delegate: ColumnLayout {
                    id: peopleGroup
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 0

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: Theme.gap / 2
                        Layout.bottomMargin: 4
                        spacing: Theme.gap / 2
                        MaterialIcon {
                            Layout.preferredWidth: 16 * Theme.scaleFactor
                            Layout.preferredHeight: 16 * Theme.scaleFactor
                            name: peopleGroup.modelData.icon; light: true
                        }
                        CarText {
                            Layout.fillWidth: true
                            text: peopleGroup.modelData.name
                            fontPixelSize: Theme.fontLabel
                            color: Theme.outline
                        }
                        CarText {
                            text: peopleGroup.modelData.rows.length + I18n.t(" 人")
                            fontPixelSize: Theme.fontCaption
                            color: Theme.outline
                        }
                    }

                    Repeater {
                        model: peopleGroup.modelData.rows
                        delegate: Item {
                            required property var modelData
                            Layout.fillWidth: true
                            Layout.preferredHeight: 52 * Theme.scaleFactor

                            RowLayout {
                                anchors.fill: parent
                                spacing: Theme.gap
                                Rectangle {
                                    Layout.preferredWidth: 36 * Theme.scaleFactor
                                    Layout.preferredHeight: width
                                    radius: width / 2
                                    color: Qt.darker(peopleGroup.modelData.color, 2.4)
                                    border.color: Qt.lighter(peopleGroup.modelData.color, 1.2)
                                    CarText {
                                        anchors.centerIn: parent
                                        text: modelData.badge
                                        fontPixelSize: Theme.fontLabel
                                    }
                                }
                                CarText {
                                    Layout.fillWidth: true
                                    text: modelData.name
                                    fontPixelSize: Theme.fontLabel
                                    elide: Text.ElideRight
                                }
                                CarText {
                                    text: modelData.tag
                                    fontPixelSize: Theme.fontCaption
                                    color: Theme.outline
                                }
                            }
                            Rectangle {
                                anchors.bottom: parent.bottom
                                width: parent.width
                                height: 1
                                color: Theme.outlineVariant
                            }
                        }
                    }
                }
            }

            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.outlineVariant }

            // ---- 开源软件 ----
            CarText {
                Layout.fillWidth: true
                Layout.topMargin: Theme.gap / 2
                text: I18n.t("开源软件")
                fontPixelSize: Theme.fontLabel
                color: Theme.outline
            }
            CarText {
                Layout.fillWidth: true
                text: I18n.t("SPDX 标识对应各自的许可证；LGPL 族蓝色、Apache 橙色、MIT 绿色、BSD 紫色。")
                fontPixelSize: Theme.fontCaption
                color: Theme.outline
                wrapMode: Text.Wrap
            }

            Repeater {
                model: root.openSourceGroups
                delegate: ColumnLayout {
                    id: osGroup
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 0

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: Theme.gap
                        Layout.bottomMargin: 4
                        spacing: Theme.gap / 2
                        MaterialIcon {
                            Layout.preferredWidth: 16 * Theme.scaleFactor
                            Layout.preferredHeight: 16 * Theme.scaleFactor
                            name: osGroup.modelData.icon; light: true
                        }
                        CarText {
                            Layout.fillWidth: true
                            text: osGroup.modelData.name
                            fontPixelSize: Theme.fontLabel
                        }
                        CarText {
                            text: osGroup.modelData.items.length + I18n.t(" 项")
                            fontPixelSize: Theme.fontCaption
                            color: Theme.outline
                        }
                    }

                    Repeater {
                        model: osGroup.modelData.items
                        delegate: Item {
                            required property var modelData
                            Layout.fillWidth: true
                            Layout.preferredHeight: 44 * Theme.scaleFactor

                            RowLayout {
                                anchors.fill: parent
                                spacing: Theme.gap / 2
                                CarText {
                                    Layout.fillWidth: true
                                    text: modelData.name
                                    fontPixelSize: Theme.fontLabel
                                    elide: Text.ElideRight
                                }
                                CarText {
                                    Layout.preferredWidth: 88 * Theme.scaleFactor
                                    horizontalAlignment: Text.AlignRight
                                    text: modelData.version
                                    fontPixelSize: Theme.fontCaption
                                    color: Theme.outline
                                    elide: Text.ElideRight
                                }
                                Rectangle {
                                    Layout.preferredWidth: 96 * Theme.scaleFactor
                                    Layout.preferredHeight: 22 * Theme.scaleFactor
                                    radius: 4
                                    color: Qt.darker(root.licenseColor(modelData.license), 1.6)
                                    CarText {
                                        anchors.centerIn: parent
                                        text: modelData.license
                                        fontPixelSize: 11 * Theme.scaleFactor
                                    }
                                }
                            }
                            Rectangle {
                                anchors.bottom: parent.bottom
                                width: parent.width
                                height: 1
                                color: Theme.outlineVariant
                            }
                        }
                    }
                }
            }

            CarText {
                Layout.fillWidth: true
                Layout.topMargin: Theme.gap
                Layout.bottomMargin: Theme.gap
                text: I18n.t("完整许可证文本见仓库 docs/THIRD-PARTY-CREDITS.md。")
                fontPixelSize: Theme.fontCaption
                color: Theme.outline
                wrapMode: Text.Wrap
            }
        }
    }

    // 依赖打砖块：砖块就是上面这份 openSourceGroups，数据同源，
    // 改致谢不会让游戏里留下已删组件。
    CreditsBreakout {
        id: breakout
        anchors.fill: parent
        z: 60
        groups: root.openSourceGroups
        // 游戏里的「退出」= 关整个致谢页，回到关于本机。
        // 这里不要写 root.open = false：open 绑定在宿主上，直接赋值会破坏绑定，
        // 下一次宿主把它置 true 时页面再也不会打开。
        onClosed: { root.forceActiveFocus(); root.closeRequested() }
    }

    // 页面一打开就进游戏；致谢列表退居二线，从游戏的「查看致谢」进。
    onOpenChanged: {
        if (open) Qt.callLater(function() { breakout.startFrom(root.openSourceGroups) })
        else breakout.opened = false
    }
}
