import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Pastel O1 助手卡片（方案 §4.5/§4.8/§5.9/§8.3）。
// 目的：把散落在调试页/日志里的状态收进一个默认展开的卡片，用户不用翻页面：
// 助手身份、HyperVisor 连接、建议来源、发现与假边、配对锁定、证书固定、磁盘水位。
SettingsGroup {
    id: root
    objectName: "pastelAssistantGroup"

    // 头部不显示 SettingsGroup 的 Material 图标：否则卡片顶部一个星星、
    // 内容里一个女孩头像，看起来像"两个不一样的 logo"（v19 UI 修正）。
    headerVisible: false
    accentColor: Theme.pastel

    // 宿主 Main.qml 收到后再转给 screenKeyboard（键盘对象归 Main 管）。
    signal keyboardRequested()

    // 头部：品牌 logo + 一句话状态。
    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.gap

        Image {
            // 用透明线稿而不是圆形徽章：同样尺寸下头像占比更大、线稿更清楚。
            Layout.preferredWidth: 84 * Theme.scaleFactor
            Layout.preferredHeight: 84 * Theme.scaleFactor
            source: "qrc:/pastel/pastel-logo.png"
            fillMode: Image.PreserveAspectFit
            smooth: true
            mipmap: true
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2 * Theme.scaleFactor
            CarText {
                Layout.fillWidth: true
                fontPixelSize: Theme.fontStrong
                text: Theme.assistantName
            }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontCaption
                subdued: true
                text: {
                    if (typeof hypervisorClient === "undefined") return I18n.t("HyperVisor 未配置")
                    const state = hypervisorClient.connected ? hypervisorClient.status
                                                             : "offline"
                    if (state === "ready") return I18n.t("在线，建议来自%1").arg(
                        hypervisorClient.adviceSource === "api" ? I18n.t("云端模型") : I18n.t("本地规则"))
                    if (state === "refreshing") return I18n.t("正在刷新建议…")
                    if (state === "not_ready") return I18n.t("已连接，等待会话")
                    if (state === "waiting_login") return I18n.t("等待登录")
                    if (state === "error") return I18n.t("建议不可用：%1").arg(hypervisorClient.lastError)
                    return I18n.t("连接中…")
                }
            }
        }
    }

    // 状态行：建议来源 / 证书固定 / 假边。
    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.gap

        CarText {
            Layout.fillWidth: true
            fontPixelSize: Theme.fontCaption
            text: {
                const origin = hypervisorClient.adviceOrigin === "model" ? I18n.t("模型")
                             : hypervisorClient.adviceOrigin === "llm" ? I18n.t("本地 LLM")
                             : I18n.t("规则")
                const confidence = hypervisorClient.advice.length > 0
                    ? Math.round((hypervisorClient.advice[0].confidence || 0) * 100) + "%" : "—"
                return I18n.t("建议来源：%1 · 置信度 %2").arg(origin).arg(confidence)
            }
        }
        CarText {
            Layout.fillWidth: true
            fontPixelSize: Theme.fontCaption
            text: {
                const state = hypervisorClient.modelStatus
                if (state === "missing") return I18n.t("模型：未部署")
                if (state === "base") return I18n.t("模型：就绪")
                if (state === "head") return I18n.t("模型：就绪 · head")
                return I18n.t("模型：就绪 · head · LLM")
            }
            color: hypervisorClient.modelStatus === "missing" ? Theme.warning : Theme.pastelSoft
        }
        CarText {
            Layout.fillWidth: true
            fontPixelSize: Theme.fontCaption
            text: I18n.t("已拒绝假边：%1").arg(edgeDiscovery.rejected)
            color: edgeDiscovery.rejected > 0 ? Theme.warning : Theme.foreground
        }
    }

    // 发现：mDNS 不可用/空列表时给出可执行的下一步，而不是只显示"未发现"。
    CarText {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        fontPixelSize: Theme.fontCaption
        subdued: true
        visible: edgeDiscovery.lastError.length > 0
        text: I18n.t("mDNS 不可用：%1。可在 /etc/orange-pi-terminal/edge.json 配置静态地址。").arg(
            edgeDiscovery.lastError)
    }
    CarButton {
        objectName: "pastelScanEdges"
        Layout.fillWidth: true
        text: edgeDiscovery.scanning ? I18n.t("扫描中…") : I18n.t("重新扫描局域网")
        onClicked: edgeDiscovery.start()
    }

    // 配对：锁定倒计时可读，避免用户只看到一次"已锁定"。
    CarText {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        fontPixelSize: Theme.fontCaption
        visible: edgePairing.lockedUntilMs > Date.now()
        text: I18n.t("配对已锁定，%1 秒后可重试").arg(
            Math.max(0, Math.ceil((edgePairing.lockedUntilMs - Date.now()) / 1000)))
        color: Theme.warning
    }

    // 磁盘水位：低于 512 MiB 直接标红，避免用户只在写入失败时才发现。
    CarText {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        fontPixelSize: Theme.fontCaption
        text: {
            const free = systemTools.diskAvailableBytes()
            if (free < 0) return I18n.t("磁盘：无法读取")
            const mb = Math.round(free / (1024 * 1024))
            return I18n.t("磁盘可用：%1 MiB").arg(mb)
        }
        color: systemTools.diskAvailableBytes() >= 0
               && systemTools.diskAvailableBytes() < 512 * 1024 * 1024
               ? Theme.warning : Theme.foreground
    }

    // WiFi 配网（方案 §5.7）：扫描 → 选 SSID → 输入密码 → nmcli 连接。
    property var wifiList: []
    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.gap / 2
        CarButton {
            objectName: "pastelWifiScan"
            text: systemTools.wifiScanning ? I18n.t("扫描中…") : I18n.t("扫描 WiFi")
            enabled: !systemTools.wifiScanning
            onClicked: {
                wifiScanPopup.open()
                systemTools.scanWifi()
            }
        }
        CarField {
            id: wifiPassword
            Layout.fillWidth: true
            placeholderText: I18n.t("WiFi 密码（选中网络后填）")
            echoMode: TextInput.Password
            onKeyboardRequested: root.keyboardRequested()
        }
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
        fontPixelSize: Theme.fontCaption
        subdued: true
        visible: root.wifiList.length === 0
        text: I18n.t("点「扫描 WiFi」列出网络；连接后系统会保持 WiFi 优先、30 秒内切有线。")
    }

    // 证书：L1-out 到期与 pin；设备证书（mTLS）由边侧签发，未配置时明确说明。
    CarText {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        fontPixelSize: Theme.fontCaption
        visible: hypervisorClient.l1outCertificate.configured
        text: {
            const cert = hypervisorClient.l1outCertificate
            const days = cert.days_left
            if (days < 0) return I18n.t("边证书：到期时间未知")
            return days <= 30 ? I18n.t("边证书：剩余 %1 天，请续期").arg(days)
                              : I18n.t("边证书：剩余 %1 天").arg(days)
        }
        color: hypervisorClient.l1outCertificate.warning ? Theme.warning : Theme.foreground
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

    // 扫描进度：同步 nmcli 会冻结 UI，改成异步 + 这个弹窗。
    Connections {
        target: systemTools
        function onWifiScanFinished(networks) {
            root.wifiList = networks
            wifiScanPopup.close()
        }
        function onWifiConnectFinished(ok, message) {
            wifiConnectPopup.close()
            if (ok) notify(I18n.t("已连接 %1").arg(wifiConnectPopup.targetSsid), "", false, I18n.t("网络"), "wifi")
            else notify(I18n.t("连接失败"), message, true, I18n.t("网络"), "wifi")
        }
    }

    Popup {
        id: wifiConnectPopup
        objectName: "pastelWifiConnectPopup"
        property string targetSsid: ""
        modal: true
        anchors.centerIn: Overlay.overlay
        width: 320 * Theme.scaleFactor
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
        objectName: "pastelWifiScanPopup"
        modal: true
        anchors.centerIn: Overlay.overlay
        width: 320 * Theme.scaleFactor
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
}
