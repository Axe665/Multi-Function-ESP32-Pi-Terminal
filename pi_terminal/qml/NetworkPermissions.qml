import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 设置页「联网权限」分区（§9.3）。
//
// 这里只留：总闸 + 各功能联网入口；七个分功能开关、模块授权行与三态状态
// 都在二级页（NetworkPermissionsPage.qml / NetworkPermissionsSettingsPage.qml）。
// 二级页的开关绑定 NetworkGate 的 Q_PROPERTY（browserAllowed 等），不能用
// featureEnabled()——方法调用不建立依赖，changed 之后按钮外观不刷新。
//
// 语义：
// - 总开关关闭 = 所有功能都不再发起外网请求；子开关各自的状态保留，
//   重新打开总开关即原样恢复，不需要用户再逐个打开。
// - 关总开关前有确认弹窗，说明在途影响。
// - 本地功能不受影响：本地音乐、本地视频、文件与模块的 BLE/LAN 链路照常。
Item {
    id: root
    objectName: "networkPermissionsGroup"

    // 兼容旧调用点：分栏后不再有分组头，这个属性保留但不生效。
    property bool headerVisible: false

    signal manageRequested()

    // 高度由内容决定，滚动交给设置页外壳。
    implicitHeight: contentColumn.implicitHeight

    Column {
        id: contentColumn
        width: root.width
        spacing: Theme.gap

        SettingsSection {
            width: contentColumn.width
            title: I18n.t("联网权限")
            iconName: "s_lan"

            // 总闸用 CarButton 而不是 Switch：Switch 会在 released 里先把 checked
            // 翻掉再发 clicked，确认弹窗期间界面就会显示「已关闭」而实际还没关；
            // 按钮只走 onClicked，显示与状态才不会错位。
            SettingsRow {
                title: I18n.t("联网总闸")
                value: networkGate.enabled ? I18n.t("已开启") : I18n.t("已关闭")
                valueColor: networkGate.enabled ? Theme.foreground : Theme.warning
                enabled: sessionManager.isAdmin

                CarButton {
                    objectName: "networkMasterSwitch"
                    compact: true
                    checked: networkGate.enabled
                    text: networkGate.enabled ? I18n.t("关闭") : I18n.t("打开")
                    onClicked: {
                        if (!sessionManager.isAdmin) return
                        if (networkGate.enabled) confirmOff.open()
                        else networkGate.setEnabledFromUi(true)
                    }
                }
            }

            SettingsRow {
                visible: sessionManager.isAdmin
                showDivider: true
                title: I18n.t("各功能联网")

                CarButton {
                    objectName: "openNetworkPermissions"
                    compact: true
                    iconName: "s_lan"
                    text: I18n.t("管理各功能联网")
                    onClicked: root.manageRequested()
                }
            }
        }

        SettingsHint {
            width: contentColumn.width
            visible: !sessionManager.isAdmin
            iconName: "s_lock"
            text: I18n.t("仅管理员可改")
        }
    }

    // 关闭确认：只交代在途影响，不列功能清单。
    Popup {
        id: confirmOff
        objectName: "networkOffConfirm"
        parent: Overlay.overlay
        // 键盘可见时上移，避免弹窗里的输入框被挡。
        x: parent ? (parent.width - width) / 2 : 0
        y: {
            const host = parent ? parent.Window.window : null
            const kb = host ? host.virtualKeyboard : null
            const centered = parent ? Math.max(0, (parent.height - height) / 2) : 0
            if (!host || !kb || !kb.visible) return centered
            return Math.max(0, Math.min(centered, host.height - kb.y - height - Theme.gap))
        }
        modal: true
        dim: true
        closePolicy: Popup.CloseOnEscape
        padding: Theme.gap
        width: Math.min(460 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: Theme.outline
            border.width: 1
        }
        contentItem: Loader {
            active: confirmOff.opened
            sourceComponent: Component {
                ColumnLayout {
                    spacing: Theme.gap
                    CarText {
                        Layout.fillWidth: true
                        heading: true
                        text: I18n.t("关闭联网权限？")
                    }
                    CarText {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: I18n.t("在线播放会立即停止")
                    }
                    CarText {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: I18n.t("本机文件不受影响")
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.gap / 2
                        Item { Layout.fillWidth: true }
                        CarButton {
                            objectName: "networkOffCancel"
                            text: I18n.t("取消")
                            iconName: "s_close"
                            compact: true
                            onClicked: confirmOff.close()
                        }
                        CarButton {
                            objectName: "networkOffConfirmAccept"
                            text: I18n.t("确认关闭")
                            compact: true
                            onClicked: {
                                networkGate.setEnabledFromUi(false)
                                confirmOff.close()
                            }
                        }
                        Item { Layout.fillWidth: true }
                    }
                }
            }
        }
    }
}
