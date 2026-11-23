import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "components"

// 啸天红外护栏（module_id 81）· 模块页
//
// 由 ModulePageHost 在**独立引擎**里加载，宿主注入的上下文属性：
//   sessionModel  本模块的实时状态源（宿主侧的 IRController：data/online/
//                 authenticated/message，以及 setEnabled/setRecording 等动作）
//   appData       按当前用户作用域的数据接口（query/series/append）
//   appAdvice     user-side 建议通道（setModuleId 已由宿主绑定成 81）
//   userContext   只读 activeUserId/locked/isAdmin
//   hostTheme     主题令牌
// 页面不接触数据库、user_id、IPC 或设备密钥；所有写入都经 appData。
//
// 状态语义（与固件 status 一一对应）：
//   online      worker 每帧刷新，超过 4.5 s 没数据由宿主置 false
//   wired       触点是否吸附（拔开不影响无线监测，这是本模块的设计约束）
//   sensor_online 红外探头是否在线（false 与 fault_code 为空是两种不同状态）
Rectangle {
    id: page
    property var theme: (typeof hostTheme !== "undefined" && hostTheme) ? hostTheme
                       : ({foreground: "#ffffff", accent: "#85deff", scale: 1})
    readonly property var latest: (typeof sessionModel !== "undefined" && sessionModel)
                                  ? sessionModel.data : ({})
    // 在线 = 最近 5 秒内有上行。标准 SessionModel 只有 data 与 lastUpdateMs，
    // 没有 online 属性（旧的内置通道才有），所以这里按新鲜度自己判。
    property int clockTick: 0
    readonly property bool online: {
        const tick = page.clockTick   // 依赖它，让下面的 Date.now() 每秒重算
        if (typeof sessionModel === "undefined" || !sessionModel) return false
        const last = Number(sessionModel.lastUpdateMs || 0)
        return last > 0 && (Date.now() - last) < 5000
    }
    Timer { interval: 1000; repeat: true; running: true; onTriggered: page.clockTick++ }
    readonly property string message: (typeof sessionModel !== "undefined" && sessionModel)
                                      ? sessionModel.message : ""
    readonly property bool loggedIn: (typeof userContext !== "undefined" && userContext)
                                     ? !userContext.locked && userContext.activeUserId !== "" : false

    // 字段名对齐固件 status 的**实际**取值（xiaotian.node.v2）：
    //   enabled/mode/changes/state/stable/gpio/recording/uptime_ms/version，
    //   触点信息在 pogo{wired,rx_frames}。不要再按「想当然的字段名」取，
    //   取错的结果是页面永远显示「未知」而数据其实一直在流。
    readonly property bool enabled: latest.enabled === true
    readonly property string mode: latest.mode !== undefined ? String(latest.mode) : "unknown"
    readonly property int changes: Number(latest.changes || 0)
    readonly property string deviceState: latest.state !== undefined ? String(latest.state) : "unknown"
    readonly property int stable: latest.stable !== undefined ? Number(latest.stable) : -1
    readonly property int gpio: latest.gpio !== undefined ? Number(latest.gpio) : -1
    readonly property bool wired: latest.pogo ? latest.pogo.wired === true : false
    readonly property int rxFrames: latest.pogo ? Number(latest.pogo.rx_frames || 0) : 0
    readonly property bool recording: latest.recording === true
    readonly property string deviceId: latest.device_id !== undefined ? String(latest.device_id) : ""
    readonly property string version: latest.version !== undefined ? String(latest.version) : ""
    readonly property int uptimeMs: Number(latest.uptime_ms || 0)
    // 模块不报电量；整机电量属于宿主（桥板 MAX17043），页面不再展示它，
    // 避免把两个来源混在同一张卡里。

    readonly property string probeText: deviceState === "clear" ? "无遮挡"
                                       : deviceState === "blocked" ? "被遮挡"
                                       : "未标定"
    // 固件只在两个取值之间切：enabled ? "monitoring" : "standby"。
    readonly property string modeText: !enabled ? "停用"
                                      : (mode === "monitoring" || mode === "monitor") ? "监测中"
                                      : mode === "standby" ? "待机"
                                      : mode
    // 状态徽标：未连接 / 已停用 / 监测中 / 遮挡 / 未标定。
    readonly property string badgeKind: !online ? "offline"
                                      : !enabled ? "stale"
                                      : deviceState === "blocked" ? "error"
                                      : deviceState === "clear" ? "live" : "stale"
    readonly property string badgeText: !online ? "未连接"
                                      : !enabled ? "监测停用"
                                      : deviceState === "blocked" ? "检测到遮挡"
                                      : deviceState === "clear" ? "监测中" : "探头未标定"

    // ---- 历史（appData，按当前用户）----
    property var history: []
    property string storeMessage: ""
    function reloadHistory() {
        if (typeof appData === "undefined" || !appData) { history = []; return }
        try { history = appData.query("sample.ir_fence", {"limit": 120}) || [] }
        catch (e) { history = [] }
    }
    function recordSnapshot() {
        if (typeof appData === "undefined" || !appData) {
            storeMessage = "宿主未提供数据接口"
            return
        }
        if (!loggedIn) { storeMessage = "登录后才能写入本模块历史"; return }
        const result = appData.append("sample.ir_fence", {
            enabled: page.enabled,
            mode: page.mode,
            changes: page.changes,
            device_state: page.deviceState,
            wired: page.wired,
            battery_percent: 0
        })
        storeMessage = (result && result.ok === false) ? ("写入失败：" + (result.error || "")) : "已记录一帧"
        reloadHistory()
    }
    Connections {
        target: (typeof sessionModel !== "undefined") ? sessionModel : null
        function onChanged() { if (page.recording) page.recordSnapshot() }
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
    property var adviceItems: []
    property bool adviceBusy: false
    property string adviceStatus: ""
    function requestAdvice() {
        if (typeof appAdvice === "undefined" || !appAdvice) { adviceStatus = "宿主未提供建议通道"; return }
        adviceBusy = true
        adviceStatus = ""
        appAdvice.request({"record": "sample.ir_fence", "windowMs": 3600000})
    }
    Connections {
        target: (typeof appAdvice !== "undefined") ? appAdvice : null
        // 信号签名是 adviceReady(requestId, payload)，payload = {items, source}：
        // 不是直接给数组，务必取 items（历史版本在这里接错过，页面永远空）。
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
    }

    color: "transparent"

    // 宿主给模块页的是**固定高度**的容器，页面必须自己收进这个高度里。
    // 用 ColumnLayout 铺满容器（Layout 会按剩余空间分配），再给建议区
    // fillHeight + minimumHeight：高度够就撑开，不够就压到最小值。
    // 单独用 fillHeight 会被压成 0——按钮就点不到了。
    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16 * (theme.scale || 1)
        spacing: 8 * (theme.scale || 1)

        // ── 标题行 ──────────────────────────────────────────────────
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: 32 * (theme.scale || 1)
            Text {
                anchors.left: parent.left
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - 150 * (theme.scale || 1)
                text: "啸天红外护栏"
                color: theme.foreground || "#ffffff"
                font.pixelSize: 22 * (theme.scale || 1)
                font.bold: true
                elide: Text.ElideRight
            }
            StateBadge {
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                theme: page.theme
                kind: page.badgeKind
                text: page.badgeText
            }
        }

        // ── 副标题：连接状态 + 设备信息 ─────────────────────────────
        Text {
            Layout.fillWidth: true
            text: {
                const parts = []
                parts.push(page.message !== "" ? page.message
                                               : (page.online ? "实时连接" : "等待设备数据"))
                if (page.version !== "") parts.push("固件 " + page.version)
                if (page.rxFrames > 0) parts.push("触点帧 " + page.rxFrames)
                if (page.uptimeMs > 0)
                    parts.push("已运行 " + (Math.floor(page.uptimeMs / 60000)) + " 分钟")
                return parts.join(" · ")
            }
            color: Qt.rgba((theme.foreground || "#ffffff").r,
                           (theme.foreground || "#ffffff").g,
                           (theme.foreground || "#ffffff").b, 0.62)
            font.pixelSize: 12 * (theme.scale || 1)
            elide: Text.ElideRight
        }

        // ── 指标卡（4 张）──────────────────────────────────────────
        GridLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: 84 * (theme.scale || 1)
            columns: 4
            columnSpacing: 10 * (theme.scale || 1)

            MetricTile {
                theme: page.theme
                Layout.fillWidth: true
                label: "工作模式"
                value: page.modeText
                unit: ""
                note: page.wired ? "触点已吸附" : "触点已拔开"
            }
            MetricTile {
                theme: page.theme
                Layout.fillWidth: true
                label: "触发次数"
                value: String(page.changes)
                unit: "次"
                note: "本次启动以来"
            }
            MetricTile {
                theme: page.theme
                Layout.fillWidth: true
                label: "红外探头"
                value: page.probeText
                unit: ""
                note: page.gpio >= 0 ? ("GPIO " + page.gpio) : "未上报引脚"
            }
            MetricTile {
                theme: page.theme
                Layout.fillWidth: true
                label: "触点帧"
                value: page.rxFrames > 0 ? String(page.rxFrames) : "--"
                unit: ""
                note: "模块经触点上报的帧数"
            }
        }

        // ── 趋势 ────────────────────────────────────────────────────
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 96 * (theme.scale || 1)
            radius: 16 * (theme.scale || 1)
            color: Qt.rgba((theme.foreground || "#ffffff").r,
                           (theme.foreground || "#ffffff").g,
                           (theme.foreground || "#ffffff").b, 0.05)
            border.width: 1
            border.color: Qt.rgba((theme.foreground || "#ffffff").r,
                                  (theme.foreground || "#ffffff").g,
                                  (theme.foreground || "#ffffff").b, 0.08)
            TrendChart {
                anchors.fill: parent
                anchors.margins: 8 * (theme.scale || 1)
                theme: page.theme
                unit: "次"
                emptyText: page.history.length === 0 ? "还没有记录，点「记录一帧」开始" : ""
                points: {
                    const rows = []
                    for (let i = 0; i < page.history.length; ++i) {
                        const row = page.history[i]
                        const t = Number(row.recorded_at || row.recordedAt || 0)
                        const v = Number(row.fields ? row.fields.changes : row.changes)
                        if (t > 0 && isFinite(v)) rows.push({t: t, v: v})
                    }
                    return rows
                }
            }
        }

        // ── 操作 ────────────────────────────────────────────────────
        RowLayout {
            Layout.fillWidth: true
            spacing: 10 * (theme.scale || 1)

            // 动作走宿主注入的 moduleAction（manifest.actions 声明什么就能触发什么）。
            // 模块页拿不到 connectionManager，这是唯一的写入口。
            Button {
                text: page.enabled ? "停用监测" : "启用监测"
                enabled: page.online && page.hasAction(page.enabled ? "disable" : "enable")
                onClicked: page.trigger(page.enabled ? "disable" : "enable")
            }
            // 「记录一帧」= 立即把当前状态写一条历史；连续记录交给设备侧的
            // 个人会话（worker 的 record_start/record_stop，仅登录用户可用）。
            Button {
                text: page.recording ? "停止连续记录" : "记录一帧"
                enabled: page.online && page.loggedIn
                onClicked: page.recordSnapshot()
            }
            Button {
                text: "刷新历史"
                onClicked: page.reloadHistory()
            }
            Item { Layout.fillWidth: true }
            Text {
                text: page.storeMessage
                color: Qt.rgba((theme.foreground || "#ffffff").r,
                               (theme.foreground || "#ffffff").g,
                               (theme.foreground || "#ffffff").b, 0.6)
                font.pixelSize: 11 * (theme.scale || 1)
            }
        }

        // ── 建议 ────────────────────────────────────────────────────
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 104 * (theme.scale || 1)
            radius: 16 * (theme.scale || 1)
            color: Qt.rgba((theme.foreground || "#ffffff").r,
                           (theme.foreground || "#ffffff").g,
                           (theme.foreground || "#ffffff").b, 0.05)
            border.width: 1
            border.color: Qt.rgba((theme.foreground || "#ffffff").r,
                                  (theme.foreground || "#ffffff").g,
                                  (theme.foreground || "#ffffff").b, 0.08)

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 12 * (theme.scale || 1)
                spacing: 8 * (theme.scale || 1)

                RowLayout {
                    Layout.fillWidth: true
                    Text {
                        text: "本模块建议"
                        color: theme.foreground || "#ffffff"
                        font.pixelSize: 14 * (theme.scale || 1)
                        font.bold: true
                        Layout.fillWidth: true
                    }
                    Text {
                        text: page.adviceStatus
                        color: Qt.rgba(1, 0.55, 0.45, 0.9)
                        font.pixelSize: 11 * (theme.scale || 1)
                    }
                    Button {
                        text: page.adviceBusy ? "生成中…" : "生成建议"
                        enabled: !page.adviceBusy && page.loggedIn
                        onClicked: page.requestAdvice()
                    }
                }

                ListView {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    spacing: 6 * (theme.scale || 1)
                    model: page.adviceItems
                    delegate: Rectangle {
                        required property var modelData
                        width: ListView.view.width
                        implicitHeight: content.implicitHeight + 16 * (theme.scale || 1)
                        radius: 12 * (theme.scale || 1)
                        color: Qt.rgba((theme.foreground || "#ffffff").r,
                                       (theme.foreground || "#ffffff").g,
                                       (theme.foreground || "#ffffff").b, 0.04)
                        Column {
                            id: content
                            x: 10 * (theme.scale || 1)
                            width: parent.width - 20 * (theme.scale || 1)
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 4 * (theme.scale || 1)
                            Text {
                                width: parent.width
                                text: modelData.text || ""
                                color: theme.foreground || "#ffffff"
                                font.pixelSize: 13 * (theme.scale || 1)
                                wrapMode: Text.WordWrap
                            }
                            Text {
                                text: (modelData.risk ? modelData.risk : "normal")
                                      + (modelData.confidence !== undefined
                                         ? " · 把握 " + Math.round(Number(modelData.confidence) * 100) + "%" : "")
                                color: Qt.rgba((theme.foreground || "#ffffff").r,
                                               (theme.foreground || "#ffffff").g,
                                               (theme.foreground || "#ffffff").b, 0.55)
                                font.pixelSize: 11 * (theme.scale || 1)
                            }
                        }
                    }
                    Text {
                        anchors.centerIn: parent
                        visible: page.adviceItems.length === 0
                        text: page.loggedIn ? "还没有建议，点「生成建议」" : "登录后可生成建议"
                        color: Qt.rgba((theme.foreground || "#ffffff").r,
                                       (theme.foreground || "#ffffff").g,
                                       (theme.foreground || "#ffffff").b, 0.5)
                        font.pixelSize: 12 * (theme.scale || 1)
                    }
                }
            }
        }
    }

    Component.onCompleted: {
        reloadHistory()
        if (typeof appAdvice !== "undefined" && appAdvice && appAdvice.history)
            page.adviceItems = appAdvice.history
    }
}
