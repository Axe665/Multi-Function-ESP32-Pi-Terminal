import QtQuick
import QtQuick.Layouts
import QtQuick.Controls

// 普通页的统一骨架：顶部应用栏 + 可滚动内容 + 可选底部操作区。
// 浏览器/播放器这类自带工具栏的页面不用它。
Item {
    id:root
    property string title: ""
    property string subtitle: ""
    property bool showBack: false
    property bool scrollable: true
    property real contentSpacing: Theme.space4
    property real contentMargins: Theme.space4
    signal backClicked()
    default property alias content: column.data
    property alias headerActions: header.actions
    property alias bodyItem: flick
    property alias columnItem: column

    PageHeader {
        id:header
        width: parent.width
        title: root.title
        subtitle: root.subtitle
        showBack: root.showBack
        onBackClicked: root.backClicked()
    }
    Flickable {
        id:flick
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: header.bottom
        anchors.bottom: parent.bottom
        clip: true
        contentWidth: width
        contentHeight: column.implicitHeight + root.contentMargins * 2
        interactive: root.scrollable && contentHeight > height
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: flick.contentHeight > flick.height ? ScrollBar.AsNeeded : ScrollBar.AlwaysOff }
        ColumnLayout {
            id:column
            x: root.contentMargins
            y: root.contentMargins
            width: Math.max(0, flick.width - root.contentMargins * 2)
            spacing: root.contentSpacing
        }
    }
}
