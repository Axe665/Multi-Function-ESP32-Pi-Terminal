import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "WeatherMath.js" as WeatherMath

// 天气：一个内置应用页（section 14），与「时间」同级。
//
// 边界（与作者约定一致）：
// - 本文件只负责界面；地点、数据源、缓存与网络请求都归 WeatherEngine.qml
//   （在 Main 实例化一次），设置页的「天气」分区与这里看到的是同一份状态。
// - 左右双栏在可用宽度 >= 760 * uiScale 时生效；短屏不降级为单栏，正文在卡片内部滚动。
// - 不在页面里直接发请求，也不伪造数据：无数据时显示「暂无数据」，失败时显示原因，
//   有缓存时标注「缓存」与上次更新时间。
// - 数据源顺序、OpenWeather Key、自定义 API、刷新间隔、单位都在设置页；页面上只保留
//   一个刷新按钮与地点切换，避免把设置项塞进主界面。

Item {
    id: root
    objectName: "weatherToolsPage"

    property bool active: false
    property real uiScale: 1
    property var weatherEngine: null
    // 复用宿主已有的 FloatingKeyboard：这里只负责「请宿主打开键盘」。
    signal keyboardRequested()
    // 走宿主的 announce()：新主线的 TTS 引擎（flite 单文件声库）按设置里的音色播报。
    signal announceRequested(string text)

    readonly property var engine: weatherEngine
    readonly property var place: engine ? engine.place : null
    readonly property var current: engine ? engine.current : null
    readonly property var hourly: engine ? engine.hourly : []
    readonly property var daily: engine ? engine.daily : []
    readonly property var sourceMeta: {
        const units = engine ? engine.units : "metric"
        return {
            units: units,
            tempSuffix: WeatherMath.normalizeUnits(units) === "imperial" ? "°F" : "°C"
        }
    }
    readonly property int offsetSeconds: engine ? engine.utcOffsetSeconds : 0
    readonly property bool hasData: engine ? engine.hasData : false

    // 七天温度条：以本周最低/最高为 0..1 的映射基准（单位随数据源）。
    readonly property real weekMin: {
        let value = Infinity
        for (const day of root.daily) value = Math.min(value, WeatherMath.num(day.min))
        return isFinite(value) ? value : 0
    }
    readonly property real weekMax: {
        let value = -Infinity
        for (const day of root.daily) value = Math.max(value, WeatherMath.num(day.max))
        return isFinite(value) ? value : 1
    }
    function dayStartFrac(day) {
        const span = Math.max(1, root.weekMax - root.weekMin)
        return Math.max(0, Math.min(1, (WeatherMath.num(day.min) - root.weekMin) / span))
    }
    function dayEndFrac(day) {
        const span = Math.max(1, root.weekMax - root.weekMin)
        return Math.max(0, Math.min(1, (WeatherMath.num(day.max) - root.weekMin) / span))
    }

    // 页面设置已收编进「设置 → 天气」：本页不再有齿轮，也没有设置层。
    // 数据源、Key、刷新与单位都在设置应用里改，天气页只留刷新与地点切换。

    // 与时间页同一断点：760 * uiScale，不看高度。
    readonly property bool twoPane: width >= 760 * uiScale
    // 左右栏接近等宽：右栏原来明显更宽，整页视觉重心偏右。
    readonly property real leftPaneWidth: Math.max(240 * uiScale, Math.min(560, width * 0.47))
    // 短屏（800×480 预览）也留得住指标行：字号跟着高度收一档，宽屏不变。
    readonly property real bigTempFont: Math.min(72 * uiScale,
                                                 Math.max(40 * uiScale, Math.min(width / 9, height * 0.13)))

    // ------------------------------------------------------------ 看板状态
    // 0 = 概览（实况 + 24h 曲线 + 指标 + 空气质量），1 = 预报（7 天全行）。
    property int viewIndex: 0
    readonly property var today: root.daily.length > 0 ? root.daily[0] : null
    readonly property int placeIndexNow: root.engine ? root.engine.placeIndex : -1
    readonly property string updatedText: root.engine ? root.engine.updatedLabel : ""
    // 未来 2 小时降水概率（hourly 前两条取最大；都没有就 -1，界面据此隐藏）。
    readonly property real nextTwoHoursPop: {
        if (!root.hourly || root.hourly.length === 0) return -1
        let pop = -1
        const count = Math.min(2, root.hourly.length)
        for (let i = 0; i < count; ++i)
            pop = Math.max(pop, WeatherMath.num(root.hourly[i].pop, -1))
        return pop
    }
    readonly property var airQuality: root.engine ? root.engine.airQuality : null
    readonly property string aqiText: {
        if (!root.airQuality || !isFinite(root.airQuality.aqi)) return ""
        const level = WeatherMath.aqiLevel(root.airQuality.aqi)
        return root.airQuality.aqi + " " + I18n.t(level.label)
    }
    readonly property string aqiTone: root.airQuality
                                     ? WeatherMath.aqiLevel(root.airQuality.aqi).tone : "normal"
    // 日出日落：daily 给的是地点本地时间字符串解析出的 epoch，缺字段时整条隐藏。
    readonly property double sunriseMs: root.today ? WeatherMath.num(root.today.sunrise, NaN) : NaN
    readonly property double sunsetMs: root.today ? WeatherMath.num(root.today.sunset, NaN) : NaN
    readonly property bool sunAvailable: isFinite(root.sunriseMs) && isFinite(root.sunsetMs)
                                         && root.sunriseMs > 0 && root.sunsetMs > root.sunriseMs
    readonly property real sunProgress: {
        if (!root.sunAvailable) return 0
        const now = root.nowTick > 0 ? root.nowTick : Date.now()
        return Math.max(0, Math.min(1, (now - root.sunriseMs)
                                  / Math.max(1, root.sunsetMs - root.sunriseMs)))
    }
    function sunText(ts) {
        return isFinite(ts) && ts > 0 ? WeatherMath.formatHm(ts, root.offsetSeconds) : "--:--"
    }
    // 每分钟推一次「现在」：日出日落进度条靠它刷新，看板页不需要 10Hz。
    property double nowTick: Date.now()
    Timer {
        interval: 60000
        running: root.active
        repeat: true
        onTriggered: root.nowTick = Date.now()
    }

    // 指标格取不到值就留「--」：气压 0 hPa 比没有更误导。
    function metricValue(key) {
        const cur = root.current
        if (!cur) return "--"
        if (key === "uv") {
            const uv = WeatherMath.num(cur.uvIndex, NaN)
            return isFinite(uv) ? (uv.toFixed(1) + " " + root.uvLevel(uv)) : "--"
        }
        if (key === "pressure") {
            const p = WeatherMath.num(cur.pressure, NaN)
            return isFinite(p) ? (Math.round(p) + " hPa") : "--"
        }
        if (key === "visibility") {
            // Open-Meteo 的 visibility 单位是米，界面按公里显示。
            const v = WeatherMath.num(cur.visibility, NaN)
            return isFinite(v) ? ((v / 1000).toFixed(1) + " km") : "--"
        }
        if (key === "dew") {
            const d = WeatherMath.num(cur.dewPoint, NaN)
            return isFinite(d) ? WeatherMath.tempWithUnit(d, root.sourceMeta.units) : "--"
        }
        return "--"
    }

    function uvLevel(uv) {
        if (uv < 3) return I18n.t("弱")
        if (uv < 6) return I18n.t("中等")
        if (uv < 8) return I18n.t("强")
        if (uv < 11) return I18n.t("很强")
        return I18n.t("极强")
    }

    // 今天/明天用词，其余给日期；用索引而不是日期字符串，免得受时区解析影响。
    function dayLabel(day, index) {
        if (index === 0) return I18n.t("今天")
        if (index === 1) return I18n.t("明天")
        if (!day || !isFinite(day.t)) return ""
        const d = new Date(day.t)
        return (d.getMonth() + 1) + "/" + d.getDate()
    }

    readonly property string statusText: {
        if (!root.engine) return I18n.t("天气组件不可用")
        if (root.engine.loading) return I18n.t("正在刷新…")
        if (root.engine.error !== "") return root.engine.error
        if (!root.hasData) return I18n.t("暂无数据，点右上角刷新重试")
        return ""
    }

    property bool placeDialogOpen: false
    property string searchText: ""
    property string manualLat: ""
    property string manualLon: ""
    property string manualName: ""
    property string manualNotice: ""

    function openPlaceDialog() {
        placeDialogOpen = true
        manualNotice = ""
        if (engine) engine.clearSearch()
    }

    function closePlaceDialog() {
        placeDialogOpen = false
        if (engine) engine.clearSearch()
    }

    function submitManualPlace() {
        const lat = Number(manualLat)
        const lon = Number(manualLon)
        if (!isFinite(lat) || lat < -90 || lat > 90) {
            manualNotice = I18n.t("纬度需在 -90 到 90 之间")
            return
        }
        if (!isFinite(lon) || lon < -180 || lon > 180) {
            manualNotice = I18n.t("经度需在 -180 到 180 之间")
            return
        }
        const name = manualName.trim() !== "" ? manualName.trim()
                                              : lat.toFixed(2) + ", " + lon.toFixed(2)
        if (engine && engine.addPlace({ name: name, lat: lat, lon: lon, utcOffsetSeconds: 0 })) {
            manualLat = ""
            manualLon = ""
            manualName = ""
            manualNotice = ""
            closePlaceDialog()
        } else if (engine && engine.places.length >= engine.maxPlaces) {
            manualNotice = I18n.t("最多 8 个地点，先删除一个再添加")
        }
    }

    // 播报文案：实况 + 今日最低/最高 + 当前降水概率 + 未来 2 小时降水概率。
    // 只使用已完成的数据；没有数据时按钮禁用，不念占位符。
    function announceWeather() {
        if (!root.hasData || !root.current) return
        const units = root.sourceMeta.units
        const imperial = WeatherMath.normalizeUnits(units) === "imperial"
        const unitWord = imperial ? I18n.t("华氏度") : I18n.t("摄氏度")
        const temp = Math.round(WeatherMath.tempValue(root.current.temp, units))
        let text = (root.place ? root.place.name : "") + "，" + I18n.t("当前") + " " + temp + " " + unitWord
        text += "，" + I18n.t(WeatherMath.wmoText(root.current.code))
        const today = root.daily.length > 0 ? root.daily[0] : null
        if (today) {
            const low = Math.round(WeatherMath.tempValue(today.min, units))
            const high = Math.round(WeatherMath.tempValue(today.max, units))
            text += "。" + I18n.t("今天最低") + " " + low + " " + unitWord
                    + "，" + I18n.t("最高") + " " + high + " " + unitWord
        }
        if (WeatherMath.num(root.current.pop, -1) >= 0)
            text += "，" + I18n.t("降水概率") + " " + Math.round(root.current.pop) + "%"
        if (root.hourly.length >= 2) {
            let pop = -1
            for (let i = 0; i < 2; ++i) pop = Math.max(pop, WeatherMath.num(root.hourly[i].pop, -1))
            if (pop >= 0)
                text += "。" + I18n.t("未来 2 小时") + " " + I18n.t("降水概率") + " " + Math.round(pop) + "%"
        }
        root.announceRequested(text)
    }

    function updatedLabel() {
        if (!engine || !engine.hasData) return ""
        const time = WeatherMath.formatHm(engine.model.fetchedAt, offsetSeconds)
        // 三态：新鲜 → 「更新于」；用缓存 → 「缓存」；缓存超过 6 小时 → 「缓存已过期」。
        // 过期只是标签变化，数据照常显示，不删也不伪造。
        if (engine.cacheExpired) return I18n.t("缓存已过期 ") + time
        return (engine.stale ? I18n.t("缓存 ") : I18n.t("更新于 ")) + time
    }

    // ------------------------------------------------------------ 看板布局
    //
    // 2026-12 重做。两条硬约束：
    //   1) 不用 ColumnLayout/RowLayout 排整页 —— 它们和「看板」这种
    //      「宽度决定指纹、高度由内容决定」的结构会互相推，Qt 报 polish loop
    //      （实测整窗黑屏 + 日志刷屏）。这里统一用 Column + anchors。
    //   2) 不再有卡片底板：设置页那套「圆角卡片包住行」在看板页等于用面积换装饰。
    //
    // 结构：工具条 → 概览|预报 分段 → 内容。整页可纵向滚动，内容多也不会被裁。
    Flickable {
        id: boardScroll
        anchors.fill: parent
        contentWidth: width
        contentHeight: board.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick

        Column {
            id: board
            width: boardScroll.width
            spacing: Theme.gap / 2

            // ---- 工具条：地点 + 更新时间 + 动作 ----
            Item {
                width: parent.width
                height: Theme.hit

                CarText {
                    id: placeName
                    anchors.left: parent.left
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(implicitWidth, parent.width * 0.32)
                    text: root.place ? root.place.name : "--"
                    fontPixelSize: Theme.fontGroup
                    elide: Text.ElideRight
                    maximumLineCount: 1
                }
                CarText {
                    id: updatedLabel
                    anchors.left: placeName.right
                    anchors.leftMargin: Theme.gap / 2
                    anchors.verticalCenter: parent.verticalCenter
                    visible: root.updatedText !== ""
                    text: root.updatedText
                    fontPixelSize: Theme.fontLabel
                    subdued: true
                    maximumLineCount: 1
                }

                Row {
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 4
                    // 多地点快切：一个地点时这一排自然为空。
                    Repeater {
                        model: root.engine ? root.engine.places : []
                        delegate: Rectangle {
                            required property var modelData
                            required property int index
                            visible: root.engine ? root.engine.places.length > 1 : false
                            anchors.verticalCenter: parent ? parent.verticalCenter : undefined
                            width: placeChip.implicitWidth + Theme.gap / 2
                            height: 28
                            radius: height / 2
                            color: index === root.placeIndexNow ? Theme.accent : Theme.surfaceContainerHigh
                            CarText {
                                id: placeChip
                                anchors.centerIn: parent
                                text: modelData ? String(modelData.name) : ""
                                fontPixelSize: Theme.fontLabel
                                color: index === root.placeIndexNow ? Theme.accentInk
                                                                    : Theme.onSurfaceVariant
                            }
                            MouseArea {
                                anchors.fill: parent
                                onClicked: if (root.engine) root.engine.placeIndex = index
                            }
                        }
                    }
                    IconButton {
                        objectName: "weatherPlaceButton"
                        // 图标集里没有 place/location_on，用 public（地球）表达
                        // 「切换地点」；原值渲染成占位方块（实测截图是拼图状）。
                        iconName: "public"
                        label: I18n.t("切换地点")
                        enabled: root.engine !== null
                        onClicked: root.openPlaceDialog()
                    }
                    IconButton {
                        objectName: "weatherAnnounceButton"
                        iconName: "volume_up"
                        label: I18n.t("播报天气")
                        enabled: root.hasData
                        onClicked: root.announceWeather()
                    }
                    IconButton {
                        objectName: "weatherRefreshButton"
                        iconName: "refresh"
                        label: I18n.t("刷新天气")
                        enabled: root.engine !== null && !root.engine.loading
                        onClicked: if (root.engine) root.engine.refreshManually()
                    }
                }
            }

            // ---- 概览 / 预报 ----
            Row {
                width: parent.width
                height: 32
                spacing: 6
                Repeater {
                    model: [I18n.t("概览"), I18n.t("预报")]
                    delegate: Rectangle {
                        required property var modelData
                        required property int index
                        width: segLabel.implicitWidth + Theme.gap
                        height: 32
                        radius: height / 2
                        color: root.viewIndex === index ? Theme.accent : Theme.surfaceContainerHigh
                        CarText {
                            id: segLabel
                            anchors.centerIn: parent
                            text: String(modelData)
                            fontPixelSize: Theme.fontState
                            color: root.viewIndex === index ? Theme.accentInk : Theme.onSurfaceVariant
                        }
                        MouseArea {
                            anchors.fill: parent
                            onClicked: root.viewIndex = index
                        }
                    }
                }
            }

            // ===================== 概览 =====================
            Column {
                width: parent.width
                visible: root.viewIndex === 0
                spacing: Theme.gap / 2

                // 日出日落进度
                Item {
                    width: parent.width
                    height: 30 * root.uiScale
                    visible: root.sunAvailable
                    CarText {
                        id: riseLabel
                        anchors.left: parent.left
                        anchors.verticalCenter: parent.verticalCenter
                        text: I18n.t("日出") + " " + root.sunText(root.sunriseMs)
                        fontPixelSize: Theme.fontLabel
                        subdued: true
                    }
                    CarText {
                        id: setLabel
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        text: I18n.t("日落") + " " + root.sunText(root.sunsetMs)
                        fontPixelSize: Theme.fontLabel
                        subdued: true
                    }
                    Rectangle {
                        anchors.left: riseLabel.right
                        anchors.right: setLabel.left
                        anchors.leftMargin: Theme.gap / 2
                        anchors.rightMargin: Theme.gap / 2
                        anchors.verticalCenter: parent.verticalCenter
                        height: 4
                        radius: 2
                        color: Theme.outlineVariant
                        Rectangle {
                            width: Math.max(0, Math.min(1, root.sunProgress)) * parent.width
                            height: parent.height
                            radius: parent.radius
                            color: Theme.accent
                        }
                    }
                }

                // 大温度 + 天气 + 图标
                Item {
                    width: parent.width
                    height: Math.max(64 * root.uiScale, root.bigTempFont * 1.15)
                    CarText {
                        objectName: "weatherTemperature"
                        anchors.left: parent.left
                        anchors.top: parent.top
                        fontPixelSize: root.bigTempFont
                        maximumLineCount: 1
                        text: root.hasData && root.current
                              ? WeatherMath.tempNumberText(root.current.temp, root.sourceMeta.units)
                              : "--"
                    }
                    CarText {
                        id: tempSuffix
                        anchors.left: parent.left
                        anchors.top: parent.top
                        anchors.topMargin: (root.hasData && root.current
                                            ? tempNumber.implicitWidth : 0) + 2
                        text: root.sourceMeta.tempSuffix
                        fontPixelSize: Theme.fontStrong
                        subdued: true
                    }
                    CarText {
                        id: tempNumber
                        visible: false
                        fontPixelSize: root.bigTempFont
                        text: root.hasData && root.current
                              ? WeatherMath.tempNumberText(root.current.temp, root.sourceMeta.units) : "--"
                    }
                    Column {
                        anchors.left: parent.left
                        anchors.leftMargin: Math.min(parent.width * 0.55,
                                                    tempNumber.implicitWidth * 1.35 + Theme.gap * 3)
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 2
                        CarText {
                            text: root.hasData && root.current
                                  ? I18n.t(WeatherMath.wmoText(root.current.code)) : ""
                            fontPixelSize: Theme.fontState
                            maximumLineCount: 1
                            elide: Text.ElideRight
                            width: parent.width
                        }
                        CarText {
                            visible: root.today !== null
                            text: root.today
                                  ? (I18n.t("最高") + " "
                                     + WeatherMath.tempWithUnit(root.today.max, root.sourceMeta.units)
                                     + "  " + I18n.t("最低") + " "
                                     + WeatherMath.tempWithUnit(root.today.min, root.sourceMeta.units))
                                  : ""
                            fontPixelSize: Theme.fontLabel
                            subdued: true
                        }
                    }
                    MaterialIcon {
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        width: 52 * root.uiScale
                        height: width
                        name: root.hasData && root.current
                              ? WeatherMath.wmoIcon(root.current.code, root.current.isDay) : "wb_cloudy"
                        tint: Theme.accent
                    }
                }

                // 24 小时温度曲线
                Canvas {
                    id: curveCanvas
                    width: parent.width
                    height: 120 * root.uiScale
                    visible: root.hourly.length >= 2
                    property int revision: 0
                    Connections {
                        target: root
                        function onHourlyChanged() { curveCanvas.revision++; curveCanvas.requestPaint() }
                    }
                    onRevisionChanged: requestPaint()
                    onWidthChanged: requestPaint()
                    onHeightChanged: requestPaint()
                    onPaint: {
                        const ctx = getContext("2d")
                        ctx.reset()
                        const rows = root.hourly
                        if (!rows || rows.length < 2) return
                        let lo = Infinity, hi = -Infinity
                        for (let i = 0; i < rows.length; ++i) {
                            const v = WeatherMath.tempValue(rows[i].temp, root.sourceMeta.units)
                            if (!isFinite(v)) continue
                            lo = Math.min(lo, v); hi = Math.max(hi, v)
                        }
                        if (!isFinite(lo) || !isFinite(hi)) return
                        if (hi - lo < 1) hi = lo + 1
                        const top = 20, bottom = 6
                        const usable = Math.max(1, height - top - bottom)
                        const stepX = width / Math.max(1, rows.length - 1)
                        ctx.lineWidth = 2
                        ctx.strokeStyle = Theme.accent
                        ctx.beginPath()
                        for (let i = 0; i < rows.length; ++i) {
                            const v = WeatherMath.tempValue(rows[i].temp, root.sourceMeta.units)
                            const y = top + usable - (v - lo) / (hi - lo) * usable
                            if (i === 0) ctx.moveTo(0, y); else ctx.lineTo(i * stepX, y)
                        }
                        ctx.stroke()
                        ctx.fillStyle = Theme.onSurfaceVariant
                        ctx.font = String(Math.round(11 * root.uiScale)) + "px sans-serif"
                        ctx.textAlign = "center"
                        // 首尾标签往内收：x=0 时文字居中会被裁掉一半（实测「23°」变「3°」）。
                        for (let i = 0; i < rows.length; i += 2) {
                            const v = WeatherMath.tempValue(rows[i].temp, root.sourceMeta.units)
                            const y = top + usable - (v - lo) / (hi - lo) * usable
                            const x = Math.min(width - 16, Math.max(16, i * stepX))
                            ctx.fillText(Math.round(v) + "°", x, y - 6)
                        }
                    }
                }

                // 指标格：紫外线 / 气压 / 能见度 / 露点
                Row {
                    width: parent.width
                    height: 54 * root.uiScale
                    Repeater {
                        model: [
                            { key: "uv", label: I18n.t("紫外线") },
                            { key: "pressure", label: I18n.t("气压") },
                            { key: "visibility", label: I18n.t("能见度") },
                            { key: "dew", label: I18n.t("露点") }
                        ]
                        delegate: Column {
                            required property var modelData
                            width: parent.width / 4
                            spacing: 0
                            anchors.verticalCenter: parent.verticalCenter
                            CarText {
                                text: modelData.label
                                fontPixelSize: Theme.fontLabel
                                subdued: true
                            }
                            CarText {
                                text: root.metricValue(modelData.key)
                                fontPixelSize: Theme.fontState
                                maximumLineCount: 1
                                elide: Text.ElideRight
                                width: parent.width
                            }
                        }
                    }
                }

                // 空气质量（拿不到就整行不占位）
                Row {
                    width: parent.width
                    height: 28
                    visible: root.airQuality !== null
                    spacing: Theme.gap / 2
                    anchors.verticalCenter: undefined
                    CarText {
                        anchors.verticalCenter: parent.verticalCenter
                        text: I18n.t("空气质量")
                        fontPixelSize: Theme.fontLabel
                        subdued: true
                    }
                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        width: aqiLabel.implicitWidth + Theme.gap / 2
                        height: 24
                        radius: height / 2
                        color: "transparent"
                        border.width: 1
                        border.color: root.aqiTone === "bad" ? Theme.danger
                                     : root.aqiTone === "warn" ? Theme.warning : Theme.accent
                        CarText {
                            id: aqiLabel
                            anchors.centerIn: parent
                            text: root.aqiText
                            fontPixelSize: Theme.fontLabel
                            color: root.aqiTone === "bad" ? Theme.danger
                                 : root.aqiTone === "warn" ? Theme.warning : Theme.accent
                        }
                    }
                    CarText {
                        anchors.verticalCenter: parent.verticalCenter
                        text: root.airQuality && isFinite(root.airQuality.pm25)
                              ? ("PM2.5 " + Math.round(root.airQuality.pm25) + " μg/m³") : ""
                        fontPixelSize: Theme.fontLabel
                        subdued: true
                    }
                }

                // 未来 2 小时降水概率：旧版实况卡片底部有这一行，重排时漏搬回来了。
                CarText {
                    width: parent.width
                    visible: root.nextTwoHoursPop >= 0
                    text: I18n.t("未来 2 小时") + " " + I18n.t("降水概率") + " "
                          + Math.round(root.nextTwoHoursPop) + "%"
                          + (root.today
                             ? "  " + WeatherMath.tempNumberText(root.today.min, root.sourceMeta.units)
                               + "°~" + WeatherMath.tempNumberText(root.today.max, root.sourceMeta.units) + "°"
                             : "")
                    fontPixelSize: Theme.fontLabel
                    subdued: true
                    maximumLineCount: 1
                    elide: Text.ElideRight
                }
            }

            // ===================== 预报：7 天全行 =====================
            Column {
                width: parent.width
                visible: root.viewIndex === 1
                spacing: 0

                Repeater {
                    model: root.daily
                    delegate: Item {
                        required property var modelData
                        required property int index
                        width: board.width
                        // 7 行要铺满一屏（1024×600 下 44 会留下半屏空白）。
                        height: 56 * root.uiScale
                        Rectangle {
                            visible: index > 0
                            anchors.top: parent.top
                            anchors.left: parent.left
                            anchors.right: parent.right
                            height: 1
                            color: Theme.outlineVariant
                            opacity: 0.5
                        }
                        CarText {
                            id: dayName
                            anchors.left: parent.left
                            anchors.verticalCenter: parent.verticalCenter
                            width: 76 * root.uiScale
                            text: root.dayLabel(modelData, index)
                            fontPixelSize: Theme.fontState
                            maximumLineCount: 1
                            elide: Text.ElideRight
                        }
                        MaterialIcon {
                            id: dayIcon
                            anchors.left: dayName.right
                            anchors.leftMargin: Theme.gap / 2
                            anchors.verticalCenter: parent.verticalCenter
                            width: 22 * root.uiScale
                            height: width
                            name: WeatherMath.wmoIcon(modelData.code, true)
                            tint: Theme.accent
                        }
                        Item {
                            anchors.left: dayIcon.right
                            anchors.leftMargin: Theme.gap
                            anchors.right: dayLow.left
                            anchors.rightMargin: Theme.gap
                            anchors.verticalCenter: parent.verticalCenter
                            height: 6
                            Rectangle {
                                anchors.fill: parent
                                radius: 3
                                color: Theme.outlineVariant
                                Rectangle {
                                    x: root.dayStartFrac(modelData) * parent.width
                                    width: Math.max(6, (root.dayEndFrac(modelData)
                                                        - root.dayStartFrac(modelData)) * parent.width)
                                    height: parent.height
                                    radius: parent.radius
                                    color: Theme.accent
                                }
                            }
                        }
                        CarText {
                            id: dayLow
                            anchors.right: dayHigh.left
                            anchors.rightMargin: Theme.gap / 2
                            anchors.verticalCenter: parent.verticalCenter
                            text: WeatherMath.tempNumberText(modelData.min, root.sourceMeta.units)
                            fontPixelSize: Theme.fontLabel
                            subdued: true
                            width: 44 * root.uiScale
                            horizontalAlignment: Text.AlignRight
                        }
                        CarText {
                            id: dayHigh
                            anchors.right: dayPop.left
                            anchors.rightMargin: Theme.gap
                            anchors.verticalCenter: parent.verticalCenter
                            text: WeatherMath.tempNumberText(modelData.max, root.sourceMeta.units)
                            fontPixelSize: Theme.fontLabel
                            width: 44 * root.uiScale
                            horizontalAlignment: Text.AlignRight
                        }
                        CarText {
                            id: dayPop
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            width: 128 * root.uiScale
                            horizontalAlignment: Text.AlignRight
                            text: (isFinite(modelData.precipSum) && modelData.precipSum > 0
                                   ? modelData.precipSum.toFixed(1) + " mm " : "")
                                  + (WeatherMath.num(modelData.pop, -1) >= 0
                                     ? Math.round(modelData.pop) + "%" : "")
                            fontPixelSize: Theme.fontLabel
                            subdued: true
                            maximumLineCount: 1
                            elide: Text.ElideRight
                        }
                    }
                }
            }

            // 状态行只在无数据 / 出错 / 刷新中出现。
            CarText {
                width: parent.width
                visible: root.statusText !== ""
                text: root.statusText
                fontPixelSize: Theme.fontLabel
                color: root.engine && root.engine.error !== "" ? Theme.warning
                                                               : Theme.onSurfaceVariant
                wrapMode: Text.Wrap
            }
        }
    }

    // ------------------------------------------------------------ 地点弹层
    Item {
        id: placeOverlay
        objectName: "weatherPlaceDialog"
        anchors.fill: parent
        visible: root.placeDialogOpen
        z: 50

        Rectangle {
            anchors.fill: parent
            color: "#99040b14"
            MouseArea { anchors.fill: parent; onClicked: root.closePlaceDialog() }
        }

        Rectangle {
            id: placeCard
            anchors.centerIn: parent
            width: Math.min(root.width - Theme.gap * 2, 560 * root.uiScale)
            // 内容少时按内容高，内容多时封顶 620 并在卡片内滚动：避免空弹层留一大片空白。
            height: Math.min(root.height - Theme.gap * 2,
                             Math.min(620 * root.uiScale,
                                      dialogBody.implicitHeight + 48 * root.uiScale + Theme.gap * 4))
            radius: Theme.shapeLarge
            // 浮层用比页面背景亮一档的表面，而不是设置页那种浅色卡片：
            // 看板页里它应该像「从上面浮起来的一块」，不是又一张设置卡。
            color: Theme.surfaceContainerHigh
            border.color: Theme.outline
            border.width: 1
            clip: true

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: Theme.gap
                spacing: Theme.gap / 2

                RowLayout {
                    Layout.fillWidth: true
                    CarText { Layout.fillWidth: true; heading: true; text: I18n.t("地点") }
                    IconButton { iconName: "close"; label: I18n.t("关闭"); onClicked: root.closePlaceDialog() }
                }

                Flickable {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    contentWidth: width
                    contentHeight: dialogBody.implicitHeight
                    boundsBehavior: Flickable.StopAtBounds

                    ColumnLayout {
                        id: dialogBody
                        width: parent.width
                        spacing: Theme.gap / 2

                        Repeater {
                            model: root.engine ? root.engine.places : []
                            delegate: RowLayout {
                                required property var modelData
                                required property int index
                                Layout.fillWidth: true
                                CarText {
                                    Layout.fillWidth: true
                                    maximumLineCount: 1
                                    elide: Text.ElideRight
                                    text: WeatherMath.placeLabel(modelData)
                                }
                                CarText {
                                    visible: root.engine && root.engine.placeIndex === index
                                    fontPixelSize: Theme.fontCaption
                                    color: Theme.accent
                                    text: I18n.t("当前")
                                }
                                IconButton {
                                    // 单行切换是动作、不是表单提交：按设计规范用图标。
                                    iconName: "check"
                                    label: I18n.t("切换")
                                    enabled: root.engine !== null && root.engine.placeIndex !== index
                                    onClicked: {
                                        if (!root.engine) return
                                        root.engine.setPlaceIndex(index)
                                        root.closePlaceDialog()
                                    }
                                }
                                IconButton {
                                    iconName: "delete"
                                    label: I18n.t("删除地点")
                                    enabled: root.engine !== null && root.engine.places.length > 1
                                    onClicked: if (root.engine) root.engine.removePlace(index)
                                }
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            Layout.topMargin: Theme.gap / 2
                            CarField {
                                id: searchField
                                Layout.fillWidth: true
                                placeholderText: I18n.t("搜索城市，例如 珠海")
                                text: root.searchText
                                onTextChanged: root.searchText = text
                                // 只在「点输入框」时请求键盘：跟随焦点变化会在键盘关闭、焦点回弹时
                                // 再次触发，表现为键盘关了又开、关不掉（TimeTools 踩过同一个坑）。
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: { searchField.forceActiveFocus(); root.keyboardRequested() }
                                }
                                onAccepted: if (root.engine) root.engine.search(root.searchText)
                            }
                            IconButton {
                                iconName: "search"
                                label: root.engine && root.engine.searching ? I18n.t("搜索中…")
                                                                           : I18n.t("搜索")
                                enabled: root.engine !== null && !root.engine.searching
                                         && root.searchText.trim() !== ""
                                onClicked: if (root.engine) root.engine.search(root.searchText)
                            }
                        }

                        CarText {
                            Layout.fillWidth: true
                            visible: root.engine !== null && root.engine.searchError !== ""
                            wrapMode: Text.Wrap
                            color: Theme.warning
                            fontPixelSize: Theme.fontCaption
                            text: root.engine ? root.engine.searchError : ""
                        }

                        Repeater {
                            model: root.engine ? root.engine.searchResults : []
                            delegate: CarButton {
                                required property var modelData
                                Layout.fillWidth: true
                                text: WeatherMath.placeLabel(modelData) + "   "
                                      + Number(modelData.lat).toFixed(2) + ", " + Number(modelData.lon).toFixed(2)
                                onClicked: {
                                    if (!root.engine) return
                                    if (root.engine.addPlace(modelData)) root.closePlaceDialog()
                                    else if (root.engine.places.length >= root.engine.maxPlaces)
                                        root.manualNotice = I18n.t("最多 8 个地点，先删除一个再添加")
                                }
                            }
                        }

                        CarText {
                            Layout.fillWidth: true
                            Layout.topMargin: Theme.gap / 2
                            subdued: true
                            fontPixelSize: Theme.fontCaption
                            text: I18n.t("或手动输入经纬度")
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Theme.gap / 2
                            CarField {
                                id: manualLatField
                                Layout.preferredWidth: 100 * root.uiScale
                                placeholderText: I18n.t("纬度")
                                text: root.manualLat
                                inputMethodHints: Qt.ImhFormattedNumbersOnly
                                onTextChanged: root.manualLat = text
                                // 只在「点输入框」时请求键盘：跟随焦点变化会在键盘关闭、焦点回弹时
                                // 再次触发，表现为键盘关了又开、关不掉（TimeTools 踩过同一个坑）。
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: { manualLatField.forceActiveFocus(); root.keyboardRequested() }
                                }
                            }
                            CarField {
                                id: manualLonField
                                Layout.preferredWidth: 100 * root.uiScale
                                placeholderText: I18n.t("经度")
                                text: root.manualLon
                                inputMethodHints: Qt.ImhFormattedNumbersOnly
                                onTextChanged: root.manualLon = text
                                // 只在「点输入框」时请求键盘：跟随焦点变化会在键盘关闭、焦点回弹时
                                // 再次触发，表现为键盘关了又开、关不掉（TimeTools 踩过同一个坑）。
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: { manualLonField.forceActiveFocus(); root.keyboardRequested() }
                                }
                            }
                            CarField {
                                id: manualNameField
                                Layout.fillWidth: true
                                placeholderText: I18n.t("名称（可选）")
                                text: root.manualName
                                onTextChanged: root.manualName = text
                                // 只在「点输入框」时请求键盘：跟随焦点变化会在键盘关闭、焦点回弹时
                                // 再次触发，表现为键盘关了又开、关不掉（TimeTools 踩过同一个坑）。
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: { manualNameField.forceActiveFocus(); root.keyboardRequested() }
                                }
                            }
                            IconButton {
                                iconName: "add"
                                label: I18n.t("添加")
                                onClicked: root.submitManualPlace()
                            }
                        }
                        CarText {
                            Layout.fillWidth: true
                            visible: root.manualNotice !== ""
                            color: Theme.warning
                            fontPixelSize: Theme.fontCaption
                            wrapMode: Text.Wrap
                            text: root.manualNotice
                        }
                    }
                }
            }
        }
    }
}
