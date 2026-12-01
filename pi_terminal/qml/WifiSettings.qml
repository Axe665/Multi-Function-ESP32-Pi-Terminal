import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 设置 → 网络连接管理 → WiFi 连接（方案 §5.7：带屏机在设置页配网）。
//
// 原来这一块长在「智能建议助手 → 设置 → 网络与接入」里：搜「WiFi」会进到
// 网络连接管理，进去却连不上网。配网是首次联网的必经步骤，必须留在设置里。
//
// 交互约束（与旧实现一致）：
// - nmcli 是同步调用，最长阻塞 20 s，所以扫描/连接都必须异步 + 弹窗；
// - 扫描结果列表在连接成功后刷新一次；
// - 页面只发通知信号，不直接调宿主 notify()。
SettingsGroup {
    id: root
    objectName: "wifiSettingsGroup"

    signal keyboardRequested()
    signal notifyRequested(string title, string message, bool important)

    iconName: "wifi"
    accentColor: "#35a9ff"
    title: I18n.t("WiFi 连接")
    subtitle: I18n.t("扫描并连接无线网络")

    property var wifiList: []

    // 信号分四档：nmcli 给的 signal 是 0–100。
    function signalIcon(value) {
        if (value >= 75) return "signal_wifi_4_bar"
        if (value >= 50) return "network_wifi_3_bar"
        if (value >= 25) return "network_wifi_2_bar"
        return "network_wifi_1_bar"
    }
    // nmcli 的 SECURITY 对开放网络给 "--"（或空）。
    function isSecure(security) {
        return security !== "" && security !== "--"
    }

    // 当前链路：WiFi 优先，掉线后 30 s 内切有线（orpi-wifi-failover.timer）。
    CarText {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        fontPixelSize: Theme.fontNote
        subdued: true
        text: systemTools.deviceStatus.wifiConnected
              ? I18n.t("WiFi 已连接；掉线后 30 秒内自动切有线。")
              : I18n.t("当前未连接 WiFi；有线仍可用时不影响使用。")
    }

    // 连接中提示：SystemTools::wifiConnecting 由 connectWifi() 内部置位，
    // 连接结束（成功/失败）才复位。此前这个属性 QML 零读，用户看不到进度。
    CarText {
        objectName: "networkWifiConnectingHint"
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        fontPixelSize: Theme.fontNote
        subdued: true
        visible: systemTools.wifiConnecting
        text: I18n.t("正在连接 WiFi…（认证中，最长 30 秒；期间不能重复发起）")
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.gap / 2
        CarButton {
            iconName: "wifi"
            compact: true
            objectName: "networkWifiScan"
            text: systemTools.wifiScanning ? I18n.t("扫描中…") : I18n.t("扫描 WiFi")
            // 连接中不允许再扫描：两条 nmcli 同步调用会互相阻塞/串结果。
            enabled: !systemTools.wifiScanning && !systemTools.wifiConnecting
            onClicked: {
                wifiScanPopup.open()
                systemTools.scanWifi()
            }
        }
    }

    // 宽度跟着提示文字/已输入内容伸缩，上限就是原来那一整行：
    // 空框不再占满整行，输长密码时会一路长到原来那么宽。
    TextMetrics {
        id: wifiPasswordMetrics
        font: wifiPassword.font
        text: wifiPassword.placeholderText
    }
    CarField {
        id: wifiPassword
        objectName: "networkWifiPassword"
        Layout.fillWidth: false
        // 上限就是原来那一整行；parent 还没量出宽度时退回内容宽，
        // 不能给 0，否则输入框宽度为 0、点都点不到。
        Layout.preferredWidth: {
            const want = Math.max(wifiPasswordMetrics.width, contentWidth) + leftPadding + rightPadding
            const cap = parent ? parent.width : 0
            return cap > 0 ? Math.min(want, cap) : want
        }
        placeholderText: I18n.t("WiFi 密码")
        echoMode: TextInput.Password
        onKeyboardRequested: root.keyboardRequested()
    }
    CarText {
        fontPixelSize: Theme.fontNote
        text: I18n.t("先在下方列表里选中网络")
        subdued: true
        Layout.fillWidth: true
        wrapMode: Text.Wrap
    }

    Repeater {
        // 用结构化的 wifiNetworks：每项带 ssid / signal / security / connected。
        model: systemTools.wifiNetworks
        delegate: CarButton {
            required property var modelData
            Layout.fillWidth: true
            // 连接中：目标行显示「正在连接…」，全部网络行禁用（避免重复点产生多条 nmcli）。
            text: (systemTools.wifiConnecting && wifiConnectPopup.targetSsid === modelData.ssid)
                  ? I18n.t("正在连接…")
                  : modelData.ssid
            iconName: root.signalIcon(modelData.signal)
            trailingIconName: root.isSecure(modelData.security) ? "lock" : ""
            enabled: !systemTools.wifiConnecting && !systemTools.wifiScanning
            onClicked: {
                if (systemTools.wifiConnecting) return
                wifiConnectPopup.targetSsid = modelData.ssid
                wifiConnectPopup.open()
                systemTools.connectWifi(modelData.ssid, wifiPassword.text)
            }
        }
    }

    CarText {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        fontPixelSize: Theme.fontNote
        subdued: true
        visible: systemTools.wifiNetworks.length === 0
        text: I18n.t("点「扫描 WiFi」列出网络。连接后系统保持 WiFi 优先，掉线 30 秒内切有线。")
    }

    Connections {
        target: systemTools
        function onWifiScanFinished(networks) {
            root.wifiList = networks
            wifiScanPopup.close()
        }
        function onWifiConnectFinished(ok, message) {
            wifiConnectPopup.close()
            if (ok)
                root.notifyRequested(I18n.t("已连接 %1").arg(wifiConnectPopup.targetSsid), "", false)
            else
                root.notifyRequested(I18n.t("连接失败"), message, true)
        }
    }

    Popup {
        id: wifiConnectPopup
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surface
            border.width: 1
            border.color: Theme.outline
        }
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        objectName: "networkWifiConnectPopup"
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
                fontPixelSize: Theme.fontNote
                subdued: true
                text: I18n.t("认证中，最长 30 秒")
            }
        }
    }

    Popup {
        id: wifiScanPopup
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surface
            border.width: 1
            border.color: Theme.outline
        }
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        objectName: "networkWifiScanPopup"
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
                fontPixelSize: Theme.fontNote
                subdued: true
                text: I18n.t("通常几秒内完成，最长 12 秒")
            }
        }
    }
}
