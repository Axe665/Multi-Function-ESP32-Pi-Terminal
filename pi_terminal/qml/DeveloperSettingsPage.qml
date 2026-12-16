import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 开发者选项（设置 → 开发者；仅管理员）。
//
// 整页只读：所有内容都是后端属性的原样投影，页面自身不做判定、不脱敏、不落盘。
// 唯一会改变系统状态的两处仍是原来的逻辑——节能开关（systemTools.energySaving）
// 与手动桥接注册（securityService.pairBridge），没有新增或删除任何动作。
//
// 2026-12-02 重做：原来是 RightSlidePage 整页滑入 + 13 张自绘卡片；现在改成
// 右栏分段内容（Runtime / Logs / Safety），每块用 SettingsSection + SettingsRow 承载，
// 等宽 JSON 仍走 ReadOnlyTextView（高度按内容撑开、块内滚动，不再写死像素高）。
// 接入点：Main.qml 的 SettingsPage.pageComponents 第 9 项（索引 8）；
// 返回键与整页滑入动画由设置页外壳负责，本页不再自带标题栏。
//
// 2026-12 第二轮：规范 §七.5 要求开发者页全部英文。所以本页面向用户的文字
// 一律直接写英文字面量，不走翻译表——中文界面下这里也保持英文。
ColumnLayout {
    id: root
    objectName: "developerSettingsPage"
    // 分段数据交给 SettingsPage 的顶部固定栏渲染，这里只负责按 currentIndex 装载内容。
    // 顶部固定栏的操作图标（只有图标，没有文字）。
    // 顶部栏由 SettingsPage 渲染。
    property alias currentIndex: segmented.currentIndex
    signal segmentActivated(int index)
    onSegmentActivated: function(index) { segmented.currentIndex = index }
    readonly property var topActions: [
        { icon: "s_refresh", label: "Refresh", method: "topRefresh" },
        { icon: "s_copy",    label: "Copy",    method: "topCopy" },
        { icon: "s_save",    label: "Export",  method: "topExport" }
    ]
    function topRefresh() { reload() }
    function topCopy() {
        if (developerProbe.copyText(allText())) statusText = "Copied to clipboard"
    }
    function topExport() { statusText = developerProbe.exportText(allText()) }
    // 单个 JSON/日志块的高度上限：约 40% 窗高，超出块内滚动。
    // 窗外高度拿不到时按 1024×600 的 600 算，避免退化成 0 高。
    readonly property real blockMaxHeight: Math.max(140, Math.round(
        (root.Window.window ? root.Window.window.height : 600) * 0.4))
    // 性能浮层的位置四档：下拉下标 ↔ 存储值一一对应。
    readonly property var perfCorners: ["tl", "tr", "bl", "br"]
    readonly property int perfCornerIndex:
        Math.max(0, perfCorners.indexOf(performanceMonitor.corner))

    // 五段：性能开关 / 诊断动作 / 状态转储 / 日志 / 安全。
    // 拆开的原因：原来 Runtime 段里塞了 11 个默认展开的状态块（约 3000px），
    // 「设置」和「看数据」混在一起，找任何一个开关都要先滚过一堆 JSON。
    readonly property var segments: [
            { key: "performance", title: "Performance", icon: "s_activity",    component: performanceSection },
            { key: "diagnostics", title: "Diagnostics", icon: "s_terminal",    component: diagnosticsSection },
            { key: "state",       title: "State",       icon: "s_database",    component: stateSection },
            { key: "logs",        title: "Logs",        icon: "s_scroll_text", component: logsSection },
            { key: "safety",      title: "Safety",      icon: "s_shield",      component: safetySection }
    ]
    spacing: Theme.gap

    // —— 以下属性保持与原 DeveloperPanel 同名同义，外部绑定不用改 ——
    property string runtimeText: ""
    property string policyText: ""
    property string sessionText: ""
    property string securityText: ""
    property string connectionText: ""
    property string sandboxText: ""
    property string networkText: ""
    property string interfacesText: ""
    property string powerText: ""
    property string hotspotText: ""
    property string cacheText: ""
    property string logsText: ""
    // 方案 §11.4 / §4.3：daemon health（数据质量、模型可用性、磁盘、RTC）。
    property string healthText: ""
    // 出端批次 ACK（health.outbox_mqtt.ack_accepted / ack_rejected）。
    // 只读展示：重试退避由 HypervisorOutboxSender 内部按 2/4/8/16/32/60 分钟控制，
    // 界面不提供设置开关（ACK 链路本身就是内部闭环）。
    property int ackAccepted: 0
    property int ackRejected: 0
    property bool ackKnown: false
    property string statusText: ""
    // report.now 已改成信号驱动（旧同步返回值已删）：请求发出后置忙，
    // 结果经 reportNowFinished(result) 回来再恢复。
    property bool reportNowBusy: false
    property string bridgeId: ""
    property string bridgeKey: ""
    property string pairMessage: ""
    // 宿主窗口（Main）：原页面直接写 win.testModeOpen；新页面按其它设置页的约定
    // 由接入点传 hostWindow: win（SettingsPage 的 Loader 在 onLoaded 里赋值）。
    // 未传时回退原来的动态作用域写法，单独预览也不会炸。
    property var hostWindow: null

    // 页面里的输入框要能叫出项目内置键盘（本机多半没插物理键盘）。
    signal keyboardRequested()

    function dump(value) {
        try { return JSON.stringify(value, null, 2) } catch (e) { return String(value) }
    }

    // 静态 key → 文本属性。delegate 的 text 绑定读 root.xxxText，QML 的绑定
    // 追踪会记录这些属性依赖：reload() 改文本时只重新求值文本，不动模型。
    function blockText(key) {
        switch (key) {
        case "runtime": return root.runtimeText
        case "session": return root.sessionText
        case "connection": return root.connectionText
        case "sandbox": return root.sandboxText
        case "network": return root.networkText
        case "interfaces": return root.interfacesText
        case "power": return root.powerText
        case "hotspot": return root.hotspotText
        case "cache": return root.cacheText
        case "policy": return root.policyText
        case "health": return root.healthText
        case "logs": return root.logsText
        case "security": return root.securityText
        default: return ""
        }
    }

    // health 回包里的出端 ACK 计数：refreshHealth() 是异步的，结果经
    // onHealthChanged 落到这里。health 未到达时 ackKnown=false（界面显示等待）。
    function applyHealth() {
        if (typeof hypervisorClient === "undefined" || !hypervisorClient) {
            ackKnown = false
            return
        }
        const health = hypervisorClient.health || {}
        const mqtt = health.outbox_mqtt || {}
        if (mqtt.ack_accepted !== undefined || mqtt.ack_rejected !== undefined) {
            ackAccepted = Number(mqtt.ack_accepted || 0)
            ackRejected = Number(mqtt.ack_rejected || 0)
            ackKnown = true
        }
    }

    function allText() {
        return "=== RUNTIME ===\n" + runtimeText
             + "\n\n=== SESSION ===\n" + sessionText
             + "\n\n=== SECURITY ===\n" + securityText
             + "\n\n=== CONNECTION ===\n" + connectionText
             + "\n\n=== SANDBOX / WORKER ===\n" + sandboxText
             + "\n\n=== NETWORK ===\n" + networkText
             + "\n\n=== STORAGE & CACHE ===\n" + cacheText
             + "\n\n=== NET POLICY / HELPER ===\n" + policyText
             + "\n\n=== HYPERVISOR HEALTH ===\n" + healthText
             + "\n\n=== OUTBOUND ACK ===\n"
             + (ackKnown ? ("accepted=" + ackAccepted + " rejected=" + ackRejected)
                         : "unknown (health not received yet)")
             + "\n\n=== LOGS ===\n" + logsText
    }

    function reload() {
        runtimeText = developerProbe.runtimeJson
        // health 是异步 IPC：先取本地文本，回调到了再刷新 healthText。
        if (typeof hypervisorClient !== "undefined" && hypervisorClient) {
            applyHealth()
            const asked = hypervisorClient.refreshHealth()
            healthText = asked.ok ? "requesting..." : ("unavailable: " + String(asked.error || ""))
        } else {
            healthText = "HypervisorClient unavailable"
        }
        sessionText = dump({
            activeUserId: sessionManager.activeUserId,
            activeDisplayName: sessionManager.activeDisplayName,
            isAdmin: sessionManager.isAdmin,
            guestSession: sessionManager.guestSession,
            loggedIn: sessionManager.loggedIn,
            locked: sessionManager.locked,
            hasUsers: sessionManager.hasUsers,
            usersCount: sessionManager.users.length,
            authStage: sessionManager.authStage,
            autoLockSeconds: sessionManager.autoLockSeconds,
            ownLockTimeoutMinutes: sessionManager.ownLockTimeoutMinutes
        })
        securityText = dump({
            securityStatus: {
                trustStoreHealthy: securityStatus.trustStoreHealthy,
                trustStorePath: securityStatus.trustStorePath,
                trustRecords: securityStatus.trustRecords,
                identityFingerprint: securityStatus.identityFingerprint,
                identityKeyId: securityStatus.identityKeyId,
                identityState: securityStatus.identityState,
                identityPath: securityStatus.identityPath,
                uidKeyReady: securityStatus.uidKeyReady,
                slotStats: securityStatus.slotStats(),
                slotSnapshot: securityStatus.slotSnapshot(),
                rfidStatus: securityStatus.rfidStatus
            },
            securityService: {
                ready: securityService.ready,
                healthy: securityService.healthy(),
                lastMessage: securityService.lastMessage,
                trustedBridges: securityService.trustedBridges(),
                boundCards: securityService.boundCards(),
                readings: securityService.readings(10)
            }
        })
        connectionText = dump({
            status: connectionManager.status,
            bridgeConnected: connectionManager.bridgeConnected,
            bridgeMonitoring: connectionManager.bridgeMonitoring,
            cards: connectionManager.cards,
            slotStatus: connectionManager.slotStatus(),
            slotStats: connectionManager.slotStats()
        })
        sandboxText = dump({
            moduleRoot: connectionManager.moduleRoot(),
            worker: connectionManager.workerInfo()
        })
        // 设置页「网络与连接」里原来那几行（供电 / 热点 / 接口地址）搬到开发者面板，
        // 拆成 INTERFACES / POWER / HOTSPOT 三块，和上面各栏同一套只读代码框。
        networkText = dump({
            networkGate: networkGate.snapshot(),
            network: systemTools.network
        })
        interfacesText = dump({
            interfaces: machineInfo.snapshot().nics,
            raw: systemTools.network
        })
        powerText = dump({
            powerStatus: {
                known: powerStatus.known,
                source: powerStatus.source,
                charge: powerStatus.charge,
                percent: powerStatus.percent
            },
            deviceStatus: {
                externalPower: systemTools.deviceStatus.externalPower,
                externalPowerType: systemTools.deviceStatus.externalPowerType,
                powerMode: systemTools.deviceStatus.powerMode,
                batteryPresent: systemTools.deviceStatus.batteryPresent,
                batteryPercent: systemTools.deviceStatus.batteryPercent,
                batteryState: systemTools.deviceStatus.batteryState
            }
        })
        hotspotText = dump({
            active: systemTools.deviceStatus.hotspotActive,
            known: systemTools.deviceStatus.hotspotKnown,
            busy: systemTools.hotspotBusy,
            networkLabel: systemTools.deviceStatus.networkLabel,
            networkOnline: systemTools.deviceStatus.networkOnline,
            wifiConnected: systemTools.deviceStatus.wifiConnected
        })
        cacheText = dump({
            moduleRoot: connectionManager.moduleRoot(),
            entries: developerProbe.moduleCache(connectionManager.moduleRoot())
        })
        policyText = dump({
            policyPath: networkPolicy.policyPath,
            loaded: networkPolicy.loaded,
            lastError: networkPolicy.lastError,
            helperPath: networkPolicy.helperPath,
            helperInstalled: networkPolicy.helperInstalled,
            gateEnabled: networkGate.enabled
        })
        logsText = systemTools.logs.join("\n")
        statusText = ""
        securityStatus.refresh()
    }

    function pairBridge() {
        const id = bridgeId.trim()
        const key = bridgeKey.trim()
        if (id.length === 0 || !/^[0-9a-fA-F]{130}$/.test(key)) {
            pairMessage = "Invalid input: Bridge ID required; public key must be 130 hex chars."
            return
        }
        const ok = securityService.pairBridge(id, key)
        pairMessage = ok ? "Paired." : (securityService.lastMessage || "Pairing failed.")
        if (ok) { bridgeId = ""; bridgeKey = ""; securityStatus.refresh(); reload() }
    }

    // HypervisorClient 的异步结果入口（旧同步 reportNow() 已删）。
    Connections {
        target: typeof hypervisorClient !== "undefined" ? hypervisorClient : null
        function onReportNowFinished(result) {
            root.reportNowBusy = false
            root.statusText = (result && result.ok === true)
                ? ("report.now: queued, flushed=" + String(result.flushed !== undefined ? result.flushed : "?"))
                : ("report.now failed: " + String((result && result.error) || ""))
        }
    }

    Component.onCompleted: reload()

    // ------------------------------------------------------------ 快照操作
    // 刷新 / 复制 / 导出三个动作由 SettingsPage 顶栏按 topActions 渲染（只有图标，
    // 触屏没有 hover，含义靠 label 做无障碍名）。这里原来是标题栏留下的空卡片，
    // 只剩一条 1px 横线，按密度规范删掉。

    // 复制 / 导出的结果落在触发点下方，不弹对话框。
    SettingsHint {
        visible: root.statusText !== ""
        iconName: "s_info"
        text: root.statusText
    }

    SettingsSegmented {
        id: segmented
        Layout.fillWidth: true

        segments: root.segments
    }

    // ------------------------------------------------------------ 只读快照块
    // 13 块 JSON 原来各是一张自绘卡片；现在统一成「SettingsRow 块头 + 只读文本」。
    // 块头就是导出文本里的段名（Runtime / Session / …），不再另写一条副标题复述。
    // 折叠摘要：取第一行有内容的行，跳过 JSON 的括号壳。
    function firstLine(text) {
        if (!text) return ""
        const rows = String(text).split("\n")
        for (let i = 0; i < rows.length; ++i) {
            const t = rows[i].trim()
            if (t === "" || t === "{" || t === "}" || t === "[" || t === "]") continue
            return t.length > 46 ? t.substring(0, 46) + "…" : t
        }
        return ""
    }

    Component {
        id: dumpBlock
        SettingsSection {
            id: block
            required property var modelData
            // 文本按静态 key 绑定到 root 的 xxxText 属性。
            // 模型里只放静态元数据（title/key），reload() 改文本时
            // 模型不变 → delegate 不重建。
            property string text: root.blockText(block.modelData.key)
            // 默认折叠：11 个块全展开约 3000px，一屏只看得到一个半。
            property bool expanded: false
            // 只有日志块给「复制 / 清屏」动作，其它块只要展开箭头。
            readonly property bool logActions: block.modelData.logActions === true
            // 折叠时标题右侧显示首行：通常就是最关键那行。
            readonly property string summary: root.firstLine(block.text)
            Layout.fillWidth: true

            SettingsRow {
                title: block.modelData.title
                value: block.expanded ? "" : block.summary
                SettingsRowAction {
                    visible: block.logActions
                    objectName: "developerLogCopy"
                    iconName: "s_copy"
                    label: "Copy"
                    onClicked: {
                        if (developerProbe.copyText(block.text))
                            root.statusText = "Copied to clipboard"
                    }
                }
                SettingsRowAction {
                    visible: block.logActions
                    objectName: "developerLogClear"
                    iconName: "s_trash"
                    label: "Clear"
                    onClicked: {
                        // 只清当前显示：下次刷新（进页/Refresh）会重新拉回。
                        // 真清日志文件不可恢复，排障线索不能一键删掉。
                        root.logsText = ""
                        root.statusText = "Display cleared"
                    }
                }
                SettingsRowAction {
                    objectName: "developerDumpToggle"
                    iconName: "s_chevron_right"
                    glyphRotation: block.expanded ? 90 : 0
                    label: block.expanded ? "Collapse" : "Expand"
                    onClicked: block.expanded = !block.expanded
                }
            }
            ReadOnlyTextView {
                objectName: "developerTextView"
                visible: block.expanded
                // SettingsSection 的 body 是 Column，不会横向拉子项：显式给卡片宽。
                width: block.width
                height: implicitHeight
                text: block.text
                // 等宽保留，字号回到说明文字一档（14–15px）。
                fontPixelSize: Math.max(14, Theme.fontDesc)
                // 长 JSON 行在块内折行，不再必须横向拖动。
                wrapMode: Text.WrapAnywhere
                maxHeight: root.blockMaxHeight
            }
        }
    }

    Component {
        id: performanceSection
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: "Performance"
                iconName: "s_activity"

                SettingsRow {
                    iconName: "s_battery_low"
                    title: "Power saving"
                    description: "Simplified rendering"
                    Switch {
                        objectName: "energySwitch"
                        // Basic Switch 自身只有 32 高，触屏点击区要抬到 Theme.hit；
                        // indicator 在 availableHeight 里居中，视觉大小不变。
                        implicitHeight: Theme.hit
                        checked: systemTools.energySaving
                        onClicked: systemTools.setEnergySaving(!systemTools.energySaving)
                    }
                }
                // 充电检测方式：桥板没有 PG/VBUS，默认只能看电压趋势；
                // 固件支持后可以切到 MAX17043 的 CRATE 寄存器（直接给充/放方向）。
                // 笔记本直接用内核 ACPI 的 status，两者都不需要 → 整行置灰。
                SettingsRow {
                    showDivider: true
                    iconName: "s_battery_low"
                    title: "Charge detection"
                    description: "Voltage trend or gauge CRATE"
                    enabled: powerStatus.bridgePresent && !powerStatus.acpiAvailable
                    SettingsPopupSelect {
                        objectName: "chargeDetectModeSelect"
                        label: "Charge detection"
                        enabled: powerStatus.bridgePresent && !powerStatus.acpiAvailable
                        options: [
                            { label: "Voltage trend" },
                            { label: "Gauge CRATE" }
                        ]
                        currentIndex: systemTools.chargeDetectMode === "crate" ? 1 : 0
                        onActivated: function(index) {
                            systemTools.setChargeDetectMode(index === 1 ? "crate" : "trend")
                        }
                    }
                }
                // 极轻量 HUD：关闭时 C++ 侧连定时器都不启动，开销为零。
                SettingsRow {
                    showDivider: true
                    iconName: "s_activity"
                    title: "Performance monitor"
                    description: "CPU / GPU / memory HUD"
                    Switch {
                        objectName: "perfMonitorSwitch"
                        implicitHeight: Theme.hit
                        checked: performanceMonitor.enabled
                        onClicked: performanceMonitor.enabled = !performanceMonitor.enabled
                    }
                }
                SettingsRow {
                    showDivider: true
                    iconName: "s_layout"
                    title: "Position"
                    enabled: performanceMonitor.enabled
                    SettingsPopupSelect {
                        objectName: "perfMonitorCorner"
                        label: "Position"
                        options: [
                            { label: "Top left" },
                            { label: "Top right" },
                            { label: "Bottom left" },
                            { label: "Bottom right" }
                        ]
                        currentIndex: root.perfCornerIndex
                        onActivated: function(index) {
                            performanceMonitor.corner = root.perfCorners[index]
                        }
                    }
                }
                SettingsRow {
                    showDivider: true
                    iconName: "s_type"
                    title: "Size"
                    enabled: performanceMonitor.enabled
                    CarButton {
                        objectName: "perfMonitorSmall"
                        compact: true
                        text: "Small"
                        checked: performanceMonitor.size !== "large"
                        onClicked: performanceMonitor.size = "small"
                    }
                    CarButton {
                        objectName: "perfMonitorLarge"
                        compact: true
                        text: "Large"
                        checked: performanceMonitor.size === "large"
                        onClicked: performanceMonitor.size = "large"
                    }
                }
            }
        }
    }

    // ------------------------------------------------------------ 诊断段
    // 动作与只读指标（Test mode / Report now / Health / Outbox ACK），
    // 外加手动桥板配对：配对码属于「要你动手」的一类，不是状态快照。

    Component {
        id: diagnosticsSection
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: "Diagnostics"

                // 原来配的是 s_circuit_board（规范 §五点名「像方框、看不懂」），
                // 这一行直接不配图标：留白比乱码强。
                SettingsRow {
                    title: "Test mode"
                    description: "Hardware self-check"
                    SettingsRowAction {
                        objectName: "developerOpenTestMode"
                        iconName: "s_play"
                        label: "Open"
                        onClicked: {
                            if (root.hostWindow) root.hostWindow.testModeOpen = true
                            else if (typeof win !== "undefined" && win) win.testModeOpen = true
                        }
                    }
                }
            }

            SettingsSection {
                Layout.fillWidth: true
                title: "Hypervisor"
                iconName: "s_cloud"

                SettingsRow {
                    iconName: "s_cloud"
                    title: "Report now"
                    description: "Trigger one 5-minute batch"
                    SettingsRowAction {
                        objectName: "developerReportNow"
                        iconName: "s_send"
                        label: root.reportNowBusy ? "Requesting..." : "Report"
                        enabled: !root.reportNowBusy
                        onClicked: {
                            root.reportNowBusy = true
                            root.statusText = "report.now: requesting..."
                            // 结果经 reportNowFinished(result) 回传，不在调用处读返回值。
                            hypervisorClient.requestReportNow()
                        }
                    }
                }
                SettingsRow {
                    showDivider: true
                    iconName: "s_activity"
                    title: "Health"
                    SettingsRowAction {
                        objectName: "developerRefreshHealth"
                        iconName: "s_refresh"
                        label: "Refresh"
                        onClicked: {
                            const r = hypervisorClient.refreshHealth()
                            if (!r.ok) root.statusText = "health failed: " + String(r.error || "")
                        }
                    }
                }
                // 出端批次 ACK：边 accept/reject 的累计计数
                // （health.outbox_mqtt.ack_accepted / ack_rejected）。
                // 计数是状态值，按规范 §三进 value；只读，重试节奏由 daemon 内部退避。
                SettingsRow {
                    showDivider: true
                    objectName: "developerAckCounts"
                    title: "Outbox ACK"
                    value: root.ackKnown
                           ? (root.ackAccepted + " accepted · " + root.ackRejected + " rejected")
                           : "waiting for health…"
                    valueColor: root.ackKnown && root.ackRejected === 0
                                ? Theme.foreground : Theme.warning
                }
            }

            // 健康建议：由本机 HyperVisor 根据最近 24 小时记录计算。
            // 组件 HypervisorAdviceView 已按「开发者页全英文」要求改成英文字面量。
            // 卡片自己第一行就是 "Health advice" + 状态值，外层不再重复一个分组标题。
            SettingsSection {
                Layout.fillWidth: true

                // 根是 Item（不自带宽度），在 Column 里 Layout 不起作用，必须显式给宽。
                HypervisorAdviceView {
                    width: parent ? parent.width : 0
                }
            }

            SettingsSection {
                Layout.fillWidth: true
                title: "Manual bridge pairing"
                iconName: "s_link"

                // 输入框独占一行：SettingsRow 的右侧槽只给一半宽，两个长 URL 级别的
                // 输入项必须整行铺开，否则触屏上没法核对 130 位公钥。
                Item {
                    width: parent.width
                    height: bridgeColumn.implicitHeight + Theme.gap * 2

                    ColumnLayout {
                        id: bridgeColumn
                        x: Theme.gap
                        y: Theme.gap
                        width: parent.width - Theme.gap * 2
                        spacing: Theme.gap / 2

                        CarField {
                            id: devBridgeId
                            Layout.fillWidth: true
                            plainHint: true
                            placeholderText: "Bridge ID"
                            text: root.bridgeId
                            onKeyboardRequested: root.keyboardRequested()
                            onTextChanged: root.bridgeId = text
                        }
                        CarField {
                            id: devBridgeKey
                            Layout.fillWidth: true
                            plainHint: true
                            placeholderText: "Public key (130 hex chars)"
                            text: root.bridgeKey
                            onKeyboardRequested: root.keyboardRequested()
                            onTextChanged: root.bridgeKey = text
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Theme.gap / 2
                            CarButton {
                                objectName: "developerPairBridge"
                                compact: true
                                text: "Pair"
                                accent: true
                                onClicked: root.pairBridge()
                            }
                            CarText {
                                Layout.fillWidth: true
                                text: root.pairMessage
                                color: Theme.warning
                                fontPixelSize: Theme.fontGroup
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                        }
                    }
                }
            }
        }
    }

    // ------------------------------------------------------------ 状态段
    // 11 个只读快照，全部默认折叠。

    Component {
        id: stateSection
        ColumnLayout {
            spacing: Theme.gap

            Repeater {
                // 只放静态元数据：text 不进 model，刷新时模型不重建。
                model: [
                    { key: "runtime", title: "Runtime state" },
                    { key: "session", title: "Session" },
                    { key: "connection", title: "Connection" },
                    { key: "sandbox", title: "Sandbox & worker" },
                    { key: "network", title: "Network" },
                    { key: "interfaces", title: "Interfaces" },
                    { key: "power", title: "Power" },
                    { key: "hotspot", title: "Hotspot" },
                    { key: "cache", title: "Storage & cache" },
                    { key: "policy", title: "Net policy / helper" },
                    { key: "health", title: "Hypervisor health" }
                ]
                delegate: dumpBlock
            }
        }
    }

    // ------------------------------------------------------------ 日志段
    Component {
        id: logsSection
        ColumnLayout {
            spacing: Theme.gap

            Repeater {
                model: [
                    { key: "logs", title: "System logs", logActions: true }
                ]
                delegate: dumpBlock
            }
        }
    }

    // ------------------------------------------------------------ 安全段

    Component {
        id: safetySection
        ColumnLayout {
            spacing: Theme.gap

            Repeater {
                model: [
                    { key: "security", title: "Security context" }
                ]
                delegate: dumpBlock
            }

            SettingsHint {
                iconName: "s_lock"
                text: "Public key is 130 hex chars"
            }
        }
    }


    // health 是异步回调：属性变化时把结果落到面板文本里。
    Connections {
        target: typeof hypervisorClient !== "undefined" ? hypervisorClient : null
        function onHealthChanged() {
            root.healthText = root.dump(hypervisorClient.health)
            root.applyHealth()
        }
    }
}
