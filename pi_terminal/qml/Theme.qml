pragma Singleton
import QtQuick

QtObject {
    function textOn(background) {
        function linear(v){return v<=0.04045?v/12.92:Math.pow((v+0.055)/1.055,2.4)}
        const luminance=0.2126*linear(background.r)+0.7152*linear(background.g)+0.0722*linear(background.b)
        return luminance>0.179?"#000000":"#ffffff"
    }
    function blend(front,back,alpha){return Qt.rgba(front.r*alpha+back.r*(1-alpha),front.g*alpha+back.g*(1-alpha),front.b*alpha+back.b*(1-alpha),1)}
    // Logical pixels are dp. Never shrink fonts or hit targets below the floors.
    property real scaleFactor: 1
    readonly property real gap: 16 * scaleFactor
    readonly property real margin: 24 * scaleFactor
    readonly property real hit: Math.max(48, 64 * scaleFactor)
    readonly property real body: 18 * scaleFactor
    readonly property real title: 24 * scaleFactor
    readonly property real hero: 32 * scaleFactor
    // 像素语义的字号 token：CarText/CarButton 的 fontPixelSize 通道按逻辑像素渲染
    // （内部换算成 pt），与上面 pt 语义的 body/title/hero 是两条通道，不要混着写。
    // 时间页的说明文字、城市时间与读数都走这条通道，数值与原字号一一对应。
    // 像素语义字阶（2026-12 重定稿）：所有档位都带物理像素下限，
    // 1024×600（scaleFactor 0.75）下不允许再出现 9~13px 的文字。
    //   caption/label 14 ｜ desc 14.25 ｜ note 15.75 ｜ state 18 ｜ group 20
    // 上限随 scaleFactor 增长，大屏不会跟着变小。
    readonly property real fontCaption: Math.max(14, 12 * scaleFactor)
    readonly property real fontLabel: Math.max(14, 14 * scaleFactor)
    // 设置页字阶：分组 20 DemiBold > 行标题/状态 18 > 说明 14。
    // 分组是“块的名字”，比内容大一档；状态和行标题同级、靠颜色表达好坏。
    readonly property real fontGroup: Math.max(20, 20 * scaleFactor)
    readonly property real fontState: Math.max(18, 18 * scaleFactor)
    readonly property real fontDesc: Math.max(14, 17 * scaleFactor)
    // 应用页说明/副标题：比正文低一档，但不低于 14。
    readonly property real fontNote: Math.max(14, 21 * scaleFactor)
    readonly property real fontStrong: Math.max(18, 22 * scaleFactor)
    readonly property real fontDisplay: Math.max(20, 24 * scaleFactor)
    // 轮盘数字：比正文数字再大一档，手指滚动时看得清。
    readonly property real fontWheel: 34 * scaleFactor
    // 上面 4 档只用于应用页/弹窗；设置界面只用 fontGroup/fontState/fontDesc
    // （docs/design/settings-design-system.md §3.1），新代码不要交叉引用。
    readonly property real icon: 24 * scaleFactor
    readonly property real shapeSmall: 8 * scaleFactor
    readonly property real shapeMedium: 12 * scaleFactor
    readonly property real shapeLarge: 16 * scaleFactor
    readonly property real shapeExtraLarge: 28 * scaleFactor
    readonly property real shapeFull: 999 * scaleFactor
    readonly property color background: "#08121f"
    readonly property color surface: "#102238"
    readonly property color surfaceContainer: "#162b40"
    readonly property color surfaceContainerHigh: "#1d344a"
    readonly property color primaryContainer: "#16465a"
    readonly property color raised: "#203c56"
    readonly property color pressed: "#294965"
    readonly property color foreground: "#ffffff"
    readonly property color secondary: "#ffffff"
    readonly property color accent: "#85deff"
    readonly property color accentInk: "#081b29"
    readonly property color disabledSurface: "#182a3c"
    readonly property color disabledText: "#b6c8db"
    readonly property color danger: "#ffb4ab"
    readonly property color dangerContainer: "#8c1d18"
    readonly property color warning: "#ffdaa0"
    readonly property color outline: "#6e9abb"
    readonly property color outlineVariant: "#3b536a"
    // Pastel O1 品牌：取自助手 logo 的薄荷绿，只用于助手/品牌位，不替换全局 accent。
    readonly property color pastel: "#5ec9a0"
    readonly property color pastelSoft: "#a8e6cf"
    readonly property color pastelDeep: "#2f7d63"
    readonly property color pastelInk: "#0b1f18"
    readonly property string assistantName: "hyper 智能助手"

    // ---- M3 补充（2026-12-02 设置页重做）----
    // 预留档：截至 2026-12 全仓无引用，新菜单/动效直接取这里，不要再写魔法数。
    // 形状：M3 有 extra-small 4，原来缺这一档，菜单与标记只能从 8 起。
    readonly property real shapeExtraSmall: 4 * scaleFactor
    // 动效：统一出处。原来各页散着 180/190/240/260/320，都不在 M3 分档上。
    // 对应 M3 的 short4 / medium2 / long1，曲线用 emphasized cubic-bezier(0.2,0,0,1)。
    readonly property int durationShort4: 200
    readonly property int durationMedium2: 300
    readonly property int durationLong1: 450
    // 设置分类强调色：十色从原始亮色降饱和约 28%，
    // 在 surfaceContainer(#162b40) 上对比度均 ≥ 5.0，不跟 accent 抢视线。
    readonly property var categoryAccents: ({
        network:   "#61ade5",
        bluetooth: "#7d9fe8",
        display:   "#e6a663",
        // 补齐原来漏掉的四个分类：它们从没被登记过，左栏一直回落到
        // onSurfaceVariant 的灰蓝，和旁边彩色图标并排时像没加载完。
        personal:  "#cf9bd9",
        sound:     "#e79aa8",
        time:      "#76aae9",
        weather:   "#e9bb77",
        browser:   "#6ec6a6",
        user:      "#ada1f0",
        advice:    "#79c0a5",
        security:  "#4fa88f",
        data:      "#6fc0c9",
        developer: "#aadef1",
        devices:   "#d3b58e",
        about:     "#8fb8e8"
    })
    // M3 角色补充：原来 secondary 直接等于白色，tertiary/scrim/inverse 整套缺失。
    readonly property color secondaryContainer: "#243b52"
    readonly property color onSurfaceVariant: "#a8c0d4"
    readonly property color tertiary: "#c7b8ff"
    readonly property color scrim: "#000000"
    readonly property color inverseSurface: "#e6eef6"
    readonly property color inverseOnSurface: "#0b1a29"

    // ---- M3 语义角色别名（2026-12 重做）----
    // 旧名全部保留，新代码优先用角色名；两者同值，不引入第二套配色。
    readonly property color primary: accent
    readonly property color primaryInk: accentInk
    readonly property color surfaceInk: foreground
    readonly property color surfaceContainerLowest: "#0b1624"
    readonly property color surfaceContainerLow: surface
    readonly property color surfaceContainerHighest: raised
    readonly property color error: danger
    readonly property color errorInk: "#08121f"
    readonly property color errorContainer: dangerContainer
    readonly property color errorContainerInk: danger
    // M3 没有 warning 角色，这里给它配成一对，避免裸用浅黄当正文色。
    readonly property color caution: warning
    readonly property color cautionInk: "#08121f"

    // 8dp 间距体系：4 / 8 / 12 / 16 / 24 / 32。
    readonly property real space1: 4 * scaleFactor
    readonly property real space2: 8 * scaleFactor
    readonly property real space3: 12 * scaleFactor
    readonly property real space4: 16 * scaleFactor
    readonly property real space5: 24 * scaleFactor
    readonly property real space6: 32 * scaleFactor

    // M3 状态层：按下/悬停用叠层，不再切实色。
    readonly property real stateHover: 0.08
    readonly property real statePressed: 0.12
    readonly property real stateDragged: 0.16
    function stateLayer(base, opacity) {
        return Qt.rgba(base.r, base.g, base.b, opacity)
    }
    function over(base, layer, opacity) {
        return blend(layer, base, opacity)
    }

    // 动效：200/300/450，曲线 emphasized (0.2,0,0,1)。
    readonly property int motionShort: 200
    readonly property int motionMedium: 300
    readonly property int motionLong: 450
    readonly property var easingEmphasized: [0.2, 0.0, 0.0, 1.0]
}
