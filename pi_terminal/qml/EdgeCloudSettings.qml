import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「网络 → 边与云/连通性」段（2026-12-03 拆两块、合成一块）。
//
// 内容来源：
// - AdviceSettingsPage 的 networkSegment 整段（WiFi 状态 / 云端配对 / 设备指纹 /
//   扫描局域网 / 已发现的可信边 / 配对此边 / 配对状态）→ 本页「配对」分组；
// - NetworkPermissionsSettingsPage 的「连接状态」只读 5 行 → 本页「连通性」分组。
//
// 结构按 docs/design/settings-design-system.md：
// - 根用 ColumnLayout（天然有 implicitHeight），不再套 Flickable / 返回键 /
//   页内大标题 / 外层 Rectangle 底板；分段按钮归 SettingsPage 顶栏。
// - 行一律 SettingsRow，状态进 value + valueColor（正常 foreground、需要留意
//   warning、失败 danger）；description 只在「≤12 字的后果」里出现。
// - 图标只取规范 §五 的允许清单，看不懂的（s_unlink / s_info / s_search /
//   s_wifi_off）一律留空，不让用户对着抽象符号猜。
//
// 派生属性与函数（pairAddress / pairCode / pairStatus / pairFailed /
// confirmingUnpair / nowTick / pairLocked / pairLockedText / scanStateText /
// pairErrorText / beginPairing / submitPairCode / cancelPairing / confirmUnpair /
// gateValue）随内容一起从原页面搬来，名字保持原样，外部若有引用不用改。
//
// 接口：keyboardRequested / keyboardDismissed 交给宿主弹收屏上键盘（配对码输入框
// 要用）；notifyRequested 承接配对结果通知，宿主没接也不影响配对本身。
ColumnLayout {
    id: page
    objectName: "edgeCloudSettings"

    signal keyboardRequested()
    signal keyboardDismissed()
    signal notifyRequested(string title, string message, bool important)

    // ------------------------------------------------------------ 配对状态
    property string pairAddress: ""
    property string pairCode: ""
    property string pairStatus: ""
    property bool pairFailed: false
    // 危险操作的行内二次确认：true 时「断开当前边」那一行原地换成确认 / 取消。
    property bool confirmingUnpair: false

    // 配对锁定的倒计时驱动。Date.now() 不是响应式属性，直接写进 visible/text
    // 会让秒数冻结、到点也不消失，必须由这个 tick 驱动。
    // 本页没有分段，页面可见就一直走（500 ms 一跳，秒数才跟得上）。
    property double nowTick: 0
    Timer {
        interval: 500
        repeat: true
        running: page.visible
        onTriggered: page.nowTick = Date.now()
    }
    readonly property bool pairLocked: edgePairing.lockedUntilMs > page.nowTick
    // 真实兑换进行中（C++ 的 redeeming）：提交按钮置忙，取消仍然可用。
    readonly property bool pairing: edgePairing.redeeming
    readonly property string pairLockedText: I18n.t("配对已锁定，%1 秒后可重试")
                                                    .arg(Math.max(0, Math.ceil((edgePairing.lockedUntilMs - page.nowTick) / 1000)))

    function pairErrorText(code) {
        const text = String(code || "")
        // 真实配对（C++ 异步链路）给的是可直接上屏的中文原因，本地校验给的是错误码。
        // 中文原因不再套一层「配对失败：」，否则会变成「配对失败：边响应超时」。
        if (text.length > 0 && /[^\x00-\x7F]/.test(text)) return text
        switch (text) {
        case "LOCKED": return I18n.t("尝试次数太多，暂时锁定，请稍后再试")
        case "EXPIRED": return I18n.t("配对已过期，请重新发起配对")
        case "INVALID_CODE": return I18n.t("配对码不对，请核对设备上显示的数字")
        case "NOT_PAIRING": return I18n.t("还没有发起配对")
        case "UNREACHABLE": return I18n.t("连不上设备，请检查网络")
        case "": return I18n.t("配对失败")
        default: return I18n.t("配对失败：%1").arg(code)
        }
    }
    function beginPairing(edge) {
        page.confirmingUnpair = false
        page.pairFailed = false
        page.pairAddress = edge.address + ":" + edge.port
        page.pairCode = ""
        if (!edgePairing.begin(page.pairAddress)) {
            page.pairFailed = true
            page.pairStatus = I18n.t("已锁定或正在配对，请稍后重试")
        } else {
            page.pairStatus = I18n.t("输入对方设备上显示的 6 位配对码")
        }
    }
    function submitPairCode() {
        if (page.pairing) return
        if (page.pairCode.length !== 6) return
        const r = edgePairing.submit(page.pairCode)
        if (!r.ok) {
            const message = page.pairErrorText(r.error)
            page.pairFailed = true
            page.pairStatus = message
            page.notifyRequested(I18n.t("设备配对"), message, true)
            return
        }
        page.pairFailed = false
        // 码已经交出去，输入框该收就收；键盘留在这儿只会挡住配对状态。
        page.keyboardDismissed()
        if (edgePairing.paired) {
            // 演示环境（宿主同步 confirm）不会发 completed，这里直接收尾。
            page.pairStatus = I18n.t("配对成功")
            page.notifyRequested(I18n.t("设备配对"), I18n.t("已与设备配对成功"), false)
            return
        }
        // 真实兑换是异步的：按钮按 edgePairing.redeeming 置忙，结果等 completed。
        page.pairStatus = I18n.t("正在向设备提交配对码…")
    }
    function cancelPairing() {
        edgePairing.cancel()
        page.pairAddress = ""
        page.pairCode = ""
        page.pairStatus = ""
        page.pairFailed = false
        page.keyboardDismissed()
    }

    // 真实兑换结束（C++ 的 completed）：成功/失败都在这里落到状态行与通知。
    Connections {
        target: edgePairing
        function onCompleted(ok, error) {
            if (ok || edgePairing.paired) {
                page.pairFailed = false
                page.pairStatus = I18n.t("配对成功")
                page.notifyRequested(I18n.t("设备配对"), I18n.t("已与设备配对成功"), false)
                return
            }
            const message = page.pairErrorText(error)
            page.pairFailed = true
            page.pairStatus = message
            page.notifyRequested(I18n.t("设备配对"), message, true)
        }
    }
    function confirmUnpair() {
        page.confirmingUnpair = false
        // unpair() 会发 pairedChanged(false)，上面的状态行会自动变成「未配对」。
        edgePairing.unpair()
        page.notifyRequested(I18n.t("设备配对"), I18n.t("已断开与设备的配对"), false)
    }
    readonly property string scanStateText: {
        if (edgeDiscovery.scanning) return I18n.t("扫描中…")
        if (edgeDiscovery.edges.length === 0) return I18n.t("未发现可配对设备")
        return I18n.t("发现 %1 个可配对设备").arg(edgeDiscovery.edges.length)
    }

    // ------------------------------------------------------------ 连通性
    // 连接状态来自 networkGate（运行期镜像）。QML 测试上下文不注册它，
    // 用 typeof 保护并显式访问各属性（动态 [name] 不建立绑定依赖），
    // 缺省按「未知 / 不可达」展示，不让绑定抛 ReferenceError。
    // 只保留本段 5 行用到的键；总闸 / 桌宠那两项留在 NetworkPermissionsSettingsPage。
    function gateValue(name, fallback) {
        if (typeof networkGate === "undefined" || !networkGate) return fallback
        if (name === "internetReachable") return networkGate.internetReachable
        if (name === "reason") return networkGate.reason
        if (name === "interfaceReady") return networkGate.interfaceReady
        if (name === "moduleLinkReady") return networkGate.moduleLinkReady
        if (name === "inFlight") return networkGate.inFlight
        return fallback
    }

    spacing: Theme.gap

    // ------------------------------------------------------------ 分组 1：配对
    SettingsSection {
        Layout.fillWidth: true
        title: I18n.t("配对")
        iconName: "s_link"

        // WiFi 是「能不能发现边」的前提，留在本分组第一行。
        // 状态进 value；图标只用 s_wifi（s_wifi_off 不在规范允许清单里）。
        SettingsRow {
            iconName: "s_wifi"
            title: I18n.t("WiFi")
            value: systemTools.deviceStatus.wifiConnected
                   ? I18n.t("已连接") : I18n.t("未连接")
            valueColor: systemTools.deviceStatus.wifiConnected
                        ? Theme.foreground : Theme.warning
        }

        // 云端配对状态进 value。
        SettingsRow {
            showDivider: true
            iconName: "s_cloud"
            title: I18n.t("云端配对")
            value: edgePairing.paired ? edgePairing.edgeAddress : I18n.t("未配对")
            valueColor: edgePairing.paired ? Theme.foreground : Theme.warning
        }

        // 解绑入口：配错了必须能断开，否则只能删配置目录重来。
        // 危险操作，按规范 §八保留行内二次确认。
        SettingsRow {
            visible: edgePairing.paired
            showDivider: true
            danger: true
            // 原 s_unlink 不在规范允许清单里，常态留空，确认态用 s_warning。
            iconName: page.confirmingUnpair ? "s_warning" : ""
            title: page.confirmingUnpair ? I18n.t("确认断开？")
                                         : I18n.t("断开当前设备")
            SettingsRowAction {
                visible: !page.confirmingUnpair
                objectName: "edgeUnpairButton"
                iconName: "s_unlink"
                label: I18n.t("断开")
                onClicked: page.confirmingUnpair = true
            }
            SettingsRowAction {
                visible: page.confirmingUnpair
                objectName: "edgeUnpairConfirm"
                iconName: "s_check_circle"
                label: I18n.t("确认断开")
                onClicked: page.confirmUnpair()
            }
            SettingsRowAction {
                visible: page.confirmingUnpair
                objectName: "edgeUnpairCancel"
                iconName: "s_close"
                label: I18n.t("取消")
                onClicked: page.confirmingUnpair = false
            }
        }

        // 本机设备公钥指纹：边侧核对是哪台设备来配对时要看它。
        // 64 位十六进制塞不进单行 value（到 38% 宽就被 elide），所以标题行只交代
        // 这是哪一项，完整值在下面折行显示——核对必须看全。
        SettingsRow {
            visible: edgePairing.deviceFingerprint.length > 0
            showDivider: true
            title: I18n.t("设备指纹")
        }
        Item {
            readonly property bool hasFingerprint: edgePairing.deviceFingerprint.length > 0
            visible: hasFingerprint
            width: parent.width
            height: hasFingerprint ? fingerprintText.implicitHeight + Theme.gap : 0
            CarText {
                id: fingerprintText
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: Theme.gap
                anchors.rightMargin: Theme.gap
                anchors.verticalCenter: parent.verticalCenter
                text: edgePairing.deviceFingerprint
                subdued: true
                wrapMode: Text.Wrap
            }
        }

        // 发现：局域网发现只解析地址，信任仍由 CA 指纹与配对码完成。
        SettingsRow {
            showDivider: true
            iconName: "s_lan"
            title: I18n.t("扫描局域网")
            value: page.scanStateText
            valueColor: edgeDiscovery.edges.length > 0
                        ? Theme.foreground : Theme.warning
            // 动作图标取清单里的 s_refresh（s_search 不在规范 §五 清单内），
            // 按钮文案已经写清是「扫描局域网」。
            SettingsRowAction {
                objectName: "edgeDiscoverButton"
                iconName: "s_refresh"
                label: edgeDiscovery.scanning ? I18n.t("扫描中…") : I18n.t("扫描局域网")
                enabled: !edgeDiscovery.scanning
                onClicked: edgeDiscovery.start()
            }
        }

        // 已发现的可信边：一行一条，地址进 value，动作在行尾。
        Repeater {
            model: edgeDiscovery.edges
            delegate: SettingsRow {
                required property var modelData
                showDivider: true
                title: modelData.name
                value: modelData.address + ":" + modelData.port
                CarButton {
                    objectName: "pairWithEdge"
                    compact: true
                    text: I18n.t("配对此设备")
                    onClicked: page.beginPairing(modelData)
                }
            }
        }

        // ---- 配对码输入：有目标边时才展开，取消后原地收起 ----
        // 和上面同一个分组卡：卡内是普通 Column，位置器会正常跳过不可见子项并
        // 重排；另起一张卡直接切 visible 时宽度会停在 0（实测），输入框拿到负宽度。
        SettingsRow {
            visible: page.pairAddress !== ""
            showDivider: true
            iconName: "s_link"
            title: I18n.t("配对此设备")
            value: page.pairAddress
        }

        Item {
            id: pairFieldRow
            visible: page.pairAddress !== ""
            width: parent.width
            height: visible ? pairCodeField.implicitHeight + Theme.gap : 0
            CarField {
                id: pairCodeField
                objectName: "edgePairCodeInline"
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: Theme.gap
                anchors.rightMargin: Theme.gap
                anchors.verticalCenter: parent.verticalCenter
                placeholderText: I18n.t("6 位配对码")
                inputMethodHints: Qt.ImhDigitsOnly
                maximumLength: 6
                // Pi 没有物理键盘：点输入框必须唤出屏上键盘，否则配对码根本输不进去。
                onKeyboardRequested: page.keyboardRequested()
                onTextChanged: page.pairCode = text
                // 输入框内容跟随页面级状态：取消 / 换一条边重新配对时框一起清空，
                // 切走分段再回来重建输入框时也能把已输入的码恢复出来。
                // 用 Binding 而不是属性绑定，用户输入不会把这条同步断掉。
                Binding on text {
                    value: page.pairCode
                    restoreMode: Binding.RestoreNone
                }
            }
        }

        Item {
            id: pairButtonRow
            visible: page.pairAddress !== ""
            width: parent.width
            height: visible ? Theme.hit + Theme.gap : 0
            Row {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: Theme.gap
                anchors.rightMargin: Theme.gap
                anchors.verticalCenter: parent.verticalCenter
                spacing: Theme.gap / 2
                CarButton {
                    objectName: "edgePairSubmitInline"
                    iconName: "s_check_circle"
                    compact: true
                    text: page.pairing ? I18n.t("正在配对…") : I18n.t("提交配对码")
                    accent: true
                    enabled: page.pairCode.length === 6 && !page.pairing
                    onClicked: page.submitPairCode()
                }
                SettingsRowAction {
                    objectName: "edgePairCancel"
                    iconName: "s_close"
                    label: I18n.t("取消")
                    onClicked: page.cancelPairing()
                }
            }
        }

        // 配对状态：状态进 value（失败走 danger），不再塞成标题下的灰小字。
        SettingsRow {
            visible: page.pairStatus !== ""
            showDivider: true
            title: I18n.t("配对状态")
            value: page.pairStatus
            valueColor: page.pairFailed ? Theme.danger : Theme.foreground
        }
    }

    // 配对链路的三种异常只在这里说一句，不铺进行里。
    SettingsHint {
        Layout.fillWidth: true
        visible: page.pairLocked
        iconName: "s_warning"
        warning: true
        text: page.pairLockedText
    }
    SettingsHint {
        Layout.fillWidth: true
        visible: edgeDiscovery.rejected > 0
        iconName: "s_warning"
        warning: true
        text: I18n.t("已拒绝 %1 个可疑广播").arg(edgeDiscovery.rejected)
    }
    SettingsHint {
        Layout.fillWidth: true
        visible: edgeDiscovery.lastError.length > 0
        iconName: "s_warning"
        warning: true
        text: I18n.t("mDNS 不可用：%1").arg(edgeDiscovery.lastError)
    }

    // ------------------------------------------------------------ 分组 2：连通性
    // 只读：全部来自 networkGate 的运行期镜像，没有任何控件。
    SettingsSection {
        Layout.fillWidth: true
        title: I18n.t("连通性")
        iconName: "s_wifi"

        SettingsRow {
            // 图标集里没有 s_signal_high/s_signal_zero，原来两个分支都会渲染成
            // 占位方块。改成地球常显，可达/不可达只改 valueColor。
            // 注意：Lucide 目录里地球叫 s_language，s_public 并不存在——
            // 写成 s_public 会命中 known=false 回退成 extension（拼图），
            // 表现就是「互联网前面那个图标被吃了」。
            iconName: "s_language"
            title: I18n.t("互联网")
            value: page.gateValue("internetReachable", false)
                   ? I18n.t("可达") : I18n.t("不可达")
            valueColor: page.gateValue("internetReachable", false)
                        ? Theme.foreground : Theme.warning
        }
        SettingsRow {
            showDivider: true
            iconName: "s_lan"
            title: I18n.t("接口")
            value: page.gateValue("interfaceReady", false)
                   ? I18n.t("已就绪") : I18n.t("未就绪")
            valueColor: page.gateValue("interfaceReady", false)
                        ? Theme.foreground : Theme.warning
        }
        SettingsRow {
            showDivider: true
            iconName: "s_link"
            title: I18n.t("模块链路")
            value: page.gateValue("moduleLinkReady", false)
                   ? I18n.t("已就绪") : I18n.t("未就绪")
            valueColor: page.gateValue("moduleLinkReady", false)
                        ? Theme.foreground : Theme.warning
        }
        SettingsRow {
            showDivider: true
            iconName: "s_timer"
            title: I18n.t("在途请求")
            value: String(page.gateValue("inFlight", 0))
        }
        // reason 是「联网被拒原因」的唯一证据：拒绝时由 NetworkGate::allow()
        // 写入，这里原样展示，不翻译不加工；空串表示最近没有拒绝。
        // 原实现塞在 description 里（灰小字），按规范 §二改成状态值。
        SettingsRow {
            showDivider: true
            iconName: "s_warning"
            title: I18n.t("最近被拒")
            value: page.gateValue("reason", "") !== ""
                   ? page.gateValue("reason", "") : I18n.t("无")
            valueColor: page.gateValue("reason", "") !== ""
                        ? Theme.danger : Theme.foreground
        }
    }
}
