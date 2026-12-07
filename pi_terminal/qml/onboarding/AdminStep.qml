import QtQuick
import QtQuick.Layouts

// 第 2 步：管理员显示名 + 6 位 PIN（两次输入）。
// PIN 复用 PinPad；两次不一致时留在本页，错误显示在键盘上方。
// 版式：宽屏「左字段 + 右键盘」，窄屏键盘落到字段下方（同一套控件，不复制）。
Item {
    id: step
    property var wizard
    property string primaryLabel: I18n.t("下一步")
    property bool primaryEnabled: step.pinConfirmed && nameField.text.trim().length >= 2
    property bool canGoBack: true
    // 内容宽度小于这个值时键盘换行，否则两栏会把名字框挤到不可用。
    readonly property bool narrow: step.width < 520

    property int phase: 0          // 0 = 设 PIN，1 = 再输一次
    property string pinFirst: ""
    property bool pinConfirmed: false

    signal primaryAction()
    onPrimaryAction: {
        if (!step.pinConfirmed) return
        const name = nameField.text.trim()
        if (name.length < 2 || name.length > 24) return
        wizard.displayName = name
        wizard.pin = step.pinFirst
        wizard.goTo(2)
    }

    // GridLayout 负责换行：columns 1/2 之间切换，子项与 PinPad 都是同一份实例。
    GridLayout {
        width: parent.width
        columns: step.narrow ? 1 : 2
        columnSpacing: Theme.gap * 1.5
        rowSpacing: Theme.gap

        Column {
            Layout.fillWidth: true
            spacing: Theme.gap

            CarText {
                width: parent.width
                text: I18n.t("设置管理员")
                heading: true
                color: Theme.foreground
                wrapMode: Text.WordWrap
            }
            CarText {
                width: parent.width
                text: I18n.t("管理员可以添加用户、修改联网权限。")
                subdued: true
                wrapMode: Text.WordWrap
            }

            CarField {
                id: nameField
                width: parent.width
                text: I18n.t("管理员")
                maximumLength: 24
                placeholderText: I18n.t("显示名")
                onActiveFocusChanged: if (activeFocus) wizard.showKeyboard(true, false)
            }

            CarText {
                width: parent.width
                text: step.phase === 0 ? I18n.t("在右侧设置 6 位数字 PIN")
                                        : I18n.t("再输一次 PIN 确认")
                color: Theme.primary
                fontPixelSize: Theme.fontLabel
                wrapMode: Text.WordWrap
            }
            CarText {
                width: parent.width
                visible: nameField.text.trim().length < 2
                text: I18n.t("名字至少需要 2 个字符")
                color: Theme.error
                fontPixelSize: Theme.fontLabel
                wrapMode: Text.WordWrap
            }
        }

        PinPad {
            id: pinPad
            // 跟上界面缩放：宽屏两栏、窄屏换行后都保证 48 以上的触屏热区。
            Layout.preferredWidth: pinPad.keySize * 3 + Theme.gap
            Layout.alignment: step.narrow ? Qt.AlignHCenter : Qt.AlignVCenter
            keySize: Math.max(Theme.hit, 68 * Theme.scaleFactor)
            showCancel: false
            placeholderText: step.phase === 0 ? I18n.t("输入 6 位数字") : I18n.t("再输一次")
            busyText: I18n.t("正在创建…")
            onSubmitted: function(pin) {
                if (step.phase === 0) {
                    step.pinFirst = pin
                    step.phase = 1
                    pinPad.message = ""
                    pinPad.messageIsError = false
                } else if (pin !== step.pinFirst) {
                    pinPad.message = I18n.t("两次输入不一致，请重新输入")
                    pinPad.messageIsError = true
                } else {
                    pinPad.message = ""
                    pinPad.messageIsError = false
                    step.pinConfirmed = true
                    step.primaryAction()
                }
            }
        }
    }
}
