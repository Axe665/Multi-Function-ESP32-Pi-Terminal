import QtQuick
// Layout.fillWidth 是附加属性，必须导入 Layouts，否则整行不铺满。
import QtQuick.Layouts

// 一行短提示：图标 + 不超过 10 字的句子，用来替代原来的长段解释。
// warning 为真时走警示色，用于「删了回不来」这类后果提示。
//
// 根是普通 Item 而不是 RowLayout：提示基本都直接塞进页面的 ColumnLayout 里，
// 而换行文本的「高度 → 可用宽度 → 再换行」会反推回布局，Qt 6.5 在 polish 阶段
// 来回算会报 "Layout polish loop detected"（开发者页最先中招）。
// 现在宽度完全由父项给定（Layout.fillWidth 或显式 width），根只报 implicitHeight，
// 链路是单向的：宽度 → 文本行数 → 高度，没有回头路。
Item {
    id:hint
    property string text: ""
    property string iconName: "info"
    property bool warning: false

    // 在 ColumnLayout 里仍然默认铺满整行（RowLayout 时代的默认行为，调用点不用改）。
    // 不在布局里时它只是个被父布局读取的附加属性，无副作用。
    Layout.fillWidth: true

    readonly property real glyphSize: 16 * Theme.scaleFactor
    readonly property real glyphGap: Theme.gap / 2
    // 图标和文本首行的中线对齐：16px 图标放在约 1.2 倍字高的行里要往下压一点。
    // 多行提示时图标留在第一行，不跟着整段沉到中间。
    readonly property real glyphTop: Math.max(0, (Theme.fontDesc * 1.2 - glyphSize) / 2)

    implicitHeight: row.height

    Row {
        id:row
        width: hint.width
        // Row 的 height 不会自己跟 implicitHeight，必须显式绑一次；
        // implicitHeight 只由子项高度算出，不会读 row.height，不成环。
        height: implicitHeight
        spacing: hint.glyphGap

        MaterialIcon {
            width: hint.glyphSize
            height: hint.glyphSize
            y: hint.glyphTop
            name: hint.iconName
            tint: hint.warning ? Theme.warning : Theme.onSurfaceVariant
        }
        CarText {
            id:hintText
            // 宽度由父给定：父还没定宽时退回单行自然宽，避免「宽 0 → 逐字换行 →
            // 高度爆炸」再把布局顶回去。
            width: hint.width > 0 ? Math.max(0, hint.width - hint.glyphSize - hint.glyphGap)
                                  : implicitWidth
            // 提示是说明文字，跟行内说明同档。
            fontPixelSize: Theme.fontDesc
            color: hint.warning ? Theme.warning : Theme.onSurfaceVariant
            wrapMode: Text.Wrap
            text: hint.text
        }
    }
}
