import QtQuick
import QtQuick.Layouts

// 锁屏遮罩：隐藏敏感内容，必须重输 PIN 解锁（不得刷卡解锁）。
// 提示不含姓名、读数、精确位置（f-day1 §2）。
// 版式：与登录页同一套居中卡片，PIN 键热区不小于 48。
Rectangle {
    id: lockScreen
    color: Theme.background
    property string message: ""
    property bool messageIsError: false
    property bool busy: false

    readonly property bool narrow: lockScreen.width < 600
    readonly property real cardWidth: Math.max(0, Math.min(520 * Theme.scaleFactor,
        lockScreen.width - (lockScreen.narrow ? Theme.gap * 2 : Theme.margin * 2)))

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

    SurfaceCard {
        anchors.centerIn: parent
        width: lockScreen.cardWidth
        padding: lockScreen.narrow ? Theme.space4 : Theme.space5

        Column {
            width: parent.width
            spacing: Theme.space4

            RowLayout {
                spacing: Theme.space3

                MaterialIcon {
                    Layout.preferredWidth: 28 * Theme.scaleFactor
                    Layout.preferredHeight: 28 * Theme.scaleFactor
                    Layout.alignment: Qt.AlignVCenter
                    name: "s_lock"
                    tint: Theme.primary
                }
                CarText {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignVCenter
                    text: I18n.t("已锁定")
                    fontPixelSize: Theme.hero
                    color: Theme.foreground
                }
            }

            PinPad {
                id: pinPad
                width: parent.width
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
            // visible=false 时 Column 不占位，不影响锁屏布局。
            CarText {
                objectName: "lockBackgroundPausedHint"
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontLabel
                subdued: true
                visible: systemTools.backgroundPaused
                text: I18n.t("后台节能中：界面动画与部分后台任务已暂停，解锁后恢复")
            }
        }
    }
}
