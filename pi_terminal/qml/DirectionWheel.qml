import QtQuick
import QtQuick.Controls
import "WheelStrings.js" as Strings

Item {
    id: root
    implicitWidth: 184
    implicitHeight: 184
    // 由宿主（BrowserWheel/Main.qml）传入的界面缩放：阈值按 dp 算，
    // 放大 UI 后手指的实际有效位移也要跟着放宽。
    property real uiScale: 1
    // 按下先待命：位移超过约 12dp 才真正开始滚动。原实现 onPressed 立即
    // held=true，轻点轮盘（只想给它焦点）也会把网页滚走。
    property real startThreshold: 12 * uiScale
    property real deadZone: 0.16
    property real offsetX: 0
    property real offsetY: 0
    property real strength: 0
    // 轴分量改为连续值（-1..1），不再只取 ±1/0：斜向拖动按方向余弦同时
    // 给两轴，原来取整会让斜向拖在两轴之间来回跳（P3-15）。
    property real axisX: 0
    property real axisY: 0
    property bool held: false
    // DragHandler 是否从圆内按下（轮盘是圆的，方形角落不该响应）。
    property bool insidePress: false
    property string language: "zh"
    property var translate: function(text) { return Strings.t(text, root.language) }
    readonly property real travel: Math.min(width, height) * 0.30
    readonly property bool moving: held && strength > 0
    signal stopped()
    activeFocusOnTab: true
    Accessible.role: Accessible.Pane
    Accessible.name: root.translate("网页滚动方向轮盘")
    Accessible.description: root.translate("按住拖动或按方向键，松开停止；Escape 停止")

    function reset() {
        held = false; strength = 0; axisX = 0; axisY = 0
        offsetX = 0; offsetY = 0; insidePress = false; stopped()
    }
    function sample(x, y) {
        const dx = (x - width / 2) / Math.max(1, travel)
        const dy = (y - height / 2) / Math.max(1, travel)
        const distance = Math.hypot(dx, dy)
        const limit = Math.max(1, distance)
        offsetX = dx / limit; offsetY = dy / limit
        strength = Math.max(0, (Math.min(1, distance) - deadZone) / (1 - deadZone))
        // 连续轴：offset 已经是单位向量，直接作为两轴分量。总速度
        // = hypot(axisX,axisY) * strength = strength，斜向不会比正向快。
        axisX = offsetX; axisY = offsetY
    }
    onVisibleChanged: if (!visible) reset()
    onEnabledChanged: if (!enabled) reset()
    onActiveFocusChanged: if (!activeFocus && held) reset()
    Keys.onPressed: function(event) {
        if (event.key === Qt.Key_Escape) { reset(); event.accepted = true; return }
        const x = event.key === Qt.Key_Right ? 1 : event.key === Qt.Key_Left ? -1 : 0
        const y = event.key === Qt.Key_Down ? 1 : event.key === Qt.Key_Up ? -1 : 0
        if (!x && !y) return
        held = true; axisX = x; axisY = y; offsetX = x * 0.65; offsetY = y * 0.65
        strength = 0.65; event.accepted = true
    }
    Keys.onReleased: function(event) {
        if ([Qt.Key_Left, Qt.Key_Right, Qt.Key_Up, Qt.Key_Down].indexOf(event.key) >= 0) {
            if (!event.isAutoRepeat) reset()
            event.accepted = true
        }
    }
    Rectangle {
        anchors.fill: parent; radius: width / 2; color: "#172d49"
        border.color: root.activeFocus ? "#ffd45c" : "#a8c2df"; border.width: 3
    }
    Canvas {
        anchors.fill: parent
        onPaint: {
            const ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            const r = Math.min(width, height) / 2 - 4
            const a = r / Math.sqrt(2)
            ctx.strokeStyle = "#a8c2df"; ctx.lineWidth = 2
            ctx.beginPath()
            ctx.moveTo(width/2-a, height/2-a); ctx.lineTo(width/2+a, height/2+a)
            ctx.moveTo(width/2+a, height/2-a); ctx.lineTo(width/2-a, height/2+a)
            ctx.stroke()
        }
    }
    Repeater {
        model: [{label:"上",x:0,y:-1}, {label:"右",x:1,y:0}, {label:"下",x:0,y:1}, {label:"左",x:-1,y:0}]
        delegate: Text {
            required property var modelData
            width: 36; height: 36; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
            x: root.width/2 - 18 + modelData.x * root.width * 0.36
            y: root.height/2 - 18 + modelData.y * root.height * 0.36
            text: root.translate(modelData.label); color: "white"; font.pixelSize: 18; font.bold: true
        }
    }
    Rectangle {
        width: root.width * 0.36; height: width; radius: width/2
        x: (root.width-width)/2 + root.offsetX*root.travel
        y: (root.height-height)/2 + root.offsetY*root.travel
        color: root.held ? "#8bc3ff" : "#c2d8ed"; border.color: "white"; border.width: 3
    }
    // 触摸输入：原来用 MouseArea，只处理主指针（鼠标/单指），触摸屏上多指、
    // 手写笔会被它吞掉（P3-16）。改用 PointerHandler：
    //  - TapHandler 只负责给轮盘焦点（轻点不滚）；
    //  - DragHandler 的 dragThreshold = startThreshold 负责「按下先待命」。
    TapHandler {
        objectName: "directionWheelTap"
        acceptedDevices: PointerDevice.TouchScreen | PointerDevice.Stylus | PointerDevice.Mouse
        onTapped: root.forceActiveFocus()
    }
    DragHandler {
        objectName: "directionWheelDrag"
        target: null
        acceptedDevices: PointerDevice.TouchScreen | PointerDevice.Stylus | PointerDevice.Mouse
        dragThreshold: root.startThreshold
        onActiveChanged: {
            if (active) {
                const point = centroid.position
                root.insidePress = Math.hypot(point.x - root.width / 2, point.y - root.height / 2) <= root.width / 2
                if (!root.insidePress) return
                root.forceActiveFocus()
                root.held = true
                root.sample(point.x, point.y)
            } else if (root.held || root.insidePress) {
                root.reset()
            }
        }
        onTranslationChanged: if (active && root.held && root.insidePress)
                                  root.sample(centroid.position.x, centroid.position.y)
    }
}
