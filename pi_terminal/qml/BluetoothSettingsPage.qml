import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Terminal.Native 1.0

// 「蓝牙连接」设置分类（docs/design/module-ble-transport.md §5）。
//
// - 所有数据都来自 BlueZ 的 ObjectManager/Device1/Adapter1（经 BluetoothManager）；
//   这里不保存“已知设备”副本，只把后端投影按模块地址和当前可用状态过滤后渲染。
// - 模块 BLE 地址由宿主注入：设置页本地先过滤一遍，动作函数再检查一遍；后端
//   pairDevice/forgetDevice/connectProfile 还会拒绝一次（双保险，避免误把模块
//   当普通外设配对）。
// - 配对助手由后端 org.bluez.Agent1 驱动：PIN/Passkey 输入、数字比较确认、显示
//   配对码都通过属性映射到这个页面的模态对话框。
// - 只做按设备声明的 profile UUID 连接/断开；不管理音频 codec/路由、RFCOMM/SPP
//   数据通道或 BLE GATT 数据。
ColumnLayout {
    id: root
    objectName: "bluetoothSettingsPage"

    // 宿主可选注入：Main 若设置 context property "bluetoothManager" 就用它，
    // 否则退回 Terminal.Native 里注册的同一单例（见 src/ui/TerminalUi.cpp）。
    readonly property var bt: (typeof bluetoothManager !== "undefined" && bluetoothManager)
                              ? bluetoothManager : BluetoothLink

    signal keyboardRequested()
    signal keyboardDismissed()
    signal notifyRequested(string title, string message, bool important)

    spacing: Theme.gap

    readonly property bool available: root.bt ? root.bt.available === true : false
    readonly property bool powered: root.bt ? root.bt.powered === true : false
    readonly property bool scanning: root.bt ? root.bt.scanning === true : false
    readonly property bool pairingBusy: root.bt ? root.bt.pairingBusy === true : false
    readonly property bool pairingConfirm: root.bt ? root.bt.pairingConfirmPending === true : false
    readonly property bool pairingInput: root.bt ? root.bt.pairingInputPending === true : false
    readonly property string pairingCode: root.bt ? String(root.bt.pairingCode || "") : ""
    readonly property string pairingHint: root.bt ? String(root.bt.pairingHint || "") : ""
    readonly property string pairingDevice: root.bt ? String(root.bt.pairingDevice || "") : ""
    readonly property bool pairingNumeric: root.bt ? root.bt.pairingInputNumeric === true : false
    readonly property bool pairingDialogVisible: root.available
        && (root.pairingConfirm || root.pairingInput || root.pairingCode !== "")

    readonly property var adapterList: root.bt ? (root.bt.adapters || []) : []
    readonly property var allDevices: root.bt ? (root.bt.devices || []) : []
    readonly property var moduleList: root.bt ? (root.bt.moduleAddresses || []) : []

    // 设置页自己的过滤（后端 devices 已按模块地址过滤过一次）。动作函数里
    // 再调用 isModuleAddress() 检查一次，防止通过其它入口绕过列表。
    readonly property var visibleDevices: {
        const out = []
        const list = root.allDevices
        for (let i = 0; i < list.length; ++i) {
            if (!root.isModuleAddress(list[i].address)) out.push(list[i])
        }
        return out
    }

    readonly property string scanText: !root.powered ? I18n.t("已关闭")
        : root.scanning ? I18n.t("扫描中…")
        : I18n.t("%1 台设备").arg(root.visibleDevices.length)

    property string message: ""
    property string pendingForgetAddress: ""
    property string expandedAddress: ""

    function normalizeAddress(raw) {
        let value = String(raw || "").trim().toLowerCase().replace(/-/g, ":")
        value = value.replace(/ /g, "")
        if (/^[0-9a-f]{12}$/.test(value)) {
            let formatted = ""
            for (let i = 0; i < 12; i += 2) {
                if (formatted !== "") formatted += ":"
                formatted += value.substring(i, i + 2)
            }
            value = formatted
        }
        return value
    }

    function isModuleAddress(address) {
        const target = root.normalizeAddress(address)
        if (target === "") return false
        for (let i = 0; i < root.moduleList.length; ++i) {
            if (root.normalizeAddress(root.moduleList[i]) === target) return true
        }
        if (root.bt && typeof root.bt.isModuleAddress === "function")
            return root.bt.isModuleAddress(address) === true
        return false
    }

    function isPairingDevice(address) {
        return root.pairingBusy
            && root.normalizeAddress(root.pairingDevice) === root.normalizeAddress(address)
    }

    function deviceLabel(address) {
        const target = root.normalizeAddress(address)
        for (let i = 0; i < root.allDevices.length; ++i) {
            if (root.normalizeAddress(root.allDevices[i].address) === target)
                return String(root.allDevices[i].name || root.allDevices[i].address)
        }
        return address
    }

    function deviceValue(device) {
        if (root.isPairingDevice(device.address)) return I18n.t("配对中…")
        if (device.connected === true) return I18n.t("已连接")
        if (device.paired === true) return I18n.t("已配对")
        return I18n.t("未配对")
    }

    function deviceValueColor(device) {
        if (root.isPairingDevice(device.address)) return Theme.warning
        if (device.connected === true || device.paired === true) return Theme.foreground
        return Theme.onSurfaceVariant
    }

    function profileTitle(profile) {
        const name = String(profile.name || "")
        return I18n.t(name !== "" ? name : String(profile.uuid || ""))
    }

    function clearMessage() {
        root.message = ""
    }

    function showMessage(text) {
        const value = String(text || "")
        if (value === "") return
        root.message = I18n.t(value)
        root.notifyRequested(I18n.t("蓝牙"), root.message, true)
    }

    function refreshDevices() {
        if (root.bt && typeof root.bt.refresh === "function") root.bt.refresh()
    }

    function toggleScan() {
        if (!root.bt) return
        root.clearMessage()
        if (root.scanning) root.bt.stopScan()
        else if (root.powered) root.bt.startScan()
    }

    function setAdapterPowered(path, value) {
        if (!root.bt) return
        root.clearMessage()
        root.bt.setAdapterPowered(path, value)
    }

    function guardDevice(address) {
        if (root.isModuleAddress(address)) {
            root.showMessage(I18n.t("模块蓝牙地址由“设备与模块”页管理"))
            return false
        }
        if (!root.available) {
            root.showMessage(root.bt && root.bt.unavailableReason !== ""
                             ? String(root.bt.unavailableReason) : I18n.t("蓝牙不可用"))
            return false
        }
        return true
    }

    function pairDevice(address) {
        if (!root.guardDevice(address)) return
        root.clearMessage()
        root.pendingForgetAddress = ""
        root.bt.pairDevice(address)
    }

    function cancelPairing() {
        if (!root.bt) return
        root.clearMessage()
        root.bt.cancelPairing()
    }

    function requestForget(address) {
        if (!root.guardDevice(address)) return
        root.clearMessage()
        root.expandedAddress = ""
        root.pendingForgetAddress = address
    }

    function cancelForget() {
        root.pendingForgetAddress = ""
    }

    function confirmForget(address) {
        if (!root.guardDevice(address)) return
        root.clearMessage()
        root.pendingForgetAddress = ""
        root.bt.forgetDevice(address)
    }

    function toggleProfiles(address) {
        root.expandedAddress = root.expandedAddress === address ? "" : address
    }

    function connectProfile(address, uuid) {
        if (!root.guardDevice(address)) return
        root.clearMessage()
        root.bt.connectProfile(address, uuid)
    }

    function disconnectProfile(address, uuid) {
        if (!root.guardDevice(address)) return
        root.clearMessage()
        root.bt.disconnectProfile(address, uuid)
    }

    function submitPairing() {
        if (!root.bt) return
        if (root.pairingInput) {
            const code = pairCodeField.text.trim()
            if (code.length === 0) return
            root.bt.submitPairingCode(code)
        } else if (root.pairingConfirm) {
            root.bt.confirmPairing(true)
        }
    }

    // 后端 notice 只用于“操作没成功/被拒绝”的反馈；成功态由设备列表和配对
    // 状态自然反映，不额外弹提示。
    Connections {
        target: root.bt
        function onNotice(text) { root.showMessage(text) }
    }

    function syncPairingDialog() {
        if (!pairingDialog) return
        if (root.pairingDialogVisible) {
            if (!pairingDialog.opened) pairingDialog.open()
        } else if (pairingDialog.opened) {
            pairingDialog.close()
        }
    }

    Component.onCompleted: {
        if (root.bt && typeof root.bt.refresh === "function") root.bt.refresh()
        // 进入页面时可能已有配对码/确认在等（例如传输层触发）；补一次弹窗同步。
        Qt.callLater(root.syncPairingDialog)
    }

    onPairingDialogVisibleChanged: root.syncPairingDialog()

    // 切走分类时页面会被卸载：只收键盘，不取消配对。传输层的 ensurePaired 也可能
    // 正在等这次配对，随意取消会把模块链路配对一起打断。
    onVisibleChanged: if (!root.visible) root.keyboardDismissed()

    onPairingInputChanged: {
        if (root.pairingInput) {
            pairCodeField.text = ""
            pairCodeField.forceActiveFocus()
            root.keyboardRequested()
        }
    }

    // ------------------------------------------------------------ 适配器
    SettingsSection {
        objectName: "bluetoothAdapterSection"
        Layout.fillWidth: true
        title: I18n.t("蓝牙")
        iconName: "s_bluetooth"
        trailingText: ""
        trailingIcon: root.available ? "" : "s_refresh"
        trailingEnabled: !root.available
        onTrailingClicked: root.refreshDevices()

        SettingsRow {
            visible: !root.available
            iconName: "s_bluetooth_off"
            title: I18n.t("蓝牙适配器")
            value: I18n.t("不可用")
            valueColor: Theme.warning
        }

        Repeater {
            model: root.available ? root.adapterList : []
            delegate: SettingsRow {
                required property var modelData
                required property int index
                objectName: "bluetoothAdapterRow" + index
                iconName: modelData.powered === true ? "s_bluetooth" : "s_bluetooth_off"
                title: String(modelData.name || I18n.t("蓝牙适配器"))

                Switch {
                    id: adapterSwitch
                    objectName: "bluetoothAdapterSwitch" + index
                    // onClicked 后 Switch 会自己翻转 checked；用 Binding 跟后端状态，
                    // 等 PropertiesChanged 回来再对齐，不写死 checked。
                    Binding {
                        target: adapterSwitch
                        property: "checked"
                        value: modelData.powered === true
                    }
                    enabled: root.available && !root.pairingBusy
                    onClicked: root.setAdapterPowered(String(modelData.path), checked)
                }
            }
        }
    }

    // ------------------------------------------------------------ 扫描与已知设备
    SettingsSection {
        objectName: "bluetoothDeviceSection"
        Layout.fillWidth: true
        visible: root.available
        title: I18n.t("蓝牙设备")
        iconName: "s_bluetooth"
        trailingText: root.scanText
        trailingColor: root.scanning ? Theme.warning : Theme.onSurfaceVariant
        trailingIcon: root.scanning ? "s_close" : "s_refresh"
        trailingEnabled: root.available && (root.scanning || root.powered)
        onTrailingClicked: root.toggleScan()

        SettingsRow {
            visible: root.available && !root.powered
            iconName: "s_bluetooth_off"
            title: I18n.t("蓝牙已关闭")
            description: I18n.t("打开开关后可扫描设备")
        }

        SettingsRow {
            visible: root.available && root.powered && root.visibleDevices.length === 0
            iconName: "s_bluetooth"
            title: I18n.t("还没有已知设备")
            description: I18n.t("扫描后会出现在这里")
        }

        Repeater {
            model: root.visibleDevices
            delegate: Column {
                id: deviceBlock
                required property var modelData
                required property int index
                readonly property bool expanded: root.expandedAddress === modelData.address
                readonly property var profiles: modelData.profiles || []
                width: parent ? parent.width : 0
                spacing: 0

                SettingsRow {
                    visible: root.pendingForgetAddress !== modelData.address
                    objectName: "bluetoothDeviceRow_" + modelData.address
                    showDivider: true
                    iconName: modelData.connected === true ? "s_link"
                              : modelData.paired === true ? "s_bluetooth" : "s_bluetooth"
                    title: String(modelData.name || modelData.address)
                    value: root.deviceValue(modelData)
                    valueColor: root.deviceValueColor(modelData)

                    // 正在配对：取消；否则未配对可发起配对。
                    SettingsRowAction {
                        objectName: root.isPairingDevice(modelData.address)
                                    ? "bluetoothCancelPairAction"
                                    : "bluetoothPairAction"
                        visible: root.isPairingDevice(modelData.address)
                                 || modelData.paired !== true
                        iconName: root.isPairingDevice(modelData.address) ? "s_close" : "s_add"
                        label: root.isPairingDevice(modelData.address) ? I18n.t("取消配对")
                                                                        : I18n.t("配对")
                        enabled: root.available && root.powered && !root.pairingBusy
                                 || root.isPairingDevice(modelData.address)
                        onClicked: if (root.isPairingDevice(modelData.address))
                                       root.cancelPairing()
                                   else
                                       root.pairDevice(modelData.address)
                    }
                    SettingsRowAction {
                        objectName: "bluetoothForgetAction_" + modelData.address
                        iconName: "s_trash"
                        label: I18n.t("忘记设备")
                        enabled: root.available && !root.pairingBusy
                        onClicked: root.requestForget(modelData.address)
                    }
                    SettingsRowAction {
                        objectName: "bluetoothProfilesAction_" + modelData.address
                        iconName: "s_chevron_right"
                        label: I18n.t("查看配置")
                        glyphRotation: deviceBlock.expanded ? 90 : 0
                        onClicked: root.toggleProfiles(modelData.address)
                    }
                }

                // 行内二次确认：忘记会删除 BlueZ 里的配对信息。
                SettingsRow {
                    visible: root.pendingForgetAddress === modelData.address
                    showDivider: true
                    danger: true
                    iconName: "s_warning"
                    title: I18n.t("忘记此设备？")
                    description: I18n.t("会删除配对信息")

                    SettingsRowAction {
                        objectName: "bluetoothForgetConfirm"
                        iconName: "s_check"
                        label: I18n.t("忘记")
                        onClicked: root.confirmForget(modelData.address)
                    }
                    SettingsRowAction {
                        objectName: "bluetoothForgetCancel"
                        iconName: "s_close"
                        label: I18n.t("取消")
                        onClicked: root.cancelForget()
                    }
                }

                // 声明的 profile UUID：connect/disconnect 按 UUID 走 BlueZ 的
                // ConnectProfile / DisconnectProfile；未知 UUID 原样显示。
                Repeater {
                    model: deviceBlock.expanded
                           && root.pendingForgetAddress !== modelData.address
                           ? deviceBlock.profiles : []
                    delegate: SettingsRow {
                        id: profileRow
                        required property var modelData
                        required property int index
                        showDivider: true
                        iconName: "s_link"
                        title: root.profileTitle(modelData)

                        SettingsRowAction {
                            objectName: "bluetoothProfileConnect"
                            iconName: "s_link"
                            label: I18n.t("连接配置")
                            enabled: root.available && root.powered && !root.pairingBusy
                                     && deviceBlock.modelData.paired === true
                            onClicked: root.connectProfile(deviceBlock.modelData.address,
                                                           String(modelData.uuid))
                        }
                        SettingsRowAction {
                            objectName: "bluetoothProfileDisconnect"
                            iconName: "s_unlink"
                            label: I18n.t("断开配置")
                            enabled: root.available && root.powered && !root.pairingBusy
                            onClicked: root.disconnectProfile(deviceBlock.modelData.address,
                                                              String(modelData.uuid))
                        }
                    }
                }

                SettingsRow {
                    visible: deviceBlock.expanded && deviceBlock.profiles.length === 0
                             && root.pendingForgetAddress !== modelData.address
                    showDivider: true
                    iconName: "s_info"
                    title: I18n.t("没有可用的蓝牙配置")
                }
            }
        }
    }

    // 配对助手不可用（BlueZ 权限不足最常见）：仍允许 Just Works 设备尝试配对，
    // 但把降级原因明确告诉用户，不假装交互配对可用。
    SettingsHint {
        objectName: "bluetoothAgentHint"
        Layout.fillWidth: true
        visible: root.available && root.bt
                 && root.bt.pairingAgentAvailable === false
                 && String(root.bt.pairingAgentReason || "") !== ""
        warning: true
        text: I18n.t(String(root.bt ? root.bt.pairingAgentReason : ""))
    }

    SettingsHint {
        objectName: "bluetoothUnavailableHint"
        Layout.fillWidth: true
        visible: !root.available && root.bt
                 && String(root.bt.unavailableReason || "") !== ""
        warning: true
        text: I18n.t(String(root.bt ? root.bt.unavailableReason : ""))
    }

    SettingsHint {
        objectName: "bluetoothMessage"
        Layout.fillWidth: true
        visible: root.message !== ""
        warning: true
        text: root.message
    }

    // ------------------------------------------------------------ 配对码/确认对话框
    Popup {
        id: pairingDialog
        objectName: "bluetoothPairingDialog"
        parent: Overlay.overlay
        width: Math.min(460 * Theme.scaleFactor, parent ? parent.width - Theme.gap * 2 : 420)
        // 不用 open: 绑定（Popup 的 open 是方法，不是可绑定属性）；由
        // syncPairingDialog() 跟随后端状态打开/关闭。
        modal: true
        padding: Theme.gap
        closePolicy: Popup.NoAutoClose

        // 位置在弹出前现算；键盘出现时上移，避免挡住输入框与按钮。
        readonly property var hostWindow: root.Window.window
        readonly property var vk: (hostWindow && hostWindow.virtualKeyboard)
                                  ? hostWindow.virtualKeyboard : null
        readonly property bool keyboardVisible: vk !== null && vk !== undefined
                                               && vk.visible === true
        onKeyboardVisibleChanged: if (opened) place()
        function place() {
            const ov = Overlay.overlay
            if (!ov) return
            let view = root
            while (view && view.contentY === undefined) view = view.parent
            const area = view || root
            const origin = area.mapToItem(ov, 0, 0)
            x = Math.max(Theme.gap, Math.min(ov.width - width - Theme.gap,
                                             origin.x + (area.width - width) / 2))
            let bottom = ov.height - height - Theme.gap
            if (keyboardVisible)
                bottom = Math.min(bottom, hostWindow.height - vk.y - height - Theme.gap)
            y = Math.max(Theme.gap, Math.min(bottom,
                                             origin.y + (area.height - height) / 2))
        }
        onAboutToShow: {
            place()
            if (root.pairingInput) {
                pairCodeField.text = ""
                pairCodeField.forceActiveFocus()
                root.keyboardRequested()
            }
        }
        onClosed: {
            pairCodeField.text = ""
            root.keyboardDismissed()
        }

        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surfaceContainer
            border.color: Theme.outline
            border.width: 1
        }

        contentItem: ColumnLayout {
            spacing: Theme.gap

            CarText {
                Layout.fillWidth: true
                fontPixelSize: Theme.fontGroup
                font.weight: Font.DemiBold
                text: root.pairingInput ? I18n.t("输入配对码")
                      : root.pairingConfirm ? I18n.t("确认配对")
                      : I18n.t("配对码")
            }
            CarText {
                Layout.fillWidth: true
                visible: root.pairingDevice !== ""
                fontPixelSize: Theme.fontDesc
                color: Theme.onSurfaceVariant
                text: root.deviceLabel(root.pairingDevice)
                elide: Text.ElideRight
                maximumLineCount: 1
            }
            CarText {
                objectName: "bluetoothPairingCode"
                Layout.fillWidth: true
                visible: root.pairingCode !== ""
                horizontalAlignment: Text.AlignHCenter
                fontPixelSize: Theme.fontGroup
                font.weight: Font.DemiBold
                font.letterSpacing: 2
                text: root.pairingCode.length === 6
                      ? root.pairingCode.substring(0, 3) + " " + root.pairingCode.substring(3)
                      : root.pairingCode
            }
            CarText {
                objectName: "bluetoothPairingHint"
                Layout.fillWidth: true
                visible: root.pairingHint !== ""
                fontPixelSize: Theme.fontDesc
                color: Theme.onSurfaceVariant
                wrapMode: Text.Wrap
                text: I18n.t(root.pairingHint)
            }
            CarField {
                id: pairCodeField
                objectName: "bluetoothPairingCodeField"
                Layout.fillWidth: true
                visible: root.pairingInput
                kind: root.pairingNumeric ? "pin" : "text"
                placeholderText: root.pairingNumeric ? I18n.t("6 位配对码") : I18n.t("配对码")
                maximumLength: root.pairingNumeric ? 6 : 16
                inputMethodHints: root.pairingNumeric ? Qt.ImhDigitsOnly
                                                      : Qt.ImhNoPredictiveText
                onKeyboardRequested: root.keyboardRequested()
                onAccepted: root.submitPairing()
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Item { Layout.fillWidth: true }
                SettingsRowAction {
                    objectName: "bluetoothPairingCancel"
                    iconName: "s_close"
                    label: I18n.t("取消配对")
                    onClicked: root.cancelPairing()
                }
                CarButton {
                    objectName: "bluetoothPairingConfirm"
                    visible: root.pairingInput || root.pairingConfirm
                    accent: true
                    iconName: "s_check"
                    text: I18n.t("配对")
                    enabled: root.pairingInput ? pairCodeField.text.length > 0 : true
                    onClicked: root.submitPairing()
                }
            }
        }
    }
}
