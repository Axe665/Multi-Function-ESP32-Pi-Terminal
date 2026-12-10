import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id:page;property var sessionModel:null
    // 宿主经 context 注入 hostTheme；没有宿主时退回本模块原来的深蓝配色。
    readonly property var theme: (typeof hostTheme !== "undefined" && hostTheme) ? hostTheme : ({})
    readonly property real uiScale: (theme.scale > 0) ? theme.scale : 1
    readonly property color background: theme.background || "#102238"
    readonly property color surface: theme.surface || "#102238"
    readonly property color surfaceHigh: theme.surfaceContainerHigh || surface
    readonly property color foreground: theme.foreground || "#ffffff"
    readonly property color accent: theme.accent || "#85deff"
    readonly property color error: theme.error || "#ffb4ab"
    readonly property color muted: Qt.rgba(foreground.r, foreground.g, foreground.b, 0.72)
    readonly property real fontState: theme.fontState || 18 * uiScale
    readonly property real fontDesc: theme.fontDesc || 14 * uiScale
    readonly property real fontGroup: theme.fontGroup || 20 * uiScale
    readonly property real space1: theme.space1 || 4 * uiScale
    readonly property real space2: theme.space2 || 8 * uiScale
    readonly property real space3: theme.space3 || 12 * uiScale
    readonly property real space4: theme.space4 || 16 * uiScale
    readonly property real cardRadius: theme.radius || 12 * uiScale
    property var sample:sessionModel?sessionModel.data:({})
    color:page.background;implicitHeight:600;implicitWidth:600
    ListModel {id:history}
    onSampleChanged:{if(sample.value!==undefined){history.insert(0,{message:"计数 "+sample.value+" · "+sample.operation});while(history.count>100)history.remove(history.count-1)}}
    ColumnLayout {anchors.fill:parent;anchors.margins:page.space4;spacing:page.space4
        Label {text:"计数器 TCP 模拟设备";color:page.foreground;font.pointSize:24;wrapMode:Text.Wrap;Layout.fillWidth:true}
        Label {text:"使用上方“加一 / 减一 / 复位”。结果由模拟设备返回，各连接独立计数。";color:page.muted;font.pointSize:18;wrapMode:Text.Wrap;Layout.fillWidth:true}
        Label {text:sample.value===undefined?"等待操作":String(sample.value);color:"#85deff";font.pointSize:40;Layout.fillWidth:true;horizontalAlignment:Text.AlignHCenter}
        ListView {Layout.fillWidth:true;Layout.fillHeight:true;Layout.minimumHeight:160;clip:true;model:history
            delegate:Label {required property string message;width:ListView.view.width;text:message;color:page.foreground;font.pointSize:18;padding:12;wrapMode:Text.Wrap}
            ScrollBar.vertical:ScrollBar {}
        }
        Button {text:"清除本页记录";font.pointSize:18;implicitHeight:64;onClicked:history.clear()}
    }
}
