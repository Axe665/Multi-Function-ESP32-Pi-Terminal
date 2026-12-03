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
        if (!available) return "HyperVisor not configured"
        switch (hypervisorClient.status) {
        case "ready": return "HyperVisor connected"
        case "starting": return "Starting HyperVisor"
        case "connecting": return "Connecting to HyperVisor"
        case "waiting_login": return "Sign in to use"
        case "refreshing": return "Computing advice"
        case "no_advice": return "No rule-based advice"
        case "unavailable": return "HyperVisor unavailable"
        case "not_ready": return "HyperVisor not ready"
        case "error": return "HyperVisor error"
        case "disconnected": return "HyperVisor disconnected"
        default: return "HyperVisor stopped"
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
                text: "Health advice"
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
            text: "Computed by the local HyperVisor from the last 24 hours. Reference only, not a diagnosis."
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
                placeholderText: "Module ID"
            }
            CarButton {
                Layout.preferredWidth: 180 * Theme.scaleFactor
                Layout.preferredHeight: Theme.hit
                text: "Refresh"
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
            text: "Reading records and computing advice…"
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
                            text: modelData.risk === "alert" ? "Needs attention"
                                : (modelData.risk === "watch" ? "Watch" : "Info")
                            color: modelData.risk === "alert" ? Theme.danger
                                 : (modelData.risk === "watch" ? Theme.warning : Theme.accent)
                            fontPixelSize: Theme.fontGroup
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
            text: "No advice yet. Hit Refresh to read the latest records."
            color: Theme.outline
            fontPixelSize: Theme.fontCaption
            wrapMode: Text.Wrap
        }
    }
}
