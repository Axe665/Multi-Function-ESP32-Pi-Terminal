import QtQuick
import QtQuick.Controls

// 只读长文本浏览器：保持不可编辑、不可选中；按住拖动或滚轮平移。
// 开发者选项与测试输出共用。等宽字体单独保留，不参与全局 Google Sans 替换。
// 高度按内容撑开（implicitHeight），调用方用 maxHeight 封顶，超出在块内滚动——
// 不再需要每个使用点自己写一个固定像素高。
Rectangle {
    id: root
    objectName: "readOnlyTextView"

    property string text: ""
    property color textColor: Theme.foreground
    // 与说明文字同档（14–15px）：等宽字体本身视觉偏大，不再沿用 11/12px 那一套。
    property real fontPixelSize: Math.max(14, Theme.fontDesc)
    property string fontFamily: "monospace"
    // 默认不折行（保留原行为，横向拖动）；需要折行的页面传 Text.WrapAnywhere。
    property int wrapMode: Text.NoWrap
    // 不限高时用 Number.POSITIVE_INFINITY；调用方一般传可视高度的 40% 左右。
    property real maxHeight: Number.POSITIVE_INFINITY
    // 测试输出需要跟随末尾；开发者面板默认停在用户当前浏览位置。
    property bool followEnd: false

    readonly property alias contentX: flick.contentX
    readonly property alias contentY: flick.contentY
    readonly property alias contentWidth: flick.contentWidth
    readonly property alias contentHeight: flick.contentHeight

    // 只算内容高，不读自身 height：调用方 `height: implicitHeight` 才不会自锁。
    implicitHeight: Math.min(body.implicitHeight + Theme.gap * 2, maxHeight)

    color: Theme.background
    radius: Theme.shapeSmall
    clip: true

    function scrollToEnd() {
        flick.contentY = Math.max(0, flick.contentHeight - flick.height)
    }

    function scrollToStart() {
        flick.contentX = 0
        flick.contentY = 0
    }

    Flickable {
        id: flick
        objectName: "readOnlyTextViewFlick"
        anchors.fill: parent
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.AutoFlickDirection
        contentWidth: Math.max(width, body.width + Theme.gap * 2)
        contentHeight: Math.max(height, body.implicitHeight + Theme.gap * 2)

        ScrollBar.vertical: ScrollBar {
            policy: ScrollBar.AsNeeded
            implicitWidth: 12 * Theme.scaleFactor
        }
        ScrollBar.horizontal: ScrollBar {
            policy: ScrollBar.AsNeeded
            implicitHeight: 12 * Theme.scaleFactor
        }

        Text {
            id: body
            x: Theme.gap
            y: Theme.gap
            // 折行时宽度必须钉在可视宽内，否则 implicitWidth 会把行撑出去。
            width: root.wrapMode === Text.NoWrap
                   ? Math.max(flick.width - Theme.gap * 2, implicitWidth)
                   : Math.max(1, flick.width - Theme.gap * 2)
            text: root.text
            textFormat: Text.PlainText
            wrapMode: root.wrapMode
            lineHeight: 1.2
            lineHeightMode: Text.ProportionalHeight
            color: root.textColor
            font.family: root.fontFamily
            font.pixelSize: root.fontPixelSize
            activeFocusOnTab: false
            Accessible.role: Accessible.StaticText
            Accessible.name: root.text
        }
    }

    onTextChanged: if (followEnd) Qt.callLater(scrollToEnd)
}
