import QtQuick

// 设置行尾的纯图标动作。
//
// 和 IconButton 的分工：IconButton 是页面级/工具栏按钮（带 ToolTip、有焦点框）；
// 这里专门放进 SettingsRow 的右侧槽，48×48 热区，不额外占留白。
//
// 为什么不直接用 IconButton：它禁用了没有任何视觉变化，而设置里「按钮不能用」
// 必须一眼看得出来——禁用态一律画成 outlineVariant 灰图标，不做半透明。
Item {
    id: action

    property string iconName: ""
    // 只喂给无障碍与测试，不上屏。
    property string label: ""
    property bool danger: false
    property color color: Theme.onSurfaceVariant
    property real glyphSize: 22
    // 旋转角度：复用同一个箭头表示「展开 / 收起」两态。
    property real glyphRotation: 0
    // 短暂反馈（例如保存成功后图标变绿）时压过禁用灰：动作刚生效，
    // 按钮本身已经没得可点，但这一刻要让人看见「成了」。
    property bool highlight: false

    signal clicked()

    implicitWidth: Theme.hit
    implicitHeight: Theme.hit

    Rectangle {
        anchors.fill: parent
        radius: Theme.shapeFull
        color: Theme.pressed
        visible: area.pressed && action.enabled
    }
    MaterialIcon {
        anchors.centerIn: parent
        width: action.glyphSize
        height: width
        name: action.iconName
        rotation: action.glyphRotation
        tint: action.highlight ? action.color
                             : !action.enabled ? Theme.outlineVariant
                             : action.danger ? Theme.danger : action.color
    }
    MouseArea {
        id: area
        anchors.fill: parent
        enabled: action.enabled
        onClicked: action.clicked()
    }
    Accessible.role: Accessible.Button
    Accessible.name: action.label
}
