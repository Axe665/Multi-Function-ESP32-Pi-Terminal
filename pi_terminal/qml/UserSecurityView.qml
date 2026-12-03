import QtQuick
import QtQuick.Controls

// 「用户与权限」分类的宿主。
//
// 2026-12 重做：原来是「五张分类卡片 → 右侧滑入的二级页」的两级导航
// （UserSecurityHome + RightSlidePage），现在内容本身就是右栏里的四个分段，
// 宿主只负责滚动容器与信号转发，不再有卡片主页那一跳。
//
// 对外接口（active / embedded / uiScale / section / goBack /
// keyboardRequested / keyboardDismissed / accountDeleted）保持原样，
// Main.qml 的接线与返回逻辑都不用改。
Item {
    id: view
    objectName: "userSecurityView"

    property bool active: false
    // 嵌在设置详情页里：返回交给宿主，本页自带返回键已随旧外壳一起去掉。
    property bool embedded: true
    property real uiScale: 1
    // 兼容 Main 的 goBack() 判定；新结构没有内层可退，恒为 -1。
    property int section: -1

    signal keyboardRequested()
    signal keyboardDismissed()
    signal closeRequested()
    // 账户删掉了：往上抛给 Main，由它拉起等待层（至少 4 秒）再切下一个界面。
    signal accountDeleted(bool lastAdmin)

    // 没有内层页面可退：返回键直接交给宿主关掉整个分类页。
    function goBack() { return false }

    Flickable {
        anchors.fill: parent
        contentWidth: width
        contentHeight: pageContent.implicitHeight + Theme.margin * 2
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        UserSecurityPage {
            id: pageContent
            x: Theme.margin
            y: Theme.margin
            width: Math.max(240, view.width - Theme.margin * 2)
            // section >= 0 走分段形态，从「账户」开始。
            section: 0
            embedded: view.embedded
            onKeyboardRequested: view.keyboardRequested()
            onKeyboardDismissed: view.keyboardDismissed()
            onCloseRequested: view.closeRequested()
            onAccountDeleted: function(lastAdmin) { view.accountDeleted(lastAdmin) }
        }
    }
}
