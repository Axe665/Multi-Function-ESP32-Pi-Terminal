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
    property real uiScale: 1
    // 推理超时档位；默认值 60 s 在 C++（SystemTools::adviceTimeoutMs）。
    readonly property var timeoutOptions: [30, 60, 120]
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
        subtitle: I18n.t("HyperVisor、模型与本机资源")
        accentColor: Theme.pastel

        ColumnLayout {
            Layout.fillWidth: true
            spacing: Theme.gap / 2

            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontCaption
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
                fontPixelSize: Theme.fontCaption
                color: hypervisorClient.modelStatus === "missing" ? Theme.warning : Theme.pastelSoft
                text: {
                    const state = hypervisorClient.modelStatus
                    if (state === "missing") return I18n.t("端侧模型：未部署")
                    if (state === "base") return I18n.t("端侧模型：就绪")
                    if (state === "head") return I18n.t("端侧模型：就绪 · head")
                    return I18n.t("端侧模型：就绪 · head · LLM")
                }
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontCaption
                color: edgeDiscovery.rejected > 0 ? Theme.warning : Theme.foreground
                text: I18n.t("已拒绝的可疑边广播：%1").arg(edgeDiscovery.rejected)
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontCaption
                subdued: true
                visible: edgeDiscovery.lastError.length > 0
                text: I18n.t("mDNS 不可用：%1。可在 /etc/orange-pi-terminal/edge.json 配置静态地址。")
                      .arg(edgeDiscovery.lastError)
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontCaption
                visible: hypervisorClient.l1outCertificate.configured
                color: hypervisorClient.l1outCertificate.warning ? Theme.warning : Theme.foreground
                text: {
                    const cert = hypervisorClient.l1outCertificate
                    const days = cert.days_left
                    if (days < 0) return I18n.t("边证书：到期时间未知")
                    return days <= 30 ? I18n.t("边证书：剩余 %1 天，请续期").arg(days)
                                      : I18n.t("边证书：剩余 %1 天").arg(days)
                }
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontCaption
                color: systemTools.diskAvailableBytes() >= 0
                       && systemTools.diskAvailableBytes() < 512 * 1024 * 1024
                       ? Theme.warning : Theme.foreground
                text: {
                    const free = systemTools.diskAvailableBytes()
                    if (free < 0) return I18n.t("磁盘：无法读取")
                    return I18n.t("磁盘可用：%1 MiB").arg(Math.round(free / (1024 * 1024)))
                }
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
                fontPixelSize: Theme.fontCaption
                subdued: true
                text: I18n.t("超时后自动放弃并回到规则建议。当前 %1 秒。")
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
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontCaption
                subdued: true
                text: I18n.t("推理期间会暂停媒体、浏览器与天气刷新，结束后自动恢复。")
            }
        }
    }

    // ------------------------------------------------------ 网络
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

            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                CarButton {
                    objectName: "adviceSettingsScanEdges"
                    Layout.fillWidth: true
                    text: edgeDiscovery.scanning ? I18n.t("扫描中…") : I18n.t("重新扫描局域网")
                    enabled: !edgeDiscovery.scanning
                    onClicked: edgeDiscovery.start()
                }
                CarButton {
                    objectName: "adviceSettingsScanWifi"
                    Layout.fillWidth: true
                    text: systemTools.wifiScanning ? I18n.t("扫描中…") : I18n.t("扫描 WiFi")
                    enabled: !systemTools.wifiScanning
                    onClicked: {
                        wifiScanPopup.open()
                        systemTools.scanWifi()
                    }
                }
            }

            CarField {
                id: wifiPassword
                Layout.fillWidth: true
                placeholderText: I18n.t("WiFi 密码（选中网络后填）")
                echoMode: TextInput.Password
                onKeyboardRequested: root.keyboardRequested()
            }

            Repeater {
                model: root.wifiList
                delegate: CarButton {
                    required property var modelData
                    Layout.fillWidth: true
                    text: modelData
                    onClicked: {
                        wifiConnectPopup.targetSsid = modelData
                        wifiConnectPopup.open()
                        systemTools.connectWifi(modelData, wifiPassword.text)
                    }
                }
            }

            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontCaption
                subdued: true
                visible: root.wifiList.length === 0
                text: I18n.t("点「扫描 WiFi」列出网络。连接后系统保持 WiFi 优先，30 秒内切有线。")
            }

            // 配对锁定倒计时：只显示还剩多久，避免用户只看到一次「已锁定」。
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontCaption
                visible: edgePairing.lockedUntilMs > Date.now()
                color: Theme.warning
                text: I18n.t("配对已锁定，%1 秒后可重试").arg(
                      Math.max(0, Math.ceil((edgePairing.lockedUntilMs - Date.now()) / 1000)))
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontCaption
                subdued: true
                text: edgePairing.deviceFingerprint.length > 0
                      ? I18n.t("设备公钥指纹：%1").arg(edgePairing.deviceFingerprint)
                      : I18n.t("设备证书：未配置（等待边侧签发）")
            }
        }
    }

    // ------------------------------------------------------ 说明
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
                fontPixelSize: Theme.fontCaption
                subdued: true
                text: I18n.t("规则在每次数据上报时自动评估；有网络时脱敏趋势会送到边/云模型；"
                             + "无网络时只有点「提建议」才在本机推理。")
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontCaption
                subdued: true
                text: I18n.t("当前来源：%1").arg(
                      hypervisorClient.adviceOrigin === "model" ? I18n.t("本地模型")
                      : hypervisorClient.adviceOrigin === "llm" ? I18n.t("本地 LLM")
                      : hypervisorClient.adviceSource === "api" ? I18n.t("云端") : I18n.t("本地规则"))
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontCaption
                subdued: true
                text: I18n.t("点「忽略」后，该指标的严重程度变化时会重新出现。")
            }
        }
    }

    // ------------------------------------------------------ 弹窗
    // 与一级页共用同一套「同步 nmcli 会冻结 UI」的处理：异步 + 弹窗。
    property var wifiList: []

    Connections {
        target: systemTools
        function onWifiScanFinished(networks) {
            root.wifiList = networks
            wifiScanPopup.close()
        }
        function onWifiConnectFinished(ok, message) {
            wifiConnectPopup.close()
            if (ok)
                root.notifyRequested(I18n.t("已连接 %1").arg(wifiConnectPopup.targetSsid),
                                     "", false)
            else
                root.notifyRequested(I18n.t("连接失败"), message, true)
        }
    }

    Popup {
        id: wifiConnectPopup
        objectName: "adviceWifiConnectPopup"
        property string targetSsid: ""
        modal: true
        anchors.centerIn: Overlay.overlay
        width: 360 * Theme.scaleFactor
        closePolicy: Popup.NoAutoClose
        padding: Theme.gap
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            BusyIndicator {
                Layout.alignment: Qt.AlignHCenter
                running: wifiConnectPopup.visible
                implicitWidth: 56 * Theme.scaleFactor
                implicitHeight: 56 * Theme.scaleFactor
            }
            CarText {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                text: I18n.t("正在连接 %1…").arg(wifiConnectPopup.targetSsid)
            }
            CarText {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                fontPixelSize: Theme.fontCaption
                subdued: true
                text: I18n.t("认证中，最长 30 秒")
            }
        }
    }

    Popup {
        id: wifiScanPopup
        objectName: "adviceWifiScanPopup"
        modal: true
        anchors.centerIn: Overlay.overlay
        width: 360 * Theme.scaleFactor
        closePolicy: Popup.NoAutoClose
        padding: Theme.gap
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            BusyIndicator {
                Layout.alignment: Qt.AlignHCenter
                running: wifiScanPopup.visible
                implicitWidth: 56 * Theme.scaleFactor
                implicitHeight: 56 * Theme.scaleFactor
            }
            CarText {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                text: I18n.t("正在扫描 WiFi…")
            }
            CarText {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                fontPixelSize: Theme.fontCaption
                subdued: true
                text: I18n.t("通常几秒内完成，最长 12 秒")
            }
        }
    }

    Item { Layout.fillWidth: true; Layout.fillHeight: true }
}
