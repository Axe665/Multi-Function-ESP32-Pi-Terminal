import QtQuick

// 趋势图：points 为 [{t, v}]，v 是每格的触发次数（整数）。
// 由原 TrendChart 改写：
//   · 纵轴只画整数刻度（次数没有小数），横轴标签改成文本：一天 "HH:00"、
//     一周 "M/D"；
//   · 连线间隔由 stepMs 决定（一天 1 小时、一周 3 小时），超过一格半即断线，
//     缺测不插值、不补造；
//   · 去掉 min/max 淡色带（本模块只有次数，没有区间），颜色仍只读 theme。
Canvas {
    id: chart
    property var theme: ({})
    property var points: []
    property bool weekView: false
    property double endTime: NaN
    property double stepMs: 3600000
    property string emptyText: "开始积累真实触发记录，缺测时段保持空白"

    readonly property real u: (theme.scale > 0) ? theme.scale : 1
    readonly property color foreground: theme.foreground || "#f4ead8"
    readonly property color accent: theme.accent || "#ffb454"
    readonly property color grid: Qt.rgba(foreground.r, foreground.g, foreground.b, 0.10)
    readonly property color muted: theme.muted || Qt.rgba(foreground.r, foreground.g, foreground.b, 0.66)
    readonly property string fontFamily: theme.fontFamily || theme.fontFamilyName
                                          || Qt.application.font.family
    function fontStr(px) { return px + "px " + fontFamily }
    // 文本轴标签：不要画成 "12:00:00" 这种带秒的时间戳。
    function axisLabel(t) {
        const d = new Date(t)
        if (chart.weekView) return (d.getMonth() + 1) + "/" + d.getDate()
        return String(d.getHours()).padStart(2, "0") + ":00"
    }

    onPointsChanged: requestPaint()
    onWeekViewChanged: requestPaint()
    onEndTimeChanged: requestPaint()
    onStepMsChanged: requestPaint()
    onWidthChanged: requestPaint()
    onHeightChanged: requestPaint()
    onThemeChanged: requestPaint()

    onPaint: {
        const c = getContext("2d"); c.reset()
        const left = Math.max(34, 38 * u), right = width - 16 * u
        const top = 14 * u, bottom = height - 26 * u
        if (right <= left || bottom <= top) return

        const span = (chart.weekView ? 7 : 1) * 86400000
        const end = isFinite(endTime) ? endTime : Date.now()
        const start = end - span

        c.font = chart.fontStr(Math.max(14, 13 * u))
        if (!points.length) {
            c.fillStyle = chart.muted
            c.fillText(emptyText, left, (top + bottom) / 2)
            return
        }

        let hi = 0
        for (let i = 0; i < points.length; i++) hi = Math.max(hi, Number(points[i].v) || 0)
        hi = Math.max(1, Math.ceil(hi * 1.15))

        function px(t) { return left + Math.max(0, Math.min(1, (Number(t) - start) / span)) * (right - left) }
        function py(v) { return bottom - (Number(v) / hi) * (bottom - top) }

        // 纵轴：次数从 0 起，刻度取整；hi 很小时只画 0/最大值，避免重复标签。
        const steps = hi <= 1 ? 1 : hi <= 4 ? 2 : 3
        for (let j = 0; j <= steps; ++j) {
            const y = top + (bottom - top) * j / steps
            c.strokeStyle = chart.grid
            c.beginPath(); c.moveTo(left, y); c.lineTo(right, y); c.stroke()
            c.fillStyle = chart.muted
            c.fillText(String(Math.round(hi * (steps - j) / steps)), 2, y + 5)
        }

        // 横轴：4 个文本标签（起、1/3、2/3、止），夹在绘图区内不被裁掉。
        c.textAlign = "center"
        for (let j = 0; j <= 3; ++j) {
            const t = start + span * j / 3
            c.fillStyle = chart.muted
            c.fillText(chart.axisLabel(t),
                       Math.min(right - 18 * u, Math.max(left + 18 * u, px(t))),
                       height - 7 * u)
        }
        c.textAlign = "left"

        c.save(); c.beginPath(); c.rect(left, top, right - left, bottom - top); c.clip()
        for (let i = 0; i < points.length; i++) {
            const p = points[i], x = px(p.t), y = py(p.v)
            if (i > 0) {
                const prev = points[i - 1]
                if (Number(p.t) - Number(prev.t) <= chart.stepMs * 1.5) {
                    c.strokeStyle = chart.accent
                    c.lineWidth = Math.max(2, 2.5 * u)
                    c.beginPath(); c.moveTo(px(prev.t), py(prev.v)); c.lineTo(x, y); c.stroke()
                }
            }
            c.fillStyle = chart.accent
            c.beginPath(); c.arc(x, y, Math.max(2.5, 3 * u), 0, Math.PI * 2); c.fill()
        }
        c.restore()
    }
}
