import QtQuick

// 极轻量性能监控浮层（HUD）。
//
// 数据来自 C++ 的 performanceMonitor：开关关闭时它一个定时器都不跑，
// 这里只有三个 Text 的绑定，没有图片、没有阴影、没有模糊。
//
// 根 Item 铺满整个内容区，面板自己在里面按四个角定位；
// 整个浮层没有 MouseArea，`enabled: false` 再兜一层：
// 压在标题或按钮上时，点击照样落到下面，不会把操作挡住。
Item {
    id: hud
    objectName: "performanceOverlay"

    readonly property var monitor: (typeof performanceMonitor !== "undefined") ? performanceMonitor : null
    readonly property bool on: monitor !== null && monitor.enabled

    visible: on
    enabled: false
    z: 60000

    readonly property bool large: on && monitor.size === "large"
    readonly property string corner: on ? monitor.corner : "tl"
    readonly property bool gpuRow: on && monitor.gpuAvailable
    readonly property int pad: large ? 10 : 6
    readonly property int textSize: large ? 17 : 13
    readonly property color ink: "#dbe9f6"
    readonly property color dim: "#9fb6ca"

    readonly property string cpuText: {
        if (!on)
            return ""
        const mhz = monitor.cpuMHz
        const freq = mhz >= 1000 ? (mhz / 1000).toFixed(2) + "G"
                                 : mhz > 0 ? mhz + "M" : "—"
        return freq + "  " + monitor.cpuPercent + "%"
    }
    readonly property string gpuValue: {
        if (!gpuRow)
            return ""
        return monitor.gpuText !== "" ? monitor.gpuText : "—"
    }
    readonly property string memValue: on ? (monitor.memPercent + "%  " + monitor.memText) : ""

    Rectangle {
        id: panel
        width: table.implicitWidth + hud.pad * 2
        height: table.implicitHeight + hud.pad * 2
        radius: Theme.shapeSmall
        // 压在「应用」标题上时要读得清：0.72 的深底，下面那层只剩轮廓。
        color: Qt.rgba(0.02, 0.05, 0.09, 0.82)
        border.color: Qt.rgba(0.43, 0.6, 0.73, 0.55)
        border.width: 1

        x: (hud.corner === "tr" || hud.corner === "br") ? hud.width - width - Theme.gap : Theme.gap
        y: (hud.corner === "bl" || hud.corner === "br") ? hud.height - height - Theme.gap : Theme.gap

        Row {
            id: table
            x: hud.pad
            y: hud.pad
            spacing: hud.large ? 10 : 7

            // 左列标签：三行同一宽度，右列数字才会对齐。
            Column {
                spacing: 0
                Text {
                    text: "CPU"
                    color: hud.dim
                    font.pixelSize: hud.textSize
                }
                Text {
                    visible: hud.gpuRow
                    text: "GPU"
                    color: hud.dim
                    font.pixelSize: hud.textSize
                }
                Text {
                    text: I18n.t("内存")
                    color: hud.dim
                    font.pixelSize: hud.textSize
                }
            }
            Column {
                spacing: 0
                Text {
                    text: hud.cpuText
                    color: hud.ink
                    font.pixelSize: hud.textSize
                }
                Text {
                    visible: hud.gpuRow
                    text: hud.gpuValue
                    color: hud.ink
                    font.pixelSize: hud.textSize
                }
                Text {
                    text: hud.memValue
                    color: hud.ink
                    font.pixelSize: hud.textSize
                }
            }
        }
    }
}
