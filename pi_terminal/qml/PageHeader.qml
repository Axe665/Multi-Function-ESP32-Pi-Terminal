import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// M3 顶部应用栏：返回 + 标题/副标题 + 行内动作。
// 高度按 64dp 设计，1024×600（0.75）下渲染 48px，正好等于最小热区。
Item {
    id:root
    property string title: ""
    property string subtitle: ""
    property bool showBack: false
    property bool dense: false
    signal backClicked()
    default property alias actions: actionsRow.data
    implicitHeight: dense ? Theme.hit : Math.max(Theme.hit, 64 * Theme.scaleFactor)

    IconButton {
        id:back
        visible: root.showBack
        anchors.left: parent.left
        anchors.verticalCenter: parent.verticalCenter
        iconName: "arrow_back"
        label: I18n.t("返回")
        onClicked: root.backClicked()
    }
    Column {
        anchors.left: root.showBack ? back.right : parent.left
        anchors.leftMargin: root.showBack ? Theme.space2 : 0
        anchors.right: actionsRow.left
        anchors.rightMargin: Theme.space2
        anchors.verticalCenter: parent.verticalCenter
        spacing: 2
        Label {
            width: parent.width
            text: root.title
            color: Theme.surfaceInk
            font.pointSize: Theme.title
            font.weight: Font.DemiBold
            elide: Text.ElideRight
        }
        Label {
            width: parent.width
            visible: text.length > 0
            text: root.subtitle
            color: Theme.onSurfaceVariant
            font.pixelSize: Theme.fontDesc
            elide: Text.ElideRight
        }
    }
    Row {
        id:actionsRow
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        spacing: Theme.space1
    }
}
