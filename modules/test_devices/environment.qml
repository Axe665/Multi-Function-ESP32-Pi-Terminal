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
    property var history:[]
    color:page.background;implicitHeight:600;implicitWidth:600
    onSampleChanged:{if(sample.temperature!==undefined){history=history.concat([sample.temperature]).slice(-40);chart.requestPaint()}}
    ColumnLayout {anchors.fill:parent;anchors.margins:page.space4;spacing:page.space4
        Label {text:"环境监测 模拟数据";color:page.foreground;font.pointSize:24;Layout.fillWidth:true;wrapMode:Text.Wrap}
        Label {text:"点击上方“开始”读取一组温湿度；“停止”暂停，“复位”清零采样序号。";color:page.muted;font.pointSize:18;wrapMode:Text.Wrap;Layout.fillWidth:true}
        Label {text:sample.temperature===undefined?"等待采样":("温度："+sample.temperature+" °C\n湿度："+sample.humidity+" %\n采样序号："+sample.sequence+" · "+sample.status);color:page.foreground;font.pointSize:24;Layout.fillWidth:true;wrapMode:Text.Wrap}
        Canvas {id:chart;Layout.fillWidth:true;Layout.fillHeight:true;Layout.minimumHeight:160
            onWidthChanged:requestPaint();onHeightChanged:requestPaint()
            onPaint:{let c=getContext("2d");c.reset();c.fillStyle=page.background;c.fillRect(0,0,width,height);c.strokeStyle="#85deff";c.lineWidth=3;c.beginPath();for(let i=0;i<page.history.length;i++){let x=10+i*(width-20)/39,y=height-10-(page.history[i]-15)/20*(height-20);if(i===0)c.moveTo(x,y);else c.lineTo(x,y)}c.stroke()}
        }
        Button {text:"清除本页曲线";font.pointSize:18;implicitHeight:64;onClicked:{page.history=[];chart.requestPaint()}}
    }
}
