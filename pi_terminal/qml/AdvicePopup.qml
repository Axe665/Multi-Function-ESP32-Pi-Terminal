import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 用户建议页（方案 §4.3/§4.5）：按模块分组，组按最高 risk 排，组内按时间；
// 模型/LLM 建议带来源标签与置信度；打开即标记已读。
Popup {
    id: popup
    objectName: "advicePopup"
    modal: true
    anchors.centerIn: Overlay.overlay
    width: Math.min(720 * Theme.scaleFactor, (parent ? parent.width : 720) - 48 * Theme.scaleFactor)
    height: Math.min(560 * Theme.scaleFactor, (parent ? parent.height : 560) - 48 * Theme.scaleFactor)
    padding: Theme.gap
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    // 深色主题下 Popup 默认背景是黑的；统一成项目 surface + 圆角。
    background: Rectangle {
        color: Theme.surface
        radius: Theme.shapeLarge
        border.color: Theme.outlineVariant
        border.width: 1
    }
    onOpened: {
        hypervisorClient.requestAdviceHistory()
        hypervisorClient.markAdviceRead()
    }

    property int pageSize: 20
    property int visibleCount: 20
    readonly property var groups: {
        const order = { alert: 3, watch: 2, info: 1 }
        const byModule = {}
        const rows = (hypervisorClient.advice || []).slice(0, visibleCount)
        for (let i = 0; i < rows.length; ++i) {
            const row = rows[i]
            const moduleId = row.module_id || 0
            if (hypervisorClient.adviceIgnored(moduleId, row.ruleId || "", row.risk)) continue
            if (!byModule[moduleId]) byModule[moduleId] = { moduleId: moduleId, rows: [], top: 0 }
            byModule[moduleId].rows.push(row)
            byModule[moduleId].top = Math.max(byModule[moduleId].top, order[row.risk] || 0)
        }
        const list = []
        for (const key in byModule) {
            const group = byModule[key]
            group.rows.sort(function(a, b) { return (b.generated_at || 0) - (a.generated_at || 0) })
            list.push(group)
        }
        list.sort(function(a, b) {
            if (a.top !== b.top) return b.top - a.top
            return (b.rows[0].generated_at || 0) - (a.rows[0].generated_at || 0)
        })
        return list
    }

    contentItem: Flickable {
        id: scroll
        clip: true
        contentWidth: width
        contentHeight: scrollColumn.implicitHeight
        boundsBehavior: Flickable.StopAtBounds

        ColumnLayout {
            id: scrollColumn
            width: scroll.width
            spacing: Theme.gap / 2

        // 助手相关的全部内容（品牌、模型状态、WiFi/磁盘/静态地址、建议列表）
        // 从设置页整体搬到这里，设置页不再保留。
        PastelAssistant {
            Layout.fillWidth: true
            showOpenAll: false
            onKeyboardRequested: {
                if (typeof screenKeyboard !== "undefined") screenKeyboard.show()
            }
        }

        RowLayout {
            Layout.fillWidth: true
            CarText {
                Layout.fillWidth: true
                fontPixelSize: Theme.fontStrong
                text: I18n.t("建议")
            }
            CarButton {
                text: hypervisorClient.localInference ? I18n.t("推理中…") : I18n.t("提建议")
                enabled: !hypervisorClient.localInference && hypervisorClient.connected
                onClicked: {
                    localPopup.open()
                    systemTools.pauseBackground()
                    hypervisorClient.requestLocalAdvice()
                }
            }
            CarButton { text: I18n.t("关闭"); onClicked: popup.close() }
        }

        CarText {
            Layout.fillWidth: true
            fontPixelSize: Theme.fontCaption
            subdued: true
            text: I18n.t("来源：%1 · 按风险排序，同一模块内按时间。点「忽略」后该指标状态变化时会重新出现。")
                  .arg(hypervisorClient.adviceOrigin === "model" ? I18n.t("本地模型")
                     : hypervisorClient.adviceOrigin === "llm" ? I18n.t("本地 LLM")
                     : hypervisorClient.adviceSource === "api" ? I18n.t("云端") : I18n.t("本地规则"))
        }

        Flickable {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: width
            contentHeight: column.implicitHeight
            boundsBehavior: Flickable.StopAtBounds

            ColumnLayout {
                id: column
                width: parent.width
                spacing: Theme.gap / 2

                Repeater {
                    model: popup.groups
                    delegate: ColumnLayout {
                        required property var modelData
                        Layout.fillWidth: true
                        spacing: 4 * Theme.scaleFactor

                        CarText {
                            Layout.fillWidth: true
                            fontPixelSize: Theme.fontLabel
                            text: I18n.t("模块 %1").arg(modelData.moduleId)
                            color: Theme.pastelSoft
                        }

                        Repeater {
                            model: modelData.rows
                            delegate: Rectangle {
                                required property var modelData
                                Layout.fillWidth: true
                                implicitHeight: rowBody.implicitHeight + Theme.gap
                                radius: Theme.shapeMedium
                                color: modelData.risk === "alert" ? "#3a1a1a"
                                     : modelData.risk === "watch" ? "#3a2f1a" : Theme.surfaceContainer
                                Column {
                                    id: rowBody
                                    x: Theme.gap / 2
                                    y: Theme.gap / 2
                                    width: parent.width - Theme.gap
                                    spacing: 2 * Theme.scaleFactor
                                    CarText {
                                        width: parent.width
                                        wrapMode: Text.Wrap
                                        fontPixelSize: Theme.fontCaption
                                        text: modelData.text
                                    }
                                    RowLayout {
                                        width: parent.width
                                        spacing: Theme.gap / 2
                                        CarText {
                                            fontPixelSize: Theme.fontCaption
                                            text: (modelData.risk === "alert" ? I18n.t("高风险")
                                                 : modelData.risk === "watch" ? I18n.t("关注") : I18n.t("提示"))
                                                 + " · " + Math.round((modelData.confidence || 0) * 100) + "%"
                                            color: modelData.risk === "alert" ? Theme.warning : Theme.pastelSoft
                                        }
                                        CarText {
                                            fontPixelSize: Theme.fontCaption
                                            subdued: true
                                            text: (modelData.ruleId || "").indexOf("llm.") === 0 ? I18n.t("LLM")
                                                 : (modelData.ruleId || "").indexOf("model.") === 0 ? I18n.t("模型")
                                                 : I18n.t("规则")
                                        }
                                        Item { Layout.fillWidth: true }
                                        CarButton {
                                            text: I18n.t("忽略")
                                            onClicked: hypervisorClient.ignoreAdvice(
                                                modelData.module_id || 0, modelData.ruleId || "", modelData.risk)
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                CarText {
                    Layout.fillWidth: true
                    visible: popup.groups.length === 0
                    subdued: true
                    text: I18n.t("暂无建议。")
                }
                CarButton {
                    Layout.fillWidth: true
                    visible: (hypervisorClient.advice || []).length > popup.visibleCount
                    text: I18n.t("加载更多")
                    onClicked: popup.visibleCount += popup.pageSize
                }
            }
        }
        }
    }

    Popup {
        id: localPopup
        objectName: "adviceLocalInferencePopup"
        modal: true
        anchors.centerIn: Overlay.overlay
        width: 340 * Theme.scaleFactor
        closePolicy: Popup.NoAutoClose
        padding: Theme.gap
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            BusyIndicator {
                Layout.alignment: Qt.AlignHCenter
                running: localPopup.visible
                implicitWidth: 56 * Theme.scaleFactor
                implicitHeight: 56 * Theme.scaleFactor
            }
            CarText {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                text: I18n.t("无网络，pastel 本地推理中，请等待")
            }
            CarButton {
                Layout.fillWidth: true
                text: I18n.t("取消")
                onClicked: { localPopup.close(); systemTools.resumeBackground() }
            }
        }
    }

    Connections {
        target: hypervisorClient
        function onLocalInferenceChanged() {
            if (!hypervisorClient.localInference) {
                localPopup.close()
                systemTools.resumeBackground()
            }
        }
    }
}
