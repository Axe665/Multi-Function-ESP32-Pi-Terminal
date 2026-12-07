import QtQuick
import QtQuick.Layouts

// HyperVisor user-side 建议展示。只读 HypervisorClient 的投影，
// 不接触数据库/用户 ID；刷新时由客户端从当前用户库取最近记录。
// 用在开发者页的「健康建议」分组里：文案中文，字号只用 Theme token
// （fontGroup / fontState / fontDesc），不再有独立的一套字号。
Item {
    id: view
    signal keyboardRequested()
    implicitHeight: column.implicitHeight

    readonly property bool available: typeof hypervisorClient !== "undefined" && hypervisorClient
    readonly property bool connected: available ? hypervisorClient.connected : false
    readonly property bool busy: available ? hypervisorClient.busy : false
    readonly property string lastError: available ? hypervisorClient.lastError : ""
    readonly property var items: available ? hypervisorClient.advice : []

    Component.onCompleted: {
        if (available && connected && !busy) hypervisorClient.refresh(parseInt(moduleField.text, 10) || 83)
    }

    function statusText() {
        if (!available) return I18n.t("未配置 HyperVisor")
        switch (hypervisorClient.status) {
        case "ready": return I18n.t("已连接")
        case "starting": return I18n.t("正在启动")
        case "connecting": return I18n.t("正在连接")
        case "waiting_login": return I18n.t("登录后才能看")
        case "refreshing": return I18n.t("正在计算建议")
        case "no_advice": return I18n.t("暂无规则建议")
        case "unavailable": return I18n.t("HyperVisor 不可用")
        case "not_ready": return I18n.t("HyperVisor 未就绪")
        case "error": return I18n.t("HyperVisor 出错")
        case "disconnected": return I18n.t("连接已断开")
        default: return I18n.t("HyperVisor 已停止")
        }
    }

    Column {
        id: column
        width: parent.width
        spacing: Theme.gap / 2

        RowLayout {
            width: parent.width
            Layout.fillWidth: true
            spacing: Theme.gap / 2
            MaterialIcon {
                Layout.preferredWidth: Theme.icon
                Layout.preferredHeight: Theme.icon
                name: "monitor_heart"
                light: true
            }
            CarText {
                Layout.fillWidth: true
                text: I18n.t("健康建议")
                fontPixelSize: Theme.fontGroup
                font.weight: Font.DemiBold
                color: Theme.foreground
            }
            CarText {
                text: view.statusText()
                color: Theme.outline
                fontPixelSize: Theme.fontDesc
            }
        }

        CarText {
            width: parent.width
            Layout.fillWidth: true
            text: I18n.t("由本机 HyperVisor 依据最近 24 小时的记录计算，仅供参考，不作为诊断依据。")
            color: Theme.outline
            fontPixelSize: Theme.fontDesc
            wrapMode: Text.Wrap
        }

        RowLayout {
            width: parent.width
            Layout.fillWidth: true
            spacing: Theme.gap / 2
            CarField {
                id: moduleField
                Layout.fillWidth: true
                text: "83"
                inputMethodHints: Qt.ImhFormattedNumbersOnly
                placeholderText: I18n.t("模块编号")
            }
            CarButton {
                Layout.preferredWidth: 180 * Theme.scaleFactor
                Layout.preferredHeight: Theme.hit
                text: I18n.t("刷新")
                enabled: view.available && view.connected && !view.busy
                onClicked: {
                    const id = parseInt(moduleField.text, 10)
                    hypervisorClient.refresh(isNaN(id) ? 83 : id)
                }
            }
        }

        CarText {
            width: parent.width
            Layout.fillWidth: true
            visible: view.lastError !== ""
            text: view.lastError
            color: Theme.danger
            fontPixelSize: Theme.fontDesc
            wrapMode: Text.Wrap
        }

        CarText {
            width: parent.width
            Layout.fillWidth: true
            visible: view.busy
            text: I18n.t("正在读取记录并计算建议…")
            color: Theme.outline
            fontPixelSize: Theme.fontDesc
        }

        Repeater {
            width: parent.width
            model: view.items
            delegate: Rectangle {
                required property var modelData
                // Repeater 的 delegate 不是 ColumnLayout 的直接子项，Layout.fillWidth
                // 在这里不生效，宽度会退化成 0：卡片内部按 1px 宽度逐字换行，
                // 高度爆炸后反推外层，实测报 "Layout polish loop detected"。
                // 直接给稳定宽度（根 Item 的宽度）。
                width: view.width
                implicitHeight: adviceColumn.implicitHeight + Theme.gap * 2
                radius: Theme.shapeMedium
                color: Theme.surface
                border.width: 1
                border.color: modelData.risk === "alert" ? Theme.danger
                            : (modelData.risk === "watch" ? Theme.warning : Theme.outlineVariant)

                ColumnLayout {
                    id: adviceColumn
                    x: Theme.gap
                    y: Theme.gap
                    width: Math.max(1, parent.width - Theme.gap * 2)
                    spacing: 4
                    RowLayout {
                        Layout.fillWidth: true
                        CarText {
                            Layout.fillWidth: true
                            text: modelData.risk === "alert" ? I18n.t("需关注")
                                : (modelData.risk === "watch" ? I18n.t("留意") : I18n.t("正常"))
                            color: modelData.risk === "alert" ? Theme.danger
                                 : (modelData.risk === "watch" ? Theme.warning : Theme.accent)
                            fontPixelSize: Theme.fontState
                        }
                        CarText {
                            text: Math.round((modelData.confidence || 0) * 100) + "%"
                            color: Theme.outline
                            fontPixelSize: Theme.fontDesc
                        }
                    }
                    CarText {
                        Layout.fillWidth: true
                        text: modelData.text || ""
                        color: Theme.foreground
                        fontPixelSize: Theme.fontState
                        wrapMode: Text.Wrap
                    }
                    CarText {
                        Layout.fillWidth: true
                        text: modelData.metric || ""
                        color: Theme.outline
                        fontPixelSize: Theme.fontDesc
                        elide: Text.ElideRight
                    }
                }
            }
        }

        CarText {
            width: parent.width
            Layout.fillWidth: true
            visible: view.available && !view.busy && view.items.length === 0
            text: I18n.t("还没有建议。点「刷新」读取最近的记录。")
            color: Theme.outline
            fontPixelSize: Theme.fontDesc
            wrapMode: Text.Wrap
        }
    }
}
