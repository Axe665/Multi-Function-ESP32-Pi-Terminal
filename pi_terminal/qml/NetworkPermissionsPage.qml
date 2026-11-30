import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「联网权限」二级页：分类卡片 → 详情（三小类 + 策略）。
//
// 结构：
// - 一级：四张分类卡片（连接状态 / 媒体联网 / 系统联网 / 策略与应用），
//   样式照抄「设置」应用的分类卡片（图标圆 + 标题 + 副标题 + chevron，2 列自适应）。
// - 二级：点卡片后从右侧滑入详情层（与 RightSlidePage 同一套动画：
//   x 从 width 到 0，240ms OutCubic，duration 直接取页面自身的 slideDuration）；
//   详情顶部有返回箭头，分类内容仍用 SettingsGroup，不另造视觉。
//
// 数据模型（重要）：
// - 本页只编辑草稿（draftApps / moduleDraft），保存必须点“保存”并重验管理员 PIN；
//   保存经 NetworkPolicyController → Polkit/pkexec → root helper 写 root 策略。
// - 媒体/系统联网的开关写的是同一份 draft（page.updateApp），不是 networkGate 的
//   运行期 setter。原因：networkGate.setFeatureEnabledFromUi 会立即改运行期策略、
//   绕过 PIN 重验，而保存成功后 networkPolicy.apply 又会把运行期状态覆盖回策略值，
//   两条写路径会互相打回，表现为“点了没反应”。draft → 保存是页面既有模型。
// - 连接状态（networkGate 的 internetReachable/reason/interfaceReady/moduleLinkReady/
//   inFlight）只读展示，不放开关；总闸编辑仍在设置主页的 NetworkPermissions 分区。
RightSlidePage {
    id: page
    objectName: "networkPermissionsPage"
    // 屏幕键盘：联网权限页是二级页，键盘由 Main 统一持有；
    // 页面只发信号，避免自己拿到键盘对象后和全局避让打架。
    signal keyboardRequested()

    property var draftApps: []
    property bool dirty: false
    property string saveStatus: ""
    property bool saving: false
    property var moduleCards: []
    property var moduleDraft: []
    // 0 = 一级卡片；1 连接状态；2 媒体联网；3 系统联网；4 策略与应用。
    property int section: 0

    // 详情层滑入/滑出时长：直接复用本页 RightSlidePage 的 slideDuration（240），
    // 不新造一套动画参数。
    readonly property real detailDuration: page.slideDuration

    // 一级卡片：图标/配色沿用设置应用卡片已有的那组 accentColor。
    // 桌宠这一项只在彩蛋开启后出现：没开彩蛋的人不该看到"桌宠"三个字。
    property bool petEnabled: false
    readonly property var categories: {
        const list = [
            { icon: "wifi", color: "#35a9ff",
              title: I18n.t("连接状态"), subtitle: I18n.t("可达性、接口与在途请求") },
            { icon: "volume_up", color: "#5ec9a0",
              title: I18n.t("媒体联网"), subtitle: I18n.t("音乐、电视、天气") },
            { icon: "schedule", color: "#8f7bff",
              title: I18n.t("系统联网"), subtitle: I18n.t("校时、更新、模型建议与浏览器") },
            { icon: "public", color: "#4c9dff",
              title: I18n.t("策略与应用"), subtitle: I18n.t("联网策略、保存与第三方模块") }
        ]
        if (page.petEnabled)
            list.push({ icon: "pets", color: "#ff9d37",
                        title: I18n.t("桌宠"), subtitle: I18n.t("模型与资源下载") })
        return list
    }

    // 媒体/系统联网的 app id 与 networkPolicy.apps 一致（time 不是 timesync）。
    readonly property var mediaAppIds: ["music", "tv", "weather"]
    readonly property var systemAppIds: ["time", "updates", "advice", "browser"]
    readonly property var mediaApps: collectApps(page.mediaAppIds)
    readonly property var systemApps: collectApps(page.systemAppIds)

    // 屏宽一半以上才排两列；1024×600 下为 2 列。
    readonly property int categoryColumns: page.width >= 560 * Theme.scaleFactor ? 2 : 1

    function categoryTitle(index) {
        if (index === 1) return I18n.t("连接状态")
        if (index === 2) return I18n.t("媒体联网")
        if (index === 3) return I18n.t("系统联网")
        if (index === 4) return I18n.t("策略与应用")
        return I18n.t("联网权限")
    }



    // 从 draftApps 里按 id 顺序取现有项；策略未加载时返回空数组，
    // 详情页据此显示「策略未加载」而不是摆一排点了没反应的开关。
    function collectApps(ids) {
        const out = []
        if (!ids || !page.draftApps) return out
        for (let i = 0; i < ids.length; ++i) {
            for (let j = 0; j < page.draftApps.length; ++j) {
                if (String(page.draftApps[j].id) === ids[i]) {
                    out.push(page.draftApps[j])
                    break
                }
            }
        }
        return out
    }

    // 连接状态来自 networkGate（运行期镜像）。QML 测试上下文不注册它，
    // 用 typeof 保护并显式访问各属性（动态 [name] 不建立绑定依赖），
    // 缺省按「未知 / 不可达」展示，不让绑定抛 ReferenceError。
    function gateValue(name, fallback) {
        if (typeof networkGate === "undefined" || !networkGate) return fallback
        if (name === "internetReachable") return networkGate.internetReachable
        if (name === "reason") return networkGate.reason
        if (name === "interfaceReady") return networkGate.interfaceReady
        if (name === "moduleLinkReady") return networkGate.moduleLinkReady
        if (name === "inFlight") return networkGate.inFlight
        if (name === "enabled") return networkGate.enabled
        return fallback
    }

    function refreshModuleCards() {
        moduleCards = (typeof connectionManager !== "undefined")
            ? connectionManager.cards.slice() : []
        if (!dirty) resetModuleDraft()
    }

    function resetModuleDraft() {
        const out = []
        for (let i = 0; i < moduleCards.length; ++i) {
            const card = moduleCards[i]
            const networkApi = String(card.networkApi || "none")
            const fileApi = String(card.fileApi || "none")
            if (networkApi !== "broker" && fileApi !== "home-read") continue
            const id = String(card.packageId || "")
            if (id === "") continue
            out.push({
                packageId: id,
                instance: String(card.instance || ""),
                title: String(card.title || id),
                networkApi: networkApi,
                fileApi: fileApi,
                network: networkPolicy.moduleNetworkEnabled(id),
                file: networkPolicy.moduleFileEnabled(id)
            })
        }
        moduleDraft = out
    }

    function updateModule(packageId, key, value) {
        const next = []
        for (let i = 0; i < moduleDraft.length; ++i) {
            const row = moduleDraft[i]
            if (row.packageId !== packageId) { next.push(row); continue }
            const updated = Object.assign({}, row)
            updated[key] = value
            next.push(updated)
        }
        moduleDraft = next
        dirty = true
        saveStatus = ""
    }

    width: parent ? parent.width : 0
    height: parent ? parent.height : 0

    Shortcut {
        sequence: "Escape"
        enabled: page.open && !adminPinDialog.opened
        // 二级详情里按 Escape 先回分类列表，再按一次才关页。
        onActivated: {
            if (page.section > 0) page.section = 0
            else page.closeRequested()
        }
    }

    onOpenChanged: {
        if (open) {
            if (!sessionManager.isAdmin) { page.closeRequested(); return }
            page.section = 0
            pageFlick.contentY = 0
            page.resetDraft()
            page.refreshModuleCards()
            networkPolicy.refresh()
        } else {
            page.section = 0
            if (adminPinDialog.opened) adminPinDialog.close()
        }
    }

    Connections {
        target: networkPolicy
        function onChanged() {
            if (!page.dirty) page.resetDraft()
        }
    }

    Connections {
        target: (typeof connectionManager !== "undefined") ? connectionManager : null
        function onCardsChanged() { page.refreshModuleCards() }
    }

    function copyApps(source) {
        const out = []
        if (!source) return out
        for (let i = 0; i < source.length; ++i) {
            const app = source[i]
            out.push({ id: String(app.id), name: String(app.name), enabled: !!app.enabled })
        }
        return out
    }

    function resetDraft() {
        draftApps = copyApps(networkPolicy.apps)
        resetModuleDraft()
        dirty = false
        saveStatus = networkPolicy.loaded ? "" : I18n.t("策略文件缺失或损坏：当前全部拒绝，保存后生效。")
    }

    function updateApp(appId, enabled) {
        const next = copyApps(draftApps)
        for (let i = 0; i < next.length; ++i) {
            if (next[i].id !== appId) continue
            if (enabled !== undefined) next[i].enabled = enabled
            break
        }
        draftApps = next
        dirty = true
        saveStatus = ""
    }

    function iconFor(appId) {
        if (appId === "browser") return "public"
        if (appId === "tv") return "tv"
        if (appId === "weather") return "wb_cloudy"
        if (appId === "time") return "schedule"
        if (appId === "music") return "volume_up"
        if (appId === "updates") return "download"
        if (appId === "advice") return "auto_awesome"
        return "apps"
    }

    // 文档 §0.1-9「联网策略由 root helper 写入」+ 审计 P2「保存时同步等 pkexec，
    // 界面冻结最长 13 s」：
    // networkPolicy.save() 是同步 Q_INVOKABLE（src/net/NetworkPolicyController.cpp
    // 里 waitForStarted(5000)+waitForFinished(8000)），QML 单线程，阻塞期间事件循环
    // 不转。src/ 是别人的域，不能改成信号驱动，所以这里只做 QML 侧能做到的部分：
    //   1) 点保存后**先**把 saving=true（按钮变「保存中…」且禁用）和提示写进界面，
    //      再让出一次事件循环去执行阻塞调用——旧实现里这两行和阻塞调用在同一个
    //      同步块里，界面根本没机会重绘，看起来就是"点了没反应，然后突然好了"；
    //   2) 保存期间禁止重复提交（pkexec 不能并发跑两次）。
    // 为什么不按审计建议"用 Timer 轮询 saving"：阻塞的是 GUI 线程，定时器在冻结
    // 期间根本不会触发，轮询只能看到进入前/返回后的两个值；真正异步要等 C++ 侧
    // 把 save() 拆成异步，属 src/ 域，不在本次 QML 修复范围内。
    Timer {
        id: saveTimer
        interval: 50          // 一帧多点，保证「保存中…」先画出来
        repeat: false
        onTriggered: page.commit()
    }

    // UI 入口：先把状态画出来，再进阻塞调用。
    function requestSave() {
        if (page.saving) return
        page.saving = true
        page.saveStatus = I18n.t("保存中…")
        saveTimer.restart()
    }

    // 真正落盘的同步实现。保持同步语义：网络策略页的 QML 用例在直接调用本函数
    // 之后立刻断言后端已收到保存请求，不能把阻塞体挪进异步回调。
    function commit() {
        if (!page.saving) page.saving = true
        const result = networkPolicy.save(page.draftApps, page.moduleDraft, adminPinField.text)
        page.saving = false
        if (result.ok) {
            adminPinField.text = ""
            adminPinDialog.close()
            page.resetDraft()
            page.saveStatus = I18n.t("策略已保存并生效")
        } else {
            page.saveStatus = String(result.error || I18n.t("保存失败"))
            if (String(result.code) === "AUTH_FAILED" || String(result.code) === "RATE_LIMITED")
                adminPinField.text = ""
        }
    }

    // 外层直角底把设置页彻底盖住；圆角交给内层面板画。
    Rectangle {
        anchors.fill: parent
        radius: Theme.shapeLarge
        color: Theme.surfaceContainer
        antialiasing: true
    }

    Rectangle {
        id: panel
        anchors.fill: parent
        anchors.margins: Theme.gap
        radius: Theme.shapeLarge
        color: Theme.surface
        border.color: Theme.outlineVariant
        border.width: 1
        clip: true

        // ---------------------------------------------------------- 标题栏
        Column {
            id: panelColumn
            x: Theme.gap
            y: Theme.gap
            width: Math.max(1, parent.width - Theme.gap * 2)
            spacing: Theme.gap / 2

            Row {
                width: panelColumn.width
                height: Math.max(Theme.hit, backButton.height)
                spacing: Theme.gap / 2

                IconButton {
                    id: backButton
                    objectName: "networkPermissionsBack"
                    iconName: "arrow_back"
                    label: I18n.t("返回")
                    onClicked: page.closeRequested()
                }
                CarText {
                    width: Math.max(1, panelColumn.width - backButton.width
                                         - saveButton.implicitWidth - Theme.gap)
                    height: parent.height
                    verticalAlignment: Text.AlignVCenter
                    heading: true
                    text: I18n.t("联网权限")
                    elide: Text.ElideRight
                }
                CarButton {
                    iconName: "save"
                    compact: true
                    id: saveButton
                    objectName: "networkPolicySave"
                    text: page.saving ? I18n.t("保存中…") : I18n.t("保存策略")
                    accent: true
                    enabled: !page.saving && page.dirty
                    onClicked: {
                        adminPinField.text = ""
                        adminPinDialog.open()
                    }
                }
            }

            CarText {
                width: panelColumn.width
                visible: page.saveStatus !== ""
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontCaption
                // 「保存中…」是进行态，不用警告色；结果才分成功/失败。
                color: page.saving
                       ? Theme.outline
                       : (page.saveStatus === I18n.t("策略已保存并生效") ? Theme.accent : Theme.warning)
                text: page.saveStatus
            }
        }

        // ---------------------------------------------------------- 一级：分类卡片
        Flickable {
            id: pageFlick
            objectName: "networkPermissionsFlick"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: panelColumn.bottom
            anchors.bottom: parent.bottom
            anchors.margins: Theme.gap
            anchors.topMargin: Theme.gap / 2
            clip: true
            contentWidth: width
            contentHeight: pageColumn.height
            boundsBehavior: Flickable.StopAtBounds
            flickableDirection: Flickable.VerticalFlick
            ScrollBar.vertical: ScrollBar {
                policy: ScrollBar.AsNeeded
                implicitWidth: 12 * Theme.scaleFactor
                contentItem: Rectangle {
                    implicitWidth: 4 * Theme.scaleFactor
                    radius: Theme.shapeFull
                    color: Theme.outline
                }
            }

            Column {
                id: pageColumn
                width: pageFlick.width
                spacing: Theme.gap

                GridLayout {
                    width: pageColumn.width
                    columns: page.categoryColumns
                    columnSpacing: Theme.gap
                    rowSpacing: Theme.gap

                    Repeater {
                        objectName: "networkCategoryRepeater"
                        model: page.categories

                        delegate: Rectangle {
                            id: categoryCard
                            required property var modelData
                            required property int index
                            objectName: "networkCategoryCard_" + (categoryCard.index + 1)
                            Layout.fillWidth: true
                            Layout.preferredHeight: 132 * Theme.scaleFactor
                            radius: Theme.shapeLarge
                            color: cardMouse.containsMouse ? Theme.surfaceContainerHigh : Theme.surface
                            border.width: 1
                            border.color: cardMouse.containsMouse ? Theme.accent : Theme.outlineVariant

                            RowLayout {
                                anchors.fill: parent
                                anchors.margins: Theme.gap
                                spacing: Theme.gap

                                Rectangle {
                                    Layout.preferredWidth: 48 * Theme.scaleFactor
                                    Layout.preferredHeight: Layout.preferredWidth
                                    radius: width / 2
                                    color: Qt.darker(categoryCard.modelData.color, 2.1)
                                    border.color: Qt.lighter(categoryCard.modelData.color, 1.15)
                                    MaterialIcon {
                                        anchors.centerIn: parent
                                        width: 25 * Theme.scaleFactor
                                        height: width
                                        name: categoryCard.modelData.icon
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
                                        text: categoryCard.modelData.title
                                    }
                                    CarText {
                                        Layout.fillWidth: true
                                        fontPixelSize: Theme.fontCaption
                                        color: Theme.outline
                                        // 单行省略：这张卡在隐藏页里会被钳到 240 宽，
                                        // 两行换行会让 SettingsGroup 的计算高度跨过
                                        // 收敛阈值，1024×600 的 UI 审计会报 polish loop。
                                        elide: Text.ElideRight
                                        maximumLineCount: 1
                                        text: categoryCard.modelData.subtitle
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
                                onClicked: page.section = categoryCard.index + 1
                            }
                        }
                    }
                }

                // 保存入口在标题栏；这里只补一句草稿状态，避免用户改完不知道要保存。
                CarText {
                    width: pageColumn.width
                    visible: page.dirty
                    wrapMode: Text.Wrap
                    fontPixelSize: Theme.fontCaption
                    color: Theme.warning
                    text: I18n.t("有未保存的修改：点右上「保存策略」并验证管理员 PIN 后生效。")
                }

                // 部署状态：helper 没装时保存一定失败，先在页面上说清楚。
                CarText {
                    width: pageColumn.width
                    wrapMode: Text.Wrap
                    fontPixelSize: Theme.fontCaption
                    color: networkPolicy.helperInstalled ? Theme.outline : Theme.warning
                    text: networkPolicy.helperInstalled
                          ? I18n.t("策略写入：已安装 helper，保存时只需验证管理员 PIN（系统认证已在安装时完成）。")
                          : I18n.t("策略写入：未安装 net-policy-helper，保存会失败。请先安装后再试。")
                }
            }
        }

        // ---------------------------------------------------------- 二级：详情层
        // 与外层 RightSlidePage 同一套动画：x 在 width 与 0 之间，240ms OutCubic。
        // 不设 visible：停在 x=width 时整块在页面右边界外，等价于隐藏，
        // 又不会在返回的瞬间把滑出动画吃掉。
        Item {
            id: detailPane
            objectName: "networkPermissionsDetail"
            z: 20
            width: panel.width
            height: panel.height
            x: page.section > 0 ? 0 : width
            Behavior on x {
                NumberAnimation {
                    duration: page.detailDuration
                    easing.type: Easing.OutCubic
                }
            }

            Rectangle {
                anchors.fill: parent
                radius: Theme.shapeLarge
                color: Theme.surface
                border.color: Theme.outlineVariant
                border.width: 1
                clip: true
            }

            Column {
                id: detailColumn
                x: Theme.gap
                y: Theme.gap
                width: Math.max(1, parent.width - Theme.gap * 2)
                spacing: Theme.gap / 2

                Row {
                    width: detailColumn.width
                    height: Math.max(Theme.hit, categoryBack.height)
                    spacing: Theme.gap / 2

                    IconButton {
                        id: categoryBack
                        objectName: "networkCategoryBack"
                        iconName: "arrow_back"
                        label: I18n.t("返回")
                        onClicked: page.section = 0
                    }
                    CarText {
                        width: Math.max(1, detailColumn.width - categoryBack.width
                                             - detailSave.implicitWidth - Theme.gap)
                        height: parent.height
                        verticalAlignment: Text.AlignVCenter
                        heading: true
                        text: page.categoryTitle(page.section)
                        elide: Text.ElideRight
                    }
                    CarButton {
                        iconName: "save"
                        compact: true
                        id: detailSave
                        objectName: "networkPolicySaveDetail"
                        text: page.saving ? I18n.t("保存中…") : I18n.t("保存策略")
                        accent: true
                        enabled: !page.saving && page.dirty
                        onClicked: {
                            adminPinField.text = ""
                            adminPinDialog.open()
                        }
                    }
                }

                CarText {
                    width: detailColumn.width
                    visible: page.saveStatus !== ""
                    wrapMode: Text.Wrap
                    fontPixelSize: Theme.fontCaption
                    color: page.saving
                           ? Theme.outline
                           : (page.saveStatus === I18n.t("策略已保存并生效") ? Theme.accent : Theme.warning)
                    text: page.saveStatus
                }
            }

            Flickable {
                id: detailFlick
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: detailColumn.bottom
                anchors.bottom: parent.bottom
                anchors.margins: Theme.gap
                anchors.topMargin: Theme.gap / 2
                clip: true
                contentWidth: width
                contentHeight: detailContent.height
                boundsBehavior: Flickable.StopAtBounds
                flickableDirection: Flickable.VerticalFlick
                ScrollBar.vertical: ScrollBar {
                    policy: ScrollBar.AsNeeded
                    implicitWidth: 12 * Theme.scaleFactor
                    contentItem: Rectangle {
                        implicitWidth: 4 * Theme.scaleFactor
                        radius: Theme.shapeFull
                        color: Theme.outline
                    }
                }

                Column {
                    id: detailContent
                    width: detailFlick.width
                    spacing: Theme.gap

                    // ------------------------------------------------ 1 连接状态（只读）
                    SettingsGroup {
                        objectName: "networkCategoryStatus"
                        visible: page.section === 1
                        width: detailContent.width
                        iconName: "wifi"
                        accentColor: "#35a9ff"
                        title: I18n.t("连接状态")
                        subtitle: I18n.t("只读状态，不提供开关")

                        Column {
                            width: parent.width
                            spacing: Theme.gap / 2

                            RowLayout {
                                width: parent.width
                                spacing: Theme.gap / 2
                                MaterialIcon {
                                    Layout.preferredWidth: Theme.icon
                                    Layout.preferredHeight: Theme.icon
                                    name: page.gateValue("internetReachable", false) ? "public" : "link_off"
                                    light: true
                                }
                                CarText {
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    text: page.gateValue("internetReachable", false)
                                          ? I18n.t("互联网可达")
                                          : I18n.t("互联网不可达")
                                    color: page.gateValue("internetReachable", false) ? Theme.accent : Theme.warning
                                }
                            }

                            // reason 是「联网被拒原因」的唯一证据：拒绝时由
                            // NetworkGate::allow() 写入，这里原样展示，不翻译不加工。
                            Column {
                                width: parent.width
                                spacing: 2 * Theme.scaleFactor
                                CarText {
                                    width: parent.width
                                    fontPixelSize: Theme.fontCaption
                                    color: Theme.outline
                                    text: I18n.t("当前限制原因")
                                }
                                CarText {
                                    width: parent.width
                                    wrapMode: Text.Wrap
                                    fontPixelSize: Theme.fontNote
                                    color: page.gateValue("reason", "") !== "" ? Theme.warning : Theme.outline
                                    // reason 已是可读英文/中文串（如 "feature disabled: advice"），
                                    // 空串表示最近没有拒绝。
                                    text: page.gateValue("reason", "") !== ""
                                          ? page.gateValue("reason", "")
                                          : I18n.t("最近没有被拒绝的请求")
                                }
                            }

                            Rectangle {
                                width: parent.width
                                height: 1
                                color: Theme.outlineVariant
                            }

                            Repeater {
                                model: [
                                    { label: I18n.t("接口就绪"), value: page.gateValue("interfaceReady", false) },
                                    { label: I18n.t("模块链路就绪"), value: page.gateValue("moduleLinkReady", false) }
                                ]
                                delegate: RowLayout {
                                    required property var modelData
                                    width: detailContent.width - Theme.gap * 2
                                    spacing: Theme.gap / 2
                                    CarText {
                                        Layout.fillWidth: true
                                        text: modelData.label
                                        fontPixelSize: Theme.fontNote
                                    }
                                    CarText {
                                        text: modelData.value ? I18n.t("已开启") : I18n.t("已关闭")
                                        fontPixelSize: Theme.fontNote
                                        color: modelData.value ? Theme.accent : Theme.outline
                                    }
                                }
                            }

                            RowLayout {
                                width: parent.width
                                spacing: Theme.gap / 2
                                CarText {
                                    Layout.fillWidth: true
                                    text: I18n.t("联网总闸")
                                    fontPixelSize: Theme.fontNote
                                }
                                CarText {
                                    text: page.gateValue("enabled", false) ? I18n.t("已开启") : I18n.t("已关闭")
                                    fontPixelSize: Theme.fontNote
                                    color: page.gateValue("enabled", false) ? Theme.accent : Theme.warning
                                }
                            }

                            RowLayout {
                                width: parent.width
                                spacing: Theme.gap / 2
                                CarText {
                                    Layout.fillWidth: true
                                    text: I18n.t("在途请求")
                                    fontPixelSize: Theme.fontNote
                                }
                                CarText {
                                    text: String(page.gateValue("inFlight", 0))
                                    fontPixelSize: Theme.fontNote
                                    color: page.gateValue("inFlight", 0) > 0 ? Theme.warning : Theme.outline
                                }
                            }

                            CarText {
                                width: parent.width
                                wrapMode: Text.Wrap
                                fontPixelSize: Theme.fontCaption
                                subdued: true
                                text: I18n.t("只读状态；总闸在设置主页「联网权限」里，各功能开关修改后点保存生效。")
                            }
                        }
                    }

                    // ------------------------------------------------ 2 媒体联网
                    SettingsGroup {
                        objectName: "networkCategoryMedia"
                        visible: page.section === 2
                        width: detailContent.width
                        iconName: "volume_up"
                        accentColor: "#5ec9a0"
                        title: I18n.t("媒体联网")
                        subtitle: I18n.t("音乐、电视、天气")

                        Column {
                            width: parent.width
                            spacing: Theme.gap / 2

                            Repeater {
                                model: page.mediaApps
                                delegate: Column {
                                    id: mediaRow
                                    required property var modelData
                                    width: parent.width
                                    spacing: 4 * Theme.scaleFactor

                                    RowLayout {
                                        width: parent.width
                                        spacing: Theme.gap / 2
                                        MaterialIcon {
                                            Layout.preferredWidth: 24 * Theme.scaleFactor
                                            Layout.preferredHeight: 24 * Theme.scaleFactor
                                            name: page.iconFor(String(mediaRow.modelData.id))
                                            light: true
                                        }
                                        CarText {
                                            Layout.fillWidth: true
                                            text: I18n.t(String(mediaRow.modelData.name))
                                            elide: Text.ElideRight
                                        }
                                        Switch {
                                            // 每个 app 只出现一个开关实例（按分类摆放），
                                            // objectName 与旧版一致，测试按 id 找得到。
                                            objectName: "netPolicyApp_" + String(mediaRow.modelData.id)
                                            checked: !!mediaRow.modelData.enabled
                                            // draft 是唯一真值：保存后 networkPolicy.apply
                                            // 再回来刷新；直接调 networkGate 的 setter 会被保存覆盖。
                                            onClicked: page.updateApp(String(mediaRow.modelData.id), checked)
                                        }
                                    }

                                    Rectangle {
                                        width: parent.width
                                        height: 1
                                        color: Theme.outlineVariant
                                    }
                                }
                            }

                            CarText {
                                width: parent.width
                                visible: page.mediaApps.length === 0
                                wrapMode: Text.Wrap
                                fontPixelSize: Theme.fontCaption
                                color: Theme.warning
                                text: I18n.t("策略未加载，暂时无法修改开关。")
                            }
                        }
                    }

                    // ------------------------------------------------ 3 系统联网
                    SettingsGroup {
                        objectName: "networkCategorySystem"
                        visible: page.section === 5
                        width: detailContent.width
                        iconName: "pets"
                        accentColor: "#ff9d37"
                        title: I18n.t("桌宠")
                        subtitle: I18n.t("下载宠物模型与资源")

                        Column {
                            width: parent.width
                            spacing: Theme.gap / 2

                            RowLayout {
                                width: parent.width
                                spacing: Theme.gap / 2
                                Column {
                                    Layout.fillWidth: true
                                    spacing: 2
                                    CarText { text: I18n.t("允许桌宠联网"); width: parent.width }
                                    CarText {
                                        width: parent.width
                                        text: I18n.t("关闭后桌宠只使用本地已有的模型与素材，不再下载新资源。")
                                        subdued: true
                                        fontPixelSize: Theme.fontCaption
                                        wrapMode: Text.Wrap
                                    }
                                }
                                Switch {
                                    objectName: "petNetworkSwitch"
                                    checked: typeof networkGate !== "undefined" && networkGate
                                             ? networkGate.petAllowed : false
                                    onToggled: if (typeof networkGate !== "undefined" && networkGate)
                                                   networkGate.setPetAllowedFromUi(checked)
                                }
                            }
                        }

                    }

                    SettingsGroup {
                        visible: page.section === 3
                        width: detailContent.width
                        iconName: "schedule"
                        accentColor: "#8f7bff"
                        title: I18n.t("系统联网")
                        subtitle: I18n.t("校时、更新、模型建议与浏览器")

                        Column {
                            width: parent.width
                            spacing: Theme.gap / 2

                            Repeater {
                                model: page.systemApps
                                delegate: Column {
                                    id: systemRow
                                    required property var modelData
                                    width: parent.width
                                    spacing: 4 * Theme.scaleFactor

                                    RowLayout {
                                        width: parent.width
                                        spacing: Theme.gap / 2
                                        MaterialIcon {
                                            Layout.preferredWidth: 24 * Theme.scaleFactor
                                            Layout.preferredHeight: 24 * Theme.scaleFactor
                                            name: page.iconFor(String(systemRow.modelData.id))
                                            light: true
                                        }
                                        CarText {
                                            Layout.fillWidth: true
                                            text: I18n.t(String(systemRow.modelData.name))
                                            elide: Text.ElideRight
                                        }
                                        Switch {
                                            objectName: "netPolicyApp_" + String(systemRow.modelData.id)
                                            checked: !!systemRow.modelData.enabled
                                            onClicked: page.updateApp(String(systemRow.modelData.id), checked)
                                        }
                                    }

                                    Rectangle {
                                        width: parent.width
                                        height: 1
                                        color: Theme.outlineVariant
                                    }
                                }
                            }

                            CarText {
                                width: parent.width
                                visible: page.systemApps.length === 0
                                wrapMode: Text.Wrap
                                fontPixelSize: Theme.fontCaption
                                color: Theme.warning
                                text: I18n.t("策略未加载，暂时无法修改开关。")
                            }
                        }
                    }

                    // ------------------------------------------------ 4 策略与应用
                    SettingsGroup {
                        objectName: "networkCategoryPolicy"
                        visible: page.section === 4
                        width: detailContent.width
                        iconName: "public"
                        accentColor: "#4c9dff"
                        title: I18n.t("联网策略")
                        subtitle: I18n.t("默认拒绝；只有管理员保存后才生效")

                        Column {
                            width: parent.width
                            spacing: Theme.gap / 2

                            CarText {
                                width: parent.width
                                wrapMode: Text.Wrap
                                fontPixelSize: Theme.fontCaption
                                subdued: true
                                text: I18n.t("开启后允许访问公网、局域网与链路本地地址（模块链路、边/云模型都走这条）；其余目标一律拒绝。")
                            }

                            RowLayout {
                                width: parent.width
                                spacing: Theme.gap / 2
                                Item { Layout.fillWidth: true }
                                CarButton {
                                    iconName: "save"
                                    compact: true
                                    objectName: "networkPolicySaveInline"
                                    text: page.saving ? I18n.t("保存中…") : I18n.t("保存策略")
                                    accent: true
                                    enabled: !page.saving && page.dirty
                                    onClicked: {
                                        adminPinField.text = ""
                                        adminPinDialog.open()
                                    }
                                }
                            }

                            // 逐项开关已按媒体/系统分类摆放（每个 app 只有一个开关实例），
                            // 这里不再重复一份全量列表，避免同一开关出现两处。
                            CarText {
                                width: parent.width
                                wrapMode: Text.Wrap
                                fontPixelSize: Theme.fontCaption
                                subdued: true
                                text: I18n.t("逐项开关在「媒体联网」「系统联网」分类里；这里只管保存与第三方模块。")
                            }

                            CarText {
                                width: parent.width
                                wrapMode: Text.Wrap
                                fontPixelSize: Theme.fontCaption
                                subdued: true
                                text: I18n.t("修改联网策略需要当前管理员 PIN；失败按登录限速与锁定计数处理。")
                            }
                        }
                    }

                    SettingsGroup {
                        objectName: "networkCategoryModules"
                        visible: page.section === 4 && page.moduleDraft.length > 0
                        width: detailContent.width
                        iconName: "extension"
                        accentColor: "#8f7bff"
                        title: I18n.t("第三方应用")
                        subtitle: I18n.t("按模块授权公网/文件；保存后生效")

                        Column {
                            width: parent.width
                            spacing: Theme.gap / 2

                            CarText {
                                width: parent.width
                                wrapMode: Text.Wrap
                                fontPixelSize: Theme.fontCaption
                                subdued: true
                                text: I18n.t("与内置应用一起经管理员 PIN 保存。模块仍只能访问公网；文件访问为家目录只读、本包数据可写。")
                            }

                            Repeater {
                                model: page.moduleDraft
                                delegate: Column {
                                    id: moduleRow
                                    required property var modelData
                                    width: parent.width
                                    spacing: 4 * Theme.scaleFactor

                                    RowLayout {
                                        width: parent.width
                                        spacing: Theme.gap / 2
                                        MaterialIcon {
                                            Layout.preferredWidth: 24 * Theme.scaleFactor
                                            Layout.preferredHeight: 24 * Theme.scaleFactor
                                            name: "extension"
                                            light: true
                                        }
                                        Column {
                                            Layout.fillWidth: true
                                            spacing: 2 * Theme.scaleFactor
                                            CarText {
                                                width: parent.width
                                                text: moduleRow.modelData.title
                                                elide: Text.ElideRight
                                            }
                                            CarText {
                                                width: parent.width
                                                text: moduleRow.modelData.packageId
                                                fontPixelSize: Theme.fontCaption
                                                subdued: true
                                                elide: Text.ElideMiddle
                                            }
                                        }
                                        Switch {
                                            objectName: "netPolicyModule_" + moduleRow.modelData.packageId
                                            visible: moduleRow.modelData.networkApi === "broker"
                                            checked: moduleRow.modelData.network
                                            onClicked: page.updateModule(moduleRow.modelData.packageId,
                                                                         "network", checked)
                                        }
                                    }

                                    RowLayout {
                                        width: parent.width
                                        visible: String(moduleRow.modelData.fileApi) === "home-read"
                                        spacing: Theme.gap / 2
                                        CarText {
                                            Layout.fillWidth: true
                                            text: I18n.t("文件访问（家目录只读）")
                                            fontPixelSize: Theme.fontCaption
                                            subdued: true
                                            wrapMode: Text.Wrap
                                        }
                                        Switch {
                                            objectName: "filePolicyModule_" + moduleRow.modelData.packageId
                                            checked: moduleRow.modelData.file
                                            onClicked: page.updateModule(moduleRow.modelData.packageId,
                                                                         "file", checked)
                                        }
                                    }

                                    Rectangle {
                                        width: parent.width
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

    Popup {
        id: adminPinDialog
        objectName: "networkPolicyAdminPinDialog"
        parent: Overlay.overlay
        // 键盘可见时上移，避免弹窗里的输入框被挡。
        x: parent ? (parent.width - width) / 2 : 0
        y: {
            const host = parent ? parent.Window.window : null
            const kb = host ? host.virtualKeyboard : null
            const centered = parent ? Math.max(0, (parent.height - height) / 2) : 0
            if (!host || !kb || !kb.visible) return centered
            return Math.max(0, Math.min(centered, host.height - kb.y - height - Theme.gap))
        }
        modal: true
        dim: true
        closePolicy: Popup.CloseOnEscape
        padding: Theme.gap
        width: Math.min(420 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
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
                heading: true
                text: I18n.t("验证管理员 PIN")
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontCaption
                subdued: true
                text: I18n.t("保存后立即生效；连续失败会按登录策略锁定。")
            }
            CarField {
                id: adminPinField
                kind: "pin"
                Layout.fillWidth: true
                placeholderText: I18n.t("管理员 PIN")
                echoMode: TextInput.Password
                inputMethodHints: Qt.ImhDigitsOnly | Qt.ImhNoPredictiveText
                onKeyboardRequested: page.keyboardRequested()
                // 交给 requestSave()：先渲染「保存中…」再进阻塞的 pkexec 调用。
                onAccepted: page.requestSave()
            }
            // 保存失败时把原因直接显示在弹窗里：pkexec/helper 的错误不会再让
            // 用户面对一个"输入 PIN 之后没反应"的弹窗。
            CarText {
                Layout.fillWidth: true
                visible: adminPinDialog.opened && page.saveStatus !== ""
                text: page.saveStatus
                color: page.saving ? Theme.outline : Theme.warning
                fontPixelSize: Theme.fontCaption
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Item { Layout.fillWidth: true }
                CarButton {
                    objectName: "networkPolicyPinCancel"
                    text: I18n.t("取消")
                    onClicked: adminPinDialog.close()
                    compact: true
                    iconName: "close"
                }
                CarButton {
                    iconName: "save"
                    compact: true
                    objectName: "networkPolicyPinConfirm"
                    text: page.saving ? I18n.t("保存中…") : I18n.t("确认保存")
                    accent: true
                    enabled: !page.saving && adminPinField.text.length >= 6
                    onClicked: page.requestSave()
                }
            }
        }
    }
}
