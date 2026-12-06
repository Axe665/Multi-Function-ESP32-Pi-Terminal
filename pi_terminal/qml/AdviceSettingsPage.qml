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
// 刻意保留的旧接口（删了外部赋值/连接会报 non-existent，现在没有视觉作用）：
// 1) pickedSection：旧版分类卡字段，新外壳只写 currentIndex；这里只做 <0 归零。
// 2) open / slidingOut：外部翻 open，页面维持滑出状态位。
// 3) closeRequested / panelAnimationPicked：留待宿主接入。
//
// 图标：规范 §五禁掉 s_circuit_board / s_psychology / s_settings / s_sync 之后，
// 本页凡是「图标不说明任何事」的行一律不配图标（iconName 留空）；分段药丸也只留文字。
// 仍然保留的都是能一眼读懂的：s_play（打开动画）、s_volume（播报）、s_bell（夜里）、
// s_schedule（时段）。
Item {
    id: pageRoot
    objectName: "adviceSettingsPage"

    property bool open: false
    property real uiScale: 1
    // 当前分段（0 运行状态 / 1 本地 AI / 2 网络与接入 / 3 来源说明）。
    // 名字沿用旧版分类卡字段，实际驱动内容的是 currentIndex。
    property int pickedSection: 0
    onPickedSectionChanged: if (pickedSection < 0) pickedSection = 0

    // 顶栏分段按钮的数据源：SettingsPage 顶栏按这个数组渲染药丸。
    // 药丸只写文字，不再带图标——s_activity / s_psychology / s_info 这几个符号
    // 用户反馈「完全意义不明」（规范 §五）。
    // 原第 3 段「网络与接入」已搬到网络分类的「边与云/连通性」段，这里只剩 3 段。
    readonly property var segments: [
        { key: "status", title: I18n.t("运行状态"), icon: "s_activity" },
        { key: "local",  title: I18n.t("本地 AI"),  icon: "s_cpu" },
        { key: "source", title: I18n.t("来源说明"), icon: "s_link" }
    ]
    // SettingsPage.pickSegment() 写这里切段。
    property alias currentIndex: segmented.currentIndex
    signal segmentActivated(int index)

    // 嵌在设置页右栏里：高度由内容决定，外层 Flickable 才能滚到底。
    implicitHeight: segmented.implicitHeight
    // 关闭时保留一小段滑出动画：visible 由这个显式状态控制，不从 x 推导。
    property bool slidingOut: false

    // keyboardRequested / notifyRequested 两个信号原来只被配对码输入框与配对结果
    // 用到，已随内容搬到 EdgeCloudSettings.qml；本页不再保留，免得出现
    // 「声明了没人发、也没人接」的死接口。
    // 切换了助手面板动画，往上冒泡到 Main（它持有实际生效的属性）。
    signal panelAnimationPicked(string style)
    // 外层关闭入口：当前没有连接方，保留是为了外部赋值/连接不报 non-existent。
    signal closeRequested()

    readonly property int slideMs: 240

    onOpenChanged: {
        if (open) {
            slidingOut = false
        } else if (width > 1) {
            // 只有确实滑出去过才需要补滑出动画；宽度异常时直接收掉，不要卡在可见态。
            slidingOut = true
        }
    }
    Timer {
        id: slideOutTimer
        interval: pageRoot.slideMs + 40
        onTriggered: pageRoot.slidingOut = false
    }
    Connections {
        target: pageRoot
        function onSlidingOutChanged() {
            if (pageRoot.slidingOut) slideOutTimer.restart()
        }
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
        if (typeof hypervisorClient === "undefined") return I18n.t("HyperVisor 未配置")
        const state = hypervisorClient.connected ? hypervisorClient.status : "offline"
        if (state === "ready") return I18n.t("在线")
        if (state === "refreshing") return I18n.t("正在刷新建议")
        if (state === "not_ready") return I18n.t("已连接，等待会话")
        if (state === "waiting_login") return I18n.t("登录后才能看")
        if (state === "error") return I18n.t("不可用 · %1").arg(hypervisorClient.lastError)
        return I18n.t("正在连接")
    }
    // 本地文案模型的四种状态：没装 / 装好但还没用过 / 正常工作 / 用不了
    // （具体原因压到下面那条提示里）。状态进 value，宽度只有行的 38%，所以写短词。
    readonly property bool modelReady: hypervisorClient.adviceTextReady
    readonly property color modelStateColor: pageRoot.modelReady ? Theme.foreground : Theme.warning
    readonly property string modelStateText: {
        if (hypervisorClient.modelStatus === "missing") return I18n.t("未安装")
        if (hypervisorClient.adviceTextReady) return I18n.t("正常工作")
        if (hypervisorClient.adviceTextDegradedReason !== "") return I18n.t("降级运行")
        return I18n.t("已装好，未使用")
    }
    // 助手面板搬到本页的三项链路状态（原来在面板的「建议链路 / 本地模型」卡里）。
    readonly property bool cloudChannelOn: hypervisorClient.cloudAdviceAvailable
    readonly property string cloudChannelText: cloudChannelOn ? I18n.t("可用") : I18n.t("不可用")
    readonly property color cloudChannelColor: cloudChannelOn ? Theme.foreground : Theme.warning
    readonly property bool edgeChannelOn: hypervisorClient.l1outConfigured
    readonly property string edgeChannelText: edgeChannelOn ? I18n.t("已配置") : I18n.t("未配置")
    readonly property color edgeChannelColor: edgeChannelOn ? Theme.foreground : Theme.warning
    readonly property string inferenceStateText: hypervisorClient.localInference
                                                  ? I18n.t("推理中") : I18n.t("空闲")
    readonly property string modelReasonHint: {
        if (hypervisorClient.adviceTextReady || hypervisorClient.modelStatus === "missing") return ""
        const reason = hypervisorClient.adviceTextDegradedReason
        return reason !== "" ? I18n.t("本地 AI 用不了：%1").arg(pageRoot.modelReasonText(reason)) : ""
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
    readonly property string timeoutText: Math.round(systemTools.adviceTimeoutMs / 1000) + " 秒"

    // ------------------------------------------------------------ 夜间推理
    // 夜间时段的本地镜像：nightAdviceSettings() 是函数不是属性，直接写进 Binding
    // 不产生依赖、外部改了也不会重算。缓存成属性后才有依赖关系。
    property int nightStartMin: 0
    property int nightEndMin: 0
    function slotLabel(index) {
        const total = Math.max(0, Math.min(47, index)) * 30
        const h = Math.floor(total / 60)
        const m = total % 60
        return (h < 10 ? "0" : "") + h + ":" + (m < 10 ? "0" : "") + m
    }
    // 两个下拉共用的 48 档选项。label 必须是「09:30」这样的时间，不能把下标
    // 直接交给下拉去渲染：ComboBox { model: 48 } 时按钮上有 displayText 兜着，
    // 弹层 delegate 里却还是 0..47 的裸数字，用户反馈完全看不懂那是什么时候。
    readonly property var nightSlotOptions: {
        const out = []
        for (let i = 0; i < 48; ++i)
            out.push({ label: slotLabel(i) })
        return out
    }
    function reloadNight() {
        if (typeof hypervisorClient === "undefined" || !hypervisorClient) return
        const s = hypervisorClient.nightAdviceSettings()
        pageRoot.nightStartMin = s.start_min || 0
        pageRoot.nightEndMin = s.end_min || 0
    }
    Component.onCompleted: pageRoot.reloadNight()
    Connections {
        target: (typeof hypervisorClient !== "undefined") ? hypervisorClient : null
        function onNightAdviceSettingsChanged() { pageRoot.reloadNight() }
    }
    readonly property string nightUnavailableHint: {
        if (hypervisorClient.nightAdviceAvailable) return ""
        const reason = hypervisorClient.nightAdviceUnavailableReason
        return reason !== "" ? reason : I18n.t("暂时不可用")
    }

    // ------------------------------------------------------------ 云端同步
    readonly property bool cloudUsable: hypervisorClient.cloudAdviceAvailable
                                        && hypervisorClient.cloudAdviceUnavailableReason === ""
    readonly property string cloudUnavailableHint: {
        const reason = hypervisorClient.cloudAdviceUnavailableReason
        if (reason !== "") return reason
        return hypervisorClient.cloudAdviceAvailable ? "" : I18n.t("边不可用，暂时只能本地推理")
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
    readonly property string lastSyncText: {
        const sec = hypervisorClient.cloudAdviceLastRunAgoSec
        if (sec < 0) return ""
        if (sec < 60) return I18n.t("%1 秒前同步过").arg(sec)
        return I18n.t("%1 分钟前同步过").arg(Math.floor(sec / 60))
    }
    // 语音播报建议依赖「声音与语音」的总开关；总开关关着时本项置灰并说明原因。
    readonly property string speechHint: systemTools.speechEnabled
                                         ? "" : I18n.t("先开「声音与语音」总开关")

    // 边配对与扫描相关的一整块（pairAddress / pairCode / pairStatus /
    // confirmingUnpair / nowTick / pairLocked / pairLockedText / scanStateText
    // 及其函数）已随 UI 搬到 EdgeCloudSettings.qml；本页不再引用
    // edgePairing / edgeDiscovery。

    // ------------------------------------------------------------ 来源说明
    readonly property string adviceSourceLabel: {
        if (hypervisorClient.adviceSource === "api") return I18n.t("云端 AI")
        if (hypervisorClient.adviceOrigin === "model") return I18n.t("终端本地 AI")
        return I18n.t("系统判断")
    }

    // ------------------------------------------------------------ 分段内容
    // 分段按钮由 SettingsPage 顶栏渲染（页面把 segments 上报给宿主），这里只按
    // currentIndex 装载当前段。旧版的滑入外壳、返回键、页内标题都已去掉。
    // 不再套一层 ColumnLayout：嵌套布局在窄宽下会触发 Layout polish loop。
    SettingsSegmented {
        id: segmented
        objectName: "adviceSettingsSegmented"
        width: pageRoot.width
        // 3 段：网络与接入整段已搬到「网络 → 边与云/连通性」，currentIndex 合法范围 0–2。
        segments: [
            { key: "status", title: I18n.t("运行状态"), icon: "s_activity", component: statusSegment },
            { key: "local",  title: I18n.t("本地 AI"),  icon: "s_cpu", component: localSegment },
            { key: "source", title: I18n.t("来源说明"), icon: "s_link", component: sourceSegment }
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

                // 状态一律靠右进 value（规范 §二），不再塞成标题下面的灰小字；
                // 原来行首的 s_circuit_board / s_psychology 与行尾的对勾纯属装饰，
                // 一起删掉——状态本身有文字和颜色。
                SettingsRow {
                    title: I18n.t("建议链路")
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
    Component {
        id: localSegment

        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("本地 AI")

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
                    enabled: systemTools.adviceTextEnabled
                    opacity: systemTools.adviceTextEnabled ? 1.0 : 0.45
                    CarButton {
                        objectName: "adviceTimeout15"
                        compact: true
                        text: I18n.t("15 秒")
                        enabled: systemTools.adviceTextEnabled
                        checked: systemTools.adviceTimeoutMs === 15000
                        // adviceTimeoutMs 是 Q_PROPERTY，WRITE 函数不是 Q_INVOKABLE：
                        // 调 systemTools.setAdviceTimeoutMs(...) 在 QML 里是静默失败
                        // （旧版一直这么写，所以三个档位从来点不动）。给属性赋值才会
                        // 走 WRITE setAdviceTimeoutMs，NOTIFY 再回来刷新 checked。
                        onClicked: systemTools.adviceTimeoutMs = 15000
                    }
                    CarButton {
                        objectName: "adviceTimeout30"
                        compact: true
                        text: I18n.t("30 秒")
                        enabled: systemTools.adviceTextEnabled
                        checked: systemTools.adviceTimeoutMs === 30000
                        onClicked: systemTools.adviceTimeoutMs = 30000
                    }
                    CarButton {
                        objectName: "adviceTimeout60"
                        compact: true
                        text: I18n.t("60 秒")
                        enabled: systemTools.adviceTextEnabled
                        checked: systemTools.adviceTimeoutMs === 60000
                        onClicked: systemTools.adviceTimeoutMs = 60000
                    }
                    CarButton {
                        objectName: "adviceTimeout120"
                        compact: true
                        text: I18n.t("120 秒")
                        enabled: systemTools.adviceTextEnabled
                        checked: systemTools.adviceTimeoutMs === 120000
                        onClicked: systemTools.adviceTimeoutMs = 120000
                    }
                }

                // 本地文案模型档位（方案 §4.3）：完整版 239 MB 质量优先，
                // 裁剪版 81 MB（词表 39,504）生成更快；切换会重启 daemon 的子进程。
                // 体积从说明里拿掉（>12 字），只留「两种档位换来什么」这一句。
                SettingsRow {
                    showDivider: true
                    iconName: "s_cpu"
                    title: I18n.t("本地 AI 模型")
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

                // 建议播报：手动「提建议」与夜间自动推理的结果都读出来。
                // 总开关（「声音与语音」）关着时整行置灰，原因由下面的提示给出。
                SettingsRow {
                    showDivider: true
                    iconName: "s_volume"
                    title: I18n.t("语音播报建议")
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

                // 夜间自动推理：静默时段内 daemon 自己跑，不需要登录会话；
                // 连不到边时按本地推理处理，结果在登录页也会弹通知。
                // 云端在用时整行置灰并给出原因（nightUnavailableHint）。
                SettingsRow {
                    showDivider: true
                    iconName: "s_moon"
                    title: I18n.t("夜里自动检查")
                    enabled: hypervisorClient.nightAdviceAvailable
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

                // 夜间语音播报：默认关。夜里只弹通知不发声，避免吵醒用户。
                SettingsRow {
                    showDivider: true
                    iconName: "s_volume"
                    title: I18n.t("夜间建议语音播报")
                    enabled: hypervisorClient.nightAdviceAvailable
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

                // 静默时段：半小时粒度（0..47 共 48 档）。原来只有整点，且存 23:30
                // 会显示成 23:00——显示值与真实分钟不符。
                //
                // 下拉用设置页自己的 SettingsPopupSelect，不用 ComboBox：
                // 1) 选项文案来自 nightSlotOptions，弹层里是「22:30」这样的时间，
                //    不再是 0..47 的裸下标（截图反馈过「看不懂对应的时段」）；
                // 2) 48 档铺开 2688px，组件内部转成可滚动列表并把当前项滚到中间；
                // 3) 弹层皮肤与设置页圆角卡片同一套，不是 Material 的灰底大列表。
                SettingsRow {
                    showDivider: true
                    iconName: "s_schedule"
                    title: I18n.t("静默时段")
                    enabled: hypervisorClient.nightAdviceAvailable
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
                            label: I18n.t("静默时段开始")
                            options: pageRoot.nightSlotOptions
                            onActivated: function(index) {
                                const s = hypervisorClient.nightAdviceSettings()
                                hypervisorClient.setNightAdviceSettings(s.enabled,
                                                                        index * 30,
                                                                        s.end_min)
                            }
                        }
                        CarText {
                            id: nightDash
                            anchors.left: nightStartBox.right
                            anchors.leftMargin: Theme.gap / 2
                            anchors.verticalCenter: parent.verticalCenter
                            text: "—"
                            fontPixelSize: Theme.fontNote
                        }
                        SettingsPopupSelect {
                            id: nightEndBox
                            objectName: "adviceNightEndBox"
                            anchors.left: nightDash.right
                            anchors.leftMargin: Theme.gap / 2
                            anchors.verticalCenter: parent.verticalCenter
                            width: 132 * pageRoot.uiScale
                            label: I18n.t("静默时段结束")
                            options: pageRoot.nightSlotOptions
                            onActivated: function(index) {
                                const s = hypervisorClient.nightAdviceSettings()
                                hypervisorClient.setNightAdviceSettings(s.enabled,
                                                                        s.start_min,
                                                                        index * 30)
                            }
                        }
                        // 用本地镜像属性驱动下拉框：原来看起来是"绑定"，但 value 里
                        // 调的是 nightAdviceSettings() 函数，不产生依赖，外部改了
                        // 时段也不会重算。
                        Binding {
                            target: nightStartBox
                            property: "currentIndex"
                            value: Math.round(pageRoot.nightStartMin / 30)
                            restoreMode: Binding.RestoreNone
                        }
                        Binding {
                            target: nightEndBox
                            property: "currentIndex"
                            value: Math.round(pageRoot.nightEndMin / 30)
                            restoreMode: Binding.RestoreNone
                        }
                    }
                }
            }

            SettingsHint {
                visible: pageRoot.speechHint !== ""
                iconName: "s_info"
                text: pageRoot.speechHint
            }

            SettingsHint {
                visible: pageRoot.nightUnavailableHint !== ""
                iconName: "s_warning"
                warning: true
                text: pageRoot.nightUnavailableHint
            }

            // 云推理（经边）：边存在时默认把脱敏趋势自动上报给边做云推理，用户可关。
            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("云端 AI")

                // 「允许建议联网」是硬门：关着时即使边可用也不出端，
                // 建议完全由本机生成。它是用户对「数据会不会离开本机」的显式授权，
                // 不能藏在「自动用云端 AI」下面（那个只管频率）。
                SettingsRow {
                    iconName: "s_lan"
                    title: I18n.t("允许建议联网")
                    description: hypervisorClient.networkAdviceAllowed
                                 ? I18n.t("边在线时用云端生成建议")
                                 : I18n.t("只用本机推理，不出网")
                    Switch {
                        objectName: "adviceNetworkSwitch"
                        checked: hypervisorClient.networkAdviceAllowed
                        Binding on checked {
                            value: hypervisorClient.networkAdviceAllowed
                            restoreMode: Binding.RestoreNone
                        }
                        onToggled: hypervisorClient.networkAdviceAllowed = checked
                        implicitHeight: Theme.hit
                    }
                }

                SettingsRow {
                    showDivider: true
                    iconName: "s_cloud"
                    title: I18n.t("自动用云端 AI")
                    description: I18n.t("只发脱敏趋势")
                    enabled: pageRoot.cloudUsable && hypervisorClient.networkAdviceAllowed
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

                // 间隔档位：分钟级，最小 1 min。档位之外的当前值落回 30 分钟档显示。
                // 「上次同步」是状态，按规范 §二进 value；间隔本身由下拉框显示，
                // 不再塞成标题下面的一行灰字（原来两件事挤在一个 description 里）。
                SettingsRow {
                    showDivider: true
                    title: I18n.t("同步间隔")
                    value: pageRoot.lastSyncText
                    enabled: hypervisorClient.cloudAdviceAvailable
                    ComboBox {
                        id: cloudIntervalBox
                        objectName: "adviceCloudIntervalBox"
                        width: 132 * pageRoot.uiScale
                        height: Theme.hit
                        model: pageRoot.cloudIntervalLabels
                        // 自动同步关掉时这个值没有意义，只禁下拉，行标题保持可读。
                        enabled: pageRoot.cloudUsable && hypervisorClient.cloudAdviceAuto
                        onActivated: hypervisorClient.cloudAdviceIntervalMin =
                                     pageRoot.cloudIntervalOptions[currentIndex]
                        Binding {
                            target: cloudIntervalBox
                            property: "currentIndex"
                            value: pageRoot.cloudIntervalIndex(hypervisorClient.cloudAdviceIntervalMin)
                            restoreMode: Binding.RestoreNone
                        }
                    }
                }

                // 早上补报：夜间推理没在跑（云在用的状态）时，整晚的趋势没人管；
                // 早上第一次整点报时后把 24h 窗口一并送去边/云。整点报时总开关在
                // 「设置 → 声音与语音」。
                SettingsRow {
                    showDivider: true
                    iconName: "s_sunrise"
                    title: I18n.t("早上第一次报时后补报")
                    description: I18n.t("夜间未检查时补报")
                    enabled: pageRoot.cloudUsable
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

            SettingsHint {
                visible: pageRoot.cloudUnavailableHint !== ""
                iconName: "s_warning"
                warning: true
                text: pageRoot.cloudUnavailableHint
            }
        }
    }

    // ------------------------------------------------------------ 段 4：来源说明
    Component {
        id: sourceSegment

        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("建议从哪来")

                // 与建议页的 originLabel 保持同一判定顺序：payload 的 source 才是
                // 权威来源（api=云端覆盖），origin 只表示本地产出方式。
                // 来源是状态，进 value；行首原来那个 s_cloud / s_psychology / s_settings
                // 纯属装饰，删掉。
                SettingsRow {
                    title: I18n.t("当前来源")
                    value: pageRoot.adviceSourceLabel
                }

                // 来源判定压成三行，不再写整段说明：
                // 规则常驻 → 有网走边/云 → 断网且用户点「提建议」才在本机推理。
                SettingsRow {
                    showDivider: true
                    title: I18n.t("规则")
                    value: I18n.t("每次上报自动评估")
                }
                SettingsRow {
                    showDivider: true
                    title: I18n.t("边 / 云")
                    value: I18n.t("有网时送脱敏趋势")
                }
                SettingsRow {
                    showDivider: true
                    title: I18n.t("本机")
                    value: I18n.t("断网点「提建议」才跑")
                }

                SettingsRow {
                    showDivider: true
                    title: I18n.t("忽略规则")
                    value: I18n.t("指标变严重时会再出现")
                }

                // 特征数：本次建议依据的指标条数（HypervisorClient::adviceFeatureCount）。
                SettingsRow {
                    visible: hypervisorClient.adviceFeatureCount > 0
                    showDivider: true
                    title: I18n.t("参考数据")
                    value: I18n.t("%1 项指标").arg(hypervisorClient.adviceFeatureCount)
                }
            }
        }
    }
}
