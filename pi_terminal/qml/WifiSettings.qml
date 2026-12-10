import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// WiFi：点网络行直接连；加密网络弹密码框，输完即连。
// 进页面自动扫一次，列表上方留一个刷新按钮；进行态与失败都落在触发点，不用全屏遮罩。
Item {
    id: root
    // 兼容旧调用点：分栏后不再有分组头，这个属性保留但不生效。
    property bool headerVisible: false
    property string pendingSsid: ""
    property string failure: ""

    // 高度由内容决定，滚动交给设置页外壳。
    implicitHeight: contentColumn.implicitHeight

    Component.onCompleted: if (systemTools.wifiNetworks.length === 0 && !systemTools.wifiScanning)
                               systemTools.scanWifi()
    onActiveFocusChanged: if (active) keyboardRequested()

    signal keyboardRequested()
    // 保留旧接口：Main.qml 里的实例接了 onNotifyRequested，删掉会导致页面加载失败。
    signal notifyRequested(string title, string message, bool important)

    // deviceStatus 只有 wifiConnected 这个布尔，没有 SSID；
    // nmcli 的扫描结果里每项带 connected 标记，当前网络通常也在列表里。
    // 已连接的网络只在上面的当前连接区显示，列表里不再重复一遍；
    // 剩下的按信号强度从强到弱排。
    readonly property var availableNetworks: {
        const list = systemTools.wifiNetworks
        const out = []
        for (let i = 0; i < list.length; ++i)
            if (!list[i].connected) out.push(list[i])
        out.sort(function(a, b) { return (b.signal || 0) - (a.signal || 0) })
        return out
    }
    readonly property string currentSsid: {
        const list = systemTools.wifiNetworks
        for (let i = 0; i < list.length; ++i) {
            if (list[i].connected) return list[i].ssid
        }
        return ""
    }
    // 顶部状态值：失败 > 连接中 > 已连接 > 未连接。
    readonly property string statusText: root.failure !== "" ? I18n.t("连接失败")
        : systemTools.wifiConnecting ? I18n.t("连接中…")
        : systemTools.deviceStatus.wifiConnected ? I18n.t("已连接")
        : I18n.t("未连接")
    readonly property color statusColor: root.failure !== "" ? Theme.danger
        : (systemTools.wifiConnecting || !systemTools.deviceStatus.wifiConnected) ? Theme.warning
        : Theme.foreground
    // 扫描状态：扫描中 / 没结果 / 结果数（带单位）。
    readonly property string scanText: systemTools.wifiScanning ? I18n.t("扫描中…")
        : systemTools.wifiNetworks.length === 0 ? I18n.t("没扫描到网络")
        : (systemTools.wifiNetworks.length + " " + I18n.t("个网络"))
    readonly property color scanColor: (systemTools.wifiScanning
        || systemTools.wifiNetworks.length === 0) ? Theme.warning : Theme.foreground

    // 三档信号图标。Lucide 原图尺寸差 2 倍，已按像素覆盖率做过光学归一化
    // （缩放 + 反向补偿描边），所以这里可以按强度切换而不会大小参差。
    function signalIcon(value) {
        if (value >= 75) return "s_wifi_high"
        if (value >= 40) return "s_wifi"
        return "s_wifi_low"
    }
    function isSecure(security) {
        return security !== "" && security !== "--"
    }
    function pick(ssid, security) {
        root.failure = ""
        if (!root.isSecure(security)) {
            systemTools.connectWifi(ssid, "")
            return
        }
        root.pendingSsid = ssid
        passwordField.text = ""
        passwordDialog.open()
        passwordField.forceActiveFocus()
        root.keyboardRequested()
    }

    Column {
        id: contentColumn
        width: root.width
        spacing: Theme.gap

        // ---- 当前连接：断开 × 在最左，状态值靠右 ----
        SettingsSection {
            width: contentColumn.width

            Item {
                id: statusRow
                width: parent ? parent.width : 0
                height: 56

                // 断开：只在真的连着某个网络时出现，放在名称最左侧。
                SettingsRowAction {
                    id: disconnectButton
                    objectName: "networkWifiDisconnect"
                    // 触摸热区保持 48，不再用 Theme.hit 的 64 撑出 56 的行高。
                    width: 48
                    height: 48
                    anchors.left: parent.left
                    anchors.leftMargin: Theme.gap / 2
                    anchors.verticalCenter: parent.verticalCenter
                    visible: systemTools.deviceStatus.wifiConnected && root.currentSsid !== ""
                    enabled: !systemTools.wifiConnecting
                    // 行首与状态图标同为 18，换控件不改视觉。
                    glyphSize: Theme.icon
                    iconName: "s_close"
                    label: I18n.t("断开连接")
                    onClicked: {
                        root.failure = ""
                        systemTools.disconnectWifi()
                    }
                }

                MaterialIcon {
                    id: statusWifiIcon
                    anchors.left: disconnectButton.visible ? disconnectButton.right : parent.left
                    anchors.leftMargin: Theme.gap / 2
                    anchors.verticalCenter: parent.verticalCenter
                    width: 18
                    height: width
                    name: "s_wifi"
                    tint: systemTools.deviceStatus.wifiConnected ? Theme.pastel : Theme.outlineVariant
                }

                CarText {
                    anchors.left: statusWifiIcon.right
                    anchors.leftMargin: Theme.gap / 2
                    anchors.right: statusCheck.visible ? statusCheck.left : statusValue.left
                    anchors.rightMargin: Theme.gap / 2
                    anchors.verticalCenter: parent.verticalCenter
                    maximumLineCount: 1
                    elide: Text.ElideRight
                    // 状态只写进右侧 value，这里放网络名或「WiFi」，不重复状态词。
                    text: systemTools.deviceStatus.wifiConnected
                          ? (root.currentSsid !== "" ? root.currentSsid : I18n.t("已连接"))
                          : I18n.t("WiFi")
                }

                // 已连接时不再写「已连接」三个字：右侧的绿勾就是状态。
                CarText {
                    id: statusValue
                    anchors.right: statusCheck.visible ? statusCheck.left : parent.right
                    anchors.rightMargin: Theme.gap / 2
                    anchors.verticalCenter: parent.verticalCenter
                    visible: !systemTools.deviceStatus.wifiConnected
                    fontPixelSize: Theme.fontState
                    color: root.statusColor
                    maximumLineCount: 1
                    text: root.statusText
                }

                MaterialIcon {
                    id: statusCheck
                    anchors.right: parent.right
                    anchors.rightMargin: Theme.gap
                    anchors.verticalCenter: parent.verticalCenter
                    width: 18
                    height: width
                    visible: systemTools.deviceStatus.wifiConnected
                    name: "s_check_circle"
                    tint: Theme.pastel
                }
            }
        }

        SettingsHint {
            width: contentColumn.width
            visible: root.failure !== ""
            warning: true
            text: root.failure
        }

        // ---- 可用网络 ----
        SettingsSection {
            width: contentColumn.width
            title: I18n.t("可用网络")
            iconName: "s_wifi"
            // 网络个数与刷新都收到标题行右侧，列表不再多一行。
            trailingText: root.scanText
            trailingColor: root.scanColor
            trailingIcon: "s_refresh"
            trailingEnabled: !systemTools.wifiScanning && !systemTools.wifiConnecting
            onTrailingClicked: systemTools.scanWifi()

            Repeater {
                model: root.availableNetworks
                delegate: Item {
                    id: netRow
                    required property var modelData
                    width: parent ? parent.width : 0
                    height: 56

                    readonly property bool current: modelData.connected === true
                    readonly property bool busy: systemTools.wifiConnecting

                    Rectangle {
                        anchors.fill: parent
                        anchors.margins: 2
                        radius: Theme.shapeMedium
                        color: rowMouse.containsMouse ? Theme.surfaceContainerHigh : "transparent"
                    }

                    SettingsRow {
                        anchors.fill: parent
                        iconName: root.signalIcon(modelData.signal)
                        title: modelData.ssid
                        value: netRow.current ? I18n.t("已连接") : ""
                        valueColor: Theme.foreground

                        MaterialIcon {
                            visible: root.isSecure(modelData.security) && !netRow.current
                            width: 16
                            height: width
                            name: "s_lock"
                            tint: Theme.outlineVariant
                        }
                        MaterialIcon {
                            visible: netRow.current
                            width: 18
                            height: width
                            name: "s_check_circle"
                            tint: Theme.pastel
                        }
                    }

                    MouseArea {
                        id: rowMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: !netRow.busy
                        cursorShape: Qt.PointingHandCursor
                        onClicked: if (!netRow.current)
                                       root.pick(netRow.modelData.ssid, netRow.modelData.security)
                    }
                }
            }
        }
    }

    // ---- 密码框：只有加密网络才会弹出 ----
    Popup {
        id: passwordDialog
        objectName: "networkWifiPasswordDialog"
        parent: Overlay.overlay
        width: Math.min(420 * Theme.scaleFactor, parent ? parent.width - Theme.gap * 2 : 400)
        // 位置在弹出前现算：mapToItem 不是响应式的，写成绑定只会在页面尚未排好版时
        // 求值一次。内容区取最近的可滚动视口（左栏与标题栏之外）居中。
        readonly property var hostWindow: root.Window.window
        readonly property var vk: hostWindow ? hostWindow.virtualKeyboard : null
        readonly property bool keyboardVisible: vk !== null && vk.visible === true
        onKeyboardVisibleChanged: if (opened) place()
        function place() {
            const ov = Overlay.overlay
            if (!ov)
                return
            let view = root
            while (view && view.contentY === undefined)
                view = view.parent
            const area = view || root
            const origin = area.mapToItem(ov, 0, 0)
            x = Math.max(Theme.gap, Math.min(ov.width - width - Theme.gap,
                                             origin.x + (area.width - width) / 2))
            let bottom = ov.height - height - Theme.gap
            if (keyboardVisible)
                bottom = Math.min(bottom,
                                  hostWindow.height - vk.y - height - Theme.gap)
            y = Math.max(Theme.gap, Math.min(bottom,
                                             origin.y + (area.height - height) / 2))
        }
        onAboutToShow: place()
        padding: Theme.gap
        modal: true
        closePolicy: Popup.CloseOnEscape

        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surfaceContainer
            border.color: Theme.outline
            border.width: 1
        }

        contentItem: ColumnLayout {
            spacing: Theme.gap

            CarText {
                fontPixelSize: Theme.fontGroup
                font.weight: Font.DemiBold
                Layout.fillWidth: true
                text: root.pendingSsid
                elide: Text.ElideRight
            }
            CarField {
                id: passwordField
                objectName: "networkWifiPassword"
                Layout.fillWidth: true
                echoMode: TextInput.Password
                placeholderText: I18n.t("WiFi 密码")
                onKeyboardRequested: root.keyboardRequested()
                onAccepted: if (passwordField.text.length > 0) connectButton.clicked()
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Item { Layout.fillWidth: true }
                IconButton {
                    onClicked: { passwordDialog.close(); root.pendingSsid = "" }
                    label: I18n.t("取消")
                    iconName: "s_close"
                }
                IconButton {
                    id: connectButton
                    objectName: "networkWifiConnect"
                    enabled: !systemTools.wifiConnecting && passwordField.text.length > 0
                    onClicked: {
                        root.failure = ""
                        systemTools.connectWifi(root.pendingSsid, passwordField.text)
                        passwordDialog.close()
                        root.pendingSsid = ""
                    }
                    label: systemTools.wifiConnecting ? I18n.t("连接中…") : I18n.t("连接")
                    iconName: "s_check"
                }
            }
        }
    }

    // 失败原因来自后端；成功由上方状态行自然反映，不再另弹提示。
    Connections {
        target: systemTools
        function onWifiConnectFinished(ok, message) {
            if (!ok) root.failure = message && message !== "" ? message : I18n.t("连接失败")
        }
    }
}
