import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 建议「助手」面板。
//
// 打开方式不动：zoom 从左上角等比放大 / slide 从左侧滑入，由 Main.qml 的
// advicePanelAnimation 决定；面板占屏幕左半边，主界面让位逻辑也在 Main。
// 本文件只负责面板内部的排版与视觉（2026-12 按设置页规范整体重做）：
//   - 字号统一到设置页字阶：分组 20 DemiBold / 正文 18 / 说明 17，不再有 9px 小字；
//   - 图标全部换 s_ 新图标（展开箭头用 s_chevron_right 旋转，不再用不存在的
//     expand_less / expand_more 拼图）；
//   - 顶部分段与设置页顶栏同款 pill（32 高视觉、48 热区、选中 accent 底）；
//   - 设置入口只留顶栏一个，删掉原来每页末尾重复的四张卡。
//
// 内容三页（信息架构未变）：建议 / 历史 / 模块；夜间建议是从右侧滑入的二级页。
// 「建议链路 / 本地模型」两块只读状态已搬进「设置 → 智能建议 → 运行状态」，
// 面板只留建议本身。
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
    // 夜间建议的二级页：折叠成一行入口，点开从右侧滑入盖住内容区（分段仍可见）。
    property bool nightOpen: false

    signal closeRequested()
    signal settingsRequested()
    // 点开某个已连接模块：由 Main 接管，在助手之上整屏显示它的 QML 页面。
    signal modulePageRequested(string instance)

    // 「已连接模块」行的数据胶囊（C++ ModuleSummaryModel）。
    //
    // 每项：{ instance, title, moduleId, connected, declared, stale, timeText,
    //        badges: [{ text, stale }] }
    //
    // 值来自 module_records 里该模块最新一条记录，按 manifest 的
    // data_schema.records.<名>.summary 声明渲染 —— 所以模块页没打开也有数据，
    // 模块自己也不需要写界面代码。断连的模块保留 24 小时并显示「已断开」。
    readonly property var connectedModuleSummaries: {
        if (typeof moduleSummaryModel === "undefined" || !moduleSummaryModel)
            return []
        return moduleSummaryModel.summaries
    }
    // 面板可见时才轮询落库的最新值：模块数据由 daemon 直接写库，
    // 没有信号通知 QML，只能定时拉。
    Timer {
        interval: 20000
        running: panel.visible && panel.pageIndex === 2
        repeat: true
        onTriggered: if (typeof moduleSummaryModel !== "undefined" && moduleSummaryModel)
                         moduleSummaryModel.refresh()
    }
    onVisibleChanged: if (visible && typeof moduleSummaryModel !== "undefined" && moduleSummaryModel)
                          moduleSummaryModel.refresh()

    // 面板固定占屏幕左半边：主页让出等宽、内容按剩余宽度重排（不整体缩放，
    // 以免字号跟着变小）。半宽是产品要求，别再按内容多少回调窄。
    readonly property real panelWidth: parent ? parent.width * 0.5 : 512

    width: panelWidth
    height: parent ? parent.height - topInset - bottomInset : 0
    y: topInset
    // 入场 / 退场：从左下角向右上角**等比放大**（老式 Windows 还原窗口的观感），
    // 关闭时反向缩回左下角。transformOrigin 定在左下角，缩放不改布局尺寸。
    // 两种入场动画，由「设置 → 个性化 → 动画」切换：
    //   slide = 从左侧滑入（190ms OutCubic，不淡入）
    //   zoom  = 左下角等比放大 + 淡入（200ms OutQuad）
    property string animationStyle: "zoom"
    readonly property bool slideMode: animationStyle === "slide"
    function setAnimationStyle(style) {
        animationStyle = style === "slide" ? "slide" : "zoom"
    }
    Component.onCompleted: refreshIgnoredRules()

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
    Behavior on scale {
        enabled: !panel.slideMode
        NumberAnimation { duration: 200; easing.type: Easing.OutQuad }
    }
    Behavior on opacity {
        enabled: !panel.slideMode
        NumberAnimation { duration: 170; easing.type: Easing.OutQuad }
    }

    // ------------------------------------------------------------ 数据
    // 演示模式（`--demo`）：面板直接吃本地假数据，方便在没有真实 ESP 设备与
    // 模块链路时核对 UI。生产模式永远走 hypervisorClient。
    readonly property bool demoActive: (typeof demoMode !== "undefined" && demoMode)
                                       ? demoMode.active === true : false
    readonly property var demoAdviceRows: demoActive ? [
        { module_id: 80, ruleId: "demo.plant.soil", risk: "alert", confidence: 0.86,
          text: "盆栽土壤湿度 18%，已低于警戒线，请立即浇水。",
          generated_at: Date.now() - 120000, metric: "soil_moisture" },
        { module_id: 81, ruleId: "demo.air.co2", risk: "watch", confidence: 0.74,
          text: "空气质量：CO₂ 浓度 1180 ppm，建议开窗通风。",
          generated_at: Date.now() - 300000, metric: "co2" },
        { module_id: 82, ruleId: "demo.water.ph", risk: "watch", confidence: 0.68,
          text: "水质 pH 6.2 偏酸，换水后观察两小时。",
          generated_at: Date.now() - 900000, metric: "ph" },
        { module_id: 80, ruleId: "demo.plant.light", risk: "normal", confidence: 0.9,
          text: "光照 420 lux，处于绿萝适宜区间。",
          generated_at: Date.now() - 1800000, metric: "lux" }
    ] : []
    readonly property var demoHistoryRows: demoActive ? [
        { text: "昨晚室温 26.4℃，比前天高 1.8℃，注意通风。", risk: "watch",
          generated_at: Date.now() - 8 * 3600000, module_id: 80 },
        { text: "今日累计浇水 120 ml，土壤湿度回到 42%。", risk: "normal",
          generated_at: Date.now() - 26 * 3600000, module_id: 80 }
    ] : []
    readonly property var demoNightRows: demoActive ? [
        { text: "夜间 3 点检测到一次短时断连，已自动重连。", risk: "watch",
          generated_at: Date.now() - 3 * 3600000, confidence: 0.8 },
        { text: "凌晨室内 CO₂ 偏高（1320 ppm），建议睡前开窗。", risk: "alert",
          generated_at: Date.now() - 9 * 3600000, confidence: 0.88 }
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
            // 收起时回到「建议」首页：否则下次打开会停在上次的夜间/模块页。
            nightOpen = false
            expandedModuleId = -1
            pageIndex = 0
            pager.currentIndex = 0
            selectedModuleId = 0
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
    // 点下去先把失败情况说清楚（没数据 / 正在连 / 上一次没跑完），成功则等
    // daemon 受理（adviceGenerationStarted）才显示进度；结束后按「出错 / 没有新
    // 建议 / 内容和上次一样」给不同文案，并且弹窗至少显示 1.5s，避免一闪而过。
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
            showAdviceDialog("info", I18n.t("已获取 %1 条建议").arg(adviceItems.length))
            return
        }
        showAdviceDialog("info", text)
    }

    // ------------------------------------------------------------ 通用小件
    // 分段按钮：与设置页顶栏同款（32 高视觉、48 热区、选中 accent 底 + 深色字）。
    component PagePill: Rectangle {
        id: pill
        property string label: ""
        property string iconName: ""
        property bool selected: false
        implicitWidth: pillRow.width + Theme.gap * 1.5
        implicitHeight: 32
        radius: Theme.shapeFull
        color: pill.selected ? Theme.accent : Theme.surface
        border.width: 1
        border.color: pill.selected ? Theme.accent : Theme.outlineVariant

        // Row/Column 会按 Positioner 的规则纵向顶对齐，图标要自己居中，
        // 所以这里用 Item + 锚点，而不是 Row。
        Item {
            id: pillRow
            anchors.centerIn: parent
            width: pillIcon.width + 6 + pillLabel.implicitWidth
            height: Math.max(pillIcon.height, pillLabel.implicitHeight)
            MaterialIcon {
                id: pillIcon
                anchors.left: parent.left
                anchors.verticalCenter: parent.verticalCenter
                width: 16
                height: width
                name: pill.iconName
                tint: pill.selected ? Theme.accentInk : Theme.onSurfaceVariant
            }
            CarText {
                id: pillLabel
                anchors.left: pillIcon.right
                anchors.leftMargin: 6
                anchors.verticalCenter: parent.verticalCenter
                text: pill.label
                fontPixelSize: Theme.fontGroup
                color: pill.selected ? Theme.accentInk : Theme.foreground
            }
        }
        Accessible.name: pill.label
    }

    // 一条建议：左侧风险色条 + 正文 18 + 副行 17。
    component AdviceLine: Item {
        id: line
        // 行号由外层 delegate 显式传入：内联组件的绑定作用域看不到 Repeater
        // 的上下文属性 index，声明成 required 又会在非 delegate 用法里报错。
        property int index: 0
        property string body: ""
        property string meta: ""
        property var rowData: null
        property bool showDivider: false
        property bool compact: false
        width: parent ? parent.width : 0
        implicitHeight: lineColumn.implicitHeight + Theme.gap * 1.2 + (showDivider ? 1 : 0)

        Rectangle {
            visible: line.rowData !== null
            x: Theme.gap
            y: Theme.gap * 0.6
            width: 4
            height: Math.max(14, lineColumn.height - Theme.gap * 0.4)
            radius: 2
            color: line.rowData !== null ? panel.riskColor(line.rowData) : "transparent"
        }
        Column {
            id: lineColumn
            x: Theme.gap * 1.75
            y: Theme.gap * 0.6
            width: line.width - Theme.gap * 2.75
            spacing: 2
            CarText {
                width: parent.width
                text: line.body
                wrapMode: Text.Wrap
                elide: Text.ElideRight
                maximumLineCount: line.compact ? 3 : 6
            }
            CarText {
                width: parent.width
                visible: line.meta !== ""
                text: line.meta
                fontPixelSize: Theme.fontDesc
                subdued: true
                elide: Text.ElideRight
                maximumLineCount: 1
            }
        }
        Rectangle {
            visible: line.showDivider
            anchors.bottom: parent.bottom
            x: Theme.gap
            width: parent.width - Theme.gap * 2
            height: 1
            color: Theme.outlineVariant
            opacity: 0.6
        }
    }

    // 空态行：不用 SettingsHint——它放在分组卡的 Column 里不参与高度计算，
    // 卡片会塌成一条线（设置页踩过同样的坑）。
    component EmptyLine: Item {
        id: empty
        property string text: ""
        width: parent ? parent.width : 0
        implicitHeight: 56
        CarText {
            x: Theme.gap
            anchors.verticalCenter: parent.verticalCenter
            width: empty.width - Theme.gap * 2
            text: empty.text
            color: Theme.onSurfaceVariant
            elide: Text.ElideRight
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

                CarText {
                    text: I18n.t("助手")
                    fontPixelSize: Theme.fontGroup
                    font.weight: Font.DemiBold
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                }
                // 主操作固定在顶栏：面板再长也不用滚到底才能提建议。
                // compact 形态的底色优先级高于 accent，主操作要强调就显式给底色。
                CarButton {
                    objectName: "adviceWidgetsGenerate"
                    compact: true
                    buttonColor: panel.busy ? Theme.surfaceContainerHigh : Theme.accent
                    textColor: panel.busy ? Theme.disabledText : Theme.accentInk
                    text: panel.busy ? I18n.t("生成中…") : I18n.t("提建议")
                    enabled: !panel.busy
                    onClicked: panel.requestAdvice()
                }
                IconButton {
                    objectName: "adviceWidgetsSettings"
                    iconName: "s_settings"
                    label: I18n.t("建议与模型设置")
                    onClicked: panel.settingsRequested()
                }
                IconButton {
                    objectName: "adviceWidgetsClose"
                    iconName: "s_close"
                    label: I18n.t("关闭助手面板")
                    onClicked: panel.closeRequested()
                }
                // pastel 彩蛋：解锁后才出现的小徽章，没有任何入口文字提示。
                Image {
                    objectName: "adviceWidgetPastelBadge"
                    visible: (typeof hypervisorClient !== "undefined" && hypervisorClient)
                             && hypervisorClient.pastelEggUnlocked
                    source: "qrc:/pastel/pastel-badge.png"
                    Layout.preferredWidth: 26 * panel.uiScale
                    Layout.preferredHeight: Layout.preferredWidth
                    fillMode: Image.PreserveAspectFit
                    smooth: true
                    Layout.alignment: Qt.AlignVCenter
                }
            }

            // ---------------- 分段（与设置页顶栏同款）----------------
            Item {
                Layout.fillWidth: true
                Layout.preferredHeight: Theme.hit
                Row {
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: Theme.gap / 2
                    PagePill {
                        label: I18n.t("建议")
                        iconName: "s_sparkles"
                        selected: panel.pageIndex === 0
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: panel.goPage(0)
                        }
                    }
                    PagePill {
                        label: I18n.t("历史")
                        iconName: "s_history"
                        selected: panel.pageIndex === 1
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: panel.goPage(1)
                        }
                    }
                    PagePill {
                        label: I18n.t("模块")
                        iconName: "s_extension"
                        selected: panel.pageIndex === 2
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: panel.goPage(2)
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
                            contentHeight: personalColumn.implicitHeight
                            boundsBehavior: Flickable.StopAtBounds
                            flickableDirection: Flickable.VerticalFlick
                            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                            ColumnLayout {
                                id: personalColumn
                                width: personalScroll.width
                                spacing: Theme.gap

                                // ---- 当前建议 ----
                                SettingsSection {
                                    Layout.fillWidth: true
                                    title: I18n.t("当前建议")

                                    // 工具栏：筛选 + 风险徽标靠左，刷新靠右。
                                    Item {
                                        objectName: "adviceWidgetCurrent"
                                        width: parent.width
                                        height: Theme.hit

                                        Row {
                                            anchors.left: parent.left
                                            anchors.leftMargin: Theme.gap
                                            anchors.verticalCenter: parent.verticalCenter
                                            spacing: Theme.gap / 2

                                            CarButton {
                                                objectName: "adviceWidgetModuleFilter"
                                                compact: true
                                                text: panel.selectedModuleId === 0
                                                      ? I18n.t("全部模块")
                                                      : panel.moduleNameFor(panel.selectedModuleId)
                                                onClicked: moduleFilterPopup.open()
                                            }
                                            Rectangle {
                                                visible: panel.filteredAdvice.length > 0
                                                anchors.verticalCenter: parent.verticalCenter
                                                implicitWidth: riskLabel.implicitWidth + Theme.gap * 1.5
                                                implicitHeight: 26
                                                radius: Theme.shapeFull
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
                                                    fontPixelSize: Theme.fontDesc
                                                    color: panel.riskColor(panel.currentItem)
                                                }
                                            }
                                        }
                                        IconButton {
                                            objectName: "adviceWidgetRefresh"
                                            anchors.right: parent.right
                                            anchors.rightMargin: Theme.gap / 2
                                            anchors.verticalCenter: parent.verticalCenter
                                            iconName: "s_refresh"
                                            label: panel.busy ? I18n.t("正在生成")
                                                              : I18n.t("重新生成建议")
                                            enabled: typeof hypervisorClient !== "undefined"
                                                     && hypervisorClient && !panel.busy
                                            onClicked: panel.requestAdvice()
                                        }
                                    }

                                    // 正文：建议本身，18px 换行。
                                    Item {
                                        width: parent.width
                                        implicitHeight: currentBody.implicitHeight + Theme.gap

                                        CarText {
                                            id: currentBody
                                            x: Theme.gap
                                            y: Theme.gap * 0.5
                                            width: parent.width - Theme.gap * 2
                                            text: panel.busy ? I18n.t("正在生成建议…")
                                                : panel.filteredAdvice.length > 0
                                                  ? (panel.currentItem ? panel.currentItem.text : "")
                                                  : panel.selectedModuleId > 0
                                                    ? I18n.t("这个模块还没有建议")
                                                    : I18n.t("还没有建议")
                                            wrapMode: Text.Wrap
                                            maximumLineCount: 6
                                            elide: Text.ElideRight
                                        }
                                    }

                                    // 来源与降级说明。
                                    Item {
                                        width: parent.width
                                        visible: panel.filteredAdvice.length > 0
                                        implicitHeight: currentSource.implicitHeight + Theme.gap * 0.75

                                        CarText {
                                            id: currentSource
                                            x: Theme.gap
                                            width: parent.width - Theme.gap * 2
                                            text: panel.sourceLabel()
                                                  + (typeof hypervisorClient !== "undefined" && hypervisorClient
                                                     && hypervisorClient.cloudFallbackNotice
                                                     ? " · " + hypervisorClient.cloudFallbackNotice : "")
                                            fontPixelSize: Theme.fontDesc
                                            subdued: true
                                            elide: Text.ElideRight
                                            maximumLineCount: 2
                                            wrapMode: Text.Wrap
                                        }
                                    }
                                }

                                // ---- 其余建议 ----
                                SettingsSection {
                                    Layout.fillWidth: true
                                    visible: panel.filteredAdvice.length > 1
                                    title: I18n.t("其余建议")

                                    Repeater {
                                        model: panel.filteredAdvice.length > 1
                                               ? panel.filteredAdvice.slice(1) : []
                                        delegate: Item {
                                            id: moreItem
                                            required property int index
                                            required property var modelData
                                            width: parent ? parent.width : 0
                                            implicitHeight: moreLine.implicitHeight

                                            AdviceLine {
                                                id: moreLine
                                                width: parent.width
                                                index: moreItem.index
                                                showDivider: moreItem.index < panel.filteredAdvice.length - 2
                                                rowData: moreItem.modelData
                                                body: moreItem.modelData.text || ""
                                                meta: panel.riskText(moreItem.modelData)
                                                      + (moreItem.modelData.confidence
                                                         ? " · " + I18n.t("把握 %1%")
                                                           .arg(Math.round(moreItem.modelData.confidence * 100))
                                                         : "")
                                            }
                                        }
                                    }
                                }

                                // ---- 夜间建议入口 ----
                                SettingsSection {
                                    Layout.fillWidth: true
                                    title: ""

                                    // 整行可点：SettingsRow 的附加子项都会进右侧控件槽，
                                    // 想在整行上接点击只能在外面包一层，热区放在下层，
                                    // 右侧箭头仍然自己可点。
                                    Item {
                                        width: parent.width
                                        implicitHeight: nightRow.implicitHeight

                                        MouseArea {
                                            anchors.fill: parent
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: panel.nightOpen = true
                                        }
                                        SettingsRow {
                                            id: nightRow
                                            objectName: "adviceWidgetNightEntry"
                                            iconName: "s_moon"
                                            title: I18n.t("夜间建议")
                                            value: panel.nightRows.length > 0
                                                   ? panel.nightRows.length + " " + I18n.t("条")
                                                   : I18n.t("暂无")
                                            IconButton {
                                                iconName: "s_chevron_right"
                                                label: I18n.t("查看夜间建议")
                                                onClicked: panel.nightOpen = true
                                            }
                                        }
                                    }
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
                            contentHeight: historyColumn.implicitHeight
                            boundsBehavior: Flickable.StopAtBounds
                            flickableDirection: Flickable.VerticalFlick
                            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                            ColumnLayout {
                                id: historyColumn
                                width: historyScroll.width
                                spacing: Theme.gap

                                SettingsSection {
                                    Layout.fillWidth: true
                                    title: I18n.t("历史建议")

                                    SettingsRow {
                                        title: I18n.t("历史记录")
                                        value: panel.connected
                                               ? panel.historyRows.length + " " + I18n.t("条")
                                               : I18n.t("未连接")
                                        valueColor: panel.connected ? Theme.foreground : Theme.warning
                                        IconButton {
                                            objectName: "adviceWidgetHistoryRefresh"
                                            iconName: "s_refresh"
                                            label: I18n.t("读取历史建议")
                                            enabled: panel.connected && !panel.historyLoading
                                            onClicked: panel.loadHistory(true)
                                        }
                                    }

                                    Repeater {
                                        model: panel.historyRows
                                        delegate: Item {
                                            id: historyItem
                                            required property int index
                                            required property var modelData
                                            width: parent ? parent.width : 0
                                            implicitHeight: historyLine.implicitHeight

                                            AdviceLine {
                                                id: historyLine
                                                width: parent.width
                                                index: historyItem.index
                                                showDivider: historyItem.index < panel.historyRows.length - 1
                                                rowData: historyItem.modelData
                                                body: historyItem.modelData.text || ""
                                                meta: panel.reformatTime(historyItem.modelData.generated_at)
                                                      + (historyItem.modelData.moduleId
                                                         ? " · " + I18n.t("模块 %1").arg(historyItem.modelData.moduleId)
                                                         : "")
                                            }
                                        }
                                    }

                                    EmptyLine {
                                        visible: !panel.historyLoading && panel.historyError === ""
                                                 && panel.historyRows.length === 0
                                        text: panel.connected ? I18n.t("还没有历史建议")
                                                              : I18n.t("连接后可读取历史建议")
                                    }
                                }

                                SettingsRow {
                                    visible: panel.historyLoading
                                    title: I18n.t("正在读取历史…")
                                }

                                SettingsHint {
                                    Layout.fillWidth: true
                                    visible: !panel.historyLoading && panel.historyError !== ""
                                    warning: true
                                    iconName: "s_warning"
                                    text: I18n.t("历史读取失败：%1").arg(panel.historyError)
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
                            contentHeight: mgmtColumn.implicitHeight
                            boundsBehavior: Flickable.StopAtBounds
                            flickableDirection: Flickable.VerticalFlick
                            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                            ColumnLayout {
                                id: mgmtColumn
                                width: mgmtScroll.width
                                spacing: Theme.gap

                                // ---- 已连接模块：点开整屏显示模块页面 ----
                                // 行右侧是数据胶囊（最多 3 个），值来自 module_records
                                // 里该模块最新一条记录，按 manifest 的 summary 声明渲染。
                                // 断连的模块保留 24 小时：设备刚拔掉时用户最需要看到
                                // 「已断开」，行不能跟着消失。
                                SettingsSection {
                                    Layout.fillWidth: true
                                    title: I18n.t("已连接模块")

                                    Repeater {
                                        model: panel.connectedModuleSummaries
                                        // 两行式自定义行：上行「模块名 + 打开按钮」，下行数据胶囊。
                                        // 不用 SettingsRow 的右侧槽：槽宽是遍历子项 width 累加出来的，
                                        // 对 Repeater 生成的动态内容会在子项建好之前算成 0，槽就贴到
                                        // 行右缘、整排胶囊溢出到卡片外（实测反复出现）。
                                        // 两行式自定义行：上行「模块名 + 打开按钮」，下行一行数据文字。
                                        // 不用 SettingsRow 的右侧槽：槽宽是遍历子项 width 累加出来的，
                                        // 对 Repeater 生成的动态内容会在子项建好之前算成 0，槽就贴到
                                        // 行右缘、内容溢出到卡片外（实测反复出现）。
                                        //
                                        // 数据区刻意不用胶囊（底色+边框）：一行 2～3 个胶囊在 480px
                                        // 宽的面板里显得很臃肿，纯文字「128/82 mmHg · 64 次/分」
                                        // 信息密度更高，也和下面「模块建议」的排版一致。
                                        delegate: Item {
                                            id: moduleSummaryRow
                                            required property var modelData
                                            required property int index
                                            width: parent ? parent.width : 0
                                            // 两行：标题 18px + 数据 17px，上下各 4px。
                                            // 60 足够放下两行，又比带底色的胶囊版（72）紧凑。
                                            implicitHeight: 60

                                            // 整行可点：以前只有右侧箭头是热区，用户点模块名
                                            // 或数据胶囊没有任何反应，看起来像「打不开」。
                                            // MouseArea 放在最底层，右侧 IconButton 仍在上层
                                            // 接收自己的点击，不抢它的触摸。
                                            MouseArea {
                                                anchors.fill: parent
                                                cursorShape: Qt.PointingHandCursor
                                                onClicked: panel.modulePageRequested(moduleSummaryRow.modelData.instance)
                                            }

                                            // 数据行：值 + 单位用「 · 」连接；过期补采集时间。
                                            // 没有数据时显示状态词（已断开 / 暂无数据 / 已连接）。
                                            readonly property string detailText: {
                                                const parts = []
                                                const badges = moduleSummaryRow.modelData.badges || []
                                                for (let i = 0; i < badges.length; ++i)
                                                    parts.push(String(badges[i].text))
                                                if (parts.length === 0) {
                                                    if (!moduleSummaryRow.modelData.connected)
                                                        parts.push(I18n.t("已断开"))
                                                    else if (moduleSummaryRow.modelData.declared)
                                                        parts.push(I18n.t("暂无数据"))
                                                    else
                                                        parts.push(I18n.t("已连接"))
                                                } else if (moduleSummaryRow.modelData.stale
                                                           && moduleSummaryRow.modelData.timeText !== "") {
                                                    parts.push(moduleSummaryRow.modelData.timeText)
                                                }
                                                return parts.join(" · ")
                                            }

                                            Rectangle {
                                                visible: index > 0
                                                anchors.left: parent.left
                                                anchors.right: parent.right
                                                anchors.top: parent.top
                                                anchors.leftMargin: Theme.gap
                                                anchors.rightMargin: Theme.gap
                                                height: 1
                                                color: Theme.outlineVariant
                                                opacity: 0.6
                                            }

                                            MaterialIcon {
                                                id: moduleIcon
                                                anchors.left: parent.left
                                                anchors.leftMargin: Theme.gap
                                                // 与标题行对齐：两行式里行中心落在数据行上，
                                                // 居中会显得图标偏低。
                                                anchors.verticalCenter: moduleTitle.verticalCenter
                                                width: 18
                                                height: 18
                                                name: "s_extension"
                                                tint: Theme.onSurfaceVariant
                                            }

                                            IconButton {
                                                id: moduleOpenButton
                                                objectName: "adviceModuleOpen_" + moduleSummaryRow.modelData.instance
                                                anchors.right: parent.right
                                                // 图标离卡片右缘留一个完整 gap：原来贴着边框，
                                                // 48px 触摸热区看起来和卡片边框压在一起。
                                                anchors.rightMargin: Theme.gap
                                                anchors.verticalCenter: parent.verticalCenter
                                                glyphSize: 18
                                                iconName: "s_chevron_right"
                                                label: I18n.t("打开模块页面")
                                                onClicked: panel.modulePageRequested(moduleSummaryRow.modelData.instance)
                                            }

                                            CarText {
                                                id: moduleTitle
                                                anchors.left: moduleIcon.right
                                                anchors.leftMargin: Theme.gap
                                                anchors.right: moduleOpenButton.left
                                                anchors.rightMargin: Theme.gap
                                                anchors.top: parent.top
                                                anchors.topMargin: 4
                                                text: moduleSummaryRow.modelData.title
                                                      || moduleSummaryRow.modelData.instance
                                                fontPixelSize: Theme.fontState
                                                elide: Text.ElideRight
                                                maximumLineCount: 1
                                            }

                                            CarText {
                                                id: moduleDetail
                                                anchors.left: moduleIcon.right
                                                anchors.leftMargin: Theme.gap
                                                anchors.right: moduleOpenButton.left
                                                anchors.rightMargin: Theme.gap
                                                anchors.bottom: parent.bottom
                                                anchors.bottomMargin: 4
                                                text: moduleSummaryRow.detailText
                                                // 比标题低一档（18 → 17）：1024×600 下约 12.75px，
                                                // 仍然读得清；靠颜色（onSurfaceVariant）弱化，
                                                // 不再靠缩小字号，避免小屏上糊成一片。
                                                fontPixelSize: Theme.fontDesc
                                                // 过期整行变灰：值仍然可读，但一眼能看出不是刚采的。
                                                color: moduleSummaryRow.modelData.stale
                                                       ? Theme.outline : Theme.onSurfaceVariant
                                                elide: Text.ElideRight
                                                maximumLineCount: 1
                                            }
                                        }
                                    }

                                    EmptyLine {
                                        visible: panel.connectedModuleSummaries.length === 0
                                        text: I18n.t("还没有接入模块")
                                    }
                                }

                                // ---- 每模块建议：点标题展开 ----
                                SettingsSection {
                                    Layout.fillWidth: true
                                    title: I18n.t("模块建议")

                                    Repeater {
                                        model: panel.moduleSummaries
                                        delegate: Column {
                                            id: moduleGroup
                                            required property var modelData
                                            width: parent ? parent.width : 0
                                            spacing: 0

                                            SettingsRow {
                                                showDivider: true
                                                title: moduleGroup.modelData.label
                                                value: moduleGroup.modelData.count + " " + I18n.t("条")
                                                       + " · "
                                                       + (moduleGroup.modelData.connected
                                                          ? I18n.t("在线") : I18n.t("离线"))
                                                IconButton {
                                                    iconName: "s_chevron_right"
                                                    label: panel.expandedModuleId === moduleGroup.modelData.moduleId
                                                           ? I18n.t("收起") : I18n.t("展开")
                                                    rotation: panel.expandedModuleId === moduleGroup.modelData.moduleId
                                                              ? 90 : 0
                                                    onClicked: panel.expandedModuleId =
                                                               panel.expandedModuleId === moduleGroup.modelData.moduleId
                                                               ? -1 : moduleGroup.modelData.moduleId
                                                }
                                            }

                                            Repeater {
                                                model: panel.expandedModuleId === moduleGroup.modelData.moduleId
                                                       ? moduleGroup.modelData.rows : []
                                                delegate: Item {
                                                    id: moduleAdviceItem
                                                    required property int index
                                                    required property var modelData
                                                    width: moduleGroup.width
                                                    implicitHeight: Math.max(Theme.hit,
                                                                             ignoreLine.implicitHeight)

                                                    AdviceLine {
                                                        id: ignoreLine
                                                        width: parent.width - Theme.hit
                                                        index: moduleAdviceItem.index
                                                        rowData: moduleAdviceItem.modelData
                                                        body: moduleAdviceItem.modelData.text || ""
                                                        meta: panel.riskText(moduleAdviceItem.modelData)
                                                              + (moduleAdviceItem.modelData.confidence
                                                                 ? " · " + I18n.t("把握 %1%")
                                                                   .arg(Math.round(moduleAdviceItem.modelData.confidence * 100))
                                                                 : "")
                                                    }
                                                    IconButton {
                                                        objectName: "adviceWidgetIgnoreButton"
                                                        anchors.right: parent.right
                                                        anchors.rightMargin: Theme.gap / 2
                                                        anchors.verticalCenter: parent.verticalCenter
                                                        iconName: "s_eye_off"
                                                        label: I18n.t("忽略")
                                                        onClicked: panel.ignoreRow(modelData)
                                                    }
                                                }
                                            }

                                            EmptyLine {
                                                visible: panel.expandedModuleId === moduleGroup.modelData.moduleId
                                                         && moduleGroup.modelData.rows.length === 0
                                                text: I18n.t("这个模块没有建议")
                                            }
                                        }
                                    }

                                    EmptyLine {
                                        visible: panel.moduleSummaries.length === 0
                                        text: I18n.t("还没有模块建议")
                                    }
                                }

                                // ---- 已忽略规则：可恢复 ----
                                SettingsSection {
                                    Layout.fillWidth: true
                                    title: I18n.t("已忽略（%1）").arg(panel.ignoredRules.length)

                                    Repeater {
                                        model: panel.ignoredRules
                                        delegate: SettingsRow {
                                            required property int index
                                            required property var modelData
                                            showDivider: index > 0
                                            title: panel.moduleNameFor(modelData.moduleId || 0)
                                                   + " · " + (modelData.ruleId || "")
                                            value: panel.riskText(modelData)
                                            valueColor: panel.riskColor(modelData)
                                            IconButton {
                                                objectName: "adviceWidgetUnignoreButton"
                                                iconName: "s_eye"
                                                label: I18n.t("恢复")
                                                onClicked: panel.unignoreRule(modelData)
                                            }
                                        }
                                    }

                                    EmptyLine {
                                        visible: panel.ignoredRules.length === 0
                                        text: I18n.t("没有忽略任何建议")
                                    }
                                }
                            }
                        }
                    }
                }

                // ---------------- 夜间二级页（从右侧滑入，盖住内容区）----------------
                Item {
                    id: nightPage
                    objectName: "adviceWidgetNightPage"
                    width: parent.width
                    height: parent.height
                    x: panel.nightOpen ? 0 : width
                    visible: x < width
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
                                iconName: "s_chevron_left"
                                label: I18n.t("返回建议")
                                onClicked: panel.nightOpen = false
                            }
                            CarText {
                                Layout.fillWidth: true
                                text: I18n.t("夜间建议")
                                fontPixelSize: Theme.fontGroup
                                font.weight: Font.DemiBold
                                elide: Text.ElideRight
                            }
                            CarText {
                                text: panel.nightRows.length + " " + I18n.t("条")
                                fontPixelSize: Theme.fontState
                                color: Theme.onSurfaceVariant
                            }
                        }

                        Flickable {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            clip: true
                            contentWidth: width
                            contentHeight: nightColumn.implicitHeight
                            boundsBehavior: Flickable.StopAtBounds
                            flickableDirection: Flickable.VerticalFlick
                            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                            ColumnLayout {
                                id: nightColumn
                                width: parent.width
                                spacing: Theme.gap

                                SettingsSection {
                                    Layout.fillWidth: true
                                    title: ""

                                    Repeater {
                                        model: panel.nightRows
                                        delegate: Item {
                                            id: nightItem
                                            required property int index
                                            required property var modelData
                                            width: parent ? parent.width : 0
                                            implicitHeight: nightLine.implicitHeight

                                            AdviceLine {
                                                id: nightLine
                                                width: parent.width
                                                index: nightItem.index
                                                showDivider: nightItem.index < panel.nightRows.length - 1
                                                rowData: nightItem.modelData
                                                body: nightItem.modelData.text || ""
                                                meta: I18n.t("夜里自动生成")
                                                      + (nightItem.modelData.generated_at
                                                         ? " · " + panel.reformatTime(nightItem.modelData.generated_at)
                                                         : "")
                                            }
                                        }
                                    }

                                    EmptyLine {
                                        visible: panel.nightRows.length === 0
                                        text: I18n.t("还没有夜间建议")
                                    }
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
            const code = hypervisorClient.adviceError || ""
            if (code !== "") {
                const text = code === "NO_ADVICE"
                    ? I18n.t("当前数据没有需要提醒的异常")
                    : I18n.t("提建议失败：%1").arg(code)
                panel.finishInference(false, text)
                return
            }
            if ((hypervisorClient.advice || []).length === 0) {
                panel.finishInference(false, I18n.t("本次没有新的建议"))
                return
            }
            const signature = panel.adviceSignature()
            const unchanged = panel.lastAdviceSignature !== ""
                              && signature === panel.lastAdviceSignature
            panel.lastAdviceSignature = signature
            panel.finishInference(!unchanged, unchanged
                ? I18n.t("没有新的建议，当前这几条仍然适用") : "")
        }
        function onL1outPendingChanged() {
            if (hypervisorClient.l1outPending) panel.showToast(I18n.t("云端正在生成"))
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
                delegate: Item {
                    required property var modelData
                    Layout.fillWidth: true
                    implicitHeight: 48
                    Rectangle {
                        anchors.fill: parent
                        radius: Theme.shapeMedium
                        color: panel.selectedModuleId === modelData.moduleId
                               ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.18)
                               : "transparent"
                    }
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: Theme.gap
                        anchors.rightMargin: Theme.gap
                        spacing: Theme.gap / 2
                        CarText {
                            Layout.fillWidth: true
                            text: modelData.name
                            elide: Text.ElideRight
                        }
                        CarText {
                            text: modelData.count + " " + I18n.t("条")
                            fontPixelSize: Theme.fontDesc
                            color: Theme.onSurfaceVariant
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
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
                fontPixelSize: Theme.fontDesc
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
            fontPixelSize: Theme.fontDesc
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
        }
    }
}
