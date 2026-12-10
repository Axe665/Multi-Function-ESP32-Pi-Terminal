import QtQuick
import QtQuick.Layouts

// 低敏用户选择：只显示显示名与头像，不显示任何健康数据。
// 选人之后必须再输 PIN，刷卡也不能跳过 PIN。
// 版式：一行一个 tonal 胶囊行（48dp 起热区），放在登录卡片里。
Item {
    // true：行内容左对齐；false：整行内容居中（ChromeOS 账户选择）。
    property bool alignLeft: false
    id: picker
    // [{userId, displayName, admin, avatarSource}] —— 不含 salt/verifier/DB key
    property var users: []
    property string selectedUserId: ""
    property string message: ""

    signal userChosen(string userId)
    signal refreshRequested()

    implicitHeight: column.implicitHeight

    ColumnLayout {
        id: column
        width: parent.width
        spacing: Theme.space2

        CarText {
            Layout.fillWidth: true
            text: picker.message
            visible: picker.message.length > 0
            color: Theme.warning
            fontPixelSize: Theme.fontLabel
            wrapMode: Text.WordWrap
            horizontalAlignment: Text.AlignHCenter
        }

        Flickable {
            id: listFlick
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(listColumn.implicitHeight, 280 * Theme.scaleFactor)
            visible: picker.users.length > 0
            contentWidth: width
            contentHeight: listColumn.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            flickableDirection: Flickable.VerticalFlick

            Column {
                id: listColumn
                width: listFlick.width
                spacing: Theme.space1

                Repeater {
                    model: picker.users
                    delegate: Rectangle {
                        id: row
                        required property var modelData
                        width: listColumn.width
                        height: Math.max(Theme.hit, 56 * Theme.scaleFactor)
                        radius: Theme.shapeMedium
                        // 常态不给底色：整列铺 tonal 底会变成一排亮块，与
                        // 「深色海面 + 半透明玻璃」的语言冲突（设计系统 §1）。
                        // 可点性只靠按下反馈（按下才淡底），不加任何装饰图标；
                        // 选中态由调用方用 selectedUserId 传入，走「左侧强调竖线」
                        // 而不是大底。
                        color: rowMouse.pressed ? Theme.pressed : "transparent"
                        // 选中态：左侧一道强调色竖线（无底色）。
                        Rectangle {
                            visible: picker.selectedUserId !== ""
                                     && row.modelData.userId === picker.selectedUserId
                            anchors.left: parent.left
                            anchors.verticalCenter: parent.verticalCenter
                            width: 3
                            height: parent.height * 0.55
                            radius: 1.5
                            color: Theme.accent
                        }
                        activeFocusOnTab: true
                        Accessible.role: Accessible.Button
                        Accessible.name: modelData.displayName
                        Accessible.onPressAction: picker.userChosen(modelData.userId)
                        Keys.onReturnPressed: picker.userChosen(modelData.userId)

                        RowLayout {
                            id: rowContent
                            anchors.verticalCenter: parent.verticalCenter
                            x: picker.alignLeft ? Theme.space3
                                                : Math.max(Theme.space3, (parent.width - width) / 2)
                            width: Math.min(implicitWidth, parent.width - Theme.space3 * 2)
                            spacing: Theme.space3

                            Avatar {
                                Layout.preferredWidth: Math.max(Theme.hit, 48 * Theme.scaleFactor)
                                Layout.preferredHeight: Math.max(Theme.hit, 48 * Theme.scaleFactor)
                                size: Math.max(Theme.hit, 48 * Theme.scaleFactor)
                                source: modelData.avatarSource || ""
                                displayName: modelData.displayName
                            }

                            CarText {
                                Layout.fillWidth: true
                                text: modelData.displayName
                                color: Theme.foreground
                                fontPixelSize: Theme.fontState
                                elide: Text.ElideRight
                            }
                        }

                        MouseArea {
                            id: rowMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: picker.userChosen(row.modelData.userId)
                        }
                    }
                }
            }
        }

        CarText {
            Layout.fillWidth: true
            visible: picker.users.length === 0
            text: I18n.t("没有可选用户")
            color: Theme.onSurfaceVariant
            fontPixelSize: Theme.fontLabel
            horizontalAlignment: Text.AlignHCenter
        }

        CarText {
            Layout.fillWidth: true
            visible: picker.users.length === 0
            text: I18n.t("没有用户，请先在终端执行 --init-admin 创建管理员")
            color: Theme.onSurfaceVariant
            fontPixelSize: Theme.fontLabel
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
        }

        // 没有用户时唯一可做的事：重新读取名单（次操作）。
        M3Button {
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredHeight: Theme.hit
            visible: picker.users.length === 0
            variant: "outlined"
            iconName: "refresh"
            text: I18n.t("刷新")
            onClicked: picker.refreshRequested()
        }
    }
}
