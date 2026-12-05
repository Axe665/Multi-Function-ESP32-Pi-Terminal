import QtQuick
import QtQuick.Controls

Button {
    id:button
    property string iconName:"apps"
    property string label:""
    property color accentColor:Theme.accent
    property bool filled:false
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
    ToolTip.text:label;ToolTip.visible:(hovered || down) && label!=="";ToolTip.delay:down?0:800
    background:Rectangle {
        anchors.centerIn:parent
        width:Math.max(0,button.width-button.backgroundInset*2)
        height:Math.max(0,button.height-button.backgroundInset*2)
        radius:Theme.shapeFull
        color:button.down?Theme.pressed
             :button.filled?button.accentColor
             :button.soft?Theme.surfaceContainerHigh
             :"transparent"
        border.width:button.activeFocus?2:0;border.color:Theme.accent
    }
    contentItem:Item {
        MaterialIcon {anchors.centerIn:parent;width:button.glyphSize;height:width;name:button.iconName;light:!button.filled || button.down}
    }
}
