import QtQuick

// 应用页（天气 / 时间这类「看板」）的通栏分区。
//
// 刻意**不**复用 SettingsSection：设置页是「表单」，每块内容需要圆角卡片把行包住、
// 靠行分隔线区分条目；而看板页要的是面积——卡片底板 = 16 圆角 + 32 内边距 + 16 外边距，
// 一屏四块就是几百 px 的装饰。这里只有：
//   · 左对齐的小标题（默认留空 = 无标题）
//   · 内容直接铺在页面背景上，8px 间距
//   · 需要分隔时由调用方自己画一条 1px 线（见 AppRule）
//
// 所以两套组件并存是**有意的**：设置页继续用卡片，看板页用通栏，
// 不要把它们合并成一套——合并的那天就是两边都不合适的那天。
Item {
    id: section

    property string title: ""
    // 内容之间的纵向间距。看板默认 8（Theme.gap/2），需要更紧凑时传 4。
    property real contentSpacing: Theme.gap / 2
    default property alias content: body.data

    readonly property real headerHeight:
        section.title === "" ? 0 : titleText.implicitHeight + Theme.gap / 4
    // 内容铺满可用宽度：调用方给 width，这里只声明高度。
    implicitHeight: headerHeight + body.implicitHeight
    implicitWidth: body.implicitWidth

    CarText {
        id: titleText
        visible: section.title !== ""
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        text: section.title
        fontPixelSize: Theme.fontGroup
        color: Theme.onSurfaceVariant
        elide: Text.ElideRight
        maximumLineCount: 1
    }

    Column {
        id: body
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.topMargin: section.headerHeight
        spacing: section.contentSpacing
    }
}
