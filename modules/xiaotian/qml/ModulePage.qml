import QtQuick
import QtQuick.Controls

import "components"

// 啸天红外护栏（module_id 81），模块页
//
// 版式照 modules/smart-planter/qml/ModulePage.qml（七段）：
//   调试入口 → 建议入口 → 品牌行 → Hero 主视觉 → 四格指标 →
//   触发趋势 → 设备状态 → 页脚；建议页仍从右侧整幅滑入。
//
// 设计口径：
//   · 深色卡片 + 琥珀强调。强调色固定 #ffb454（和花盆固定 #4e936c 同理），
//     不跟宿主 accent 走；其余颜色全部从注入的 hostTheme 派生。
//   · 禁止 ColumnLayout / RowLayout / GridLayout（Qt 6.5 本页会 polish loop），
//     只用 Column / Row / Grid / Flow + 显式宽高 + anchors。
//   · 字号只用 hostTheme 的 fontState/fontDesc/fontGroup，不再乘 uiScale；
//     几何尺寸才乘 u。
//
// 宿主注入的上下文属性：
//   sessionModel  本模块实时状态（data / lastUpdateMs / message）
//   appData       当前用户的数据接口（query / append / series / records）
//   appAdvice     建议通道（异步 adviceReady / adviceFailed）
//   userContext   activeUserId / locked / isAdmin
//   hostTheme     background / surface / surfaceContainerHigh / foreground /
//                 error / radius / fontState / fontDesc / fontGroup /
//                 space1..4 / scale
//   moduleAction  manifest.actions 的动作入口

Rectangle {
    id: page

    // =========================================================== 主题令牌
    readonly property var theme: (typeof hostTheme !== "undefined" && hostTheme) ? hostTheme : ({})
    readonly property real uiScale: (theme.scale > 0) ? theme.scale : 1
    readonly property color background: theme.background !== undefined ? theme.background : "#0e1a22"
    // 趋势卡/设备卡用高一档的容器色：宿主把 background 和 surface 都映射成同一个
    // 深色值，直接用 surface 会和页面底一样、卡片看不见。
    readonly property color surfaceHigh: theme.surfaceContainerHigh || theme.surface || "#18242e"
    readonly property color foreground: theme.foreground !== undefined ? theme.foreground : "#eef3f2"
    readonly property real fontState: theme.fontState || 18 * uiScale
    readonly property real fontDesc: theme.fontDesc || 14 * uiScale
    readonly property real fontGroup: theme.fontGroup || 20 * uiScale
    readonly property real space1: theme.space1 || 4 * uiScale
    readonly property real space2: theme.space2 || 8 * uiScale
    readonly property real space3: theme.space3 || 12 * uiScale
    readonly property real space4: theme.space4 || 16 * uiScale
    readonly property real cardRadius: theme.radius || 12 * uiScale
    readonly property real u: uiScale

    // 啸天自己的品牌色：深色护墙 + 琥珀红外光束 + 遮挡告警。
    // accent 固定为琥珀，不从 hostTheme.accent 取。
    readonly property color accent: "#ffb454"
    readonly property color amber: "#ffb454"
    readonly property color amberInk: "#231804"
    readonly property color alert: "#ff6b5a"
    readonly property color wall: "#0e1a22"
    readonly property color wallRaised: "#17262f"
    readonly property color warmText: "#f4ead8"
    readonly property color coolText: "#b9c6c9"

    // 子组件只认 {foreground, muted, accent, card, scale}。
    readonly property var componentTheme: ({
        foreground: page.warmText,
        muted: page.coolText,
        accent: "#ffb454",
        card: page.wallRaised,
        scale: page.uiScale
    })

    function veil(alpha) {
        return Qt.rgba(page.foreground.r, page.foreground.g, page.foreground.b, alpha)
    }
    function amberVeil(alpha) {
        return Qt.rgba(amber.r, amber.g, amber.b, alpha)
    }
    function number(v) {
        return v === null || v === undefined || typeof v === "boolean" ? NaN : Number(v)
    }
    function format(v, d) { return isFinite(v) ? v.toFixed(d) : "--" }

    color: page.background
    radius: page.cardRadius

    // =========================================================== 数据
    readonly property var latest: (typeof sessionModel !== "undefined" && sessionModel)
                                  ? sessionModel.data : ({})
    readonly property string message: (typeof sessionModel !== "undefined" && sessionModel
                                       && sessionModel.message !== undefined)
                                      ? String(sessionModel.message) : ""
    readonly property bool loggedIn: (typeof userContext !== "undefined" && userContext)
                                     ? !userContext.locked && userContext.activeUserId !== "" : false

    property double clock: Date.now()
    readonly property bool online: {
        const now = page.clock
        if (typeof sessionModel === "undefined" || !sessionModel) return false
        const last = Number(sessionModel.lastUpdateMs || 0)
        return last > 0 && (now - last) < 6000
    }
    Timer { interval: 1000; repeat: true; running: true; onTriggered: page.clock = Date.now() }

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

    // 指标卡定义：tone 决定顶部色条（normal=琥珀 / alert=告警 / idle=灰）。
    readonly property var metrics: [
        { label: "工作模式", value: modeText, unit: "", note: wired ? "触点已吸附" : "触点已拔开",
          tone: enabled ? "normal" : "idle" },
        { label: "触发次数", value: String(changes), unit: "次", note: "本次启动以来",
          tone: changes > 0 ? "normal" : "idle" },
        { label: "红外探头", value: probeText, unit: "",
          note: gpio >= 0 ? ("GPIO " + gpio + "，对射信号") : "未上报引脚",
          tone: deviceState === "blocked" ? "alert" : deviceState === "clear" ? "normal" : "idle" },
        { label: "触点帧", value: rxFrames > 0 ? String(rxFrames) : "--", unit: "帧",
          note: "桥板转发的触点状态", tone: rxFrames > 0 ? "normal" : "idle" }
    ]

    // ---- 历史（appData，当前用户）----
    property var history: []
    property string storeMessage: ""
    function reloadHistory() {
        if (typeof appData === "undefined" || !appData) {
            history = []
            page.refreshTrend()
            return
        }
        try { history = appData.query("sample.ir_fence", {"limit": 120}) || [] }
        catch (e) { history = [] }
        page.refreshTrend()
    }

    // ---- 趋势：按小时聚合的触发次数 ----
    // changes 是「开机以来累计触发次数」，所以每格的触发次数 = 桶内 max-min；
    // 只采到 1 帧时无法知道桶内变化，记 0 而不是猜。空桶宿主直接不返回，
    // TrendChart 依 stepMs 断线，缺测不插值。
    property bool weekView: false
    property var trendPoints: []
    property double trendEnd: 0
    function refreshTrend() {
        page.trendEnd = Date.now()
        if (typeof appData === "undefined" || !appData || !appData.series) {
            page.trendPoints = []
            return
        }
        const week = page.weekView
        let rows = []
        try {
            rows = appData.series("sample.ir_fence", "changes", {
                "spanMs": week ? 7 * 86400000 : 86400000,
                "stepMs": week ? 3 * 3600000 : 3600000
            }) || []
        } catch (e) { rows = [] }
        const out = []
        for (let i = 0; i < rows.length; ++i) {
            const row = rows[i]
            const n = Number(row.n || 0)
            const v = n > 1 ? Math.max(0, Number(row.max) - Number(row.min)) : 0
            const t = Number(row.t)
            if (t > 0 && isFinite(v)) out.push({t: t, v: v})
        }
        page.trendPoints = out
    }
    onWeekViewChanged: page.refreshTrend()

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

    // ---- 调试入口：注入测试样本（同花盆，宿主仅在开发者开关下真正写库）----
    property string injectStatus: ""
    function injectTestSamples() {
        const api = (typeof moduleData !== "undefined" && moduleData) ? moduleData
                  : (typeof appData !== "undefined" && appData ? appData : null)
        if (!api) {
            page.injectStatus = "宿主未注入"
            return
        }
        const records = api.records ? api.records() : []
        if (!records || records.length === 0) {
            page.injectStatus = "没有可用数据表"
            return
        }
        const r = api.injectTestSamples(records[0], 12)
        page.injectStatus = (r && r.ok) ? ("已注入 " + r.inserted + " 条")
                                        : ("注入失败：" + ((r && r.error) || "未知原因"))
        if (r && r.ok) page.reloadHistory()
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
    // 方案 §4.5：来源在载荷顶层（payload.source），条目里不带这个字段，
    // 所以不能读 currentAdvice.source。取值 local / api。
    property string adviceSource: ""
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
    function alertCount() {
        let n = 0
        for (let i = 0; i < adviceItems.length; ++i) if (riskOf(adviceItems[i]) === "alert") ++n
        for (let j = 0; j < adviceHistory.length; ++j) if (riskOf(adviceHistory[j]) === "alert") ++n
        return n
    }
    // 入口徽标只放有信息量的数字：有告警先说告警，否则说条数，都没有才「查看」。
    function badgeText() {
        const n = page.alertCount()
        if (n > 0) return "需关注 " + n
        if (adviceItems.length > 0) return adviceItems.length + " 条建议"
        return "查看"
    }
    function summaryLine() {
        if (page.adviceBusy) return "正在根据最近 1 小时触点数据生成建议…"
        if (page.currentAdvice && page.currentAdvice.text) return page.currentAdvice.text
        if (page.adviceStatus === "暂无建议") return "当前没有需要提醒的异常，护栏状态平稳"
        if (page.adviceStatus.length > 0) return page.adviceStatus
        if (!page.online) return "设备未连接，先检查触点与桥板"
        return page.statusNote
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
    // 从入口打开建议视图：只展示已有建议/加载历史，不替用户发起 advice.req。
    // 首次进入没有建议时由建议页显示空态提示，等用户显式点「生成建议」再请求。
    function openAdvice() {
        showAdvice = true
        adviceShown = true
        if (page.adviceAvailable) appAdvice.loadHistory()
    }
    function closeAdvice() { showAdvice = false }

    Connections {
        target: (typeof appAdvice !== "undefined") ? appAdvice : null
        function onAdviceReady(requestId, payload) {
            const items = (payload && payload.items) ? payload.items : []
            page.adviceItems = items
            page.adviceBusy = false
            page.adviceSource = (payload && payload.source) ? payload.source : ""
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
    Connections {
        target: (typeof appData !== "undefined") ? appData : null
        function onDataChanged() { page.reloadHistory() }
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
        page.reloadHistory()
        if (typeof appAdvice !== "undefined" && appAdvice && appAdvice.history)
            adviceHistory = appAdvice.history
    }

    // 高度只看内容：宿主 ModulePageHost 用 implicitHeight 定容器高度，
    // 外层 Flickable 负责滚动（与花盆同一套）。
    implicitHeight: Math.max(content.implicitHeight, adviceBody.implicitHeight) + 40

    // =========================================================== 首页
    Column {
        id: content
        x: 20; y: 20
        width: parent.width - 40
        spacing: page.space4

        // ---- 1. 调试入口：右上角 ----
        Row {
            width: parent.width
            height: Math.max(48, 48 * page.u)
            spacing: page.space2
            Item { width: Math.max(0, parent.width - Math.max(128, 128 * page.u) - page.space2); height: 1 }
            Item {
                width: Math.max(128, 128 * page.u)
                height: parent.height
                Accessible.name: "注入测试样本"
                Accessible.role: Accessible.Button
                Rectangle {
                    anchors.centerIn: parent
                    width: Math.max(128, 128 * page.u)
                    height: Math.max(36, 36 * page.u)
                    radius: height / 2
                    color: page.amberVeil(0.10)
                    border.width: 1
                    border.color: page.amberVeil(0.45)
                    Text {
                        anchors.centerIn: parent
                        width: parent.width - 16
                        text: page.injectStatus.length > 0 ? page.injectStatus : "注入测试样本"
                        color: page.amber
                        font.pixelSize: page.fontDesc
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignHCenter
                    }
                }
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: page.injectTestSamples()
                }
            }
        }

        // ---- 2. 建议入口：不点进去也能看到一句当前建议 ----
        Rectangle {
            width: parent.width
            // 高度按两行文字撑开：u 很小时固定 68 装不下 18px + 14px 两行。
            height: Math.max(Math.max(68, 68 * page.u), entryInner.implicitHeight + page.space3 * 2)
            radius: page.cardRadius
            color: page.wall

            // 护栏标记：三条竖线 + 中间一道琥珀横线（与 Hero 的 BeamScene 同一套几何语言）。
            Item {
                x: 14
                y: (parent.height - 40) / 2
                width: 40
                height: 40
                Rectangle { x: 4; y: 4; width: 4; height: parent.height - 8; radius: 2; color: page.amberVeil(0.55) }
                Rectangle { x: 18; y: 4; width: 4; height: parent.height - 8; radius: 2; color: page.amberVeil(0.55) }
                Rectangle { x: 32; y: 4; width: 4; height: parent.height - 8; radius: 2; color: page.amberVeil(0.55) }
                Rectangle { x: 2; y: parent.height / 2 - 2; width: parent.width - 4; height: 4; radius: 2; color: page.amber }
            }

            Column {
                id: entryInner
                x: 68
                y: page.space3
                spacing: page.space1
                width: parent.width - x - entryBadge.width - page.space3 * 2
                Text {
                    text: "护栏建议"
                    color: page.warmText
                    font.pixelSize: page.fontState
                    font.bold: true
                }
                Text {
                    width: parent.width
                    text: page.summaryLine()
                    color: page.coolText
                    font.pixelSize: page.fontDesc
                    elide: Text.ElideRight
                    maximumLineCount: 1
                }
            }

            StateBadge {
                id: entryBadge
                anchors.right: parent.right
                anchors.rightMargin: page.space3
                anchors.verticalCenter: parent.verticalCenter
                theme: page.componentTheme
                kind: page.alertCount() > 0 ? "error" : "live"
                text: page.badgeText()
            }

            MouseArea {
                objectName: "adviceEntry"
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                onClicked: page.openAdvice()
            }
            Accessible.name: "护栏建议"
            Accessible.role: Accessible.Button
        }

        // ---- 3. 品牌行：kicker + 大标题 + 在线胶囊 ----
        Row {
            width: parent.width
            spacing: page.space3

            Column {
                width: parent.width - Math.max(148, 148 * page.u) - page.space3
                spacing: page.space1
                Text {
                    text: "XIAOTIAN / 红外护栏"
                    color: page.coolText
                    font.pixelSize: page.fontDesc
                    font.letterSpacing: 1
                }
                Text {
                    width: parent.width
                    text: "守住每一道边界"
                    color: page.foreground
                    font.pixelSize: page.fontGroup
                    font.bold: true
                    wrapMode: Text.Wrap
                }
            }

            Rectangle {
                width: Math.max(148, 148 * page.u)
                height: Math.max(48, 48 * page.u)
                radius: height / 2
                color: page.online ? "#f0d9b0" : page.veil(0.10)
                Text {
                    anchors.centerIn: parent
                    text: page.online ? "实时监测中" : "等待新数据"
                    color: page.online ? "#2a1f0e" : page.coolText
                    font.pixelSize: page.fontState
                }
            }
        }

        // ---- 4. Hero 卡：与花盆 hero 同一套比例（左主视觉 + 右文字列），操作行落卡片底部 ----
        Rectangle {
            id: heroCard
            width: parent.width
            // 花盆 PlantScene 的算法：宽 min(卡宽*0.32, 210)、高 190、x8 y10。
            readonly property real sceneWidth: Math.min(width * 0.32, 210)
            // 花盆的 212/235 只装「标题→主状态→说明→信息盒→隐私说明」；
            // 本卡底部多一行操作按钮，所以取二者较大值，始终包住操作行。
            height: Math.max(width < 600 ? 235 : 212,
                             heroFooter.y + heroFooter.implicitHeight + page.u * 16)
            radius: page.cardRadius
            color: page.wall

            BeamScene {
                x: page.u * 8
                y: page.u * 10
                width: heroCard.sceneWidth
                height: 190
                u: page.u
                accent: page.amber
                foreground: page.coolText
                active: page.enabled
                blocked: page.enabled && page.deviceState === "blocked"
            }

            Column {
                id: heroColumn
                x: heroCard.sceneWidth + page.u * 16
                y: page.u * 22
                width: parent.width - x - page.u * 18
                spacing: page.space2

                Text {
                    width: parent.width
                    text: "护栏状态"
                    color: page.warmText
                    font.pixelSize: page.fontGroup
                    font.bold: true
                }
                Text {
                    width: parent.width
                    text: page.statusText
                    color: page.statusColor
                    font.pixelSize: page.fontState
                    wrapMode: Text.Wrap
                }
                Text {
                    width: parent.width
                    text: page.statusNote
                    color: page.coolText
                    font.pixelSize: page.fontDesc
                    wrapMode: Text.Wrap
                }
                // 内嵌信息盒：花盆放传感器说明，这里放设备的四项静态读数。
                Rectangle {
                    width: parent.width
                    height: heroCard.width < 600 ? 90 : 74
                    radius: 12
                    color: page.wallRaised
                    Text {
                        anchors.fill: parent
                        anchors.margins: page.space2
                        verticalAlignment: Text.AlignVCenter
                        color: page.warmText
                        font.pixelSize: page.fontDesc
                        wrapMode: Text.Wrap
                        text: "对射信号 GPIO " + (page.gpio >= 0 ? page.gpio : "未上报")
                              + "，触点" + (page.wired ? "已吸附" : "已拔开")
                              + "\n运行 " + page.runtimeText
                              + (page.version !== "" ? ("，固件 " + page.version) : "")
                    }
                }
                Text {
                    width: parent.width
                    text: "默认只在本地识别；开启「允许建议联网」后仅把统计特征（不含原始读数）发给边推理。"
                    color: page.coolText
                    font.pixelSize: page.fontDesc
                    wrapMode: Text.Wrap
                }
            }

            // 操作行：左缘与文字列对齐（sceneWidth+16），落在卡片底部内边距里。
            // Flow 而不是 Row：窄栏里按钮换行而不是顶出卡片。
            Column {
                id: heroFooter
                x: heroCard.sceneWidth + page.u * 16
                y: heroColumn.y + heroColumn.implicitHeight + page.space3
                width: parent.width - x - page.u * 18
                spacing: page.space2

                Flow {
                    width: parent.width
                    height: childrenRect.height
                    spacing: page.space2
                    ActionButton {
                        theme: page.theme
                        text: page.enabled ? "停用监测" : "启用监测"
                        primary: true
                        interactive: page.online && page.hasAction(page.enabled ? "disable" : "enable")
                        onClicked: page.trigger(page.enabled ? "disable" : "enable")
                        Accessible.name: page.enabled ? "停用红外监测" : "启用红外监测"
                        Accessible.role: Accessible.Button
                    }
                    ActionButton {
                        theme: page.theme
                        text: "记录一帧"
                        interactive: page.online && page.loggedIn
                        onClicked: page.recordSnapshot()
                        Accessible.name: "记录一帧红外状态"
                        Accessible.role: Accessible.Button
                    }
                    ActionButton {
                        theme: page.theme
                        text: "刷新历史"
                        onClicked: page.reloadHistory()
                        Accessible.name: "刷新触发历史"
                        Accessible.role: Accessible.Button
                    }
                }
                Text {
                    width: parent.width
                    visible: page.storeMessage.length > 0
                    text: page.storeMessage
                    color: page.coolText
                    font.pixelSize: page.fontDesc
                    elide: Text.ElideRight
                    maximumLineCount: 1
                }
            }
        }

        // ---- 5. 四格指标：宽屏 4 列、窄屏 2 列 ----
        Grid {
            id: metricGrid
            width: parent.width
            // 4 列的前提是每格 ≥150u；装不下就退成 2 列，
            // 否则窄窗里每格只剩 ~107px，文字全被 elide。
            columns: width >= 4 * 150 * page.u + 3 * spacing ? 4 : 2
            spacing: page.space3

            Repeater {
                model: page.metrics
                MetricTile {
                    required property var modelData
                    width: (metricGrid.width - (metricGrid.columns - 1) * metricGrid.spacing) / metricGrid.columns
                    metric: modelData
                    theme: page.componentTheme
                }
            }
        }

        // ---- 6. 趋势卡：一天 / 一周 + 每小时触发次数 ----
        Rectangle {
            width: parent.width
            height: Math.max(320, trendCol.implicitHeight + page.u * 28)
            radius: page.cardRadius
            color: page.surfaceHigh

            Column {
                id: trendCol
                x: page.u * 16
                y: page.u * 14
                width: parent.width - page.u * 32
                spacing: page.space2

                Row {
                    width: parent.width
                    spacing: page.space2
                    Text {
                        width: parent.width - 212
                        height: Math.max(48, 48 * page.u)
                        verticalAlignment: Text.AlignVCenter
                        text: "触发趋势"
                        color: page.foreground
                        font.pixelSize: page.fontGroup
                        font.bold: true
                    }
                    Rectangle {
                        width: 98
                        height: Math.max(48, 48 * page.u)
                        radius: height / 2
                        color: page.weekView ? page.veil(0.06) : page.amber
                        border.width: page.weekView ? 1 : 0
                        border.color: page.veil(0.18)
                        Text {
                            anchors.centerIn: parent
                            text: "一天"
                            color: page.weekView ? page.coolText : page.amberInk
                            font.pixelSize: page.fontState
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: page.weekView = false
                        }
                        Accessible.name: "查看最近24小时触发趋势"
                        Accessible.role: Accessible.Button
                    }
                    Rectangle {
                        width: 98
                        height: Math.max(48, 48 * page.u)
                        radius: height / 2
                        color: page.weekView ? page.amber : page.veil(0.06)
                        border.width: page.weekView ? 0 : 1
                        border.color: page.veil(0.18)
                        Text {
                            anchors.centerIn: parent
                            text: "一周"
                            color: page.weekView ? page.amberInk : page.coolText
                            font.pixelSize: page.fontState
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: page.weekView = true
                        }
                        Accessible.name: "查看最近7天触发趋势"
                        Accessible.role: Accessible.Button
                    }
                }

                TrendChart {
                    width: parent.width
                    height: 186
                    theme: page.componentTheme
                    points: page.trendPoints
                    weekView: page.weekView
                    endTime: page.trendEnd
                    stepMs: page.weekView ? 3 * 3600000 : 3600000
                    emptyText: page.history.length === 0
                               ? "还没有记录，点「记录一帧」开始"
                               : "最近这个时段没有触发记录"
                }

                Text {
                    width: parent.width
                    wrapMode: Text.Wrap
                    color: page.coolText
                    font.pixelSize: page.fontDesc
                    text: page.weekView
                          ? "最近 7 天，每 3 小时触发次数；缺测不连线"
                          : "最近 24 小时，每小时触发次数；缺测不连线"
                }
                Text {
                    width: parent.width
                    wrapMode: Text.Wrap
                    color: page.coolText
                    font.pixelSize: page.fontDesc
                    text: page.trendPoints.length > 0
                          ? ("图表含 " + page.trendPoints.length + " 个时段，历史保存在本机用户库")
                          : "历史只保存在本机当前用户库里；首次使用不会生成虚假曲线"
                }
            }
        }

        // ---- 7. 设备状态卡 ----
        Rectangle {
            width: parent.width
            height: width < 600 ? 176 : 150
            radius: page.cardRadius
            color: page.surfaceHigh

            Column {
                x: page.u * 16
                y: page.u * 14
                width: parent.width - x - deviceBadge.width - page.space3 * 2
                spacing: page.space2

                Text {
                    width: parent.width
                    wrapMode: Text.Wrap
                    color: page.foreground
                    font.pixelSize: page.fontState
                    text: "GPIO " + (page.gpio >= 0 ? page.gpio : "未上报")
                          + "，桥板触点" + (page.wired ? "已吸附" : "已拔开")
                          + "（接收 " + page.rxFrames + " 帧）"
                }
                Text {
                    width: parent.width
                    wrapMode: Text.Wrap
                    color: page.coolText
                    font.pixelSize: page.fontDesc
                    text: "固件 " + (page.version !== "" ? page.version : "未上报")
                          + "，运行 " + page.runtimeText
                }
                Text {
                    width: parent.width
                    wrapMode: Text.Wrap
                    color: page.coolText
                    font.pixelSize: page.fontDesc
                    text: "本地识别，不上传原始读数"
                }
            }

            StateBadge {
                id: deviceBadge
                anchors.right: parent.right
                anchors.rightMargin: page.u * 16
                anchors.verticalCenter: parent.verticalCenter
                theme: page.componentTheme
                kind: !page.online ? "offline" : (page.wired ? "live" : "stale")
                text: !page.online ? "设备离线" : (page.wired ? "桥板已连接" : "桥板未连接")
            }
        }

        // ---- 8. 页脚 ----
        Text {
            width: parent.width
            wrapMode: Text.Wrap
            color: page.coolText
            font.pixelSize: page.fontDesc
            text: "最后更新：" + page.lastUpdateText
                  + (page.deviceId !== "" ? ("；设备 " + page.deviceId) : "")
                  + "；本地采集，不依赖互联网"
        }
    }

    // =========================================================== 建议页（右侧滑入）
    Rectangle {
        id: adviceSurface
        width: parent.width
        height: parent.height
        radius: page.cardRadius
        color: page.background
        visible: page.adviceShown
        x: page.showAdvice ? 0 : page.width
        z: 10

        Behavior on x {
            NumberAnimation { duration: page.slideDuration; easing.type: Easing.OutCubic }
        }

        Flickable {
            anchors.fill: parent
            contentWidth: width
            contentHeight: adviceBody.height + page.u * 40
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            Column {
                id: adviceBody
                x: page.u * 20
                y: page.u * 20
                width: parent.width - page.u * 40
                spacing: page.space4

                Row {
                    width: parent.width
                    spacing: page.space3

                    Rectangle {
                        id: backButton
                        width: Math.max(48, page.u * 48)
                        height: width
                        radius: width / 2
                        color: page.amberVeil(0.12)
                        Text {
                            anchors.centerIn: parent
                            text: "‹"
                            color: page.amber
                            font.pixelSize: Math.max(page.fontGroup, page.u * 26)
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: page.closeAdvice()
                        }
                        Accessible.name: "返回红外护栏"
                        Accessible.role: Accessible.Button
                    }

                    Column {
                        width: parent.width - backButton.width - generateButton.width - page.space3 * 2
                        spacing: page.u * 2
                        anchors.verticalCenter: parent.verticalCenter
                        Text {
                            text: "护栏建议"
                            color: page.foreground
                            font.pixelSize: page.fontGroup
                            font.bold: true
                        }
                        Text {
                            width: parent.width
                            color: page.coolText
                            font.pixelSize: page.fontDesc
                            elide: Text.ElideRight
                            maximumLineCount: 1
                            text: page.adviceAvailable
                                  ? (page.adviceSource === "api"
                                     ? "依据最近 1 小时触点数据，云端模型"
                                     : "依据最近 1 小时触点数据，端侧规则与本地模型")
                                  : "登录后可查看端侧生成的建议"
                        }
                    }

                    ActionButton {
                        id: generateButton
                        objectName: "adviceGenerateButton"
                        width: Math.max(page.u * 122, 96)
                        theme: page.theme
                        text: page.adviceBusy ? "生成中…" : "生成建议"
                        primary: true
                        interactive: page.adviceAvailable && !page.adviceBusy
                        onClicked: page.requestAdvice()
                        Accessible.name: "生成护栏建议"
                        Accessible.role: Accessible.Button
                    }
                }

                // 当前建议：整页唯一的强对比块。
                Rectangle {
                    width: parent.width
                    height: currentInner.height + page.u * 36
                    radius: page.cardRadius
                    color: page.wall

                    Column {
                        id: currentInner
                        x: page.u * 18
                        y: page.u * 18
                        width: parent.width - page.u * 36
                        spacing: page.space3

                        Row {
                            width: parent.width
                            spacing: page.space3
                            Text {
                                width: parent.width - riskChip.width - page.u * 10
                                text: "当前建议"
                                color: page.warmText
                                font.pixelSize: page.fontGroup
                                font.bold: true
                            }
                            Rectangle {
                                id: riskChip
                                visible: page.currentAdvice !== null
                                height: Math.max(page.u * 30, riskLabel.implicitHeight + page.space2)
                                radius: height / 2
                                width: riskLabel.implicitWidth + page.space3 * 2
                                color: page.riskOf(page.currentAdvice) === "alert" ? "#5a211a"
                                     : page.riskOf(page.currentAdvice) === "watch" ? "#4a3a18"
                                     : page.amberVeil(0.16)
                                Text {
                                    id: riskLabel
                                    anchors.centerIn: parent
                                    text: page.riskText(page.currentAdvice)
                                    color: page.riskOf(page.currentAdvice) === "alert" ? "#ffd8cf"
                                         : page.riskOf(page.currentAdvice) === "watch" ? "#f0d9a8"
                                         : page.amber
                                    font.pixelSize: page.fontDesc
                                }
                            }
                        }

                        Text {
                            width: parent.width
                            wrapMode: Text.Wrap
                            color: page.warmText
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
                                color: page.coolText
                                font.pixelSize: page.fontDesc
                                text: "置信度 " + (page.currentAdvice && page.currentAdvice.confidence !== undefined
                                                  ? Number(page.currentAdvice.confidence).toFixed(2) : "--")
                            }
                            Text {
                                color: page.coolText
                                font.pixelSize: page.fontDesc
                                text: "来源 " + (page.adviceSource === "api" ? "云端模型" : "端侧规则/本地模型")
                            }
                        }

                        Repeater {
                            model: page.adviceItems.length > 1 ? page.adviceItems.slice(1) : []
                            delegate: Rectangle {
                                required property var modelData
                                width: parent.width
                                radius: page.u * 12
                                color: page.wallRaised
                                height: otherText.implicitHeight + page.u * 20
                                Rectangle {
                                    x: 0
                                    y: page.u * 10
                                    width: page.u * 3
                                    height: parent.height - page.u * 20
                                    radius: page.u * 1.5
                                    color: page.riskOf(modelData) === "alert" ? "#e29a86"
                                         : page.riskOf(modelData) === "watch" ? "#dfc47f"
                                         : page.amber
                                }
                                Text {
                                    id: otherText
                                    x: page.u * 14
                                    y: page.u * 10
                                    width: parent.width - page.u * 26
                                    wrapMode: Text.Wrap
                                    color: page.warmText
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
                    height: historyInner.height + page.u * 28

                    Column {
                        id: historyInner
                        x: page.u * 16
                        y: page.u * 14
                        width: parent.width - page.u * 32
                        spacing: page.space3

                        Row {
                            width: parent.width
                            spacing: page.space3
                            Text {
                                width: parent.width - page.u * 130
                                text: "历史建议"
                                color: page.foreground
                                font.pixelSize: page.fontState
                                font.bold: true
                            }
                            Text {
                                width: page.u * 120
                                horizontalAlignment: Text.AlignRight
                                text: page.adviceHistory.length + " 条"
                                color: page.coolText
                                font.pixelSize: page.fontDesc
                            }
                        }
                        Rectangle { width: parent.width; height: page.u * 1; color: page.veil(0.08) }

                        Repeater {
                            model: page.adviceHistory.length > 8 ? page.adviceHistory.slice(0, 8) : page.adviceHistory
                            delegate: Item {
                                required property var modelData
                                width: parent.width
                                height: lineText.implicitHeight + metaRow.height + page.u * 14
                                Rectangle {
                                    x: 0
                                    y: page.u * 4
                                    width: page.u * 3
                                    height: parent.height - page.u * 10
                                    radius: page.u * 1.5
                                    color: page.riskOf(modelData) === "alert" ? "#c8695a"
                                         : page.riskOf(modelData) === "watch" ? "#c9a86a"
                                         : page.amber
                                }
                                Text {
                                    id: lineText
                                    x: page.u * 14
                                    width: parent.width - page.u * 14
                                    wrapMode: Text.Wrap
                                    color: page.foreground
                                    font.pixelSize: page.fontDesc
                                    lineHeight: 1.2
                                    text: modelData.text
                                }
                                Item {
                                    id: metaRow
                                    x: page.u * 14
                                    y: lineText.implicitHeight + page.u * 4
                                    width: parent.width - page.u * 14
                                    height: Math.max(page.u * 18, page.fontDesc * 1.4)
                                    Text {
                                        anchors.left: parent.left
                                        text: modelData.generated_at
                                              ? new Date(Number(modelData.generated_at)).toLocaleString(Qt.locale("zh_CN"), "MM-dd hh:mm")
                                              : "--"
                                        color: page.coolText
                                        font.pixelSize: page.fontDesc
                                    }
                                    Text {
                                        anchors.right: parent.right
                                        text: page.riskText(modelData)
                                        color: page.riskOf(modelData) === "alert" ? page.alert : page.coolText
                                        font.pixelSize: page.fontDesc
                                    }
                                }
                            }
                        }

                        Text {
                            width: parent.width
                            visible: page.adviceHistory.length === 0
                            wrapMode: Text.Wrap
                            color: page.coolText
                            font.pixelSize: page.fontDesc
                            text: "还没有历史建议。生成之后，每一条都会记录在当前用户的加密库里，只在本模块可见。"
                        }
                    }
                }

                Text {
                    width: parent.width
                    wrapMode: Text.Wrap
                    color: page.coolText
                    font.pixelSize: page.fontDesc
                    text: page.adviceSource === "api"
                          ? "本批建议由云端模型依据脱敏趋势生成（已按一次一授权发送）；红外护栏只做识别，不替代安防设备。"
                          : "建议由端侧规则与本地模型生成，不联网；红外护栏只做识别，不替代安防设备。"
                }
            }
        }
    }
}
