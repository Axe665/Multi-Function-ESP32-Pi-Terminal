import QtQuick

// 一整行铺开的胶囊选项：放不下自动换行，不挤进 SettingsRow 的右侧槽
// （槽按规范最多占半行，高缩放下会压到标题）。
Item {
    id:choiceRow
    default property alias content: flow.data
    width: parent ? parent.width : 0
    height: flow.implicitHeight + Theme.gap
    Flow {
        id:flow
        x:Theme.gap
        y:Theme.gap / 2
        width:Math.max(0, choiceRow.width - Theme.gap * 2)
        spacing:Theme.gap / 2
    }
}
