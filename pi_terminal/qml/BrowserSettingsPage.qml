import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「浏览器」设置页：偏好 / 过滤 / Cookie 三段。
//
// 内容来自 Main.qml 里三个内联 Component（browserPrefsPage / browserAdblockPage /
// browserCookiePage），按 docs/design/settings-design-system.md 重排：
// - 根是 Item，只把 segments / currentIndex / segmentActivated 交给 SettingsPage 顶栏；
// - 段内只有 SettingsSection（标题在卡外）+ SettingsRow；输入框用「标题行 + 整行 CarField」块，
//   不再把输入框塞进 SettingsRow 的右侧槽；
// - 状态一律进 value/valueColor，不再写成标题下面的灰小字；
// - 搜索引擎 / 订阅 / Cookie 三个列表改成 Repeater + SettingsRow：滚动交给 SettingsPage，
//   页内不再出现 ListView（规范禁止页内自带滚动容器）。
//
// 2026-12 收口：所有文字按钮改成行尾图标（SettingsRowAction），
// 输入类操作从「标题行 + 输入框 + 按钮行」压成「标题行（右端带动作）+ 输入框」。
//
// 所有 viperBrowser.* 的读写与旧页面逐条对应：同样的 key、同样的方法、同样的清空时机。
Item {
    id: page
    objectName: "browserSettingsPage"

    // 宿主窗口。本页不需要调宿主方法，留着是为了和其他分类页的接入点写法一致。
    property var hostWindow: null
    property real uiScale: 1

    // 「清除全部 Cookie」是批量删除、删完不可恢复：就地展开一次确认。
    property bool confirmingCookieClear: false

    // 主页地址保存后的短暂反馈：图标换成对勾，1 秒后复原。
    property bool homeSaved: false

    // 输入框点一下要弹虚拟键盘：由宿主接这个信号转给 screenKeyboard。
    signal keyboardRequested()

    readonly property var segments: [
        { key: "prefs",   title: I18n.t("偏好"), icon: "s_language", component: prefsSegment },
        { key: "adblock", title: I18n.t("过滤"), icon: "s_filter", component: filtersSegment },
        { key: "cookie",  title: "Cookie", icon: "s_cookie", component: cookieSegment }
    ]
    property alias currentIndex: segmented.currentIndex
    signal segmentActivated(int index)

    implicitHeight: segmented.implicitHeight

    // ---------- 偏好段用到的派生值 ----------
    // 启动行为四档，下标就是写进 preferences.startupMode 的值。
    readonly property var startupOptions: [
        { index: 0, label: I18n.t("打开主页") },
        { index: 1, label: I18n.t("打开空白页") },
        { index: 2, label: I18n.t("打开新标签页") },
        { index: 3, label: I18n.t("恢复上次会话") }
    ]
    // 与旧 ComboBox 的 currentIndex 同一套夹取：越界值一律落到 0。
    readonly property int startupMode:
        Math.max(0, Math.min(3, Number(viperBrowser.preferences.startupMode) || 0))
    readonly property string startupLabel: startupOptions[startupMode].label

    // Cookie 一行能放下的摘要：域名 + 路径 + 两个安全标记。
    function cookieLabel(cookie) {
        const domain = String(cookie.domain === undefined ? "" : cookie.domain)
        const path = String(cookie.path === undefined ? "" : cookie.path)
        const bits = [domain + (path !== "" && path !== "/" ? path : "")]
        if (cookie.secure)
            bits.push(I18n.t("安全"))
        if (cookie.httpOnly)
            bits.push(I18n.t("仅HTTP"))
        return bits.join(" · ")
    }

    Timer {
        id: homeSaveTimer
        interval: 1100
        onTriggered: page.homeSaved = false
    }

    SettingsSegmented {
        id: segmented
        objectName: "browserSegmented"
        width: page.width
        segments: page.segments
    }

    // ---------- 段一：偏好 ----------
    Component {
        id: prefsSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("主页")
                iconName: "s_language"

                // 保存动作收到标题行右端：原来它单独占一行，光「保存」两个字就吃掉 48px。
                SettingsRow {
                    objectName: "browserHomeRow"
                    iconName: "s_language"
                    title: I18n.t("主页网址")
                    SettingsRowAction {
                        objectName: "browserHomeSave"
                        iconName: page.homeSaved ? "s_check" : "s_save"
                        color: page.homeSaved ? Theme.pastel : Theme.onSurfaceVariant
                        highlight: page.homeSaved
                        label: I18n.t("保存")
                        // 空地址存了也没用：这是唯一该变灰的情况。
                        enabled: browserHomePage.text.length > 0
                        onClicked: {
                            viperBrowser.setPreference("homePage", browserHomePage.text)
                            page.homeSaved = true
                            homeSaveTimer.restart()
                        }
                    }
                }
                // 输入框独占整行：SettingsRow 的右侧槽最多占一半宽，放不下地址框。
                Item {
                    width: parent.width
                    height: browserHomePage.implicitHeight + Theme.gap * 2

                    CarField {
                        id: browserHomePage
                        objectName: "browserHomePage"
                        x: Theme.gap
                        y: Theme.gap
                        width: parent.width - Theme.gap * 2
                        placeholderText: "https://…"
                        Accessible.name: I18n.t("主页网址")
                        text: viperBrowser.preferences.homePage
                        onKeyboardRequested: page.keyboardRequested()
                        onAccepted: {
                            viperBrowser.setPreference("homePage", text)
                            page.homeSaved = true
                            homeSaveTimer.restart()
                            focus = false
                        }
                    }
                }
            }

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("启动与浏览")
                iconName: "s_play"

                // 四档原来平铺成一排按钮；现在收成一行下拉，点开才展开。
                SettingsRow {
                    objectName: "browserStartupRow"
                    iconName: "s_play"
                    title: I18n.t("启动时")
                    SettingsPopupSelect {
                        objectName: "browserStartupSelect"
                        label: I18n.t("启动时")
                        options: page.startupOptions
                        currentIndex: page.startupMode
                        onActivated: function(index) {
                            viperBrowser.setPreference("startupMode", index)
                        }
                    }
                }

                // 八项站点权限：旧页面是 CheckBox，这里换成行内 Switch，写回的 key 不变。
                SettingsRow {
                    showDivider: true
                    iconName: "s_code"
                    title: "JavaScript"
                    Switch {
                        objectName: "browserPrefJavascript"
                        checked: !!viperBrowser.preferences.javascript
                        Accessible.name: "JavaScript"
                        onClicked: viperBrowser.setPreference("javascript", checked)
                    }
                }
                SettingsRow {
                    showDivider: true
                    iconName: "s_image"
                    title: I18n.t("自动加载图片")
                    Switch {
                        objectName: "browserPrefImages"
                        checked: !!viperBrowser.preferences.images
                        Accessible.name: I18n.t("自动加载图片")
                        onClicked: viperBrowser.setPreference("images", checked)
                    }
                }
                SettingsRow {
                    showDivider: true
                    iconName: "s_cookie"
                    title: I18n.t("启用 Cookie")
                    Switch {
                        objectName: "browserPrefCookies"
                        checked: !!viperBrowser.preferences.cookies
                        Accessible.name: I18n.t("启用 Cookie")
                        onClicked: viperBrowser.setPreference("cookies", checked)
                    }
                }
                SettingsRow {
                    showDivider: true
                    iconName: "s_share"
                    title: I18n.t("允许第三方 Cookie")
                    Switch {
                        objectName: "browserPrefThirdPartyCookies"
                        checked: !!viperBrowser.preferences.thirdPartyCookies
                        Accessible.name: I18n.t("允许第三方 Cookie")
                        onClicked: viperBrowser.setPreference("thirdPartyCookies", checked)
                    }
                }
                SettingsRow {
                    showDivider: true
                    iconName: "s_trash"
                    title: I18n.t("关闭时清除 Cookie")
                    Switch {
                        objectName: "browserPrefSessionCookies"
                        checked: !!viperBrowser.preferences.sessionCookies
                        Accessible.name: I18n.t("关闭时清除 Cookie")
                        onClicked: viperBrowser.setPreference("sessionCookies", checked)
                    }
                }
                SettingsRow {
                    showDivider: true
                    iconName: "s_shield"
                    title: I18n.t("发送 Do Not Track")
                    Switch {
                        objectName: "browserPrefDoNotTrack"
                        checked: !!viperBrowser.preferences.doNotTrack
                        Accessible.name: I18n.t("发送 Do Not Track")
                        onClicked: viperBrowser.setPreference("doNotTrack", checked)
                    }
                }
                SettingsRow {
                    showDivider: true
                    iconName: "s_filter"
                    title: I18n.t("启用广告过滤")
                    Switch {
                        objectName: "browserPrefAdBlock"
                        checked: !!viperBrowser.preferences.adBlock
                        Accessible.name: I18n.t("启用广告过滤")
                        onClicked: viperBrowser.setPreference("adBlock", checked)
                    }
                }
                SettingsRow {
                    showDivider: true
                    iconName: "s_tab"
                    title: I18n.t("后台打开新标签")
                    Switch {
                        objectName: "browserPrefBackgroundTabs"
                        checked: !!viperBrowser.preferences.backgroundTabs
                        Accessible.name: I18n.t("后台打开新标签")
                        onClicked: viperBrowser.setPreference("backgroundTabs", checked)
                    }
                }

                SettingsRow {
                    showDivider: true
                    iconName: "s_storage"
                    title: I18n.t("浏览缓存")
                    SettingsRowAction {
                        objectName: "browserClearCache"
                        iconName: "s_trash"
                        label: I18n.t("清除")
                        onClicked: viperBrowser.clearCache()
                    }
                }
            }

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("搜索引擎")
                iconName: "s_search"

                // 「新增引擎」不再单独占一行按钮：＋ 收到标题行右端，输入框紧随其后。
                SettingsRow {
                    iconName: "s_search"
                    title: I18n.t("自定义引擎")
                    SettingsRowAction {
                        objectName: "searchEngineAdd"
                        iconName: "s_add"
                        label: I18n.t("添加")
                        // 模板里必须带 %s，否则加了也搜不出结果：沿用旧页面的可点条件。
                        enabled: searchEngineName.text.length > 0
                                 && searchEngineTemplate.text.indexOf("%s") >= 0
                        onClicked: if (viperBrowser.addSearchEngine(searchEngineName.text,
                                                                    searchEngineTemplate.text)) {
                            searchEngineName.text = ""
                            searchEngineTemplate.text = ""
                        }
                    }
                }
                Item {
                    width: parent.width
                    height: engineColumn.implicitHeight + Theme.gap * 2

                    ColumnLayout {
                        id: engineColumn
                        x: Theme.gap
                        y: Theme.gap
                        width: parent.width - Theme.gap * 2
                        spacing: Theme.gap / 2

                        CarField {
                            id: searchEngineName
                            objectName: "searchEngineName"
                            Layout.fillWidth: true
                            placeholderText: I18n.t("名称")
                            Accessible.name: I18n.t("搜索引擎名称")
                            onKeyboardRequested: page.keyboardRequested()
                        }
                        CarField {
                            id: searchEngineTemplate
                            objectName: "searchEngineTemplate"
                            Layout.fillWidth: true
                            placeholderText: "https://…?q=%s"
                            Accessible.name: I18n.t("查询地址模板")
                            onKeyboardRequested: page.keyboardRequested()
                        }
                    }
                }

                // 默认项用行首图标标出来，行尾只留「设为默认 / 删除」，窄屏也放得下。
                Repeater {
                    model: viperBrowser.searchEngines
                    delegate: SettingsRow {
                        required property var modelData
                        required property int index

                        showDivider: true
                        iconName: modelData.default ? "s_check_circle" : "s_search"
                        title: modelData.name
                        value: modelData.query
                        // 行尾只留图标：一列引擎里每行都拖两个文字按钮太吵。
                        SettingsRowAction {
                            objectName: "searchEngineDefault" + index
                            iconName: "s_check"
                            label: I18n.t("设为默认")
                            visible: !modelData.default
                            onClicked: viperBrowser.setDefaultSearchEngine(modelData.name)
                        }
                        SettingsRowAction {
                            objectName: "searchEngineRemove" + index
                            iconName: "s_trash"
                            label: I18n.t("删除")
                            enabled: viperBrowser.searchEngines.length > 1
                            onClicked: viperBrowser.removeSearchEngine(modelData.name)
                        }
                    }
                }
            }

            // 旧页面用一长句解释「为什么没有允许弹窗的开关」，这里压成一句后果说明。
            SettingsHint {
                text: I18n.t("链接一律开新标签")
            }
        }
    }

    // ---------- 段二：过滤 ----------
    Component {
        id: filtersSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("订阅规则")
                iconName: "s_filter"

                SettingsRow {
                    iconName: "s_link"
                    title: I18n.t("订阅地址")
                    SettingsRowAction {
                        objectName: "subscriptionAdd"
                        iconName: "s_add"
                        label: I18n.t("添加订阅")
                        enabled: filterSubscriptionUrl.text.length > 0
                        onClicked: {
                            viperBrowser.installSubscription(filterSubscriptionUrl.text)
                            filterSubscriptionUrl.text = ""
                        }
                    }
                }
                Item {
                    width: parent.width
                    height: subscriptionColumn.implicitHeight + Theme.gap * 2

                    ColumnLayout {
                        id: subscriptionColumn
                        x: Theme.gap
                        y: Theme.gap
                        width: parent.width - Theme.gap * 2
                        spacing: Theme.gap / 2

                        CarField {
                            id: filterSubscriptionUrl
                            objectName: "filterSubscriptionUrl"
                            Layout.fillWidth: true
                            placeholderText: "https://…"
                            Accessible.name: I18n.t("订阅地址")
                            onKeyboardRequested: page.keyboardRequested()
                        }
                    }
                }

                // 数量与「更新全部规则」并到一行：状态值在左、动作在右。
                SettingsRow {
                    objectName: "subscriptionSummary"
                    showDivider: true
                    iconName: "s_database"
                    title: I18n.t("规则库")
                    value: viperBrowser.subscriptions.length + I18n.t(" 项")
                    SettingsRowAction {
                        objectName: "subscriptionUpdateAll"
                        iconName: "s_refresh"
                        label: I18n.t("更新全部规则")
                        onClicked: viperBrowser.updateSubscriptions()
                    }
                }

                Repeater {
                    model: viperBrowser.subscriptions
                    delegate: SettingsRow {
                        required property var modelData
                        required property int index

                        showDivider: true
                        iconName: "s_link"
                        title: modelData.name
                        // URL 是内容（管理订阅要看地址），不是开关状态，保留。
                        value: modelData.url
                        Switch {
                            objectName: "subscriptionEnable" + index
                            checked: !!modelData.enabled
                            Accessible.name: I18n.t("启用订阅")
                            onClicked: viperBrowser.toggleSubscription(index)
                        }
                        SettingsRowAction {
                            objectName: "subscriptionRemove" + index
                            iconName: "s_trash"
                            label: I18n.t("删除")
                            onClicked: viperBrowser.removeSubscription(index)
                        }
                    }
                }
            }
        }
    }

    // ---------- 段三：Cookie ----------
    Component {
        id: cookieSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("手动添加")
                iconName: "s_add"

                SettingsRow {
                    iconName: "s_cookie"
                    title: I18n.t("Cookie 数据")
                    SettingsRowAction {
                        objectName: "cookieAdd"
                        iconName: "s_add"
                        label: I18n.t("添加")
                        enabled: cookieRaw.text.length > 0 && cookieOrigin.text.length > 0
                        onClicked: if (viperBrowser.setCookie(cookieRaw.text, cookieOrigin.text))
                                       cookieRaw.text = ""
                    }
                }
                Item {
                    width: parent.width
                    height: cookieColumn.implicitHeight + Theme.gap * 2

                    ColumnLayout {
                        id: cookieColumn
                        x: Theme.gap
                        y: Theme.gap
                        width: parent.width - Theme.gap * 2
                        spacing: Theme.gap / 2

                        CarField {
                            id: cookieRaw
                            objectName: "cookieRaw"
                            Layout.fillWidth: true
                            placeholderText: I18n.t("Cookie 原始值")
                            onKeyboardRequested: page.keyboardRequested()
                        }
                        CarField {
                            id: cookieOrigin
                            objectName: "cookieOrigin"
                            Layout.fillWidth: true
                            placeholderText: "https://example.com"
                            Accessible.name: I18n.t("来源站点")
                            onKeyboardRequested: page.keyboardRequested()
                        }
                    }
                }
            }

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("站点 Cookie")
                iconName: "s_cookie"

                SettingsRow {
                    objectName: "cookieSummary"
                    iconName: "s_database"
                    title: I18n.t("已存 Cookie")
                    value: viperBrowser.cookies.length + I18n.t(" 项")
                    SettingsRowAction {
                        objectName: "cookieClear"
                        iconName: "s_trash"
                        label: I18n.t("清除全部")
                        // 批量删除不可恢复：图标不着红，但必须先展开一次确认。
                        enabled: viperBrowser.cookies.length > 0
                        onClicked: page.confirmingCookieClear = true
                    }
                }
                SettingsRow {
                    objectName: "cookieClearConfirmRow"
                    visible: page.confirmingCookieClear
                    showDivider: true
                    danger: true
                    iconName: "s_warning"
                    title: I18n.t("清除全部 Cookie？")
                    SettingsRowAction {
                        objectName: "cookieClearConfirm"
                        iconName: "s_check"
                        label: I18n.t("清除")
                        onClicked: {
                            viperBrowser.clearCookies()
                            page.confirmingCookieClear = false
                        }
                    }
                    SettingsRowAction {
                        objectName: "cookieClearCancel"
                        iconName: "s_close"
                        label: I18n.t("取消")
                        onClicked: page.confirmingCookieClear = false
                    }
                }

                Repeater {
                    model: viperBrowser.cookies
                    delegate: SettingsRow {
                        required property var modelData
                        required property int index

                        showDivider: true
                        iconName: "s_cookie"
                        title: modelData.name
                        value: page.cookieLabel(modelData)
                        SettingsRowAction {
                            objectName: "cookieRemove" + index
                            iconName: "s_trash"
                            label: I18n.t("删除")
                            onClicked: viperBrowser.deleteCookie(index)
                        }
                    }
                }
            }
        }
    }
}
