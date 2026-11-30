import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 智能建议助手的三级页：具体分类的内容。
// 由 AdviceSettingsPage 的详情层承载（那一层自己负责 240ms 横移淡入，不再用 RightSlidePage）。
// 一个分类只显示一个分组，分组本身仍是 SettingsGroup，不另造视觉。
ColumnLayout {
    id: root
    objectName: "adviceSettingsDetail"

    // 0 运行状态 / 1 本地推理 / 2 网络与接入 / 3 来源说明
    property int section: 0
    // 边配对（原来在「设置 → 网络连接管理」的「发现边」分组里，按需求收到
    // 「网络与接入」这一节，和「断开当前边」放在一起）。
    property string pairAddress: ""
    property string pairCode: ""
    property string pairStatus: ""
    // 后端的拒绝原因是一串内部码（backend_error / low_logprob / too_long…），
    // 直接显示给用户等于没说。这里翻成一句人话，认不出来的原样保留，
    // 方便排查时还能看到真实原因。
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
    property real uiScale: 1
    // 推理超时档位；默认 15 s 在 C++（AdviceTextWriter::kDefaultTimeoutMs）。
    // 方案 §11.2 的预算是 p95 ≤ 15 s，档位从 15 s 起，不再提供「放宽到 2 分钟」。
    readonly property var timeoutOptions: [15, 30, 60]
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
    function reloadNight() {
        if (typeof hypervisorClient === "undefined" || !hypervisorClient) return
        const s = hypervisorClient.nightAdviceSettings()
        nightStartMin = s.start_min || 0
        nightEndMin = s.end_min || 0
    }
    Component.onCompleted: reloadNight()

    // 配对锁定的倒计时驱动（500ms 一次，只在网络与接入这一节需要）。
    property double nowTick: 0
    Timer {
        interval: 500
        repeat: true
        running: root.section === 2
        onTriggered: root.nowTick = Date.now()
    }
    function pairErrorText(code) {
        switch (String(code || "")) {
        case "LOCKED": return I18n.t("尝试次数太多，暂时锁定，请稍后再试")
        case "EXPIRED": return I18n.t("配对已过期，请重新发起配对")
        case "INVALID_CODE": return I18n.t("配对码不对，请核对边侧显示的数字")
        case "NOT_PAIRING": return I18n.t("还没有发起配对")
        case "UNREACHABLE": return I18n.t("连不上边，请检查网络")
        case "": return I18n.t("配对失败")
        default: return I18n.t("配对失败：%1").arg(code)
        }
    }
    // 助手面板的打开动画：slide = 从左侧滑入（老开始菜单那种），zoom = 左下角等比放大。
    // 存 systemTools 设置，面板每次打开时读一次；这里改完立刻写回，下次打开生效。
    property string panelAnimation: (typeof systemTools !== "undefined" && systemTools)
                                    ? (systemTools.settingsRead("advice/panelAnimation", "zoom")
                                       || "zoom") : "zoom"
    function setPanelAnimation(style) {
        panelAnimation = style
        if (typeof systemTools !== "undefined" && systemTools)
            systemTools.settingsWrite("advice/panelAnimation", style)
        panelAnimationPicked(style)
    }
    signal keyboardRequested()
    // 面板动画切换：冒泡到 Main.qml，让它持有的 advicePanelAnimation 立即生效。
    // 不能叫 panelAnimationChanged——那是属性 panelAnimation 自动生成的 change signal。
    signal panelAnimationPicked(string style)
    signal notifyRequested(string title, string message, bool important)

    spacing: Theme.gap

    // ------------------------------------------------------ 运行状态
    SettingsGroup {
        objectName: "adviceSettingsStatus"
        visible: root.section === 0
        Layout.fillWidth: true
        iconName: "monitor_heart"
        title: I18n.t("运行状态")
        subtitle: I18n.t("建议与终端本地 AI")
        accentColor: Theme.pastel

        ColumnLayout {
            Layout.fillWidth: true
            spacing: Theme.gap / 2

            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                text: {
                    if (typeof hypervisorClient === "undefined") return I18n.t("HyperVisor 未配置")
                    const state = hypervisorClient.connected ? hypervisorClient.status : "offline"
                    if (state === "ready") return I18n.t("连接：在线")
                    if (state === "refreshing") return I18n.t("连接：正在刷新建议")
                    if (state === "not_ready") return I18n.t("连接：已连接，等待会话")
                    if (state === "waiting_login") return I18n.t("连接：登录后才能看")
                    if (state === "error") return I18n.t("连接：不可用 · %1").arg(hypervisorClient.lastError)
                    return I18n.t("连接：正在连接")
                }
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                // 三种状态都要说清楚，不能因为某个说法难懂就把状态藏起来：
                //   没装 / 装好但还没用过 / 正常工作 / 用不了（附原因）
                // 「还没跑过」这类内部说法换成「还没用上」，信息不丢。
                visible: true
                color: hypervisorClient.adviceTextReady ? Theme.pastelSoft : Theme.warning
                text: {
                    if (hypervisorClient.modelStatus === "missing")
                        return I18n.t("这台设备没有终端本地 AI，建议用固定话术生成。")
                    if (hypervisorClient.adviceTextReady)
                        return I18n.t("终端本地 AI 正常工作，建议由它来写。")
                    const reason = hypervisorClient.adviceTextDegradedReason
                    if (!reason)
                        return I18n.t("本地 AI 已经装好，还没用上；现在由固定话术生成。")
                    return I18n.t("本地 AI 用不了（%1），现在用固定话术。")
                              .arg(root.modelReasonText(reason))
                }
            }
            // 边证书剩余天数在「设置 → 隐私与数据」，磁盘可用与 mDNS 状态在
            // 「设置 → 网络连接管理 / 关于本机」。这里只留建议链路本身的状态。
            // pastel 彩蛋不在这里提供开关：解锁后它只是助手面板顶栏最右侧的
            // 一个小徽章（见 AdviceWidgetsPanel.qml 的 adviceWidgetPastelBadge）。
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                CarText {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    fontPixelSize: Theme.fontNote
                    text: I18n.t("助手面板打开动画")
                }
                CarButton {
                    objectName: "advicePanelAnimSlide"
                    Layout.preferredWidth: 96 * root.uiScale
                    Layout.preferredHeight: 40 * root.uiScale
                    text: I18n.t("滑入")
                    checked: root.panelAnimation === "slide"
                    onClicked: root.setPanelAnimation("slide")
                }
                CarButton {
                    objectName: "advicePanelAnimZoom"
                    Layout.preferredWidth: 96 * root.uiScale
                    Layout.preferredHeight: 40 * root.uiScale
                    text: I18n.t("放大")
                    checked: root.panelAnimation !== "slide"
                    onClicked: root.setPanelAnimation("zoom")
                }
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                subdued: true
                text: I18n.t("设备级状态（证书、磁盘、局域网）在「设置」里查看。")
            }
        }
    }

    // ------------------------------------------------------ 推理
    SettingsGroup {
        objectName: "adviceSettingsInference"
        visible: root.section === 1
        Layout.fillWidth: true
        iconName: "memory"
        title: I18n.t("本地 AI")
        subtitle: I18n.t("无网络时点「提建议」才会在本机跑")
        accentColor: Theme.pastel

        ColumnLayout {
            Layout.fillWidth: true
            spacing: Theme.gap / 2

            CarText {
                Layout.fillWidth: true
                fontPixelSize: Theme.fontNote
                subdued: true
                text: I18n.t("最多等 %1 秒；超时的话先用规则给一句。")
                      .arg(Math.round(systemTools.adviceTimeoutMs / 1000))
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Repeater {
                    model: root.timeoutOptions
                    delegate: CarButton {
                        required property var modelData
                        text: I18n.t("%1 秒").arg(modelData)
                        checked: systemTools.adviceTimeoutMs === modelData * 1000
                        // adviceTimeoutMs 是 Q_PROPERTY，WRITE 函数不是 Q_INVOKABLE：
                        // 调 systemTools.setAdviceTimeoutMs(...) 在 QML 里是静默失败
                        // （旧版一直这么写，所以三个档位从来点不动）。给属性赋值才会
                        // 走 WRITE setAdviceTimeoutMs，NOTIFY 再回来刷新 checked。
                        onClicked: systemTools.adviceTimeoutMs = modelData * 1000
                    }
                }
                Item { Layout.fillWidth: true }
            }
            // 本地文案模型档位（方案 §4.3）：完整版 239 MB 质量优先，
            // 裁剪版 81 MB（词表 39,504）生成更快；切换会重启 daemon 的子进程。
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                subdued: true
                text: I18n.t("本地 AI 模型：完整版约 239 MB，写得更自然；裁剪版约 81 MB，出得更快。")
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Repeater {
                    model: [
                        { label: I18n.t("完整版（高质量慢速）"), value: "full" },
                        { label: I18n.t("裁剪版（低质量快速）"), value: "fast" }
                    ]
                    delegate: CarButton {
                        required property var modelData
                        text: modelData.label
                        checked: hypervisorClient.adviceModelVariant === modelData.value
                        onClicked: hypervisorClient.adviceModelVariant = modelData.value
                    }
                }
                Item { Layout.fillWidth: true }
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                subdued: true
                text: I18n.t("处理期间会先关掉媒体、浏览器和天气更新，结束后自动恢复。")
            }

            // 建议播报：手动「提建议」与夜间自动推理的结果都读出来。
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                CarText {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    fontPixelSize: Theme.fontNote
                    text: I18n.t("语音播报建议")
                }
                CarButton {
                    objectName: "adviceSpeechButton"
                    text: systemTools.speechAdviceEnabled ? I18n.t("已开启") : I18n.t("已关闭")
                    checked: systemTools.speechAdviceEnabled
                    enabled: systemTools.speechEnabled
                    onClicked: systemTools.setSpeechAdviceEnabled(!systemTools.speechAdviceEnabled)
                }
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                subdued: true
                text: I18n.t("总开关在「设置 → 声音与语音 → 中文语音播报」。"
                             + "开了整点报时的话，夜里的提醒不马上读，等早上第一次报时一起念。")
            }

            // 夜间自动推理：静默时段内 daemon 自己跑，不需要登录会话；
            // 连不到边时按本地推理处理，结果在登录页也会弹通知。
            Rectangle {
                Layout.fillWidth: true
                Layout.topMargin: Theme.gap / 2
                implicitHeight: 1
                color: Theme.outlineVariant
            }
            // 夜间推理是「云不可用时的兜底」：边在线且用户开着自动云推理时，
            // 夜里照样走云，端上再跑一遍本地模型既慢（Pi 3B 15-45 s）又和
            // 白天的手动建议抢模型子进程。此时整组置灰并说明原因。
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                visible: !hypervisorClient.nightAdviceAvailable
                color: Theme.warning
                text: hypervisorClient.nightAdviceUnavailableReason
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                CarText {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    fontPixelSize: Theme.fontNote
                    enabled: hypervisorClient.nightAdviceAvailable
                    text: I18n.t("夜里自动检查（在你设定的时间段内，不用解锁）")
                }
                CarButton {
                    text: hypervisorClient.nightAdviceEnabled ? I18n.t("已开启") : I18n.t("已关闭")
                    checked: hypervisorClient.nightAdviceEnabled
                    Binding on checked {
                        value: hypervisorClient.nightAdviceEnabled
                        restoreMode: Binding.RestoreNone
                    }
                    // 云推理在用时不接受切换，避免出现「一边走云一边还在端上跑夜间」
                    enabled: hypervisorClient.nightAdviceAvailable
                    opacity: enabled ? 1.0 : 0.45
                    onClicked: {
                        const s = hypervisorClient.nightAdviceSettings()
                        hypervisorClient.setNightAdviceSettings(!s.enabled, s.start_min, s.end_min)
                    }
                }
            }
            // 夜间语音播报：默认关。夜里只弹通知不发声，避免吵醒用户。
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                CarText {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    fontPixelSize: Theme.fontNote
                    text: I18n.t("夜间建议语音播报（默认关，夜里只弹通知）")
                }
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
            // 时段选择与开关同一条件：云推理在用时不接受修改。
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                enabled: hypervisorClient.nightAdviceAvailable
                opacity: enabled ? 1.0 : 0.45
                CarText { text: I18n.t("静默时段"); fontPixelSize: Theme.fontNote }
                // 半小时粒度（0..47 共 48 档）。原来只有整点，且存 23:30 会
                // 显示成 23:00——显示值与真实分钟不符。
                ComboBox {
                    id: nightStartBox
                    objectName: "adviceNightStartBox"
                    Layout.preferredWidth: 116 * root.uiScale
                    Layout.preferredHeight: Theme.hit
                    model: 48
                    displayText: root.slotLabel(currentIndex)
                    onActivated: {
                        const s = hypervisorClient.nightAdviceSettings()
                        hypervisorClient.setNightAdviceSettings(s.enabled, currentIndex * 30, s.end_min)
                    }
                }
                CarText { text: "—"; fontPixelSize: Theme.fontNote }
                ComboBox {
                    id: nightEndBox
                    objectName: "adviceNightEndBox"
                    Layout.preferredWidth: 116 * root.uiScale
                    Layout.preferredHeight: Theme.hit
                    model: 48
                    displayText: root.slotLabel(currentIndex)
                    onActivated: {
                        const s = hypervisorClient.nightAdviceSettings()
                        hypervisorClient.setNightAdviceSettings(s.enabled, s.start_min, currentIndex * 30)
                    }
                }
                Item { Layout.fillWidth: true }
            }
            // 用本地镜像属性驱动下拉框：原来看起来是"绑定"，但 value 里调的是
            // nightAdviceSettings() 函数，不产生依赖，外部改了时段也不会重算。
            Binding {
                target: nightStartBox; property: "currentIndex"
                value: Math.round(root.nightStartMin / 30)
                restoreMode: Binding.RestoreNone
            }
            Binding {
                target: nightEndBox; property: "currentIndex"
                value: Math.round(root.nightEndMin / 30)
                restoreMode: Binding.RestoreNone
            }
            Connections {
                target: (typeof hypervisorClient !== "undefined") ? hypervisorClient : null
                function onNightAdviceSettingsChanged() { root.reloadNight() }
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                subdued: true
                text: I18n.t("时段可跨零点（如 23:00 — 07:00）；同一建议 6 小时内不重复通知。")
            }
        }
    }

    // ------------------------------------------------------ 云推理（经边）
    // 产品需求：边存在时默认把**脱敏趋势**自动上报给边做云推理；用户可关。
    // 边不可用（未发现/端点未配/通道未授权/关了个性化）时整组置灰不可改。
    SettingsGroup {
        objectName: "adviceSettingsCloud"
        visible: root.section === 1
        Layout.fillWidth: true
        iconName: "cloud"
        title: I18n.t("云端 AI")
        subtitle: I18n.t("把去掉个人信息的趋势发到云端，由云端 AI 给建议")
        accentColor: "#35a9ff"

        ColumnLayout {
            Layout.fillWidth: true
            spacing: Theme.gap / 2

            // 不可用原因：放在最上面，用户一眼知道为什么点不动。
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                visible: !hypervisorClient.cloudAdviceAvailable
                         || hypervisorClient.cloudAdviceUnavailableReason !== ""
                color: Theme.warning
                text: hypervisorClient.cloudAdviceUnavailableReason
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap
                CarText {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: I18n.t("自动用云端 AI")
                }
                Switch {
                    objectName: "adviceCloudAutoSwitch"
                    checked: hypervisorClient.cloudAdviceAuto
                    Binding on checked {
                        value: hypervisorClient.cloudAdviceAuto
                        restoreMode: Binding.RestoreNone
                    }
                    // 边不可用时置灰：没有边就只能本地推理，这个开关没有意义。
                    enabled: hypervisorClient.cloudAdviceAvailable
                             && hypervisorClient.cloudAdviceUnavailableReason === ""
                    // Switch 自带的 disabled 视觉在深色主题下不够明显，再压一层透明度。
                    opacity: enabled ? 1.0 : 0.45
                    onToggled: hypervisorClient.cloudAdviceAuto = checked
                    implicitHeight: Theme.hit
                }
            }

            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                subdued: true
                enabled: hypervisorClient.cloudAdviceAvailable
                text: I18n.t("每 %1 分钟自动同步一次（最少 1 分钟）")
                      .arg(hypervisorClient.cloudAdviceIntervalMin)
            }

            // 间隔档位：分钟级，最小 1 min。档位之外的当前值会额外显示成「自定义」。
            Flow {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                enabled: hypervisorClient.cloudAdviceAvailable
                       && hypervisorClient.cloudAdviceAuto
                // 不可选时整体压暗，避免看起来还能点。
                opacity: enabled ? 1.0 : 0.45
                Repeater {
                    model: [1, 5, 15, 30, 60, 120, 240]
                    delegate: CarButton {
                        required property var modelData
                        text: modelData < 60 ? I18n.t("%1 分钟").arg(modelData)
                                             : I18n.t("%1 小时").arg(modelData / 60)
                        checked: hypervisorClient.cloudAdviceIntervalMin === modelData
                        onClicked: hypervisorClient.cloudAdviceIntervalMin = modelData
                    }
                }
            }

            // 早上补报：夜间推理没在跑（云在用的状态）时，整晚的趋势没人管；
            // 早上第一次整点报时后把 24h 窗口一并送去边/云。整点报时总开关在
            // 「设置 → 声音与语音」。
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap
                CarText {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    fontPixelSize: Theme.fontNote
                    text: I18n.t("早上第一次报时后补报整晚数据")
                }
                Switch {
                    objectName: "adviceMorningBatchSwitch"
                    checked: hypervisorClient.morningCloudBatch
                    Binding on checked {
                        value: hypervisorClient.morningCloudBatch
                        restoreMode: Binding.RestoreNone
                    }
                    enabled: hypervisorClient.cloudAdviceAvailable
                             && hypervisorClient.cloudAdviceUnavailableReason === ""
                    opacity: enabled ? 1.0 : 0.45
                    onToggled: hypervisorClient.morningCloudBatch = checked
                    implicitHeight: Theme.hit
                }
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                subdued: true
                text: I18n.t("只在夜里没自动检查时才用得上。整点报时的总开关在「设置 → 声音与语音」。")
            }

            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                subdued: true
                visible: hypervisorClient.cloudAdviceLastRunAgoSec >= 0
                text: {
                    const sec = hypervisorClient.cloudAdviceLastRunAgoSec
                    if (sec < 60) return I18n.t("上次同步：%1 秒前").arg(sec)
                    return I18n.t("上次同步：%1 分钟前").arg(Math.floor(sec / 60))
                }
            }
        }
    }

    // ------------------------------------------------------ 网络（只读状态）
    // WiFi 配网与边发现/配对都在「设置 → 网络连接管理」里：同一功能原来有两套
    // 界面，状态字段还不一致。这里只显示当前状态并指路。
    SettingsGroup {
        objectName: "adviceSettingsNetwork"
        visible: root.section === 2
        Layout.fillWidth: true
        iconName: "wifi"
        title: I18n.t("网络与接入")
        subtitle: I18n.t("WiFi 优先，掉线 30 秒内切有线")
        accentColor: Theme.pastel

        ColumnLayout {
            Layout.fillWidth: true
            spacing: Theme.gap / 2

            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                text: systemTools.deviceStatus.wifiConnected
                      ? I18n.t("WiFi：已连接")
                      : I18n.t("WiFi：未连接")
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                color: edgeDiscovery.rejected > 0 ? Theme.warning : Theme.foreground
                text: edgePairing.paired
                      ? I18n.t("云端：已配对 %1").arg(edgePairing.edgeAddress)
                      : I18n.t("云端：未配对")
            }
            // 本机设备公钥指纹：边侧核对是哪台设备来配对时要看它。
            // 自「发现边」分组迁入时漏掉了这两行，用户看不到自己的身份。
            CarText {
                objectName: "deviceFingerprint"
                visible: edgePairing.deviceFingerprint.length > 0
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                subdued: true
                text: I18n.t("本机设备公钥指纹：%1").arg(edgePairing.deviceFingerprint)
            }
            CarText {
                objectName: "pairingStatus"
                visible: edgePairing.paired
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                color: "#57c7a3"
                text: I18n.t("已配对：%1").arg(edgePairing.edgeAddress)
            }
            // 解绑入口：原来只有「配对」，配错了没有任何办法断开，
            // 只能删配置目录重来。这里清掉本地配对状态与证书/私钥，
            // 边侧的设备记录留待管理员在边处理。
            CarButton {
                iconName: "link_off"
                compact: true
                objectName: "edgeUnpairButton"
                visible: edgePairing.paired
                text: I18n.t("断开当前边")
                onClicked: {
                    // unpair() 会发 pairedChanged(false)，
                    // 上面的状态行会自动变成「云端：未配对」。
                    edgePairing.unpair()
                    root.notifyRequested(I18n.t("设备配对"), I18n.t("已断开与边的配对"), false)
                }
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                color: Theme.warning
                // Date.now() 不是响应式属性，直接写在 visible/text 里会让秒数冻结、
                // 到点也不消失。用 nowTick 驱动。
                visible: edgePairing.lockedUntilMs > root.nowTick
                text: I18n.t("配对已锁定，%1 秒后可重试").arg(
                      Math.max(0, Math.ceil((edgePairing.lockedUntilMs - root.nowTick) / 1000)))
            }
            // ---- 边配对（自「网络连接管理 → 发现边」迁入）----
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                subdued: true
                text: I18n.t("局域网发现只解析地址，信任仍由 CA 指纹与配对码完成。")
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                CarButton {
                    iconName: "search"
                    compact: true
                    objectName: "edgeDiscoverButton"
                    text: edgeDiscovery.scanning ? I18n.t("扫描中…") : I18n.t("扫描局域网")
                    enabled: !edgeDiscovery.scanning
                    onClicked: edgeDiscovery.start()
                }
                CarText {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    fontPixelSize: Theme.fontNote
                    subdued: true
                    text: edgeDiscovery.edges.length === 0
                          ? I18n.t("未发现可信边。mDNS 只做发现，连接仍走 mTLS。")
                          : I18n.t("发现 %1 个可信边").arg(edgeDiscovery.edges.length)
                }
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                color: Theme.warning
                visible: edgeDiscovery.rejected > 0
                text: I18n.t("已拒绝可疑边广播：%1").arg(edgeDiscovery.rejected)
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                subdued: true
                visible: edgeDiscovery.lastError.length > 0
                text: I18n.t("mDNS 不可用：%1").arg(edgeDiscovery.lastError)
            }
            Repeater {
                model: edgeDiscovery.edges
                delegate: RowLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: Theme.gap / 2
                    CarText {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        fontPixelSize: Theme.fontNote
                        text: modelData.name + " · " + modelData.address + ":" + modelData.port
                    }
                    CarButton {
                        objectName: "pairWithEdge"
                        text: I18n.t("配对此边")
                        onClicked: {
                            root.pairAddress = modelData.address + ":" + modelData.port
                            root.pairCode = ""
                            if (!edgePairing.begin(root.pairAddress)) {
                                root.pairStatus = I18n.t("已锁定或正在配对，请稍后重试")
                            } else {
                                root.pairStatus = I18n.t("输入边侧给出的 6 位配对码")
                            }
                        }
                    }
                }
            }
            CarField {
                id: pairCodeField
                objectName: "edgePairCodeInline"
                visible: root.pairAddress.length > 0
                Layout.fillWidth: true
                placeholderText: I18n.t("6 位配对码")
                inputMethodHints: Qt.ImhDigitsOnly
                maximumLength: 6
                // Pi 没有物理键盘：点输入框必须唤出屏上键盘，否则配对码根本输不进去。
                onKeyboardRequested: root.keyboardRequested()
                onTextChanged: root.pairCode = text
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                visible: root.pairAddress.length > 0
                CarButton {
                    iconName: "send"
                    compact: true
                    objectName: "edgePairSubmitInline"
                    text: I18n.t("提交配对码")
                    accent: true
                    enabled: root.pairCode.length === 6
                    onClicked: {
                        const r = edgePairing.submit(root.pairCode)
                        if (r.ok) {
                            // 宿主可能同步完成兑换，所以两种都判一下
                            const done = edgePairing.paired
                            root.pairStatus = done ? I18n.t("配对成功")
                                                   : I18n.t("已提交，等待边确认…")
                            if (done)
                                root.notifyRequested(I18n.t("设备配对"),
                                                     I18n.t("已与边配对成功"), false)
                        } else {
                            const text = root.pairErrorText(r.error)
                            root.pairStatus = text
                            root.notifyRequested(I18n.t("设备配对"), text, true)
                        }
                    }
                }
                CarButton {
                    text: I18n.t("取消")
                    onClicked: {
                        edgePairing.cancel()
                        // 必须连输入框一起清：CarField 只有 onTextChanged 单向写
                        // root.pairCode，只清状态会留下上次的 6 位旧码——看得见
                        // 内容，但「提交」因为 pairCode 为空而一直是禁用的。
                        pairCodeField.text = ""
                        root.pairAddress = ""
                        root.pairCode = ""
                        root.pairStatus = ""
                    }
                    compact: true
                    iconName: "close"
                }
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                visible: root.pairStatus.length > 0
                text: root.pairStatus
            }
        }
    }

    // ------------------------------------------------------ 说明    // ------------------------------------------------------ 说明
    SettingsGroup {
        objectName: "adviceSettingsAbout"
        visible: root.section === 3
        Layout.fillWidth: true
        iconName: "info"
        title: I18n.t("建议从哪来")
        accentColor: Theme.pastel

        ColumnLayout {
            Layout.fillWidth: true
            spacing: Theme.gap / 2
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                subdued: true
                text: I18n.t("规则在每次数据上报时自动评估；有网络时脱敏趋势会送到边/云模型；"
                             + "无网络时只有点「提建议」才在本机推理。")
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                subdued: true
                // 与建议页的 originLabel 保持同一判定顺序：payload 的 source 才是
                // 权威来源（api=云端覆盖），origin 只表示本地产出方式。原来这里把
                // origin 放前面，云端结果会被显示成「本地模型」。
                // 另外 origin 枚举只有 rule/model（daemon 从不产生 llm），删掉死分支。
                // 「云端 AI」与建议页 originLabel 一致：本机也有文案模型，
                // 只写「云端」用户分不清这句是谁写的。
                text: I18n.t("当前来源：%1").arg(
                      hypervisorClient.adviceSource === "api" ? I18n.t("云端本地 AI")
                      : hypervisorClient.adviceOrigin === "model" ? I18n.t("终端本地 AI")
                      : I18n.t("系统判断"))
            }
            // 特征数：本次建议依据的指标条数（HypervisorClient::adviceFeatureCount，
            // daemon 侧 features.req 的 metrics 数量）。字号与本节其它说明文字一致
            // （Theme.fontNote + subdued），不单独缩小；未知/0 时整行不占位。
            CarText {
                objectName: "adviceFeatureCount"
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                subdued: true
                visible: hypervisorClient.adviceFeatureCount > 0
                text: I18n.t("参考了 %1 项数据").arg(hypervisorClient.adviceFeatureCount)
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                subdued: true
                text: I18n.t("点「忽略」后，该指标的严重程度变化时会重新出现。")
            }
        }
    }

    Item { Layout.fillWidth: true; Layout.fillHeight: true }
}
