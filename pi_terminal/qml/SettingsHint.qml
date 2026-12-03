import QtQuick
import QtQuick.Layouts

// 一行短提示：图标 + 不超过 10 字的句子，用来替代原来的长段解释。
// warning 为真时走警示色，用于「删了回不来」这类后果提示。
RowLayout {
    id:hint
    property string text: ""
    property string iconName: "info"
    property bool warning: false

    Layout.fillWidth: true
    spacing: Theme.gap / 2

    MaterialIcon {
        Layout.preferredWidth: 16 * Theme.scaleFactor
        Layout.preferredHeight: 16 * Theme.scaleFactor
        name: hint.iconName
        tint: hint.warning ? Theme.warning : Theme.onSurfaceVariant
    }
    CarText {
        Layout.fillWidth: true
        // 提示是说明文字，跟行内说明同档。
        fontPixelSize: Theme.fontDesc
        color: hint.warning ? Theme.warning : Theme.onSurfaceVariant
        wrapMode: Text.Wrap
        text: hint.text
    }
}
