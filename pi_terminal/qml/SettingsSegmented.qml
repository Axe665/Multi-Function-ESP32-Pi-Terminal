import QtQuick
import QtQuick.Layouts

// 分段内容容器：只负责「按当前段加载内容」。
// 分段按钮由 SettingsPage 的顶部固定栏统一渲染——
// 放在内容里会和滚动容器打架（点击被滚动手势吞掉），也会被顶部栏盖住。
ColumnLayout {
    id:seg
    // [{ key:"wifi", title:"WiFi", icon:"s_wifi", component:<Component> }, …]
    property var segments: []
    property int currentIndex: 0
    signal segmentActivated(int index)

    spacing: Theme.gap

    Loader {
        id:body
        Layout.fillWidth: true
        Layout.preferredHeight: item ? item.implicitHeight : 0
        sourceComponent: seg.segments.length > seg.currentIndex
                         ? seg.segments[seg.currentIndex].component : null
    }
}
