import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 热点：状态值在前、开关在后；关闭会断开已连设备，所以先就地展开一次确认。
Item {
    id: root
    // 兼容旧调用点：分栏后不再有分组头，这个属性保留但不生效。
    property bool headerVisible: false
    property bool confirmingOff: false
    property string failure: ""

    readonly property bool active: systemTools.deviceStatus.hotspotActive
    readonly property bool known: systemTools.deviceStatus.hotspotKnown
    readonly property bool busy: systemTools.hotspotBusy
    // 状态值：切换中 > 未知 > 已开启 / 已关闭。
    readonly property string statusText: root.busy ? I18n.t("切换中…")
        : !root.known ? I18n.t("状态未知")
        : root.active ? I18n.t("已开启") : I18n.t("已关闭")

    // 高度由内容决定，滚动交给设置页外壳。
    implicitHeight: contentColumn.implicitHeight

    Column {
        id: contentColumn
        width: root.width
        spacing: Theme.gap

        SettingsSection {
            width: contentColumn.width
            title: I18n.t("热点")
            iconName: "s_wifi_tethering"

            SettingsRow {
                iconName: "s_wifi_tethering"
                title: I18n.t("共享网络")
                // 开关本身就是状态，不再在左边写「已开启 / 已关闭」。

                Switch {
                    id: hotspotSwitch
                    enabled: !root.busy
                    Binding {
                        target: hotspotSwitch
                        property: "checked"
                        value: root.active
                    }
                    onClicked: {
                        root.failure = ""
                        if (root.active) root.confirmingOff = true
                        else systemTools.hotspot(true)
                    }
                }
            }

            // 关闭确认：就地展开，不弹整屏。
            SettingsRow {
                visible: root.confirmingOff
                showDivider: true
                iconName: "s_warning"
                danger: true
                title: I18n.t("会断开已连接设备")

                SettingsRowAction {
                    iconName: "s_check"
                    label: I18n.t("关闭")
                    onClicked: {
                        root.confirmingOff = false
                        systemTools.hotspot(false)
                    }
                }
                SettingsRowAction {
                    iconName: "s_close"
                    label: I18n.t("取消")
                    onClicked: root.confirmingOff = false
                }
            }
        }

        SettingsHint {
            width: contentColumn.width
            visible: root.failure !== ""
            warning: true
            text: root.failure
        }
    }
}
