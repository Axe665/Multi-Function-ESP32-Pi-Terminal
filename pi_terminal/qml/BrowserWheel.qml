import QtQuick
import QtQuick.Window
import QtWebEngine
import "ContextScroll.js" as PageScroll
import "WheelStrings.js" as Strings

Item {
    id: root
    property var targetView: null
    property bool switchedOn: false
    property real maximumSpeed: 720
    // 界面缩放：透传给 DirectionWheel，让「按下待命」的位移阈值按 dp 算。
    property real uiScale: 1
    property string language: "zh"
    property var translate: function(text) { return Strings.t(text, root.language) }
    property int requestTimeout: 1000
    // 注入超时不再一次判死：退避重试 maxRetries 次仍失败才 faulted，
    // 并给出可见错误（原来 1s 没回调就永久失效，页面再也滚不动）。
    property int maxRetries: 3
    property int failureCount: 0
    property string errorText: ""
    // 脚本回报本帧实际移动量是否已为 0（到边界）：到边后停注入，避免空转。
    property bool atEdge: false
    // 到边那一刻的轴向。到边后暂停注入，但**不作废手势**：方向一变就恢复。
    // 原来回调里直接 wheel.reset()，会把 held 清掉，手指还按在屏幕上却再也
    // 拖不动（「卡死一个方向」就是从这儿来的）。
    property real edgeAxisX: 0
    property real edgeAxisY: 0
    property bool pending: false
    property bool faulted: false
    property int requestToken: 0
    property int documentToken: 0
    property int pendingDocument: 0
    property bool trackingInstalled: false
    property double lastTick: 0
    readonly property bool preparing: switchedOn && !!targetView && !faulted &&
        (targetView.loading || pending || !trackingInstalled)
    property alias wheel: wheel
    signal scrollIssued(real dx, real dy)
    implicitWidth: 184; implicitHeight: 184
    visible: switchedOn
    // faulted 时保持 enabled：错误横幅上的「重试」要能点。
    enabled: switchedOn && !!targetView && !targetView.loading && targetView.visible

    // Keep one request in flight across tab/document changes; late callbacks
    // must not resume scrolling in a different page.
    function stop() { wheel.reset(); atEdge = false }
    function invalidateDocument() {
        documentToken++
        trackingInstalled = false
    }
    function finishRequest(token, requestDocument, timedOut) {
        if (token !== requestToken) return
        pending = false
        watchdog.stop()
        if (!timedOut) { failureCount = 0; errorText = "" }
        if (timedOut) requestToken++
        if (requestDocument !== documentToken) { install(); return }
        if (!timedOut) return
        // 一帧超时只说明这次回调慢了（首帧加载、低端 GPU 都会被 1s 卡到），
        // 不等于页面不可滚：退避重试，连续失败到上限才 faulted + 可见错误。
        failureCount++
        if (failureCount >= maxRetries) {
            faulted = true
            // 直接用 Strings.t：root.translate 是 var 属性，qmllint 会把它
            // 当成「可能是方法」的可变属性告警；这里只是取文案，没必要绕。
            errorText = Strings.t("网页滚动不可用：注入脚本无响应，点此重试或刷新页面", root.language)
            stop()
        } else {
            retryTimer.interval = 350 * failureCount
            retryTimer.restart()
        }
    }
    function retry() {
        faulted = false
        failureCount = 0
        errorText = ""
        atEdge = false
        trackingInstalled = false
        pending = false
        watchdog.stop()
        requestToken++
        install()
    }
    function install() {
        if (!switchedOn || !targetView || targetView.loading || trackingInstalled || pending) return
        pending = true
        const request = ++requestToken
        const document = documentToken
        pendingDocument = document
        watchdog.restart()
        try {
            targetView.runJavaScript(PageScroll.installScript(), function() {
                if (request !== root.requestToken) return
                root.pending = false
                watchdog.stop()
                if (document === root.documentToken) {
                    root.trackingInstalled = true
                    root.faulted = false
                    root.failureCount = 0
                    root.errorText = ""
                } else root.install()
            })
        } catch (error) {
            finishRequest(request, document, true)
        }
    }
    function documentLoaded() {
        if (!targetView || targetView.loading) return
        stop()
        invalidateDocument()
        faulted = false
        install()
    }
    function installAfterCurrentDocument() {
        const target = targetView
        Qt.callLater(function() {
            if (target === root.targetView && root.switchedOn && target && !target.loading)
                root.documentLoaded()
        })
    }
    function tick() {
        if (faulted) return
        const now = Date.now()
        const dt = Math.min(50, Math.max(0, now-lastTick))/1000
        lastTick = now
        if (pending || !trackingInstalled || !enabled || !visible || !wheel.moving) return
        // pending 是单帧在途保护：上一帧的 runJavaScript 回调还没回来就绝不再发
        // 一帧，所以 IPC 不会积压（积压会让页面「一步一顿」地抽搐）。
        // 到边后暂停注入，但只有方向没变时才暂停——否则手指还按着、方向又没
        // 变，就永远卡在这条 early return 上。
        if (atEdge && Math.abs(wheel.axisX-edgeAxisX) < 0.02
                   && Math.abs(wheel.axisY-edgeAxisY) < 0.02) return
        // targetView 是会被导航链路置 null 的引用（切走浏览器 3 秒后回收视图树），
        // enabled 的更新是异步的，不能只靠它兜底。
        const view = targetView
        if (!view) return
        const zoom = Math.max(0.1, view.zoomFactor || 1)
        const dx = wheel.axisX * wheel.strength * maximumSpeed * dt / zoom
        const dy = wheel.axisY * wheel.strength * maximumSpeed * dt / zoom
        pending = true
        const request = ++requestToken
        const document = documentToken
        pendingDocument = document
        watchdog.restart()
        try {
            view.runJavaScript(PageScroll.moveScript(dx, dy), function(result) {
                root.finishRequest(request, document, false)
                // ContextScroll.moveScript 回报本帧真实滚动量 {x,y}：页面
                // 贴边时注入本身仍会“成功”，只有读返回值才知道没动。
                // moved≈0 说明到边界了：记下当前方向，tick() 据此暂停注入
                // （避免持续空转，P2-8），但不再 reset 手势。
                const movedX = result && typeof result.x === "number" ? result.x : dx
                const movedY = result && typeof result.y === "number" ? result.y : dy
                root.atEdge = Math.hypot(movedX, movedY) < 0.5
                // 记录到边时的方向，供 tick() 判断「方向变了没有」。
                // 注意这里**不能**再调 wheel.reset()：那会把 held 清掉，手势
                // 直接作废，用户往反方向拖也毫无反应（卡死一个方向）。
                if (root.atEdge) {
                    root.edgeAxisX = wheel.axisX
                    root.edgeAxisY = wheel.axisY
                }
            })
            scrollIssued(dx, dy)
        } catch (error) {
            finishRequest(request, document, true)
        }
    }
    // 换文档/重开轮盘要清掉上一次的失败计数，否则新页面一进来就按旧计数判死。
    onTargetViewChanged: {
        stop(); invalidateDocument(); faulted = false
        failureCount = 0; errorText = ""; retryTimer.stop()
        installAfterCurrentDocument()
    }
    onSwitchedOnChanged: {
        stop()
        if (switchedOn) { faulted = false; failureCount = 0; errorText = ""; install() }
    }
    onVisibleChanged: if (!visible) stop()
    onEnabledChanged: if (!enabled) stop()
    Component.onCompleted: install()
    Connections {
        target: root.targetView ? root.targetView : null
        ignoreUnknownSignals: true
        function onLoadingChanged(request) {
            root.stop()
            if (!request) return
            if (request.status === WebEngineView.LoadStartedStatus) {
                root.invalidateDocument()
                root.faulted = false
                root.failureCount = 0
                root.errorText = ""
            } else if (request.status === WebEngineView.LoadSucceededStatus) {
                root.installAfterCurrentDocument()
            } else if (request.status === WebEngineView.LoadFailedStatus) {
                root.invalidateDocument()
                root.faulted = false
                root.failureCount = 0
                root.errorText = ""
            }
        }
        function onUrlChanged() {
            // URL changes precede WebEngine's load cycle. Invalidate now but
            // only inject into the replacement document after load succeeds.
            root.stop()
            root.invalidateDocument()
        }
        // targetView 会被导航链路置 null（切走浏览器后回收视图树），
        // 这里必须判空：否则拿到 null 的 visible 直接抛 TypeError，
        // 把整个 Connections 回调链打断。
        function onVisibleChanged() { if (!root.targetView || !root.targetView.visible) root.stop() }
    }
    Connections {
        target: root.Window.window
        function onActiveChanged() { if (!root.Window.window.active) root.stop() }
    }
    Timer {
        interval: 16; repeat: true
        running: root.enabled && root.visible && wheel.moving
        onRunningChanged: if (running) root.lastTick = Date.now()
        onTriggered: root.tick()
    }
    Timer {
        id: watchdog; interval: root.requestTimeout
        onTriggered: root.finishRequest(root.requestToken, root.pendingDocument, true)
    }
    // 退避重试用：间隔由 finishRequest 按失败次数设置。
    Timer {
        id: retryTimer
        repeat: false
        onTriggered: if (root.switchedOn && !root.faulted && root.targetView
                         && !root.targetView.loading) root.install()
    }
    DirectionWheel {
        id: wheel; anchors.fill: parent
        uiScale: root.uiScale
        language: root.language; translate: root.translate
    }
    // faulted 时给可见错误 + 一键重试：原来只是静默变灰，用户完全不知道
    // 轮盘为什么不动。横幅挂在轮盘上方（browserFlick 有 clip，挂在下方会
    // 被裁掉），整块可点即重试。
    Rectangle {
        objectName: "browserWheelError"
        visible: root.faulted && root.errorText.length > 0
        anchors.bottom: parent.top
        anchors.bottomMargin: 4 * root.uiScale
        anchors.right: parent.right
        width: Math.min(280, 260 * root.uiScale)
        height: Math.max(48 * root.uiScale, errorLabel.implicitHeight + 12 * root.uiScale)
        radius: 8 * root.uiScale
        color: "#5b1f1f"
        border.color: "#ff9d9d"
        border.width: 1
        Text {
            id: errorLabel
            anchors.fill: parent
            anchors.margins: 6 * root.uiScale
            text: root.errorText
            color: "white"
            wrapMode: Text.Wrap
            verticalAlignment: Text.AlignVCenter
            font.pixelSize: Math.max(12, 14 * root.uiScale)
        }
        TapHandler { objectName: "browserWheelRetry"; onTapped: root.retry() }
    }
}
