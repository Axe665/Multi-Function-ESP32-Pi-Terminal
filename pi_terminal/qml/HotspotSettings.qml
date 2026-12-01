import QtQuick
import QtQuick.Layouts

// 设置 → 网络与连接 → 热点。原先内联在 Main.qml 的分类页里，
// 分类改成两列卡片后抽成独立组件，供子页复用。
SettingsGroup {
    id: root
    objectName: "hotspotSettingsGroup"
    iconName: "wifi"
    accentColor: "#35a9ff"
    title: I18n.t("热点")
    subtitle: I18n.t("本机热点开关与状态")
    headerVisible: false

    // 供电、接口地址等原始信息在开发者面板的 INTERFACES / POWER / HOTSPOT。
    Flow {
        Layout.fillWidth: true
        spacing: Theme.gap / 2
        CarButton {
            iconName: "wifi"
            compact: true
            text: systemTools.hotspotBusy ? I18n.t("处理中") : I18n.t("开启热点")
            enabled: !systemTools.hotspotBusy
                     && (!systemTools.deviceStatus.hotspotKnown || !systemTools.deviceStatus.hotspotActive)
            onClicked: systemTools.hotspot(true)
        }
        CarButton {
            text: I18n.t("关闭热点")
            enabled: !systemTools.hotspotBusy
                     && (!systemTools.deviceStatus.hotspotKnown || systemTools.deviceStatus.hotspotActive)
            onClicked: systemTools.hotspot(false)
            compact: true
            iconName: "wifi_off"
        }
    }
    CarText { fontPixelSize: Theme.fontNote;
        Layout.fillWidth: true
        subdued: true
        text: I18n.t("热点，")
              + (!systemTools.deviceStatus.hotspotKnown ? I18n.t("状态未知")
                 : systemTools.deviceStatus.hotspotActive ? I18n.t("已开启") : I18n.t("已关闭"))
    }
}
