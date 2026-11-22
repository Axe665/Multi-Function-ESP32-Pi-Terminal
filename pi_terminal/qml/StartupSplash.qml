import QtQuick

// 启动页：logo 在上，下面一个转圈的进度条（Win11 开机观感）。
// 不显示阶段文字：进度本来就不可知，转圈只表示"在忙"。
//
// 语义与对外接口保持不变（audit / startup_splash_test 依赖）：
//   interfaceReady / wallpaperReady / frameReady / cacheReady 四个里程碑仍决定
//   completedSteps / progress / canFinish，只是不再以文字或步骤行的形式画出来。
//   objectName "startupContent"（内容容器，几何必须落在窗口内）与
//   "startupProgress"（value = progress，视觉上是旋转弧）保留。
FocusScope {
    id: splash
    objectName: "startupSplash"

    property bool interfaceReady: false
    property bool wallpaperReady: false
    property bool frameReady: false
    property bool cacheReady: false
    property bool wallpaperFailed: false
    property bool minimumElapsed: false
    property bool cacheDeadlineElapsed: false
    readonly property bool usingFallback: cacheDeadlineElapsed && !cacheReady
    // Ordered milestones, not elapsed-time estimates of work completed.
    readonly property int completedSteps: !interfaceReady ? 0 : !wallpaperReady ? 1
        : !frameReady ? 2 : !(cacheReady || cacheDeadlineElapsed) ? 3 : 4
    readonly property real progress: completedSteps / 4
    readonly property bool canFinish: completedSteps === 4 && minimumElapsed
    readonly property var steps: [I18n.t("读取界面与偏好设置"), I18n.t("加载桌面壁纸"),
        I18n.t("呈现桌面首帧"), I18n.t("准备窗口与面板模糊缓存")]
    // 仍保留文案属性（有测试与外部调用读它），只是这一版不上屏。
    readonly property string statusText: completedSteps < 4 ? steps[completedSteps]
        : usingFallback ? I18n.t("缓存预热较慢，使用兼容渲染进入桌面") : I18n.t("准备就绪")
    signal finished()

    // 真实墙钟时间（保留，供调试与日志使用）。
    property double bootMs: 0
    property double nowMs: 0
    readonly property string uptimeText: {
        const ms = Math.max(0, splash.nowMs - splash.bootMs);
        const s = Math.floor(ms / 1000);
        const frac = Math.floor(ms % 1000);
        return String(s).padStart(4, " ") + "." + String(frac).padStart(3, "0");
    }

    focus: true
    Keys.onPressed: event => event.accepted = true
    Keys.onReleased: event => event.accepted = true

    onCanFinishChanged: if (canFinish) exitAnimation.start()

    Component.onCompleted: { splash.bootMs = Date.now(); splash.nowMs = Date.now(); }
    Timer { interval: 60; repeat: true; running: true; onTriggered: splash.nowMs = Date.now() }
    Timer { interval: 1100; running: splash.frameReady && !splash.minimumElapsed; onTriggered: splash.minimumElapsed = true }
    // 缓存预热有独立的原生兜底；超时就不要假装它 ready。
    Timer { interval: 6000; running: !splash.cacheReady; onTriggered: splash.cacheDeadlineElapsed = true }

    Rectangle {
        anchors.fill: parent
        color: Theme.background

        // logo + 转圈，整体垂直居中。
        Column {
            id: startupContent
            objectName: "startupContent"
            anchors.centerIn: parent
            // logo 与转圈的间距：原来只有 0.06×短边，挤在一起；
            // 改成 0.10×短边。Column 本身 anchor 居中，两组元素合起来的中线
            // 落在屏幕中线上，上下留白对称。
            spacing: Math.max(Theme.gap * 1.5, Math.min(splash.width, splash.height) * 0.10)

            readonly property real shortSide: Math.min(splash.width, splash.height)
            readonly property real logoSize: Math.max(72, Math.min(shortSide * 0.26, 150))
            readonly property real ringSize: Math.max(30, Math.min(logoSize * 0.26, 44))

            Image {
                anchors.horizontalCenter: parent.horizontalCenter
                width: startupContent.logoSize
                height: width
                source: "qrc:/icons/pi-terminal-icon-256.png"
                fillMode: Image.PreserveAspectFit
                smooth: true
                mipmap: true
                // 两个方向各自由 width 算出，不要写成 height: sourceSize.width——
                // Image 内部会用 sourceSize 反推 width/height，互相引用会形成绑定环
                // （Pi 上实测报 "Binding loop detected for property sourceSize.height"）。
                sourceSize.width: Math.ceil(width * Screen.devicePixelRatio)
                sourceSize.height: Math.ceil(width * Screen.devicePixelRatio)
            }

            // 转圈：静态 90° 弧 + 整体旋转。Canvas 只在尺寸变化时重绘一次，
            // 旋转交给变换，不逐帧重画。
            Canvas {
                id: spinner
                objectName: "startupProgress"
                anchors.horizontalCenter: parent.horizontalCenter
                width: startupContent.ringSize * 2
                height: width
                // 保留旧 ProgressBar 的 value 语义（0..1），供测试/外部读取。
                property real value: splash.progress
                property real ringWidth: Math.max(3, startupContent.ringSize * 0.18)
                onValueChanged: requestPaint()
                onWidthChanged: requestPaint()
                onPaint: {
                    const ctx = getContext("2d");
                    ctx.reset();
                    const cx = width / 2;
                    const cy = height / 2;
                    const r = Math.max(1, Math.min(cx, cy) - ringWidth);
                    ctx.lineWidth = ringWidth;
                    ctx.lineCap = "round";
                    // 底环
                    ctx.beginPath();
                    ctx.arc(cx, cy, r, 0, Math.PI * 2);
                    ctx.strokeStyle = "rgba(133, 222, 255, 0.16)";
                    ctx.stroke();
                    // 90° 高亮弧
                    ctx.beginPath();
                    ctx.arc(cx, cy, r, -Math.PI / 2, 0);
                    ctx.strokeStyle = Theme.accent;
                    ctx.stroke();
                }
                RotationAnimator on rotation {
                    from: 0
                    to: 360
                    duration: 900
                    loops: Animation.Infinite
                    running: splash.visible
                }
            }
        }
    }

    // 里程碑全部就绪且最短展示时间已过：淡出后通知外层。
    SequentialAnimation {
        id: exitAnimation
        NumberAnimation {
            target: splash
            property: "opacity"
            to: 0
            duration: 200
            easing.type: Easing.OutCubic
        }
        ScriptAction { script: splash.finished() }
    }
}
