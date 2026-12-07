import QtQuick
import QtQuick.Shapes

// 红外光幕主视觉：两根立柱撑满画框，中间五道光束铺满宽度。
//
// 三种形态对应模块的真实状态：
//   · 未启用      —— 五道光束是低透明度虚线，立柱描边也压暗（不误导成"在工作"）
//   · 监测中      —— 光束亮成琥珀色，一个光点在中间光束上来回流动
//   · 检测到遮挡  —— 只有中间那道光束断开、缺口里是挡板，其余四道变红压暗，并做低频脉冲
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
    // 立柱底色：默认取前景色的低透明度叠加，叠在壁面上自然"凸起"，页面无需额外传参。
    property color wallRaised: Qt.rgba(foreground.r, foreground.g, foreground.b, 0.07)

    // ── 几何：全部乘 u，纵向按高度百分比，横向贴着两根立柱 ────────────
    readonly property real pillarW: Math.max(8, 14 * u)
    readonly property real dotD: Math.max(4, 6 * u)
    readonly property real lineW: Math.max(2, 1.6 * u)      // 束线最小 2px
    readonly property real topY: height * 0.08
    readonly property real bottomY: height * 0.92
    readonly property real innerLeft: pillarW
    readonly property real innerRight: width - pillarW
    readonly property real gap: Math.max(26 * u, width * 0.14)

    // 五道光束均分在 20%…80% 之间。
    function beamY(i) { return height * (0.2 + 0.15 * i) }
    // 被遮挡时只有中间（第 3 道）在缺口左侧收住。
    function beamEnd(i) { return (blocked && i === 2) ? width / 2 - gap / 2 : innerRight }
    function tint(c, a) { return Qt.rgba(c.r, c.g, c.b, a) }

    readonly property color idleBeam: tint(foreground, 0.16)
    readonly property color alertBeam: Qt.rgba(1, 0.42, 0.42, 0.95)
    readonly property color beamColor: !active ? idleBeam : blocked ? alertBeam : accent
    // 逐道光束的颜色：遮挡时中间那道保持亮红，其余转红压暗。
    function beamTint(i) {
        if (!active)
            return idleBeam
        if (!blocked)
            return accent
        return i === 2 ? alertBeam : Qt.rgba(1, 0.42, 0.42, 0.28)
    }

    // 光点只在"监测中且没被挡"的时候跑；不可见时停掉，避免空转掉帧。
    readonly property bool flowing: active && !blocked && visible
    readonly property bool alarming: active && blocked && visible

    // ── 五道光束：底层宽而淡做辉光，上层细而亮做束线 ────────────────
    Repeater {
        model: 5

        Item {
            id: beam
            required property int index
            anchors.fill: parent

            Shape {
                anchors.fill: parent
                ShapePath {
                    strokeColor: scene.tint(scene.beamTint(beam.index), 0.14)
                    strokeWidth: scene.lineW * 3
                    fillColor: "transparent"
                    capStyle: ShapePath.RoundCap
                    dashPattern: scene.active ? [] : [2, 4]
                    startX: scene.innerLeft
                    startY: scene.beamY(beam.index)
                    PathLine { x: scene.beamEnd(beam.index); y: scene.beamY(beam.index) }
                }
                ShapePath {
                    strokeColor: scene.beamTint(beam.index)
                    strokeWidth: scene.lineW
                    fillColor: "transparent"
                    capStyle: ShapePath.RoundCap
                    dashPattern: scene.active ? [] : [2, 4]
                    startX: scene.innerLeft
                    startY: scene.beamY(beam.index)
                    PathLine { x: scene.beamEnd(beam.index); y: scene.beamY(beam.index) }
                }
            }

            // 缺口的右半段：只有中间那道光束被挡时才存在。
            Shape {
                anchors.fill: parent
                visible: scene.blocked && beam.index === 2
                ShapePath {
                    strokeColor: scene.tint(scene.alertBeam, 0.14)
                    strokeWidth: scene.lineW * 3
                    fillColor: "transparent"
                    capStyle: ShapePath.RoundCap
                    startX: scene.width / 2 + scene.gap / 2
                    startY: scene.beamY(beam.index)
                    PathLine { x: scene.innerRight; y: scene.beamY(beam.index) }
                }
                ShapePath {
                    strokeColor: scene.alertBeam
                    strokeWidth: scene.lineW
                    fillColor: "transparent"
                    capStyle: ShapePath.RoundCap
                    startX: scene.width / 2 + scene.gap / 2
                    startY: scene.beamY(beam.index)
                    PathLine { x: scene.innerRight; y: scene.beamY(beam.index) }
                }
            }
        }
    }

    // ── 左右立柱 + 内侧五个发光点 ──────────────────────────────────
    component Pillar: Rectangle {
        id: pillar
        property bool leftSide: true
        width: scene.pillarW
        y: scene.topY
        height: scene.bottomY - scene.topY
        radius: width / 2
        color: scene.wallRaised
        border.width: 1
        border.color: scene.tint(scene.accent, scene.active ? 0.5 : 0.25)

        Repeater {
            model: 5
            Item {
                id: dot
                required property int index
                width: scene.dotD
                height: width
                x: pillar.leftSide ? pillar.width - width : 0
                y: scene.beamY(dot.index) - scene.topY - height / 2
                Rectangle {
                    anchors.centerIn: parent
                    width: parent.width * 2.4
                    height: width
                    radius: width / 2
                    color: scene.tint(scene.beamTint(dot.index), 0.16)
                }
                Rectangle {
                    anchors.fill: parent
                    radius: width / 2
                    color: scene.beamTint(dot.index)
                }
            }
        }
    }

    Pillar { leftSide: true; x: 0 }
    Pillar { leftSide: false; x: scene.width - scene.pillarW }

    // ── 流动光点（监测中、无遮挡）：沿中间光束往复 ──────────────────
    Rectangle {
        id: photon
        visible: scene.flowing
        width: Math.max(7, 8 * scene.u)
        height: width
        radius: width / 2
        y: scene.beamY(2) - height / 2
        color: scene.accent

        // 光晕：同色更大一圈，深色背景上才有"发光"的观感。
        Rectangle {
            anchors.centerIn: parent
            width: parent.width * 2.2
            height: width
            radius: width / 2
            color: scene.tint(scene.accent, 0.2)
        }

        SequentialAnimation on x {
            running: scene.flowing
            loops: Animation.Infinite
            NumberAnimation {
                from: scene.innerLeft
                to: scene.innerRight - photon.width
                duration: 1800
                easing.type: Easing.InOutSine
            }
            NumberAnimation {
                from: scene.innerRight - photon.width
                to: scene.innerLeft
                duration: 1800
                easing.type: Easing.InOutSine
            }
        }
    }

    // ── 遮挡物 + 警报脉冲 ────────────────────────────────────────
    Item {
        id: blocker
        visible: scene.blocked
        width: scene.gap
        height: Math.max(24, 34 * scene.u)
        x: scene.width / 2 - width / 2
        y: scene.beamY(2) - height / 2

        // 斜置的挡板：两根错开的圆角矩形，看起来像伸进光幕的物体。
        Rectangle {
            width: 7 * scene.u
            height: parent.height * 0.88
            radius: 3 * scene.u
            x: parent.width * 0.34
            y: parent.height * 0.06
            rotation: 18
            color: Qt.rgba(1, 0.42, 0.42, 0.9)
        }
        Rectangle {
            width: 5 * scene.u
            height: parent.height * 0.56
            radius: 2.5 * scene.u
            x: parent.width * 0.56
            y: parent.height * 0.28
            rotation: -12
            color: Qt.rgba(1, 0.62, 0.55, 0.75)
        }
        // 断口处的红色余晖，低频明暗（4 秒一轮，避免做成一闪一闪的警报灯）。
        Rectangle {
            anchors.fill: parent
            anchors.margins: -4 * scene.u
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
