import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「我的设备」：当前账户下已绑定的模块（_feat-device-binding/设计.md §4.5）。
//
// 绑定带来两件事，这一页都要能操作：
//   - 归属：谁绑的、别人要经首位绑定者（或管理员）批准；
//   - 自动连接：登录后是否主动恢复该设备（bound_devices.auto_connect）。
// 解绑同时释放全局归属且不可撤销（对方要重新申请），所以走二次确认。
Item {
    id: root
    objectName: "deviceBindingsView"
    // 内容组件复用在二级页里时由外层标题栏提供标题。
    property bool showTitle: true
    signal keyboardRequested()

    readonly property var devices: deviceBindingUi.boundDevices
    readonly property int count: devices ? devices.length : 0
    property string pendingUnbind: ""

    implicitHeight: body.implicitHeight

    function relativeTime(ms) {
        if (!ms || ms <= 0) return I18n.t("从未")
        const diff = Math.max(0, Date.now() - ms)
        if (diff < 60 * 1000) return I18n.t("刚刚")
        if (diff < 3600 * 1000) return Math.floor(diff / 60000) + I18n.t(" 分钟前")
        if (diff < 24 * 3600 * 1000) return Math.floor(diff / 3600000) + I18n.t(" 小时前")
        return Math.floor(diff / (24 * 3600 * 1000)) + I18n.t(" 天前")
    }

    ColumnLayout {
        id: body
        width: parent.width
        spacing: Theme.gap

        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.gap / 2
            CarText {
                Layout.fillWidth: true
                heading: true
                text: I18n.t("我的设备")
                visible: root.showTitle
            }
            CarButton {
                objectName: "deviceBindingsRefresh"
                text: I18n.t("刷新")
                onClicked: deviceBindingUi.refresh()
            }
        }

        CarText {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            subdued: true
            fontPixelSize: Theme.fontCaption
            text: I18n.t("绑定后，该模块插上时会自动连接到你的账户；其他用户需要使用时可向首位绑定者申请。")
        }

        // 操作结果：绑定/解绑/开关都写同一处，成功与失败共用一行，避免各自弹窗。
        Rectangle {
            Layout.fillWidth: true
            visible: deviceBindingUi.lastActionMessage.length > 0
            implicitHeight: actionRow.implicitHeight + Theme.gap
            radius: Theme.shapeMedium
            color: Theme.surfaceContainer
            border.width: 1
            border.color: deviceBindingUi.lastActionError.length > 0 ? Theme.danger
                                                                     : Theme.outlineVariant
            RowLayout {
                id: actionRow
                anchors.fill: parent
                anchors.margins: Theme.gap / 2
                spacing: Theme.gap / 2
                MaterialIcon {
                    Layout.preferredWidth: Theme.icon
                    Layout.preferredHeight: Theme.icon
                    name: deviceBindingUi.lastActionError.length > 0 ? "info" : "check"
                    light: true
                }
                CarText {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    fontPixelSize: Theme.fontLabel
                    text: deviceBindingUi.lastActionMessage
                }
            }
        }

        // 空态：说明"为什么这里是空的"和"怎么弄一台进来"，而不是留白。
        Rectangle {
            Layout.fillWidth: true
            visible: root.count === 0
            implicitHeight: emptyColumn.implicitHeight + Theme.gap * 2
            radius: Theme.shapeLarge
            color: Theme.surfaceContainer
            border.width: 1
            border.color: Theme.outlineVariant
            ColumnLayout {
                id: emptyColumn
                anchors.fill: parent
                anchors.margins: Theme.gap
                spacing: Theme.gap / 2
                RowLayout {
                    spacing: Theme.gap / 2
                    Rectangle {
                        Layout.preferredWidth: 44 * Theme.scaleFactor
                        Layout.preferredHeight: width
                        radius: width / 2
                        color: Theme.disabledSurface
                        border.color: Theme.outlineVariant
                        MaterialIcon {
                            anchors.centerIn: parent
                            width: 22 * Theme.scaleFactor
                            height: width
                            name: "extension"
                            light: true
                        }
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        CarText {
                            Layout.fillWidth: true
                            fontPixelSize: Theme.fontStrong
                            text: I18n.t("还没有绑定任何模块")
                        }
                        CarText {
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            subdued: true
                            fontPixelSize: Theme.fontCaption
                            text: I18n.t("插入模块后，在首次使用的信任确认框里点「信任」，就会绑定到当前账户。")
                        }
                        // 没有桥板硬件时的自测入口：--demo 才出现，生产不可见。
                        CarButton {
                            iconName: "add"
                            compact: true
                            objectName: "deviceBindingsInsertDemo"
                            visible: typeof desktopDebug !== "undefined" && desktopDebug
                            text: I18n.t("插入演示设备")
                            onClicked: deviceBindingUi.insertDemoDevice()
                        }
                    }
                }
            }
        }

        Repeater {
            model: root.devices
            delegate: Rectangle {
                id: deviceRow
                required property var modelData
                required property int index
                Layout.fillWidth: true
                implicitHeight: rowLayout.implicitHeight + Theme.gap
                radius: Theme.shapeLarge
                color: Theme.surfaceContainer
                border.width: 1
                border.color: Theme.outlineVariant

                RowLayout {
                    id: rowLayout
                    anchors.fill: parent
                    anchors.leftMargin: Theme.gap
                    anchors.rightMargin: Theme.gap / 2
                    anchors.topMargin: Theme.gap / 2
                    anchors.bottomMargin: Theme.gap / 2
                    spacing: Theme.gap / 2

                    Rectangle {
                        Layout.preferredWidth: 44 * Theme.scaleFactor
                        Layout.preferredHeight: width
                        radius: width / 2
                        color: Theme.primaryContainer
                        border.color: deviceRow.modelData.recent ? Theme.accent
                                                                 : Theme.outlineVariant
                        border.width: 1
                        MaterialIcon {
                            anchors.centerIn: parent
                            width: 22 * Theme.scaleFactor
                            height: width
                            name: "extension"
                            light: true
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        CarText {
                            Layout.fillWidth: true
                            fontPixelSize: Theme.fontStrong
                            maximumLineCount: 1
                            elide: Text.ElideRight
                            text: deviceRow.modelData.displayName
                        }
                        CarText {
                            Layout.fillWidth: true
                            fontPixelSize: Theme.fontCaption
                            color: Theme.outline
                            maximumLineCount: 1
                            elide: Text.ElideRight
                            text: I18n.t("型号 %1").arg(deviceRow.modelData.moduleId)
                                  + (String(deviceRow.modelData.moduleInstance).length > 0
                                     ? " · " + deviceRow.modelData.moduleInstance : "")
                                  + " · " + (deviceRow.modelData.recent
                                             ? I18n.t("最近在位")
                                             : root.relativeTime(deviceRow.modelData.lastSeenMs))
                        }
                    }

                    ColumnLayout {
                        Layout.preferredWidth: 96 * Theme.scaleFactor
                        spacing: 0
                        CarText {
                            Layout.alignment: Qt.AlignHCenter
                            text: I18n.t("自动连接")
                            fontPixelSize: Theme.fontCaption
                            color: Theme.outline
                        }
                        Switch {
                            objectName: "deviceAutoConnect_" + deviceRow.modelData.deviceUid
                            Layout.alignment: Qt.AlignHCenter
                            implicitHeight: Theme.hit * 0.7
                            checked: deviceRow.modelData.autoConnect
                            onToggled: deviceBindingUi.setDeviceAutoConnect(
                                           deviceRow.modelData.deviceUid, checked)
                        }
                    }

                    IconButton {
                        objectName: "deviceUnbind_" + deviceRow.modelData.deviceUid
                        iconName: "link_off"
                        label: I18n.t("解除绑定")
                        onClicked: {
                            root.pendingUnbind = deviceRow.modelData.deviceUid
                            unbindConfirm.open()
                        }
                    }
                }
            }
        }
    }

    // ---- 解绑二次确认 ----
    //
    // 用 Dialog + Flickable 包 ColumnLayout，和 Main.qml 的 powerConfirm 同一套写法。
    // 直接把高度写成 contentItem.implicitHeight 会让 Popup 的 height 与内容互相
    // 依赖（Qt 报 "Binding loop detected for property height"），包一层 Flickable
    // 就断开这条链：Flickable 高度由外层给定，内容高度只用于滚动。
    Dialog {
        id: unbindConfirm
        objectName: "deviceUnbindConfirm"
        parent: Overlay.overlay
        anchors.centerIn: Overlay.overlay
        modal: true
        closePolicy: Popup.NoAutoClose
        padding: Theme.gap
        width: Math.min(560 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        height: Math.min(unbindColumn.implicitHeight + topPadding + bottomPadding,
                         (parent ? parent.height : 600) - Theme.gap * 4)
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: Theme.danger
            border.width: 2
        }
        contentItem: Flickable {
            clip: true
            contentWidth: width
            contentHeight: unbindColumn.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            ColumnLayout {
                id: unbindColumn
                width: parent.width
                spacing: Theme.gap / 2
                CarText {
                    objectName: "deviceUnbindConfirmTitle"
                    Layout.fillWidth: true
                    heading: true
                    text: I18n.t("解除绑定？")
                }
                CarText {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: I18n.t("解除后该模块不再自动连接到你的账户；如果你在它上面有待审批的申请，那些申请会一并作废。")
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.gap / 2
                    Item { Layout.fillWidth: true }
                    CarButton {
                        objectName: "deviceUnbindCancel"
                        text: I18n.t("取消")
                        onClicked: unbindConfirm.close()
                    }
                    CarButton {
                        objectName: "deviceUnbindConfirmButton"
                        text: I18n.t("解除绑定")
                        accent: true
                        onClicked: {
                            const uid = root.pendingUnbind
                            unbindConfirm.close()
                            if (uid) deviceBindingUi.unbindDevice(uid)
                        }
                    }
                }
            }
        }
        onClosed: root.pendingUnbind = ""
    }
}
