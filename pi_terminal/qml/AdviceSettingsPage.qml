import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 智能建议与模型（2026-12-03 拆段后重做）：一页三段，不再「分类卡 → 滑入详情」。
//
// 结构：SettingsPage 顶栏按 segments 渲染分段药丸 → 段内 SettingsSection + SettingsRow。
// 页面自己不画返回键、页内标题、外层底板，分段按钮也归顶栏。
// 四个分组标题（运行状态 / 本地 AI / 云端 AI / 建议从哪来）全部由
// SettingsSection.title 表达，不再有图标卡头与副标题。
//
// 2026-12-03：原第 3 段「网络与接入」（WiFi 状态、边配对、扫描局域网）已整段搬到
// 「网络 → 边与云/连通性」段（EdgeCloudSettings.qml）。配对相关的派生属性与
// edgePairing / edgeDiscovery 引用随内容一起搬走，本页不再引用这两个上下文属性。
//
// 页面只对外提供 SettingsPage 顶栏要的三件套：segments / currentIndex /
// segmentActivated；旧版分类卡的 pickedSection、滑入外壳的 open / slidingOut
// 都已删掉（面板打开动画仍由 panelAnimationPicked 冒泡给 Main）。
//
// 图标：规范 §五禁掉 s_circuit_board / s_psychology / s_settings / s_sync 之后，
// 本页凡是「图标不说明任何事」的行一律不配图标（iconName 留空）；分段药丸也只留文字。
// 仍然保留的都是能一眼读懂的：s_play（打开动画）、s_volume（播报）、s_bell（夜里）、
// s_schedule（时段）。
Item {
    id: pageRoot
    objectName: "adviceSettingsPage"

    property real uiScale: 1
    // SettingsPage.pickSegment() 写这里切段。
    property alias currentIndex: segmented.currentIndex
    // 顶栏分段按钮的数据源：SettingsPage 按这个数组渲染药丸。
    // 唯一一份定义在 SettingsSegmented 里（分段 + 内容一起），这里只把它透出去，
    // 不再另写一份只给顶栏用的 segments。
    readonly property var segments: segmented.segments
    signal segmentActivated(int index)

    // 嵌在设置页右栏里：高度由内容决定，外层 Flickable 才能滚到底。
    implicitHeight: segmented.implicitHeight

    // keyboardRequested / notifyRequested 两个信号原来只被配对码输入框与配对结果
    // 用到，已随内容搬到 EdgeCloudSettings.qml；本页不再保留，免得出现
    // 「声明了没人发、也没人接」的死接口。
    // 切换了助手面板动画，往上冒泡到 Main（它持有实际生效的属性）。
    signal panelAnimationPicked(string style)
    // 外层关闭入口：Main 连接了它（窗口级关闭走同一条路径），别删。
    signal closeRequested()

    // ------------------------------------------------------------ 夜间推理用户（管理员指定）
    // 没指定任何人时回退「最近登录的那位」，与守护进程的默认行为一致。
    readonly property string nightUsersLabel: {
        const ids = hypervisorClient.nightUserIds || []
        if (ids.length === 0) return I18n.t("最近登录")
        return I18n.t("已选 %1 人").arg(ids.length)
    }
    function nightUserSelected(userId) {
        const ids = hypervisorClient.nightUserIds || []
        return ids.indexOf(userId) >= 0
    }
    // 可选用户：正常账户（含管理员自己），已停用的不给选。
    readonly property var selectableUsers: {
        const out = []
        const users = (typeof sessionManager !== "undefined" && sessionManager) ? sessionManager.users : []
        for (let i = 0; i < users.length; ++i) {
            const u = users[i]
            if (!u || !u.userId || u.disabled) continue
            out.push(u)
        }
        return out
    }

    // ------------------------------------------------------------ 运行状态
    readonly property bool linkReady: typeof hypervisorClient !== "undefined"
                                      && hypervisorClient.connected
                                      && hypervisorClient.status === "ready"
    // 状态配色（规范 §三）：正常用主文字色，失败/断开用 danger，其余未就绪一律 warning。
    readonly property bool linkError: typeof hypervisorClient !== "undefined"
                                      && hypervisorClient.connected
                                      && hypervisorClient.status === "error"
    readonly property color linkStateColor: pageRoot.linkReady ? Theme.foreground
                                           : pageRoot.linkError ? Theme.danger
                                           : Theme.warning
    readonly property string linkStateText: {
        if (typeof hypervisorClient === "undefined") return I18n.t("不可用")
        // 没连上就是断开：原来这里也落进「正在连接」，导致「断线」被说成
        // 「正在连接」，用户以为在等，其实链路已经没了。
        if (!hypervisorClient.connected) return I18n.t("已断开")
        const state = hypervisorClient.status
        // 「本地建议引擎」只回答「本机这套引擎能不能干活」。
        // refreshing / no_advice 是「这次请求跑到哪了」，属于推理状态；
        // 挂在链路上会让一次没命中规则的建议把引擎行写成「空闲」，
        // 读起来像引擎坏了。这里把它们算作链路正常。
        if (state === "ready" || state === "refreshing" || state === "no_advice")
            return I18n.t("可用")
        if (state === "not_ready") return I18n.t("等待会话")
        if (state === "waiting_login") return I18n.t("登录后才能用")
        if (state === "error") return I18n.t("不可用 · %1").arg(hypervisorClient.lastError)
        if (state === "connecting" || state === "starting") return I18n.t("启动中")
        return I18n.t("未启动")
    }
    // 本地文案模型的四种状态：没装 / 降级 / 就绪。
    // 原来「已装好，未使用」既不说明为什么没用，又因为云端优先时不启动本地
    // 模型而长期停留，看起来像坏了。现在按真实状态给词。
    readonly property bool modelReady: hypervisorClient.adviceTextReady
    readonly property color modelStateColor: pageRoot.modelReady ? Theme.foreground : Theme.warning
    readonly property string modelStateText: {
        if (hypervisorClient.modelStatus === "missing") return I18n.t("未安装")
        if (hypervisorClient.adviceTextDegradedReason !== "") return I18n.t("降级运行")
        return I18n.t("已就绪")
    }
    // 助手面板搬到本页的三项链路状态（原来在面板的「建议链路 / 本地模型」卡里）。
    readonly property bool cloudChannelOn: hypervisorClient.cloudAdviceAvailable
    readonly property string cloudChannelText: cloudChannelOn ? I18n.t("可用") : I18n.t("不可用")
    readonly property color cloudChannelColor: cloudChannelOn ? Theme.foreground : Theme.warning
    readonly property bool edgeChannelOn: hypervisorClient.l1outConfigured
    readonly property string edgeChannelText: edgeChannelOn ? I18n.t("已配置") : I18n.t("未配置")
    readonly property color edgeChannelColor: edgeChannelOn ? Theme.foreground : Theme.warning
    // 「推理状态」回答的是「此刻在不在跑、上次跑出结果了吗」，与链路健康分开：
    // 一次没命中规则的建议会让 status 变成 no_advice，那是业务结果，不是故障。
    readonly property string inferenceStateText: {
        if (hypervisorClient.localInference) return I18n.t("推理中")
        if (hypervisorClient.connected && hypervisorClient.status === "refreshing")
            return I18n.t("正在刷新")
        if (hypervisorClient.connected && hypervisorClient.status === "no_advice")
            return I18n.t("暂无异常")
        return I18n.t("空闲")
    }
    // v2.3：降级原因不再要求「未就绪」才显示。模型可用但最近一次生成被
    // 校验打回（写太长、数字对不上、把握不大…）同样属于降级，也要能看见。
    readonly property string modelReasonHint: {
        if (hypervisorClient.modelStatus === "missing") return ""
        const reason = hypervisorClient.adviceTextDegradedReason
        return reason !== "" ? I18n.t("本地 AI 降级：%1").arg(pageRoot.modelReasonText(reason)) : ""
    }
    // 后端拒绝原因是一串内部码（backend_error / low_logprob / too_long…），
    // 直接显示给用户等于没说。翻成一句人话，认不出来的原样保留，方便排查。
    function modelReasonText(code) {
        const table = {
            "backend_error": I18n.t("模型没启动起来"),
            "unverified": I18n.t("模型没给出可信度"),
            "logprob_missing": I18n.t("模型没给出可信度"),
            "low_logprob": I18n.t("模型把握不大"),
            "too_long": I18n.t("写得太长"),
            "forbidden_word": I18n.t("用词不合适"),
            "number_mismatch": I18n.t("数字和原始数据对不上"),
            "unit_mismatch": I18n.t("单位对不上"),
            "timeout": I18n.t("等太久了"),
            "response timeout": I18n.t("等太久了"),
            "write timeout": I18n.t("没及时回话"),
            "cannot start": I18n.t("模型没启动起来"),
            "empty response": I18n.t("模型没有输出"),
            "empty": I18n.t("模型没有输出"),
            "model_missing": I18n.t("没找到模型文件"),
            "server_unavailable": I18n.t("模型没启动起来"),
            "crash_limit": I18n.t("模型反复失败，本次跳过")
        }
        return table[code] !== undefined ? table[code] : code
    }

    // 助手面板的打开动画：slide = 从左侧滑入（老开始菜单那种），zoom = 左下角等比放大。
    // 存 systemTools 设置，面板每次打开时读一次；这里改完立刻写回，下次打开生效。
    property string panelAnimation: (typeof systemTools !== "undefined" && systemTools)
                                    ? (systemTools.settingsRead("advice/panelAnimation", "zoom")
                                       || "zoom") : "zoom"
    function setPanelAnimation(style) {
        pageRoot.panelAnimation = style
        if (typeof systemTools !== "undefined" && systemTools)
            systemTools.settingsWrite("advice/panelAnimation", style)
        pageRoot.panelAnimationPicked(style)
    }

    // 推理超时的当前档位：数值必须带单位进 value（规范 §七.4），不要只写数字。
    readonly property string timeoutText: Math.round(systemTools.adviceTimeoutMs / 1000) + I18n.t(" 秒")

    // ------------------------------------------------------------ 夜间推理
    // 夜间时段的本地镜像：nightAdviceSettings() 是函数不是属性，直接写进 Binding
    // 不产生依赖、外部改了也不会重算。缓存成属性后才有依赖关系。
    property int nightStartMin: 0
    property int nightEndMin: 0
    // v2.3：时段档位从半小时（48 档）改为整点（24 档）——半小时粒度在实际
    // 使用里几乎没人选，反而让下拉很长、还得滚。label 必须是「09:00」这样的
    // 时间，不能把下标交给下拉渲染（弹层 delegate 会显示裸数字）。
    function slotLabel(index) {
        const h = Math.max(0, Math.min(23, index))
        return (h < 10 ? "0" : "") + h + ":00"
    }
    readonly property var nightSlotOptions: {
        const out = []
        for (let i = 0; i < 24; ++i)
            out.push({ label: slotLabel(i) })
        return out
    }
    function reloadNight() {
        if (typeof hypervisorClient === "undefined" || !hypervisorClient) return
        const s = hypervisorClient.nightAdviceSettings()
        pageRoot.nightStartMin = s.start_min || 0
        pageRoot.nightEndMin = s.end_min || 0
    }
    // 记住上一次的开关值：nightAdviceEnabled 的 NOTIFY 是 nightAdviceSettingsChanged
    // （改时段也会发），SystemTools 更是一个 changed 广播给所有属性。直接用
    // onXxxEnabledChanged / onChanged 会在「改时段」「调音量」时也重置折叠，
    // 所以必须比对值。
    property bool lastNightAdviceEnabled: false
    property bool lastAutoAdviceSpeech: false

    Component.onCompleted: {
        pageRoot.reloadNight()
        pageRoot.nightSectionOpen = pageRoot.readFold("advice/night/section-open",
                                                      hypervisorClient.nightAdviceEnabled)
        pageRoot.nightCardOpen = pageRoot.readFold("advice/speech/night-card-open",
                                                   hypervisorClient.nightAdviceEnabled)
        pageRoot.autoCardOpen = pageRoot.readFold("advice/speech/auto-card-open", true)
        pageRoot.lastNightAdviceEnabled = hypervisorClient.nightAdviceEnabled
        pageRoot.lastAutoAdviceSpeech = systemTools.autoAdviceSpeechEnabled
    }
    Connections {
        target: (typeof hypervisorClient !== "undefined") ? hypervisorClient : null
        function onNightAdviceSettingsChanged() {
            pageRoot.reloadNight()
            // 拨「夜里自动检查」：模型段和「夜间播报」卡都回到派生状态
            // （开 → 展开，关 → 收起），之后仍可手动再改。
            const on = hypervisorClient.nightAdviceEnabled
            if (pageRoot.lastNightAdviceEnabled === on) return
            pageRoot.lastNightAdviceEnabled = on
            pageRoot.nightSectionOpen = on
            pageRoot.writeFold("advice/night/section-open", on)
            pageRoot.nightCardOpen = on
            pageRoot.writeFold("advice/speech/night-card-open", on)
        }
    }
    // 「自动播报」卡自己一对：拨开关时把整卡摊开，否则手动折叠态和联动折叠
    // 会打架（半折半开），同时与「拨开关就重置成派生」的规则保持一致。
    Connections {
        target: (typeof systemTools !== "undefined") ? systemTools : null
        function onChanged() {
            if (typeof systemTools === "undefined" || !systemTools) return
            const on = systemTools.autoAdviceSpeechEnabled
            if (pageRoot.lastAutoAdviceSpeech === on) return
            pageRoot.lastAutoAdviceSpeech = on
            pageRoot.autoCardOpen = true
            pageRoot.writeFold("advice/speech/auto-card-open", true)
        }
    }
    readonly property string nightUnavailableHint: {
        if (hypervisorClient.nightAdviceAvailable) return ""
        const reason = hypervisorClient.nightAdviceUnavailableReason
        return reason !== "" ? reason : I18n.t("暂时不可用")
    }

    // 夜间播报可用性：本机夜间推理开着，**或者**云端自动推理在跑。
    // 原来这里写死 nightAdviceAvailable（= !cloudAdviceInUse），于是云模式下
    // 「夜间语音 / 早晨聚合」两个开关一起置灰 —— 而云建议其实也能进夜间播报
    // （见 Main.qml 的 dispatchNightAdvice），灰着等于关掉了半个功能。
    // 本地推理（文案模型 / 推理超时 / 本地模型档位）只在「云端没在用」时才有意义。
    // 云端自动推理一开，建议由云端生成，这些开关点了也不会生效 —— 全灰掉，
    // 并配一句说明，比让用户对着灰色控件猜要好。
    readonly property bool localInferenceAvailable: hypervisorClient.nightAdviceAvailable

    readonly property bool nightSpeechAvailable:
        hypervisorClient.nightAdviceEnabled || !hypervisorClient.nightAdviceAvailable

    // ------------------------------------------------------------ 折叠区
    // 三处折叠，交互规则是拷问后定死的，别在实现里改：
    //  ① 模型段：夜里自动检查 → 收「管理员可选择用户」+「端侧本地 AI 推理时段」
    //  ② 「夜间播报」卡：整卡折叠；夜里自动检查一关就自动收起（箭头仍可点）
    //  ③ 「自动播报」卡：手动折叠 == 整卡；联动（自动播报关）只收「间隔」「级别」两行
    //     ——「手动提建议后播报」是并列开关，不是子项，任何时候都不允许被埋掉
    // 手动状态存进设备设置，下次进页面还是你上次的样子；拨对应开关会把它重置成
    // 「开关该有的样子」，之后仍可再手动改。
    // 初始值在 Component.onCompleted 里读，避免属性绑定阶段调用函数。
    property bool nightSectionOpen: false
    property bool nightCardOpen: false
    property bool autoCardOpen: true

    // 折叠状态的读写。读出 "-" 表示用户从没手动折过，回落到派生值
    // （夜间那两处 = 夜里自动检查是否开着）。
    function readFold(key, fallback) {
        if (typeof systemTools === "undefined" || !systemTools) return fallback
        const stored = systemTools.settingsRead(key, "-")
        if (stored === "-") return fallback
        return stored === "1"
    }
    function writeFold(key, open) {
        if (typeof systemTools === "undefined" || !systemTools) return
        systemTools.settingsWrite(key, open ? "1" : "0")
    }

    // 折叠摘要：只写配置值，不额外标「已关闭」——开关就在上一行，状态说两遍是噪音。
    // 模型段这条走独立的 SettingsRow 的 value（规范 §1：状态是数据不是句子，
    // 不许写成标题下面的灰小字）。
    readonly property string nightSectionSummary: {
        const start = pageRoot.slotLabel(Math.round(pageRoot.nightStartMin / 60))
        const end = pageRoot.slotLabel(Math.round(pageRoot.nightEndMin / 60))
        return pageRoot.nightUsersLabel + " · " + start + "–" + end
    }
    readonly property string nightCardSummary: {
        const parts = []
        if (hypervisorClient.nightAdviceSpeech) parts.push(I18n.t("夜间语音"))
        if (systemTools.morningDigestEnabled) parts.push(I18n.t("早晨聚合"))
        return parts.length === 0 ? I18n.t("不发声") : parts.join(" · ")
    }

    // ------------------------------------------------------------ 云端同步
    readonly property bool cloudUsable: hypervisorClient.cloudAdviceAvailable
                                        && hypervisorClient.cloudAdviceUnavailableReason === ""
    readonly property string cloudUnavailableHint: {
        const reason = hypervisorClient.cloudAdviceUnavailableReason
        if (reason !== "") return reason
        return hypervisorClient.cloudAdviceAvailable ? "" : I18n.t("设备不可用，暂时只能本地推理")
    }
    readonly property var cloudIntervalOptions: [1, 5, 15, 30, 60, 120, 240]
    readonly property var cloudIntervalLabels: pageRoot.cloudIntervalOptions.map(function(minutes) {
        return minutes < 60 ? I18n.t("%1 分钟").arg(minutes)
                            : I18n.t("%1 小时").arg(minutes / 60)
    })
    function cloudIntervalIndex(minutes) {
        const at = pageRoot.cloudIntervalOptions.indexOf(minutes)
        return at >= 0 ? at : 3
    }
    // v2.3：自动播报的间隔与风险档位。间隔复用上面那套分钟档；风险档位与
    // 建议的三级（info/watch/alert）一一对应，设置值存字符串。
    readonly property var autoSpeechIntervalOptions: pageRoot.cloudIntervalOptions
    readonly property var autoSpeechIntervalLabels: pageRoot.cloudIntervalLabels
    function autoSpeechIntervalIndex(minutes) {
        const at = pageRoot.autoSpeechIntervalOptions.indexOf(minutes)
        return at >= 0 ? at : 4   // 默认 60 分钟
    }
    readonly property var autoSpeechRiskValues: ["alert", "watch", "all"]
    function autoSpeechRiskIndex(value) {
        const at = pageRoot.autoSpeechRiskValues.indexOf(value)
        return at >= 0 ? at : 0   // 默认「仅严重」
    }
    readonly property string lastSyncText: {
        const sec = hypervisorClient.cloudAdviceLastRunAgoSec
        if (sec < 0) return ""
        if (sec < 60) return I18n.t("%1 秒前同步过").arg(sec)
        return I18n.t("%1 分钟前同步过").arg(Math.floor(sec / 60))
    }
    // 语音播报建议依赖「声音」页的语音播报开关；关着时本项置灰并说明原因。
    readonly property string speechHint: systemTools.speechEnabled
                                         ? "" : I18n.t("先打开「声音」页的语音播报开关")

    // 边配对与扫描相关的一整块（pairAddress / pairCode / pairStatus /
    // confirmingUnpair / nowTick / pairLocked / pairLockedText / scanStateText
    // 及其函数）已随 UI 搬到 EdgeCloudSettings.qml；本页不再引用
    // edgePairing / edgeDiscovery。

    // ------------------------------------------------------------ 数据出网（原「数据 → 保留期限」里的隐私开关）
    // 群体匿名分析 / 脱敏趋势上报 / 恢复默认 三项从数据分类搬来，
    // 插在「本地 AI」与「云端 AI」两张卡片之间：这三项决定的正是
    // 「本机判断完之后，哪些数据会离开本机」。
    property bool confirmingReset: false

    function resetPrivacy() {
        pageRoot.confirmingReset = false
        privacySettings.resetToDefaults()
        pageRoot.notifyUser(I18n.t("已恢复默认"), I18n.t("群体分析关、L1-out 开"),
                            false, I18n.t("隐私"), "s_shield")
    }

    function notifyUser(title, message, important, appName, iconName) {
        if (typeof win !== "undefined" && win && typeof win.notify === "function")
            win.notify(title, message, important, appName, iconName)
    }

    // ------------------------------------------------------------ 当前来源标签
    // 原「来源说明」段删掉后，只剩这个标签用在「运行状态 → 当前来源」。
    // 三态 + 一个“还没有”态：
    //   api    → 云端 AI（云端结果覆盖后）
    //   model  → 终端本地 AI（本地小模型判定）
    //   有建议 → 规则引擎（内置阈值规则命中）
    //   无建议 → 暂无建议（程序刚启动，或上一轮规则没命中）
    //
    // 原来第三态写的是「系统判断」，两个问题：一是它实际指“规则引擎命中”，
    // 措辞看不出含义；二是 source/origin 的默认值是 local/rule，于是**一次
    // 建议都没跑过时这一行就已经显示来源了**，等于在无建议时编造结论。
    readonly property string adviceSourceLabel: {
        if (hypervisorClient.adviceSource === "api") return I18n.t("云端 AI")
        if (hypervisorClient.adviceOrigin === "model") return I18n.t("终端本地 AI")
        const items = hypervisorClient.advice || []
        if (items.length > 0) return I18n.t("规则引擎")
        return I18n.t("暂无建议")
    }

    // ------------------------------------------------------------ 分段内容
    // 分段按钮由 SettingsPage 顶栏渲染（页面把 segments 上报给宿主），这里只按
    // currentIndex 装载当前段。旧版的滑入外壳、返回键、页内标题都已去掉。
    // 不再套一层 ColumnLayout：嵌套布局在窄宽下会触发 Layout polish loop。
    // 夜间推理用户选择层（形态参考「时间 → 城市」：一个弹层、逐行勾选）。
    Popup {
        id: nightUserPicker
        objectName: "adviceNightUserPicker"
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        dim: true
        closePolicy: Popup.CloseOnEscape
        padding: Theme.gap
        width: Math.min(520 * Theme.scaleFactor, (parent ? parent.width : 1024) - Theme.gap * 4)
        height: Math.min(userPickerColumn.implicitHeight + topPadding + bottomPadding,
                         (parent ? parent.height : 600) - Theme.gap * 4)
        background: GlassSurface {
            color: Theme.surface
            radius: Theme.shapeLarge
            borderColor: Theme.outlineVariant
            borderWidth: 1
        }
        contentItem: ColumnLayout {
            id: userPickerColumn
            spacing: Theme.gap / 2

            CarText {
                Layout.fillWidth: true
                heading: true
                text: I18n.t("夜间推理用户")
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontDesc
                subdued: true
                text: I18n.t("只对勾选的用户跑夜间推理；一个都不选时，用最近登录的那位。")
            }

            Flickable {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(userPickerList.implicitHeight, 360 * Theme.scaleFactor)
                contentWidth: width
                contentHeight: userPickerList.implicitHeight
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                flickableDirection: Flickable.VerticalFlick

                ColumnLayout {
                    id: userPickerList
                    width: Math.max(1, parent.width)
                    spacing: 0

                    Repeater {
                        model: pageRoot.selectableUsers
                        delegate: SettingsRow {
                            required property var modelData
                            required property int index
                            readonly property bool picked: pageRoot.nightUserSelected(modelData.userId)
                            Layout.fillWidth: true
                            showDivider: index > 0
                            title: modelData.displayName || modelData.userId
                            value: modelData.admin ? I18n.t("管理员") : ""
                            Switch {
                                checked: picked
                                onToggled: hypervisorClient.toggleNightUser(
                                               modelData.userId, checked)
                            }
                        }
                    }

                    CarText {
                        Layout.fillWidth: true
                        visible: pageRoot.selectableUsers.length === 0
                        wrapMode: Text.Wrap
                        subdued: true
                        fontPixelSize: Theme.fontDesc
                        text: I18n.t("没有可选用户")
                    }
                }
            }

            Item { Layout.fillWidth: true; Layout.preferredHeight: Theme.gap / 2 }

            CarButton {
                text: I18n.t("完成")
                Layout.alignment: Qt.AlignRight
                onClicked: nightUserPicker.close()
            }
        }
    }

    SettingsSegmented {
        id: segmented
        objectName: "adviceSettingsSegmented"
        width: pageRoot.width
        // 2 段（v2.3）：「建议数据」已并入新的「数据」分类；
        // 运行状态是查看性质，排在后面。
        // v2.3：原「本地 AI」一段塞了 18 行、4 个分组，拆成四段：
        // 模型 / 播报 / 出网 / 云端，再加独立的运行状态。
        segments: [
            { key: "model",  title: I18n.t("模型"),     icon: "s_cpu", component: modelSegment },
            { key: "speech", title: I18n.t("播报"),     icon: "s_volume", component: speechSegment },
            { key: "egress", title: I18n.t("出网"),     icon: "s_lan", component: egressSegment },
            { key: "cloud",  title: I18n.t("云端"),     icon: "s_cloud", component: cloudSegment },
            { key: "status", title: I18n.t("运行状态"), icon: "s_activity", component: statusSegment }
        ]
    }


    // ------------------------------------------------------------ 段 1：运行状态
    Component {
        id: statusSegment

        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("运行状态")
                iconName: "s_activity"

                // 状态一律靠右进 value（规范 §二），不再塞成标题下面的灰小字；
                // 原来行首的 s_circuit_board / s_psychology 与行尾的对勾纯属装饰，
                // 一起删掉——状态本身有文字和颜色。
                SettingsRow {
                    title: I18n.t("本地建议引擎")
                    value: pageRoot.linkStateText
                    valueColor: pageRoot.linkStateColor
                }

                SettingsRow {
                    showDivider: true
                    title: I18n.t("终端本地 AI")
                    value: pageRoot.modelStateText
                    valueColor: pageRoot.modelStateColor
                }

                // 原先在助手面板里的「建议链路」状态块搬到这里：面板只留建议本体，
                // 链路逐项状态属于设置。三项都是只读。
                SettingsRow {
                    showDivider: true
                    title: I18n.t("云端模型")
                    value: pageRoot.cloudChannelText
                    valueColor: pageRoot.cloudChannelColor
                }

                SettingsRow {
                    showDivider: true
                    title: I18n.t("边缘节点")
                    value: pageRoot.edgeChannelText
                    valueColor: pageRoot.edgeChannelColor
                }

                SettingsRow {
                    showDivider: true
                    title: I18n.t("端侧规则")
                    value: I18n.t("可用")
                }

                SettingsRow {
                    showDivider: true
                    title: I18n.t("推理状态")
                    value: pageRoot.inferenceStateText
                }
                // v2.3：「来源说明」段只保留这一行，并入运行状态卡片。
                // 与建议页的 originLabel 保持同一判定顺序：payload 的 source 才是
                // 权威来源（api=云端覆盖），origin 只表示本地产出方式。
                // 来源是状态，进 value，不写成句子。
                SettingsRow {
                    showDivider: true
                    title: I18n.t("当前来源")
                    value: pageRoot.adviceSourceLabel
                }
            }

            // 原来的「设备级状态（证书、磁盘、局域网）在设置里查看」是指路文案，
            // 新结构里这一整页就是设置，删掉不丢信息。
            SettingsHint {
                visible: pageRoot.modelReasonHint !== ""
                iconName: "s_warning"
                warning: true
                text: pageRoot.modelReasonHint
            }
        }
    }

    // ------------------------------------------------------------ 段 2：本地 AI
    // ---- 模型 ----
    Component {
        id: modelSegment
        ColumnLayout {
            spacing: Theme.gap

            // 云端在用时，下面这些本地模型设置都不生效，先说清楚再置灰。
            // 放在卡片外（SettingsHint），不占行高也不和任何开关抢位置。
            SettingsHint {
                visible: !pageRoot.localInferenceAvailable
                iconName: "s_cloud"
                text: I18n.t("当前由云端生成建议，以下本地模型设置不生效")
            }

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("模型")
                iconName: "s_cpu"
                // 方案 §11.2 的预算是 p95 ≤ 15 s，档位从 15 s 起，不再提供「放宽到 2 分钟」。
                // 当前档位由按钮的选中态表达，不再另写一份 value —— 两者重复，
                // 而且窄屏上 value 会被按钮挤掉半截（用户明确要求去掉）。
                // 文案模型总开关：关掉后 advice.req 带 rewrite=false，daemon 连
                // 子进程都不拉，建议直接走规则模板。关着的时候下面的超时档位置灰
                // ——「关掉了模型还在调超时」是自相矛盾的界面状态。
                SettingsRow {
                    // s_auto_awesome 在 Lucide 目录里没有对应文件，MaterialIcon
                    // 的 known 判定会为 false，整行图标退化成 extension（拼图）。
                    // s_sparkles 是同一套线性图标里的「星芒」，语义一致且真实存在。
                    iconName: "s_sparkles"
                    title: I18n.t("文案模型")
                    enabled: pageRoot.localInferenceAvailable
                    // 关掉模型后建议退回规则模板——这句原来单独占一条 SettingsHint，
                    // 现在收进行内灰字，版面少一行且信息不丢。
                    description: systemTools.adviceTextEnabled
                                 ? ""
                                 : I18n.t("已关闭：全部使用规则模板，不再启动模型子进程")
                    CarButton {
                        objectName: "adviceTextOn"
                        compact: true
                        text: I18n.t("自动")
                        checked: systemTools.adviceTextEnabled
                        onClicked: systemTools.adviceTextEnabled = true
                    }
                    CarButton {
                        objectName: "adviceTextOff"
                        compact: true
                        text: I18n.t("关闭")
                        checked: !systemTools.adviceTextEnabled
                        onClicked: systemTools.adviceTextEnabled = false
                    }
                }
                SettingsRow {
                    iconName: "s_timer"
                    title: I18n.t("推理超时")
                    enabled: systemTools.adviceTextEnabled && pageRoot.localInferenceAvailable
                    opacity: systemTools.adviceTextEnabled ? 1.0 : 0.45
                    // 四档超过 3 个选项：收成下拉（设计系统 §6.4），不再平铺四个胶囊。
                    // adviceTimeoutMs 是 Q_PROPERTY，WRITE 函数不是 Q_INVOKABLE：
                    // 调 systemTools.setAdviceTimeoutMs(...) 在 QML 里是静默失败
                    // （旧版一直这么写，所以三个档位从来点不动）。给属性赋值才会
                    // 走 WRITE setAdviceTimeoutMs，NOTIFY 再回来刷新当前项。
                    SettingsPopupSelect {
                        objectName: "adviceTimeout"
                        label: I18n.t("推理超时")
                        enabled: systemTools.adviceTextEnabled
                        options: [
                            { label: I18n.t("15 秒"), ms: 15000 },
                            { label: I18n.t("30 秒"), ms: 30000 },
                            { label: I18n.t("60 秒"), ms: 60000 },
                            { label: I18n.t("120 秒"), ms: 120000 }
                        ]
                        currentIndex: {
                            for (let i = 0; i < options.length; ++i)
                                if (options[i].ms === systemTools.adviceTimeoutMs) return i
                            return 0
                        }
                        onActivated: function(index) {
                            systemTools.adviceTimeoutMs = options[index].ms
                        }
                    }
                }
                // 本地文案模型档位（方案 §4.3）：完整版 239 MB 质量优先，
                // 裁剪版 81 MB（词表 39,504）生成更快；切换会重启 daemon 的子进程。
                // 体积从说明里拿掉（>12 字），只留「两种档位换来什么」这一句。
                SettingsRow {
                    showDivider: true
                    iconName: "s_cpu"
                    title: I18n.t("本地 AI 模型")
                    enabled: pageRoot.localInferenceAvailable
                    CarButton {
                        objectName: "adviceModelFull"
                        compact: true
                        text: I18n.t("完整版")
                        checked: hypervisorClient.adviceModelVariant === "full"
                        onClicked: hypervisorClient.adviceModelVariant = "full"
                    }
                    CarButton {
                        objectName: "adviceModelFast"
                        compact: true
                        text: I18n.t("裁剪版")
                        checked: hypervisorClient.adviceModelVariant === "fast"
                        onClicked: hypervisorClient.adviceModelVariant = "fast"
                    }
                }
                // 夜间自动推理：静默时段内 daemon 自己跑，不需要登录会话；
                // 连不到边时按本地推理处理，结果在登录页也会弹通知。
                // 云端在用时整行置灰并给出原因（nightUnavailableHint）。
                SettingsRow {
                    showDivider: true
                    iconName: "s_moon"
                    title: I18n.t("夜里自动检查")
                    enabled: hypervisorClient.nightAdviceAvailable
                    // 折叠箭头：行内动作按规范 §5.4 必须用 SettingsRowAction
                    // （禁用会变灰），不能用 IconButton。放在 Switch 左边，
                    // 槽宽只累加可见子项，Switch 不会被挤偏。
                    SettingsRowAction {
                        objectName: "adviceNightFold"
                        iconName: "s_chevron_right"
                        glyphRotation: pageRoot.nightSectionOpen ? 90 : 0
                        label: pageRoot.nightSectionOpen ? I18n.t("收起")
                                                         : I18n.t("展开")
                        onClicked: {
                            pageRoot.nightSectionOpen = !pageRoot.nightSectionOpen
                            pageRoot.writeFold("advice/night/section-open",
                                               pageRoot.nightSectionOpen)
                        }
                    }
                    Switch {
                        objectName: "adviceNightAdviceSwitch"
                        checked: hypervisorClient.nightAdviceEnabled
                        Binding on checked {
                            value: hypervisorClient.nightAdviceEnabled
                            restoreMode: Binding.RestoreNone
                        }
                        onToggled: {
                            const s = hypervisorClient.nightAdviceSettings()
                            hypervisorClient.setNightAdviceSettings(checked, s.start_min, s.end_min)
                        }
                        implicitHeight: Theme.hit
                    }
                }
                // v2.3：管理员可指定参与夜间推理的用户（不再只是 1/3/5 个
                // 最近登录）。点这一行弹出用户选择层，形态参考「时间 → 城市」：
                // 已选在上、可选在下，逐行勾选。
                SettingsRow {
                    id: nightUsersRow
                    showDivider: true
                    title: I18n.t("管理员可选择用户")
                    value: pageRoot.nightUsersLabel
                    // 折叠只影响可见性；行本身的禁用条件不变（云端在用时不可选、
                    // 非管理员看不到用户列表）。展开但开关关着时仍置灰只读。
                    visible: pageRoot.nightSectionOpen
                    enabled: hypervisorClient.nightAdviceAvailable
                             && hypervisorClient.nightAdviceEnabled
                             && sessionManager.isAdmin
                    SettingsRowAction {
                        objectName: "adviceNightUsersPick"
                        iconName: "s_manage_accounts"
                        label: I18n.t("选择参与夜间推理的用户")
                        onClicked: nightUserPicker.open()
                    }
                }

                SettingsRow {
                    id: nightWindowRow
                    showDivider: true
                    iconName: "s_schedule"
                    title: I18n.t("端侧本地 AI 推理时段")
                    // 只决定「夜间推理什么时候跑」，与播报静音彻底解耦
                    // （播报静音在「播报」段单独设置）。夜里自动检查关着时置灰。
                    visible: pageRoot.nightSectionOpen
                    enabled: hypervisorClient.nightAdviceAvailable
                             && hypervisorClient.nightAdviceEnabled
                    // 两个下拉 + 中间的破折号高度不一致，用固定尺寸的 Item 摆，
                    // 避免在 SettingsRow 的 Row 里给子项加垂直锚点。
                    Item {
                        width: nightStartBox.width + nightEndBox.width
                               + nightDash.implicitWidth + Theme.gap * 2
                        height: Theme.hit

                        SettingsPopupSelect {
                            id: nightStartBox
                            objectName: "adviceNightStartBox"
                            anchors.left: parent.left
                            anchors.verticalCenter: parent.verticalCenter
                            width: 132 * pageRoot.uiScale
                            label: I18n.t("端侧本地 AI 推理时段开始")
                            enabled: nightWindowRow.enabled
                            options: pageRoot.nightSlotOptions
                            onActivated: function(index) {
                                const s = hypervisorClient.nightAdviceSettings()
                                hypervisorClient.setNightAdviceSettings(s.enabled,
                                                                        index * 60,
                                                                        s.end_min)
                            }
                        }
                        CarText {
                            id: nightDash
                            anchors.left: nightStartBox.right
                            anchors.leftMargin: Theme.gap / 2
                            anchors.verticalCenter: parent.verticalCenter
                            text: I18n.t("至")
                            fontPixelSize: Theme.fontDesc
                        }
                        SettingsPopupSelect {
                            id: nightEndBox
                            objectName: "adviceNightEndBox"
                            anchors.left: nightDash.right
                            anchors.leftMargin: Theme.gap / 2
                            anchors.verticalCenter: parent.verticalCenter
                            width: 132 * pageRoot.uiScale
                            label: I18n.t("端侧本地 AI 推理时段结束")
                            enabled: nightWindowRow.enabled
                            options: pageRoot.nightSlotOptions
                            onActivated: function(index) {
                                const s = hypervisorClient.nightAdviceSettings()
                                hypervisorClient.setNightAdviceSettings(s.enabled,
                                                                        s.start_min,
                                                                        index * 60)
                            }
                        }
                        // 用本地镜像属性驱动下拉框：原来看起来是"绑定"，但 value 里
                        // 调的是 nightAdviceSettings() 函数，不产生依赖，外部改了
                        // 时段也不会重算。
                        Binding {
                            target: nightStartBox
                            property: "currentIndex"
                            value: Math.round(pageRoot.nightStartMin / 60)
                            restoreMode: Binding.RestoreNone
                        }
                        Binding {
                            target: nightEndBox
                            property: "currentIndex"
                            value: Math.round(pageRoot.nightEndMin / 60)
                            restoreMode: Binding.RestoreNone
                        }
                    }
                }
                // 折叠摘要：规范 §1 要求状态进 value、不许写成标题下面的灰小字，
                // 所以这里是一条完整的设置行（无图标、无控件），不是裸 CarText。
                // §5.4「不留半成品」要求同一列表里每行都有图标，所以补上行首图标。
                SettingsRow {
                    objectName: "adviceNightSectionSummary"
                    visible: !pageRoot.nightSectionOpen
                    iconName: "s_manage_accounts"
                    title: I18n.t("进行夜间推理的用户")
                    value: pageRoot.nightSectionSummary
                }
            }
        }
    }

    // ---- 播报 ----
    Component {
        id: speechSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("自动播报")
                iconName: "s_bell"
                // 2026-12 修正：这张卡不再「整卡折叠」。
                // 之前把箭头放在卡片标题行，一点连「手动提建议后播报」「自动播报」
                // 两个开关一起收掉，两个开关被埋进折叠区 —— 用户实测认为这是错的。
                // 现在只有一个折叠范围：箭头在「自动播报」那一行内，
                // 收起来的是它下面的「间隔」「级别」，两个开关始终可见。
                // 手动提建议后播报：只管「用户点了提建议」这一条路径。
                // 原名「语音播报建议」会让人以为有建议就自动念，实际自动那部分
                // 由下面的「自动播报」独立控制。
                // 语音播报开关（「声音」页）关着时整行置灰，原因由提示给出。
                SettingsRow {
                    showDivider: true
                    iconName: "s_volume"
                    title: I18n.t("手动提建议后播报")
                    enabled: systemTools.speechEnabled
                    Switch {
                        objectName: "adviceSpeechSwitch"
                        checked: systemTools.speechAdviceEnabled
                        Binding on checked {
                            value: systemTools.speechAdviceEnabled
                            restoreMode: Binding.RestoreNone
                        }
                        onToggled: systemTools.setSpeechAdviceEnabled(checked)
                        implicitHeight: Theme.hit
                    }
                }
                // 自动播报：按间隔检查，达到风险门槛就开口。
                // 与「手动提建议后播报」是两件独立的事，不再共用一个名字。
                SettingsRow {
                    showDivider: true
                    iconName: "s_bell"
                    title: I18n.t("自动播报")
                    enabled: systemTools.speechEnabled
                    // 折叠箭头：与「模型段 → 夜里自动检查」同一套做法 ——
                    // 箭头在行内、开关左边，只收它下面的「间隔」「级别」。
                    SettingsRowAction {
                        objectName: "adviceAutoCardFold"
                        iconName: "s_chevron_right"
                        glyphRotation: pageRoot.autoCardOpen ? 90 : 0
                        label: pageRoot.autoCardOpen ? I18n.t("收起") : I18n.t("展开")
                        onClicked: {
                            pageRoot.autoCardOpen = !pageRoot.autoCardOpen
                            pageRoot.writeFold("advice/speech/auto-card-open",
                                               pageRoot.autoCardOpen)
                        }
                    }
                    Switch {
                        objectName: "adviceAutoSpeechSwitch"
                        checked: systemTools.autoAdviceSpeechEnabled
                        Binding on checked {
                            value: systemTools.autoAdviceSpeechEnabled
                            restoreMode: Binding.RestoreNone
                        }
                        onToggled: systemTools.setAutoAdviceSpeechEnabled(checked)
                        implicitHeight: Theme.hit
                    }
                }
                // 自动播报间隔：复用同步间隔那套档位与下拉组件。
                SettingsRow {
                    id: autoSpeechIntervalRow
                    showDivider: true
                    title: I18n.t("自动播报间隔")
                    // 联动的折叠范围只到这里为止：自动播报关掉时这两行收起，
                    // 上面两个并列开关仍然可见。
                    visible: pageRoot.autoCardOpen && systemTools.autoAdviceSpeechEnabled
                    enabled: systemTools.speechEnabled && systemTools.autoAdviceSpeechEnabled
                    SettingsPopupSelect {
                        objectName: "adviceAutoSpeechIntervalBox"
                        // 不设固定宽度：短文本（「1 小时」）在固定 132 宽的触发器里
                        // 会左对齐、右侧留一大块空白，看起来没贴右。用 implicitWidth
                        // 跟着内容走，slot 的 x 也就真正贴到行尾。
                        label: I18n.t("自动播报间隔")
                        // 绑行而不是 parent：Item.enabled 只屏蔽事件、不改子项属性值，
                        // parent.enabled 永远是 true，禁用态的文字箭头不会变灰。
                        enabled: autoSpeechIntervalRow.enabled
                        options: pageRoot.autoSpeechIntervalLabels.map(function(text) {
                            return { label: text }
                        })
                        currentIndex: pageRoot.autoSpeechIntervalIndex(
                                          systemTools.autoAdviceIntervalMin)
                        onActivated: function(index) {
                            systemTools.setAutoAdviceIntervalMin(
                                pageRoot.autoSpeechIntervalOptions[index])
                        }
                    }
                }
                // 自动播报风险门槛：默认「仅严重」，避免频繁打断。
                SettingsRow {
                    id: autoSpeechRiskRow
                    showDivider: true
                    title: I18n.t("自动播报级别")
                    visible: pageRoot.autoCardOpen && systemTools.autoAdviceSpeechEnabled
                    enabled: systemTools.speechEnabled && systemTools.autoAdviceSpeechEnabled
                    SettingsPopupSelect {
                        objectName: "adviceAutoSpeechRiskBox"
                        // 同上：不设固定宽度，避免短文本居中留白。
                        label: I18n.t("自动播报级别")
                        enabled: autoSpeechRiskRow.enabled
                        options: [
                            { label: I18n.t("仅严重") },
                            { label: I18n.t("严重与关注") },
                            { label: I18n.t("全部") }
                        ]
                        currentIndex: pageRoot.autoSpeechRiskIndex(
                                          systemTools.autoAdviceRisk)
                        onActivated: function(index) {
                            systemTools.setAutoAdviceRisk(
                                pageRoot.autoSpeechRiskValues[index])
                        }
                    }
                }
            }

            // v2.3：夜间播报独立成卡片——它管的是「夜里要不要出声」，
            // 与上面的自动播报（间隔/级别）不是一回事。
            // 整卡可折叠（规范 §7.8：节级操作放标题行右侧）：箭头 + 收起时的摘要
            // 都走 SettingsSection 的 trailing 槽位；夜里自动检查一关会自动收起，
            // 但箭头永远可点，收起后还能手动再展开。
            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("夜间播报")
                iconName: "s_moon"
                trailingText: pageRoot.nightCardOpen ? "" : pageRoot.nightCardSummary
                trailingIcon: "s_chevron_right"
                trailingIconRotation: pageRoot.nightCardOpen ? 90 : 0
                onTrailingClicked: {
                    pageRoot.nightCardOpen = !pageRoot.nightCardOpen
                    pageRoot.writeFold("advice/speech/night-card-open", pageRoot.nightCardOpen)
                }

                // 夜间语音播报：默认关。夜里只弹通知不发声，避免吵醒用户。
                SettingsRow {
                    showDivider: true
                    iconName: "s_volume"
                    title: I18n.t("夜间建议语音播报")
                    visible: pageRoot.nightCardOpen
                    enabled: pageRoot.nightSpeechAvailable
                    Switch {
                        objectName: "adviceNightSpeechSwitch"
                        checked: hypervisorClient.nightAdviceSpeech
                        Binding on checked {
                            value: hypervisorClient.nightAdviceSpeech
                            restoreMode: Binding.RestoreNone
                        }
                        onToggled: hypervisorClient.nightAdviceSpeech = checked
                        implicitHeight: Theme.hit
                    }
                }
                // v2.3：早晨聚合播报——夜间建议不立即念，攒到静默时段结束后
                // 一次性播。与「夜间建议语音播报」互斥：立即播开着时这一项置灰，
                // 否则同一条建议会被念两遍。
                SettingsRow {
                    showDivider: true
                    iconName: "s_sunrise"
                    title: I18n.t("早晨聚合播报")
                    visible: pageRoot.nightCardOpen
                    enabled: pageRoot.nightSpeechAvailable
                             && !hypervisorClient.nightAdviceSpeech
                    Switch {
                        objectName: "adviceMorningDigestSwitch"
                        checked: systemTools.morningDigestEnabled
                        Binding on checked {
                            value: systemTools.morningDigestEnabled
                            restoreMode: Binding.RestoreNone
                        }
                        onToggled: {
                            systemTools.setMorningDigestEnabled(checked)
                            // 开启聚合就不再立即播：两个都开会重复。
                            if (checked) hypervisorClient.nightAdviceSpeech = false
                        }
                        implicitHeight: Theme.hit
                    }
                }

                // 云模式下这两个开关管的是「云端建议的播报」：云自动推理在夜间时段
                // 给出的建议会走同一套分发（Main.qml 的 dispatchNightAdvice）。
                SettingsHint {
                    visible: !hypervisorClient.nightAdviceAvailable
                    iconName: "s_cloud"
                    text: I18n.t("云端自动推理在跑：这里的开关控制云端建议的播报")
                }

                SettingsRow {
                    id: speechQuietRow
                    showDivider: true
                    iconName: "s_moon"
                    title: I18n.t("播报静音时段")
                    visible: pageRoot.nightCardOpen
                    // 只决定「什么时候不发声」，与夜间推理何时跑无关。
                    // 联动：夜间语音播报或早晨聚合播报任一个开着才可调；
                    // 两个都关时夜里只剩弹通知，调静音没有意义。
                    enabled: hypervisorClient.nightAdviceSpeech
                             || systemTools.morningDigestEnabled
                    Item {
                        width: quietStartBox.width + quietEndBox.width
                               + quietDash.implicitWidth + Theme.gap * 2
                        height: Theme.hit

                        SettingsPopupSelect {
                            id: quietStartBox
                            objectName: "speechQuietStartBox"
                            anchors.left: parent.left
                            anchors.verticalCenter: parent.verticalCenter
                            width: 132 * pageRoot.uiScale
                            label: I18n.t("播报静音开始")
                            enabled: speechQuietRow.enabled
                            options: pageRoot.nightSlotOptions
                            currentIndex: Math.round(systemTools.speechQuietStartMin / 60)
                            onActivated: function(index) {
                                systemTools.setSpeechQuietHours(index * 60,
                                                                systemTools.speechQuietEndMin)
                            }
                        }
                        CarText {
                            id: quietDash
                            anchors.left: quietStartBox.right
                            anchors.leftMargin: Theme.gap / 2
                            anchors.verticalCenter: parent.verticalCenter
                            text: I18n.t("至")
                            fontPixelSize: Theme.fontDesc
                        }
                        SettingsPopupSelect {
                            id: quietEndBox
                            objectName: "speechQuietEndBox"
                            anchors.left: quietDash.right
                            anchors.leftMargin: Theme.gap / 2
                            anchors.verticalCenter: parent.verticalCenter
                            width: 132 * pageRoot.uiScale
                            label: I18n.t("播报静音结束")
                            enabled: speechQuietRow.enabled
                            options: pageRoot.nightSlotOptions
                            currentIndex: Math.round(systemTools.speechQuietEndMin / 60)
                            onActivated: function(index) {
                                systemTools.setSpeechQuietHours(systemTools.speechQuietStartMin,
                                                                index * 60)
                            }
                        }
                    }
                }
            }
        }
    }

    // ---- 出网 ----
    Component {
        id: egressSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("出网")
                iconName: "s_lan"
                SettingsRow {
                    title: I18n.t("群体匿名分析")
                    description: I18n.t("满 5 人才上报")
                    Switch {
                        id: groupAnalyticsSwitch
                        objectName: "groupAnalyticsSwitch"
                        Binding {
                            target: groupAnalyticsSwitch
                            property: "checked"
                            value: privacySettings.groupAnalyticsEnabled
                        }
                        onClicked: privacySettings.groupAnalyticsEnabled =
                                   !privacySettings.groupAnalyticsEnabled
                    }
                }
                SettingsRow {
                    showDivider: true
                    title: I18n.t("脱敏趋势上报")
                    description: I18n.t("关闭后不再上报")
                    Switch {
                        id: l1OutSwitch
                        objectName: "l1OutSwitch"
                        Binding {
                            target: l1OutSwitch
                            property: "checked"
                            value: privacySettings.l1OutEnabled
                        }
                        onClicked: privacySettings.l1OutEnabled =
                                   !privacySettings.l1OutEnabled
                    }
                }
                SettingsRow {
                    showDivider: true
                    danger: true
                    title: I18n.t("恢复默认")
                    SettingsRowAction {
                        objectName: "privacyResetDefaults"
                        iconName: "s_refresh"
                        label: I18n.t("重置")
                        visible: !pageRoot.confirmingReset
                        onClicked: pageRoot.confirmingReset = true
                    }
                    SettingsRowAction {
                        iconName: "s_check_circle"
                        label: I18n.t("确认")
                        visible: pageRoot.confirmingReset
                        onClicked: pageRoot.resetPrivacy()
                    }
                    SettingsRowAction {
                        iconName: "s_close"
                        label: I18n.t("取消")
                        visible: pageRoot.confirmingReset
                        onClicked: pageRoot.confirmingReset = false
                    }
                }
            }
        }
    }

    // ---- 云端 ----
    Component {
        id: cloudSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("云端")
                iconName: "s_cloud"
                // v2.3：出网授权合并到「安全 → 脱敏趋势上报」，本页不再重复
                // 一个语义相同的开关（原来两个开关都表达「允许联网」，却拦在
                // 不同层）。这里只保留「是否主动用云端」这一层偏好；前级没开
                // 时本行整行置灰，不点不动。
                SettingsRow {
                    iconName: "s_cloud"
                    title: I18n.t("自动用云端 AI")
                    description: I18n.t("只发脱敏趋势")
                    enabled: pageRoot.cloudUsable && hypervisorClient.adviceEgressAllowed
                    Switch {
                        objectName: "adviceCloudAutoSwitch"
                        checked: hypervisorClient.cloudAdviceAuto
                        Binding on checked {
                            value: hypervisorClient.cloudAdviceAuto
                            restoreMode: Binding.RestoreNone
                        }
                        onToggled: hypervisorClient.cloudAdviceAuto = checked
                        implicitHeight: Theme.hit
                    }
                }
                // 云端建议是否算「夜间建议」（2026-12）：
                // 开 → 推理时段内云端给出的建议走「夜间语音 / 早晨聚合」；
                // 关 → 云端建议一律不出声，只弹通知（连「自动播报」也跳过它）。
                // 默认关，不改变云用户原有的安静体验。
                SettingsRow {
                    showDivider: true
                    iconName: "s_moon"
                    title: I18n.t("云端建议夜间播报")
                    description: I18n.t("按推理时段把云端建议当作夜间建议")
                    // 与上一行「自动用云端 AI」同一套前置条件：出网授权 + 云可用，
                    // 再要求自动云推理确实开着。原来只判了 cloudAdviceAuto 的值，
                    // 于是上一行因前置条件灰着、这一行却还亮着能点。
                    enabled: pageRoot.cloudUsable
                             && hypervisorClient.adviceEgressAllowed
                             && hypervisorClient.cloudAdviceAuto
                    Switch {
                        objectName: "adviceCloudNightSwitch"
                        checked: systemTools.cloudNightAdviceEnabled
                        Binding on checked {
                            value: systemTools.cloudNightAdviceEnabled
                            restoreMode: Binding.RestoreNone
                        }
                        onToggled: systemTools.setCloudNightAdviceEnabled(checked)
                        implicitHeight: Theme.hit
                    }
                }

                // 间隔档位：分钟级，最小 1 min。档位之外的当前值落回 30 分钟档显示。
                // 「上次同步」是状态，按规范 §二进 value；间隔本身由下拉框显示，
                // 不再塞成标题下面的一行灰字（原来两件事挤在一个 description 里）。
                SettingsRow {
                    showDivider: true
                    title: I18n.t("同步间隔")
                    value: pageRoot.lastSyncText
                    enabled: hypervisorClient.cloudAdviceAvailable
                    // 统一走设置页的下拉（SettingsPopupSelect），不再用裸 ComboBox：
                    // 弹层皮肤、选中打勾、滚动都在组件里，和静默时段一致。
                    SettingsPopupSelect {
                        objectName: "adviceCloudIntervalBox"
                        width: 132 * pageRoot.uiScale
                        label: I18n.t("同步间隔")
                        options: pageRoot.cloudIntervalLabels.map(function(text) {
                            return { label: text }
                        })
                        // 自动同步关掉时这个值没有意义，只禁下拉，行标题保持可读。
                        enabled: pageRoot.cloudUsable && hypervisorClient.cloudAdviceAuto
                        // 档位之外的当前值由 cloudIntervalIndex 落回 30 分钟档。
                        currentIndex: pageRoot.cloudIntervalIndex(hypervisorClient.cloudAdviceIntervalMin)
                        onActivated: function(index) {
                            hypervisorClient.cloudAdviceIntervalMin =
                                pageRoot.cloudIntervalOptions[index]
                        }
                    }
                }
                // 早晨补送云端：云端在用时夜间本地推理会被停掉，整晚的趋势没人算，
                // 由这里在静默时段结束后把 24h 窗口补送一次（数据补报，不是语音）。
                // 名字里不再提“报时”——代码里有独立的 30 分钟定时器兜底调用，
                // 不依赖整点报时。
                //
                // 依赖两项前置：脱敏趋势上报（出网授权）与「自动用云端 AI」。
                // 任一没开，这个开关永远不生效，所以整行置灰、不可点（与天气
                // 自动播报的口径一致）。
                SettingsRow {
                    showDivider: true
                    iconName: "s_sunrise"
                    title: I18n.t("早晨补送云端")
                    description: I18n.t("夜间未检查时补送")
                    enabled: pageRoot.cloudUsable
                             && hypervisorClient.adviceEgressAllowed
                             && hypervisorClient.cloudAdviceAuto
                    Switch {
                        objectName: "adviceMorningBatchSwitch"
                        checked: hypervisorClient.morningCloudBatch
                        Binding on checked {
                            value: hypervisorClient.morningCloudBatch
                            restoreMode: Binding.RestoreNone
                        }
                        onToggled: hypervisorClient.morningCloudBatch = checked
                        implicitHeight: Theme.hit
                    }
                }
            }
        }
    }



}
