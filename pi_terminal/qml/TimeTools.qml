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
// - 内置时区表不含夏令时规则，界面用一行说明如实标注，不假装准确。
Item {
    id: root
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
    // 「管理城市」弹窗：所有增删都在弹窗里做，主页只显示已选城市。
    property bool cityManageOpen: false
    readonly property var zoneOffsets: cities.map(function(city) {
        return timeSync ? timeSync.offsetOf(city.id) : city.offset
    })

    function toggleCity(id) {
        if (!timeSync) return
        timeSync.toggleCity(id)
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

    // —— 时钟页左栏的派生信息 ——
    // 全部从已有对象算出来（本地时钟 / AlarmEngine / TimeSync），不新增后端接口。
    // 这些属性都读 cityTickMs（每秒推进），借它把自己刷新一遍。
    readonly property real dayProgress: {
        const now = new Date(root.cityTickMs > 0 ? root.cityTickMs : Date.now())
        const start = new Date(now.getFullYear(), now.getMonth(), now.getDate())
        return Math.max(0, Math.min(1, (now.getTime() - start.getTime()) / 86400000))
    }
    readonly property string dayProgressText: {
        const now = new Date(root.cityTickMs > 0 ? root.cityTickMs : Date.now())
        const start = new Date(now.getFullYear(), now.getMonth(), now.getDate())
        const remainMs = Math.max(0, 86400000 - (now.getTime() - start.getTime()))
        const hours = Math.floor(remainMs / 3600000)
        const minutes = Math.floor((remainMs % 3600000) / 60000)
        return I18n.t("今天已过") + " " + Math.round(root.dayProgress * 100) + "%"
               + " · " + I18n.t("距明天") + " " + hours + " " + I18n.t("小时")
               + " " + minutes + " " + I18n.t("分")
    }
    // 下一个要响的闹钟：跳过已关闭的；非「每天」的只算今天还没过的。
    readonly property var nextAlarm: {
        const engine = root.alarmEngine
        if (!engine || !engine.alarms) return null
        const model = engine.alarms
        const now = new Date(root.cityTickMs > 0 ? root.cityTickMs : Date.now())
        let best = null
        for (let i = 0; i < model.count; ++i) {
            const item = model.get(i)
            if (!item.alarmEnabled) continue
            const at = new Date(now.getFullYear(), now.getMonth(), now.getDate(),
                                item.hour, item.minute, 0, 0)
            if (at.getTime() <= now.getTime()) {
                if (!item.repeatDaily) continue
                at.setDate(at.getDate() + 1)
            }
            if (!best || at.getTime() < best.at.getTime())
                best = { at: at, hour: item.hour, minute: item.minute, name: item.name }
        }
        return best
    }
    readonly property string nextAlarmText: {
        const info = root.nextAlarm
        if (!info) return ""
        const label = String(info.hour).padStart(2, "0") + ":" + String(info.minute).padStart(2, "0")
        const now = new Date(root.cityTickMs > 0 ? root.cityTickMs : Date.now()).getTime()
        const diffMin = Math.round((info.at.getTime() - now) / 60000)
        let when = ""
        if (diffMin <= 60) {
            when = Math.max(1, diffMin) + " " + I18n.t("分后")
        } else if (diffMin < 24 * 60) {
            const hours = Math.floor(diffMin / 60)
            const minutes = diffMin % 60
            when = hours + " " + I18n.t("小时")
                   + (minutes > 0 ? " " + minutes + " " + I18n.t("分") : "")
                   + I18n.t("后")
        } else {
            when = I18n.t("明天")
        }
        const name = info.name ? " " + info.name : ""
        return I18n.t("下一个闹钟") + " " + label + name + " · " + when
    }
    // 二十四节气：当前节气 + 距下一个节气的天数（纯本地计算，见 TimeMath.solarTerm*）。
    readonly property string solarTermText: {
        const now = root.cityTickMs > 0 ? root.cityTickMs : Date.now()
        const name = TimeMath.solarTermName(now)
        const nextName = TimeMath.nextSolarTermName(now)
        const nextMs = TimeMath.nextSolarTermMs(now)
        const today = new Date(now)
        today.setHours(0, 0, 0, 0)
        const nextDay = new Date(nextMs)
        nextDay.setHours(0, 0, 0, 0)
        const days = Math.round((nextDay.getTime() - today.getTime()) / 86400000)
        if (days <= 0)
            return I18n.t("节气") + " " + I18n.t(name) + " · " + I18n.t("今天") + I18n.t(nextName)
        return I18n.t("节气") + " " + I18n.t(name) + " · " + I18n.t("距") + I18n.t(nextName)
               + " " + days + " " + I18n.t("天")
    }
    readonly property string syncSummaryText: {
        const sync = root.timeSync
        if (!sync) return ""
        if (sync.syncing) return I18n.t("校时中")
        if (sync.syncedAt !== "")
            return I18n.t("校时") + " " + sync.syncedAt
        if (sync.lastAttemptOk && sync.lastAttempt !== "")
            return I18n.t("校时") + " " + sync.lastAttempt
        // 未校时不在左栏重复：右侧世界时钟那行已经写明「未校时，夏令时可能偏差一小时」。
        return ""
    }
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
    // 计时器页的两态判定：没开始 = 输入态（滚轮），开始/暂停/刚结束 = 运行态（圆环）。
    readonly property bool timerRunState: timerRunning || timerFinished
                                          || (timerRemainingMs > 0 && timerRemainingMs < timerTotalMs)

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
    // 编辑面板是否打开（新建与编辑共用；列表页默认不显示表单）。
    property bool alarmFormOpen: false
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
        alarmFormOpen = true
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

    function cancelAlarmEdit() {
        resetAlarmForm()
        alarmFormOpen = false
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
            if (alarmEngine.updateAlarm(editingAlarmIndex, record)) {
                resetAlarmForm()
                alarmFormOpen = false
            }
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
        else alarmFormOpen = false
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
        // column 是普通 Item（不是布局），implicitHeight 恒为 0；
        // 窄屏要靠它自己的高度撑出滚动范围，否则第二栏会被裁在视口外。
        contentHeight: root.twoPane ? height : column.height
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick
        clip: true

        // 用 Item + anchors 排「左导航 + 右内容」：ColumnLayout 在这里会让
        // Loader 的高度被 item 的隐式高度反推（卡片只拿到半屏高），
        // 而普通锚点布局的高度是确定的。
        Item {
            id: column
            width: flick.width
            height: root.twoPane ? flick.height : childrenRect.height

            // 左侧竖向导航 + 右侧全宽内容。
            //
            // 原来是整宽横排的 4 个大标签（每个 Theme.hit 高），在 1024×600 上
            // 一次性吃掉近 100px 高度，而宽度还空着；换成竖排后同样的高度
            // 用来放内容，世界时钟也不再需要卡片内滚动。
            // 顶部四个胶囊分段（与天气看板的「概览|预报」同一套控件语言）。
            // 2026-12 重做：原来的整宽横排大标签 + 双卡片换成「顶部胶囊 + 通栏内容」，
            // 时钟页再拆成「左大数字 + 右城市网格」，四页共用同一套视觉语言。
            Row {
                id: tabNav
                anchors.left: parent.left
                anchors.top: parent.top
                height: 32 * root.uiScale
                spacing: 6
                Repeater {
                    model: [{ tab: root.tabClock, label: I18n.t("时钟") },
                            { tab: root.tabTimer, label: I18n.t("计时器") },
                            { tab: root.tabStopwatch, label: I18n.t("秒表") },
                            { tab: root.tabAlarm, label: I18n.t("闹钟") }]
                    delegate: Rectangle {
                        required property var modelData
                        height: 32 * root.uiScale
                        width: tabLabel.implicitWidth + Theme.gap
                        radius: height / 2
                        color: root.tab === modelData.tab ? Theme.accent : Theme.surfaceContainerHigh
                        CarText {
                            id: tabLabel
                            anchors.centerIn: parent
                            text: modelData.label
                            fontPixelSize: Theme.fontState
                            color: root.tab === modelData.tab ? Theme.accentInk
                                                              : Theme.onSurfaceVariant
                        }
                        MouseArea {
                            anchors.fill: parent
                            onClicked: root.setTab(modelData.tab)
                        }
                    }
                }
            }

            Item {
                id: mainArea
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: tabNav.bottom
                anchors.topMargin: Theme.gap / 2
                anchors.bottom: root.twoPane ? parent.bottom : undefined
                // 窄页里 mainArea 是普通 Item（隐式高恒 0），必须跟随 tabLoader 的
                // 真实高度，否则下面整块内容高为 0，页面既滚不动也看不见。
                height: root.twoPane ? Math.max(0, column.height - tabNav.height - Theme.gap / 2)
                                     : tabLoader.height

                // 只实例化当前标签页：Loader 的隐式高度紧跟 item，
                // Flickable 的 contentHeight 不会再多出一截空白。
                Loader {
                    id: tabLoader
                    objectName: "tabLoader"
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.bottom: root.twoPane ? parent.bottom : undefined
                    // 窄页按标签页自身的真实高度算：Loader 的 implicitHeight 对普通
                    // Item 恒为 0（老写法正是这里让整页高度变成 0）。
                    height: root.twoPane ? mainArea.height : (item ? item.height : 0)
                    sourceComponent: root.tab === root.tabClock ? clockPage
                                   : root.tab === root.tabTimer ? timerPage
                                   : root.tab === root.tabStopwatch ? stopwatchPage : alarmPage
                }
            }
            Component {
                id: clockPage
                Item {
                    id: clockTab
                    objectName: "timeClockTab"
                    width: tabLoader.width
                    // 窄页把城市网格排到左栏下面，整页按内容高滚动；两栏则撑满视口。
                    height: root.twoPane ? tabLoader.height : childrenRect.height

                    // 左：表盘 + 大数字 + 日期 + 报时
                    Column {
                        id: clockLeft
                        objectName: "clockLocalPane"
                        anchors.left: parent.left
                        anchors.top: parent.top
                        width: root.twoPane
                               ? Math.min(parent.width * 0.40, 430 * root.uiScale)
                               : parent.width
                        spacing: Theme.gap / 2

                        Row {
                            spacing: Theme.gap
                            AnalogClock {
                                id: analogClock
                                objectName: "analogClock"
                                width: 108 * root.uiScale
                                height: width
                                hours: root.clockHour
                                minutes: root.clockMinute
                                seconds: root.clockSecond
                            }
                            Column {
                                anchors.verticalCenter: parent.verticalCenter
                                spacing: 2
                                CarText {
                                    text: root.clockTime
                                    fontPixelSize: Math.max(38 * root.uiScale,
                                                            Math.min(76 * root.uiScale,
                                                                     clockLeft.width * 0.30))
                                    maximumLineCount: 1
                                }
                                CarText {
                                    text: (root.timeFormat === "12"
                                           ? (root.clockAfternoon ? I18n.t("下午") : I18n.t("上午"))
                                             + " " : "")
                                          + root.clockDate + " " + root.clockWeekday
                                    fontPixelSize: Theme.fontLabel
                                    subdued: true
                                    maximumLineCount: 1
                                    elide: Text.ElideRight
                                    width: parent.width
                                }
                            }
                        }

                        Row {
                            spacing: Theme.gap / 2
                            CarText {
                                anchors.verticalCenter: parent.verticalCenter
                                text: I18n.t("系统时钟") + "，" + TimeMath.formatOffset(root.localOffset)
                                fontPixelSize: Theme.fontLabel
                                subdued: true
                            }
                            IconButton {
                                objectName: "clockAnnounce"
                                iconName: "volume_up"
                                label: I18n.t("报时")
                                onClicked: root.announceRequested(
                                    I18n.t("中国时间") + " " + root.clockTime + " " +
                                    TimeMath.formatOffset(root.localOffset))
                            }
                        }

                        // 左栏下半区：今天走到哪、下一个闹钟、校时与时区。
                        // 数据全部来自已有对象（本地时钟 / AlarmEngine / TimeSync），
                        // 不新增接口，也不编造状态：拿不到就显示中性文案。
                        Column {
                            width: parent.width
                            spacing: Theme.gap / 4

                            // 今天进度：一条细进度条 + 一行字，比纯数字更直观。
                            Item {
                                width: parent.width
                                height: 4 * root.uiScale
                                Rectangle {
                                    anchors.fill: parent
                                    radius: height / 2
                                    color: Theme.outlineVariant
                                    Rectangle {
                                        width: Math.max(0, Math.min(1, root.dayProgress)) * parent.width
                                        height: parent.height
                                        radius: parent.radius
                                        color: Theme.accent
                                    }
                                }
                            }
                            CarText {
                                width: parent.width
                                text: root.dayProgressText
                                fontPixelSize: Theme.fontLabel
                                subdued: true
                                maximumLineCount: 1
                                elide: Text.ElideRight
                            }

                            // 下一个闹钟：没有启用中的闹钟时整行隐藏，不留空位。
                            Row {
                                width: parent.width
                                spacing: Theme.gap / 2
                                visible: root.nextAlarmText !== ""
                                MaterialIcon {
                                    width: 18 * root.uiScale
                                    height: width
                                    anchors.verticalCenter: parent.verticalCenter
                                    name: "alarm"
                                    tint: Theme.onSurfaceVariant
                                }
                                CarText {
                                    width: parent.width - 18 * root.uiScale - Theme.gap / 2
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: root.nextAlarmText
                                    fontPixelSize: Theme.fontLabel
                                    maximumLineCount: 1
                                    elide: Text.ElideRight
                                }
                            }

                            // 节气：当前节气 + 距下一个几天
                            CarText {
                                width: parent.width
                                text: root.solarTermText
                                fontPixelSize: Theme.fontLabel
                                subdued: true
                                maximumLineCount: 1
                                elide: Text.ElideRight
                            }

                            // 校时状态只写「什么时候校的」；线路名不进主界面。
                            CarText {
                                width: parent.width
                                visible: root.syncSummaryText !== ""
                                text: root.syncSummaryText
                                fontPixelSize: Theme.fontLabel
                                subdued: true
                                maximumLineCount: 1
                                elide: Text.ElideRight
                            }
                        }
                    }

                    // 右：城市网格 3×2（无卡片底板）
                    Item {
                        id: cityArea
                        objectName: "clockWorldPane"
                        anchors.left: root.twoPane ? clockLeft.right : parent.left
                        anchors.leftMargin: root.twoPane ? Theme.gap : 0
                        anchors.right: parent.right
                        anchors.top: root.twoPane ? parent.top : clockLeft.bottom
                        anchors.topMargin: root.twoPane ? 0 : Theme.gap / 2
                        // 两栏：撑满右栏。窄页：高度由网格与城市目录自己算，
                        // 不能再锚 bottom —— 那会让 clockTab 的 childrenRect 依赖自身高度。
                        anchors.bottom: root.twoPane ? parent.bottom : undefined
                        height: root.twoPane ? undefined : childrenRect.height

                        // 用 Item + 锚点，不用 Row：Row 会忽略子项的 left/right 锚点
                        // （Qt 直接警告 "Cannot specify left, right ... inside Row"）。
                        Item {
                            id: worldHead
                            width: parent.width
                            height: 32 * root.uiScale
                            CarText {
                                anchors.left: parent.left
                                anchors.verticalCenter: parent.verticalCenter
                                text: I18n.t("世界时钟")
                                fontPixelSize: Theme.fontGroup
                            }
                            CarText {
                                anchors.left: parent.left
                                anchors.leftMargin: 132 * root.uiScale
                                anchors.verticalCenter: parent.verticalCenter
                                text: I18n.t("城市") + " " + root.cities.length
                                fontPixelSize: Theme.fontLabel
                                subdued: true
                            }
                            CarButton {
                                anchors.right: parent.right
                                anchors.verticalCenter: parent.verticalCenter
                                objectName: "timeCityEdit"
                                text: I18n.t("管理城市")
                                // 管理动作收进弹窗：原地展开会把城市目录顶出可视区
                                // （两栏时整页不滚），第二次点开就点不到按钮了。
                                onClicked: root.cityManageOpen = true
                            }
                        }

                        CarText {
                            id: worldHint
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: worldHead.bottom
                            text: (root.timeSync && root.timeSync.syncedAt !== "")
                                  ? I18n.t("已按校时结果校正，含夏令时")
                                  : I18n.t("未校时，夏令时可能偏差一小时")
                            fontPixelSize: Theme.fontLabel
                            subdued: true
                            maximumLineCount: 1
                            elide: Text.ElideRight
                        }
                        CarText {
                            id: worldUnavailable
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: worldHint.bottom
                            visible: root.timeSync === null
                            text: I18n.t("世界时钟不可用：校时模块未连接。")
                            fontPixelSize: Theme.fontLabel
                            color: Theme.warning
                            wrapMode: Text.Wrap
                        }

                        Grid {
                            id: cityGrid
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: worldUnavailable.visible ? worldUnavailable.bottom : worldHint.bottom
                            anchors.topMargin: Theme.gap / 2
                            columns: 3
                            columnSpacing: Theme.gap / 2
                            rowSpacing: Theme.gap / 2
                            Repeater {
                                model: root.cities
                                delegate: Item {
                                    id: cityTile
                                    required property var modelData
                                    required property int index
                                    readonly property var parts:
                                        TimeMath.cityParts(root.cityTickMs, root.zoneOffsets[index])
                                    width: (cityGrid.width - cityGrid.columnSpacing * 2) / 3
                                    height: 108 * root.uiScale

                                    AnalogClock {
                                        anchors.left: parent.left
                                        anchors.verticalCenter: parent.verticalCenter
                                        width: 64 * root.uiScale
                                        height: width
                                        hours: cityTile.parts.hour
                                        minutes: cityTile.parts.minute
                                        seconds: cityTile.parts.second
                                    }
                                    Column {
                                        anchors.left: parent.left
                                        anchors.leftMargin: 64 * root.uiScale + Theme.gap / 2
                                        anchors.right: parent.right
                                        anchors.verticalCenter: parent.verticalCenter
                                        spacing: 0
                                        CarText {
                                            width: parent.width
                                            text: I18n.t(cityTile.modelData.label)
                                            fontPixelSize: Theme.fontState
                                            maximumLineCount: 1
                                            elide: Text.ElideRight
                                        }
                                        CarText {
                                            width: parent.width
                                            text: root.timeFormat === "12"
                                                  ? TimeMath.formatHm12(cityTile.parts) + " " +
                                                    (TimeMath.isAfternoon(cityTile.parts.hour)
                                                     ? I18n.t("下午") : I18n.t("上午"))
                                                  : TimeMath.formatHm(cityTile.parts)
                                            fontPixelSize: Theme.fontLabel
                                            subdued: true
                                        }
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
                Item {
                    objectName: "timeTimerTab"
                    width: tabLoader.width
                    // 这三页是填充型（内部用 anchors.fill: parent），窄页给一屏高即可；
                    // 不能按内容高算：它们的高度本身就依赖父高，会成环。
                    height: root.twoPane ? tabLoader.height
                                         : Math.max(0, root.height - 32 * root.uiScale - Theme.gap / 2)
                    // 两态：输入（滚轮）与倒计时（圆环）。Android 平板的计时器就是这样切，
                    // 而不是左右并排两个中心。状态放在 root 上：Component 内引用自身 id
                    // 在 QML 里并不可靠（实测两个分支同时可见）。

                    // ===== 输入态：预设 + 滚轮 + 开始 =====
                    Item {
                        anchors.fill: parent
                        visible: !root.timerRunState

                        // 快捷键竖排在左边缘：横排在最上面时每个只有 34px 高，
                        // 触屏上点不中（用户实测），而且顶部会占掉一整行高度。
                        Column {
                            id: timerPresets
                            anchors.left: parent.left
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: Theme.gap / 2
                            Repeater {
                                model: [1, 3, 5, 10, 15, 30]
                                delegate: Rectangle {
                                    required property int modelData
                                    width: 60 * root.uiScale
                                    height: 48 * root.uiScale
                                    radius: height / 2
                                    color: root.timerPresetMinutes === modelData
                                           ? Theme.accent : Theme.surfaceContainerHigh
                                    CarText {
                                        id: presetText
                                        anchors.centerIn: parent
                                        text: modelData + I18n.t("分")
                                        fontPixelSize: Theme.fontState
                                        color: root.timerPresetMinutes === modelData
                                               ? Theme.accentInk : Theme.onSurfaceVariant
                                    }
                                    MouseArea {
                                        anchors.fill: parent
                                        onClicked: root.applyPreset(modelData)
                                    }
                                }
                            }
                        }

                        Row {
                            id: timerWheels
                            anchors.horizontalCenter: parent.horizontalCenter
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.verticalCenterOffset: -Theme.gap
                            spacing: Theme.gap

                            Column {
                                spacing: 0
                                CarText {
                                    width: parent.width
                                    horizontalAlignment: Text.AlignHCenter
                                    text: I18n.t("时")
                                    fontPixelSize: Theme.fontLabel
                                    subdued: true
                                }
                                Wheel {
                                    objectName: "timerHourWheel"
                                    width: 96 * root.uiScale
                                    caption: I18n.t("时")
                                    maximum: 23
                                    value: root.timerHours
                                    onScrolled: function(next) { root.timerHours = next }
                                }
                            }
                            Column {
                                spacing: 0
                                CarText {
                                    width: parent.width
                                    horizontalAlignment: Text.AlignHCenter
                                    text: I18n.t("分")
                                    fontPixelSize: Theme.fontLabel
                                    subdued: true
                                }
                                Wheel {
                                    objectName: "timerMinuteWheel"
                                    width: 96 * root.uiScale
                                    caption: I18n.t("分")
                                    maximum: 59
                                    value: root.timerMinutes
                                    onScrolled: function(next) { root.timerMinutes = next }
                                }
                            }
                            Column {
                                spacing: 0
                                CarText {
                                    width: parent.width
                                    horizontalAlignment: Text.AlignHCenter
                                    text: I18n.t("秒")
                                    fontPixelSize: Theme.fontLabel
                                    subdued: true
                                }
                                Wheel {
                                    objectName: "timerSecondWheel"
                                    width: 96 * root.uiScale
                                    caption: I18n.t("秒")
                                    maximum: 59
                                    value: root.timerSeconds
                                    onScrolled: function(next) { root.timerSeconds = next }
                                }
                            }
                        }

                        IconButton {
                            objectName: "timerToggle"
                            anchors.horizontalCenter: parent.horizontalCenter
                            anchors.bottom: parent.bottom
                            anchors.bottomMargin: Theme.gap
                            iconName: "play_arrow"
                            label: I18n.t("开始")
                            filled: true
                            glyphSize: 30 * root.uiScale
                            enabled: root.timerTotalMs > 0
                            onClicked: root.startCountdown()
                        }
                    }

                    // ===== 运行态：圆环 + 大数字 + 暂停/重置 =====
                    Item {
                        anchors.fill: parent
                        visible: root.timerRunState

                        Canvas {
                            id: timerRing
                            anchors.centerIn: parent
                            width: Math.min(parent.width, parent.height) * 0.52
                            height: width
                            onWidthChanged: requestPaint()
                            onHeightChanged: requestPaint()
                            Connections {
                                target: root
                                function onTimerProgressChanged() { timerRing.requestPaint() }
                            }
                            onPaint: {
                                const ctx = getContext("2d")
                                ctx.reset()
                                const radius = Math.min(width, height) / 2
                                const line = Math.max(6, radius * 0.055)
                                ctx.lineWidth = line
                                ctx.lineCap = "round"
                                ctx.strokeStyle = Theme.outlineVariant
                                ctx.beginPath()
                                ctx.arc(radius, radius, radius - line, 0, Math.PI * 2)
                                ctx.stroke()
                                const progress = Math.max(0, Math.min(1, root.timerProgress))
                                if (progress > 0) {
                                    ctx.strokeStyle = root.timerFinished ? Theme.warning : Theme.accent
                                    ctx.beginPath()
                                    ctx.arc(radius, radius, radius - line, -Math.PI / 2,
                                            -Math.PI / 2 + Math.PI * 2 * progress)
                                    ctx.stroke()
                                }
                            }
                        }
                        CarText {
                            objectName: "timerRemaining"
                            anchors.centerIn: parent
                            text: root.timerLabel
                            fontPixelSize: Math.min(timerRing.width * 0.26, 68 * root.uiScale)
                            maximumLineCount: 1
                        }

                        Row {
                            anchors.horizontalCenter: parent.horizontalCenter
                            anchors.bottom: parent.bottom
                            anchors.bottomMargin: Theme.gap
                            spacing: Theme.gap
                            IconButton {
                                objectName: "timerPause"
                                iconName: root.timerRunning ? "pause" : "play_arrow"
                                label: root.timerRunning ? I18n.t("暂停") : I18n.t("继续")
                                filled: true
                                glyphSize: 30 * root.uiScale
                                onClicked: root.timerRunning ? root.pauseCountdown()
                                                             : root.startCountdown()
                            }
                            IconButton {
                                objectName: "timerReset"
                                iconName: "refresh"
                                label: I18n.t("重置")
                                soft: true
                                backgroundInset: 4 * root.uiScale
                                glyphSize: 28 * root.uiScale
                                onClicked: root.resetCountdown()
                            }
                        }
                    }
                }
            }
            // ---- 秒表
            Component {
                id: stopwatchPage
                Item {
                    objectName: "timeStopwatchTab"
                    width: tabLoader.width
                    // 这三页是填充型（内部用 anchors.fill: parent），窄页给一屏高即可；
                    // 不能按内容高算：它们的高度本身就依赖父高，会成环。
                    height: root.twoPane ? tabLoader.height
                                         : Math.max(0, root.height - 32 * root.uiScale - Theme.gap / 2)

                    // 中央：大数字（秒表是单焦点工具，数字占视觉中心）
                    Item {
                        id: stopwatchTop
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        height: parent.height * 0.46

                        CarText {
                            objectName: "stopwatchDisplayBox"
                            anchors.centerIn: parent
                            anchors.verticalCenterOffset: -Theme.gap
                            // 等宽数字：秒表读数每 100ms 跳一次，非等宽字体会左右抖。
                            text: root.stopwatchMainText + root.stopwatchTenths
                            fontPixelSize: Math.max(44 * root.uiScale,
                                                    Math.min(104 * root.uiScale, width * 0.14))
                            maximumLineCount: 1
                        }

                        Row {
                            anchors.horizontalCenter: parent.horizontalCenter
                            anchors.bottom: parent.bottom
                            spacing: Theme.gap
                            IconButton {
                                objectName: "stopwatchToggle"
                                iconName: root.stopwatchRunning ? "pause" : "play_arrow"
                                label: root.stopwatchRunning ? I18n.t("暂停")
                                                             : (root.stopwatchElapsedMs > 0
                                                                ? I18n.t("继续") : I18n.t("开始"))
                                filled: true
                                // 热区仍是 48，视觉圆底收到 40：原来整块亮色圆盘过大，
                                // 和旁边的次要按钮不成比例。
                                backgroundInset: 4 * root.uiScale
                                glyphSize: 26 * root.uiScale
                                onClicked: root.toggleStopwatch()
                            }
                            IconButton {
                                objectName: "stopwatchLap"
                                iconName: "bookmark"
                                label: I18n.t("计次")
                                // 次要动作：不点也要有淡底，否则触屏上像纯图标不可点。
                                soft: true
                                backgroundInset: 4 * root.uiScale
                                glyphSize: 26 * root.uiScale
                                enabled: root.stopwatchRunning || root.stopwatchElapsedMs > 0
                                onClicked: root.addLap()
                            }
                            IconButton {
                                objectName: "stopwatchReset"
                                iconName: "refresh"
                                label: I18n.t("重置")
                                soft: true
                                backgroundInset: 4 * root.uiScale
                                glyphSize: 26 * root.uiScale
                                enabled: root.stopwatchElapsedMs > 0
                                onClicked: root.resetStopwatch()
                            }
                        }
                    }

                    // 下方：计次列表（表头 + 行）
                    Item {
                        id: stopwatchBottom
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: stopwatchTop.bottom
                        anchors.bottom: parent.bottom

                        Rectangle {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            height: 1
                            color: Theme.outlineVariant
                            opacity: 0.5
                        }

                        CarText {
                            anchors.centerIn: parent
                            visible: root.stopwatchLaps.length === 0
                            text: I18n.t("暂无计次")
                            fontPixelSize: Theme.fontLabel
                            subdued: true
                        }

                        Item {
                            id: lapHeader
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.topMargin: Theme.gap / 2
                            height: 24 * root.uiScale
                            visible: root.stopwatchLaps.length > 0
                            CarText {
                                anchors.left: parent.left
                                text: I18n.t("计次")
                                fontPixelSize: Theme.fontLabel
                                subdued: true
                            }
                            CarText {
                                anchors.horizontalCenter: parent.horizontalCenter
                                text: I18n.t("分段")
                                fontPixelSize: Theme.fontLabel
                                subdued: true
                            }
                            CarText {
                                anchors.right: parent.right
                                text: I18n.t("总计")
                                fontPixelSize: Theme.fontLabel
                                subdued: true
                            }
                        }

                        ListView {
                            id: stopwatchLapBox
                            objectName: "stopwatchLapBox"
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: lapHeader.bottom
                            anchors.bottom: parent.bottom
                            clip: true
                            model: root.stopwatchLaps.length
                            spacing: 0
                            delegate: Item {
                                required property int index
                                readonly property int lapIndex: root.stopwatchLaps.length - 1 - index
                                width: ListView.view ? ListView.view.width : 0
                                height: 36 * root.uiScale
                                CarText {
                                    anchors.left: parent.left
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: I18n.t("计次") + " " + (lapIndex + 1)
                                    fontPixelSize: Theme.fontLabel
                                }
                                CarText {
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: "+" + TimeMath.formatStopwatch(root.lapSplit(lapIndex))
                                    fontPixelSize: Theme.fontLabel
                                    subdued: true
                                }
                                CarText {
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: TimeMath.formatStopwatch(root.stopwatchLaps[lapIndex])
                                    fontPixelSize: Theme.fontLabel
                                }
                            }
                        }
                    }
                }
            }
            // ---- 闹钟（数据与响铃由 AlarmEngine 持有）
            Component {
                id: alarmPage
                Item {
                    objectName: "timeAlarmTab"
                    width: tabLoader.width
                    // 这三页是填充型（内部用 anchors.fill: parent），窄页给一屏高即可；
                    // 不能按内容高算：它们的高度本身就依赖父高，会成环。
                    height: root.twoPane ? tabLoader.height
                                         : Math.max(0, root.height - 32 * root.uiScale - Theme.gap / 2)

                    // 列表占满整页；新建/编辑走右下角浮动按钮 + 覆盖层面板。
                    // Android 平板的闹钟页就是这个形态：列表是主体，表单不常驻。
                    GridLayout {
                        anchors.fill: parent
                        columns: 1
        TimePane {
            flat: true
            Layout.fillWidth: true
            Layout.fillHeight: root.twoPane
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
                delegate: Item {
                    id: alarmRow
                    required property int index
                    required property int hour
                    required property int minute
                    required property bool repeatDaily
                    required property bool alarmEnabled
                    required property string name
                    required property int ringSeconds
                    required property int snoozeMinutes
                    Layout.fillWidth: true
                    implicitHeight: Math.max(Theme.hit, 48 * root.uiScale)

                    // 点整行回填到左栏编辑。MouseArea 垫在下面（z 最低），
                    // 开关与删除按钮盖子上面，仍然各自响应自己的点击。
                    MouseArea {
                        objectName: "alarmRowTap" + alarmRow.index
                        anchors.fill: parent
                        z: -1
                        acceptedButtons: Qt.LeftButton
                        onClicked: root.beginEditAlarm(alarmRow.index)
                        Accessible.name: I18n.t("编辑这个闹钟")
                    }
                    RowLayout {
                        anchors.fill: parent
                        spacing: Theme.gap
                        Rectangle {
                            Layout.preferredWidth: 104 * root.uiScale
                            implicitHeight: 44 * root.uiScale
                            radius: Theme.shapeMedium
                            color: Theme.surfaceContainerHigh
                            border.width: 1
                            border.color: alarmRow.index === root.editingAlarmIndex
                                          ? Theme.accent : Theme.outlineVariant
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
                            CarText {
                                Layout.fillWidth: true
                                maximumLineCount: 1
                                elide: Text.ElideRight
                                fontPixelSize: Theme.fontCaption
                                text: (alarmRow.repeatDaily ? I18n.t("每天") : I18n.t("仅一次")) + "，" +
                                      alarmRow.ringSeconds + I18n.t("秒") + "，" +
                                      I18n.t("再响") + " " + alarmRow.snoozeMinutes + I18n.t("分")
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
                            onClicked: root.alarmEngine.removeAlarm(alarmRow.index)
                        }
                    }
                }
            }
        }
        TimePane {
            flat: true
            objectName: "alarmUnavailablePane"
            Layout.fillWidth: true
            visible: root.alarmEngine === null
            iconName: "alarm"
            accentColor: "#ff6584"
            title: I18n.t("闹钟不可用")
            subtitle: I18n.t("闹钟引擎未连接")
        }
                    }

                    IconButton {
                        objectName: "alarmAddFab"
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        anchors.margins: Theme.gap
                        z: 30
                        iconName: "add"
                        label: root.editingAlarm ? I18n.t("编辑闹钟") : I18n.t("新建闹钟")
                        filled: true
                        glyphSize: 30 * root.uiScale
                        visible: root.alarmEngine !== null && !root.alarmFormOpen
                        onClicked: {
                            root.resetAlarmForm()
                            root.alarmFormOpen = true
                        }
                    }

                    // 新建/编辑闹钟：底部滑入面板。
                    // 原来的居中大卡片（600×620 + TimePane 外壳）和设置页/天气弹层观感割裂，
                    // 尺寸也随内容忽大忽小；现在统一成「贴底、上圆角、标题 + 内容 + 底部操作」。
                    //
                    // 用 Loader 按需实例化（同铃声选择层）：面板里的 RowLayout/StepperBox 在
                    // 页面启动初期（容器只有几十像素宽）会被反复 polish，实测刷出 Layout
                    // polish loop；不可见时干脆不要存在。
                    Loader {
                        id: alarmFormLayer
                        anchors.fill: parent
                        z: 40
                        active: root.alarmFormOpen
                        sourceComponent: alarmFormComponent
                    }
                    Component {
                        id: alarmFormComponent
                    Item {
                        id: alarmEditPane
                        anchors.fill: parent
                        objectName: "alarmEditPane"
                        // 面板当前语义（新建/编辑）：回归用例与无障碍都读它。
                        readonly property string title: root.editingAlarm
                                                        ? I18n.t("编辑闹钟") : I18n.t("新建闹钟")

                        Rectangle {
                            anchors.fill: parent
                            color: "#99040b14"
                            MouseArea {
                                anchors.fill: parent
                                onClicked: root.cancelAlarmEdit()
                            }
                        }

                        Rectangle {
                            id: alarmSheet
                            // 尺寸带上下限：面板宽会跟着外层容器走，而容器在标签页
                            // 装载的一两帧里可能只有几十像素宽；没有下限时内部固定
                            // 宽度的行（步进器/图标按钮）撑不下，ColumnLayout 会在
                            // polish 阶段反复分配，报 Layout polish loop。
                            readonly property real sheetMaxWidth: 640 * root.uiScale
                            readonly property real sheetMinWidth: Math.min(parent ? parent.width : 0,
                                                                           320 * root.uiScale)
                            x: Math.max(0, (parent ? parent.width : 0) - width) / 2
                            width: Math.max(sheetMinWidth,
                                            Math.min(sheetMaxWidth,
                                                     (parent ? parent.width : 0) - Theme.gap))
                            height: Math.max(240 * root.uiScale,
                                             Math.min((parent ? parent.height : 0) - Theme.gap,
                                                      Theme.hit * 10.5 * root.uiScale))
                            radius: Theme.shapeExtraLarge
                            color: Theme.surfaceContainerHigh
                            border.color: Theme.outline
                            border.width: 1
                            clip: true
                            // 从底部滑入：先放到屏幕外，再动画回贴底位置。
                            y: parent.height
                            Component.onCompleted: {
                                y = parent.height
                                slideIn.restart()
                            }
                            NumberAnimation {
                                id: slideIn
                                target: alarmSheet
                                property: "y"
                                to: Math.max(0, alarmSheet.parent ? alarmSheet.parent.height - alarmSheet.height : 0)
                                duration: 220
                                easing.type: Easing.OutCubic
                            }
                            // 动画结束后贴底；窗口尺寸变化时也保持贴底。
                            Binding {
                                target: alarmSheet
                                property: "y"
                                value: Math.max(0, alarmSheet.parent ? alarmSheet.parent.height - alarmSheet.height : 0)
                                when: !slideIn.running
                            }

                            ColumnLayout {
                                anchors.fill: parent
                                anchors.margins: Theme.gap
                                spacing: Theme.gap / 2

                                // 标题行：标题 + 关闭（图标，不写文字按钮）
                                RowLayout {
                                    Layout.fillWidth: true
                                    CarText {
                                        Layout.fillWidth: true
                                        heading: true
                                        maximumLineCount: 1
                                        elide: Text.ElideRight
                                        text: alarmEditPane.title
                                    }
                                    IconButton {
                                        objectName: "alarmFormClose"
                                        iconName: "close"
                                        label: I18n.t("关闭")
                                        onClicked: root.cancelAlarmEdit()
                                    }
                                }

                                Flickable {
                                    Layout.fillWidth: true
                                    Layout.fillHeight: true
                                    clip: true
                                    contentWidth: width
                                    contentHeight: alarmBody.implicitHeight
                                    boundsBehavior: Flickable.StopAtBounds
                                    flickableDirection: Flickable.VerticalFlick

                                    // 表单正文：普通 Column + anchors 排每一行。
                                    // 这里刻意不用 RowLayout/ColumnLayout：面板在「宽度还没定型」
                                    // 的一两帧里，Layout 会因为填充宽的行与固定宽的行反复分配，
                                    // 触发 Layout polish loop（实测整窗卡死）。行内用 anchors 后
                                    // 宽度只由父项单向决定，没有反馈链。
                                    Column {
                                        id: alarmBody
                                        width: parent.width
                                        spacing: Theme.gap / 2

                                        // 时间：时 : 分 两个步进器，水平居中
                                        Item {
                                            width: parent.width
                                            height: Math.max(timeRow.implicitHeight, 44 * root.uiScale)
                                            Row {
                                                id: timeRow
                                                anchors.horizontalCenter: parent.horizontalCenter
                                                anchors.verticalCenter: parent.verticalCenter
                                                spacing: Theme.gap / 2
                                                StepperBox {
                                                    objectName: "alarmHourStepper"
                                                    compact: true
                                                    value: root.alarmHour
                                                    maximum: 23
                                                    caption: I18n.t("时")
                                                    onAdjusted: function(delta) {
                                                        root.alarmHour = (root.alarmHour + delta + 24) % 24
                                                    }
                                                }
                                                CarText {
                                                    anchors.verticalCenter: parent.verticalCenter
                                                    heading: true
                                                    text: ":"
                                                }
                                                StepperBox {
                                                    objectName: "alarmMinuteStepper"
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

                                        // 重复：标题在左、开关在右
                                        Item {
                                            width: parent.width
                                            height: Theme.hit
                                            CarText {
                                                anchors.left: parent.left
                                                anchors.verticalCenter: parent.verticalCenter
                                                text: I18n.t("重复")
                                                maximumLineCount: 1
                                            }
                                            Switch {
                                                id: alarmRepeatSwitch
                                                objectName: "alarmRepeatSwitch"
                                                anchors.right: parent.right
                                                anchors.verticalCenter: parent.verticalCenter
                                                text: I18n.t("每天")
                                                implicitHeight: Theme.hit
                                                Binding { target: alarmRepeatSwitch; property: "checked"; value: root.alarmRepeatDaily }
                                                onClicked: root.alarmRepeatDaily = !root.alarmRepeatDaily
                                                Accessible.name: I18n.t("每天")
                                            }
                                        }

                                        // 名称
                                        CarField {
                                            id: alarmNameField
                                            objectName: "alarmNameField"
                                            width: parent.width
                                            text: root.alarmName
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

                                        // 铃声：图标 + 当前值 + 三个动作（默认 / 试听 / 选择）
                                        Item {
                                            width: parent.width
                                            height: Theme.hit
                                            MaterialIcon {
                                                id: ringtoneGlyph
                                                anchors.left: parent.left
                                                anchors.verticalCenter: parent.verticalCenter
                                                width: 18 * root.uiScale
                                                height: width
                                                name: "volume_up"
                                                tint: Theme.onSurfaceVariant
                                            }
                                            CarText {
                                                objectName: "alarmRingtoneName"
                                                anchors.left: ringtoneGlyph.right
                                                anchors.leftMargin: Theme.gap / 2
                                                anchors.right: ringtoneActions.left
                                                anchors.rightMargin: Theme.gap / 2
                                                anchors.verticalCenter: parent.verticalCenter
                                                maximumLineCount: 1
                                                elide: Text.ElideMiddle
                                                text: root.alarmEngine
                                                      ? root.alarmEngine.ringtoneLabel(root.alarmRingtone)
                                                      : I18n.t("未选择（仅语音播报）")
                                            }
                                            Row {
                                                id: ringtoneActions
                                                anchors.right: parent.right
                                                anchors.verticalCenter: parent.verticalCenter
                                                spacing: Theme.gap / 4
                                                IconButton {
                                                    objectName: "alarmRingtoneDefault"
                                                    iconName: "refresh"
                                                    label: I18n.t("默认铃声")
                                                    soft: true
                                                    enabled: root.alarmEngine !== null &&
                                                             root.alarmRingtone !== root.alarmEngine.defaultRingtone
                                                    onClicked: {
                                                        root.alarmRingtone = root.alarmEngine.defaultRingtone
                                                        root.alarmEngine.stopPreview()
                                                    }
                                                }
                                                IconButton {
                                                    objectName: "alarmRingtonePreview"
                                                    iconName: root.alarmEngine && root.alarmEngine.previewing ? "stop" : "play_arrow"
                                                    label: root.alarmEngine && root.alarmEngine.previewing ? I18n.t("停止试听") : I18n.t("试听铃声")
                                                    soft: true
                                                    onClicked: if (root.alarmEngine)
                                                                   root.alarmEngine.togglePreview(root.alarmRingtone,
                                                                                                  root.alarmRingtoneStartMs)
                                                }
                                                IconButton {
                                                    objectName: "alarmRingtoneButton"
                                                    iconName: "folder"
                                                    label: I18n.t("选择铃声")
                                                    soft: true
                                                    onClicked: root.openRingtonePicker()
                                                }
                                            }
                                        }

                                        // 自选铃声的片段起点（仅非默认铃声时出现）
                                        Item {
                                            width: parent.width
                                            height: Theme.hit
                                            visible: root.alarmRingtone !== "" &&
                                                     (!root.alarmEngine ||
                                                      root.alarmRingtone !== root.alarmEngine.defaultRingtone)
                                            CarText {
                                                anchors.left: parent.left
                                                anchors.right: clipActions.left
                                                anchors.rightMargin: Theme.gap / 2
                                                anchors.verticalCenter: parent.verticalCenter
                                                maximumLineCount: 1
                                                elide: Text.ElideRight
                                                text: I18n.t("片段起点") + "，" + I18n.t("15 秒")
                                            }
                                            Row {
                                                id: clipActions
                                                anchors.right: parent.right
                                                anchors.verticalCenter: parent.verticalCenter
                                                spacing: Theme.gap / 4
                                                IconButton {
                                                    objectName: "alarmClipBack"
                                                    iconName: "remove"
                                                    label: I18n.t("片段起点提前")
                                                    soft: true
                                                    onClicked: root.alarmRingtoneStartMs =
                                                        Math.max(0, root.alarmRingtoneStartMs - 5000)
                                                }
                                                CarText {
                                                    objectName: "alarmClipStartLabel"
                                                    anchors.verticalCenter: parent.verticalCenter
                                                    heading: true
                                                    maximumLineCount: 1
                                                    horizontalAlignment: Text.AlignHCenter
                                                    text: root.alarmEngine
                                                          ? root.alarmEngine.clipStartLabel(
                                                                { ringtoneStartMs: root.alarmRingtoneStartMs }) : "00:00"
                                                }
                                                IconButton {
                                                    objectName: "alarmClipForward"
                                                    iconName: "add"
                                                    label: I18n.t("片段起点推后")
                                                    soft: true
                                                    onClicked: root.alarmRingtoneStartMs =
                                                        Math.min(300000, root.alarmRingtoneStartMs + 5000)
                                                }
                                            }
                                        }

                                        // 响铃时长
                                        Item {
                                            width: parent.width
                                            height: Math.max(durationRow.implicitHeight, 48 * root.uiScale)
                                            CarText {
                                                anchors.left: parent.left
                                                anchors.verticalCenter: parent.verticalCenter
                                                maximumLineCount: 1
                                                text: I18n.t("响铃时长")
                                            }
                                            Row {
                                                id: durationRow
                                                anchors.right: parent.right
                                                anchors.verticalCenter: parent.verticalCenter
                                                spacing: Theme.gap / 2
                                                StepperBox {
                                                    objectName: "alarmDurationStepper"
                                                    value: root.alarmRingSeconds
                                                    maximum: 120
                                                    caption: I18n.t("响铃时长")
                                                    onAdjusted: function(delta) {
                                                        root.alarmRingSeconds = TimeMath.clamp(root.alarmRingSeconds + delta * 5, 5, 120)
                                                    }
                                                }
                                                CarText {
                                                    anchors.verticalCenter: parent.verticalCenter
                                                    maximumLineCount: 1
                                                    text: I18n.t("秒")
                                                }
                                            }
                                        }

                                        // 再响间隔
                                        Item {
                                            width: parent.width
                                            height: Math.max(snoozeRow.implicitHeight, 48 * root.uiScale)
                                            CarText {
                                                anchors.left: parent.left
                                                anchors.verticalCenter: parent.verticalCenter
                                                maximumLineCount: 1
                                                text: I18n.t("再响间隔")
                                            }
                                            Row {
                                                id: snoozeRow
                                                anchors.right: parent.right
                                                anchors.verticalCenter: parent.verticalCenter
                                                spacing: Theme.gap / 2
                                                StepperBox {
                                                    objectName: "alarmSnoozeStepper"
                                                    value: root.alarmSnoozeMinutes
                                                    maximum: 30
                                                    caption: I18n.t("再响间隔")
                                                    onAdjusted: function(delta) {
                                                        root.alarmSnoozeMinutes = TimeMath.clamp(root.alarmSnoozeMinutes + delta, 1, 30)
                                                    }
                                                }
                                                CarText {
                                                    anchors.verticalCenter: parent.verticalCenter
                                                    maximumLineCount: 1
                                                    text: I18n.t("分")
                                                }
                                            }
                                        }
                                    }
                                }

                                // 底部固定操作行：取消（编辑态）+ 保存
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: Theme.gap / 2
                                    Item { Layout.fillWidth: true }
                                    CarButton {
                                        objectName: "alarmCancelEditButton"
                                        visible: root.editingAlarm
                                        text: I18n.t("取消")
                                        onClicked: root.cancelAlarmEdit()
                                        compact: true
                                        iconName: "close"
                                    }
                                    CarButton {
                                        iconName: "alarm"
                                        compact: true
                                        objectName: "alarmAddButton"
                                        accent: true
                                        text: root.editingAlarm ? I18n.t("保存修改") : I18n.t("添加闹钟")
                                        onClicked: root.saveAlarm()
                                    }
                                }
                            }
                        }
                    }
                    }
                }
            }

        }
    }

    // 管理城市：页内弹窗（不再原地展开）。
    // 原地展开会把城市目录顶到可视区之外——两栏时整页不滚，第二次打开就点不到。
    // 用 Loader 按需实例化：弹窗里的 Repeater + Layout 常驻会让页面反复 polish。
    Loader {
        id: cityManageLayer
        anchors.fill: parent
        z: 55
        active: root.cityManageOpen
        sourceComponent: cityManageComponent
    }
    Component {
        id: cityManageComponent
        Item {
            anchors.fill: parent
            objectName: "cityManageLayer"

            Rectangle {
                anchors.fill: parent
                color: "#99040b14"
                MouseArea {
                    anchors.fill: parent
                    onClicked: root.cityManageOpen = false
                }
            }

            Rectangle {
                anchors.centerIn: parent
                width: Math.min(parent.width - Theme.gap * 2, 560 * root.uiScale)
                height: Math.min(parent.height - Theme.gap * 2, 620 * root.uiScale)
                radius: Theme.shapeLarge
                // 与天气的地点弹层同一套观感：比页面背景亮一档、描边、圆角。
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
                        CarText {
                            Layout.fillWidth: true
                            heading: true
                            maximumLineCount: 1
                            text: I18n.t("管理城市")
                        }
                        IconButton {
                            objectName: "cityManageClose"
                            iconName: "close"
                            label: I18n.t("关闭")
                            onClicked: root.cityManageOpen = false
                        }
                    }

                    Flickable {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        contentWidth: width
                        contentHeight: cityBody.implicitHeight
                        boundsBehavior: Flickable.StopAtBounds
                        flickableDirection: Flickable.VerticalFlick

                        ColumnLayout {
                            id: cityBody
                            width: parent.width
                            spacing: Theme.gap / 2

                            CarText {
                                Layout.fillWidth: true
                                subdued: true
                                fontPixelSize: Theme.fontCaption
                                text: I18n.t("已选城市") + " " + root.cities.length
                            }

                            Repeater {
                                model: root.cities
                                delegate: RowLayout {
                                    required property var modelData
                                    required property int index
                                    Layout.fillWidth: true
                                    spacing: Theme.gap / 2

                                    CarText {
                                        Layout.fillWidth: true
                                        maximumLineCount: 1
                                        elide: Text.ElideRight
                                        text: I18n.t(modelData.label) + "   "
                                              + TimeMath.formatOffset(root.zoneOffsets[index])
                                    }
                                    IconButton {
                                        iconName: "delete"
                                        label: I18n.t("移除")
                                        soft: true
                                        // 至少留一个城市：删到最后一个时置灰，不弹提示。
                                        enabled: root.cities.length > 1
                                        onClicked: root.toggleCity(modelData.id)
                                    }
                                }
                            }

                            CarText {
                                Layout.fillWidth: true
                                Layout.topMargin: Theme.gap / 2
                                subdued: true
                                fontPixelSize: Theme.fontCaption
                                text: I18n.t("添加城市")
                            }

                            Flow {
                                Layout.fillWidth: true
                                spacing: Theme.gap / 2
                                Repeater {
                                    model: root.cityCatalog
                                    delegate: CarButton {
                                        required property var modelData
                                        text: I18n.t(modelData.label)
                                        checked: root.timeSync ? root.timeSync.hasZone(modelData.id) : false
                                        onClicked: root.toggleCity(modelData.id)
                                        Accessible.name: I18n.t(modelData.label) + " " +
                                            (checked ? I18n.t("已添加") : I18n.t("未添加"))
                                    }
                                }
                            }
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        Item { Layout.fillWidth: true }
                        CarButton {
                            objectName: "cityManageDone"
                            text: I18n.t("完成")
                            accent: true
                            onClicked: root.cityManageOpen = false
                        }
                    }
                }
            }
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
                color: Theme.surface
                border.color: Theme.outline
                border.width: 1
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
                            text: I18n.t("支持 mp3 / wav / m4a / ogg；只列出这些格式，且受文件管理沙箱限制。")
                        }
                        CarButton {
                            iconName: "notifications"
                            compact: true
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

    // 可复用的数值步进器：48px 加减按钮 + 大数字，触屏优先。
    // 圆角数字框：数字与 ± 同框；点数字聚焦并请求内置键盘。
    component StepperBox: Rectangle {
        id: box
        property int value: 0
        property int maximum: 59
        property string caption: ""
        property bool compact: false      // 紧凑形态：按钮 42、数字框 48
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
        border.width: 1
        border.color: Theme.outlineVariant
        RowLayout {
            id: stepperRow
            anchors.centerIn: parent
            spacing: 2 * root.uiScale
            IconButton {
                iconName: "remove"
                label: I18n.t("减少") + " " + box.caption
                implicitWidth: box.compact ? 42 * root.uiScale : Theme.hit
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
                implicitWidth: box.compact ? 42 * root.uiScale : Theme.hit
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
