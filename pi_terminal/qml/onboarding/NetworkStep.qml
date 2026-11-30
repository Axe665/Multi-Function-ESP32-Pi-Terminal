import QtQuick
import QtQuick.Layouts

// 第 4 步：网络（参考 Win11 OOBE 的联网页）。
//
// 与旧版的区别：旧版只显示「网络已连接/未连接」+ 重新检测，实际上要用户自己去
// 桌面设置里连 Wi-Fi。这里改成能直接选 Wi-Fi 并连接、并显示有线网络状态。
// 仍然允许跳过：隐藏 SSID / 802.1x / 企业证书这类场景不塞进开箱向导。
Item {
    id: step
    property var wizard
    property string primaryLabel: I18n.t("继续设置")
    // 连上也允许继续（不强制联网，与旧版「可以跳过」的语义一致）；
    // 未连时主按钮文案变成「暂时跳过」，让用户知道能走。
    property bool primaryEnabled: true
    property bool canGoBack: true

    signal primaryAction()
    onPrimaryAction: wizard.goTo(4)

    // ---- 与后端的状态 ----
    readonly property var networks: systemTools.wifiNetworks
    readonly property var deviceState: systemTools.deviceStatus || ({})
    readonly property bool ethernetUp: !!deviceState.ethernetConnected
    readonly property bool wifiUp: !!deviceState.wifiConnected
    readonly property bool anyLinkUp: ethernetUp || wifiUp

    // 展开密码输入的网络（空 = 没有展开）
    property string expandedSsid: ""
    property string pendingPassword: ""
    property string notice: ""
    property bool noticeIsError: false

    // 三格信号强度（Win11 那种「几格」的表达；nmcli 给的是 0-100）
    // 与设置页 WiFi 列表同一套四档（≥75 / 50–74 / 25–49 / <25）。
    function signalIcon(signal) {
        if (signal >= 75) return "signal_wifi_4_bar"
        if (signal >= 50) return "network_wifi_3_bar"
        if (signal >= 25) return "network_wifi_2_bar"
        return "network_wifi_1_bar"
    }

    function pickNetwork(ssid, security, connected) {
        if (systemTools.wifiConnecting) return
        if (connected) return                       // 已连接的不重复操作
        notice = ""
        noticeIsError = false
        const open = security === "" || security === "--"
        if (open) {
            // 开放网络直接连，不弹密码
            expandedSsid = ""
            pendingPassword = ""
            notice = I18n.t("正在连接到 %1…").arg(ssid)
            systemTools.connectWifi(ssid, "")
            return
        }
        expandedSsid = ssid
        pendingPassword = ""
    }

    function submitPassword() {
        if (expandedSsid === "" || systemTools.wifiConnecting) return
        notice = I18n.t("正在连接到 %1…").arg(expandedSsid)
        noticeIsError = false
        systemTools.connectWifi(expandedSsid, pendingPassword)
    }

    Component.onCompleted: {
        onboarding.probeNetwork()
        systemTools.scanWifi()
    }

    Connections {
        target: systemTools
        function onWifiConnectFinished(ok, message) {
            step.expandedSsid = ""
            step.pendingPassword = ""
            step.notice = ok ? I18n.t("已连接到 %1").arg(message) : message
            step.noticeIsError = !ok
            // 连上后刷新列表（已连接标记）与接口状态
            systemTools.scanWifi()
            onboarding.probeNetwork()
        }
    }

    // 内容总高交给 Loader 决定滚动范围。
    implicitHeight: contentColumn.implicitHeight
    Column {
        id: contentColumn
        width: parent.width
        spacing: Theme.gap

        Text {
            width: parent.width
            text: I18n.t("让我们连接到网络")
            color: Theme.foreground
            font.pointSize: Theme.title
            font.weight: Font.Medium
        }
        Text {
            width: parent.width
            text: step.anyLinkUp
                  ? I18n.t("已经连上网。也可以继续修改，或直接进入下一步。")
                  : I18n.t("选择下面的 Wi-Fi 连接；插上网线会自动连好。也可以暂时跳过，进入桌面后在设置里连接。")
            color: Theme.secondary
            opacity: 0.78
            font.pointSize: Theme.body
            lineHeight: 1.4
            wrapMode: Text.WordWrap
        }

        // ---- 有线网络状态 ----
        Rectangle {
            width: parent.width
            height: 56 * Theme.scaleFactor
            radius: Theme.shapeLarge
            color: Theme.surfaceContainer
            border.width: 1
            border.color: step.ethernetUp ? Theme.accent : Theme.outlineVariant

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.gap * 1.1
                anchors.rightMargin: Theme.gap * 1.1
                spacing: Theme.gap

                Rectangle {
                    width: 10; height: 10; radius: 5
                    color: step.ethernetUp ? Theme.accent : Theme.outline
                }
                Text {
                    Layout.fillWidth: true
                    text: I18n.t("以太网")
                    color: Theme.foreground
                    font.pointSize: Theme.body
                    elide: Text.ElideRight
                }
                Text {
                    text: step.ethernetUp ? I18n.t("已连接")
                                          : I18n.t("未连接（插上网线会自动识别）")
                    color: step.ethernetUp ? Theme.accent : Theme.secondary
                    opacity: step.ethernetUp ? 1.0 : 0.66
                    font.pointSize: Theme.body * 0.85
                }
            }
        }

        // ---- Wi-Fi 标题 + 刷新 ----
        RowLayout {
            width: parent.width
            spacing: Theme.gap / 2

            Text {
                Layout.fillWidth: true
                text: I18n.t("Wi-Fi 网络")
                color: Theme.foreground
                font.pointSize: Theme.body
                font.weight: Font.Medium
            }
            CarButton {
                text: systemTools.wifiScanning ? I18n.t("扫描中…")
                                               : systemTools.wifiConnecting ? I18n.t("连接中…")
                                                                            : I18n.t("刷新")
                enabled: !systemTools.wifiScanning && !systemTools.wifiConnecting
                onClicked: systemTools.scanWifi()
            }
        }

        // ---- Wi-Fi 列表（可滚动，限高）----
        Rectangle {
            width: parent.width
            height: 196 * Theme.scaleFactor
            radius: Theme.shapeLarge
            color: Theme.surfaceContainer
            border.width: 1
            border.color: Theme.outlineVariant
            clip: true

            ListView {
                id: networkList
                anchors.fill: parent
                anchors.margins: 1
                model: step.networks
                spacing: 0
                boundsBehavior: Flickable.StopAtBounds
                pressDelay: 0

                delegate: Rectangle {
                    required property var modelData
                    width: networkList.width
                    height: 48 * Theme.scaleFactor
                    color: netMouse.containsMouse ? Theme.surfaceContainerHigh
                                                  : (modelData.connected ? Theme.surface
                                                                         : "transparent")
                    border.width: 0

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: Theme.gap
                        anchors.rightMargin: Theme.gap
                        spacing: Theme.gap * 0.6

                        MaterialIcon {
                            Layout.preferredWidth: 18 * Theme.scaleFactor
                            Layout.preferredHeight: 18 * Theme.scaleFactor
                            name: step.signalIcon(Number(modelData.signal || 0))
                            light: true
                        }
                        Text {
                            Layout.fillWidth: true
                            text: modelData.ssid
                            color: Theme.foreground
                            font.pointSize: Theme.body
                            elide: Text.ElideRight
                        }
                        MaterialIcon {
                            visible: !!modelData.security && modelData.security !== "--"
                            Layout.preferredWidth: 16 * Theme.scaleFactor
                            Layout.preferredHeight: 16 * Theme.scaleFactor
                            name: "lock"
                            light: true
                        }
                        Text {
                            visible: !!modelData.connected
                            text: I18n.t("已连接")
                            color: Theme.accent
                            font.pointSize: Theme.body * 0.82
                        }
                    }

                    MouseArea {
                        id: netMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: step.pickNetwork(modelData.ssid, modelData.security || "",
                                                    !!modelData.connected)
                    }
                }
            }

            // 空态 / 扫描中
            Text {
                anchors.centerIn: parent
                width: parent.width - Theme.gap * 2
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                visible: networkList.count === 0
                text: systemTools.wifiScanning ? I18n.t("正在扫描 Wi-Fi…")
                                               : I18n.t("没有找到 Wi-Fi 网络。可以刷新，或用网线连接。")
                color: Theme.secondary
                opacity: 0.7
                font.pointSize: Theme.body * 0.85
            }
        }

        // ---- 密码输入（选中加密网络后展开）----
        Rectangle {
            width: parent.width
            height: visible ? passwordColumn.implicitHeight + Theme.gap * 1.5 : 0
            visible: step.expandedSsid !== ""
            radius: Theme.shapeLarge
            color: Theme.surface
            border.width: 1
            border.color: Theme.accent

            Column {
                id: passwordColumn
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: Theme.gap
                spacing: Theme.gap * 0.7

                Text {
                    width: parent.width
                    text: I18n.t("连接到 %1").arg(step.expandedSsid)
                    color: Theme.foreground
                    font.pointSize: Theme.body
                    elide: Text.ElideRight
                }
                CarField {
                    id: passwordField
                    width: parent.width
                    echoMode: TextInput.Password
                    placeholderText: I18n.t("Wi-Fi 密码")
                    text: step.pendingPassword
                    onTextChanged: step.pendingPassword = text
                    onActiveFocusChanged: {
                        if (activeFocus) {
                            wizard.showKeyboard(false, false)
                            // 等这一帧布局完成再测位置，否则密码区刚展开、坐标还是旧值。
                            Qt.callLater(function() { wizard.avoidKeyboard(passwordField) })
                        } else {
                            wizard.clearKeyboardAvoid()
                        }
                    }
                    onAccepted: step.submitPassword()
                }
                RowLayout {
                    width: parent.width
                    spacing: Theme.gap / 2

                    CarButton {
                        text: I18n.t("连接")
                        enabled: step.pendingPassword.length > 0 && !systemTools.wifiConnecting
                        onClicked: step.submitPassword()
                    }
                    CarButton {
                        text: I18n.t("取消")
                        onClicked: {
                            step.expandedSsid = ""
                            step.pendingPassword = ""
                            passwordField.text = ""
                            wizard.hideKeyboard()
                        }
                    }
                }
            }
        }

        // ---- 结果提示 ----
        Text {
            width: parent.width
            visible: step.notice !== ""
            text: step.notice
            color: step.noticeIsError ? Theme.danger : Theme.accent
            font.pointSize: Theme.body * 0.85
            wrapMode: Text.WordWrap
        }
    }
}
