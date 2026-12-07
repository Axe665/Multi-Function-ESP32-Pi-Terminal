import QtQuick
import QtQuick.Controls
import "components"

// 啸天红外护栏（module_id 81）· 模块页
//
// 设计口径（与 module-devkit/template/qml/ModulePage.qml 一致）：
//   · 信息层级照智能花盘：建议入口 → 标题行 → Hero 主视觉 → 指标网格 →
//     历史 → 页脚，建议页从右侧整幅滑入；
//   · 颜色不写死主题色：背景/前景/卡片层次全部从 hostTheme 派生；
//     只有「红外护栏」自己的品牌色——深色护墙底 + 琥珀光束——作为主视觉，
//     在浅色与深色主题下都保持可读；
//   · 布局全部用显式高度 + anchors：宿主给模块页的高度是固定容器高度，
//     页面自己用 Flickable 滚动，禁止 ColumnLayout（Qt 6.5 会 polish loop）。
//
// 宿主注入的上下文属性：
//   sessionModel  本模块实时状态（data / lastUpdateMs / message）
//   appData       当前用户的数据接口（query / append）
//   appAdvice     建议通道（异步 adviceReady / adviceFailed）
//   userContext   activeUserId / locked / isAdmin
//   hostTheme     background / surface / surfaceContainerHigh / foreground /
//                 accent / error / radius / fontState / fontDesc / fontGroup /
//                 space1..4 / scale
//   moduleAction  manifest.actions 的动作入口

Rectangle {
    id: page

    // =========================================================== 主题令牌
    readonly property var theme: (typeof hostTheme !== "undefined" && hostTheme) ? hostTheme : ({})
    readonly property real uiScale: (theme.scale > 0) ? theme.scale : 1
    readonly property color background: theme.background !== undefined ? theme.background : "#0e1a22"
    readonly property color surface: theme.surface !== undefined ? theme.surface : "#18242e"
    readonly property color surfaceHigh: theme.surfaceContainerHigh || surface
    readonly property color foreground: theme.foreground !== undefined ? theme.foreground : "#eef3f2"
    // 强/警示色兜底用本模块的品牌琥珀与告警红，宿主有主题时跟宿主走。
    readonly property color accent: theme.accent || "#ffb454"
    readonly property color error: theme.error || "#ff6b5a"
    readonly property real fontState: theme.fontState || 18 * uiScale
    readonly property real fontDesc: theme.fontDesc || 14 * uiScale
    readonly property real fontGroup: theme.fontGroup || 20 * uiScale
    readonly property real space1: theme.space1 || 4 * uiScale
    readonly property real space2: theme.space2 || 8 * uiScale
    readonly property real space3: theme.space3 || 12 * uiScale
    readonly property real space4: theme.space4 || 16 * uiScale
    readonly property real cardRadius: theme.radius || 12 * uiScale
    readonly property real u: uiScale
    readonly property color cBackground: background
    readonly property color cSurface: surface
    readonly property color cForeground: foreground

    // 啸天自己的品牌色：深色护墙 + 琥珀红外光束 + 遮挡告警。
    readonly property color wall: "#0e1a22"
    readonly property color wallRaised: "#17262f"
    readonly property color amber: "#ffb454"
    readonly property color alert: "#ff6b5a"
    readonly property color warmText: "#f4ead8"
    readonly property color coolText: "#b9c6c9"

    function veil(alpha) {
        return Qt.rgba(cForeground.r, cForeground.g, cForeground.b, alpha)
    }
    function amberVeil(alpha) {
        return Qt.rgba(amber.r, amber.g, amber.b, alpha)
    }

    color: "transparent"

    // =========================================================== 数据
    readonly property var latest: (typeof sessionModel !== "undefined" && sessionModel)
                                  ? sessionModel.data : ({})
    readonly property string message: (typeof sessionModel !== "undefined" && sessionModel
                                       && sessionModel.message !== undefined)
                                      ? String(sessionModel.message) : ""
    readonly property bool loggedIn: (typeof userContext !== "undefined" && userContext)
                                     ? !userContext.locked && userContext.activeUserId !== "" : false

    property int clockTick: 0
    readonly property bool online: {
        const tick = page.clockTick
        if (typeof sessionModel === "undefined" || !sessionModel) return false
        const last = Number(sessionModel.lastUpdateMs || 0)
        return last > 0 && (Date.now() - last) < 6000
    }
    Timer { interval: 1000; repeat: true; running: true; onTriggered: page.clockTick++ }

    // 字段名对齐固件 status（xiaotian.node.v2）：
    // enabled / mode / changes / state / stable / gpio / recording / uptime_ms /
    // version / pogo{wired, rx_frames}。字段取错会让页面永远显示「未知」。
    readonly property bool enabled: latest.enabled === true
    readonly property string mode: latest.mode !== undefined ? String(latest.mode) : "unknown"
    readonly property int changes: Number(latest.changes || 0)
    readonly property string deviceState: latest.state !== undefined ? String(latest.state) : "unknown"
    readonly property int stable: latest.stable !== undefined ? Number(latest.stable) : -1
    readonly property int gpio: latest.gpio !== undefined ? Number(latest.gpio) : -1
    readonly property bool wired: (latest.pogo && latest.pogo.wired !== undefined)
                                  ? latest.pogo.wired === true : latest.wired === true
    readonly property int rxFrames: (latest.pogo && latest.pogo.rx_frames !== undefined)
                                    ? Number(latest.pogo.rx_frames || 0) : Number(latest.rx_frames || 0)
    readonly property bool recording: latest.recording === true
    readonly property string deviceId: latest.device_id !== undefined ? String(latest.device_id) : ""
    readonly property string version: latest.version !== undefined ? String(latest.version) : ""
    readonly property int uptimeMs: Number(latest.uptime_ms || 0)

    readonly property string probeText: deviceState === "clear" ? "无遮挡"
                                       : deviceState === "blocked" ? "被遮挡"
                                       : "未标定"
    readonly property string modeText: !enabled ? "停用"
                                       : (mode === "monitoring" || mode === "monitor") ? "监测中"
                                       : mode === "standby" ? "待机"
                                       : mode
    readonly property string statusText: !online ? "等待设备"
                                       : !enabled ? "监测停用"
                                       : deviceState === "blocked" ? "检测到遮挡"
                                       : deviceState === "clear" ? "监测中"
                                       : "探头未标定"
    readonly property color statusColor: !online ? coolText
                                       : deviceState === "blocked" ? alert
                                       : enabled && deviceState === "clear" ? amber
                                       : coolText
    readonly property string statusNote: !online ? "触点未回报，等待设备重新连接"
                                       : !enabled ? "护栏只做识别，不主动报警"
                                       : deviceState === "blocked" ? "红外对射被挡住，事件已记录"
                                       : deviceState === "clear" ? "红外对射畅通，正在观察"
                                       : "探头尚未标定，读数仅作参考"
    readonly property string runtimeText: uptimeMs <= 0 ? "尚未上报"
                                        : (uptimeMs >= 3600000
                                           ? (Math.floor(uptimeMs / 3600000) + " 小时 "
                                              + Math.floor((uptimeMs % 3600000) / 60000) + " 分")
                                           : (Math.floor(uptimeMs / 60000) + " 分钟"))
    readonly property string lastUpdateText: {
        if (typeof sessionModel === "undefined" || !sessionModel) return "尚未连接宿主"
        const ms = Number(sessionModel.lastUpdateMs || 0)
        if (ms <= 0) return "尚未收到数据"
        return new Date(ms).toLocaleString(Qt.locale("zh_CN"), "MM-dd hh:mm:ss")
    }

    // 指标卡定义：tone 决定左侧强调条颜色（normal=琥珀 / alert=告警 / idle=灰）。
    readonly property var metrics: [
        { label: "工作模式", value: modeText, unit: "", note: wired ? "触点已吸附" : "触点已拔开",
          tone: enabled ? "normal" : "idle" },
        { label: "触发次数", value: String(changes), unit: "次", note: "本次启动以来",
          tone: changes > 0 ? "normal" : "idle" },
        { label: "红外探头", value: probeText, unit: "",
          note: gpio >= 0 ? ("GPIO " + gpio + " · 对射信号") : "未上报引脚",
          tone: deviceState === "blocked" ? "alert" : deviceState === "clear" ? "normal" : "idle" },
        { label: "触点帧", value: rxFrames > 0 ? String(rxFrames) : "--", unit: "帧",
          note: "桥板转发的触点状态", tone: rxFrames > 0 ? "normal" : "idle" }
    ]

    // ---- 历史（appData，当前用户）----
    property var history: []
    property string storeMessage: ""
    function reloadHistory() {
        if (typeof appData === "undefined" || !appData) { history = []; return }
        try { history = appData.query("sample.ir_fence", {"limit": 120}) || [] }
        catch (e) { history = [] }
    }
    readonly property var historyPoints: {
        const rows = []
        for (let i = 0; i < history.length; ++i) {
            const row = history[i]
            const t = Number(row.recorded_at || row.recordedAt || 0)
            const v = Number(row.fields ? row.fields.changes : row.changes)
            if (t > 0 && isFinite(v)) rows.push({t: t, v: v})
        }
        return rows
    }
    // 入库一帧样本。silent=true 时不动页面文案（自动采样用），返回是否成功。
    function appendSample(silent) {
        if (typeof appData === "undefined" || !appData) {
            if (!silent) storeMessage = "宿主未提供数据接口"
            return false
        }
        if (!loggedIn) {
            if (!silent) storeMessage = "登录后才能写入本模块历史"
            return false
        }
        const result = appData.append("sample.ir_fence", {
            enabled: page.enabled,
            mode: page.mode,
            changes: page.changes,
            device_state: page.deviceState,
            wired: page.wired,
            // -1 = 本机没有电量传感；写 0 会让领域建议误判成「电量耗尽」
            battery_percent: -1
        })
        const ok = !(result && result.ok === false)
        if (!silent)
            storeMessage = ok ? "已记录一帧" : ("写入失败：" + ((result && result.error) || ""))
        if (ok) reloadHistory()
        return ok
    }
    function recordSnapshot() { appendSample(false) }

    // 自动采样：建议链路的规则引擎只看「用户库里已入库的样本」——
    // 页面开着却不入库，advice.req 永远 no matching rule，助手页就一直是空的。
    // 60 s 一帧：5 分钟窗口刚好攒够 3 个样本（规则 min_samples=3），
    // 又不会把每秒一帧的 status 全写进 SD 卡。
    property double lastAutoSampleMs: 0
    Timer {
        interval: 30000
        repeat: true
        running: page.loggedIn && page.enabled && page.online
        onTriggered: {
            const now = Date.now()
            if (now - page.lastAutoSampleMs < 25000) return
            page.lastAutoSampleMs = now
            page.appendSample(true)
        }
    }

    // ---- 动作（manifest.actions）----
    function hasAction(name) {
        if (typeof moduleAction === "undefined" || !moduleAction) return false
        const list = moduleAction.available() || []
        return list.indexOf(name) >= 0
    }
    function trigger(name) {
        if (typeof moduleAction === "undefined" || !moduleAction) {
            page.storeMessage = "宿主未提供动作通道"
            return
        }
        moduleAction.trigger(name)
    }

    // ---- 建议（appAdvice）----
    property bool showAdvice: false
    property bool adviceShown: false
    property int slideDuration: 240
    property var adviceItems: []
    property var adviceHistory: []
    property bool adviceBusy: false
    property string adviceStatus: ""
    readonly property var currentAdvice: adviceItems.length > 0 ? adviceItems[0] : null
    readonly property bool adviceAvailable: typeof appAdvice !== "undefined" && appAdvice
                                            && appAdvice.ready !== undefined ? appAdvice.ready : false

    function riskOf(item) {
        return (item && item.risk) ? item.risk : "normal"
    }
    function riskText(item) {
        const r = riskOf(item)
        return r === "alert" ? "需关注" : r === "watch" ? "留意" : "正常"
    }
    function requestAdvice() {
        if (typeof appAdvice === "undefined" || !appAdvice) {
            adviceStatus = "宿主未提供建议通道"
            return
        }
        // 先落一帧样本再请求：规则引擎只看「已入库的样本」，刚打开页面时
        // 库里可能是空的，advice.req 会直接以 NO_ADVICE 收尾——用户看到的就是
        // 「点了生成建议没反应」。有数据时这帧是幂等的重复观测，不影响趋势。
        if (page.loggedIn && page.online) page.appendSample(true)
        adviceBusy = true
        adviceStatus = ""
        appAdvice.request({"record": "sample.ir_fence", "windowMs": 3600000})
    }
    function openAdvice() {
        showAdvice = true
        adviceShown = true
        if (adviceItems.length === 0 && !adviceBusy) requestAdvice()
    }
    function closeAdvice() { showAdvice = false }

    Connections {
        target: (typeof appAdvice !== "undefined") ? appAdvice : null
        function onAdviceReady(requestId, payload) {
            const items = (payload && payload.items) ? payload.items : []
            page.adviceItems = items
            page.adviceBusy = false
            page.adviceStatus = items.length > 0 ? "" : "暂无建议"
        }
        function onAdviceFailed(requestId, errorCode) {
            page.adviceBusy = false
            page.adviceStatus = "建议获取失败：" + errorCode
        }
        function onHistoryChanged() {
            page.adviceHistory = page.adviceAvailable && appAdvice.history ? appAdvice.history : []
        }
    }

    onShowAdviceChanged: {
        if (showAdvice) {
            adviceHideTimer.stop()
            adviceShown = true
        } else if (adviceShown) {
            adviceHideTimer.restart()
        }
    }
    Timer {
        id: adviceHideTimer
        interval: page.slideDuration + 20
        repeat: false
        onTriggered: if (!page.showAdvice) page.adviceShown = false
    }

    Component.onCompleted: {
        reloadHistory()
        if (typeof appAdvice !== "undefined" && appAdvice && appAdvice.history)
            adviceHistory = appAdvice.history
    }

    // =========================================================== 首页
    Flickable {
        id: scroller
        anchors.fill: parent
        contentWidth: width
        contentHeight: body.height + u * 32
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        Column {
            id: body
            x: u * 20
            y: u * 20
            width: scroller.width - u * 40
            spacing: page.space4

            // ---- 建议入口：不点进去也能看到一句当前建议 ----
            Rectangle {
                width: parent.width
                height: u * 68
                radius: page.cardRadius
                color: page.wall

                // 护栏标记：两端立柱 + 中间光束，与 Hero 的 BeamScene 同一套几何语言。
                Item {
                    x: u * 16
                    y: u * 14
                    width: u * 40
                    height: u * 40
                    Rectangle { x: 0; y: u * 4; width: u * 4; height: u * 32; radius: u * 2; color: page.amber }
                    Rectangle { x: u * 36; y: u * 4; width: u * 4; height: u * 32; radius: u * 2; color: page.amber }
                    Rectangle {
                        x: u * 4; y: u * 18; width: u * 32; height: u * 4; radius: u * 2
                        color: page.enabled ? page.amberVeil(0.85) : Qt.rgba(1, 1, 1, 0.18)
                    }
                }

                Column {
                    x: u * 70
                    y: u * 12
                    spacing: page.space1
                    width: parent.width - u * 70 - u * 120 - u * 44
                    Text {
                        text: "护栏建议"
                        color: page.warmText
                        font.pixelSize: page.fontState
                        font.bold: true
                    }
                    Text {
                        width: parent.width
                        text: page.adviceBusy ? "正在生成建议…"
                              : page.currentAdvice && page.currentAdvice.text
                                ? page.currentAdvice.text
                                : (page.online ? page.statusNote : "设备未连接，先检查触点与桥板")
                        color: page.coolText
                        font.pixelSize: page.fontDesc
                        elide: Text.ElideRight
                        maximumLineCount: 1
                    }
                }

                Rectangle {
                    id: statusChip
                    anchors.right: parent.right
                    anchors.rightMargin: u * 16
                    anchors.verticalCenter: parent.verticalCenter
                    height: u * 32
                    radius: u * 16
                    width: statusChipLabel.implicitWidth + u * 26
                    color: page.adviceItems.length > 0 ? page.amberVeil(0.20) : Qt.rgba(1, 1, 1, 0.10)
                    Text {
                        id: statusChipLabel
                        anchors.centerIn: parent
                        text: page.adviceBusy ? "生成中"
                              : page.adviceItems.length > 0 ? (page.adviceItems.length + " 条建议")
                              : "查看"
                        color: page.warmText
                        font.pixelSize: page.fontDesc
                    }
                }

                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: page.openAdvice()
                }
            }

            // ---- 标题行：kicker + 大标题 + 在线胶囊 ----
            Row {
                width: parent.width
                spacing: page.space3

                Column {
                    width: parent.width - u * 168
                    spacing: page.space1
                    Text {
                        text: "XIAOTIAN / 红外护栏"
                        color: page.amber
                        font.pixelSize: page.fontDesc
                        font.letterSpacing: u * 1
                    }
                    Text {
                        width: parent.width
                        text: "守住每一道边界"
                        color: page.cForeground
                        font.pixelSize: page.fontGroup
                        font.bold: true
                        wrapMode: Text.Wrap
                    }
                }

                Rectangle {
                    width: u * 156
                    height: u * 48
                    radius: u * 24
                    color: page.online ? page.amberVeil(0.16) : page.veil(0.10)
                    Text {
                        anchors.centerIn: parent
                        text: page.online ? "实时监测中" : "等待新数据"
                        color: page.online ? page.amber : page.veil(0.70)
                        font.pixelSize: page.fontState
                    }
                }
            }

            // ---- Hero 卡：左侧红外光束，右侧状态与设备信息 ----
            Rectangle {
                width: parent.width
                height: parent.width < u * 600 ? u * 238 : u * 214
                radius: page.cardRadius
                color: page.wall

                BeamScene {
                    x: u * 8
                    y: u * 10
                    width: Math.min(parent.width * 0.32, u * 210)
                    height: parent.height - u * 20
                    u: page.u
                    accent: page.amber
                    foreground: page.coolText
                    active: page.enabled
                    blocked: page.enabled && page.deviceState === "blocked"
                }

                Column {
                    x: Math.min(parent.width * 0.32, u * 210) + u * 16
                    y: u * 20
                    width: parent.width - x - u * 18
                    spacing: page.space2

                    Text {
                        text: page.statusText
                        color: page.statusColor
                        font.pixelSize: page.fontGroup
                        font.bold: true
                        width: parent.width
                        wrapMode: Text.Wrap
                    }
                    Text {
                        text: page.statusNote
                        color: page.coolText
                        font.pixelSize: page.fontDesc
                        width: parent.width
                        wrapMode: Text.Wrap
                    }
                    Rectangle {
                        width: parent.width
                        height: heroMeta.implicitHeight + u * 18
                        radius: u * 12
                        color: page.wallRaised
                        Text {
                            id: heroMeta
                            anchors.fill: parent
                            anchors.margins: page.space2
                            verticalAlignment: Text.AlignVCenter
                            color: "#dce8e4"
                            font.pixelSize: page.fontDesc
                            wrapMode: Text.Wrap
                            text: "对射信号：" + (page.gpio >= 0 ? ("GPIO " + page.gpio) : "未上报")
                                  + "   ·   触点：" + (page.wired ? "已吸附" : "已拔开")
                                  + "   ·   运行：" + page.runtimeText
                                  + (page.version !== "" ? ("   ·   固件 " + page.version) : "")
                        }
                    }
                    Text {
                        width: parent.width
                        text: "默认只在本地识别；开启「允许建议联网」后仅把统计特征（不含原始读数）发给边推理。"
                        color: Qt.rgba(0.73, 0.78, 0.79, 0.9)
                        font.pixelSize: page.fontDesc
                        wrapMode: Text.Wrap
                    }
                }
            }

            // ---- 指标网格：宽屏 4 列、窄屏 2 列 ----
            Grid {
                id: metricGrid
                width: parent.width
                columns: width < u * 600 ? 2 : 4
                spacing: page.space3

                Repeater {
                    model: page.metrics
                    delegate: Rectangle {
                        required property var modelData
                        readonly property color toneColor: modelData.tone === "alert" ? page.alert
                                                         : modelData.tone === "idle" ? page.veil(0.22)
                                                         : page.amber
                        width: (metricGrid.width - (metricGrid.columns - 1) * metricGrid.spacing) / metricGrid.columns
                        height: u * 96
                        radius: page.cardRadius
                        color: page.surfaceHigh

                        Rectangle {
                            x: 0
                            y: u * 14
                            width: u * 3
                            height: parent.height - u * 28
                            radius: width / 2
                            color: toneColor
                        }
                        Column {
                            x: u * 14
                            y: u * 12
                            width: parent.width - u * 28
                            spacing: page.space1
                            Text {
                                text: modelData.label
                                color: page.veil(0.62)
                                font.pixelSize: page.fontDesc
                                elide: Text.ElideRight
                                width: parent.width
                            }
                            Row {
                                spacing: page.space1
                                Text {
                                    text: modelData.value
                                    color: modelData.tone === "alert" ? page.alert : page.cForeground
                                    font.pixelSize: u * 22
                                    font.bold: true
                                }
                                Text {
                                    text: modelData.unit
                                    color: page.veil(0.55)
                                    font.pixelSize: page.fontDesc
                                    anchors.bottom: parent.bottom
                                    anchors.bottomMargin: u * 4
                                }
                            }
                            Text {
                                width: parent.width
                                text: modelData.note
                                color: page.veil(0.50)
                                font.pixelSize: page.fontDesc
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                        }
                    }
                }
            }

            // ---- 操作条 ----
            Row {
                width: parent.width
                spacing: page.space2

                ActionButton {
                    theme: page.theme
                    text: page.enabled ? "停用监测" : "启用监测"
                    primary: true
                    interactive: page.online && page.hasAction(page.enabled ? "disable" : "enable")
                    onClicked: page.trigger(page.enabled ? "disable" : "enable")
                }
                ActionButton {
                    theme: page.theme
                    text: "记录一帧"
                    interactive: page.online && page.loggedIn
                    onClicked: page.recordSnapshot()
                }
                ActionButton {
                    theme: page.theme
                    text: "刷新历史"
                    onClicked: page.reloadHistory()
                }
                Item { width: Math.max(0, parent.width - 420 * u); height: 1 }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(parent.width * 0.30, 240 * u)
                    text: page.storeMessage
                    color: page.veil(0.62)
                    font.pixelSize: page.fontDesc
                    elide: Text.ElideRight
                    horizontalAlignment: Text.AlignRight
                }
            }

            // ---- 历史面板 ----
            Rectangle {
                width: parent.width
                height: u * 286
                radius: page.cardRadius
                color: page.surfaceHigh

                Column {
                    x: u * 16
                    y: u * 14
                    width: parent.width - u * 32
                    spacing: page.space2

                    Row {
                        width: parent.width
                        spacing: page.space2
                        Text {
                            width: parent.width - u * 130
                            height: u * 28
                            verticalAlignment: Text.AlignVCenter
                            text: "触发历史"
                            color: page.cForeground
                            font.pixelSize: page.fontState
                            font.bold: true
                        }
                        Text {
                            width: u * 120
                            height: u * 28
                            verticalAlignment: Text.AlignVCenter
                            horizontalAlignment: Text.AlignRight
                            text: page.history.length + " 条记录"
                            color: page.veil(0.52)
                            font.pixelSize: page.fontDesc
                        }
                    }

                    TrendChart {
                        width: parent.width
                        height: u * 172
                        theme: page.theme
                        unit: "次"
                        emptyText: page.history.length === 0
                                   ? "还没有记录，点「记录一帧」开始"
                                   : ""
                        points: page.historyPoints
                    }

                    Text {
                        width: parent.width
                        wrapMode: Text.Wrap
                        color: page.veil(0.50)
                        font.pixelSize: page.fontDesc
                        text: page.history.length === 0
                              ? "历史只保存在本机当前用户库里；拔线不会丢，也不会伪造曲线。"
                              : "每条记录含工作模式、触发次数、探头状态与触点状态。"
                    }
                }
            }

            // ---- 页脚 ----
            Text {
                width: parent.width
                wrapMode: Text.Wrap
                color: page.veil(0.48)
                font.pixelSize: page.fontDesc
                text: "最后更新：" + page.lastUpdateText
                      + (page.deviceId !== "" ? ("   ·   设备 " + page.deviceId) : "")
                      + "   ·   本地采集，不依赖互联网服务"
            }
        }
    }

    // =========================================================== 建议页（右侧滑入）
    Rectangle {
        id: adviceSurface
        width: parent.width
        height: parent.height
        color: page.cBackground
        visible: page.adviceShown
        x: page.showAdvice ? 0 : page.width
        z: 10

        Behavior on x {
            NumberAnimation { duration: page.slideDuration; easing.type: Easing.OutCubic }
        }

        Flickable {
            anchors.fill: parent
            contentWidth: width
            contentHeight: adviceBody.height + u * 40
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            Column {
                id: adviceBody
                x: u * 20
                y: u * 20
                width: parent.width - u * 40
                spacing: page.space4

                Row {
                    width: parent.width
                    spacing: page.space3

                    Rectangle {
                        width: u * 48
                        height: u * 48
                        radius: u * 24
                        color: page.veil(0.10)
                        Text {
                            anchors.centerIn: parent
                            text: "‹"
                            color: page.cForeground
                            font.pixelSize: u * 26
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: page.closeAdvice()
                        }
                    }

                    Column {
                        width: parent.width - u * 48 - u * 12 - u * 122 - u * 12
                        spacing: u * 2
                        anchors.verticalCenter: parent.verticalCenter
                        Text {
                            text: "护栏建议"
                            color: page.cForeground
                            font.pixelSize: page.fontGroup
                            font.bold: true
                        }
                        Text {
                            width: parent.width
                            color: page.veil(0.55)
                            font.pixelSize: page.fontDesc
                            elide: Text.ElideRight
                            maximumLineCount: 1
                            text: page.adviceAvailable
                                  ? "依据最近 1 小时触点数据 · 端侧规则与本地模型"
                                  : "登录后可查看端侧生成的建议"
                        }
                    }

                    ActionButton {
                        width: u * 122
                        theme: page.theme
                        text: page.adviceBusy ? "生成中…" : "生成建议"
                        primary: true
                        interactive: page.adviceAvailable && !page.adviceBusy
                        onClicked: page.requestAdvice()
                    }
                }

                // 当前建议：整页唯一的强对比块。
                Rectangle {
                    width: parent.width
                    height: currentInner.height + u * 36
                    radius: page.cardRadius
                    color: page.wall

                    Column {
                        id: currentInner
                        x: u * 18
                        y: u * 18
                        width: parent.width - u * 36
                        spacing: page.space3

                        Row {
                            width: parent.width
                            spacing: page.space3
                            Text {
                                width: parent.width - riskChip.width - u * 10
                                text: "当前建议"
                                color: page.warmText
                                font.pixelSize: page.fontGroup
                                font.bold: true
                            }
                            Rectangle {
                                id: riskChip
                                visible: page.currentAdvice !== null
                                height: u * 30
                                radius: u * 15
                                width: riskLabel.implicitWidth + u * 24
                                color: page.riskOf(page.currentAdvice) === "alert" ? "#7a2e26"
                                     : page.riskOf(page.currentAdvice) === "watch" ? "#6b5524"
                                     : "#2b5141"
                                Text {
                                    id: riskLabel
                                    anchors.centerIn: parent
                                    text: page.riskText(page.currentAdvice)
                                    color: page.riskOf(page.currentAdvice) === "alert" ? "#ffd8cf"
                                         : page.riskOf(page.currentAdvice) === "watch" ? "#f4e4b8"
                                         : "#cfe6d6"
                                    font.pixelSize: page.fontDesc
                                }
                            }
                        }

                        Text {
                            width: parent.width
                            wrapMode: Text.Wrap
                            color: "#e8f3dd"
                            font.pixelSize: page.fontState
                            lineHeight: 1.25
                            text: {
                                if (page.adviceBusy) return "正在根据最近 1 小时数据生成建议…"
                                if (page.currentAdvice && page.currentAdvice.text) return page.currentAdvice.text
                                if (page.adviceStatus === "暂无建议") return "当前数据没有命中需要提醒的规则，护栏状态平稳。"
                                if (page.adviceHistory.length > 0) return "本次未生成新建议；下方是已记录的 " + page.adviceHistory.length + " 条历史建议。"
                                return "还没有建议。点右上角「生成建议」，端侧会按当前状态生成一条。"
                            }
                        }

                        Row {
                            width: parent.width
                            spacing: page.space4
                            visible: page.currentAdvice !== null
                            Text {
                                color: "#9dbfa8"
                                font.pixelSize: page.fontDesc
                                text: "置信度 " + (page.currentAdvice && page.currentAdvice.confidence !== undefined
                                                  ? Number(page.currentAdvice.confidence).toFixed(2) : "--")
                            }
                            Text {
                                color: "#9dbfa8"
                                font.pixelSize: page.fontDesc
                                text: "来源 " + (page.currentAdvice && page.currentAdvice.source === "api" ? "云端模型" : "端侧规则/本地模型")
                            }
                        }

                        Repeater {
                            model: page.adviceItems.length > 1 ? page.adviceItems.slice(1) : []
                            delegate: Rectangle {
                                required property var modelData
                                width: parent.width
                                radius: u * 12
                                color: page.wallRaised
                                height: otherText.implicitHeight + u * 20
                                Rectangle {
                                    x: 0
                                    y: u * 10
                                    width: u * 3
                                    height: parent.height - u * 20
                                    radius: u * 1.5
                                    color: page.riskOf(modelData) === "alert" ? "#e29a86"
                                         : page.riskOf(modelData) === "watch" ? "#dfc47f"
                                         : "#7fbf95"
                                }
                                Text {
                                    id: otherText
                                    x: u * 14
                                    y: u * 10
                                    width: parent.width - u * 26
                                    wrapMode: Text.Wrap
                                    color: "#d8eacb"
                                    font.pixelSize: page.fontDesc
                                    text: modelData.text
                                }
                            }
                        }
                    }
                }

                // 历史建议
                Rectangle {
                    width: parent.width
                    radius: page.cardRadius
                    color: page.surfaceHigh
                    height: historyInner.height + u * 28

                    Column {
                        id: historyInner
                        x: u * 16
                        y: u * 14
                        width: parent.width - u * 32
                        spacing: page.space3

                        Row {
                            width: parent.width
                            spacing: page.space3
                            Text {
                                width: parent.width - u * 130
                                text: "历史建议"
                                color: page.cForeground
                                font.pixelSize: page.fontState
                                font.bold: true
                            }
                            Text {
                                width: u * 120
                                horizontalAlignment: Text.AlignRight
                                text: page.adviceHistory.length + " 条"
                                color: page.veil(0.52)
                                font.pixelSize: page.fontDesc
                            }
                        }
                        Rectangle { width: parent.width; height: u * 1; color: page.veil(0.08) }

                        Repeater {
                            model: page.adviceHistory.length > 8 ? page.adviceHistory.slice(0, 8) : page.adviceHistory
                            delegate: Item {
                                required property var modelData
                                width: parent.width
                                height: lineText.implicitHeight + metaRow.height + u * 14
                                Rectangle {
                                    x: 0
                                    y: u * 4
                                    width: u * 3
                                    height: parent.height - u * 10
                                    radius: u * 1.5
                                    color: page.riskOf(modelData) === "alert" ? "#c8695a"
                                         : page.riskOf(modelData) === "watch" ? "#c9a86a"
                                         : "#7fbf95"
                                }
                                Text {
                                    id: lineText
                                    x: u * 14
                                    width: parent.width - u * 14
                                    wrapMode: Text.Wrap
                                    color: page.cForeground
                                    font.pixelSize: page.fontDesc
                                    lineHeight: 1.2
                                    text: modelData.text
                                }
                                Item {
                                    id: metaRow
                                    x: u * 14
                                    y: lineText.implicitHeight + u * 4
                                    width: parent.width - u * 14
                                    height: u * 18
                                    Text {
                                        anchors.left: parent.left
                                        text: modelData.generated_at
                                              ? new Date(Number(modelData.generated_at)).toLocaleString(Qt.locale("zh_CN"), "MM-dd hh:mm")
                                              : "--"
                                        color: page.veil(0.48)
                                        font.pixelSize: page.fontDesc
                                    }
                                    Text {
                                        anchors.right: parent.right
                                        text: page.riskText(modelData)
                                        color: page.riskOf(modelData) === "alert" ? page.alert : page.veil(0.48)
                                        font.pixelSize: page.fontDesc
                                    }
                                }
                            }
                        }

                        Text {
                            width: parent.width
                            visible: page.adviceHistory.length === 0
                            wrapMode: Text.Wrap
                            color: page.veil(0.48)
                            font.pixelSize: page.fontDesc
                            text: "还没有历史建议。生成之后，每一条都会记录在当前用户的加密库里，只在本模块可见。"
                        }
                    }
                }

                Text {
                    width: parent.width
                    wrapMode: Text.Wrap
                    color: page.veil(0.45)
                    font.pixelSize: page.fontDesc
                    text: "建议由端侧规则与本地模型生成，不联网；红外护栏只做识别，不替代安防设备。"
                }
            }
        }
    }
}
