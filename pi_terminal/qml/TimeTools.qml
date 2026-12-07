import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "TimeMath.js" as TimeMath

// 时间：时钟 / 计时器 / 秒表 / 闹钟，一个内置应用页（section 12）。
//
// 边界（与作者约定一致）：
// - 本文件只负责界面；闹钟与计时器的运行状态归 AlarmEngine.qml（在 Main 实例化），
//   页面销毁后仍会计时与响铃。提示复用 Main.qml 已有的 notify()/announce()，
//   不新建全局 UI 层；渲染、模糊、主题、键盘与输入法实现均未改动。
// - 世界时钟的城市选择与偏移归 TimeSync.qml（同样在 Main 实例化）。时钟页只显示
//   列表与「管理城市」；校时入口与整点报时开关都在设置页的「时间与报时」分区，
//   这样双栏右栏不必再挤进半屏校时控件。
// - 闹钟、计时器预设、时钟样式通过 SystemTools 的 "time/" 前缀设置持久化；
//   秒表读数与计次刻意不持久化（恢复一个“还在跑”的秒表只会误导）。
// - 内置时区表不含夏令时规则；校时入口与状态在设置页的「时间与报时」，这里不再重复。
Item {
    id: root
    signal backRequested()
    objectName: "timeToolsPage"

    property bool active: false
    property real uiScale: 1
    // 表盘配色偏好（设置页「时间与报时」里选）：auto / light / dark。
    property string clockFace: "auto"
    // 时间格式：24 = 24 小时制，12 = 上午/下午。
    property string timeFormat: "24"
    readonly property bool clockAfternoon: TimeMath.isAfternoon(root.clockHour)

    // 接到宿主的既有通知横幅与语音播报（由 Main.qml 连接）。
    signal notifyRequested(string title, string message, bool important)
    signal announceRequested(string text)
    // 复用宿主已有的 FloatingKeyboard：这里只负责“请宿主打开键盘”。
    signal keyboardRequested()
    // 闹钟状态由 AlarmEngine 持有（页面销毁后仍计时）；为空时闹钟页给出提示。
    property var alarmEngine: null
    onAlarmEngineChanged: if (alarmEngine && alarmRingtone === "") alarmRingtone = alarmEngine.defaultRingtone
    // 离开时间页就停掉试听，避免声音跟着跑到别的应用里。
    onActiveChanged: if (!active && alarmEngine) alarmEngine.stopPreview()

    readonly property int tabClock: 0
    readonly property int tabTimer: 1
    readonly property int tabStopwatch: 2
    readonly property int tabAlarm: 3
    property int tab: 0

    // 默认就是双栏（类平板 UI）：只有真的窄到放不下才退回单栏（左栏在上、整页滚动）。
    // 断点 = 760 * uiScale，严格按作者唯一的缩放边界换算（autoScale ∈ [0.65, 1.4] ×
    // 界面比例 ∈ {1, 1.25, 1.5}，两者相乘就是 Theme.scaleFactor）：
    // 760 是 1.0 倍下的设计宽度，缩放后按同一比例要求可用宽度——于是各档位的相对容量
    // 一致，不会出现"缩小时反而更容易变单栏"。真机视口 ≈ 800 @ 0.75 需要 570，是双栏。
    // 不看高度：短屏同样是两栏，正文放不下就在卡片内部滚动。
    readonly property bool twoPane: width >= 760 * uiScale
    // 窄宽（建议面板展开时约 500）：世界时钟固定两列，标签段按剩余宽度收窄。
    readonly property bool compact: width < 600
    // 左栏下限跟着可用宽度走：原先固定 340 的下限在 560px 页面里会把右栏挤到 200px，
    // 右栏内容（管理城市、城市钟）直接被裁。宽屏仍是 clamp(340, 42%, 460)。
    readonly property real leftPaneWidth: Math.max(240 * uiScale, Math.min(460, width * 0.42))
    // 世界时钟卡片的可用宽度：由页面宽度推算，而不是去读网格自己的 width——
    // 「列数依赖自身宽度」的写法会让 GridLayout 与正文 ColumnLayout 互相推，
    // 首帧被 Qt 中止在两次迭代后，城市格子就会挤成一团。
    readonly property real worldCardWidth: Math.max(1, twoPane
                                                   ? width - leftPaneWidth - Theme.gap
                                                   : width)

    // 城市选择、同步到的偏移与校时线路状态都归 TimeSync.qml（Main 实例化一次），
    // 设置页的「时间与报时」分区与这里看到的是同一份状态；本页面只做显示与操作。
    property var timeSync: null
    readonly property var cities: timeSync ? timeSync.cities : []
    readonly property var cityCatalog: timeSync ? timeSync.catalog : []
    readonly property int maxCities: timeSync ? timeSync.maxCities : 8
    property bool editingCities: false
    // 城市数量到顶时就地提示一句，不弹全局层。
    property string cityNotice: ""
    readonly property var zoneOffsets: cities.map(function(city) {
        return timeSync ? timeSync.offsetOf(city.id) : city.offset
    })

    function toggleCity(id) {
        if (!timeSync) return
        const wasSelected = timeSync.hasZone(id)
        if (timeSync.toggleCity(id)) { cityNotice = ""; return }
        if (!wasSelected && timeSync.zones.length >= maxCities)
            cityNotice = I18n.t("最多 %1 个城市，先取消一个再添加。").arg(maxCities)
    }
    function hasCity(id) {
        return timeSync ? timeSync.hasZone(id) : false
    }
    // 管理城市子页：按 IANA 前缀分洲，搜索匹配中文名或时区 id。
    property string cityQuery: ""
    readonly property var cityRegions: [
        { id: "asia", title: "亚洲" },
        { id: "europe", title: "欧洲" },
        { id: "africa", title: "非洲" },
        { id: "america", title: "美洲" },
        { id: "oceania", title: "大洋洲" }
    ]
    function cityRegionId(id) {
        if (id.indexOf("Asia/") === 0) return "asia"
        if (id.indexOf("Europe/") === 0) return "europe"
        if (id.indexOf("Africa/") === 0) return "africa"
        if (id.indexOf("America/") === 0) return "america"
        if (id.indexOf("Australia/") === 0 || id.indexOf("Pacific/") === 0) return "oceania"
        return "other"
    }
    function cityMatches(entry) {
        const query = cityQuery.trim().toLowerCase()
        if (query === "") return true
        return entry.label.toLowerCase().indexOf(query) >= 0 ||
               entry.id.toLowerCase().indexOf(query) >= 0
    }
    function citiesInRegion(regionId) {
        return cityCatalog.filter(function(entry) {
            return cityRegionId(entry.id) === regionId && cityMatches(entry)
        })
    }
    readonly property var weekdayNames: ["星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"]

    // ------------------------------------------------------------------ clock

    property string clockTime: "00:00:00"
    property string clockDate: ""
    property string clockWeekday: ""
    property int localOffset: 0
    property int clockHour: 0
    property int clockMinute: 0
    property int clockSecond: 0
    property double cityTickMs: 0
    readonly property real clockFontPx: Math.max(24, Math.min(58 * uiScale, width / 8.4))
    // 用一个不显示的文本量出数字格宽：FontMetrics 的 advanceWidth() 是方法调用，
    // 放在绑定里不会随字号变化重新求值，会和真实渲染的宽度对不上。
    CarText {
        id: clockProbe
        visible: false
        maximumLineCount: 1
        fontPixelSize: root.clockFontPx
        text: "00"
    }
    readonly property real clockCellWidth: Math.ceil(clockProbe.implicitWidth + 4 * uiScale)

    // ------------------------------------------------------------------ world

    // ------------------------------------------------------------ 持久化设置

    property double timerSavedAt: 0
    // 初值 true：构造期的初值赋值不能先覆盖磁盘上的设置，见 TimeSync.qml。
    property bool loadingSettings: true
    // 删除时收干净编辑态：删的就是正在编辑那条 → 回新建态；删的是它前面的 →
    // 编号前移一位，继续编辑同一条。接引擎信号而不是 ListModel 的 countChanged，
    // 因为布局里的非可视 Connections 不可靠。
    Connections {
        target: root.alarmEngine
        function onAlarmRemoved(index) {
            if (!root.editingAlarm) return
            if (index === root.editingAlarmIndex) root.resetAlarmForm()
            else if (root.editingAlarmIndex > index) root.editingAlarmIndex -= 1
        }
    }

    Timer {
        id: timerSaveTimer
        interval: 400
        repeat: false
        onTriggered: root.persistTimerPreset()
    }

    function readSetting(key, fallback) {
        if (typeof systemTools === "undefined" || !systemTools ||
            typeof systemTools.settingsRead !== "function") return fallback
        return systemTools.settingsRead(key, fallback)
    }

    // 写失败只记一次日志，不阻塞交互；页面状态仍是本次会话的真值。
    function writeSetting(key, value) {
        if (typeof systemTools === "undefined" || !systemTools ||
            typeof systemTools.settingsWrite !== "function") return false
        return systemTools.settingsWrite(key, value)
    }

    function loadSettings() {
        loadingSettings = true
        const preset = readSetting("time/timer-preset", "0,5,0").split(",")
        timerHours = TimeMath.clamp(Number(preset[0]) || 0, 0, 23)
        timerMinutes = TimeMath.clamp(Number(preset[1]) || 0, 0, 59)
        timerSeconds = TimeMath.clamp(Number(preset[2]) || 0, 0, 59)
        // 历史上的轮盘抖动会把预设写成 0,0,0；0 时长没有可开始/可复位的目标，
        // 读回时回到默认 5 分钟，避免用户看到“开始/重置都没反应”。
        if (timerInputTotal() <= 0) {
            timerHours = 0
            timerMinutes = 5
            timerSeconds = 0
            persistTimerPreset()
        }
        if (alarmEngine) alarmEngine.resetTimer(timerInputTotal())
        loadingSettings = false
    }

    function persistTimerPreset() {
        writeSetting("time/timer-preset", timerHours + "," + timerMinutes + "," + timerSeconds)
    }

    function scheduleTimerPresetSave() {
        timerSavedAt = Date.now()
        timerSaveTimer.restart()
    }


    // -------------------------------------------------------------- countdown

    // 输入（时/分/秒）留在页面；运行状态归 AlarmEngine，页面关掉也会到点提示。
    property int timerHours: 0
    property int timerMinutes: 5
    property int timerSeconds: 0
    property int timerPresetMinutes: 0
    readonly property double timerTotalMs: TimeMath.hoursMinutesSecondsToMs(timerHours, timerMinutes, timerSeconds)
    readonly property bool timerRunning: alarmEngine ? alarmEngine.timerRunning : false
    readonly property bool timerFinished: alarmEngine ? alarmEngine.timerFinished : false
    readonly property double timerRemainingMs: alarmEngine ? alarmEngine.timerRemainingMs : timerTotalMs
    readonly property real timerProgress: timerTotalMs <= 0 ? 0 : TimeMath.clamp(1 - timerRemainingMs / timerTotalMs, 0, 1)
    readonly property string timerLabel: timerFinished ? I18n.t("计时结束") : TimeMath.formatCountdown(timerRemainingMs)

    // -------------------------------------------------------------- stopwatch

    property bool stopwatchRunning: false
    property double stopwatchStartedAtMs: 0
    property double stopwatchAccumMs: 0
    property double stopwatchElapsedMs: 0
    property var stopwatchLaps: []
    readonly property real stopwatchFontPx: Math.max(26, Math.min(54 * uiScale, width / 10))
    CarText {
        id: stopwatchProbe
        visible: false
        maximumLineCount: 1
        fontPixelSize: root.stopwatchFontPx
        text: "00"
    }
    CarText {
        id: stopwatchTenthsProbe
        visible: false
        maximumLineCount: 1
        fontPixelSize: root.stopwatchFontPx
        text: ".0"
    }
    readonly property string stopwatchMainText: {
        const parts = TimeMath.durationParts(stopwatchElapsedMs)
        const hours = parts.hours > 0 ? TimeMath.pad2(parts.hours) + ":" : ""
        return hours + TimeMath.pad2(parts.minutes) + ":" + TimeMath.pad2(parts.seconds)
    }
    readonly property string stopwatchTenths: "." + TimeMath.durationParts(stopwatchElapsedMs).tenths

    // ----------------------------------------------------------------- alarms

    property int alarmHour: 7
    property int alarmMinute: 30
    property bool alarmRepeatDaily: true
    property string alarmName: ""
    property bool alarmNameTouched: false
    property string alarmRingtone: ""
    // 自选铃声的 15 秒片段起点（毫秒，5 秒步进）；内置铃声是现成的 15 秒节选，起点恒为 0。
    property int alarmRingtoneStartMs: 0
    property int alarmRingSeconds: 30
    property int alarmSnoozeMinutes: 5
    property bool ringtonePickerOpen: false
    // -1 = 新建；>=0 = 正在编辑「已设置闹钟」里的第几条（点行回填）。
    property int editingAlarmIndex: -1
    readonly property bool editingAlarm: editingAlarmIndex >= 0
    property string ringtoneFolder: ""
    property var ringtoneRows: []
    readonly property var alarmList: alarmEngine ? alarmEngine.alarms : null

    // ---------------------------------------------------------------- actions


    function setTab(next) {
        tab = TimeMath.clamp(next, 0, 3)
    }

    // 从输入框直接算总时长。不要在变更信号里读 timerTotalMs：那一刻依赖它的绑定
    // 还没重算，会拿到上一档的值，表现为“轮盘已经改了、右侧倒计时还是旧数字”。
    function timerInputTotal() {
        return TimeMath.hoursMinutesSecondsToMs(timerHours, timerMinutes, timerSeconds)
    }

    function startCountdown() {
        if (alarmEngine) alarmEngine.startTimer(timerInputTotal())
    }

    function pauseCountdown() {
        if (alarmEngine) alarmEngine.pauseTimer()
    }

    function resetCountdown() {
        if (alarmEngine) alarmEngine.resetTimer(timerInputTotal())
    }

    function applyPreset(minutes) {
        timerPresetMinutes = minutes
        timerHours = Math.floor(minutes / 60)
        timerMinutes = minutes % 60
        timerSeconds = 0
        if (alarmEngine) alarmEngine.resetTimer(timerInputTotal())
        scheduleTimerPresetSave()
    }

    // 轮盘/预设改过时/分/秒后：没在跑就按新时长复位，并合并写入设置。
    // 参数由信号处理函数显式传入，避免在通知过程中读到尚未重算的 timerTotalMs。
    onTimerHoursChanged: root.timerPartsEdited(root.timerHours, root.timerMinutes, root.timerSeconds)
    onTimerMinutesChanged: root.timerPartsEdited(root.timerHours, root.timerMinutes, root.timerSeconds)
    onTimerSecondsChanged: root.timerPartsEdited(root.timerHours, root.timerMinutes, root.timerSeconds)

    function timerPartsEdited(hours, minutes, seconds) {
        if (loadingSettings) return
        if (alarmEngine && !timerRunning)
            alarmEngine.resetTimer(TimeMath.hoursMinutesSecondsToMs(hours, minutes, seconds))
        scheduleTimerPresetSave()
    }

    function toggleStopwatch() {
        if (stopwatchRunning) {
            stopwatchAccumMs += Date.now() - stopwatchStartedAtMs
            stopwatchElapsedMs = stopwatchAccumMs
            stopwatchRunning = false
        } else {
            stopwatchStartedAtMs = Date.now()
            stopwatchRunning = true
        }
    }

    function resetStopwatch() {
        stopwatchRunning = false
        stopwatchAccumMs = 0
        stopwatchElapsedMs = 0
        stopwatchLaps = []
    }

    function addLap() {
        if (!stopwatchRunning && stopwatchElapsedMs <= 0) return
        // 计次不再设上限：列表在卡片内滚动，留多少条由用户决定。
        stopwatchLaps = stopwatchLaps.concat([stopwatchElapsedMs])
    }

    function lapSplit(index) {
        if (index <= 0) return stopwatchLaps[0]
        return stopwatchLaps[index] - stopwatchLaps[index - 1]
    }

    // ---------------------------------------------------------------- 闹钟表单

    // 点右侧某一行：把该条回填到左栏，标题与按钮切到编辑态。
    function beginEditAlarm(index) {
        if (!alarmEngine || index < 0 || index >= alarmEngine.alarms.count) return
        const record = alarmEngine.alarms.get(index)
        alarmHour = record.hour
        alarmMinute = record.minute
        alarmRepeatDaily = record.repeatDaily
        alarmName = record.name
        alarmNameTouched = true
        alarmRingtone = record.ringtone
        alarmRingtoneStartMs = record.ringtoneStartMs || 0
        alarmRingSeconds = record.ringSeconds
        alarmSnoozeMinutes = record.snoozeMinutes
        editingAlarmIndex = index
    }

    function resetAlarmForm() {
        editingAlarmIndex = -1
        alarmHour = 7
        alarmMinute = 30
        alarmRepeatDaily = true
        alarmName = ""
        alarmNameTouched = false
        alarmRingSeconds = 30
        alarmSnoozeMinutes = 5
        alarmRingtoneStartMs = 0
        if (alarmEngine) {
            alarmEngine.stopPreview()
            alarmRingtone = alarmEngine.defaultRingtone
        }
    }

    // 编辑弹层在标签页的 Loader 里，根作用域拿不到它的 id：由页面加载时回填引用。
    property var alarmEditorItem: null
    // 新建闹钟：清空表单并打开编辑弹层（FAB 与测试共用同一条入口）。
    function openAlarmEditor() {
        cancelAlarmEdit()
        if (alarmEditorItem) alarmEditorItem.open()
    }
    function cancelAlarmEdit() {
        resetAlarmForm()
    }

    function saveAlarm() {
        if (!alarmEngine) return
        const record = {
            hour: alarmHour,
            minute: alarmMinute,
            repeatDaily: alarmRepeatDaily,
            name: alarmName.trim(),
            ringtone: alarmRingtone,
            ringtoneStartMs: alarmRingtoneStartMs,
            ringSeconds: alarmRingSeconds,
            snoozeMinutes: alarmSnoozeMinutes
        }
        if (editingAlarm) {
            if (alarmEngine.updateAlarm(editingAlarmIndex, record)) resetAlarmForm()
            else notifyRequested(I18n.t("闹钟"), I18n.t("已有同名同时刻的闹钟，未保存"), false)
            return
        }
        addAlarmFromForm()
    }

    function addAlarmFromForm() {
        if (!alarmEngine) return
        const ok = alarmEngine.addAlarm({
            hour: alarmHour,
            minute: alarmMinute,
            repeatDaily: alarmRepeatDaily,
            name: alarmName.trim(),
            ringtone: alarmRingtone,
            ringtoneStartMs: alarmRingtoneStartMs,
            ringSeconds: alarmRingSeconds,
            snoozeMinutes: alarmSnoozeMinutes
        })
        if (!ok) notifyRequested(I18n.t("闹钟"), I18n.t("最多 8 个闹钟，或已有同名同时刻的闹钟"), false)
    }

    function openRingtonePicker() {
        // 复用宿主的文件枚举（SystemTools.files），不复制也不修改文件管理器逻辑。
        if (typeof systemTools === "undefined" || !systemTools ||
            typeof systemTools.files !== "function") {
            notifyRequested(I18n.t("铃声"), I18n.t("当前环境无法浏览文件"), false)
            return
        }
        ringtoneFolder = ""
        refreshRingtoneRows()
        ringtonePickerOpen = true
    }

    function refreshRingtoneRows() {
        if (typeof systemTools === "undefined" || !systemTools ||
            typeof systemTools.files !== "function") { ringtoneRows = []; return }
        ringtoneRows = systemTools.files(ringtoneFolder).filter(function(entry) {
            if (entry.directory) return true
            return /\.(mp3|wav|m4a|ogg)$/i.test(entry.name)
        })
    }

    function ringtoneEntryPath(entry) {
        return entry.relative || ((ringtoneFolder ? ringtoneFolder + "/" : "") + entry.name)
    }

    function openRingtoneEntry(entry) {
        if (entry.directory) {
            ringtoneFolder = ringtoneEntryPath(entry)
            refreshRingtoneRows()
            return
        }
        alarmRingtone = ringtoneEntryPath(entry)
        ringtonePickerOpen = false
    }


    // -------------------------------------------------------------- main tick

    function tick() {
        const now = Date.now()
        const local = TimeMath.localParts(now)
        const time = TimeMath.formatHms(local, true)
        if (time !== clockTime) clockTime = time
        clockHour = local.hour
        clockMinute = local.minute
        clockSecond = local.second
        const date = TimeMath.formatYmd(local)
        if (date !== clockDate) {
            clockDate = date
            clockWeekday = I18n.t(weekdayNames[local.weekday])
            localOffset = TimeMath.localOffsetMinutes(now)
        }
        if (now - cityTickMs >= 1000) cityTickMs = now
        if (stopwatchRunning) stopwatchElapsedMs = now - stopwatchStartedAtMs + stopwatchAccumMs
    }

    // 页面隐藏时降到 1 Hz，只看时钟、闹钟与计时；显示时 10 Hz 刷新秒表。
    Timer {
        interval: root.active ? 100 : 1000
        running: true
        repeat: true
        onTriggered: root.tick()
    }
    Component.onCompleted: { root.loadSettings(); root.tick() }

    Flickable {
        id: flick
        objectName: "timePage"
        anchors.fill: parent
        contentWidth: width
        contentHeight: root.twoPane ? height : column.implicitHeight
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick
        clip: true

        ColumnLayout {
            id: column
            width: flick.width
            // 双栏：整列正好等于视口，页面不整体滚动，溢出交给卡片内部 Flickable。
            // 单栏：按内容高度，页面整体滚动。
            // 这里若取 max(视口, 内容高)，双栏列会比视口更高，而被 clip 的页面又不滚，
            // 末行内容（世界时钟的管理城市按钮）就永远看不到——曾卡住的 bug。
            height: root.twoPane ? flick.height : implicitHeight
            spacing: Theme.gap

            // 顶部分段标签独占一行，宽度用满；标题由宿主应用栏负责。
            SegmentedButtons {
                objectName: "timeTabs"
                Layout.fillWidth: true
                model: [
                    { key: "clock", title: I18n.t("时钟") },
                    { key: "timer", title: I18n.t("计时器") },
                    { key: "stopwatch", title: I18n.t("秒表") },
                    { key: "alarm", title: I18n.t("闹钟") }
                ]
                currentIndex: root.tab
                onActivated: function(index) { root.setTab(index) }
            }

            // 只实例化当前标签页：Loader 的隐式高度紧跟 item，
            // Flickable 的 contentHeight 不会再多出一截空白。
            Loader {
                id: tabLoader
                objectName: "tabLoader"
                Layout.fillWidth: true
                Layout.fillHeight: root.twoPane
                // 双栏必须允许 Loader 被压到可用行高，否则它的隐式高度（=整页内容高）
                // 会被当成最小高度，挤不下就把卡片顶出视口。
                Layout.minimumHeight: root.twoPane ? 0 : implicitHeight
                sourceComponent: root.tab === root.tabClock ? clockPage
                               : root.tab === root.tabTimer ? timerPage
                               : root.tab === root.tabStopwatch ? stopwatchPage : alarmPage
            }
            Component {
                id: clockPage
                GridLayout {
                    objectName: "timeClockTab"
                    width: tabLoader.width
                    height: root.twoPane ? tabLoader.height : implicitHeight
                    columns: root.twoPane ? 2 : 1
                    columnSpacing: Theme.gap
                    rowSpacing: Theme.gap

            TimePane {
                color: Theme.surfaceContainerLow
                border.width: 0
                radius: Theme.shapeMedium
                objectName: "clockLocalPane"
                Layout.fillWidth: !root.twoPane
                Layout.preferredWidth: root.twoPane ? root.leftPaneWidth : -1
                Layout.fillHeight: root.twoPane
                scrollBody: root.twoPane
                iconName: "schedule"
                accentColor: "#8f7bff"
                title: I18n.t("中国时间")
                subtitle: I18n.t("系统时钟") + "，" + TimeMath.formatOffset(root.localOffset)

                // 报时入口放在卡片头部右上角：不再占正文一行，也不会像整卡热区那样
                // 盖住其它控件。按钮按 48px 下限定尺寸，避免把头部撑得比一行还高。
                headerAction: Component {
                    IconButton {
                        objectName: "clockAnnounce"
                        iconName: "volume_up"
                        label: I18n.t("报时")
                        filled: true
                        accentColor: "#8f7bff"
                        implicitWidth: Math.max(48, 48 * Theme.scaleFactor)
                        implicitHeight: implicitWidth
                        onClicked: root.announceRequested(
                            I18n.t("中国时间") + " " + root.clockTime + " " +
                            TimeMath.formatOffset(root.localOffset))
                    }
                }

                // 表盘、数字钟、日期直接作为正文列的居中对齐子项，不再套一层
                // "Item + 锚定 Column"：那种写法里父项高度来自子项隐式高度、子项又
                // 跟随父项宽度换行，首帧容易互相推（Qt 报 polish loop）。
                AnalogClock {
                    objectName: "analogClock"
                    Layout.alignment: Qt.AlignHCenter
                    // 布局子项必须用 Layout.preferredHeight：直接写 height 会被布局覆盖成 0，
                    // 而 AnalogClock 是 width = height 的方盘，结果就是「表盘缩成一个点」。
                    Layout.preferredHeight: root.height < 420
                                            ? Math.max(56 * root.uiScale, root.height * 0.16)
                                            : 112 * root.uiScale
                    hours: root.clockHour
                    minutes: root.clockMinute
                    seconds: root.clockSecond
                }
                Row {
                    id: digitalClockRow
                    Layout.alignment: Qt.AlignHCenter
                    Repeater {
                        model: 3
                        delegate: Row {
                            required property int index
                            Item {
                                width: root.clockCellWidth
                                height: clockText.implicitHeight
                                CarText {
                                    id: clockText
                                    anchors.centerIn: parent
                                    fontPixelSize: root.clockFontPx
                                    maximumLineCount: 1
                                    text: index === 0
                                          ? (root.timeFormat === "12"
                                             ? String(TimeMath.hour12(root.clockHour))
                                             : root.clockTime.substring(0, 2))
                                        : index === 1 ? root.clockTime.substring(3, 5)
                                        : root.clockTime.substring(6, 8)
                                    Accessible.name: index === 0 ? I18n.t("时")
                                                     : index === 1 ? I18n.t("分") : I18n.t("秒")
                                }
                            }
                            CarText {
                                visible: index < 2
                                fontPixelSize: root.clockFontPx
                                maximumLineCount: 1
                                text: ":"
                                Accessible.ignored: true
                            }
                        }
                    }
                }
                CarText {
                    // 340px 卡片 + 12 小时制时，日期行加“下午”会顶到卡片外：
                    // 用 label 字号并把超长部分省略，保证永不越界。
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    maximumLineCount: 1
                    elide: Text.ElideRight
                    fontPixelSize: Theme.fontLabel
                    // 12 小时制时把 上午/下午 放在日期行前面，不挤数字钟的宽度。
                    text: (root.timeFormat === "12"
                           ? (root.clockAfternoon ? I18n.t("下午") : I18n.t("上午")) + " " : "")
                          + root.clockDate + " " + root.clockWeekday
                }
            }

            TimePane {
                id: clockWorldPane
                color: Theme.surfaceContainerLow
                border.width: 0
                radius: Theme.shapeMedium
                objectName: "clockWorldPane"
                Layout.fillWidth: true
                Layout.fillHeight: root.twoPane
                scrollBody: root.twoPane
                iconName: "public"
                accentColor: "#4fd4a4"
                title: I18n.t("世界时钟")

                overlay: Component {
                    // 「管理城市」子页：覆盖世界时钟卡片的内容区（同底色），不新开页面。
                    Rectangle {
                        anchors.fill: parent
                        visible: root.editingCities
                        radius: Theme.shapeMedium
                        color: Theme.surfaceContainerLow

                        ColumnLayout {
                            x: Theme.gap
                            y: Theme.gap
                            width: Math.max(1, parent.width - Theme.gap * 2)
                            height: Math.max(1, parent.height - Theme.gap * 2)
                            spacing: Theme.gap / 2

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Theme.gap / 2
                                IconButton {
                                    objectName: "timeCityManagerBack"
                                    iconName: "arrow_back"
                                    label: I18n.t("返回")
                                    implicitWidth: Math.max(48, 48 * root.uiScale)
                                    implicitHeight: implicitWidth
                                    onClicked: {
                                        root.editingCities = false
                                        citySearchField.text = ""
                                    }
                                }
                                CarText {
                                    Layout.fillWidth: true
                                    heading: true
                                    maximumLineCount: 1
                                    elide: Text.ElideRight
                                    text: I18n.t("管理城市")
                                }
                                CarText {
                                    maximumLineCount: 1
                                    subdued: true
                                    fontPixelSize: Theme.fontState
                                    text: I18n.t("已选城市") + " " + root.cities.length + "/" + root.maxCities
                                }
                            }
                            CarField {
                                id: citySearchField
                                objectName: "timeCitySearch"
                                Layout.fillWidth: true
                                placeholderText: I18n.t("搜索城市或时区")
                                onTextChanged: root.cityQuery = text
                                onKeyboardRequested: root.keyboardRequested()
                            }
                            CarText {
                                objectName: "timeCityNotice"
                                Layout.fillWidth: true
                                visible: root.cityNotice !== ""
                                wrapMode: Text.Wrap
                                fontPixelSize: Theme.fontLabel
                                text: root.cityNotice
                            }
                            Flickable {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                contentWidth: width
                                contentHeight: cityList.implicitHeight
                                clip: true
                                boundsBehavior: Flickable.StopAtBounds
                                flickableDirection: Flickable.VerticalFlick

                                ColumnLayout {
                                    id: cityList
                                    width: Math.max(1, parent.width)
                                    spacing: 0

                                    // 已选：每行一个，删除后至少保留一个（规则在 TimeSync.toggleCity）。
                                    Repeater {
                                        model: root.cities
                                        delegate: CityManagerRow {
                                            required property var modelData
                                            cityData: modelData
                                            added: true
                                            removable: true
                                        }
                                    }
                                    // 可添加：按洲分组；已选的条目置灰并标「已添加」。
                                    ColumnLayout {
                                        objectName: "timeCityPicker"
                                        Layout.fillWidth: true
                                        spacing: 0
                                        Repeater {
                                            model: root.cityRegions
                                            delegate: ColumnLayout {
                                                id: regionBlock
                                                required property var modelData
                                                Layout.fillWidth: true
                                                spacing: 0
                                                CarText {
                                                    Layout.fillWidth: true
                                                    Layout.topMargin: Theme.gap
                                                    visible: root.citiesInRegion(regionBlock.modelData.id).length > 0
                                                    fontPixelSize: Theme.fontState
                                                    maximumLineCount: 1
                                                    text: I18n.t(regionBlock.modelData.title)
                                                }
                                                Repeater {
                                                    model: root.citiesInRegion(regionBlock.modelData.id)
                                                    delegate: CityManagerRow {
                                                        required property var modelData
                                                        cityData: modelData
                                                        added: root.hasCity(modelData.id)
                                                        removable: false
                                                    }
                                                }
                                            }
                                        }
                                    }
                                    Item { Layout.preferredHeight: Theme.gap }
                                }
                            }
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    visible: root.timeSync !== null
                    spacing: Theme.gap / 2
                    CarText {
                        Layout.fillWidth: true
                        maximumLineCount: 1
                        fontPixelSize: Theme.fontStrong
                        text: I18n.t("城市") + " " + root.cities.length + "/" + root.maxCities
                    }
                    CarButton {
                        objectName: "timeCityEdit"
                        text: I18n.t("管理城市")
                        onClicked: root.editingCities = true
                    }
                }
                CarText {
                    objectName: "worldClockUnavailable"
                    Layout.fillWidth: true
                    visible: root.timeSync === null
                    wrapMode: Text.Wrap
                    text: I18n.t("校时模块未连接，请重启终端后再试。")
                }
                // 每个城市一块：指针小时钟 + 城市名 + UTC 偏移（数字时间不再重复一行）。
                GridLayout {
                    objectName: "worldClockGrid"
                    Layout.fillWidth: true
                    columns: root.compact || (root.worldCardWidth - Theme.gap * 2) < 360 * root.uiScale ? 2 : 3
                    columnSpacing: Theme.gap / 2
                    rowSpacing: Theme.gap / 2
                    Repeater {
                        model: root.cities
                        delegate: ColumnLayout {
                            id: cityTile
                            required property var modelData
                            required property int index
                            readonly property var parts:
                                TimeMath.cityParts(root.cityTickMs, root.zoneOffsets[index])
                            spacing: 2 * root.uiScale
                            AnalogClock {
                                Layout.alignment: Qt.AlignHCenter
                                Layout.preferredHeight: Math.min(80 * root.uiScale, 76)
                                hours: cityTile.parts.hour
                                minutes: cityTile.parts.minute
                                seconds: cityTile.parts.second
                            }
                            CarText {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignHCenter
                                maximumLineCount: 1
                                elide: Text.ElideRight
                                fontPixelSize: Theme.fontLabel
                                text: I18n.t(cityTile.modelData.label)
                            }
                            CarText {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignHCenter
                                maximumLineCount: 1
                                subdued: true
                                fontPixelSize: Theme.fontCaption
                                text: TimeMath.formatOffset(root.zoneOffsets[index])
                            }
                        }
                    }
                }
            }
            }
            }
            // ---- 计时器
            Component {
                id: timerPage
                GridLayout {
                    objectName: "timeTimerTab"
                    width: tabLoader.width
                    height: root.twoPane ? tabLoader.height : implicitHeight
                    columns: root.twoPane ? 2 : 1
                    columnSpacing: Theme.gap
                    rowSpacing: Theme.gap
            TimePane {
                color: Theme.surfaceContainerLow
                border.width: 0
                radius: Theme.shapeMedium
                Layout.fillWidth: !root.twoPane
                Layout.preferredWidth: root.twoPane ? root.leftPaneWidth : -1
                Layout.fillHeight: root.twoPane
                scrollBody: root.twoPane
                objectName: "timerInputPane"
                iconName: "hourglass_empty"
                accentColor: "#ffbd54"
                title: I18n.t("计时器")

                // 固定三列而不是 Flow：Flow 的高度依赖宽度，在嵌套 ColumnLayout 里会
                // 触发 polish 循环（实机 log 可复现），网格布局行为确定。
                GridLayout {
                    Layout.fillWidth: true
                    columns: 6      // 一行 6 个、只到 48% 高度；给下面的轮盘让出空间
                    columnSpacing: Theme.gap / 2
                    rowSpacing: Theme.gap / 2
                    Repeater {
                        model: [1, 3, 5, 10, 15, 30]
                        delegate: CarButton {
                            required property int modelData
                            Layout.fillWidth: true
                            implicitHeight: Math.max(38 * root.uiScale, 38)
                            fontPixelSize: Theme.fontLabel
                            topPadding: 0
                            bottomPadding: 0
                            leftPadding: Theme.gap * 0.4
                            rightPadding: Theme.gap * 0.4
                            text: modelData + I18n.t("分")
                            checked: root.timerPresetMinutes === modelData && !root.timerRunning
                            onClicked: root.applyPreset(modelData)
                        }
                    }
                }

                // iOS 式轮盘：时/分/秒 三个 Tumbler 并排一行，每个上方标注单位。
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.gap / 2
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 0
                        CarText {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            maximumLineCount: 1
                            subdued: true
                            fontPixelSize: Theme.fontLabel
                            text: I18n.t("时")
                        }
                        Wheel {
                            objectName: "timerHourWheel"
                            Layout.fillWidth: true
                            caption: I18n.t("时")
                            maximum: 23
                            value: root.timerHours
                            onScrolled: function(value) { root.timerHours = value }
                        }
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 0
                        CarText {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            maximumLineCount: 1
                            subdued: true
                            fontPixelSize: Theme.fontLabel
                            text: I18n.t("分")
                        }
                        Wheel {
                            objectName: "timerMinuteWheel"
                            Layout.fillWidth: true
                            caption: I18n.t("分")
                            maximum: 59
                            value: root.timerMinutes
                            onScrolled: function(value) { root.timerMinutes = value }
                        }
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 0
                        CarText {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            maximumLineCount: 1
                            subdued: true
                            fontPixelSize: Theme.fontLabel
                            text: I18n.t("秒")
                        }
                        Wheel {
                            objectName: "timerSecondWheel"
                            Layout.fillWidth: true
                            caption: I18n.t("秒")
                            maximum: 59
                            value: root.timerSeconds
                            onScrolled: function(value) { root.timerSeconds = value }
                        }
                    }
                }

            }
            TimePane {
                color: Theme.surfaceContainerLow
                border.width: 0
                radius: Theme.shapeMedium
                Layout.fillWidth: true
                Layout.fillHeight: root.twoPane
                scrollBody: root.twoPane
                objectName: "timerRunPane"
                iconName: "av_timer"
                accentColor: "#ff9d37"
                title: I18n.t("倒计时")
                subtitle: root.timerRunning ? I18n.t("倒计时进行中")
                          : root.timerFinished ? I18n.t("计时结束")
                          : I18n.t("准备就绪")

                // 开始/重置固定在卡片底部，不在正文 Flickable 里：真机触摸时滚动区
                // 会把带轻微位移的点击当成拖动吞掉，按钮就"按了没反应"。
                footerAction: Component {
                    RowLayout {
                        width: parent ? parent.width : implicitWidth
                        spacing: Theme.gap / 2
                        CarButton {
                            objectName: "timerToggle"
                            Layout.fillWidth: true
                            accent: !root.timerRunning
                            text: root.timerRunning ? I18n.t("暂停")
                                : root.timerRemainingMs > 0 && root.timerRemainingMs < root.timerTotalMs ? I18n.t("继续") : I18n.t("开始")
                            onClicked: root.timerRunning ? root.pauseCountdown() : root.startCountdown()
                        }
                        CarButton {
                            objectName: "timerReset"
                            text: I18n.t("重置")
                            onClicked: root.resetCountdown()
                        }
                    }
                }

                Rectangle {
                    objectName: "timerDisplayBox"
                    Layout.fillWidth: true
                    implicitHeight: Math.max(84 * root.uiScale, timerRemaining.implicitHeight + Theme.gap)
                    radius: Theme.shapeLarge
                    color: Theme.surfaceContainerHigh
                    border.width: 0
                    CarText {
                        id: timerRemaining
                        objectName: "timerRemaining"
                        anchors.centerIn: parent
                        maximumLineCount: 1
                        fontPixelSize: Math.max(40, Math.min(64 * root.uiScale, root.width / 8))
                        text: root.timerLabel
                    }
                }
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: 8 * root.uiScale
                    radius: height / 2
                    color: Theme.raised
                    Rectangle {
                        width: parent.width * root.timerProgress
                        height: parent.height
                        radius: parent.radius
                        color: Theme.accent
                    }
                }
            }

                }
            }
            // ---- 秒表
            Component {
                id: stopwatchPage
                GridLayout {
                    objectName: "timeStopwatchTab"
                    width: tabLoader.width
                    height: root.twoPane ? tabLoader.height : implicitHeight
                    columns: root.twoPane ? 2 : 1
                    columnSpacing: Theme.gap
                    rowSpacing: Theme.gap
            TimePane {
                color: Theme.surfaceContainerLow
                border.width: 0
                radius: Theme.shapeMedium
                Layout.fillWidth: !root.twoPane
                Layout.preferredWidth: root.twoPane ? root.leftPaneWidth : -1
                Layout.fillHeight: root.twoPane
                scrollBody: root.twoPane
                objectName: "stopwatchRunPane"
                iconName: "av_timer"
                accentColor: "#36c8db"
                title: I18n.t("秒表")
                subtitle: ""

                Rectangle {
                    objectName: "stopwatchDisplayBox"
                    Layout.fillWidth: true
                    implicitHeight: Math.max(84 * root.uiScale, root.stopwatchFontPx * 1.6)
                    radius: Theme.shapeLarge
                    color: Theme.surfaceContainerHigh
                    border.width: 0
                    RowLayout {
                        anchors.centerIn: parent
                        spacing: 0
                        CarText {
                            maximumLineCount: 1
                            fontPixelSize: root.stopwatchFontPx
                            text: root.stopwatchMainText
                            horizontalAlignment: Text.AlignRight
                        }
                        CarText {
                            Layout.preferredWidth: stopwatchTenthsProbe.implicitWidth + 8 * root.uiScale
                            maximumLineCount: 1
                            fontPixelSize: root.stopwatchFontPx
                            text: root.stopwatchTenths
                        }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.gap / 2
                    CarButton {
                        objectName: "stopwatchToggle"
                        Layout.fillWidth: true
                        accent: !root.stopwatchRunning
                        text: root.stopwatchRunning ? I18n.t("暂停") : (root.stopwatchElapsedMs > 0 ? I18n.t("继续") : I18n.t("开始"))
                        onClicked: root.toggleStopwatch()
                    }
                    CarButton {
                        text: I18n.t("计次")
                        enabled: root.stopwatchRunning
                        onClicked: root.addLap()
                    }
                    CarButton {
                        text: I18n.t("重置")
                        enabled: root.stopwatchElapsedMs > 0
                        onClicked: root.resetStopwatch()
                    }
                }
            }
            TimePane {
                color: Theme.surfaceContainerLow
                border.width: 0
                radius: Theme.shapeMedium
                Layout.fillWidth: true
                Layout.fillHeight: root.twoPane
                scrollBody: root.twoPane
                objectName: "stopwatchLapPane"
                iconName: "schedule"
                accentColor: "#36c8db"
                title: I18n.t("计次")
                subtitle: ""

                CarText {
                    Layout.fillWidth: true
                    visible: root.stopwatchLaps.length === 0
                    subdued: true
                    text: I18n.t("暂无计次")
                }
                // 计次容器：条目越多容器越高（不设固定高度、不在内部滚动），
                // 整页仍由外层 Flickable 滚动，和系统秒表的行为一致。
                Rectangle {
                    objectName: "stopwatchLapBox"
                    Layout.fillWidth: true
                    visible: root.stopwatchLaps.length > 0
                    implicitHeight: lapColumn.implicitHeight + Theme.gap
                    radius: Theme.shapeLarge
                    color: Theme.surfaceContainerHigh
                    border.width: 0
                    ColumnLayout {
                        id: lapColumn
                        x: Theme.gap
                        y: Theme.gap / 2
                        width: Math.max(1, parent.width - Theme.gap * 2)
                        spacing: 0
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 30 * root.uiScale
                            spacing: Theme.gap / 2
                            CarText {
                                Layout.preferredWidth: 72 * root.uiScale
                                maximumLineCount: 1
                                fontPixelSize: Theme.fontCaption
                                text: I18n.t("计次")
                            }
                            CarText {
                                Layout.fillWidth: true
                                maximumLineCount: 1
                                horizontalAlignment: Text.AlignRight
                                fontPixelSize: Theme.fontCaption
                                text: I18n.t("分段")
                            }
                            CarText {
                                Layout.preferredWidth: 120 * root.uiScale
                                maximumLineCount: 1
                                horizontalAlignment: Text.AlignRight
                                fontPixelSize: Theme.fontCaption
                                text: I18n.t("总计")
                            }
                        }
                        Repeater {
                            model: root.stopwatchLaps.length
                            delegate: ColumnLayout {
                                required property int index
                                Layout.fillWidth: true
                                spacing: 0
                                Rectangle {
                                    Layout.fillWidth: true
                                    implicitHeight: 1
                                    color: Theme.outlineVariant
                                    opacity: 0.5
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    implicitHeight: Math.max(36 * root.uiScale, 36)
                                    spacing: Theme.gap / 2
                                    CarText {
                                        Layout.preferredWidth: 72 * root.uiScale
                                        maximumLineCount: 1
                                        text: I18n.t("计次") + " " + (root.stopwatchLaps.length - index)
                                    }
                                    CarText {
                                        Layout.fillWidth: true
                                        horizontalAlignment: Text.AlignRight
                                        maximumLineCount: 1
                                        text: "+" + TimeMath.formatStopwatch(root.lapSplit(root.stopwatchLaps.length - 1 - index))
                                    }
                                    CarText {
                                        Layout.preferredWidth: 120 * root.uiScale
                                        horizontalAlignment: Text.AlignRight
                                        maximumLineCount: 1
                                        text: TimeMath.formatStopwatch(root.stopwatchLaps[root.stopwatchLaps.length - 1 - index])
                                    }
                                }
                            }
                        }
                    }
                }
            }

                }
            }
            // ---- 闹钟（数据与响铃由 AlarmEngine 持有）
            Component {
                id: alarmPage
                GridLayout {
                    objectName: "timeAlarmTab"
                    width: tabLoader.width
                    height: root.twoPane ? tabLoader.height : implicitHeight
                    // 闹钟页只有一张列表卡：新建/编辑改由右下角 FAB 打开弹层。
                    columns: 1
                    columnSpacing: 0
                    rowSpacing: Theme.gap

                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: root.twoPane
                        // 单栏按内容高；双栏允许被压到行高，列表在卡片内部滚动。
                        Layout.minimumHeight: root.twoPane ? 0 : implicitHeight
                        implicitHeight: alarmListPane.implicitHeight
                        visible: root.alarmEngine !== null

                        TimePane {
                            id: alarmListPane
                            width: parent.width
                            height: root.twoPane ? parent.height : implicitHeight
                            color: Theme.surfaceContainerLow
                            border.width: 0
                            radius: Theme.shapeMedium
                            scrollBody: root.twoPane
                            visible: root.alarmEngine !== null
                            objectName: "alarmListPane"
                            iconName: "schedule"
                            accentColor: "#ff9d37"
                            title: I18n.t("已设置闹钟")
                            subtitle: root.alarmEngine === null ? "" :
                                (root.alarmEngine.enabledCount + "/" + root.alarmEngine.maxAlarms + I18n.t(" 个已启用"))

                            CarText {
                                Layout.fillWidth: true
                                visible: root.alarmList !== null && root.alarmList.count === 0
                                subdued: true
                                text: I18n.t("暂无闹钟")
                            }
                            Repeater {
                                model: root.alarmList
                                delegate: ColumnLayout {
                                    id: alarmRow
                                    required property int index
                                    required property int hour
                                    required property int minute
                                    required property bool repeatDaily
                                    required property bool alarmEnabled
                                    required property string name
                                    required property string ringtone
                                    required property int ringSeconds
                                    required property int snoozeMinutes
                                    property bool confirmingDelete: false
                                    Layout.fillWidth: true
                                    spacing: 0

                                    // 行分隔线：与秒表计次列表同一写法（1px、半透明）。
                                    Rectangle {
                                        Layout.fillWidth: true
                                        implicitHeight: 1
                                        color: Theme.outlineVariant
                                        opacity: 0.5
                                    }
                                    Item {
                                        Layout.fillWidth: true
                                        implicitHeight: Math.max(Theme.hit, 52 * root.uiScale)

                                        // 编辑中的行整行铺一层 primaryContainer。
                                        Rectangle {
                                            anchors.fill: parent
                                            radius: Theme.shapeSmall
                                            color: Theme.primaryContainer
                                            visible: alarmRow.index === root.editingAlarmIndex
                                        }
                                        // 点整行回填并打开编辑弹层。MouseArea 垫在下面（z 最低），
                                        // 开关与删除按钮盖子上面，仍然各自响应自己的点击。
                                        MouseArea {
                                            objectName: "alarmRowTap" + alarmRow.index
                                            anchors.fill: parent
                                            z: -1
                                            enabled: !alarmRow.confirmingDelete
                                            acceptedButtons: Qt.LeftButton
                                            onClicked: {
                                                root.beginEditAlarm(alarmRow.index)
                                                alarmEditor.open()
                                            }
                                            Accessible.name: I18n.t("编辑这个闹钟")
                                        }
                                        RowLayout {
                                            anchors.fill: parent
                                            visible: !alarmRow.confirmingDelete
                                            spacing: Theme.gap
                                            Rectangle {
                                                Layout.preferredWidth: 104 * root.uiScale
                                                implicitHeight: 44 * root.uiScale
                                                radius: Theme.shapeMedium
                                                color: Theme.surfaceContainerHigh
                                                // 选中态才描边：未选中的 1px 灰边是旧卡片风格。
                                                border.width: alarmRow.index === root.editingAlarmIndex ? 1 : 0
                                                border.color: Theme.accent
                                                CarText {
                                                    anchors.centerIn: parent
                                                    maximumLineCount: 1
                                                    fontPixelSize: Theme.fontStrong
                                                    text: TimeMath.alarmTimeLabel(
                                                              { hour: alarmRow.hour, minute: alarmRow.minute })
                                                }
                                            }
                                            ColumnLayout {
                                                Layout.fillWidth: true
                                                spacing: 0
                                                CarText {
                                                    Layout.fillWidth: true
                                                    maximumLineCount: 1
                                                    elide: Text.ElideRight
                                                    text: alarmRow.name !== "" ? alarmRow.name : I18n.t("闹钟")
                                                }
                                                // 时间已在时间胶囊里；元信息只留铃声·时长·再响。
                                                CarText {
                                                    Layout.fillWidth: true
                                                    maximumLineCount: 1
                                                    elide: Text.ElideRight
                                                    fontPixelSize: Theme.fontCaption
                                                    text: (root.alarmEngine
                                                           ? root.alarmEngine.ringtoneLabel(alarmRow.ringtone) : "") +
                                                          " · " + alarmRow.ringSeconds + I18n.t("秒") +
                                                          " · " + I18n.t("再响") + " " +
                                                          alarmRow.snoozeMinutes + I18n.t("分")
                                                }
                                            }
                                            Switch {
                                                id: alarmRowSwitch
                                                implicitHeight: Theme.hit
                                                Accessible.name: I18n.t("启用闹钟")
                                                Binding {
                                                    target: alarmRowSwitch
                                                    property: "checked"
                                                    value: alarmRow.alarmEnabled
                                                }
                                                onClicked: root.alarmEngine.setEnabled(alarmRow.index,
                                                                                        !alarmRow.alarmEnabled)
                                            }
                                            IconButton {
                                                iconName: "delete"
                                                label: I18n.t("删除闹钟")
                                                onClicked: alarmRow.confirmingDelete = true
                                            }
                                        }
                                        // 二次确认：原地换成「删除 / 取消」，不再是点一下就删。
                                        RowLayout {
                                            anchors.fill: parent
                                            visible: alarmRow.confirmingDelete
                                            spacing: Theme.gap / 2
                                            CarText {
                                                Layout.fillWidth: true
                                                maximumLineCount: 1
                                                elide: Text.ElideRight
                                                text: I18n.t("删除这个闹钟？")
                                            }
                                            CarButton {
                                                objectName: "alarmDeleteConfirm" + alarmRow.index
                                                danger: true
                                                text: I18n.t("删除")
                                                onClicked: root.alarmEngine.removeAlarm(alarmRow.index)
                                            }
                                            CarButton {
                                                text: I18n.t("取消")
                                                onClicked: alarmRow.confirmingDelete = false
                                            }
                                        }
                                    }
                                }
                            }

                            // 给 FAB 让出底部空间：滚到最后一行也不会被按钮盖住。
                            Item {
                                Layout.fillWidth: true
                                Layout.preferredHeight: Theme.hit + Theme.gap
                            }
                        }

                        // Material 3 FAB：56dp、圆角 16，贴卡片右下角。
                        Rectangle {
                            id: alarmAddFab
                            objectName: "alarmAddFab"
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            anchors.margins: Theme.gap
                            width: Math.max(Theme.hit, 56 * Theme.scaleFactor)
                            height: width
                            radius: 16 * Theme.scaleFactor
                            color: Theme.accent
                            Accessible.role: Accessible.Button
                            Accessible.name: I18n.t("新建闹钟")

                            MaterialIcon {
                                anchors.centerIn: parent
                                width: 24 * Theme.scaleFactor
                                height: width
                                name: "add"
                                tint: Theme.accentInk
                            }
                            MouseArea {
                                objectName: "alarmAddFabClick"
                                anchors.fill: parent
                                onClicked: root.openAlarmEditor()
                            }
                        }

                        // 新建/编辑弹层：四组内容整体搬进来，正文过高时内部滚动，
                        // 「取消 / 保存」固定在底部不随内容滚。
                        Popup {
                            id: alarmEditor
                            objectName: "alarmEditor"
                            parent: Overlay.overlay
                            Component.onCompleted: root.alarmEditorItem = alarmEditor
                            anchors.centerIn: Overlay.overlay
                            modal: true
                            dim: true
                            // 点遮罩不关，避免误触丢掉刚填的内容；取消与 Esc 都能关。
                            closePolicy: Popup.CloseOnEscape
                            padding: Theme.gap
                            // 宽窗口最多 600；压到 460 左右仍保 340 的可读底宽，再窄才降到窗口宽。
                            width: Math.max(340, Math.min(600,
                                                          (parent ? parent.width : root.width) - Theme.gap * 2))
                            // 窄形态（窗口约 412 以下）：标签折到控件上方，时/分改为上下两行。
                            readonly property bool narrowForm: width < 380
                            // 正文最多占窗口高的 7 成；短屏再压一档，保证标题与按钮仍放得下。
                            readonly property real bodyLimit: {
                                const h = parent ? parent.height : root.height
                                return Math.max(120, Math.min(h * 0.7, h - 150))
                            }
                            background: Rectangle {
                                radius: Theme.shapeLarge
                                color: Theme.surfaceContainerLow
                                border.width: 0
                            }
                            contentItem: ColumnLayout {
                                id: alarmFormContent
                                objectName: "alarmEditPane"
                                // 旧卡片的标题语义保留：新建/编辑由标题区分。
                                property string title: root.editingAlarm ? I18n.t("编辑闹钟") : I18n.t("新建闹钟")
                                spacing: Theme.gap / 2

                                CarText {
                                    Layout.fillWidth: true
                                    heading: true
                                    maximumLineCount: 1
                                    elide: Text.ElideRight
                                    text: alarmFormContent.title
                                }

                                Flickable {
                                    id: alarmEditScroll
                                    objectName: "alarmEditScroll"
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: Math.min(alarmForm.implicitHeight,
                                                                     alarmEditor.bodyLimit)
                                    contentWidth: width
                                    contentHeight: alarmForm.implicitHeight
                                    clip: true
                                    boundsBehavior: Flickable.StopAtBounds
                                    flickableDirection: Flickable.VerticalFlick

                                    ColumnLayout {
                                        id: alarmForm
                                        width: alarmEditScroll.width
                                        spacing: Theme.gap / 3

                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: Theme.gap / 2

                                            // 同一组控件只实例化一次：宽时「标签在上/步进器在下」两列并排，
                                            // 窄时用显式行列改成「标签在左/步进器在右」上下两行。
                                            GridLayout {
                                                Layout.fillWidth: true
                                                columns: 2
                                                columnSpacing: Theme.gap / 2
                                                rowSpacing: alarmEditor.narrowForm ? Theme.gap / 2 : 0
                                                CarText {
                                                    Layout.row: 0
                                                    Layout.column: 0
                                                    Layout.fillWidth: true
                                                    Layout.alignment: Qt.AlignVCenter
                                                    horizontalAlignment: alarmEditor.narrowForm
                                                                         ? Text.AlignLeft : Text.AlignHCenter
                                                    maximumLineCount: 1
                                                    fontPixelSize: Theme.fontState
                                                    text: I18n.t("时")
                                                }
                                                StepperBox {
                                                    objectName: "alarmHourStepper"
                                                    Layout.row: alarmEditor.narrowForm ? 0 : 1
                                                    Layout.column: alarmEditor.narrowForm ? 1 : 0
                                                    Layout.fillWidth: !alarmEditor.narrowForm
                                                    Layout.alignment: alarmEditor.narrowForm
                                                                      ? Qt.AlignRight | Qt.AlignVCenter
                                                                      : Qt.AlignVCenter
                                                    compact: true
                                                    value: root.alarmHour
                                                    maximum: 23
                                                    caption: I18n.t("时")
                                                    onAdjusted: function(delta) {
                                                        root.alarmHour = (root.alarmHour + delta + 24) % 24
                                                    }
                                                }
                                                CarText {
                                                    Layout.row: alarmEditor.narrowForm ? 1 : 0
                                                    Layout.column: alarmEditor.narrowForm ? 0 : 1
                                                    Layout.fillWidth: true
                                                    Layout.alignment: Qt.AlignVCenter
                                                    horizontalAlignment: alarmEditor.narrowForm
                                                                         ? Text.AlignLeft : Text.AlignHCenter
                                                    maximumLineCount: 1
                                                    fontPixelSize: Theme.fontState
                                                    text: I18n.t("分")
                                                }
                                                StepperBox {
                                                    objectName: "alarmMinuteStepper"
                                                    Layout.row: 1
                                                    Layout.column: 1
                                                    Layout.fillWidth: !alarmEditor.narrowForm
                                                    Layout.alignment: alarmEditor.narrowForm
                                                                      ? Qt.AlignRight | Qt.AlignVCenter
                                                                      : Qt.AlignVCenter
                                                    compact: true
                                                    value: root.alarmMinute
                                                    maximum: 59
                                                    caption: I18n.t("分")
                                                    onAdjusted: function(delta) {
                                                        root.alarmMinute = (root.alarmMinute + delta + 60) % 60
                                                    }
                                                }
                                            }
                                        }

                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            Layout.topMargin: Theme.gap * 2 / 3
                                            spacing: Theme.gap / 2
                                            // 每天 / 名称：宽时「左标签 + 右控件」，窄时标签独占一行。
                                            GridLayout {
                                                Layout.fillWidth: true
                                                columns: 2
                                                columnSpacing: Theme.gap / 2
                                                rowSpacing: Theme.gap / 2
                                                CarText {
                                                    Layout.columnSpan: alarmEditor.narrowForm ? 2 : 1
                                                    Layout.fillWidth: true
                                                    Layout.alignment: Qt.AlignVCenter
                                                    maximumLineCount: 1
                                                    fontPixelSize: Theme.fontState
                                                    text: I18n.t("每天")
                                                }
                                                Switch {
                                                    id: alarmRepeatSwitch
                                                    objectName: "alarmRepeatSwitch"
                                                    Layout.columnSpan: alarmEditor.narrowForm ? 2 : 1
                                                    Layout.alignment: alarmEditor.narrowForm
                                                                      ? Qt.AlignRight | Qt.AlignVCenter
                                                                      : Qt.AlignVCenter
                                                    implicitHeight: Theme.hit
                                                    Binding { target: alarmRepeatSwitch; property: "checked"; value: root.alarmRepeatDaily }
                                                    onClicked: root.alarmRepeatDaily = !root.alarmRepeatDaily
                                                    Accessible.name: I18n.t("每天")
                                                }
                                            }
                                            GridLayout {
                                                Layout.fillWidth: true
                                                columns: 2
                                                columnSpacing: Theme.gap / 2
                                                rowSpacing: Theme.gap / 2
                                                CarText {
                                                    Layout.columnSpan: alarmEditor.narrowForm ? 2 : 1
                                                    Layout.fillWidth: true
                                                    Layout.alignment: Qt.AlignVCenter
                                                    maximumLineCount: 1
                                                    fontPixelSize: Theme.fontState
                                                    text: I18n.t("名称")
                                                }
                                                // 闹钟名：点一下就聚焦并请宿主弹出项目自带屏幕键盘。
                                                CarField {
                                                    id: alarmNameField
                                                    objectName: "alarmNameField"
                                                    // 窄形态独占整行，最低 340 宽时仍有约 280，远高于 160。
                                                    Layout.columnSpan: alarmEditor.narrowForm ? 2 : 1
                                                    Layout.fillWidth: true
                                                    Layout.alignment: Qt.AlignVCenter
                                                    text: root.alarmName
                                                    // 点过一次之后就不再显示“点击输入”的提示。
                                                    placeholderText: root.alarmNameTouched ? "" : I18n.t("闹钟名（点击输入）")
                                                    onTextChanged: root.alarmName = text
                                                    MouseArea {
                                                        anchors.fill: parent
                                                        onClicked: {
                                                            root.alarmNameTouched = true
                                                            alarmNameField.forceActiveFocus()
                                                            root.keyboardRequested()
                                                        }
                                                    }
                                                }
                                            }
                                        }

                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            Layout.topMargin: Theme.gap * 2 / 3
                                            spacing: Theme.gap / 2
                                            GridLayout {
                                                Layout.fillWidth: true
                                                columns: alarmEditor.narrowForm ? 3 : 4
                                                columnSpacing: Theme.gap / 2
                                                rowSpacing: Theme.gap / 2
                                                CarText {
                                                    Layout.columnSpan: alarmEditor.narrowForm ? 3 : 1
                                                    Layout.fillWidth: alarmEditor.narrowForm
                                                    Layout.alignment: Qt.AlignVCenter
                                                    maximumLineCount: 1
                                                    fontPixelSize: Theme.fontState
                                                    text: I18n.t("铃声")
                                                }
                                                CarText {
                                                    objectName: "alarmRingtoneName"
                                                    Layout.fillWidth: true
                                                    Layout.alignment: Qt.AlignVCenter
                                                    maximumLineCount: 1
                                                    elide: Text.ElideMiddle
                                                    horizontalAlignment: Text.AlignRight
                                                    subdued: true
                                                    fontPixelSize: Theme.fontLabel
                                                    text: root.alarmEngine ? root.alarmEngine.ringtoneLabel(root.alarmRingtone)
                                                                          : I18n.t("未选择（仅语音播报）")
                                                }
                                                IconButton {
                                                    objectName: "alarmRingtonePreview"
                                                    Layout.alignment: Qt.AlignVCenter
                                                    iconName: root.alarmEngine && root.alarmEngine.previewing ? "stop" : "play_arrow"
                                                    label: root.alarmEngine && root.alarmEngine.previewing ? I18n.t("停止试听") : I18n.t("试听铃声")
                                                    implicitWidth: Math.max(48, 48 * root.uiScale)
                                                    implicitHeight: implicitWidth
                                                    onClicked: if (root.alarmEngine)
                                                                   root.alarmEngine.togglePreview(root.alarmRingtone,
                                                                                                  root.alarmRingtoneStartMs)
                                                }
                                                IconButton {
                                                    objectName: "alarmRingtoneButton"
                                                    Layout.alignment: Qt.AlignVCenter
                                                    iconName: "folder"
                                                    label: I18n.t("选择铃声")
                                                    implicitWidth: Math.max(48, 48 * root.uiScale)
                                                    implicitHeight: implicitWidth
                                                    onClicked: root.openRingtonePicker()
                                                }
                                            }
                                            // 自选铃声的 15 秒片段：起点 5 秒步进，范围 0–5 分钟；行结构与上面一致。
                                            RowLayout {
                                                Layout.fillWidth: true
                                                spacing: Theme.gap / 2
                                                visible: root.alarmRingtone !== "" &&
                                                         (!root.alarmEngine ||
                                                          root.alarmRingtone !== root.alarmEngine.defaultRingtone)
                                                CarText {
                                                    maximumLineCount: 1
                                                    fontPixelSize: Theme.fontState
                                                    text: I18n.t("片段起点")
                                                }
                                                CarText {
                                                    objectName: "alarmClipStartLabel"
                                                    Layout.fillWidth: true
                                                    maximumLineCount: 1
                                                    horizontalAlignment: Text.AlignRight
                                                    fontPixelSize: Theme.fontState
                                                    text: root.alarmEngine
                                                          ? root.alarmEngine.clipStartLabel(
                                                                { ringtoneStartMs: root.alarmRingtoneStartMs }) : "00:00"
                                                }
                                                IconButton {
                                                    objectName: "alarmClipBack"
                                                    iconName: "remove"
                                                    label: I18n.t("片段起点提前")
                                                    implicitWidth: Math.max(48, 48 * root.uiScale)
                                                    implicitHeight: implicitWidth
                                                    onClicked: root.alarmRingtoneStartMs =
                                                        Math.max(0, root.alarmRingtoneStartMs - 5000)
                                                }
                                                IconButton {
                                                    objectName: "alarmClipForward"
                                                    iconName: "add"
                                                    label: I18n.t("片段起点推后")
                                                    implicitWidth: Math.max(48, 48 * root.uiScale)
                                                    implicitHeight: implicitWidth
                                                    onClicked: root.alarmRingtoneStartMs =
                                                        Math.min(300000, root.alarmRingtoneStartMs + 5000)
                                                }
                                            }
                                        }

                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            Layout.topMargin: Theme.gap * 2 / 3
                                            spacing: Theme.gap / 2
                                            GridLayout {
                                                Layout.fillWidth: true
                                                columns: alarmEditor.narrowForm ? 2 : 3
                                                columnSpacing: Theme.gap / 2
                                                rowSpacing: Theme.gap / 2
                                                CarText {
                                                    Layout.columnSpan: alarmEditor.narrowForm ? 2 : 1
                                                    Layout.fillWidth: true
                                                    Layout.alignment: Qt.AlignVCenter
                                                    maximumLineCount: 1
                                                    fontPixelSize: Theme.fontState
                                                    text: I18n.t("响铃时长")
                                                }
                                                StepperBox {
                                                    objectName: "alarmDurationStepper"
                                                    Layout.alignment: Qt.AlignVCenter
                                                    compact: true
                                                    value: root.alarmRingSeconds
                                                    maximum: 120
                                                    caption: I18n.t("响铃时长")
                                                    onAdjusted: function(delta) {
                                                        root.alarmRingSeconds = TimeMath.clamp(root.alarmRingSeconds + delta * 5, 5, 120)
                                                    }
                                                }
                                                CarText {
                                                    Layout.alignment: Qt.AlignVCenter
                                                    maximumLineCount: 1
                                                    fontPixelSize: Theme.fontLabel
                                                    text: I18n.t("秒")
                                                }
                                            }
                                            GridLayout {
                                                Layout.fillWidth: true
                                                columns: alarmEditor.narrowForm ? 2 : 3
                                                columnSpacing: Theme.gap / 2
                                                rowSpacing: Theme.gap / 2
                                                CarText {
                                                    Layout.columnSpan: alarmEditor.narrowForm ? 2 : 1
                                                    Layout.fillWidth: true
                                                    Layout.alignment: Qt.AlignVCenter
                                                    maximumLineCount: 1
                                                    fontPixelSize: Theme.fontState
                                                    text: I18n.t("再响间隔")
                                                }
                                                StepperBox {
                                                    objectName: "alarmSnoozeStepper"
                                                    Layout.alignment: Qt.AlignVCenter
                                                    compact: true
                                                    value: root.alarmSnoozeMinutes
                                                    maximum: 30
                                                    caption: I18n.t("再响间隔")
                                                    onAdjusted: function(delta) {
                                                        root.alarmSnoozeMinutes = TimeMath.clamp(root.alarmSnoozeMinutes + delta, 1, 30)
                                                    }
                                                }
                                                CarText {
                                                    Layout.alignment: Qt.AlignVCenter
                                                    maximumLineCount: 1
                                                    fontPixelSize: Theme.fontLabel
                                                    text: I18n.t("分")
                                                }
                                            }
                                        }

                                    }
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: Theme.gap / 2
                                    Item { Layout.fillWidth: true }
                                    CarButton {
                                        objectName: "alarmCancelEditButton"
                                        text: I18n.t("取消")
                                        onClicked: alarmEditor.close()
                                    }
                                    CarButton {
                                        objectName: "alarmAddButton"
                                        accent: true
                                        text: root.editingAlarm ? I18n.t("保存修改") : I18n.t("添加闹钟")
                                        // saveAlarm 成功才关；冲突/超限时留着弹层与已填内容。
                                        onClicked: {
                                            const wasEditing = root.editingAlarm
                                            const before = root.alarmList ? root.alarmList.count : 0
                                            root.saveAlarm()
                                            if (wasEditing ? !root.editingAlarm
                                                           : (root.alarmList && root.alarmList.count > before))
                                                alarmEditor.close()
                                        }
                                    }
                                }
                            }
                            // 任何关闭路径（取消/Esc）都等价于取消编辑。
                            onClosed: root.cancelAlarmEdit()
                        }
                    }

                    TimePane {
                        color: Theme.surfaceContainerLow
                        border.width: 0
                        radius: Theme.shapeMedium
                        objectName: "alarmUnavailablePane"
                        Layout.fillWidth: true
                        visible: root.alarmEngine === null
                        iconName: "alarm"
                        accentColor: "#ff6584"
                        title: I18n.t("闹钟不可用")
                        subtitle: I18n.t("闹钟引擎未连接")
                    }

                }
            }

            Item { Layout.preferredHeight: Theme.gap }
        }
    }

    // 铃声选择：页面内覆盖层，复用 SystemTools.files 的目录枚举；
    // 不复制、不修改宿主的文件管理器代码。
    // 由 Loader 延迟实例化：覆盖层即使 visible=false 也会参与布局（内部有 ListView +
    // Layout.fillHeight），页面启动初期只有几十像素时会让 ColumnLayout 反复 polish，
    // 而 ui_responsive_touch 的 UI_AUDIT 把这条警告算作错误。
    Loader {
        id: ringtoneLayer
        anchors.fill: parent
        z: 60
        active: root.ringtonePickerOpen
        sourceComponent: ringtoneLayerComponent
    }
    Component {
        id: ringtoneLayerComponent
        Rectangle {
            objectName: "ringtonePicker"
            anchors.fill: parent
            color: "#99040b14"
            MouseArea {
                anchors.fill: parent
                onClicked: root.ringtonePickerOpen = false
            }
            Rectangle {
                anchors.centerIn: parent
                // 页面可能被压到只有几十像素，给尺寸下限，保证内框不会变成负数。
                width: Math.max(240 * root.uiScale, Math.min(parent.width - Theme.gap * 4, 640 * root.uiScale))
                height: Math.max(200 * root.uiScale, Math.min(parent.height - Theme.gap * 4, 520 * root.uiScale))
                radius: Theme.shapeLarge
                color: Theme.surfaceContainerLow
                border.width: 0
                ColumnLayout {
                    // 显式尺寸 + clamp，代替 anchors.margins：负的内框尺寸同样会触发 polish。
                    x: Theme.gap
                    y: Theme.gap
                    width: Math.max(1, parent.width - Theme.gap * 2)
                    height: Math.max(1, parent.height - Theme.gap * 2)
                    spacing: Theme.gap / 2
                    RowLayout {
                        Layout.fillWidth: true
                        CarText {
                            heading: true
                            Layout.fillWidth: true
                            maximumLineCount: 1
                            text: I18n.t("选择铃声")
                        }
                        IconButton {
                            iconName: "close"
                            label: I18n.t("关闭")
                            onClicked: root.ringtonePickerOpen = false
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        CarButton {
                            text: I18n.t("上一级")
                            enabled: root.ringtoneFolder !== ""
                            onClicked: {
                                const cut = root.ringtoneFolder.lastIndexOf("/")
                                root.ringtoneFolder = cut > 0 ? root.ringtoneFolder.slice(0, cut) : ""
                                root.refreshRingtoneRows()
                            }
                        }
                        CarText {
                            Layout.fillWidth: true
                            maximumLineCount: 1
                            elide: Text.ElideMiddle
                            fontPixelSize: Theme.fontCaption
                            text: "/" + root.ringtoneFolder
                        }
                    }
                    CarText {
                        Layout.fillWidth: true
                        visible: root.ringtoneRows.length === 0
                        subdued: true
                        text: I18n.t("这个目录下没有可用的音频文件")
                    }
                    ListView {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        model: root.ringtoneRows
                        delegate: Item {
                            required property var modelData
                            width: ListView.view.width
                            height: Math.max(48 * root.uiScale, 48)
                            RowLayout {
                                anchors.fill: parent
                                spacing: Theme.gap / 2
                                MaterialIcon {
                                    name: modelData.directory ? "folder" : "volume_up"
                                    Layout.preferredWidth: 22 * root.uiScale
                                    Layout.preferredHeight: 22 * root.uiScale
                                }
                                CarText {
                                    Layout.fillWidth: true
                                    maximumLineCount: 1
                                    elide: Text.ElideMiddle
                                    text: modelData.name
                                }
                            }
                            MouseArea {
                                anchors.fill: parent
                                onClicked: root.openRingtoneEntry(modelData)
                            }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.gap / 2
                        CarText {
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            fontPixelSize: Theme.fontCaption
                            text: I18n.t("支持 mp3 / wav / m4a / ogg")
                        }
                        CarButton {
                            objectName: "ringtoneUseDefault"
                            text: I18n.t("使用默认铃声")
                            onClicked: {
                                root.alarmRingtone = root.alarmEngine ? root.alarmEngine.defaultRingtone : ""
                                root.ringtonePickerOpen = false
                            }
                        }
                    }
                }
            }
        }
    }

    // 「管理城市」子页的城市行：名称 + UTC 偏移 + 添加/删除。
    // added = 已在世界时钟里；removable 只有「已选城市」分组才为 true。
    component CityManagerRow: Item {
        id: cityRow
        property var cityData: null
        property bool added: false
        property bool removable: false
        Layout.fillWidth: true
        implicitHeight: Math.max(Theme.hit, 52 * root.uiScale)

        Rectangle {
            anchors.fill: parent
            radius: Theme.shapeSmall
            color: cityRow.added ? Theme.primaryContainer : "transparent"
        }
        MouseArea {
            anchors.fill: parent
            z: -1
            enabled: !cityRow.added
            onClicked: root.toggleCity(cityRow.cityData.id)
            Accessible.name: cityRow.cityData ? I18n.t(cityRow.cityData.label) : ""
        }
        RowLayout {
            anchors.fill: parent
            spacing: Theme.gap / 2
            CarText {
                Layout.fillWidth: true
                maximumLineCount: 1
                elide: Text.ElideRight
                fontPixelSize: Theme.fontState
                text: cityRow.cityData ? I18n.t(cityRow.cityData.label) : ""
            }
            CarText {
                maximumLineCount: 1
                subdued: true
                fontPixelSize: Theme.fontLabel
                text: cityRow.cityData
                      ? TimeMath.formatOffset(root.timeSync
                                              ? root.timeSync.offsetOf(cityRow.cityData.id)
                                              : cityRow.cityData.offset)
                      : ""
            }
            IconButton {
                visible: cityRow.removable
                iconName: "delete"
                label: I18n.t("删除城市")
                onClicked: root.toggleCity(cityRow.cityData.id)
            }
            CarText {
                visible: cityRow.added && !cityRow.removable
                maximumLineCount: 1
                subdued: true
                fontPixelSize: Theme.fontLabel
                text: I18n.t("已添加")
            }
        }
    }

    // 可复用的数值步进器：48px 加减按钮 + 大数字，触屏优先。
    // 圆角数字框：数字与 ± 同框；点数字聚焦并请求内置键盘。
    component StepperBox: Rectangle {
        id: box
        property int value: 0
        property int maximum: 59
        property string caption: ""
        property bool compact: false      // 紧凑形态：按钮 48dp 起、数字框 48
        readonly property string paddedValue: value < 10 ? "0" + value : String(value)
        signal adjusted(int delta)
        function applyText(raw) {
            const digits = String(raw).replace(/[^0-9]/g, "")
            if (digits === "") return
            value = TimeMath.clamp(Number(digits), 0, maximum)
        }
        implicitHeight: Math.max((box.compact ? 44 : 56) * root.uiScale,
                                 stepperRow.implicitHeight + 4 * root.uiScale)
        implicitWidth: stepperRow.implicitWidth + 8 * root.uiScale
        radius: Theme.shapeLarge
        color: Theme.surfaceContainerHigh
        border.width: 0
        RowLayout {
            id: stepperRow
            anchors.centerIn: parent
            spacing: 2 * root.uiScale
            IconButton {
                iconName: "remove"
                label: I18n.t("减少") + " " + box.caption
                implicitWidth: box.compact ? Math.max(48, 42 * root.uiScale) : Theme.hit
                implicitHeight: implicitWidth
                onClicked: box.adjusted(-1)
            }
            TextInput {
                id: stepperInput
                objectName: "timeNumberInput"
                Layout.preferredWidth: (box.compact ? 48 : 72) * root.uiScale
                horizontalAlignment: TextInput.AlignHCenter
                verticalAlignment: TextInput.AlignVCenter
                inputMethodHints: Qt.ImhDigitsOnly
                font.pointSize: Theme.title * 1.4
                color: Theme.foreground
                validator: IntValidator { bottom: 0; top: box.maximum }
                text: box.paddedValue
                onTextEdited: box.applyText(text)
                onEditingFinished: { box.applyText(text); text = box.paddedValue }
                Accessible.name: box.caption + " " + box.value
                // 只在“点数字”时请求键盘：跟随焦点变化会在键盘关闭、焦点回弹时
                // 再次触发，表现为键盘关了又开、关不掉。
                MouseArea {
                    anchors.fill: parent
                    onClicked: { stepperInput.forceActiveFocus(); root.keyboardRequested() }
                }
            }
            IconButton {
                iconName: "add"
                label: I18n.t("增加") + " " + box.caption
                implicitWidth: box.compact ? Math.max(48, 42 * root.uiScale) : Theme.hit
                implicitHeight: implicitWidth
                onClicked: box.adjusted(1)
            }
        }
    }

    // 类 iOS 的数值轮盘：三行可见、两端环绕，选中项最亮，中间一条选择带。
    // 用 QtQuick.Controls 的 Tumbler，不引入第三方库，也不自绘惯性滚动。
    component Wheel: Tumbler {
        id: wheel
        property int maximum: 59
        property int value: 0
        property string caption: ""
        signal scrolled(int value)
        readonly property real itemHeight: Math.max(40 * root.uiScale, 40)
        Layout.preferredHeight: 3 * itemHeight
        visibleItemCount: 3
        wrap: true
        model: maximum + 1

        // 程序性同步（预设/读设置/复位）期间抑制回写，避免“模型 → 轮盘 → 模型”抖动。
        property bool applyingValue: false
        // 只有用手真的滚过才回写；首次布局、卡片改尺寸引起的自动居中都不算。
        property bool userScrolled: false

        function applyValue(next) {
            const clamped = Math.max(0, Math.min(maximum, Number(next) || 0))
            if (currentIndex === clamped) return
            applyingValue = true
            currentIndex = clamped
            applyingValue = false
        }

        // 甩动结束后可能还有一次“吸附到整项”，所以等 80ms 没有新的位移再提交最终值。
        // 提交走 scrolled() → 模型 → value → applyValue()，轮盘与读数保持同一份真值。
        function commitUserScroll() {
            if (!userScrolled || applyingValue) return
            // 还在甩动/吸附：80ms 后再看一次，别把中间项当成用户选择。
            if (moving) { settleTimer.restart(); return }
            userScrolled = false
            const index = Math.max(0, Math.min(maximum, currentIndex))
            if (index !== value) wheel.scrolled(index)
            else wheel.applyValue(value)
        }

        Component.onCompleted: applyValue(value)
        onValueChanged: applyValue(value)
        onCurrentIndexChanged: {
            if (applyingValue) return
            if (moving) userScrolled = true
            if (userScrolled) settleTimer.restart()
        }
        onMovingChanged: if (userScrolled) settleTimer.restart()
        // 布局变化后重新对齐一次：Tumbler 首次布局会自己滚一下，光挡住回写不够，
        // 否则轮盘会停在和右侧读数不同的数字上（真机出现过 09 分钟配 05:00）。
        onWidthChanged: layoutTimer.restart()
        onHeightChanged: layoutTimer.restart()
        Timer {
            id: settleTimer
            interval: 80
            repeat: false
            onTriggered: wheel.commitUserScroll()
        }
        Timer {
            id: layoutTimer
            interval: 120
            repeat: false
            onTriggered: if (!wheel.moving && !wheel.userScrolled)
                              wheel.applyValue(wheel.value)
        }
        Timer {
            interval: 600
            running: true
            onTriggered: if (!wheel.moving && !wheel.userScrolled)
                              wheel.applyValue(wheel.value)
        }
        background: Rectangle {
            anchors.horizontalCenter: parent.horizontalCenter
            y: (parent.height - wheel.itemHeight) / 2
            width: parent.width
            height: wheel.itemHeight
            radius: Theme.shapeSmall
            color: Theme.surfaceContainerHigh
        }
        delegate: CarText {
            required property int index
            width: wheel.width
            height: wheel.itemHeight
            text: (index < 10 ? "0" : "") + index
            fontPixelSize: Theme.fontWheel
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            // 距离中心越远越淡，模拟轮盘的纵深感。
            opacity: 1 - Math.min(1, Math.abs(Tumbler.displacement) / 1.5) * 0.7
            Accessible.name: wheel.caption + " " + index
        }
    }

    // 指针表盘：纯 Rectangle 拼装，不引入 Canvas/着色器，1 Hz 更新代价可忽略。
    component AnalogClock: Item {
        id: face
        property int hours: 0
        property int minutes: 0
        property int seconds: 0
        implicitWidth: height
        width: height
        readonly property real radius: width / 2
        // 表盘跟着当地时刻走：06:00–17:59 白天用浅色盘面 + 深色指针，
        // 其余时间用深色盘面 + 浅色指针。城市钟用各自城市的小时数。
        readonly property bool daytime: root.clockFace === "light" ? true
                                                      : root.clockFace === "dark" ? false
                                                      : (hours >= 6 && hours < 18)
        readonly property color faceColor: daytime ? "#f1f4f8" : "#0a1119"
        readonly property color inkColor: daytime ? "#101a26" : "#e8f1ff"
        readonly property color rimColor: daytime ? "#b9c6d4" : Theme.outlineVariant
        Rectangle {
            objectName: "analogFace"
            anchors.fill: parent
            radius: width / 2
            color: face.faceColor
            border.width: 2
            border.color: face.rimColor
            Behavior on color { ColorAnimation { duration: 400 } }
        }
        Repeater {
            model: 12
            delegate: Rectangle {
                required property int index
                width: 2 * root.uiScale
                height: 7 * root.uiScale
                radius: width / 2
                color: face.inkColor
                opacity: 0.75
                x: face.radius + (face.radius - 10 * root.uiScale) * Math.sin(index * Math.PI / 6) - width / 2
                y: face.radius - (face.radius - 10 * root.uiScale) * Math.cos(index * Math.PI / 6) - height / 2
                rotation: index * 30
            }
        }
        Rectangle {
            width: 5 * root.uiScale
            height: face.radius * 0.5
            radius: width / 2
            color: face.inkColor
            x: face.radius - width / 2
            y: face.radius - height
            transformOrigin: Item.Bottom
            rotation: (face.hours % 12) * 30 + face.minutes * 0.5
        }
        Rectangle {
            width: 4 * root.uiScale
            height: face.radius * 0.72
            radius: width / 2
            color: face.inkColor
            x: face.radius - width / 2
            y: face.radius - height
            transformOrigin: Item.Bottom
            rotation: face.minutes * 6 + face.seconds * 0.1
        }
        Rectangle {
            width: 2 * root.uiScale
            height: face.radius * 0.8
            radius: width / 2
            color: Theme.accent
            x: face.radius - width / 2
            y: face.radius - height
            transformOrigin: Item.Bottom
            rotation: face.seconds * 6
        }
        Rectangle {
            width: 10 * root.uiScale
            height: width
            radius: width / 2
            color: Theme.accent
            anchors.centerIn: parent
        }
    }
}
