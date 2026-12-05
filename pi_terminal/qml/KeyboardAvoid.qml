import QtQuick

// 键盘避让引擎。
//
// 规则：键盘弹出 / 输入框换焦点时调用 report()，它优先把最近的 Flickable
// 滚到光标行露出，滚不动再把剩余量交给宿主（宿主平移内容层）。这样短页面
// 和弹窗用平移，长列表和便签用滚动，不用每个页面各写一遍。
//
// 与旧实现的区别：旧版一律平移整个 pages，且浏览器靠 section 号硬排除。
// 这里按真实位置判断——输入框本来就在键盘上方时什么都不做。
Item {
    id: root

    // 当前聚焦的输入控件（TextInput / TextArea / TextField 都行）。
    property Item target: null
    // 光标矩形，相对 target；多行文本用它在长文档里精确定位。
    property rect caret: Qt.rect(0, 0, 0, 0)
    // 键盘上沿的窗口坐标；没有键盘时给一个大数。
    property real keyboardTop: 1e9
    // 当前页面是否允许避让（键盘上的开关控制）。
    property bool pageEnabled: true
    // 露出输入框后至少留出的距离。
    property real margin: 12 * Theme.scaleFactor

    // 滚动解决不了的部分，需要把内容层向上平移这么多。
    property real shift: 0
    // 本次避让滚动过的 Flickable，用于换页复位。
    property var scrolledFlickable: null
    property real scrolledFromY: 0

    // 输入框底边在「没有被平移过」时的窗口坐标。只测一次并缓存：
    // 每次重算都重新 mapToItem 的话，已经应用的平移会被算进新位置，
    // 于是每触发一次就多推一段，表现成页面猛跳/抽动。
    property real baseBottom: -1

    function report(item, caretRect) {
        target = item
        caret = caretRect ? caretRect : Qt.rect(0, 0, 0, 0)
        baseBottom = -1
        recompute()
    }

    function clear() {
        target = null
        shift = 0
        restoreScroll()
    }

    function restoreScroll() {
        if (scrolledFlickable && scrolledFlickable.contentY !== undefined)
            scrolledFlickable.contentY = scrolledFromY
        scrolledFlickable = null
        scrolledFromY = 0
    }

    // 最近的、真的能滚的 Flickable 祖先。
    function flickableOf(item) {
        let p = item ? item.parent : null
        while (p) {
            if (p.contentY !== undefined && p.contentHeight !== undefined
                && p.height !== undefined && p.contentHeight > p.height + 1)
                return p
            p = p.parent
        }
        return null
    }

    function recompute() {
        if (!target || !pageEnabled || keyboardTop >= 1e9) {
            restoreScroll()
            shift = 0
            baseBottom = -1
            return
        }
        const t = target
        const hasCaret = caret.height > 0
        if (baseBottom < 0) {
            const bottomLocal = (hasCaret ? caret.y : 0) + (hasCaret ? caret.height : t.height)
            // 加上当前 shift 才是「未平移」位置：平移作用在内容层上。
            baseBottom = t.mapToItem(null, 0, bottomLocal).y + shift
        }
        const overlap = baseBottom + margin - keyboardTop
        if (overlap <= 0) {
            // 已经在键盘上方：只需要把可能的旧平移撤掉，不要滚动。
            if (shift !== 0) shift = 0
            return
        }

        const f = flickableOf(t)
        if (f) {
            // 有可滚容器就只滚，不再叠加平移，避免两个机制互相追。
            const maxY = Math.max(0, f.contentHeight - f.height)
            const want = Math.min(maxY, f.contentY + overlap)
            if (!scrolledFlickable) { scrolledFlickable = f; scrolledFromY = f.contentY }
            f.contentY = want
            shift = 0
            return
        }
        restoreScroll()
        shift = overlap
    }
}
