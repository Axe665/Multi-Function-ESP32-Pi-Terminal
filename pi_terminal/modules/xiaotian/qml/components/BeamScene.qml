import QtQuick
import QtQuick.Shapes

// 红外护栏主视觉：一束光从发射端射向接收端。
//
// 三种形态对应模块的真实状态：
//   · 未启用      —— 光束是暗的虚线，两个端点也只留轮廓（不误导成"在工作"）
//   · 监测中      —— 光束亮起，一个光点沿束流动
//   · 检测到遮挡  —— 光束在缺口处断开、变红，缺口上是挡板，并做低频脉冲
//
// 用 Shapes 而不是 Canvas：颜色与几何随状态变化，ShapePath 改属性即可重绘；
// Canvas 每帧走 JS 主线程，动画时会掉帧。整块只在可见时跑动画。
Item {
    id: scene

    property color accent: "#85deff"
    property color foreground: "#ffffff"
    property bool active: false        // 监测是否启用
    property bool blocked: false       // 是否检测到遮挡
    property real u: 1                 // 缩放

    readonly property color beamColor: !active ? Qt.rgba(foreground.r, foreground.g, foreground.b, 0.18)
                                     : blocked ? Qt.rgba(1, 0.42, 0.42, 0.95)
                                     : accent
    readonly property color nodeColor: active ? accent : Qt.rgba(foreground.r, foreground.g, foreground.b, 0.35)
    // 缺口宽度随宽度缩放，但保证看得见。
    readonly property real gap: Math.max(26 * u, width * 0.06)
    readonly property real margin: 34 * u

    // 光点只在"监测中且没被挡"的时候跑；不可见时停掉，避免空转掉帧。
    readonly property bool flowing: active && !blocked && visible
    readonly property bool alarming: active && blocked && visible

    // ── 光束主体：左右两段，遮挡时中间留缺口 ──────────────────────
    Shape {
        anchors.fill: parent
        // 未启用：低透明度虚线；启用：实线。虚线用 dashPattern 而不是贴图。
        ShapePath {
            strokeColor: scene.beamColor
            strokeWidth: 2.5 * scene.u
            fillColor: "transparent"
            capStyle: ShapePath.RoundCap
            dashPattern: scene.active ? [] : [2, 4]
            startX: scene.margin
            startY: scene.height / 2
            PathLine {
                x: scene.blocked ? scene.width / 2 - scene.gap / 2 : scene.width - scene.margin
                y: scene.height / 2
            }
        }
    }
    // 缺口右侧那段：只有被遮挡时才存在。ShapePath 没有 visible（它不是 Item），
    // 所以把可见性放在外层 Shape 上。
    Shape {
        anchors.fill: parent
        visible: scene.blocked
        ShapePath {
            strokeColor: scene.beamColor
            strokeWidth: 2.5 * scene.u
            fillColor: "transparent"
            capStyle: ShapePath.RoundCap
            startX: scene.width / 2 + scene.gap / 2
            startY: scene.height / 2
            PathLine { x: scene.width - scene.margin; y: scene.height / 2 }
        }
    }

    // ── 发射端 / 接收端 ────────────────────────────────────────────
    component Terminal: Rectangle {
        width: 22 * scene.u
        height: 32 * scene.u
        radius: 5 * scene.u
        color: Qt.rgba(scene.nodeColor.r, scene.nodeColor.g, scene.nodeColor.b, 0.22)
        border.width: 1.5 * scene.u
        border.color: Qt.rgba(scene.nodeColor.r, scene.nodeColor.g, scene.nodeColor.b,
                              scene.active ? 0.75 : 0.3)
        // 端点朝向光束的那一侧的"镜头"。
        Rectangle {
            width: 4 * scene.u
            height: 4 * scene.u
            radius: 2 * scene.u
            anchors.verticalCenter: parent.verticalCenter
            x: parent.width / 2 - width / 2
            color: scene.beamColor
        }
    }

    Terminal { x: scene.margin - width; anchors.verticalCenter: parent.verticalCenter }
    Terminal { x: scene.width - scene.margin; anchors.verticalCenter: parent.verticalCenter }

    // ── 流动光点（监测中、无遮挡）────────────────────────────────
    Rectangle {
        id: photon
        visible: scene.flowing
        width: 7 * scene.u
        height: width
        radius: width / 2
        y: scene.height / 2 - height / 2
        color: scene.accent
        // 光点靠 XAnimator 在渲染线程插值，不逐帧回 QML 引擎。
        XAnimator on x {
            from: scene.margin
            to: scene.width - scene.margin
            duration: 2200
            loops: Animation.Infinite
            running: scene.flowing
        }
    }

    // ── 遮挡物 + 警报脉冲 ────────────────────────────────────────
    Item {
        id: blocker
        visible: scene.blocked
        width: scene.gap
        height: 46 * scene.u
        x: scene.width / 2 - width / 2
        y: scene.height / 2 - height / 2

        // 斜置的挡板：两根错开的圆角矩形，看起来像伸进光束的物体。
        Rectangle {
            width: 7 * scene.u
            height: 40 * scene.u
            radius: 3 * scene.u
            x: blocker.width * 0.34
            y: blocker.height * 0.1
            rotation: 18
            color: Qt.rgba(1, 0.42, 0.42, 0.9)
        }
        Rectangle {
            width: 5 * scene.u
            height: 26 * scene.u
            radius: 2.5 * scene.u
            x: blocker.width * 0.56
            y: blocker.height * 0.32
            rotation: -12
            color: Qt.rgba(1, 0.62, 0.55, 0.75)
        }
        // 断口处的红色余晖，低频明暗（4 秒一轮，避免做成一闪一闪的警报灯）。
        Rectangle {
            anchors.fill: parent
            anchors.margins: -6 * scene.u
            radius: 10 * scene.u
            color: "transparent"
            border.width: 1 * scene.u
            border.color: Qt.rgba(1, 0.42, 0.42, 0.35)
            OpacityAnimator on opacity {
                from: 0.25
                to: 0.85
                duration: 2000
                loops: Animation.Infinite
                easing.type: Easing.InOutSine
                running: scene.alarming
            }
        }
    }
}
