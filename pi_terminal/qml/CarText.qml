import QtQuick
import QtQuick.Window
import QtQuick.Controls

Label {
    id:label
    property bool heading: false
    property bool hero: false
    property bool subdued: false
    property bool auditText: true
    property real fontPixelSize: -1
    // 文档 §0.2-13「提示注入：建议文本按不可信数据处理：分隔/转义、字段白名单」：
    // 建议文本链路（daemon → AdvicePage → 通知横幅 Main.qml → HypervisorAdviceView）
    // 全部落在本类型上，模块 manifest 的 label 也会拼进规则模板后上屏，而这些
    // 字段只校验非空/长度，不限制字符集。Label 默认 AutoText 会把
    // <img src=file://…> 之类当富文本渲染（能读本地文件、发网络请求），所以这里
    // 一律按纯文本上屏。全仓只有 3 处显式 textFormat（Main.qml 的 TextArea、
    // ReadOnlyTextView 的 Text、PetManager 的链接 Label），没有一处靠 CarText
    // 渲染富文本；将来真需要富文本的调用点，在实例上显式写 textFormat 即可覆盖。
    textFormat: Text.PlainText
    // Keep one font unit active. Explicit pixel-sized captions retain their
    // visual size without inheriting a conflicting pointSize from this type.
    font.pointSize: fontPixelSize > 0
        ? Math.max(12, fontPixelSize) * 72 / (Screen.logicalPixelDensity * 25.4)
        : hero ? Theme.hero : heading ? Theme.title : Theme.body
    font.weight: heading || hero ? Font.DemiBold : Font.Normal
    color: {
        const window=ApplicationWindow.window
        return window && typeof window.textBackground==="function" ? Theme.textOn(window.textBackground(label)) : Theme.textOn(Theme.background)
    }
    wrapMode: maximumLineCount === 1 ? Text.NoWrap : Text.Wrap
    Accessible.role: Accessible.StaticText
    Accessible.name: text
}
