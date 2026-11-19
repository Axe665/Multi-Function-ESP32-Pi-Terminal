import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 智能建议助手的三级页：具体分类的内容。
// 由页面用 RightSlidePage 从右侧滑入（动画与「设置」的分类页一致：240ms OutCubic）。
// 一个分类只显示一个分组，分组本身仍是 SettingsGroup，不另造视觉。
ColumnLayout {
    id: root
    objectName: "adviceSettingsDetail"

    // 0 运行状态 / 1 本地推理 / 2 网络与接入 / 3 来源说明
    property int section: 0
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
    signal keyboardRequested()
    signal notifyRequested(string title, string message, bool important)

    spacing: Theme.gap

    // ------------------------------------------------------ 运行状态
    SettingsGroup {
        objectName: "adviceSettingsStatus"
        visible: root.section === 0
        Layout.fillWidth: true
        iconName: "monitor_heart"
        title: I18n.t("运行状态")
        subtitle: I18n.t("建议链路与端侧模型")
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
                    if (state === "waiting_login") return I18n.t("连接：等待登录")
                    if (state === "error") return I18n.t("连接：不可用 · %1").arg(hypervisorClient.lastError)
                    return I18n.t("连接：正在连接")
                }
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                color: (hypervisorClient.modelStatus === "missing"
                        || !hypervisorClient.adviceTextReady) ? Theme.warning : Theme.pastelSoft
                text: {
                    // 判断模型（shared_student）与文案模型（270M）是两条独立的链：
                    // 前者决定 risk/confidence，后者只把结论写成人话。
                    // 分开如实显示——只看「有没有 gguf」会把「装了模型但后端不可用」
                    // 报成「就绪 · LLM」（缺少 llama-server 时实际恒回退规则模板）。
                    const state = hypervisorClient.modelStatus
                    const judge = state === "missing" ? I18n.t("未部署")
                                : state === "base" ? I18n.t("就绪")
                                : I18n.t("已就绪")
                    const reason = hypervisorClient.adviceTextDegradedReason
                    const writer = hypervisorClient.adviceTextReady
                                   ? I18n.t("LLM 生成")
                                   : reason ? I18n.t("用规则生成（%1）").arg(root.modelReasonText(reason))
                                            : I18n.t("用规则生成（还没用到模型）")
                    return I18n.t("本地模型：判断 %1 ｜ 文字 %2").arg(judge).arg(writer)
                }
            }
            // 边证书剩余天数在「设置 → 隐私与数据」，磁盘可用与 mDNS 状态在
            // 「设置 → 网络连接管理 / 关于本机」。这里只留建议链路本身的状态。
            // 品牌图案开关：只影响本页两处 pastel 图案，不动任何数据与建议逻辑。
            // 未解锁 pastel 彩蛋时整行不出现（连点二级页标题 5 次解锁）。
            RowLayout {
                Layout.fillWidth: true
                visible: hypervisorClient.pastelEggUnlocked
                spacing: Theme.gap
                CarText {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    fontPixelSize: Theme.fontNote
                    text: I18n.t("显示 pastel 品牌图案")
                }
                Switch {
                    objectName: "adviceShowPastelLogo"
                    checked: hypervisorClient.showPastelLogo
                    Binding on checked {
                        value: hypervisorClient.showPastelLogo
                        restoreMode: Binding.RestoreNone
                    }
                    onToggled: hypervisorClient.showPastelLogo = checked
                    implicitHeight: Theme.hit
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
        title: I18n.t("本地推理")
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
                text: I18n.t("端侧文案模型：完整版约 239 MB，语句更自然；裁剪版约 81 MB，生成更快。")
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
                text: I18n.t("推理期间会暂停媒体、浏览器与天气刷新，结束后自动恢复。")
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
                text: I18n.t("总开关在「设置 → 声音与语音 → 中文语音播报」。开启整点报时后，"
                             + "夜间自动推理不再即时播报，改在早上第一次报时后连报时一起读出。")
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
                    text: I18n.t("夜间自动推理（静默时段内自动跑，不需要登录）")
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
                ComboBox {
                    id: nightStartBox
                    Layout.preferredWidth: 104 * root.uiScale
                    model: 24
                    displayText: (currentIndex < 10 ? "0" : "") + currentIndex + ":00"
                    onActivated: {
                        const s = hypervisorClient.nightAdviceSettings()
                        hypervisorClient.setNightAdviceSettings(s.enabled, currentIndex * 60, s.end_min)
                    }
                }
                CarText { text: "—"; fontPixelSize: Theme.fontNote }
                ComboBox {
                    id: nightEndBox
                    Layout.preferredWidth: 104 * root.uiScale
                    model: 24
                    displayText: (currentIndex < 10 ? "0" : "") + currentIndex + ":00"
                    onActivated: {
                        const s = hypervisorClient.nightAdviceSettings()
                        hypervisorClient.setNightAdviceSettings(s.enabled, s.start_min, currentIndex * 60)
                    }
                }
                Item { Layout.fillWidth: true }
            }
            // 原来只在 onCompleted 里灌一次值：之后从别处（部署脚本、另一个页面、
            // 恢复默认）改了时段，这两个下拉框不会跟回来。改成双向绑定。
            Binding {
                target: nightStartBox; property: "currentIndex"
                value: Math.floor(hypervisorClient.nightAdviceSettings().start_min / 60)
                restoreMode: Binding.RestoreNone
            }
            Binding {
                target: nightEndBox; property: "currentIndex"
                value: Math.floor(hypervisorClient.nightAdviceSettings().end_min / 60)
                restoreMode: Binding.RestoreNone
            }
            // nightAdviceSettings 是派生值，变化时靠这个信号驱动上面两个 Binding。
            Connections {
                target: hypervisorClient
                function onNightAdviceSettingsChanged() {}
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
        title: I18n.t("云推理（经边）")
        subtitle: I18n.t("自动上报脱敏趋势，由边/云端模型给建议")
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
                    text: I18n.t("自动云推理")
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
                text: I18n.t("间隔 %1 分钟自动上报一次（最小 1 分钟）")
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
                    if (sec < 60) return I18n.t("上次自动上报：%1 秒前").arg(sec)
                    return I18n.t("上次自动上报：%1 分钟前").arg(Math.floor(sec / 60))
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
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                color: Theme.warning
                visible: edgePairing.lockedUntilMs > Date.now()
                text: I18n.t("配对已锁定，%1 秒后可重试").arg(
                      Math.max(0, Math.ceil((edgePairing.lockedUntilMs - Date.now()) / 1000)))
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontNote
                subdued: true
                text: I18n.t("WiFi 配网、局域网发现与配对码都在「设置 → 网络连接管理」。")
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
                text: I18n.t("当前来源：%1").arg(
                      hypervisorClient.adviceSource === "api" ? I18n.t("云端")
                      : hypervisorClient.adviceOrigin === "model" ? I18n.t("本地模型")
                      : I18n.t("本地规则"))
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
