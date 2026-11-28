import QtQuick
import QtQuick.Layouts

// HyperVisor user-side 建议展示。只读 HypervisorClient 的投影，
// 不接触数据库/用户 ID；刷新时由客户端从当前用户库取最近记录。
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
        if (!available) return I18n.t("HyperVisor 未配置")
        switch (hypervisorClient.status) {
        case "ready": return I18n.t("HyperVisor 已连接")
        case "starting": return I18n.t("正在启动 HyperVisor")
        case "connecting": return I18n.t("正在连接 HyperVisor")
        case "waiting_login": return I18n.t("登录后可用")
        case "refreshing": return I18n.t("正在计算建议")
        case "no_advice": return I18n.t("当前没有规则建议")
        case "unavailable": return I18n.t("HyperVisor 不可用")
        case "not_ready": return I18n.t("HyperVisor 尚未就绪")
        case "error": return I18n.t("HyperVisor 出错")
        case "disconnected": return I18n.t("HyperVisor 连接已断开")
        default: return I18n.t("HyperVisor 已停止")
        }
    }

    ColumnLayout {
        id: column
        width: parent.width
        spacing: Theme.gap / 2

        RowLayout {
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
                fontPixelSize: Theme.fontStrong
                color: Theme.foreground
            }
            CarText {
                text: view.statusText()
                color: Theme.outline
                fontPixelSize: Theme.fontCaption
            }
        }

        CarText {
            Layout.fillWidth: true
            text: I18n.t("由本机 HyperVisor 根据最近 24 小时记录计算；仅供参考，不构成诊断。")
            color: Theme.outline
            fontPixelSize: Theme.fontCaption
            wrapMode: Text.Wrap
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.gap / 2
            CarField {
                id: moduleField
                Layout.fillWidth: true
                text: "83"
                inputMethodHints: Qt.ImhFormattedNumbersOnly
                placeholderText: I18n.t("模块 ID")
            }
            CarButton {
                Layout.preferredWidth: 180 * Theme.scaleFactor
                Layout.preferredHeight: Theme.hit
                text: I18n.t("刷新建议")
                enabled: view.available && view.connected && !view.busy
                onClicked: {
                    const id = parseInt(moduleField.text, 10)
                    hypervisorClient.refresh(isNaN(id) ? 83 : id)
                }
            }
        }

        CarText {
            Layout.fillWidth: true
            visible: view.lastError !== ""
            text: view.lastError
            color: Theme.danger
            fontPixelSize: Theme.fontCaption
            wrapMode: Text.Wrap
        }

        CarText {
            Layout.fillWidth: true
            visible: view.busy
            text: I18n.t("正在读取记录并计算建议…")
            color: Theme.outline
            fontPixelSize: Theme.fontCaption
        }

        Repeater {
            model: view.items
            delegate: Rectangle {
                required property var modelData
                Layout.fillWidth: true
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
                            text: modelData.risk === "alert" ? I18n.t("需要关注")
                                : (modelData.risk === "watch" ? I18n.t("留意") : I18n.t("信息"))
                            color: modelData.risk === "alert" ? Theme.danger
                                 : (modelData.risk === "watch" ? Theme.warning : Theme.accent)
                            fontPixelSize: Theme.fontLabel
                        }
                        CarText {
                            text: Math.round((modelData.confidence || 0) * 100) + "%"
                            color: Theme.outline
                            fontPixelSize: Theme.fontCaption
                        }
                    }
                    CarText {
                        Layout.fillWidth: true
                        text: modelData.text || ""
                        color: Theme.foreground
                        fontPixelSize: Theme.body
                        wrapMode: Text.Wrap
                    }
                    CarText {
                        Layout.fillWidth: true
                        text: modelData.metric || ""
                        color: Theme.outline
                        fontPixelSize: Theme.fontCaption
                        elide: Text.ElideRight
                    }
                }
            }
        }

        CarText {
            Layout.fillWidth: true
            visible: view.available && !view.busy && view.items.length === 0
            text: I18n.t("还没有建议。点击“刷新建议”读取当前用户的最近记录。")
            color: Theme.outline
            fontPixelSize: Theme.fontCaption
            wrapMode: Text.Wrap
        }
    }
}
