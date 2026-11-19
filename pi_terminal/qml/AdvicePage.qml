import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 智能建议助手（route 16）：与「天气」「时间」同级的整页应用。
//
// 结构（与 WeatherTools 一致，作者要求风格统一）：
// - 一级：页头 + 双栏。左栏是助手身份与主行动，右栏是建议流。
// - 二级：页头齿轮 → RightSlidePage 从右滑入，内容全部是设置（AdviceSettings）。
//   功能（看建议、提建议）与设置（网络、推理超时、证书、磁盘）分成两层，
//   不在同一屏里混排。
//
// 边界：
// - 本文件只负责界面；建议数据来自 hypervisorClient，推理由宿主触发。
// - 断点与天气/时间页相同：760 * uiScale，不看高度。
// - 双栏时整页不滚动、右栏内部滚动；单栏时整页滚动，右栏按内容展开。
Item {
    id: root
    objectName: "adviceToolsPage"

    property bool active: false
    property real uiScale: 1
    // 文档 §4.5「未读建议」：未读数在 C++ 侧是 HypervisorClient::adviceUnreadCount，
    // 每次求值都构造 QSettings 并读盘（见 src/core/HypervisorClient.cpp），而本页有
    // 6 处绑定引用它，其中 3 处在同一个表达式里读两次——一次 adviceChanged 会构造
    // 十几次 QSettings。这里把求值点收敛成唯一一处，其余绑定改读本属性。
    // C++ 侧该属性 NOTIFY adviceChanged，advice 列表/忽略规则/标记已读都会触发它，
    // 所以本属性随信号自动刷新，不需要另外的轮询。
    property int unreadCount: hypervisorClient.adviceUnreadCount
    // 复用宿主已有的 FloatingKeyboard：这里只负责「请宿主打开键盘」。
    signal keyboardRequested()
    // 子页面不能直接调 Main.qml 的 notify()（不是 context property）。
    signal notifyRequested(string title, string message, bool important)

    // 页面设置：从右上角齿轮滑入，盖住内容区，齿轮变返回（与天气页一致）。
    property bool settingsOpen: false
    function openSettings() {
        settingsSection = -1
        settingsOpen = true
    }
    function closeSettings() {
        settingsOpen = false
        settingsSection = -1
    }
    // 二级页里选中的分类；-1 = 停在分类列表，>=0 = 打开三级详情。
    property int settingsSection: -1
    // 建议历史（§4.5）：daemon 的 advice.history，与当前建议流分开显示。
    property bool historyOpen: false
    // 彩蛋：连点二级页标题 5 次，露出「hyper pastel v1.0」身份与图案开关。
    property int pastelTapCount: 0
    property double pastelTapStarted: 0
    function tapPastelEggTitle() {
        const now = Date.now()
        if (now - pastelTapStarted > 1800) pastelTapCount = 0
        pastelTapStarted = now
        if (++pastelTapCount >= 5) {
            pastelTapCount = 0
            hypervisorClient.pastelEggUnlocked = !hypervisorClient.pastelEggUnlocked
            notifyRequested(I18n.t("智能建议助手"),
                            hypervisorClient.pastelEggUnlocked
                                ? I18n.t("已切换到 hyper pastel v1.0")
                                : I18n.t("已切回 hyper 智能助手"),
                            false)
        }
    }
    function openHistory() {
        historyOpen = true
        const result = hypervisorClient.requestAdviceHistory()
        if (!result.ok)
            root.notifyRequested(I18n.t("无法读取历史"), result.error || I18n.t("不可用"), true)
    }
    // 与 AdviceSettings.cards 的顺序一一对应（只用来做三级页标题）。
    readonly property var settingsCardTitles: [
        I18n.t("运行状态"), I18n.t("本地 AI"), I18n.t("网络与接入"), I18n.t("来源说明")
    ]
    // 切走/最小化时立即收起设置层，避免下次回来还停在上一个菜单。
    onActiveChanged: if (!active) {
        settingsOpen = false
        historyOpen = false
        if (settingsLayer) settingsLayer.hideImmediately()
        if (historyLayer) historyLayer.hideImmediately()
    }

    readonly property bool twoPane: width >= 760 * uiScale
    // 左栏下限跟着可用宽度走，避免窄页把右栏挤没（与时间页相同的取值方式）。
    readonly property real leftPaneWidth: Math.max(240 * uiScale, Math.min(460, width * 0.42))

    // ------------------------------------------------------ 建议分组
    // 口径沿用旧页：按模块分组；组间按组内最高 risk，组内按时间。
    property int pageSize: 20
    property int visibleCount: 20
    // ------------------------------------------------------ 左侧模块汇总
    property int selectedModuleId: 0
    property int selectedHistoryModuleId: 0
    readonly property var moduleEntries: {
        const seen = ({})
        const out = []
        function add(id, name, connected) {
            if (!id) return
            if (seen[id]) {
                if (name && !seen[id].name) seen[id].name = name
                if (connected) seen[id].connected = true
                return
            }
            const entry = { moduleId: id, name: name || "", connected: connected }
            seen[id] = entry
            out.push(entry)
        }
        if (typeof connectionManager !== "undefined" && connectionManager) {
            const cards = connectionManager.cards || []
            for (let i = 0; i < cards.length; ++i) {
                const card = cards[i]
                add(card.moduleId || card.id || 0,
                    card.title || card.instance || "", true)
            }
        }
        for (let i = 0; i < root.groups.length; ++i)
            add(root.groups[i].moduleId, "", false)
        out.sort(function(a, b) { return a.moduleId - b.moduleId })
        return out
    }
    function moduleLabel(entry) {
        if (!entry) return ""
        if (entry.name) return entry.name
        return entry.moduleId > 0 ? I18n.t("模块 %1").arg(entry.moduleId) : I18n.t("未知模块")
    }
    function adviceCountFor(moduleId) {
        for (let i = 0; i < root.groups.length; ++i)
            if (root.groups[i].moduleId === moduleId) return root.groups[i].rows.length
        return 0
    }
    readonly property var visibleGroups: {
        if (root.selectedModuleId === 0) return root.groups
        const out = []
        for (let i = 0; i < root.groups.length; ++i)
            if (root.groups[i].moduleId === root.selectedModuleId) out.push(root.groups[i])
        return out
    }
    readonly property var historyModules: {
        const seen = ({})
        const out = []
        const rows = hypervisorClient.adviceHistory || []
        for (let i = 0; i < rows.length; ++i) {
            const id = rows[i].module_id || 0
            if (seen[id]) { seen[id] += 1; continue }
            seen[id] = 1
            out.push({ moduleId: id, count: 0 })
        }
        for (let i = 0; i < out.length; ++i) out[i].count = seen[out[i].moduleId]
        out.sort(function(a, b) { return a.moduleId - b.moduleId })
        return out
    }
    readonly property var filteredHistory: {
        const rows = hypervisorClient.adviceHistory || []
        if (root.selectedHistoryModuleId === 0) return rows
        const out = []
        for (let i = 0; i < rows.length; ++i)
            if ((rows[i].module_id || 0) === root.selectedHistoryModuleId) out.push(rows[i])
        return out
    }

    readonly property var groups: {
        const order = { alert: 3, watch: 2, info: 1 }
        const byModule = {}
        const rows = (hypervisorClient.advice || []).slice(0, root.visibleCount)
        for (let i = 0; i < rows.length; ++i) {
            const row = rows[i]
            const moduleId = row.module_id || 0
            if (hypervisorClient.adviceIgnored(moduleId, row.ruleId || "", row.risk)) continue
            if (!byModule[moduleId]) byModule[moduleId] = { moduleId: moduleId, rows: [], top: 0 }
            byModule[moduleId].rows.push(row)
            byModule[moduleId].top = Math.max(byModule[moduleId].top, order[row.risk] || 0)
        }
        const list = []
        for (const key in byModule) {
            const group = byModule[key]
            group.rows.sort(function(a, b) { return (b.generated_at || 0) - (a.generated_at || 0) })
            list.push(group)
        }
        list.sort(function(a, b) {
            if (a.top !== b.top) return b.top - a.top
            return (b.rows[0].generated_at || 0) - (a.rows[0].generated_at || 0)
        })
        return list
    }
    readonly property int visibleAdviceCount: {
        let total = 0
        for (let i = 0; i < root.visibleGroups.length; ++i)
            total += root.visibleGroups[i].rows.length
        return total
    }

    // ------------------------------------------------------ 视图分段
    // v2.3 §2.2/§4.6：端侧只展示个人（user-side）与夜间（本地推理）两类建议；
    // server-side 的集体建议只上行给边，端上不做回显。
    // 切换只换右栏内容；页头、左栏（助手身份与模块汇总）保持不动，避免整页重排。
    property int viewSection: 0
    readonly property var viewSectionLabels: [I18n.t("个人"), I18n.t("夜间")]
    // 分段高度收在 44dp：1024×600 上页头已经很占地方，胶囊不能照搬 CreditsPage 的 56。
    readonly property real viewSegmentHeight: 44 * Theme.scaleFactor
    function selectViewSection(index) {
        if (index === root.viewSection) return
        root.viewSection = index
    }
    // 夜间是扁平列表：统一成卡片模型，sourceLabel 决定卡片右下角的来源文案。
    readonly property var nightRows: {
        const rows = hypervisorClient.nightAdvice || []
        const out = []
        for (let i = 0; i < rows.length; ++i) {
            const row = rows[i]
            out.push({ text: row.text || "", risk: row.risk || "info",
                       confidence: row.confidence || 0,
                       generated_at: row.generated_at || 0,
                       riskText: row.risk === "alert" ? I18n.t("高风险")
                               : row.risk === "watch" ? I18n.t("关注") : I18n.t("提示"),
                       sourceLabel: I18n.t("夜里自动生成") })
        }
        return out
    }
    readonly property int sectionItemCount:
        root.viewSection === 1 ? root.nightRows.length
        : root.visibleAdviceCount
    // 方案 §5.2：边链路状态在界面上要看得见（原来只有调试面板里才有）。
    readonly property string edgeStatusLabel: {
        if (typeof hypervisorClient === "undefined") return ""
        const health = hypervisorClient.health || {}
        const mqtt = health.outbox_mqtt || {}
        if (!mqtt.configured) return I18n.t("云端：未启用")
        if (!mqtt.ready) return I18n.t("云端：未连接")
        const pending = health.analytics ? Number(health.analytics.outbox_pending || 0) : 0
        if (pending > 0) return I18n.t("云端：已连接 · %1 条待发送").arg(pending)
        return I18n.t("云端：已连接")
    }
    // 方案 §4.5：payload 的 source=local|api 才是权威来源；origin=rule|model 只是
    // 本地产出方式。之前把 origin 放在前面判断，导致云端结果也显示「本地模型」。
    // （origin=llm 从未由 daemon 产生，那个分支已删除。）
    // 这个值会被拼进「建议来自 %1」，所以必须是名词短语（系统判断 / 本地 AI / 云端）。
    // 原来写「按标准判断」，拼出来是「建议来自按标准判断」——语病。
    readonly property string originLabel: hypervisorClient.adviceSource === "api" ? I18n.t("云端")
                                        : hypervisorClient.adviceOrigin === "model" ? I18n.t("本地 AI")
                                        : I18n.t("系统判断")
    readonly property string connectionLabel: {
        if (typeof hypervisorClient === "undefined") return I18n.t("建议服务还没就绪")
        const state = hypervisorClient.connected ? hypervisorClient.status : "offline"
        if (state === "ready") return I18n.t("在线 · 建议来自%1").arg(root.originLabel)
        if (state === "refreshing") return I18n.t("正在刷新建议…")
        if (state === "not_ready") return I18n.t("已连接，等待会话")
        if (state === "waiting_login") return I18n.t("还没解锁")
        if (state === "error") return I18n.t("暂时用不了：%1").arg(root.errorText(hypervisorClient.lastError))
        return I18n.t("连接中…")
    }

    // 空态必须区分「建议服务不可用」与「确实没有数据」。
    // 原来三处空态都直接说「没有建议」，把断链/未安装/未登录伪装成正常，
    // 用户会以为规则没命中而反复点「提建议」。
    readonly property string serviceUnavailableHint: {
        if (typeof hypervisorClient === "undefined") return I18n.t("建议服务还没就绪")
        const state = hypervisorClient.connected ? hypervisorClient.status : "offline"
        // 正常态与「规则跑过但没命中」都返回空串，交给调用方显示自己的空态文案。
        if (state === "ready" || state === "refreshing" || state === "no_advice") return ""
        if (state === "waiting_login") return I18n.t("解锁后显示你的建议")
        if (state === "not_ready") return I18n.t("正在准备…")
        if (state === "unavailable") return I18n.t("这台设备没有建议功能")
        if (state === "error") return I18n.t("暂时用不了：%1").arg(hypervisorClient.lastError || "?")
        return I18n.t("正在连接…")
    }

    // 后端/传输层给的错误是英文码或英文句子（"not connected" / NO_SESSION / BUSY…），
    // 直接拼在界面上等于没翻译。这里统一转成一句中文；认不出来的原样返回，方便排查。
    function errorText(code) {
        const text = String(code || "")
        const table = {
            "not connected": I18n.t("后台服务没响应"),
            "Not connected": I18n.t("后台服务没响应"),
            "HyperVisor not connected": I18n.t("后台服务没响应"),
            "NO_SESSION": I18n.t("需要先登录"),
            "SESSION_EXPIRED": I18n.t("登录已过期，请重新登录"),
            "TIMEOUT": I18n.t("等太久了，已放弃"),
            "BUSY": I18n.t("正在处理上一条，稍后再试"),
            "NOT_READY": I18n.t("还没准备好，稍等"),
            "NO_ADVICE": I18n.t("这次没有需要提醒的"),
            "STORAGE_UNAVAILABLE": I18n.t("本地存储不可用"),
            "INVALID_ARGUMENT": I18n.t("请求参数不对"),
            "INTERNAL": I18n.t("内部出错"),
            "refreshing": I18n.t("正在更新…")
        }
        return table[text] !== undefined ? table[text] : text
    }

    // refresh 失败时后端只给错误码（NOT_READY/BUSY/...），直接显示等于没说。
    function refreshErrorText(code) {
        const table = {
            "NOT_READY": I18n.t("还没连上，稍等一下再试"),
            "BUSY": I18n.t("正在处理上一条，稍后再点"),
            "STORAGE_UNAVAILABLE": I18n.t("本地存储不可用"),
            "NO_SESSION": I18n.t("需要先登录"),
            "TIMEOUT": I18n.t("等太久了，已放弃")
        }
        return table[code] !== undefined ? table[code] : code
    }

    function riskLabel(risk) {
        return risk === "alert" ? I18n.t("高风险")
             : risk === "watch" ? I18n.t("关注") : I18n.t("提示")
    }
    // 只有用户主动点「提建议」触发的推理结束才给通知；
    // 登录/重连导致的 localInference 归零不算（之前会误弹「推理完成」）。
    property bool adviceRequestedByUser: false
    // 徽章是否可见 = 彩蛋已解锁（存在 pastel 身份）且用户没关掉图案。
    readonly property bool pastelIdentityVisible:
        hypervisorClient.pastelEggUnlocked && hypervisorClient.showPastelLogo
    // 上一次「用户主动请求」成功后拿到的建议签名。用来区分「有新建议」和
    // 「daemon 返回了和上次一模一样的几条」——后者内容没有任何变化，不给提示
    // 的话用户只会觉得按钮坏了（第二次点击确实什么都看不到）。
    property string lastAdviceSignature: ""
    function adviceSignature() {
        const rows = hypervisorClient.advice || []
        const parts = []
        for (let i = 0; i < rows.length; ++i)
            parts.push((rows[i].ruleId || "") + ":" + (rows[i].text || ""))
        return parts.join("|")
    }
    function requestAdvice() {
        const result = hypervisorClient.requestLocalAdvice()
        console.log("ADVICE_CLICK ok=" + result.ok + " err=" + (result.error || ""))
        if (!result.ok) {
            // 正在推理时重复点击：不能把「推理中」弹窗改写成 info——mode 一变
            // 转圈就消失，用户会以为这次已经出结果/失败了。此时静默忽略，
            // 让第一次请求的进度自己走完。
            if (result.error === "busy" && localInferencePopup.visible
                    && localInferencePopup.mode === "generating") {
                console.log("ADVICE_CLICK ignored: inference already running")
                return
            }
            // 其余情况（没在推理）：直接给一个需要确认的提示弹窗。
            const text = result.error === "no_data"
                ? I18n.t("现在还没有数据，等设备有数据后再试")
                : result.error === "connecting"
                  ? I18n.t("正在建立会话，请稍候再试")
                  : result.error === "busy"
                    ? I18n.t("上一次还没处理完，请稍候")
                    : (result.error || I18n.t("不可用"))
            localInferencePopup.show("info", text)
            return
        }
        adviceRequestedByUser = true
        // 不在这里开弹窗：等 daemon 确认受理（adviceGenerationStarted）再开，
        // 否则 NO_ADVICE 这种即时拒绝会让弹窗一闪而过。
    }

    // ------------------------------------------------------ 一级内容
    // 与天气页同一套保护：页面被隐藏时宽度可能是 0，直接在零宽上摆 ColumnLayout
    // 会让 Qt 的布局在两轮收敛里算出负宽度并报 polish loop。所以内容放进 Loader，
    // 只有「真的激活」或「已经有可用宽度」时才实例化。
    Flickable {
        id: flick
        anchors.fill: parent
        anchors.margins: Theme.gap
        clip: true
        contentWidth: width
        // 双栏时 Loader 撑满视口（不滚动），单栏时按内容高度滚动。
        contentHeight: contentLoader.height
        boundsBehavior: Flickable.StopAtBounds

        Loader {
            id: contentLoader

            width: Math.max(0, flick.width)
            // 双栏给视口高：左右栏都 fillHeight，各自内部用 Flickable 滚动，
            // 这样内容再长也不会溢出到卡片外。单栏仍按内容高整页滚动。
            height: root.twoPane ? Math.max(0, flick.height) : implicitHeight
            // 只用宽度判定，不用 active：--window-size 的首帧 active 已经是 true，
            // 但 width 还是 0，此时实例化 ColumnLayout 会算出 0 宽并报 polish loop。
            active: root.width >= 240
            sourceComponent: Component {
        ColumnLayout {
            id: layout
            width: Math.max(0, contentLoader.width)
            height: contentLoader.height
            spacing: Theme.gap

            // ------------------------------------------------ 页头
            RowLayout {
                id: headerRow
                Layout.fillWidth: true
                spacing: Theme.gap / 2

                ColumnLayout {
                    Layout.fillWidth: false
                    Layout.maximumWidth: Math.max(160 * root.uiScale, root.width * 0.42)
                    spacing: 0
                    // 窗口标题栏已经写着应用名，页头再重复一遍只是噪音。
                    // 这里放会变的信息：未读摘要做标题，连接状态做副标题。
                    CarText {
                        objectName: "advicePageTitle"
                        Layout.fillWidth: true
                        heading: true
                        maximumLineCount: 1
                        elide: Text.ElideRight
                        text: root.unreadCount > 0
                              ? I18n.t("%1 条未读建议").arg(root.unreadCount)
                              : I18n.t("暂无未读建议")
                    }
                    CarText {
                        objectName: "advicePageSubtitle"
                        Layout.fillWidth: true
                        subdued: true
                        maximumLineCount: 1
                        elide: Text.ElideRight
                        text: root.connectionLabel + (root.edgeStatusLabel.length > 0
                                                     ? " · " + root.edgeStatusLabel : "")
                    }
                }
                Item { Layout.fillWidth: true }

                CarButton {
                    objectName: "advicePageRequest"
                    text: hypervisorClient.localInference ? I18n.t("处理中…") : I18n.t("提建议")
                    accent: true
                    enabled: !hypervisorClient.localInference && hypervisorClient.connected
                    onClicked: root.requestAdvice()
                }
                IconButton {
                    objectName: "advicePageHistory"
                    iconName: "history"
                    label: I18n.t("历史建议")
                    visible: hypervisorClient.connected && !root.settingsOpen
                    onClicked: root.openHistory()
                }
                // 页面设置入口：最右，与高频操作之间留一格，避免误触。
                Item { Layout.preferredWidth: Theme.gap / 2 }
                IconButton {
                    objectName: "advicePageSettingsGear"
                    iconName: root.settingsOpen ? "arrow_back" : "settings"
                    label: root.settingsOpen ? I18n.t("返回") : I18n.t("设置")
                    onClicked: root.settingsOpen ? root.closeSettings() : root.openSettings()
                }
            }

            // ------------------------------------------------ 视图分段
            // 样式复用 CreditsPage 的胶囊分段（底槽 + 等宽分段 + 选中色块淡入），
            // 只按本页密度收窄高度。放在页头下一行：1024×600 上比塞进页头更稳，
            // 切段时页头/左栏都不动，只换右栏内容。
            Rectangle {
                id: adviceSegmented
                objectName: "adviceViewSegmented"
                Layout.preferredWidth: Math.min(360 * root.uiScale,
                                                Math.max(200 * root.uiScale, root.width * 0.4))
                Layout.preferredHeight: root.viewSegmentHeight
                radius: height / 2
                color: Theme.surfaceContainer
                border.width: 1
                border.color: Theme.outlineVariant

                Row {
                    anchors.fill: parent
                    anchors.margins: 4 * Theme.scaleFactor
                    spacing: 4 * Theme.scaleFactor

                    Repeater {
                        model: root.viewSectionLabels
                        delegate: Rectangle {
                            id: adviceSectionChip
                            required property string modelData
                            required property int index
                            width: (adviceSegmented.width - 16 * Theme.scaleFactor) / 2
                            height: parent.height
                            radius: height / 2
                            color: root.viewSection === adviceSectionChip.index
                                   ? Theme.pastel : "transparent"
                            Behavior on color {
                                ColorAnimation { duration: 160; easing.type: Easing.OutCubic }
                            }
                            CarText {
                                anchors.centerIn: parent
                                text: adviceSectionChip.modelData
                                fontPixelSize: Theme.fontLabel
                                color: root.viewSection === adviceSectionChip.index
                                       ? Theme.textOn(Theme.pastel) : Theme.outline
                            }
                            MouseArea {
                                anchors.fill: parent
                                onClicked: root.selectViewSection(adviceSectionChip.index)
                            }
                        }
                    }
                }
            }

            // ------------------------------------------------ 双栏
            GridLayout {
                id: panes
                Layout.fillWidth: true
                // 双栏时给明确高度（视口减页头），刻意不用 fillHeight：
                // fillHeight 会让本行高度依赖 ColumnLayout 的剩余空间分配，
                // 而 ColumnLayout 的 implicitHeight 又依赖本行，形成收敛循环。
                Layout.preferredHeight: root.twoPane
                                       ? Math.max(0, flick.height - headerRow.implicitHeight
                                                     - root.viewSegmentHeight - Theme.gap * 2)
                                       : -1
                // 底部留一格：卡片圆角不能贴着页面边缘被裁掉。
                Layout.bottomMargin: Theme.gap
                columns: root.twoPane ? 2 : 1
                columnSpacing: Theme.gap
                rowSpacing: Theme.gap

                // ---------------- 左栏：助手身份与主行动
                // 不用 SettingsGroup：它内部是 Column，而子项用的是 ColumnLayout 的
                // Layout 属性（在 Column 里不生效），implicitHeight 会算成一个极小值
                // （实测 24）。于是 GridLayout 认为这一栏只有 24 高，任何「按内容变高」
                // 的写法都失效。这里换成自管高度的 Rectangle，内部用一个真正的
                // ColumnLayout，implicitHeight 才准确。
                Rectangle {
                    objectName: "adviceAssistantPane"
                    Layout.fillWidth: !root.twoPane
                    Layout.preferredWidth: root.twoPane ? root.leftPaneWidth : -1
                    // 照历史页那套：双栏时高度由行高给定，内部 Flickable 铺满并滚动。
                    // 不再靠 implicitHeight 自算——那条路在这个页面里反复被外层
                    // 的固定行高吃掉，列表会画到卡片外面。
                    Layout.fillHeight: root.twoPane
                    Layout.alignment: Qt.AlignTop
                    radius: Theme.shapeLarge
                    color: Theme.surface
                    border.color: Theme.outlineVariant
                    border.width: 1
                    // 单栏（上下堆叠）时没有行高可用，退回内容高度。
                    implicitHeight: root.twoPane ? 0 : assistantInner.implicitHeight + Theme.gap * 2

                    Flickable {
                        id: assistantScroll
                        anchors.fill: parent
                        anchors.margins: Theme.gap
                        clip: true
                        contentWidth: width
                        contentHeight: assistantInner.implicitHeight
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                    ColumnLayout {
                        id: assistantInner
                        width: parent.width
                        // 行距压到 gap/4：卡片高度只有约 213dp，头像放大后要给它腾地方。
                        spacing: Theme.gap / 4

                        // 徽章靠左占左半，产品名在右半同一行；下面几行状态照原样。
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Theme.gap

                            Image {
                                objectName: "adviceAssistantBadge"
                                // 未解锁彩蛋时不存在「pastel」这个身份，图案也不该出现。
                                visible: root.pastelIdentityVisible
                                // 左半区域里居中；尺寸受左栏高度约束——目标屏上卡片只有
                                // 约 213dp，再大就会把下面三行顶出卡片。
                                Layout.alignment: Qt.AlignVCenter | Qt.AlignHCenter
                                // 放大到 96：徽章仍在文字左侧。
                                Layout.preferredWidth: Math.min(96 * root.uiScale,
                                                                 (root.leftPaneWidth - Theme.gap * 3) / 2.4)
                                Layout.preferredHeight: Layout.preferredWidth
                                source: "qrc:/pastel/pastel-head.svg"
                                sourceSize.width: Layout.preferredWidth * 3
                                sourceSize.height: Layout.preferredHeight * 3
                                fillMode: Image.PreserveAspectFit
                                smooth: true
                                mipmap: false
                            }

                            // 产品名 + 一行小的中文名：卡片高度紧张，两行都靠
                            // 字号层级区分，不再加分隔线。
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 0

                                CarText {
                                    objectName: "adviceAssistantName"
                                    Layout.fillWidth: true
                                    fontPixelSize: Theme.fontStrong
                                    wrapMode: Text.Wrap
                                    // 徽章在左，文字靠右；徽章关掉后整行只剩文字，
                                    // 动态改回居中，否则会贴在左边缘显得空。
                                    horizontalAlignment: root.pastelIdentityVisible
                                                         ? Text.AlignRight : Text.AlignHCenter
                                    text: hypervisorClient.pastelEggUnlocked
                                          ? "hyper pastel v1.0"
                                          : I18n.t("hyper 智能助手")
                                }
                                CarText {
                                    objectName: "adviceAssistantSubtitle"
                                    Layout.fillWidth: true
                                    fontPixelSize: Theme.fontNote
                                    subdued: true
                                    wrapMode: Text.Wrap
                                    horizontalAlignment: root.pastelIdentityVisible
                                                         ? Text.AlignRight : Text.AlignHCenter
                                    text: I18n.t("智能建议助手")
                                }
                            }
                        }
                        // 状态 · 来源 · 置信度 合成一行。原来占两行，左栏总共只有
                        // 约 250dp，省下来的这一行直接给了下面的模块列表。
                        CarText {
                            objectName: "adviceAssistantState"
                            Layout.fillWidth: true
                            // 与上面两行保持一致：有徽章靠右，无徽章居中。
                            horizontalAlignment: root.pastelIdentityVisible
                                                 ? Text.AlignRight : Text.AlignHCenter
                            subdued: true
                            wrapMode: Text.Wrap
                            text: {
                                const first = (hypervisorClient.advice || [])[0]
                                // 「置信度」换成「把握」，但状态本身要保留：没有建议时
                                // 明确写「暂无」，而不是把这半句删掉（那会让人不知道
                                // 这块本来该显示什么）。
                                if (!first || first.confidence === undefined)
                                    return root.connectionLabel + " · 把握 暂无数据"
                                const pct = Math.round((first.confidence || 0) * 100)
                                return root.connectionLabel + " · 把握 " + pct + "%"
                            }
                        }
                        // 未读：点一下即标记已读（接 HypervisorClient::markAdviceRead）。
                        // 之前只显示数字没有写入点，未读永远不清零。
                        Item {
                            Layout.fillWidth: true
                            // 没有未读就不占这一行：左栏纵向空间得优先留给模块列表。
                            visible: root.unreadCount > 0
                            implicitHeight: unreadText.implicitHeight
                            CarText {
                                id: unreadText
                                anchors.fill: parent
                                horizontalAlignment: Text.AlignHCenter
                                color: unreadMouse.containsMouse && root.unreadCount > 0
                                       ? Theme.foreground
                                       : (root.unreadCount > 0 ? Theme.pastel : Theme.disabledText)
                                text: root.unreadCount > 0
                                      ? I18n.t("%1 条未读 · 点此标记已读").arg(root.unreadCount)
                                      : I18n.t("没有未读建议")
                            }
                            MouseArea {
                                id: unreadMouse
                                objectName: "adviceAssistantUnreadTap"
                                anchors.fill: parent
                                hoverEnabled: true
                                enabled: root.unreadCount > 0
                                onClicked: hypervisorClient.markAdviceRead()
                            }
                        }

                        // ---------------- 模块汇总（左选右看）
                        Rectangle {
                            Layout.fillWidth: true
                            Layout.topMargin: Theme.gap / 2
                            implicitHeight: 1
                            color: Theme.outlineVariant
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Theme.gap / 2
                            CarText {
                                Layout.fillWidth: true
                                fontPixelSize: Theme.fontLabel
                                text: I18n.t("模块")
                            }
                            CarText {
                                fontPixelSize: Theme.fontNote
                                subdued: true
                                text: I18n.t("%1 个").arg(root.moduleEntries.length)
                            }
                        }
                        // 直接排布：外层 assistantScroll 已经负责滚动，
                        // 这里再套一层 Flickable 只会让高度更难算。
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2 * Theme.scaleFactor

                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: Theme.hit * 0.75
                                radius: Theme.shapeSmall
                                color: root.selectedModuleId === 0
                                       ? Theme.surfaceContainerHigh : "transparent"
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: Theme.gap / 2
                                    anchors.rightMargin: Theme.gap / 2
                                    spacing: Theme.gap / 2
                                    CarText {
                                        Layout.fillWidth: true
                                        elide: Text.ElideRight
                                        text: I18n.t("全部模块")
                                    }
                                    CarText {
                                        fontPixelSize: Theme.fontNote
                                        subdued: true
                                        text: (hypervisorClient.advice || []).length
                                    }
                                }
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: root.selectedModuleId = 0
                                }
                            }

                            Repeater {
                                model: root.moduleEntries
                                delegate: Rectangle {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    implicitHeight: Theme.hit * 0.75
                                    radius: Theme.shapeSmall
                                    color: root.selectedModuleId === modelData.moduleId
                                           ? Theme.surfaceContainerHigh : "transparent"
                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.leftMargin: Theme.gap / 2
                                        anchors.rightMargin: Theme.gap / 2
                                        spacing: Theme.gap / 2
                                        Rectangle {
                                            Layout.preferredWidth: 8 * root.uiScale
                                            Layout.preferredHeight: 8 * root.uiScale
                                            radius: width / 2
                                            color: modelData.connected
                                                   ? Theme.pastel : Theme.disabledText
                                        }
                                        CarText {
                                            Layout.fillWidth: true
                                            elide: Text.ElideRight
                                            text: root.moduleLabel(modelData)
                                        }
                                        CarText {
                                            fontPixelSize: Theme.fontNote
                                            subdued: true
                                            text: root.adviceCountFor(modelData.moduleId)
                                        }
                                    }
                                    MouseArea {
                                        anchors.fill: parent
                                        onClicked: {
                                            root.selectedModuleId = modelData.moduleId
                                            if (modelData.moduleId > 0)
                                                // refresh 返回 false 时给出原因：
                                                // NOT_READY / BUSY / STORAGE_UNAVAILABLE
                                                // 原来直接把返回值丢掉，点了没反应像是卡死。
                                                if (!hypervisorClient.refresh(modelData.moduleId)) {
                                                    root.notifyRequested(
                                                        I18n.t("刷新失败"),
                                                        I18n.t("原因：%1").arg(root.refreshErrorText(hypervisorClient.lastRefreshError())),
                                                        false)
                                                }
                                        }
                                    }
                                }
                            }
                        }
                    }
                    }
                }

                // ---------------- 右栏：建议流
                Rectangle {
                    objectName: "adviceListPane"
                    Layout.fillWidth: true
                    Layout.fillHeight: root.twoPane
                    // 单栏时按内容展开，交给整页滚动。
                    Layout.preferredHeight: root.twoPane
                                            ? -1
                                            : (adviceScroll.contentHeight + Theme.gap * 2
                                               + Theme.gap * 2)
                    radius: Theme.shapeLarge
                    color: Theme.surface
                    border.color: Theme.outlineVariant
                    border.width: 1

                    Flickable {
                        id: adviceScroll
                        anchors.fill: parent
                        anchors.margins: Theme.gap
                        clip: true
                        contentWidth: width
                        contentHeight: adviceColumn.implicitHeight
                        // 单栏时手势让给整页滚动，避免两层抢同一个滑动。
                        interactive: root.twoPane
                        boundsBehavior: Flickable.StopAtBounds

                        ColumnLayout {
                            id: adviceColumn
                            width: adviceScroll.width
                            spacing: Theme.gap / 2

                            // 三段共用一个标题行：切段只换标题与计数，不重排整页。
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Theme.gap / 2
                                CarText {
                                    objectName: "adviceSectionTitle"
                                    Layout.fillWidth: true
                                    fontPixelSize: Theme.fontLabel
                                    text: root.viewSection === 1 ? I18n.t("夜间建议")
                                        : I18n.t("建议")
                                }
                                CarText {
                                    Layout.fillWidth: false
                                    fontPixelSize: Theme.fontNote
                                    subdued: true
                                    text: I18n.t("%1 条").arg(root.sectionItemCount)
                                }
                            }

                            // ---------------- 个人：按模块分组的建议流（原有行为）
                            ColumnLayout {
                                objectName: "adviceSectionPersonal"
                                visible: root.viewSection === 0
                                Layout.fillWidth: true
                                spacing: adviceColumn.spacing

                                Repeater {
                                    model: root.visibleGroups
                                    delegate: ColumnLayout {
                                        required property var modelData
                                        Layout.fillWidth: true
                                        spacing: 4 * Theme.scaleFactor

                                        CarText {
                                            Layout.fillWidth: true
                                            fontPixelSize: Theme.fontLabel
                                            color: Theme.pastelSoft
                                            text: I18n.t("模块 %1").arg(modelData.moduleId)
                                        }

                                        Repeater {
                                            model: modelData.rows
                                            delegate: Rectangle {
                                                required property var modelData
                                                Layout.fillWidth: true
                                                implicitHeight: adviceBody.implicitHeight + Theme.gap
                                                radius: Theme.shapeMedium
                                                // 风险色沿用旧页的同一组，不引入新色。
                                                color: modelData.risk === "alert" ? "#3a1a1a"
                                                     : modelData.risk === "watch" ? "#3a2f1a"
                                                     : Theme.surfaceContainer
                                                Column {
                                                    id: adviceBody
                                                    x: Theme.gap / 2
                                                    y: Theme.gap / 2
                                                    width: parent.width - Theme.gap
                                                    spacing: 2 * Theme.scaleFactor
                                                    CarText {
                                                        width: parent.width
                                                        wrapMode: Text.Wrap
                                                        text: modelData.text
                                                    }
                                                    RowLayout {
                                                        width: parent.width
                                                        spacing: Theme.gap / 2
                                                        CarText {
                                                            color: modelData.risk === "alert"
                                                                   ? Theme.warning : Theme.pastelSoft
                                                            // 裸百分比没有主语，「关注 · 72%」读不出 72% 指什么。
                                                            // 补上「把握」二字，和左栏保持一致。
                                                            text: root.riskLabel(modelData.risk) + " · 把握 "
                                                                  + Math.round((modelData.confidence || 0) * 100) + "%"
                                                        }
                                                        CarText {
                                                            subdued: true
                                                            // ruleId 的 llm. 前缀 daemon 从不产生（死分支），删掉；
                                                            // 「模型 / 规则」也换成人话。
                                                            text: (modelData.ruleId || "").indexOf("model.") === 0
                                                                  ? I18n.t("AI 写的")
                                                                  : I18n.t("按标准判断")
                                                        }
                                                        Item { Layout.fillWidth: true }
                                                        CarButton {
                                                            text: I18n.t("忽略")
                                                            onClicked: hypervisorClient.ignoreAdvice(
                                                                modelData.module_id || 0,
                                                                modelData.ruleId || "", modelData.risk)
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }

                                // 空状态是邀请，不是空白：说清下一步做什么。
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    Layout.topMargin: Theme.gap
                                    spacing: Theme.gap / 2
                                    visible: root.visibleGroups.length === 0
                                    Image {
                                        visible: root.pastelIdentityVisible
                                        Layout.alignment: Qt.AlignHCenter
                                        Layout.preferredWidth: 72 * root.uiScale
                                        Layout.preferredHeight: 72 * root.uiScale
                                        source: "qrc:/pastel/pastel-head.svg"
                                        sourceSize.width: Layout.preferredWidth * 3
                                        sourceSize.height: Layout.preferredHeight * 3
                                        fillMode: Image.PreserveAspectFit
                                        opacity: 0.7
                                        smooth: true
                                    }
                                    CarText {
                                        Layout.fillWidth: true
                                        horizontalAlignment: Text.AlignHCenter
                                        fontPixelSize: Theme.fontLabel
                                        text: root.serviceUnavailableHint || I18n.t("暂时没有建议")
                                    }
                                    CarText {
                                        Layout.fillWidth: true
                                        horizontalAlignment: Text.AlignHCenter
                                        subdued: true
                                        wrapMode: Text.Wrap
                                        text: root.serviceUnavailableHint
                                              ? (root.serviceUnavailableHint.length > 0
                                                  && typeof hypervisorClient !== "undefined"
                                                  && hypervisorClient.status === "waiting_login"
                                                  ? I18n.t("这些提醒跟你的账户走，不会显示给别人。解锁后就会出来。")
                                                  : I18n.t("连上之后会自动更新，不用手动刷新。"))
                                              : I18n.t("设备有数据时会自动检查。想马上看到结果，点「提建议」。")
                                    }
                                }

                                CarButton {
                                    Layout.fillWidth: true
                                    visible: (hypervisorClient.advice || []).length > root.visibleCount
                                    text: I18n.t("加载更多")
                                    onClicked: root.visibleCount += root.pageSize
                                }
                            }
                            // ---------------- 夜间：静默时段自动产生的建议
                            ColumnLayout {
                                objectName: "adviceSectionNight"
                                visible: root.viewSection === 1
                                Layout.fillWidth: true
                                spacing: adviceColumn.spacing

                                CarText {
                                    objectName: "adviceNightHint"
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    fontPixelSize: Theme.fontNote
                                    subdued: true
                                    text: I18n.t("夜里自动检查一次，不会在半夜出声。")
                                }

                                Repeater {
                                    model: root.nightRows
                                    delegate: flatAdviceCard
                                }

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    Layout.topMargin: Theme.gap
                                    spacing: Theme.gap / 2
                                    visible: root.nightRows.length === 0
                                    CarText {
                                        Layout.fillWidth: true
                                        horizontalAlignment: Text.AlignHCenter
                                        fontPixelSize: Theme.fontLabel
                                        text: root.serviceUnavailableHint || I18n.t("夜里没有要提醒的事")
                                    }
                                    CarText {
                                        Layout.fillWidth: true
                                        horizontalAlignment: Text.AlignHCenter
                                        wrapMode: Text.Wrap
                                        fontPixelSize: Theme.fontNote
                                        subdued: true
                                        text: I18n.t("到点自动跑一次，结果会弹通知，也留在这里。")
                                    }
                                }
                            }

                            Item { Layout.preferredHeight: 1 }
                        }
                    }
                }
            }
        }
            }
        }
    }

    // ------------------------------------------------------ 二级：设置层
    // 整页不透明覆盖（连页头一起盖），返回按钮由设置层自己提供。
    RightSlidePage {
        id: settingsLayer
        objectName: "adviceSettingsLayer"
        z: 20
        width: root.width
        height: root.height
        y: 0
        open: root.settingsOpen
        onCloseRequested: root.closeSettings()

        Rectangle {
            anchors.fill: parent
            radius: Theme.shapeLarge
            color: Theme.surfaceContainer
            antialiasing: true
        }

        Rectangle {
            anchors.fill: parent
            anchors.margins: Theme.gap
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: Theme.outlineVariant
            border.width: 1

            // 与天气设置层同一写法：用显式 x/y/width/height 而不是 anchors + margins。
            // 设置层被 parked 时宽度可能是 0，anchors 加负 margin 会算出负尺寸，
            // Qt 的 ColumnLayout 会在两轮收敛后报 polish loop。
            ColumnLayout {
                x: Theme.gap
                y: Theme.gap
                width: Math.max(1, parent.width - Theme.gap * 2)
                height: Math.max(1, parent.height - Theme.gap * 2)
                spacing: Theme.gap

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.gap / 2
                    CarText {
                        id: settingsTitle
                        Layout.fillWidth: true
                        heading: true
                        elide: Text.ElideRight
                        maximumLineCount: 1
                        text: (hypervisorClient.pastelEggUnlocked
                               ? "hyper pastel v1.0"
                               : I18n.t("hyper 智能助手"))
                              + I18n.t(" 智能建议设置")
                        // 与「语音播报」「显示与个性化」同一套彩蛋触发：连点标题 5 次。
                        // 这里标题是普通 CarText，所以自己记计数（1.8s 内连续才算）。
                        // 用 MouseArea 而不是 TapHandler：CarText 内部是自绘文本，
                        // TapHandler 挂上去拿不到点击。
                        MouseArea {
                            anchors.fill: parent
                            onClicked: root.tapPastelEggTitle()
                        }
                    }
                    IconButton {
                        objectName: "adviceSettingsBack"
                        iconName: "arrow_back"
                        label: I18n.t("返回")
                        // 往左收一格：右侧不再贴着面板边框。
                        Layout.rightMargin: Theme.gap
                        onClicked: root.closeSettings()
                    }
                }

                // 设置内容自己一屏放不下：这里给独立的滚动视口，
                // 与一级页的滚动互不影响。
                // 关闭状态下不实例化：RightSlidePage 停靠时宽度是 0，
                // 0 宽下摆 SettingsGroup 会触发 SettingsGroup 内部的 polish loop。
                Flickable {
                    id: settingsScroll
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    contentWidth: width
                    contentHeight: settingsLoader.item ? settingsLoader.item.implicitHeight : 0
                    boundsBehavior: Flickable.StopAtBounds

                    Loader {
                        id: settingsLoader
                        width: settingsScroll.width
                        // 只在真正打开时创建：停靠状态下宽度为 0，
                        // 0 宽摆 SettingsGroup 会触发它内部的 polish loop。
                        active: root.settingsOpen && root.width >= 240
                        sourceComponent: Component {
                            AdviceSettings {
                                width: Math.max(0, settingsLoader.width)
                                uiScale: root.uiScale
                                onKeyboardRequested: root.keyboardRequested()
                                onNotifyRequested: function(title, message, important) {
                                    root.notifyRequested(title, message, important)
                                }
                                onCardActivated: function(index) { root.settingsSection = index }
                            }
                        }
                    }
                }
            }
        }
    }

    // ------------------------------------------------------ 三级：分类详情
    // 与「设置」的分类页同一套：从右侧滑入（RightSlidePage，240ms OutCubic），
    // 盖住二级设置页；返回只退这一层，回到分类列表。
    RightSlidePage {
        id: settingsDetailLayer
        objectName: "adviceSettingsDetailLayer"
        // 必须明显高于二级设置层（实例上是 20、组件默认 30）：同级 z 相同时
        // Qt 按创建顺序叠，三级层会沉到二级层下面，表现为「点了没反应」。
        z: 200
        width: root.width
        height: root.height
        y: 0
        open: root.settingsSection >= 0
        onCloseRequested: root.settingsSection = -1

        Rectangle {
            anchors.fill: parent
            radius: Theme.shapeLarge
            color: Theme.surfaceContainer
            antialiasing: true
        }

        Rectangle {
            anchors.fill: parent
            anchors.margins: Theme.gap
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: Theme.outlineVariant
            border.width: 1

            ColumnLayout {
                x: Theme.gap
                y: Theme.gap
                width: Math.max(1, parent.width - Theme.gap * 2)
                height: Math.max(1, parent.height - Theme.gap * 2)
                spacing: Theme.gap

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.gap / 2
                    CarText {
                        Layout.fillWidth: true
                        heading: true
                        elide: Text.ElideRight
                        text: root.settingsSection >= 0
                              && root.settingsSection < root.settingsCardTitles.length
                              ? root.settingsCardTitles[root.settingsSection] : ""
                    }
                    IconButton {
                        objectName: "adviceSettingsDetailBack"
                        iconName: "arrow_back"
                        label: I18n.t("返回")
                        Layout.rightMargin: Theme.gap
                        onClicked: root.settingsSection = -1
                    }
                }

                Flickable {
                    id: detailScroll
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    contentWidth: width
                    contentHeight: detailLoader.item ? detailLoader.item.implicitHeight : 0
                    boundsBehavior: Flickable.StopAtBounds

                    Loader {
                        id: detailLoader
                        width: Math.max(0, detailScroll.width)
                        active: root.settingsSection >= 0 && root.width >= 240
                        sourceComponent: Component {
                            AdviceSettingsDetail {
                                width: Math.max(0, detailLoader.width)
                                uiScale: root.uiScale
                                section: Math.max(0, root.settingsSection)
                                onKeyboardRequested: root.keyboardRequested()
                                onNotifyRequested: function(title, message, important) {
                                    root.notifyRequested(title, message, important)
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // ------------------------------------------------------ 本地推理弹窗
    // 两种形态：
    //   generating —— 推理中，等 daemon 推送结果；
    //   info       —— 没有可给的结论（无数据/无新建议/失败），等用户点「知道了」。
    // 弹窗至少显示 minShowMs，避免推理极快时一闪而过。
    Popup {
        id: localInferencePopup
        objectName: "adviceLocalInferencePopup"
        modal: true
        anchors.centerIn: Overlay.overlay
        width: 340 * Theme.scaleFactor
        closePolicy: Popup.NoAutoClose
        padding: Theme.gap
        // 之前只有 contentItem：没有面板，转圈和文字直接压在遮罩上，
        // 读起来像"浮在桌面上的几行字"，也难怪像一条一闪而过的进度条。
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surfaceContainerHigh
            border.width: 1
            border.color: Theme.outline
        }
        readonly property int minShowMs: 1500
        property string mode: "generating"
        property string infoText: ""
        property double openedAt: 0
        onOpened: openedAt = Date.now()
        function show(mode, text) {
            // 先记时间再 open：onOpened 是异步的，结果如果抢在前面回来，
            // openedAt 还是 0，最小停留会被算成负数而立刻关闭（弹窗一闪）。
            openedAt = Date.now()
            localInferencePopup.mode = mode
            if (text !== undefined) localInferencePopup.infoText = text
            localInferencePopup.open()
        }
        contentItem: Item {
            // 内容宽度必须固定：弹窗高度由内容 implicitHeight 推出，如果文字宽度
            // 再反过来依赖弹窗的可用宽高，换行一变就会触发 implicitHeight 绑定环
            //（360x640 下必现，UI 审计会报 layout 错误）。
            implicitWidth: column.implicitWidth
            implicitHeight: column.implicitHeight
            Column {
                id: column
                width: 340 * Theme.scaleFactor - 2 * Theme.gap
                spacing: Theme.gap / 2
                BusyIndicator {
                    anchors.horizontalCenter: parent.horizontalCenter
                    visible: localInferencePopup.mode === "generating"
                    running: localInferencePopup.visible && localInferencePopup.mode === "generating"
                    implicitWidth: 56 * Theme.scaleFactor
                    implicitHeight: 56 * Theme.scaleFactor
                    // 颜色跟随 Main.qml 的 Material.accent（Theme.accent）。
                }
                CarText {
                    width: parent.width
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    text: localInferencePopup.mode === "generating"
                          ? I18n.t("没网络，正在用本地 AI 处理，请稍候")
                          : localInferencePopup.infoText
                }
                CarText {
                    width: parent.width
                    horizontalAlignment: Text.AlignHCenter
                    fontPixelSize: Theme.fontNote
                    subdued: true
                    wrapMode: Text.Wrap
                    visible: localInferencePopup.mode === "generating"
                    text: I18n.t("已暂停媒体/浏览器/天气，%1 秒超时")
                          .arg(Math.round(systemTools.adviceTimeoutMs / 1000))
                }
                CarButton {
                    width: parent.width
                    text: localInferencePopup.mode === "generating" ? I18n.t("取消") : I18n.t("知道了")
                    onClicked: {
                        localInferencePopup.close()
                        systemTools.resumeBackground()
                    }
                }
            }
        }
    }

    // 让极快返回的结果也至少把弹窗显示满 minShowMs 再关。
    Timer {
        id: finishDelayTimer
        property bool hasAdvice: false
        property string text: ""
        interval: 100
        onTriggered: root.applyInferenceFinish(hasAdvice, text)
    }

    function finishInference(hasAdvice, text) {
        const remaining = localInferencePopup.minShowMs
                          - (Date.now() - localInferencePopup.openedAt)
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
        console.log("ADVICE_FINISH hasAdvice=" + hasAdvice + " text=" + text)
        if (hasAdvice) {
            if (localInferencePopup.visible) {
                localInferencePopup.close()
                return
            }
            // daemon 同步返回结果时 adviceGenerationStarted 从未发出，弹窗
            // 自始至终没打开过，这里的 close() 是空操作。用户点「提建议」
            // 后看到的界面完全没有变化，以为按钮坏了。补一句明确反馈。
            localInferencePopup.show("info",
                I18n.t("已获取 %1 条建议").arg((hypervisorClient.advice || []).length))
            return
        }
        // 没有可给的结论：转成需要用户确认的提示，而不是自动消失。
        localInferencePopup.show("info", text)
    }

    // ------------------------------------------------------ 二级：建议历史
    // daemon 侧 advice.history 读 analytics.advice（同一 subject，最多 100 条）。
    // 与当前建议流分开：历史页只读，不覆盖「提建议」的结果。
    RightSlidePage {
        id: historyLayer
        objectName: "adviceHistoryLayer"
        // 必须高于设置层（20）与设置三级层（200），否则会被压在下面。
        z: 300
        width: root.width
        height: root.height
        y: 0
        open: root.historyOpen
        onCloseRequested: root.historyOpen = false

        Rectangle {
            anchors.fill: parent
            radius: Theme.shapeLarge
            color: Theme.surfaceContainer
            antialiasing: true
        }

        Rectangle {
            anchors.fill: parent
            anchors.margins: Theme.gap
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: Theme.outlineVariant
            border.width: 1

            ColumnLayout {
                x: Theme.gap
                y: Theme.gap
                width: Math.max(1, parent.width - Theme.gap * 2)
                height: Math.max(1, parent.height - Theme.gap * 2)
                spacing: Theme.gap

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.gap / 2
                    CarText {
                        Layout.fillWidth: true
                        heading: true
                        elide: Text.ElideRight
                        text: I18n.t("历史建议")
                    }
                    IconButton {
                        objectName: "adviceHistoryRefresh"
                        iconName: "refresh"
                        label: I18n.t("刷新")
                        onClicked: {
                            const result = hypervisorClient.requestAdviceHistory()
                            if (!result.ok) {
                                root.notifyRequested(I18n.t("无法读取历史"),
                                                     result.error || I18n.t("不可用"), true)
                            }
                        }
                    }
                    IconButton {
                        objectName: "adviceHistoryBack"
                        iconName: "arrow_back"
                        label: I18n.t("返回")
                        Layout.rightMargin: Theme.gap
                        onClicked: root.historyOpen = false
                    }
                }

                CarText {
                    Layout.fillWidth: true
                    visible: hypervisorClient.adviceHistoryLoading
                    subdued: true
                    text: I18n.t("正在读取…")
                }
                CarText {
                    Layout.fillWidth: true
                    visible: !hypervisorClient.adviceHistoryLoading
                             && (hypervisorClient.adviceHistory || []).length === 0
                    subdued: true
                    wrapMode: Text.Wrap
                    text: hypervisorClient.adviceHistoryError
                          ? I18n.t("历史没读出来：%1").arg(root.errorText(hypervisorClient.adviceHistoryError))
                          : I18n.t("还没有历史建议。设备有数据时会自动生成。")
                }

                RowLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: Theme.gap

                    // 左：历史里出现过的模块
                    Rectangle {
                        // 容器极窄时必须让出宽度：RowLayout 里左栏只要还占着
                        // 150dp 下限，右侧 fillWidth 就会算出负宽度，Qt 的布局
                        // 两轮收敛不了，报 "Layout polish loop detected"。
                        // ui_responsive_touch / ui_highdpi_touch 就是在隐藏层被
                        // 排成 1x1 时踩到这个的。
                        Layout.preferredWidth: parent.width > 320 * root.uiScale
                            ? Math.min(220 * root.uiScale,
                                       Math.max(150 * root.uiScale, parent.width * 0.3))
                            : 0
                        Layout.fillHeight: true
                        radius: Theme.shapeMedium
                        color: Theme.surfaceContainer
                        border.width: 1
                        border.color: Theme.outlineVariant

                        // 模块多时会超出卡片：必须放进 Flickable 并裁剪，
                        // 否则后面的条目会画到卡片外面（实测「模块 85」溢出）。
                        Flickable {
                            id: historyModuleScroll
                            anchors.fill: parent
                            anchors.margins: Theme.gap / 2
                            clip: true
                            contentWidth: width
                            contentHeight: historyModuleColumn.implicitHeight
                            boundsBehavior: Flickable.StopAtBounds
                            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                        ColumnLayout {
                            id: historyModuleColumn
                            width: parent.width
                            spacing: 2 * Theme.scaleFactor

                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: Theme.hit * 0.75
                                radius: Theme.shapeSmall
                                color: root.selectedHistoryModuleId === 0
                                       ? Theme.surfaceContainerHigh : "transparent"
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: Theme.gap / 2
                                    anchors.rightMargin: Theme.gap / 2
                                    spacing: Theme.gap / 2
                                    CarText {
                                        Layout.fillWidth: true
                                        elide: Text.ElideRight
                                        fontPixelSize: Theme.fontNote
                                        text: I18n.t("全部模块")
                                    }
                                    CarText {
                                        fontPixelSize: Theme.fontCaption
                                        subdued: true
                                        text: (hypervisorClient.adviceHistory || []).length
                                    }
                                }
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: root.selectedHistoryModuleId = 0
                                }
                            }

                            Repeater {
                                model: root.historyModules
                                delegate: Rectangle {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    implicitHeight: Theme.hit * 0.75
                                    radius: Theme.shapeSmall
                                    color: root.selectedHistoryModuleId === modelData.moduleId
                                           ? Theme.surfaceContainerHigh : "transparent"
                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.leftMargin: Theme.gap / 2
                                        anchors.rightMargin: Theme.gap / 2
                                        spacing: Theme.gap / 2
                                        CarText {
                                            Layout.fillWidth: true
                                            elide: Text.ElideRight
                                            fontPixelSize: Theme.fontNote
                                            text: modelData.moduleId > 0
                                                  ? I18n.t("模块 %1").arg(modelData.moduleId)
                                                  : I18n.t("未知模块")
                                        }
                                        CarText {
                                            fontPixelSize: Theme.fontCaption
                                            subdued: true
                                            text: modelData.count
                                        }
                                    }
                                    MouseArea {
                                        anchors.fill: parent
                                        onClicked: root.selectedHistoryModuleId = modelData.moduleId
                                    }
                                }
                            }
                        }
                        }
                    }

                    Flickable {
                        id: historyListScroll
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        contentWidth: width
                        contentHeight: historyColumn.implicitHeight
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                    ColumnLayout {
                        id: historyColumn
                        width: parent.width
                        spacing: Theme.gap / 2

                        Repeater {
                            model: root.filteredHistory
                            delegate: Rectangle {
                                id: historyRow
                                required property var modelData
                                required property int index
                                Layout.fillWidth: true
                                implicitHeight: historyRowLayout.implicitHeight + Theme.gap
                                radius: Theme.shapeSmall
                                color: Theme.surfaceContainer
                                border.width: 1
                                border.color: Theme.outlineVariant

                                RowLayout {
                                    id: historyRowLayout
                                    anchors.fill: parent
                                    anchors.margins: Theme.gap / 2
                                    spacing: Theme.gap / 2

                                    Rectangle {
                                        Layout.preferredWidth: 8 * root.uiScale
                                        Layout.preferredHeight: 8 * root.uiScale
                                        Layout.alignment: Qt.AlignTop
                                        radius: width / 2
                                        color: historyRow.modelData.risk === "alert" ? Theme.danger
                                             : historyRow.modelData.risk === "watch" ? Theme.warning
                                             : Theme.pastel
                                    }
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 0
                                        CarText {
                                            Layout.fillWidth: true
                                            wrapMode: Text.Wrap
                                            text: historyRow.modelData.text || ""
                                        }
                                        CarText {
                                            Layout.fillWidth: true
                                            fontPixelSize: Theme.fontNote
                                            subdued: true
                                            text: {
                                                const at = Number(historyRow.modelData.generated_at || 0)
                                                const when = at > 0
                                                    ? Qt.formatDateTime(new Date(at), "MM-dd hh:mm")
                                                    : ""
                                                const source = String(historyRow.modelData.source || "")
                                                // advice 表的 source 只有 rule/model 两种取值
                                                //（record 路径落 rule，模型建议的落库分支尚未接入），
                                                // api 是 payload 层的值，不会进库。删掉死分支。
                                                const origin = source === "model" ? I18n.t("AI 写的")
                                                             : I18n.t("按标准判断")
                                                return when.length > 0
                                                       ? I18n.t("%1 · %2 · 模块 %3")
                                                             .arg(when).arg(origin)
                                                             .arg(historyRow.modelData.module_id || 0)
                                                       : origin
                                            }
                                        }
                                    }
                                    CarText {
                                        Layout.alignment: Qt.AlignTop
                                        fontPixelSize: Theme.fontNote
                                        subdued: true
                                        text: root.riskLabel(historyRow.modelData.risk)
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        }
    }

    // 夜间只读卡片：视觉沿用个人建议卡（风险底色 + 正文 + 元信息行），
    // 但不带「忽略」——忽略规则只对当前用户的个人建议生效，群体/夜间数据上放忽略
    // 按钮会让人误以为能影响别人看到的内容。
    Component {
        id: flatAdviceCard
        Rectangle {
            id: flatCard
            required property var modelData
            Layout.fillWidth: true
            implicitHeight: flatBody.implicitHeight + Theme.gap
            radius: Theme.shapeMedium
            color: flatCard.modelData.risk === "alert" ? "#3a1a1a"
                 : flatCard.modelData.risk === "watch" ? "#3a2f1a"
                 : Theme.surfaceContainer
            Column {
                id: flatBody
                x: Theme.gap / 2
                y: Theme.gap / 2
                width: parent.width - Theme.gap
                spacing: 2 * Theme.scaleFactor
                CarText {
                    width: parent.width
                    wrapMode: Text.Wrap
                    text: flatCard.modelData.text || ""
                }
                RowLayout {
                    width: parent.width
                    spacing: Theme.gap / 2
                    CarText {
                        color: flatCard.modelData.risk === "alert"
                               ? Theme.warning : Theme.pastelSoft
                        text: (flatCard.modelData.riskText || "") + " · "
                              + Math.round((flatCard.modelData.confidence || 0) * 100) + "%"
                    }
                    CarText {
                        objectName: "adviceFlatSource"
                        subdued: true
                        text: flatCard.modelData.sourceLabel || ""
                    }
                    Item { Layout.fillWidth: true }
                    CarText {
                        subdued: true
                        visible: Number(flatCard.modelData.generated_at || 0) > 0
                        text: Qt.formatDateTime(
                                  new Date(Number(flatCard.modelData.generated_at || 0)),
                                  "MM-dd hh:mm")
                    }
                }
            }
        }
    }

    Connections {
        target: hypervisorClient
        // daemon 受理（pending）后才显示「推理中」，避免瞬开瞬关。
        function onAdviceGenerationStarted() {
            // 只有用户点了「提建议」才弹进度、暂停后台媒体；
            // 自动云推理（定时/早上补报）走同一条 advice.req，用户没有操作，
            // 弹窗和 pauseBackground 都会变成打扰。
            if (!hypervisorClient.adviceRequestByUser) return
            localInferencePopup.show("generating", "")
            systemTools.pauseBackground()
        }
        function onLocalInferenceChanged() {
            console.log("ADVICE_INFERENCE_CHANGED local=" + hypervisorClient.localInference
                        + " byUser=" + root.adviceRequestedByUser
                        + " advice=" + (hypervisorClient.advice || []).length
                        + " err=" + (hypervisorClient.adviceError || ""))
            if (hypervisorClient.localInference) return
            systemTools.resumeBackground()
            if (!root.adviceRequestedByUser) return
            root.adviceRequestedByUser = false
            // 必须先看本次请求的错误码：advice 里可能还留着上一次的建议，
            // 拿「列表非空」当成「这次有结果」会让 NO_ADVICE 完全静默——点了
            // 第二次什么都不弹，用户只会以为按钮坏了。
            const code = hypervisorClient.adviceError || ""
            if (code !== "") {
                const text = code === "NO_ADVICE"
                    ? I18n.t("当前数据没有需要提醒的异常，稍后有了新变化会再提示")
                    : I18n.t("提建议失败：%1").arg(code)
                root.finishInference(false, text)
                return
            }
            const hasAdvice = (hypervisorClient.advice || []).length > 0
            if (!hasAdvice) {
                root.finishInference(false, I18n.t("本次没有新的建议，可稍后再试"))
                return
            }
            // 有建议，但和上一次完全一样：内容没变，仍然要给一句提示，
            // 否则点第二次看起来「什么都没发生」。
            const signature = root.adviceSignature()
            const unchanged = root.lastAdviceSignature !== "" && signature === root.lastAdviceSignature
            root.lastAdviceSignature = signature
            // applyInferenceFinish 在 hasAdvice=true 时只关弹窗、忽略文案，
            // 所以「内容没变」必须走 false 分支才能把提示显示出来；
            // 建议列表本身不受影响（advice_ 仍然非空）。
            root.finishInference(!unchanged, unchanged
                ? I18n.t("没有新的建议，当前这几条仍然适用")
                : "")
        }
    }
}
