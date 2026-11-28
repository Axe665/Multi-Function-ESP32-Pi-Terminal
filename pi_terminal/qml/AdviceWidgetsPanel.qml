import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 建议「助手」面板：参照 Windows 助手的卡片墙，从左下角向右上角等比放大进入，
// 关闭时反向缩回左下角（见下面的 transformOrigin / scale）。
//
// 结构（2026-11-22 改）：面板内三页，左右滑动或点顶部胶囊切换：
//   0 建议 —— 模块筛选 + 当前建议 + 链路/模型 + 其余建议 + 历史
//   1 夜间 —— 夜间自动推理的结果（后端 nightAdvice，之前完全没有 UI）
//   2 模块 —— 模块建议管理：每模块条数/在线状态、展开看该模块全部建议、逐条忽略、
//              已忽略规则区可撤销
// 底部固定一张「设置」入口，跨页常驻（原来那两张卡都跳同一处，已合并）。
//
// 设计约束（改之前先读）：
//   - 面板**不覆盖**主界面：它出现时 Main.qml 会把 homePane 缩小右移避让，
//     所以这里的宽度直接决定主页的缩放比例，别随意改大。
//   - 动画是「左下角原点等比放大 + 淡入」，关闭反向缩回；时长压在 200ms 内。
Item {
    id: panel
    objectName: "adviceWidgetsPanel"

    property bool opened: false
    property real uiScale: 1
    // 由 Main.qml 传入：面板在 header 下方、footer 上方展开。
    property real topInset: 0
    property real bottomInset: 0
    // 当前页：0 建议 / 1 历史 / 2 模块管理。
    property int pageIndex: 0
    // 直接暴露 SwipeView 的当前页，宿主切页不必经过方法调用。
    property alias currentPage: pager.currentIndex
    // 供宿主切页（模块页返回时要回到「建议」）。
    function showPage(index) {
        if (index < 0 || index > 2) return
        panel.pageIndex = index
        pager.currentIndex = index
    }
    // 夜间建议的二级页：折叠成一行入口，点开从右侧滑入盖住内容区（胶囊仍可见）。
    property bool nightOpen: false

    signal closeRequested()
    signal settingsRequested()
    // 点开某个已连接模块：由 Main 接管，在助手之上整屏显示它的 QML 页面。
    signal modulePageRequested(string instance)
    // 已连接的模块列表（connectionManager.cards 里 ready 的那些）。
    readonly property var readyModules: {
        const out = []
        const cards = (typeof connectionManager !== "undefined" && connectionManager)
                      ? connectionManager.cards : []
        for (let i = 0; i < cards.length; ++i)
            if (cards[i] && cards[i].ready) out.push(cards[i])
        // 没有真模块时给一张演示卡片：用来确认"点开→整屏→返回"这条链路，
        // 它不经过 modulePageHost，只替换覆盖层里的内容。
        if (out.length === 0)
            out.push({instance: "demo-preview", title: I18n.t("演示模块"),
                       icon: "extension", accentColor: "#85deff", demo: true})
        return out
    }

    // 面板固定占屏幕左半边：主页让出等宽、内容按剩余宽度重排（不整体缩放，
    // 以免字号跟着变小）。半宽是产品要求，别再按内容多少回调窄。
    readonly property real panelWidth: parent ? parent.width * 0.5 : 512

    width: panelWidth
    height: parent ? parent.height - topInset - bottomInset : 0
    y: topInset
    // 入场 / 退场：从左下角向右上角**等比放大**（老式 Windows 还原窗口的观感），
    // 关闭时反向缩回左下角。transformOrigin 定在左下角，缩放不改布局尺寸，
    // 所以面板里的内容仍按 512×538 排版，只是整体被缩放绘制。
    // 两种入场动画，由「设置 → 智能建议与模型 → 运行状态 → 助手面板打开动画」切换：
    //   slide = 从左侧滑入（老式开始菜单，190ms OutCubic，不淡入）
    //   zoom  = 左下角等比放大 + 淡入（老式 Windows 还原窗口）
    // 面板每次打开时重新读一次设置，所以在设置里改完、关掉面板再打开就生效。
    property string animationStyle: "zoom"
    readonly property bool slideMode: animationStyle === "slide"
    // 动画样式由 Main.qml 的 advicePanelAnimation 直接绑定进来（设置页一改就写进去），
    // 不再在每次打开时读文件——那样改完设置要等下一次打开才生效，感觉有延迟。
    // 这个函数只改本地值，给审计/调试直接切用。
    function setAnimationStyle(style) {
        animationStyle = style === "slide" ? "slide" : "zoom"
    }
    Component.onCompleted: {
        refreshIgnoredRules()
        // 默认折叠，演示模式也不自动展开：这个面板占掉左半屏并让主界面缩小避让，
        // 一启动就顶上来会让人以为程序卡住了。要看得自己点底栏的「建议助手」。
    }

    x: slideMode && !opened ? -width - 8 * uiScale : 0
    transformOrigin: Item.BottomLeft
    scale: slideMode ? 1 : (opened ? 1 : 0.12)
    opacity: slideMode ? 1 : (opened ? 1 : 0)
    // 关闭时不能立刻 visible=false，否则看不到缩回去的过程；等淡到几乎透明再隐藏。
    visible: slideMode ? (opened || x > -width - 4 * uiScale)
                       : (opened || opacity > 0.02)
    Behavior on x {
        enabled: panel.slideMode
        NumberAnimation { duration: 190; easing.type: Easing.OutCubic }
    }
    // 用 OutQuad 而不是 OutCubic：Cubic 前段太快（60ms 就冲到 0.84），看着像"瞬间
    // 变大"；Quad 前段慢一些，才看得出"从左下角长出来"的过程。
    Behavior on scale {
        enabled: !panel.slideMode
        NumberAnimation { duration: 200; easing.type: Easing.OutQuad }
    }
    Behavior on opacity {
        enabled: !panel.slideMode
        NumberAnimation { duration: 170; easing.type: Easing.OutQuad }
    }

    // ------------------------------------------------------------ 数据
    // 演示模式（`--demo` / ORANGE_PI_DEMO_MODE=1）：面板直接吃本地假数据，
    // 方便在没有真实 ESP 设备与模块链路时核对 UI。生产模式永远走 hypervisorClient。
    readonly property bool demoActive: (typeof demoMode !== "undefined" && demoMode)
                                       ? demoMode.active === true : false
    readonly property var demoAdviceRows: demoActive ? [
        { module_id: 80, ruleId: "demo.plant.soil", risk: "alert", confidence: 0.86,
          text: "盆栽土壤湿度 18%，已低于警戒线，请立即浇水。",
          generated_at: Date.now() - 120000, metric: "soil_moisture" },
        { module_id: 81, ruleId: "demo.air.co2", risk: "watch", confidence: 0.74,
          text: "空气质量：CO₂ 浓度 1180 ppm，建议开窗通风。",
          generated_at: Date.now() - 300000, metric: "co2" },
        { module_id: 82, ruleId: "demo.water.ph", risk: "watch", confidence: 0.69,
          text: "水质 pH 8.6 偏碱，建议检查过滤芯。",
          generated_at: Date.now() - 600000, metric: "ph" },
        { module_id: 80, ruleId: "demo.plant.light", risk: "info", confidence: 0.62,
          text: "盆栽光照不足 4 小时，可考虑挪到窗边。",
          generated_at: Date.now() - 900000, metric: "light" },
        { module_id: 83, ruleId: "demo.bp.sys", risk: "info", confidence: 0.58,
          text: "血压读数稳定在 122/78，继续保持。",
          generated_at: Date.now() - 1500000, metric: "systolic" }
    ] : []
    readonly property var demoHistoryRows: demoActive ? [
        { text: "昨晚湿度 22%，已提醒过一次。", risk: "watch",
          generated_at: Date.now() - 86400000, module_id: 80,
          source: "rule", ruleId: "demo.plant.soil" },
        { text: "空气 CO₂ 回落到 720 ppm。", risk: "info",
          generated_at: Date.now() - 7200000, module_id: 81,
          source: "model", ruleId: "demo.air.co2" }
    ] : []
    readonly property var demoNightRows: demoActive ? [
        { text: "夜间盆土湿度降到 20%，明早记得浇水。", risk: "watch",
          confidence: 0.71, generated_at: Date.now() - 3600000 },
        { text: "凌晨 3 点空气 CO₂ 偏高，建议睡前开窗。", risk: "info",
          confidence: 0.55, generated_at: Date.now() - 10800000 }
    ] : []

    readonly property var adviceItems: demoActive ? demoAdviceRows
        : ((typeof hypervisorClient !== "undefined" && hypervisorClient)
           ? (hypervisorClient.advice || []) : [])
    readonly property var historyItems: demoActive ? demoHistoryRows
        : ((typeof hypervisorClient !== "undefined" && hypervisorClient)
           ? (hypervisorClient.adviceHistory || []) : [])
    readonly property var nightItems: demoActive ? demoNightRows
        : ((typeof hypervisorClient !== "undefined" && hypervisorClient)
           ? (hypervisorClient.nightAdvice || []) : [])
    readonly property bool busy: (typeof hypervisorClient !== "undefined"
                                  && hypervisorClient) ? hypervisorClient.localInference : false
    readonly property bool connected: (typeof hypervisorClient !== "undefined"
                                       && hypervisorClient) ? hypervisorClient.connected : false

    // 已忽略规则缓存。ignoredAdviceRules() 是 invokable（不会自己发信号），
    // 靠 advice/忽略操作后手动刷新。
    property var ignoredRules: []
    function refreshIgnoredRules() {
        ignoredRules = (typeof hypervisorClient !== "undefined" && hypervisorClient)
                       ? hypervisorClient.ignoredAdviceRules() : []
    }
    Connections {
        target: (typeof hypervisorClient !== "undefined") ? hypervisorClient : null
        function onAdviceChanged() { panel.refreshIgnoredRules() }
    }

    // 建议行的模块字段是 module_id（旧实现误用了 moduleId，导致按模块筛选恒为空）。
    function moduleIdOf(row) {
        if (!row) return 0
        return row.module_id !== undefined ? row.module_id : (row.moduleId || 0)
    }
    function isIgnored(row) {
        if (typeof hypervisorClient === "undefined" || !hypervisorClient) return false
        return hypervisorClient.adviceIgnored(moduleIdOf(row), row.ruleId || "", row.risk || "")
    }
    // 已忽略的建议不进列表：后端只按 risk 记，risk 变化会自动恢复。
    readonly property var visibleAdvice: {
        const rows = adviceItems
        const out = []
        for (let i = 0; i < rows.length; ++i)
            if (!panel.isIgnored(rows[i])) out.push(rows[i])
        return out
    }

    property int selectedModuleId: 0
    readonly property var moduleEntries: {
        const byId = {}
        const cards = (typeof connectionManager !== "undefined" && connectionManager)
                      ? (connectionManager.cards || []) : []
        // ConnectionManager 给的是 title / ready，不是 name / connected——
        // 原来读错字段导致模块名恒空（回退成「模块 N」）、在线状态恒绿。
        for (let i = 0; i < cards.length; ++i) {
            const id = cards[i].moduleId || 0
            if (id > 0)
                byId[id] = { moduleId: id,
                             name: cards[i].title || "",
                             connected: cards[i].ready === true }
        }
        const rows = panel.visibleAdvice
        for (let i = 0; i < rows.length; ++i) {
            const id = panel.moduleIdOf(rows[i])
            if (id > 0 && !byId[id]) byId[id] = { moduleId: id, name: "", connected: false }
        }
        const out = []
        for (const key in byId) out.push(byId[key])
        out.sort(function(a, b) { return a.moduleId - b.moduleId })
        return out
    }
    function moduleNameFor(moduleId) {
        for (let i = 0; i < moduleEntries.length; ++i)
            if (moduleEntries[i].moduleId === moduleId)
                return moduleLabel(moduleEntries[i])
        return I18n.t("模块 %1").arg(moduleId)
    }
    // 演示模式下给模块配上人话名字（真实环境用 manifest 的 title）。
    readonly property var demoModuleNames: ({
        80: I18n.t("智能盆栽"), 81: I18n.t("空气质量"), 82: I18n.t("水质监测"),
        83: I18n.t("血压计"), 84: I18n.t("体重秤"), 85: I18n.t("环境光"),
        129: I18n.t("环境监测（测试）"), 130: I18n.t("计数器（测试）"),
        131: I18n.t("相机（测试）"), 201: I18n.t("血压（假数据）")
    })
    function moduleLabel(entry) {
        if (!entry) return ""
        if (demoActive && demoModuleNames[entry.moduleId])
            return demoModuleNames[entry.moduleId]
        if (entry.name) return entry.name
        return entry.moduleId > 0 ? I18n.t("模块 %1").arg(entry.moduleId) : I18n.t("未知模块")
    }
    function rowsForModule(moduleId) {
        const rows = panel.visibleAdvice
        const out = []
        for (let i = 0; i < rows.length; ++i)
            if (panel.moduleIdOf(rows[i]) === moduleId) out.push(rows[i])
        return out
    }
    function adviceCountFor(moduleId) {
        if (moduleId === 0) return visibleAdvice.length
        return rowsForModule(moduleId).length
    }
    readonly property var filteredAdvice: {
        if (selectedModuleId === 0) return visibleAdvice
        return rowsForModule(selectedModuleId)
    }
    readonly property var currentItem: filteredAdvice.length > 0 ? filteredAdvice[0] : null

    // 模块管理页的每模块摘要（名称 / 在线 / 条数 / 该模块的全部建议）。
    readonly property var moduleSummaries: {
        const entries = moduleEntries
        const out = []
        for (let i = 0; i < entries.length; ++i) {
            const e = entries[i]
            out.push({ moduleId: e.moduleId, label: moduleLabel(e),
                       connected: e.connected,
                       count: adviceCountFor(e.moduleId),
                       rows: rowsForModule(e.moduleId) })
        }
        return out
    }
    property int expandedModuleId: -1

    // 夜间结果：扁平列表，带风险与时间。
    readonly property var nightRows: {
        const rows = nightItems
        const out = []
        for (let i = 0; i < rows.length; ++i) {
            const row = rows[i]
            out.push({ text: row.text || "", risk: row.risk || "info",
                       confidence: row.confidence || 0,
                       generated_at: row.generated_at || 0 })
        }
        return out
    }

    // 历史行：字段是 generated_at（旧实现读 created_at，时间恒空）。
    readonly property string historyError: (typeof hypervisorClient !== "undefined"
                                            && hypervisorClient)
                                           ? (hypervisorClient.adviceHistoryError || "") : ""
    readonly property bool historyLoading: (typeof hypervisorClient !== "undefined"
                                            && hypervisorClient)
                                           ? hypervisorClient.adviceHistoryLoading : false
    readonly property var historyRows: {
        const rows = historyItems
        const out = []
        for (let i = 0; i < rows.length; ++i) {
            const row = rows[i]
            out.push({ text: row.text || "", risk: row.risk || "info",
                       generated_at: row.generated_at || row.created_at || 0,
                       source: row.source || "", moduleId: row.module_id || 0 })
        }
        return out
    }
    function loadHistory(force) {
        if (typeof hypervisorClient === "undefined" || !hypervisorClient) return
        if (!force && hypervisorClient.adviceHistory.length > 0) return
        if (!hypervisorClient.connected) {
            if (force) showToast(I18n.t("连接后可以读取历史建议"))
            return
        }
        hypervisorClient.requestAdviceHistory()
        if (force) showToast(I18n.t("正在读取历史…"))
    }

    onOpenedChanged: {
        if (opened) {
            refreshIgnoredRules()
            loadHistory(false)
            // 用户已经在看建议了，底栏未读角标该消掉。
            if (typeof hypervisorClient !== "undefined" && hypervisorClient)
                hypervisorClient.markAdviceRead()
        } else {
            // 收起时回到「建议」首页：否则下次打开会停在上次的夜间/模块页，
            // 而顶部胶囊仍高亮「建议」，看着像错位。
            nightOpen = false
            expandedModuleId = -1
            pageIndex = 0
            pager.currentIndex = 0
        }
    }

    function goPage(index) {
        nightOpen = false
        pageIndex = index
        pager.currentIndex = index
    }
    function openNightPage(open) {
        nightOpen = open === true || open === 1
    }
    function ignoreRow(row) {
        if (typeof hypervisorClient === "undefined" || !hypervisorClient) return
        if (!row || !row.ruleId) {
            showToast(I18n.t("这条建议没有可忽略的规则号"))
            return
        }
        hypervisorClient.ignoreAdvice(panel.moduleIdOf(row), row.ruleId, row.risk || "")
        refreshIgnoredRules()
        showToast(I18n.t("已忽略，可在「已忽略」里恢复"))
    }
    function unignoreRule(rule) {
        if (typeof hypervisorClient === "undefined" || !hypervisorClient) return
        hypervisorClient.unignoreAdvice(rule.moduleId || 0, rule.ruleId || "")
        refreshIgnoredRules()
        showToast(I18n.t("已恢复这条建议"))
    }
    function reformatTime(ms) {
        if (!ms) return ""
        return new Date(Number(ms)).toLocaleString(Qt.locale("zh_CN"), "MM-dd hh:mm")
    }

    // ------------------------------------------------------------ 文案 / 颜色
    function sourceLabel() {
        const src = (typeof hypervisorClient !== "undefined" && hypervisorClient)
                    ? hypervisorClient.adviceSource : ""
        if (src === "api") return I18n.t("云端模型")
        if (src === "local") return I18n.t("端侧规则 / 本地模型")
        return I18n.t("未生成")
    }
    function riskOf(item) {
        return (item && item.risk) ? item.risk : "normal"
    }
    function riskText(item) {
        const r = riskOf(item)
        return r === "alert" ? I18n.t("需关注") : r === "watch" ? I18n.t("留意") : I18n.t("正常")
    }
    function riskColor(item) {
        const r = riskOf(item)
        return r === "alert" ? Theme.danger : r === "watch" ? Theme.warning : Theme.accent
    }

    // ------------------------------------------------------------ 提建议流程
    // 恢复旧 AdvicePage 的完整交互：点下去先把失败情况说清楚（没数据 / 正在连 /
    // 上一次没跑完），成功则等 daemon 受理（adviceGenerationStarted）才显示进度；
    // 结束后按「出错 / 没有新建议 / 内容和上次一样」给不同文案，并且弹窗至少
    // 显示 1.5s，避免一闪而过。
    property bool adviceRequestedByUser: false
    property string lastAdviceSignature: ""
    property bool adviceDialogOpen: false
    property string adviceDialogMode: "generating"
    property string adviceDialogText: ""
    property double adviceDialogOpenedAt: 0
    readonly property int adviceDialogMinShowMs: 1500
    property string toastText: ""
    readonly property bool timeoutKnown: typeof systemTools !== "undefined" && systemTools

    function showToast(text) {
        toastText = text
        toastTimer.restart()
    }
    function adviceSignature() {
        const rows = adviceItems
        const parts = []
        for (let i = 0; i < rows.length; ++i)
            parts.push((rows[i].ruleId || "") + ":" + (rows[i].text || ""))
        return parts.join("|")
    }
    function showAdviceDialog(mode, text) {
        // 先记时间再打开：结果是异步回来的，抢在前面会把最小停留算成负数。
        adviceDialogOpenedAt = Date.now()
        adviceDialogMode = mode
        if (text !== undefined) adviceDialogText = text
        adviceDialogOpen = true
    }
    function closeAdviceDialog() {
        adviceDialogOpen = false
        if (timeoutKnown) systemTools.resumeBackground()
    }
    function requestAdvice() {
        if (typeof hypervisorClient === "undefined" || !hypervisorClient) return
        hypervisorClient.markAdviceRead()
        const result = hypervisorClient.requestLocalAdvice()
        if (!result.ok) {
            // 正在推理时重复点击：不能把「推理中」弹窗改写成 info——mode 一变
            // 转圈就消失，用户会以为这次已经出结果了。静默忽略即可。
            if (result.error === "busy" && adviceDialogOpen && adviceDialogMode === "generating")
                return
            const text = result.error === "no_data"
                ? I18n.t("现在还没有数据，等设备有数据后再试")
                : result.error === "connecting"
                  ? I18n.t("正在建立会话，请稍候再试")
                  : result.error === "busy"
                    ? I18n.t("上一次还没处理完，请稍候")
                    : (result.error || I18n.t("不可用"))
            showAdviceDialog("info", text)
            return
        }
        adviceRequestedByUser = true
        // 不在这里开弹窗：等 daemon 确认受理，否则 NO_ADVICE 这种即时拒绝
        // 会让弹窗一闪而过。
    }
    function finishInference(hasAdvice, text) {
        const remaining = adviceDialogMinShowMs - (Date.now() - adviceDialogOpenedAt)
        if (remaining > 0) {
            finishDelayTimer.hasAdvice = hasAdvice
            finishDelayTimer.text = text
            finishDelayTimer.interval = Math.round(remaining)
            finishDelayTimer.restart()
            return
        }
        applyInferenceFinish(hasAdvice, text)
    }
    function applyInferenceFinish(hasAdvice, text) {
        if (hasAdvice) {
            if (adviceDialogOpen) { adviceDialogOpen = false; return }
            // daemon 同步返回时 adviceGenerationStarted 从未发出、弹窗没开过，
            // 用户会以为按钮坏了，补一句明确反馈。
            showAdviceDialog("info", I18n.t("已获取 %1 条建议").arg(adviceItems.length))
            return
        }
        showAdviceDialog("info", text)
    }

    // 每页末尾都放一张「设置」入口（跟着内容滚，不再固定在底部）。
    // 三页共用同一个 Component，避免三份重复代码。
    Component {
        id: settingsEntry
        Rectangle {
            objectName: "adviceWidgetSettingsCard"
            implicitHeight: Theme.hit
            radius: Theme.shapeLarge
            color: entryMouse.containsMouse ? Theme.surfaceContainerHigh : Theme.surfaceContainer
            border.width: 1
            border.color: Theme.outlineVariant
            RowLayout {
                anchors.fill: parent
                anchors.margins: Theme.gap * 0.75
                spacing: Theme.gap / 2
                MaterialIcon {
                    Layout.preferredWidth: 20 * panel.uiScale
                    Layout.preferredHeight: Layout.preferredWidth
                    name: "tune"
                }
                CarText {
                    Layout.fillWidth: true
                    text: I18n.t("建议与模型设置")
                    elide: Text.ElideRight
                }
                MaterialIcon {
                    Layout.preferredWidth: 20 * panel.uiScale
                    Layout.preferredHeight: Layout.preferredWidth
                    name: "chevron_right"
                }
            }
            MouseArea {
                id: entryMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: panel.settingsRequested()
            }
        }
    }

    // ------------------------------------------------------------ 面板外框
    Rectangle {
        anchors.fill: parent
        anchors.rightMargin: 8 * panel.uiScale
        radius: Theme.shapeExtraLarge
        color: Theme.surface
        border.width: 1
        border.color: Theme.outlineVariant

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: Theme.gap
            spacing: Theme.gap

            // ---------------- 顶栏 ----------------
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2

                MaterialIcon {
                    Layout.preferredWidth: 22 * panel.uiScale
                    Layout.preferredHeight: Layout.preferredWidth
                    name: "lightbulb"
                }
                CarText {
                    text: I18n.t("助手")
                    heading: true
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                }
                // 主操作放在顶栏：面板再长也不用滚到底才能提建议。
                Rectangle {
                    objectName: "adviceWidgetsGenerate"
                    implicitWidth: generateLabel.implicitWidth + 32 * panel.uiScale
                    implicitHeight: Math.max(48, 48 * panel.uiScale)
                    radius: height / 2
                    color: panel.busy ? Theme.surfaceContainerHigh : Theme.accent
                    CarText {
                        id: generateLabel
                        anchors.centerIn: parent
                        text: panel.busy ? I18n.t("生成中…") : I18n.t("提建议")
                        fontPixelSize: Theme.fontCaption
                        color: panel.busy ? Theme.disabledText : Theme.accentInk
                    }
                    MouseArea {
                        anchors.fill: parent
                        enabled: !panel.busy
                        cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                        // 按下给一点视觉反馈：原来只有 busy 时变色，点了没反应。
                        onClicked: panel.requestAdvice()
                    }
                }
                IconButton {
                    objectName: "adviceWidgetsSettings"
                    iconName: "settings"
                    label: I18n.t("建议与模型设置")
                    onClicked: panel.settingsRequested()
                }
                IconButton {
                    objectName: "adviceWidgetsClose"
                    iconName: "close"
                    label: I18n.t("关闭助手面板")
                    onClicked: panel.closeRequested()
                }
                // pastel 彩蛋：解锁后才出现的小徽章，放在顶栏最右侧。
                // 默认不显示，也没有任何入口文字提示——就是个隐藏彩蛋。
                Image {
                    objectName: "adviceWidgetPastelBadge"
                    visible: (typeof hypervisorClient !== "undefined" && hypervisorClient)
                             && hypervisorClient.pastelEggUnlocked
                    source: "qrc:/pastel/pastel-badge.png"
                    Layout.preferredWidth: 26 * panel.uiScale
                    Layout.preferredHeight: Layout.preferredWidth
                    fillMode: Image.PreserveAspectFit
                    smooth: true
                }
            }

            // ---------------- 分页胶囊 ----------------
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Repeater {
                    model: [I18n.t("建议"), I18n.t("历史"), I18n.t("模块")]
                    delegate: Rectangle {
                        required property var modelData
                        required property int index
                        Layout.fillWidth: true
                        Layout.preferredHeight: Math.max(40, 40 * panel.uiScale)
                        radius: height / 2
                        color: panel.pageIndex === index
                               ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.22)
                               : Theme.surfaceContainer
                        border.width: 1
                        border.color: panel.pageIndex === index ? Theme.accent : Theme.outlineVariant
                        CarText {
                            anchors.centerIn: parent
                            text: modelData
                            fontPixelSize: Theme.fontCaption
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: panel.goPage(index)
                        }
                    }
                }
            }

            // ---------------- 三页内容 + 夜间二级页 ----------------
            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true

                SwipeView {
                    id: pager
                    anchors.fill: parent
                    clip: true
                    onCurrentIndexChanged: panel.pageIndex = currentIndex
                    // SwipeView 在动态增删页时可能把 currentIndex 挪到最后一页，
                    // 面板打开时必须明确回到「建议」。
                    Component.onCompleted: {
                        currentIndex = 0
                        panel.pageIndex = 0
                    }

                // ===================== 第 1 页：建议 =====================
                Item {
                    Flickable {
                        id: personalScroll
                        anchors.fill: parent
                        clip: true
                        contentWidth: width
                        contentHeight: personalCards.implicitHeight
                        boundsBehavior: Flickable.StopAtBounds
                        flickableDirection: Flickable.VerticalFlick
                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                        ColumnLayout {
                            id: personalCards
                            width: personalScroll.width
                            spacing: Theme.gap

                            // ---- 当前建议 ----
                            Rectangle {
                                objectName: "adviceWidgetCurrent"
                                Layout.fillWidth: true
                                Layout.preferredHeight: currentInner.implicitHeight + Theme.gap * 2
                                radius: Theme.shapeLarge
                                color: Theme.surfaceContainerHigh
                                border.width: 1
                                border.color: Theme.outlineVariant

                                ColumnLayout {
                                    id: currentInner
                                    anchors.fill: parent
                                    anchors.margins: Theme.gap
                                    spacing: Theme.gap / 2

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: Theme.gap / 2
                                        CarText {
                                            text: I18n.t("当前建议")
                                            fontPixelSize: Theme.fontLabel
                                            subdued: true
                                            Layout.fillWidth: true
                                        }

                                        // 模块筛选：右上角一颗胶囊，点开选模块。
                                        // 不再把每个模块平铺成一行 chips——那个「全部 N」
                                        // 里的数字是建议条数，放在主界面上没人看得懂。
                                        Rectangle {
                                            id: moduleFilterButton
                                            objectName: "adviceWidgetModuleFilter"
                                            implicitWidth: filterLabel.implicitWidth + 22 * panel.uiScale
                                            implicitHeight: Math.max(32, 32 * panel.uiScale)
                                            radius: height / 2
                                            color: moduleFilterMouse.containsMouse
                                                   ? Theme.surfaceContainerHigh : Theme.surfaceContainer
                                            border.width: 1
                                            border.color: panel.selectedModuleId === 0
                                                          ? Theme.outlineVariant : Theme.accent
                                            CarText {
                                                id: filterLabel
                                                anchors.centerIn: parent
                                                text: panel.selectedModuleId === 0
                                                      ? I18n.t("全部模块")
                                                      : panel.moduleNameFor(panel.selectedModuleId)
                                                fontPixelSize: Theme.fontCaption
                                                elide: Text.ElideRight
                                                width: parent.width - 16 * panel.uiScale
                                                horizontalAlignment: Text.AlignHCenter
                                            }
                                            MouseArea {
                                                id: moduleFilterMouse
                                                anchors.fill: parent
                                                hoverEnabled: true
                                                cursorShape: Qt.PointingHandCursor
                                                onClicked: moduleFilterPopup.open()
                                            }
                                        }
                                        // 风险徽标：18% 透明底色在深色背景上等于灰的，看不出
                                        // "需关注"。改成风险色描边 + 风险色文字，底色只做轻微衬底。
                                        Rectangle {
                                            visible: panel.filteredAdvice.length > 0
                                            implicitWidth: riskLabel.implicitWidth + 22 * panel.uiScale
                                            implicitHeight: 26 * panel.uiScale
                                            radius: height / 2
                                            color: Qt.rgba(panel.riskColor(panel.currentItem).r,
                                                           panel.riskColor(panel.currentItem).g,
                                                           panel.riskColor(panel.currentItem).b, 0.16)
                                            border.width: 1
                                            border.color: panel.riskColor(panel.currentItem)
                                            CarText {
                                                id: riskLabel
                                                anchors.centerIn: parent
                                                text: panel.filteredAdvice.length > 0
                                                      ? panel.riskText(panel.currentItem) : ""
                                                fontPixelSize: Theme.fontCaption
                                                color: panel.riskColor(panel.currentItem)
                                            }
                                        }
                                        IconButton {
                                            objectName: "adviceWidgetRefresh"
                                            iconName: "refresh"
                                            label: panel.busy ? I18n.t("正在生成")
                                                              : I18n.t("重新生成建议")
                                            enabled: typeof hypervisorClient !== "undefined"
                                                     && hypervisorClient && !panel.busy
                                            onClicked: panel.requestAdvice()
                                        }
                                    }

                                    CarText {
                                        Layout.fillWidth: true
                                        text: panel.busy ? I18n.t("正在生成建议…")
                                            : panel.filteredAdvice.length > 0
                                              ? (panel.currentItem ? panel.currentItem.text : "")
                                              : panel.selectedModuleId > 0
                                                ? I18n.t("这个模块还没有建议，可切回「全部」看看。")
                                                : I18n.t("还没有建议。点右上角刷新，或等设备上报足够数据。")
                                        wrapMode: Text.Wrap
                                        fontPixelSize: Theme.fontNote
                                        maximumLineCount: 6
                                        elide: Text.ElideRight
                                    }

                                    CarText {
                                        Layout.fillWidth: true
                                        text: panel.sourceLabel()
                                              + (typeof hypervisorClient !== "undefined" && hypervisorClient
                                                 && hypervisorClient.cloudFallbackNotice
                                                 ? " · " + hypervisorClient.cloudFallbackNotice : "")
                                        subdued: true
                                        fontPixelSize: Theme.fontCaption
                                        elide: Text.ElideRight
                                        maximumLineCount: 2
                                        wrapMode: Text.Wrap
                                    }
                                }
                            }

                            // ---- 链路 + 模型 ----
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Theme.gap

                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: linkInner.implicitHeight + Theme.gap * 1.5
                                    radius: Theme.shapeLarge
                                    color: Theme.surfaceContainer
                                    border.width: 1
                                    border.color: Theme.outlineVariant

                                    ColumnLayout {
                                        id: linkInner
                                        anchors.fill: parent
                                        anchors.margins: Theme.gap * 0.75
                                        spacing: 4 * panel.uiScale

                                        CarText {
                                            text: I18n.t("建议链路")
                                            fontPixelSize: Theme.fontLabel
                                            subdued: true
                                            Layout.fillWidth: true
                                        }
                                        Repeater {
                                            model: [
                                                { name: I18n.t("云端模型"),
                                                  ok: typeof hypervisorClient !== "undefined"
                                                      && hypervisorClient
                                                      && hypervisorClient.cloudAdviceAvailable === true },
                                                { name: I18n.t("边缘节点"),
                                                  ok: typeof hypervisorClient !== "undefined"
                                                      && hypervisorClient
                                                      && hypervisorClient.l1outConfigured === true },
                                                { name: I18n.t("端侧规则"), ok: true }
                                            ]
                                            delegate: RowLayout {
                                                required property var modelData
                                                Layout.fillWidth: true
                                                spacing: 6 * panel.uiScale
                                                Rectangle {
                                                    Layout.preferredWidth: 8 * panel.uiScale
                                                    Layout.preferredHeight: Layout.preferredWidth
                                                    radius: width / 2
                                                    color: modelData.ok ? Theme.accent : Theme.outline
                                                }
                                                CarText {
                                                    Layout.fillWidth: true
                                                    text: modelData.name
                                                    fontPixelSize: Theme.fontCaption
                                                    elide: Text.ElideRight
                                                }
                                                CarText {
                                                    text: modelData.ok ? I18n.t("可用")
                                                                       : I18n.t("不可用")
                                                    fontPixelSize: Theme.fontCaption
                                                    subdued: !modelData.ok
                                                }
                                            }
                                        }
                                    }
                                }

                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: linkInner.implicitHeight + Theme.gap * 1.5
                                    radius: Theme.shapeLarge
                                    color: Theme.surfaceContainer
                                    border.width: 1
                                    border.color: Theme.outlineVariant

                                    ColumnLayout {
                                        anchors.fill: parent
                                        anchors.margins: Theme.gap * 0.75
                                        spacing: 4 * panel.uiScale

                                        CarText {
                                            text: I18n.t("本地模型")
                                            fontPixelSize: Theme.fontLabel
                                            subdued: true
                                            Layout.fillWidth: true
                                        }
                                        CarText {
                                            Layout.fillWidth: true
                                            fontPixelSize: Theme.fontNote
                                            text: panel.busy ? I18n.t("推理中") : I18n.t("空闲")
                                            color: panel.busy ? Theme.accent : Theme.foreground
                                        }
                                        CarText {
                                            Layout.fillWidth: true
                                            text: (typeof hypervisorClient !== "undefined" && hypervisorClient
                                                   && hypervisorClient.adviceModelVariant)
                                                  ? hypervisorClient.adviceModelVariant
                                                  : I18n.t("未选择模型")
                                            fontPixelSize: Theme.fontCaption
                                            subdued: true
                                            elide: Text.ElideRight
                                        }
                                        CarText {
                                            Layout.fillWidth: true
                                            visible: typeof hypervisorClient !== "undefined"
                                                     && hypervisorClient
                                                     && hypervisorClient.adviceTextDegradedReason !== ""
                                            text: (typeof hypervisorClient !== "undefined" && hypervisorClient)
                                                  ? hypervisorClient.adviceTextDegradedReason : ""
                                            fontPixelSize: Theme.fontCaption
                                            color: Theme.warning
                                            wrapMode: Text.Wrap
                                            maximumLineCount: 2
                                        }
                                    }
                                }
                            }

                            // ---- 其余建议（不再截断 5 条）----
                            Rectangle {
                                Layout.fillWidth: true
                                visible: panel.filteredAdvice.length > 1
                                Layout.preferredHeight: moreInner.implicitHeight + Theme.gap * 1.5
                                radius: Theme.shapeLarge
                                color: Theme.surfaceContainer
                                border.width: 1
                                border.color: Theme.outlineVariant

                                ColumnLayout {
                                    id: moreInner
                                    anchors.fill: parent
                                    anchors.margins: Theme.gap * 0.75
                                    spacing: 8 * panel.uiScale
                                    CarText {
                                        text: I18n.t("其余建议")
                                        fontPixelSize: Theme.fontLabel
                                        subdued: true
                                        Layout.fillWidth: true
                                    }
                                    Repeater {
                                        model: panel.filteredAdvice.length > 1
                                               ? panel.filteredAdvice.slice(1) : []
                                        delegate: RowLayout {
                                            required property var modelData
                                            Layout.fillWidth: true
                                            spacing: Theme.gap / 2
                                            Rectangle {
                                                Layout.preferredWidth: 3 * panel.uiScale
                                                Layout.preferredHeight: 28 * panel.uiScale
                                                radius: width / 2
                                                color: panel.riskColor(modelData)
                                            }
                                            CarText {
                                                Layout.fillWidth: true
                                                text: modelData.text || ""
                                                fontPixelSize: Theme.fontCaption
                                                wrapMode: Text.Wrap
                                                maximumLineCount: 3
                                                elide: Text.ElideRight
                                            }
                                        }
                                    }
                                }
                            }

                            // ---- 夜间建议：一行入口，点开滑入二级页（不占常驻高度）----
                            Rectangle {
                                objectName: "adviceWidgetNightEntry"
                                Layout.fillWidth: true
                                Layout.preferredHeight: Theme.hit
                                radius: Theme.shapeLarge
                                color: nightMouse.containsMouse ? Theme.surfaceContainerHigh
                                                               : Theme.surfaceContainer
                                border.width: 1
                                border.color: Theme.outlineVariant

                                RowLayout {
                                    anchors.fill: parent
                                    anchors.margins: Theme.gap * 0.75
                                    spacing: Theme.gap / 2
                                    MaterialIcon {
                                        Layout.preferredWidth: 20 * panel.uiScale
                                        Layout.preferredHeight: Layout.preferredWidth
                                        name: "nights_stay"
                                    }
                                    CarText {
                                        Layout.fillWidth: true
                                        text: I18n.t("夜间建议") + " · "
                                              + (panel.nightRows.length > 0
                                                 ? I18n.t("%1 条").arg(panel.nightRows.length)
                                                 : I18n.t("暂无"))
                                        elide: Text.ElideRight
                                    }
                                    MaterialIcon {
                                        Layout.preferredWidth: 20 * panel.uiScale
                                        Layout.preferredHeight: Layout.preferredWidth
                                        name: "chevron_right"
                                    }
                                }
                                MouseArea {
                                    id: nightMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: panel.nightOpen = true
                                }
                            }

                            Loader {
                                Layout.fillWidth: true
                                sourceComponent: settingsEntry
                            }
                        }
                    }
                }

                // ===================== 第 2 页：历史 =====================
                Item {
                    Flickable {
                        id: historyScroll
                        anchors.fill: parent
                        clip: true
                        contentWidth: width
                        contentHeight: historyCards.implicitHeight
                        boundsBehavior: Flickable.StopAtBounds
                        flickableDirection: Flickable.VerticalFlick
                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                        ColumnLayout {
                            id: historyCards
                            width: historyScroll.width
                            spacing: Theme.gap

                            RowLayout {
                                Layout.fillWidth: true
                                CarText {
                                    Layout.fillWidth: true
                                    text: I18n.t("历史建议")
                                    fontPixelSize: Theme.fontLabel
                                    subdued: true
                                }
                                CarText {
                                    text: panel.historyRows.length + I18n.t(" 条")
                                    fontPixelSize: Theme.fontCaption
                                    subdued: true
                                }
                                IconButton {
                                    objectName: "adviceWidgetHistoryRefresh"
                                    iconName: "refresh"
                                    label: I18n.t("读取历史建议")
                                    enabled: panel.connected
                                    onClicked: panel.loadHistory(true)
                                }
                            }
                            CarText {
                                Layout.fillWidth: true
                                visible: panel.historyLoading
                                text: I18n.t("正在读取历史…")
                                fontPixelSize: Theme.fontCaption
                                subdued: true
                            }
                            CarText {
                                Layout.fillWidth: true
                                visible: !panel.historyLoading && panel.historyError !== ""
                                text: I18n.t("历史读取失败：%1").arg(panel.historyError)
                                color: Theme.danger
                                fontPixelSize: Theme.fontCaption
                                wrapMode: Text.Wrap
                            }
                            CarText {
                                Layout.fillWidth: true
                                visible: !panel.historyLoading && panel.historyError === ""
                                         && panel.historyRows.length === 0
                                text: panel.connected ? I18n.t("还没有历史建议。")
                                                      : I18n.t("连接后可以读取历史建议。")
                                fontPixelSize: Theme.fontCaption
                                subdued: true
                                wrapMode: Text.Wrap
                            }
                            Repeater {
                                model: panel.historyRows
                                delegate: Rectangle {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: historyRowInner.implicitHeight + Theme.gap * 1.2
                                    radius: Theme.shapeLarge
                                    color: Theme.surfaceContainer
                                    border.width: 1
                                    border.color: Theme.outlineVariant
                                    ColumnLayout {
                                        id: historyRowInner
                                        anchors.fill: parent
                                        anchors.margins: Theme.gap * 0.75
                                        spacing: 2 * panel.uiScale
                                        CarText {
                                            Layout.fillWidth: true
                                            text: modelData.text || ""
                                            fontPixelSize: Theme.fontNote
                                            wrapMode: Text.Wrap
                                        }
                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: Theme.gap / 2
                                            Rectangle {
                                                Layout.preferredWidth: 8 * panel.uiScale
                                                Layout.preferredHeight: Layout.preferredWidth
                                                radius: width / 2
                                                color: panel.riskColor(modelData)
                                            }
                                            CarText {
                                                Layout.fillWidth: true
                                                text: panel.reformatTime(modelData.generated_at)
                                                      + (modelData.moduleId
                                                         ? " · " + I18n.t("模块 %1").arg(modelData.moduleId)
                                                         : "")
                                                fontPixelSize: Theme.fontCaption
                                                color: Theme.outline
                                                elide: Text.ElideRight
                                            }
                                        }
                                    }
                                }
                            }
                            Loader {
                                Layout.fillWidth: true
                                sourceComponent: settingsEntry
                            }
                        }
                    }
                }

                // ===================== 第 3 页：模块管理 =====================
                Item {
                    Flickable {
                        id: mgmtScroll
                        anchors.fill: parent
                        clip: true
                        contentWidth: width
                        contentHeight: mgmtCards.implicitHeight
                        boundsBehavior: Flickable.StopAtBounds
                        flickableDirection: Flickable.VerticalFlick
                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                        ColumnLayout {
                            id: mgmtCards
                            width: mgmtScroll.width
                            spacing: Theme.gap

                            // ---- 已连接模块：点开就在助手界面整屏显示它的页面 ----
                            CarText {
                                Layout.fillWidth: true
                                visible: panel.readyModules.length > 0
                                text: I18n.t("已连接的模块")
                                fontPixelSize: Theme.fontLabel
                                subdued: true
                            }
                            GridLayout {
                                Layout.fillWidth: true
                                columns: 2
                                rowSpacing: Theme.gap; columnSpacing: Theme.gap
                                visible: panel.readyModules.length > 0
                                Repeater {
                                    model: panel.readyModules
                                    delegate: Rectangle {
                                        required property var modelData
                                        Layout.fillWidth: true
                                        Layout.preferredHeight: 132 * Theme.scaleFactor
                                        radius: Theme.shapeLarge
                                        color: modMouse.containsMouse ? Theme.surfaceContainerHigh : Theme.surfaceContainer
                                        border.width: 1
                                        border.color: modMouse.containsMouse ? Theme.accent : Theme.outlineVariant
                                        RowLayout {
                                            anchors.fill: parent; anchors.margins: Theme.gap; spacing: Theme.gap
                                            Rectangle {
                                                Layout.preferredWidth: 48 * Theme.scaleFactor
                                                Layout.preferredHeight: width
                                                radius: width / 2
                                                color: Qt.darker(modelData.accentColor || Theme.accent, 2.1)
                                                border.color: Qt.lighter(modelData.accentColor || Theme.accent, 1.15)
                                                MaterialIcon { anchors.centerIn: parent; width: 25 * Theme.scaleFactor; height: width
                                                               name: modelData.iconName || "extension"; light: true }
                                            }
                                            ColumnLayout {
                                                Layout.fillWidth: true; spacing: 4
                                                CarText { Layout.fillWidth: true; text: modelData.title || modelData.instance
                                                         fontPixelSize: Theme.fontStrong; elide: Text.ElideRight }
                                                CarText { Layout.fillWidth: true; text: I18n.t("已连接，点开查看模块页面")
                                                         fontPixelSize: Theme.fontCaption; color: Theme.outline; elide: Text.ElideRight }
                                            }
                                            MaterialIcon { Layout.preferredWidth: Theme.icon; Layout.preferredHeight: Theme.icon
                                                           name: "chevron_right"; light: true }
                                        }
                                        MouseArea {
                                            id: modMouse
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            onClicked: panel.modulePageRequested(modelData.instance)
                                        }
                                    }
                                }
                            }

                            CarText {
                                Layout.fillWidth: true
                                text: I18n.t("每个模块产出多少条建议、谁在线；展开可以看该模块的全部建议并逐条忽略。")
                                fontPixelSize: Theme.fontCaption
                                subdued: true
                                wrapMode: Text.Wrap
                            }

                            CarText {
                                Layout.fillWidth: true
                                visible: panel.moduleSummaries.length === 0
                                text: I18n.t("还没有接入模块。")
                                fontPixelSize: Theme.fontNote
                                subdued: true
                            }

                            Repeater {
                                model: panel.moduleSummaries
                                delegate: Rectangle {
                                    id: moduleCard
                                    required property var modelData
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: moduleRow.implicitHeight + Theme.gap * 1.5
                                          + (panel.expandedModuleId === modelData.moduleId
                                             ? moduleBody.implicitHeight + Theme.gap : 0)
                                    radius: Theme.shapeLarge
                                    color: Theme.surfaceContainer
                                    border.width: 1
                                    border.color: panel.expandedModuleId === modelData.moduleId
                                                  ? Theme.accent : Theme.outlineVariant
                                    clip: true

                                    // 整行点击展开：放在 ColumnLayout 层级之下（先声明），
                                    // 这样「忽略 / 恢复」按钮在上层仍然可点；放进
                                    // ColumnLayout 里会被布局管理、还会盖住按钮。
                                    MouseArea {
                                        anchors.fill: parent
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: panel.expandedModuleId =
                                                   panel.expandedModuleId === moduleCard.modelData.moduleId
                                                   ? -1 : moduleCard.modelData.moduleId
                                    }

                                    ColumnLayout {
                                        anchors.fill: parent
                                        anchors.margins: Theme.gap * 0.75
                                        spacing: Theme.gap / 2

                                        RowLayout {
                                            id: moduleRow
                                            Layout.fillWidth: true
                                            spacing: Theme.gap / 2
                                            Rectangle {
                                                Layout.preferredWidth: 8 * panel.uiScale
                                                Layout.preferredHeight: Layout.preferredWidth
                                                radius: width / 2
                                                color: moduleCard.modelData.connected
                                                       ? Theme.accent : Theme.outline
                                            }
                                            CarText {
                                                Layout.fillWidth: true
                                                text: moduleCard.modelData.label
                                                fontPixelSize: Theme.fontLabel
                                                elide: Text.ElideRight
                                            }
                                            CarText {
                                                text: moduleCard.modelData.count + I18n.t(" 条")
                                                fontPixelSize: Theme.fontCaption
                                                subdued: true
                                            }
                                            MaterialIcon {
                                                Layout.preferredWidth: 18 * panel.uiScale
                                                Layout.preferredHeight: Layout.preferredWidth
                                                name: panel.expandedModuleId === moduleCard.modelData.moduleId
                                                      ? "expand_less" : "expand_more"
                                            }
                                        }

                                        ColumnLayout {
                                            id: moduleBody
                                            Layout.fillWidth: true
                                            spacing: 6 * panel.uiScale
                                            visible: panel.expandedModuleId === moduleCard.modelData.moduleId

                                            CarText {
                                                Layout.fillWidth: true
                                                visible: moduleCard.modelData.rows.length === 0
                                                text: I18n.t("这个模块暂时没有建议。")
                                                fontPixelSize: Theme.fontCaption
                                                subdued: true
                                            }

                                            Repeater {
                                                model: moduleCard.modelData.rows
                                                delegate: ColumnLayout {
                                                    required property var modelData
                                                    Layout.fillWidth: true
                                                    spacing: 2 * panel.uiScale
                                                    CarText {
                                                        Layout.fillWidth: true
                                                        text: modelData.text || ""
                                                        fontPixelSize: Theme.fontCaption
                                                        wrapMode: Text.Wrap
                                                    }
                                                    RowLayout {
                                                        Layout.fillWidth: true
                                                        spacing: Theme.gap / 2
                                                        Rectangle {
                                                            Layout.preferredWidth: 8 * panel.uiScale
                                                            Layout.preferredHeight: Layout.preferredWidth
                                                            radius: width / 2
                                                            color: panel.riskColor(modelData)
                                                        }
                                                        // 风险等级用风险色（需关注=红 / 留意=黄 /
                                                        // 正常=蓝），「把握 N%」才是次要信息的灰。
                                                        // 原来整段都吃 Theme.outline，连"需关注"也是灰的。
                                                        CarText {
                                                            text: panel.riskText(modelData)
                                                            fontPixelSize: Theme.fontCaption
                                                            color: panel.riskColor(modelData)
                                                        }
                                                        CarText {
                                                            Layout.fillWidth: true
                                                            text: modelData.confidence
                                                                  ? "· " + I18n.t("把握 %1%")
                                                                    .arg(Math.round(modelData.confidence * 100))
                                                                  : ""
                                                            fontPixelSize: Theme.fontCaption
                                                            color: Theme.outline
                                                            elide: Text.ElideRight
                                                        }
                                                        Rectangle {
                                                            objectName: "adviceWidgetIgnoreButton"
                                                            implicitWidth: ignoreLabel.implicitWidth + 22 * panel.uiScale
                                                            implicitHeight: Math.max(40, 40 * panel.uiScale)
                                                            radius: height / 2
                                                            color: Theme.raised
                                                            border.width: 1
                                                            border.color: Theme.outlineVariant
                                                            CarText {
                                                                id: ignoreLabel
                                                                anchors.centerIn: parent
                                                                text: I18n.t("忽略")
                                                                fontPixelSize: Theme.fontCaption
                                                            }
                                                            MouseArea {
                                                                anchors.fill: parent
                                                                cursorShape: Qt.PointingHandCursor
                                                                onClicked: panel.ignoreRow(modelData)
                                                            }
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }

                            // ---- 已忽略 ----
                            CarText {
                                Layout.fillWidth: true
                                text: I18n.t("已忽略（%1）").arg(panel.ignoredRules.length)
                                fontPixelSize: Theme.fontLabel
                                subdued: true
                            }
                            CarText {
                                Layout.fillWidth: true
                                visible: panel.ignoredRules.length === 0
                                text: I18n.t("没有忽略任何建议。")
                                fontPixelSize: Theme.fontCaption
                                subdued: true
                            }
                            Repeater {
                                model: panel.ignoredRules
                                delegate: Rectangle {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: Theme.hit * 0.8
                                    radius: Theme.shapeMedium
                                    color: Theme.surfaceContainer
                                    border.width: 1
                                    border.color: Theme.outlineVariant
                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.margins: Theme.gap * 0.5
                                        spacing: Theme.gap / 2
                                        CarText {
                                            Layout.fillWidth: true
                                            text: I18n.t("模块 %1 · %2")
                                                  .arg(modelData.moduleId)
                                                  .arg(modelData.ruleId)
                                            fontPixelSize: Theme.fontCaption
                                            elide: Text.ElideRight
                                        }
                                        CarText {
                                            text: modelData.risk
                                            fontPixelSize: Theme.fontCaption
                                            color: Theme.outline
                                        }
                                        Rectangle {
                                            implicitWidth: undoLabel.implicitWidth + 22 * panel.uiScale
                                            implicitHeight: Math.max(40, 40 * panel.uiScale)
                                            radius: height / 2
                                            color: Theme.raised
                                            border.width: 1
                                            border.color: Theme.outlineVariant
                                            CarText {
                                                id: undoLabel
                                                anchors.centerIn: parent
                                                text: I18n.t("恢复")
                                                fontPixelSize: Theme.fontCaption
                                            }
                                            MouseArea {
                                                anchors.fill: parent
                                                cursorShape: Qt.PointingHandCursor
                                                onClicked: panel.unignoreRule(modelData)
                                            }
                                        }
                                    }
                                }
                            }
                            Loader {
                                Layout.fillWidth: true
                                sourceComponent: settingsEntry
                            }
                        }
                    }
                }
                }
                // ---------------- 夜间建议二级页：从右侧滑入盖住内容区 ----------------
                // 建议页里只留一行入口（「夜间建议 · N 条 ›」），点开才滑入这一层；
                // 顶部胶囊仍露在外面，返回按钮滑回建议页。
                Item {
                    id: nightPage
                    objectName: "adviceWidgetNightPage"
                    width: parent.width
                    height: parent.height
                    x: panel.nightOpen ? 0 : width
                    visible: panel.nightOpen || x < width - 1
                    z: 10
                    Behavior on x {
                        NumberAnimation { duration: 240; easing.type: Easing.OutCubic }
                    }

                    Rectangle {
                        anchors.fill: parent
                        color: Theme.surface
                    }

                    ColumnLayout {
                        anchors.fill: parent
                        spacing: Theme.gap

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Theme.gap / 2
                            IconButton {
                                objectName: "adviceWidgetNightBack"
                                iconName: "arrow_back"
                                label: I18n.t("返回建议")
                                onClicked: panel.nightOpen = false
                            }
                            CarText {
                                Layout.fillWidth: true
                                heading: true
                                elide: Text.ElideRight
                                text: I18n.t("夜间建议")
                            }
                            CarText {
                                text: panel.nightRows.length + I18n.t(" 条")
                                fontPixelSize: Theme.fontCaption
                                subdued: true
                            }
                        }

                        Flickable {
                            id: nightPageScroll
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            clip: true
                            contentWidth: width
                            contentHeight: nightPageCards.implicitHeight
                            boundsBehavior: Flickable.StopAtBounds
                            flickableDirection: Flickable.VerticalFlick
                            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                            ColumnLayout {
                                id: nightPageCards
                                width: nightPageScroll.width
                                spacing: Theme.gap

                                CarText {
                                    Layout.fillWidth: true
                                    text: I18n.t("夜里安静时段自动检查一次；开关在「设置 → 智能建议与模型 → 本地 AI」。")
                                    fontPixelSize: Theme.fontCaption
                                    subdued: true
                                    wrapMode: Text.Wrap
                                }
                                CarText {
                                    Layout.fillWidth: true
                                    visible: panel.nightRows.length === 0
                                    text: I18n.t("还没有夜间建议。")
                                    fontPixelSize: Theme.fontNote
                                    subdued: true
                                }
                                Repeater {
                                    model: panel.nightRows
                                    delegate: Rectangle {
                                        required property var modelData
                                        Layout.fillWidth: true
                                        Layout.preferredHeight: nightPageRowInner.implicitHeight + Theme.gap * 1.5
                                        radius: Theme.shapeLarge
                                        color: Theme.surfaceContainer
                                        border.width: 1
                                        border.color: Theme.outlineVariant
                                        ColumnLayout {
                                            id: nightPageRowInner
                                            anchors.fill: parent
                                            anchors.margins: Theme.gap * 0.75
                                            spacing: 4 * panel.uiScale
                                            CarText {
                                                Layout.fillWidth: true
                                                text: modelData.text || ""
                                                fontPixelSize: Theme.fontNote
                                                wrapMode: Text.Wrap
                                            }
                                            RowLayout {
                                                Layout.fillWidth: true
                                                spacing: Theme.gap / 2
                                                Rectangle {
                                                    Layout.preferredWidth: 8 * panel.uiScale
                                                    Layout.preferredHeight: Layout.preferredWidth
                                                    radius: width / 2
                                                    color: panel.riskColor(modelData)
                                                }
                                                CarText {
                                                    Layout.fillWidth: true
                                                    text: panel.riskText(modelData) + " · "
                                                          + I18n.t("夜里自动生成")
                                                    fontPixelSize: Theme.fontCaption
                                                    color: Theme.outline
                                                    elide: Text.ElideRight
                                                }
                                                CarText {
                                                    text: panel.reformatTime(modelData.generated_at)
                                                    fontPixelSize: Theme.fontCaption
                                                    color: Theme.outline
                                                }
                                            }
                                        }
                                    }
                                }
                                Loader {
                                    Layout.fillWidth: true
                                    sourceComponent: settingsEntry
                                }
                            }
                        }
                    }
                }
            }

        }
    }
    // 推理开始 / 结束：只有用户主动点击才弹进度、暂停后台媒体；
    // 自动云推理（定时 / 早上补报）走同一条 advice.req，用户没操作，不该打扰。
    Connections {
        target: (typeof hypervisorClient !== "undefined") ? hypervisorClient : null
        function onAdviceGenerationStarted() {
            if (!hypervisorClient.adviceRequestByUser) return
            panel.showAdviceDialog("generating", "")
            if (panel.timeoutKnown) systemTools.pauseBackground()
        }
        function onLocalInferenceChanged() {
            if (hypervisorClient.localInference) return
            if (panel.timeoutKnown) systemTools.resumeBackground()
            if (!panel.adviceRequestedByUser) return
            panel.adviceRequestedByUser = false
            // 必须先看本次请求的错误码：advice 里可能还留着上一次的建议，拿
            // 「列表非空」当成「这次有结果」会让 NO_ADVICE 完全静默。
            const code = hypervisorClient.adviceError || ""
            if (code !== "") {
                const text = code === "NO_ADVICE"
                    ? I18n.t("当前数据没有需要提醒的异常，稍后有了新变化会再提示")
                    : I18n.t("提建议失败：%1").arg(code)
                panel.finishInference(false, text)
                return
            }
            if ((hypervisorClient.advice || []).length === 0) {
                panel.finishInference(false, I18n.t("本次没有新的建议，可稍后再试"))
                return
            }
            const signature = panel.adviceSignature()
            const unchanged = panel.lastAdviceSignature !== ""
                              && signature === panel.lastAdviceSignature
            panel.lastAdviceSignature = signature
            // 内容没变也要给一句提示，否则连点第二次看起来什么都没发生。
            panel.finishInference(!unchanged, unchanged
                ? I18n.t("没有新的建议，当前这几条仍然适用") : "")
        }
        // 云端还在跑：本地结果先被暂存，这时别急着显示「还没有建议」。
        function onL1outPendingChanged() {
            if (hypervisorClient.l1outPending) panel.showToast(I18n.t("云端正在生成，请稍候"))
        }
    }
    Timer {
        id: finishDelayTimer
        property bool hasAdvice: false
        property string text: ""
        interval: 100
        onTriggered: panel.applyInferenceFinish(hasAdvice, text)
    }
    Timer {
        id: toastTimer
        interval: 2200
        onTriggered: panel.toastText = ""
    }

    // 模块筛选列表：非模态，点外面就关。条数只在这里显示。
    Popup {
        id: moduleFilterPopup
        objectName: "adviceWidgetModuleFilterPopup"
        parent: panel
        anchors.centerIn: panel
        width: Math.min(300 * panel.uiScale, panel.width - Theme.gap * 3)
        modal: false
        padding: Theme.gap
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surfaceContainerHigh
            border.width: 1
            border.color: Theme.outline
        }
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            Repeater {
                model: [{ moduleId: 0, name: I18n.t("全部模块"), count: panel.adviceCountFor(0) }]
                       .concat(panel.moduleEntries.map(function(entry) {
                           return { moduleId: entry.moduleId,
                                    name: panel.moduleLabel(entry),
                                    count: panel.adviceCountFor(entry.moduleId) }
                       }))
                delegate: Rectangle {
                    required property var modelData
                    Layout.fillWidth: true
                    implicitHeight: Math.max(40, 40 * panel.uiScale)
                    radius: Theme.shapeMedium
                    color: panel.selectedModuleId === modelData.moduleId
                           ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.18)
                           : (filterRowMouse.containsMouse ? Theme.surfaceContainer : "transparent")
                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: Theme.gap * 0.5
                        spacing: Theme.gap / 2
                        CarText {
                            Layout.fillWidth: true
                            text: modelData.name
                            fontPixelSize: Theme.fontNote
                            elide: Text.ElideRight
                        }
                        CarText {
                            text: modelData.count + I18n.t(" 条")
                            fontPixelSize: Theme.fontCaption
                            subdued: true
                        }
                    }
                    MouseArea {
                        id: filterRowMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            panel.selectedModuleId = modelData.moduleId
                            moduleFilterPopup.close()
                        }
                    }
                }
            }
        }
    }

    Popup {
        id: adviceDialog
        objectName: "adviceWidgetDialog"
        parent: panel
        anchors.centerIn: parent
        width: Math.min(340 * panel.uiScale, panel.width - Theme.gap * 3)
        modal: true
        visible: panel.adviceDialogOpen
        closePolicy: Popup.NoAutoClose
        padding: Theme.gap
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surfaceContainerHigh
            border.width: 1
            border.color: Theme.outline
        }
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            BusyIndicator {
                visible: panel.adviceDialogMode === "generating"
                running: visible
                Layout.preferredWidth: 52 * panel.uiScale
                Layout.preferredHeight: 52 * panel.uiScale
                Layout.alignment: Qt.AlignHCenter
            }
            CarText {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                text: panel.adviceDialogMode === "generating"
                      ? I18n.t("没网络，正在用本地 AI 处理，请稍候")
                      : panel.adviceDialogText
            }
            CarText {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                visible: panel.adviceDialogMode === "generating"
                text: I18n.t("已暂停媒体/浏览器/天气，%1 秒超时")
                      .arg(panel.timeoutKnown ? Math.round(systemTools.adviceTimeoutMs / 1000) : 15)
                fontPixelSize: Theme.fontCaption
                subdued: true
                wrapMode: Text.Wrap
            }
            CarButton {
                Layout.fillWidth: true
                text: panel.adviceDialogMode === "generating" ? I18n.t("取消")
                                                              : I18n.t("知道了")
                onClicked: panel.closeAdviceDialog()
            }
        }
    }

    // 底部轻提示（忽略 / 恢复 / 历史刷新等），不遮挡操作。
    Rectangle {
        objectName: "adviceWidgetToast"
        visible: panel.toastText !== ""
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: Theme.gap * 1.5
        width: Math.min(parent.width - Theme.gap * 3,
                        toastLabel.implicitWidth + Theme.gap * 2)
        height: toastLabel.implicitHeight + Theme.gap
        radius: height / 2
        color: Theme.surfaceContainerHigh
        border.width: 1
        border.color: Theme.outline
        z: 50
        CarText {
            id: toastLabel
            anchors.centerIn: parent
            width: parent.width - Theme.gap
            text: panel.toastText
            fontPixelSize: Theme.fontCaption
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
        }
    }

}
