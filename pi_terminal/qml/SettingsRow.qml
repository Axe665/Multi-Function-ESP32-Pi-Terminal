import QtQuick
import QtQuick.Layouts

// 设置行：左图标 + 标题（可选一行提示）+ 右侧状态值 + 控件槽。
//
// 三级字阶（Theme.fontGroup / body / fontState）：
//   行标题 18px、状态值 16px 主色、提示文字 14px 且只在真的必要时出现。
//   状态值一律靠右对齐，和开关/按钮排在一条线上——不再塞成标题下面的灰色小字。
//
// 这里刻意不用嵌套 RowLayout/ColumnLayout：M3 的 56/72 行高配合 fillWidth 的文本列，
// 在窄宽度下会让 polish 循环反复分配内存（实测 3 秒涨 600MB 后 bad_alloc）。
// 改用锚点 + 右侧槽限宽，文本列拿到确定的剩余宽度，elide 才能稳定生效。
Item {
    id:row
    property string title: ""
    // 提示文字：只放“改了会怎样”这类后果，一行、≤12 字；解释性长句子不要写这里。
    property string description: ""
    // 状态值：靠右显示，和右侧控件同一条竖线。
    property string value: ""
    // 值的颜色：正常用主文字色，异常/警告传 Theme.warning，危险传 Theme.danger。
    property color valueColor: Theme.foreground
    property string iconName: ""
    property bool showDivider: false
    property bool danger: false
    // 控件槽里的按钮按 32px 高排；触摸热区由控件自己扩到 48。
    readonly property real controlSize: 32
    default property alias trailing: slot.data

    // 20px 字号下：无描述 56 够用，有描述要 64 才不挤。
    readonly property real rowHeight: description !== "" ? 64 : 56
    implicitHeight: rowHeight
    width: parent ? parent.width : implicitWidth

    Rectangle {
        visible: row.showDivider
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: Theme.gap
        anchors.rightMargin: Theme.gap
        height: 1
        color: Theme.outlineVariant
        opacity: 0.6
    }

    MaterialIcon {
        id:lead
        visible: row.iconName !== ""
        anchors.left: parent.left
        anchors.leftMargin: Theme.gap
        anchors.verticalCenter: parent.verticalCenter
        width: 18
        height: width
        name: row.iconName
        tint: row.danger ? Theme.danger
                         : (row.enabled ? Theme.onSurfaceVariant : Theme.outlineVariant)
    }

    // 右侧控件槽：贴右，宽度只按「可见子项」累加。
    //
    // 这里不能用 childrenRect：行内二次确认的「确认 / 取消」是一层不可见的 Row，
    // Positioner 的包围盒仍被 childrenRect 统计，槽就宽出一个按钮的宽度，
    // 可见按钮从槽左边排，于是这一行比上下行偏左（实测偏 66px）。
    // 宽度自己算、再用显式 x 贴右，消耗的内容超过半行时向左溢出而不是压缩标题区。
    Row {
        id: slot
        readonly property real inkWidth: {
            var total = 0
            var count = 0
            for (var i = 0; i < slot.children.length; ++i) {
                var kid = slot.children[i]
                if (!kid.visible)
                    continue
                // 一行里套 Row 时，槽里那个 Row 的 width 由 Positioner 自己设成内容宽；
                // 还没排完时 width 可能是 0，用 implicitWidth 兜底。
                total += Math.max(kid.width, kid.implicitWidth)
                count++
            }
            return count > 1 ? total + slot.spacing * (count - 1) : total
        }
        x: Math.max(Theme.gap * 1.5, row.width - Theme.gap - inkWidth)
        width: inkWidth
        anchors.verticalCenter: parent.verticalCenter
        spacing: Theme.gap / 2
        opacity: row.enabled ? 1 : 0.38
    }

    // 状态值：贴在控件槽左边，和标题同一行。
    CarText {
        id:valueText
        anchors.right: slot.left
        anchors.rightMargin: slot.width > 0 ? Theme.gap : 0
        anchors.verticalCenter: parent.verticalCenter
        visible: row.value !== ""
        width: Math.min(implicitWidth, Math.max(0, row.width * 0.38))
        text: row.value
        fontPixelSize: Theme.fontState
        color: row.valueColor
        maximumLineCount: 1
        elide: Text.ElideRight
        opacity: row.enabled ? 1 : 0.38
    }

    Column {
        id:texts
        anchors.left: lead.visible ? lead.right : parent.left
        anchors.leftMargin: lead.visible ? Theme.gap : Theme.gap * 1.5
        anchors.right: valueText.visible ? valueText.left : slot.left
        anchors.rightMargin: Theme.gap
        anchors.verticalCenter: parent.verticalCenter
        spacing: 2

        CarText {
            width: parent.width
            text: row.title
            maximumLineCount: 1
            elide: Text.ElideRight
            color: row.danger ? Theme.danger : Theme.foreground
            opacity: row.enabled ? 1 : 0.38
        }
        CarText {
            width: parent.width
            visible: row.description !== ""
            text: row.description
            // 说明 17：比行标题低一档，但远高于原来的 14。
            fontPixelSize: Theme.fontDesc
            subdued: true
            maximumLineCount: 1
            elide: Text.ElideRight
            opacity: row.enabled ? 1 : 0.38
        }
    }
}
