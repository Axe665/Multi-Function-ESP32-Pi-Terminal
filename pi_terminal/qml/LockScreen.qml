import QtQuick
import QtQuick.Layouts

// 锁屏遮罩：隐藏敏感内容，必须重输 PIN 解锁（不得刷卡解锁）。
// 提示不含姓名、读数、精确位置（f-day1 §2）。
Rectangle {
    id: lockScreen
    color: Theme.background
    property string message: ""
    property bool messageIsError: false
    property bool busy: false

    signal pinSubmitted(string pin)
    signal logoutRequested()
    signal keyboardRequested()

    // 锁屏上的建号入口：先验管理员 PIN，再填新用户，最后给恢复码。
    LockCreateUser {
        id: createUserPanel
        onKeyboardRequested: lockScreen.keyboardRequested()
    }

    // 右上角两个按钮用 Row 排：不用 anchors 互相引用。
    // 本页由 Loader 动态加载，anchors 跨项引用会报 "lockLogout is not defined"，
    // 而且那个错误会让整块右上角不渲染。
    Row {
        anchors.top: parent.top
        anchors.right: parent.right
        anchors.margins: Theme.gap
        spacing: Theme.gap / 2

        IconButton {
            objectName: "lockCreateUser"
            iconName: "person_add"
            label: I18n.t("创建新用户")
            onClicked: createUserPanel.openAuth()
        }
        IconButton {
            objectName: "lockLogout"
            iconName: "logout"
            label: I18n.t("退出登录")
            accentColor: Theme.warning
            onClicked: lockScreen.logoutRequested()
        }
    }

    ColumnLayout {
        anchors.centerIn: parent
        width: Math.min(parent.width - Theme.margin * 2, 420 * Theme.scaleFactor)
        spacing: Theme.gap

        // 锁屏状态图标。原来是 name:"backspace" —— 那是退格键，Material 里
        // 它就是个「标签里一个叉」，摆在「已锁定」上方像图挂了（真正的用处是
        // FloatingKeyboard 的退格键）。40 比 Theme.hit(48) 小一档，视觉重心
        // 让给「已锁定」和密码框；颜色也用 onSurfaceVariant 压暗一档。
        MaterialIcon {
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: 40
            Layout.preferredHeight: 40
            name: "lock"
            tint: Theme.onSurfaceVariant
        }

        CarText {
            Layout.fillWidth: true
            text: I18n.t("已锁定")
            fontPixelSize: Theme.title
            color: Theme.foreground
            horizontalAlignment: Text.AlignHCenter
        }

        PinPad {
            Layout.fillWidth: true
            // 锁屏需要显式确认：满 6 位后点 ✓，不再把左下角留给「取消」。
            showCancel: false
            busy: lockScreen.busy
            message: lockScreen.message
            messageIsError: lockScreen.messageIsError
            onSubmitted: function(pin) { lockScreen.pinSubmitted(pin) }
            onCancelled: lockScreen.logoutRequested()
        }

        // 后台节能提示（SystemTools::backgroundPaused）：应用被系统/宿主置为
        // 后台暂停时，动画与部分后台任务已停；锁屏是最自然的提示位置。
        // visible=false 时 ColumnLayout 不占位，不影响锁屏布局。
        CarText {
            objectName: "lockBackgroundPausedHint"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            fontPixelSize: Theme.fontCaption
            subdued: true
            visible: systemTools.backgroundPaused
            text: I18n.t("后台节能中：界面动画与部分后台任务已暂停，解锁后恢复")
        }
    }
}
