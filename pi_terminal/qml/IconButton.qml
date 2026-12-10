import QtQuick
import QtQuick.Controls

Button {
    id:button
    property string iconName:"apps"
    property string label:""
    property color accentColor:Theme.accent
    property bool filled:false
    // 三选一等"当前项"状态：底色用 primaryContainer，不放大按钮。
    property bool selected:false
    // 少量图标只有自定义 SVG（如橡皮擦），给了就用它替代 MaterialIcon。
    property url iconSource:""
    // 未按下时也给一层淡底：触屏没有 hover，全透明的图标按钮看着像不可点。
    property bool soft:false
    // 视觉底比热区小一圈（热区不变）。主操作按钮的圆形底会显得过大时用它收一收。
    property real backgroundInset:0
    property bool auditControl:true
    property real glyphSize:Theme.icon
    font.pointSize:Theme.body
    implicitWidth:Theme.hit;implicitHeight:Theme.hit
    padding:16*Theme.scaleFactor;leftPadding:padding;rightPadding:padding;topPadding:padding;bottomPadding:padding
    topInset:0;bottomInset:0;leftInset:0;rightInset:0
    focusPolicy:Qt.StrongFocus
    Accessible.name:label
    ToolTip.text:label;ToolTip.visible:(hovered || down) && label!=="" && button.enabled;ToolTip.delay:down?0:800
    // v2.3：禁用态必须有视觉变化。原来 enabled=false 只拦住点击，像素完全不变，
    // 用户看到的是一个「活着的」按钮，点了没反应就以为按钮坏了（天气播报按钮
    // 实测就是这个问题：无数据时 enabled=false，但看起来和可点一样）。
    // 做法是整体降到 40% 不透明度，与设置页的置灰口径一致。
    opacity: enabled ? 1.0 : 0.4
    background:Rectangle {
        anchors.centerIn:parent
        width:Math.max(0,button.width-button.backgroundInset*2)
        height:Math.max(0,button.height-button.backgroundInset*2)
        radius:Theme.shapeFull
        color:!button.enabled?"transparent"
             :button.down?Theme.pressed
             :button.selected?Theme.primaryContainer
             :button.filled?button.accentColor
             :button.soft?Theme.surfaceContainerHigh
             :"transparent"
        border.width:button.activeFocus&&button.enabled?2:0;border.color:Theme.accent
    }
    contentItem:Item {
        Image {visible:button.iconSource.toString()!=="";anchors.centerIn:parent;width:button.glyphSize;height:width;source:button.iconSource;sourceSize.width:width*2;sourceSize.height:height*2;fillMode:Image.PreserveAspectFit;smooth:true}
        // selected 的底是 primaryContainer（深色），字形继续用白，别跟着 filled 变黑。
        MaterialIcon {visible:button.iconSource.toString()==="";anchors.centerIn:parent;width:button.glyphSize;height:width;name:button.iconName;light:!button.filled||button.down}
    }
}
