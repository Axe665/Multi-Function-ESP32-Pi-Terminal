import QtQuick
import QtQuick.Layouts

// 第 4 步：网络（参考 Win11 OOBE 的联网页）。
//
// 与旧版的区别：旧版只显示「网络已连接/未连接」+ 重新检测，实际上要用户自己去
// 桌面设置里连 Wi-Fi。这里改成能直接选 Wi-Fi 并连接、并显示有线网络状态。
// 仍然允许跳过：隐藏 SSID / 802.1x / 企业证书这类场景不塞进开箱向导。
//
// 版式：全部内容排在向导的内容卡片里，字号走 Theme token；列表限高滚动。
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

    // 选中的网络（空 = 没选）。2026-12-02 起与设置页统一成两步配网：
    // 点列表项只是**选中**，真正发起连接必须点 Wi-Fi 标题行右侧的「连接」。
    // 旧实现是「点加密网络就展开密码区、点开放网络直接连」，两套手感并存，
    // 而且开放网络没有反悔余地。
    property string selectedSsid: ""
    property string pendingPassword: ""
    property string notice: ""
    property bool noticeIsError: false

    readonly property var selectedNetwork: {
        const list = step.networks
        for (let i = 0; i < list.length; ++i)
            if (list[i].ssid === selectedSsid) return list[i]
        return null
    }
    readonly property bool selectedSecure: selectedNetwork
        ? (!!selectedNetwork.security && selectedNetwork.security !== "--") : false
    // 密码长度由输入框推上来，不要在这里直接读 passwordField.text：
    // 属性声明位于密码框之前，首次求值时那个 id 还不存在（踩过的坑）。
    property int passwordLength: 0
    readonly property bool canConnect: selectedSsid !== ""
        && !systemTools.wifiConnecting && !systemTools.wifiScanning
        && (!selectedSecure || passwordLength > 0)

    // 三格信号强度（Win11 那种「几格」的表达；nmcli 给的是 0-100）
    // 与设置页 WiFi 列表同一套四档（≥75 / 50–74 / 25–49 / <25）。
    function signalIcon(signal) {
        if (signal >= 75) return "signal_wifi_4_bar"
        if (signal >= 50) return "network_wifi_3_bar"
        if (signal >= 25) return "network_wifi_2_bar"
        return "network_wifi_1_bar"
    }

    function passwordPlaceholder() {
        if (selectedSsid === "") return I18n.t("Wi-Fi 密码")
        if (!selectedSecure) return I18n.t("该网络无需密码")
        return I18n.t("输入 %1 的密码").arg(selectedSsid)
    }

    // 点列表项 = 只选中。加密网络顺手把焦点放进密码框，这一步会经
    // onActiveFocusChanged 拉起向导键盘并交给避让引擎；开放网络不聚焦，
    // 因为密码框是禁用的。
    function pickNetwork(ssid, security, connected) {
        if (systemTools.wifiConnecting) return
        if (connected) return                       // 已连接的不重复操作
        notice = ""
        noticeIsError = false
        if (ssid !== selectedSsid) {
            pendingPassword = ""
            passwordField.text = ""
        }
        selectedSsid = ssid
        const secure = !!security && security !== "--"
        if (secure) passwordField.forceActiveFocus()
    }

    // 取消选中：收起密码区、收键盘、清避让状态。向导里键盘是全局浮层，
    // 不收的话它会浮在下一步内容上。
    function cancelSelection() {
        selectedSsid = ""
        pendingPassword = ""
        passwordField.text = ""
        notice = ""
        noticeIsError = false
        wizard.hideKeyboard()
        wizard.clearKeyboardAvoid()
    }

    // 唯一的连接入口：标题行按钮与密码框回车都走这里。
    function connectSelected() {
        if (!canConnect) return
        notice = I18n.t("正在连接到 %1…").arg(selectedSsid)
        noticeIsError = false
        systemTools.connectWifi(selectedSsid, selectedSecure ? pendingPassword : "")
    }

    Component.onCompleted: {
        onboarding.probeNetwork()
        systemTools.scanWifi()
    }


    Connections {
        target: systemTools
        function onWifiConnectFinished(ok, message) {
            // 连接结束后收起选中：密码区随之隐藏，向导键盘必须一起收，
            // 否则它会浮在下一步的内容上（向导的键盘是全局浮层）。
            step.selectedSsid = ""
            step.pendingPassword = ""
            step.notice = ok ? I18n.t("已连接到 %1").arg(message) : message
            step.noticeIsError = !ok
            step.wizard.hideKeyboard()
            step.wizard.clearKeyboardAvoid()
            // 连上后刷新列表（已连接标记）与接口状态
            systemTools.scanWifi()
            onboarding.probeNetwork()
        }
        function onWifiScanFinished(networks) {
            // 刷新后选中的网络若不在了，清掉选中，避免对着不存在的目标点连接。
            let found = false
            for (let i = 0; i < networks.length; ++i)
                if (networks[i].ssid === step.selectedSsid) { found = true; break }
            if (!found) {
                step.selectedSsid = ""
                step.pendingPassword = ""
            }
        }
    }

    // 内容总高交给 Loader 决定滚动范围。
    implicitHeight: contentColumn.implicitHeight
    Column {
        id: contentColumn
        width: parent.width
        spacing: Theme.space4

        CarText {
            width: parent.width
            text: I18n.t("连接到网络")
            heading: true
            color: Theme.foreground
            wrapMode: Text.WordWrap
        }
        CarText {
            width: parent.width
            text: step.anyLinkUp
                  ? I18n.t("已经连上网。也可以继续修改，或直接进入下一步。")
                  : I18n.t("选择下面的 Wi-Fi 连接；插上网线会自动连好。也可以暂时跳过，进入桌面后在设置里连接。")
            subdued: true
            wrapMode: Text.WordWrap
        }

        // ---- 有线网络状态 ----
        Rectangle {
            width: parent.width
            height: Math.max(Theme.hit, 56 * Theme.scaleFactor)
            radius: Theme.shapeMedium
            color: Theme.surfaceContainerHigh
            border.width: 1
            border.color: step.ethernetUp ? Theme.primary : Theme.outlineVariant

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.space4
                anchors.rightMargin: Theme.space4
                spacing: Theme.space3

                // 状态点：放在 RowLayout 里必须走 Layout.preferred*，直接写
                // width/height 会被布局覆盖成 0。
                Rectangle {
                    Layout.preferredWidth: Math.max(8, 10 * Theme.scaleFactor)
                    Layout.preferredHeight: Layout.preferredWidth
                    radius: width / 2
                    color: step.ethernetUp ? Theme.primary : Theme.outline
                }
                CarText {
                    Layout.fillWidth: true
                    text: I18n.t("以太网")
                    color: Theme.foreground
                    fontPixelSize: Theme.fontState
                    elide: Text.ElideRight
                }
                CarText {
                    text: step.ethernetUp ? I18n.t("已连接")
                                          : I18n.t("未连接（插上网线会自动识别）")
                    color: step.ethernetUp ? Theme.primary : Theme.onSurfaceVariant
                    fontPixelSize: Theme.fontDesc
                }
            }
        }

        // ---- Wi-Fi 标题 + 刷新 + 连接 ----
        // 「连接」放在这一行右侧（与设置页「扫描 | 连接」同样的相对位置）：
        // 选中网络后视线还在列表上，按钮在右上角不需要滚动就能点到。
        RowLayout {
            width: parent.width
            spacing: Theme.space2

            CarText {
                Layout.fillWidth: true
                text: I18n.t("Wi-Fi 网络")
                color: Theme.foreground
                fontPixelSize: Theme.fontState
            }
            // 次操作：刷新。
            M3Button {
                variant: "text"
                iconName: "refresh"
                text: systemTools.wifiScanning ? I18n.t("扫描中…") : I18n.t("刷新")
                enabled: !systemTools.wifiScanning && !systemTools.wifiConnecting
                onClicked: systemTools.scanWifi()
            }
            // 主操作：连接（本页唯一的实心主色按钮）。
            M3Button {
                objectName: "oobeWifiConnect"
                variant: "filled"
                iconName: "check"
                text: systemTools.wifiConnecting ? I18n.t("连接中…") : I18n.t("连接")
                enabled: step.canConnect
                onClicked: step.connectSelected()
            }
        }

        // ---- 已选网络 + 密码输入（选中后展开）----
        // 连接按钮在标题行，这里只负责输密码与取消。
        Rectangle {
            width: parent.width
            height: visible ? passwordColumn.implicitHeight + Theme.space4 * 2 : 0
            visible: step.selectedSsid !== ""
            radius: Theme.shapeMedium
            color: Theme.surfaceContainerLowest
            border.width: 1
            border.color: Theme.primary

            Column {
                id: passwordColumn
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: Theme.space4
                spacing: Theme.space2

                CarText {
                    width: parent.width
                    text: step.selectedSecure
                          ? I18n.t("连接到 %1").arg(step.selectedSsid)
                          : I18n.t("%1 无需密码，点「连接」即可").arg(step.selectedSsid)
                    color: Theme.foreground
                    fontPixelSize: Theme.fontState
                    elide: Text.ElideRight
                }
                CarField {
                    id: passwordField
                    width: parent.width
                    echoMode: TextInput.Password
                    placeholderText: step.passwordPlaceholder()
                    // 开放网络没有密码可填：禁用输入框，避免用户对着空框发呆。
                    enabled: step.selectedSecure
                    text: step.pendingPassword
                    onTextChanged: {
                        step.pendingPassword = text
                        // 长度推给父级做 canConnect 判定，父级不反向引用本 id。
                        step.passwordLength = text.length
                    }
                    onActiveFocusChanged: {
                        if (activeFocus) {
                            wizard.showKeyboard(false, false)
                            // 立即登记一次 target：键盘 Popup 的 visible 变化会先于
                            // Qt.callLater 的回调触发引擎重算，那一刻 target 还是 null
                            // 就只能空算（实测 shift 恒 0、输入框被键盘盖住）。
                            // 下面那次延迟调用负责在密码区布局完成后重新量位置。
                            wizard.avoidKeyboard(passwordField)
                            Qt.callLater(function() { wizard.avoidKeyboard(passwordField) })
                        } else {
                            wizard.clearKeyboardAvoid()
                        }
                    }
                    onAccepted: step.connectSelected()
                }
                RowLayout {
                    width: parent.width
                    spacing: Theme.space2

                    // 「连接」已移到标题行；这里只保留取消，用于反悔收起密码区。
                    M3Button {
                        objectName: "oobeWifiCancel"
                        variant: "text"
                        text: I18n.t("取消")
                        onClicked: step.cancelSelection()
                    }
                }
            }
        }

        // ---- Wi-Fi 列表（可滚动，限高）----
        Rectangle {
            width: parent.width
            height: 196 * Theme.scaleFactor + Theme.space2
            radius: Theme.shapeMedium
            color: Theme.surfaceContainerHigh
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
                    id: netRow
                    required property var modelData
                    // 选中态：accent 半透明底 + 行尾勾。双重标记，不单靠颜色。
                    readonly property bool picked: step.selectedSsid === modelData.ssid
                    width: networkList.width
                    height: Math.max(Theme.hit, 48 * Theme.scaleFactor)
                    color: netRow.picked
                           ? Qt.rgba(Theme.primary.r, Theme.primary.g, Theme.primary.b, 0.22)
                           : netMouse.containsMouse ? Theme.surfaceContainerHighest
                                                    : (modelData.connected ? Theme.surfaceContainer
                                                                           : "transparent")
                    border.width: 0

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: Theme.space4
                        anchors.rightMargin: Theme.space4
                        spacing: Theme.space3

                        MaterialIcon {
                            Layout.preferredWidth: 18 * Theme.scaleFactor
                            Layout.preferredHeight: 18 * Theme.scaleFactor
                            name: step.signalIcon(Number(modelData.signal || 0))
                            light: true
                        }
                        CarText {
                            Layout.fillWidth: true
                            text: modelData.ssid
                            color: Theme.foreground
                            fontPixelSize: Theme.fontState
                            elide: Text.ElideRight
                        }
                        // 选中时用勾取代锁：锁的信息价值低于「我给谁输密码」。
                        MaterialIcon {
                            visible: netRow.picked
                            Layout.preferredWidth: 16 * Theme.scaleFactor
                            Layout.preferredHeight: 16 * Theme.scaleFactor
                            name: "check_circle"
                            light: true
                        }
                        MaterialIcon {
                            visible: !netRow.picked && !!modelData.security && modelData.security !== "--"
                            Layout.preferredWidth: 16 * Theme.scaleFactor
                            Layout.preferredHeight: 16 * Theme.scaleFactor
                            name: "lock"
                            light: true
                        }
                        CarText {
                            visible: !!modelData.connected
                            text: I18n.t("已连接")
                            color: Theme.primary
                            fontPixelSize: Theme.fontLabel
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
            CarText {
                anchors.centerIn: parent
                width: parent.width - Theme.space5 * 2
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                visible: networkList.count === 0
                text: systemTools.wifiScanning ? I18n.t("正在扫描 Wi-Fi…")
                                               : I18n.t("没有找到 Wi-Fi 网络。可以刷新，或用网线连接。")
                subdued: true
                fontPixelSize: Theme.fontDesc
            }
        }

        // ---- 结果提示 ----
        CarText {
            width: parent.width
            visible: step.notice !== ""
            text: step.notice
            color: step.noticeIsError ? Theme.error : Theme.primary
            fontPixelSize: Theme.fontDesc
            wrapMode: Text.WordWrap
        }
    }
}
