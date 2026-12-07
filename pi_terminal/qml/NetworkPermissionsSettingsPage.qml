import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「网络 → 权限」段（2026-12-02 按 docs/design/settings-design-system.md 重做）。
//
// 位置与形态：
// - 本文件是「网络」分类里「权限」那一段的内容，由 SettingsSegmented 直接装进
//   设置页右栏（Main.qml 的 networkPermissionPage 组件换成本类型即可），
//   不再套 RightSlidePage、不再有自己的页头与返回箭头。
// - 结构一律 SettingsSection + SettingsRow + SettingsHint，没有 SettingsGroup
//   那套 36px 圆图标 + 副标题卡片头。
//
// 数据模型（沿用旧 NetworkPermissionsPage，勿改）：
// - 总闸走 networkGate.setEnabledFromUi()，立即生效、不需要 PIN；关闭前就地确认。
// - 音乐/电视/天气/校时/更新/建议/浏览器这七项开关编辑的是**草稿**
//   （draftApps ← networkPolicy.apps），点保存并重验管理员 PIN 后才写 root 策略。
//   不直接调 gate 的 setter：那会绕过 PIN 重验，而且保存成功后 applyToGate()
//   又按策略回灌，两条写路径互相打回，表现就是"点了没反应"。
// - 第三方模块（broker 联网 / 家目录只读）同样进草稿（moduleDraft），随保存一起写。
// - 保存是异步的：networkPolicy.saveAsync() 立即返回，管理员 PIN 重验走
//   KdfClient 子进程、写盘走 QProcess::finished，结果经 saveFinished 回传。
//   本页只负责「置忙 → 等信号 → 显示结果」，不再用定时器抢一帧遮盖，
//   也不会再出现「点了没反应、13 秒后突然好了」。
//
// 反馈收敛：旧实现把保存结果同时画在标题栏、详情页头、PIN 弹窗三处。这里只留
// 两处——保存分组下的状态行（结果）+ PIN 弹窗里的错误行（重开后追因）。
//
// 2026-12-03：「连接状态」只读 5 行已搬到网络分类的「边与云/连通性」段
// （EdgeCloudSettings.qml）。本页只剩「联网控制」（总闸 + 应用开关 + 第三方 +
// 保存）与「桌宠」（petEnabled 才出现）两个分组。
//
// 文案：复述控件名的说明一律删；后果不直观的压到一句并配 SettingsHint；
// 不可用的项不写"不可用"，直接 enabled: false 交给 SettingsRow 变灰。
Item {
    id: page
    objectName: "networkPermissionsSettingsPage"

    // ---- 兼容旧接线（Main.qml 原来给 NetworkPermissions 传/接的东西）----
    // 分栏后页面没有自己的页头，这个属性保留但不生效；manageRequested 也保留，
    // 但本页已经包含全部内容，不再跳独立整页。
    property bool headerVisible: false
    signal manageRequested()
    // PIN 输入框只发信号，键盘对象归宿主（Main）管，避免和全局避让打架。
    signal keyboardRequested()
    // 弹窗关掉后请宿主把键盘收回去（否则键盘会停在已关闭的输入框上）。
    signal keyboardDismissed()

    // 桌宠条目只在彩蛋开启后才出现：由宿主传 win.petEasterEggEnabled。
    // 不传时保持 false，没开彩蛋的人看不到"桌宠"三个字。
    property bool petEnabled: false

    // ---- 草稿与保存状态（属性名沿用旧页，GUI 审计/单测按这些名字取）----
    property var draftApps: []
    property bool dirty: false
    property string saveStatus: ""
    property bool saveOk: false
    property bool saving: false
    property var moduleCards: []
    property var moduleDraft: []
    // 总闸关闭的行内二次确认。
    property bool confirmingOff: false

    // 媒体/系统联网的 app id 与 networkPolicy.apps 一致（time 不是 timesync）。
    readonly property var mediaAppIds: ["music", "tv", "weather"]
    readonly property var systemAppIds: ["time", "updates", "advice", "browser"]
    readonly property var mediaApps: collectApps(page.mediaAppIds)
    readonly property var systemApps: collectApps(page.systemAppIds)

    readonly property bool isAdmin: sessionManager.isAdmin
    readonly property bool canEdit: page.isAdmin && !page.saving

    // 唯一的保存结果文案：成功/失败都在这里，不再各处重复一份。
    // 策略没读出来时补一句：文件缺失（首次运行）与文件损坏是两种状态，
    // NetworkPolicyController::loaded 只表示"读盘成功"，不能拿来当结论。
    readonly property string loadHint: networkPolicy.loaded ? ""
        : (networkPolicy.lastError !== ""
           ? I18n.t("策略损坏，全部拒绝") : I18n.t("尚未写入系统策略"))
    readonly property string statusText: page.saveStatus !== ""
        ? page.saveStatus : page.loadHint
    readonly property bool statusOk: page.saveOk && page.saveStatus !== ""
    // 只有真正损坏/保存失败才走警示色；"尚未写入"是首次运行的正常状态。
    readonly property bool statusWarning: page.saveStatus !== ""
        ? !page.statusOk
        : (networkPolicy.lastError !== "")
    // PIN 弹窗里只追保存失败的因，不把"尚未写入"当成验证错误。
    readonly property bool pinError: adminPinDialog.opened
                                     && page.saveStatus !== "" && !page.statusOk

    implicitHeight: body.implicitHeight

    // ------------------------------------------------------------------ 数据

    // 从 draftApps 里按 id 顺序取现有项；策略未加载时返回空数组。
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

    function copyApps(source) {
        const out = []
        if (!source) return out
        for (let i = 0; i < source.length; ++i) {
            const app = source[i]
            out.push({ id: String(app.id), name: String(app.name), enabled: !!app.enabled })
        }
        return out
    }

    // 总闸与桌宠的状态来自 networkGate（运行期镜像）。QML 测试上下文不注册它，
    // 用 typeof 保护并显式访问属性（动态 [name] 不建立绑定依赖），
    // 缺省按关闭展示，不让绑定抛 ReferenceError。
    // 只读的「连接状态」5 行（互联网 / 接口 / 模块链路 / 在途请求 / 最近被拒）
    // 已搬到网络分类的「边与云/连通性」段（EdgeCloudSettings.qml），
    // 本页只剩两个开关，所以这里也只保留 enabled / petAllowed 两项。
    function gateValue(name, fallback) {
        if (typeof networkGate === "undefined" || !networkGate) return fallback
        if (name === "enabled") return networkGate.enabled
        if (name === "petAllowed") return networkGate.petAllowed
        return fallback
    }

    function setMaster(on) {
        if (!page.isAdmin) return
        if (typeof networkGate === "undefined" || !networkGate) return
        networkGate.setEnabledFromUi(on)
    }

    function setPetAllowed(on) {
        if (!page.isAdmin) return
        if (typeof networkGate === "undefined" || !networkGate) return
        networkGate.setPetAllowedFromUi(on)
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
                // NetworkPolicyController::save() 按 "id" 取模块项（见 src/net/
                // NetworkPolicyController.cpp），只给 packageId 会被整项跳过，
                // 模块授权就静默丢失。两个键都放：QML 侧 objectName/显示仍用 packageId。
                id: id,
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
        for (let i = 0; i < page.moduleDraft.length; ++i) {
            const row = page.moduleDraft[i]
            if (row.packageId !== packageId) { next.push(row); continue }
            const updated = Object.assign({}, row)
            updated[key] = value
            next.push(updated)
        }
        page.moduleDraft = next
        page.dirty = true
        if (networkPolicy.loaded) page.saveStatus = ""
    }

    function resetDraft() {
        page.draftApps = copyApps(networkPolicy.apps)
        page.resetModuleDraft()
        page.dirty = false
        page.saveOk = false
        page.saveStatus = ""
    }

    function updateApp(appId, enabled) {
        const next = page.copyApps(page.draftApps)
        for (let i = 0; i < next.length; ++i) {
            if (next[i].id !== appId) continue
            if (enabled !== undefined) next[i].enabled = enabled
            break
        }
        page.draftApps = next
        page.dirty = true
        if (networkPolicy.loaded) page.saveStatus = ""
    }

    // 每个 app 的图标：一律 s_ 前缀（旧 Material 图标在这里不再出现）。
    function iconFor(appId) {
        if (appId === "browser") return "s_language"
        if (appId === "tv") return "s_tv"
        if (appId === "weather") return "s_cloud"
        if (appId === "time") return "s_schedule"
        if (appId === "music") return "s_headphones"
        if (appId === "updates") return "s_download"
        if (appId === "advice") return "s_psychology"
        return "s_extension"
    }

    // ------------------------------------------------------------------ 保存

    // 点保存入口：先要 PIN。清掉上一次的结果，避免把旧错误带进弹窗。
    function requestPin() {
        if (page.saving || !page.isAdmin) return
        page.saveStatus = ""
        page.saveOk = false
        page.confirmingOff = false
        adminPinField.text = ""
        adminPinDialog.open()
    }

    // UI 入口：确认 PIN 后立即发起异步保存，界面马上回到「保存中」并保持可交互。
    // 旧实现先在同步块里置忙碌、再靠 320 ms 定时器抢一帧遮盖，本质仍是主线程
    // 冻结 13 s。现在管理员 PIN 重验走 KdfClient、写盘走 QProcess 异步，
    // 结果经 networkPolicy.saveFinished 回来。
    function requestSave() {
        if (page.saving) return
        if (adminPinField.text.length < 6) return
        page.saving = true
        page.saveOk = false
        page.confirmingOff = false
        adminPinDialog.close()
        networkPolicy.saveAsync(page.draftApps, page.moduleDraft, adminPinField.text)
    }

    // C++ reauthMessage() 的文案对本页是契约：只有「重验类」失败需要重开 PIN
    // 弹窗（helper/写盘/解析失败重输 PIN 也没用，只在页面上显示结果）。
    function isReauthFailure(message) {
        const text = String(message || "")
        return text.indexOf("PIN") >= 0
            || text.indexOf("尝试次数") >= 0
            || text.indexOf("会话") >= 0
            || text.indexOf("正在验证") >= 0
    }

    // 页面（段）第一次创建时拉一次策略与模块列表。SettingsSegmented 切段会销毁
    // 再创建本段，所以这里等价于旧页面的 onOpenChanged 初始化。
    Component.onCompleted: {
        page.refreshModuleCards()
        page.resetDraft()
        networkPolicy.refresh()
    }

    Connections {
        target: networkPolicy
        function onChanged() {
            if (!page.dirty) page.resetDraft()
        }
        function onSaveFinished(ok, message) {
            page.saving = false
            if (ok) {
                adminPinField.text = ""
                page.resetDraft()
                page.saveOk = true
                page.saveStatus = I18n.t("策略已保存并生效")
                return
            }
            page.saveOk = false
            const text = String(message || "")
            page.saveStatus = text !== "" ? text : I18n.t("保存失败")
            if (page.isReauthFailure(text)) {
                // 重验失败：清掉明文 PIN，把弹窗拉回来就地显示错误。
                adminPinField.text = ""
                adminPinDialog.open()
            }
        }
    }

    Connections {
        target: (typeof connectionManager !== "undefined") ? connectionManager : null
        function onCardsChanged() { page.refreshModuleCards() }
    }

    // ------------------------------------------------------------------ 内容

    ColumnLayout {
        id: body
        width: parent.width
        spacing: Theme.gap

        // 非管理员：整页只读，一句原因，不逐行写"不可用"。
        SettingsHint {
            visible: !page.isAdmin
            iconName: "s_lock"
            text: I18n.t("仅管理员可改")
        }

        // 保存策略单列一组：它是整页唯一会写盘的动作，和逐项授权分开更醒目。
        SettingsSection {
            Layout.fillWidth: true
            title: I18n.t("策略")
            iconName: "s_save"

            SettingsRow {
                id: saveRow
                iconName: "s_save"
                title: I18n.t("保存策略")
                value: page.dirty
                       ? I18n.t("有未保存的修改")
                       : (page.loadHint !== "" ? "" : I18n.t("已是最新"))
                valueColor: page.dirty ? Theme.warning : Theme.foreground
                enabled: page.isAdmin

                SettingsRowAction {
                    objectName: "networkPolicySave"
                    iconName: "s_save"
                    label: page.saving ? I18n.t("保存中…") : I18n.t("保存")
                    enabled: !page.saving && page.dirty && page.isAdmin
                    onClicked: page.requestPin()
                }
            }
        }

        // ---- 联网总闸 ----
        SettingsSection {
            Layout.fillWidth: true
            title: I18n.t("联网控制")
            iconName: "s_wifi"

            SettingsRow {
                iconName: page.gateValue("enabled", false) ? "s_wifi" : "s_wifi_off"
                title: I18n.t("允许联网")
                valueColor: page.gateValue("enabled", false) ? Theme.foreground : Theme.warning
                enabled: page.canEdit

                // 用 Binding 而不是 checked: —— Switch 在 released 里会自己翻
                // checked 再发 clicked，确认期间界面会先显示"已关闭"而实际没关。
                Switch {
                    id: masterSwitch
                    objectName: "networkMasterSwitch"
                    Accessible.name: I18n.t("允许联网")
                    Binding {
                        target: masterSwitch
                        property: "checked"
                        value: page.gateValue("enabled", false)
                        restoreMode: Binding.RestoreNone
                    }
                    onClicked: {
                        if (page.gateValue("enabled", false)) page.confirmingOff = true
                        else page.setMaster(true)
                    }
                }
            }

            // 关闭总闸的行内二次确认：说清在途影响，不弹整屏。
            SettingsRow {
                objectName: "networkOffConfirm"
                visible: page.confirmingOff
                showDivider: true
                danger: true
                iconName: "s_warning"
                title: I18n.t("正在播放的会停止")
                SettingsRowAction {
                    objectName: "networkOffConfirmAccept"
                    iconName: "s_check"
                    label: I18n.t("确认关闭")
                    onClicked: {
                        page.confirmingOff = false
                        page.setMaster(false)
                    }
                }
                SettingsRowAction {
                    objectName: "networkOffCancel"
                    iconName: "s_close"
                    label: I18n.t("取消")
                    onClicked: page.confirmingOff = false
                }
            }
            Repeater {
                model: page.mediaApps
                delegate: SettingsRow {
                    required property var modelData

                    iconName: page.iconFor(String(modelData.id))
                    title: I18n.t(String(modelData.name))
                    enabled: page.canEdit

                    Switch {
                        objectName: "netPolicyApp_" + String(modelData.id)
                        checked: !!modelData.enabled
                        Accessible.name: I18n.t(String(modelData.name))
                        onClicked: page.updateApp(String(modelData.id), checked)
                    }
                }
            }

            Repeater {
                model: page.systemApps
                delegate: SettingsRow {
                    required property var modelData

                    iconName: page.iconFor(String(modelData.id))
                    title: I18n.t(String(modelData.name))
                    enabled: page.canEdit

                    Switch {
                        objectName: "netPolicyApp_" + String(modelData.id)
                        checked: !!modelData.enabled
                        Accessible.name: I18n.t(String(modelData.name))
                        onClicked: page.updateApp(String(modelData.id), checked)
                    }
                }
            }

            Repeater {
                model: page.moduleDraft
                delegate: Column {
                    id: moduleBlock
                    required property var modelData
                    required property int index

                    width: parent ? parent.width : 0

                    SettingsRow {
                        showDivider: moduleBlock.index > 0
                        iconName: "s_extension"
                        title: String(moduleBlock.modelData.title)
                        description: String(moduleBlock.modelData.packageId)
                        enabled: page.canEdit

                        CarText {
                            visible: String(moduleBlock.modelData.networkApi) === "broker"
                            anchors.verticalCenter: parent.verticalCenter
                            fontPixelSize: Theme.fontGroup
                            subdued: true
                            text: I18n.t("联网")
                        }
                        Switch {
                            objectName: "netPolicyModule_"
                                      + String(moduleBlock.modelData.packageId)
                            visible: String(moduleBlock.modelData.networkApi) === "broker"
                            checked: !!moduleBlock.modelData.network
                            Accessible.name: I18n.t("联网")
                            onClicked: page.updateModule(
                                String(moduleBlock.modelData.packageId), "network", checked)
                        }
                    }

                    SettingsRow {
                        visible: String(moduleBlock.modelData.fileApi) === "home-read"
                        showDivider: true
                        iconName: "s_folder"
                        title: I18n.t("文件访问")
                        description: I18n.t("家目录只读")
                        enabled: page.canEdit

                        Switch {
                            objectName: "filePolicyModule_"
                                      + String(moduleBlock.modelData.packageId)
                            checked: !!moduleBlock.modelData.file
                            Accessible.name: I18n.t("文件访问")
                            onClicked: page.updateModule(
                                String(moduleBlock.modelData.packageId), "file", checked)
                        }
                    }
                }
            }


        }

        SettingsSection {
            Layout.fillWidth: true
            visible: page.petEnabled
            title: I18n.t("桌宠")
            iconName: "s_download"

            SettingsRow {
                iconName: "s_download"
                title: I18n.t("允许桌宠联网")
                enabled: page.canEdit

                Switch {
                    id: petSwitch
                    objectName: "petNetworkSwitch"
                    Accessible.name: I18n.t("允许桌宠联网")
                    Binding {
                        target: petSwitch
                        property: "checked"
                        value: page.gateValue("petAllowed", false)
                        restoreMode: Binding.RestoreNone
                    }
                    onClicked: page.setPetAllowed(checked)
                }
            }
        }
    }

    // ------------------------------------------------------------------ 忙碌层
    // 同步 pkexec 期间 GUI 线程完全冻结，任何动画/定时器都不会再跑，所以只画
    // 静态信息；卡片压在保存分组上（用户刚点的位置，保证一定在视口里）。
    Item {
        id: busyLayer
        objectName: "networkPolicyBusy"
        anchors.fill: parent
        visible: page.saving
        z: 100

        Rectangle {
            anchors.fill: parent
            color: Theme.background
            opacity: 0.72
        }

        // 冻结期间不会处理事件；这一层只把触摸挡在下面的控件上，别点穿。
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
        }

        Rectangle {
            id: busyCard
            readonly property real cardWidth: Math.min(Math.max(0, parent.width - Theme.gap * 2),
                                                       420 * Theme.scaleFactor)
            x: (parent.width - cardWidth) / 2
            // 保存行合并进「联网控制」卡后没有独立分组了，用它的实际纵坐标定位。
            y: Math.max(Theme.gap,
                        Math.min(saveRow.mapToItem(parent, 0, 0).y,
                                 parent.height - height - Theme.gap))
            width: cardWidth
            height: busyColumn.implicitHeight + Theme.gap * 2
            radius: Theme.shapeLarge
            color: Theme.surfaceContainerHigh
            border.color: Theme.accent
            border.width: 1

            ColumnLayout {
                id: busyColumn
                x: Theme.gap
                y: Theme.gap
                width: busyCard.width - Theme.gap * 2
                spacing: Theme.gap / 2

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.gap / 2
                    MaterialIcon {
                        Layout.preferredWidth: Theme.icon
                        Layout.preferredHeight: Theme.icon
                        name: "s_sync"
                    }
                    CarText {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: I18n.t("正在验证并保存…")
                    }
                }
                CarText {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    fontPixelSize: Theme.fontGroup
                    subdued: true
                    text: I18n.t("完成后立即生效")
                }
            }
        }
    }

    // ------------------------------------------------------------------ 窗口级输入闸
    // 忙碌层是本页的一块 Item，盖得住页面内容，但盖不住设置页顶部那条段切换栏
    // （「WiFi / 权限 / 热点」在 SettingsPage 那层，不在本页）。保存是异步的，
    // 但请求在途时仍要挡住段切换：切走段会销毁本页，saveFinished 就没人收了
    // （策略照样写盘，界面却看不到结果）。所以在窗口层再压一块
    // 透明的输入闸；没有窗口（单测/预览）时退回到本页，行为不变。
    Item {
        id: inputBlocker
        objectName: "networkPolicyInputBlocker"
        parent: page.Window.window ? page.Window.window.contentItem : page
        anchors.fill: parent
        visible: page.saving
        z: 8000

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            preventStealing: true
        }
    }

    // ------------------------------------------------------------------ PIN 弹窗
    Popup {
        id: adminPinDialog
        objectName: "networkPolicyAdminPinDialog"
        parent: Overlay.overlay
        // 位置在弹出前现算：mapToItem 不是响应式的，写成绑定只会在页面尚未排好版时
        // 求值一次。内容区取最近的可滚动视口（左栏与标题栏之外）居中。
        readonly property var hostWindow: page.Window.window
        readonly property var vk: hostWindow ? hostWindow.virtualKeyboard : null
        readonly property bool keyboardVisible: vk !== null && vk.visible === true
        onKeyboardVisibleChanged: if (opened) place()
        function place() {
            const ov = Overlay.overlay
            if (!ov)
                return
            let view = page
            while (view && view.contentY === undefined)
                view = view.parent
            const area = view || page
            const origin = area.mapToItem(ov, 0, 0)
            x = Math.max(Theme.gap, Math.min(ov.width - width - Theme.gap,
                                             origin.x + (area.width - width) / 2))
            let bottom = ov.height - height - Theme.gap
            if (keyboardVisible)
                bottom = Math.min(bottom,
                                  hostWindow.height - vk.y - height - Theme.gap)
            y = Math.max(Theme.gap, Math.min(bottom,
                                             origin.y + (area.height - height) / 2))
        }
        onAboutToShow: place()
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
        onClosed: page.keyboardDismissed()

        contentItem: ColumnLayout {
            spacing: Theme.gap / 2

            CarText {
                Layout.fillWidth: true
                fontPixelSize: Theme.fontGroup
                font.weight: Font.DemiBold
                text: I18n.t("验证管理员 PIN")
            }
            CarField {
                id: adminPinField
                objectName: "networkPolicyPinField"
                kind: "pin"
                Layout.fillWidth: true
                placeholderText: I18n.t("输入 6 位数字")
                echoMode: TextInput.Password
                inputMethodHints: Qt.ImhDigitsOnly | Qt.ImhNoPredictiveText
                onKeyboardRequested: page.keyboardRequested()
                onAccepted: page.requestSave()
            }
            // 失败重开时追因：全页只有这一处 + 保存分组下那一处。
            SettingsHint {
                Layout.fillWidth: true
                visible: page.pinError
                warning: true
                iconName: "s_warning"
                text: page.statusText
            }
            SettingsHint {
                Layout.fillWidth: true
                visible: !page.pinError
                iconName: "s_lock"
                text: I18n.t("连续失败会触发锁定")
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Item { Layout.fillWidth: true }
                IconButton {
                    objectName: "networkPolicyPinCancel"
                    onClicked: adminPinDialog.close()
                    label: I18n.t("取消")
                    iconName: "s_close"
                }
                IconButton {
                    objectName: "networkPolicyPinConfirm"
                    enabled: adminPinField.text.length >= 6
                    onClicked: page.requestSave()
                    label: I18n.t("验证并保存")
                    iconName: "s_check"
                }
                Item { Layout.fillWidth: true }
            }
        }
    }
}
