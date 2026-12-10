pragma Singleton
import QtQuick

// 全局语音入口（只提供 API，不主动播报）。
//
// 目的：以后任何页面要播报时，统一走这里，不要各自去碰 SystemTools、
// 更不要直接起 flite 进程或读声库。
//
// 约束：
// - 本文件**不发起任何播报**；调用方必须自己有明确的播报理由。
// - 彩蛋音色仍由 SystemTools 的测试模式控制（五连击解锁），本入口不做额外解锁，
//   未触发时角色音色既不展示也不可用。
// - 就绪状态是全局可绑定的；不可用时调用 say() 返回 false，由调用方决定怎么提示。
//
// 排队（v2.3）：SystemTools::speak() 是「单槽覆盖」——新的一次播报会 kill 掉
// 正在播的进程。整点报时、天气播报、夜间建议、自动播报几乎可能在同一秒触发，
// 直接调用会让前一条被截断成半句。所以这里维护一个全局队列，串行播放：
//   · 当前这条播完（speechActive 回落）才放行下一条；
//   · sayUrgent() 插到队首，给「时间敏感」的整点报时用；
//   · 看门狗兜底：某条既不报活跃也不回调时，超时后强制推进，避免队列卡死。
Item {
    id: speech

    // 总开关 + 引擎/词典/声库是否可用。
    readonly property bool enabled: systemTools.speechEnabled
    property bool _ready: false
    readonly property bool ready: _ready

    // 队列与在播标记。
    property var _queue: []
    property bool _busy: false
    // 在播这条已等待的毫秒数（看门狗用）。
    property double _busySince: 0
    // 看门狗上限：一条播报最长可能有多久（300 字上限，留足余量）。
    readonly property int maxOneShotMs: 45000

    visible: false

    // 待播条数，供调试/诊断观察排队是否堆积。
    readonly property int pendingCount: _queue.length
    readonly property bool speaking: _busy

    Component.onCompleted: refresh()

    Connections {
        target: systemTools
        function onVoiceChanged() { speech.refresh() }
        function onChanged() { speech.refresh() }
        // 播报开始/结束都会发 audioFocusChanged（speechActive 的 NOTIFY）。
        function onAudioFocusChanged() {
            if (systemTools.speechActive) {
                speech._busySince = Date.now()
                return
            }
            if (!speech._busy) return
            speech._busy = false
            // 留一点收尾时间：播放器刚停就去拉起下一条，容易把尾巴切掉。
            speech.pumpTimer.restart()
        }
    }

    // 看门狗：speechActive 既不置真也不回落时（引擎异常/英文直通路径），
    // 到点强制放行，否则后面所有播报都堵在队列里。
    Timer {
        interval: 2000
        repeat: true
        running: speech._busy
        onTriggered: {
            if (!speech._busy) return
            if (speech._busySince > 0 && Date.now() - speech._busySince < speech.maxOneShotMs)
                return
            console.warn("speech: watchdog released a stuck utterance")
            speech._busy = false
            speech.pumpTimer.restart()
        }
    }

    Timer {
        id: pumpTimer
        interval: 180
        onTriggered: speech._pump()
    }

    function refresh() {
        _ready = systemTools.speechReady()
    }

    // 普通播报：追加到队尾。返回 false 表示没有播（空文本 / 引擎不可用 / 总开关关闭）。
    function say(text) {
        if (!text || !enabled || !ready) return false
        _queue.push(String(text))
        _pump()
        return true
    }

    // 插队播报：给时间敏感的整点报时用——同一时刻撞车时它先出。
    // 已经有一条在播时不会打断它（打断会截断半句），只是排到下一个。
    function sayUrgent(text) {
        if (!text || !enabled || !ready) return false
        _queue.unshift(String(text))
        _pump()
        return true
    }

    // 清空队列（切用户/退出播报时用），不影响正在播的那条。
    function clearPending() {
        _queue = []
    }

    function _pump() {
        if (_busy) return
        if (_queue.length === 0) return
        if (!enabled || !ready) { _queue = []; return }
        const next = _queue.shift()
        _busy = true
        _busySince = Date.now()
        // speak() 返回 false 表示根本没播出去（总开关关、空文本、引擎缺失）。
        // 这时不能占着队列等 speechActive 回落——那条路径永远不会来，
        // 后续播报会被卡到看门狗超时。
        if (!systemTools.speak(next)) {
            _busy = false
            pumpTimer.restart()
        }
    }
}
