import QtQuick
import "TimeMath.js" as TimeMath

// 校时状态拥有者：在 Main.qml 实例化一次，设置页的「时间与报时」分区与时钟页的
// 世界时钟共用同一份状态（城市选择、同步到的偏移、线路状态）。
//
// 边界：
// - 只负责网络校时、时区偏移与城市选择；不渲染、不建通知层、不改主题。
// - 只有用户点「网络校时」才发请求。自动模式按 线路一 → 线路二 回退；自定义
//   模式严格只用填写的地址，失败不回退到公共接口。
// - 选中城市、接口模式与自定义地址都通过 SystemTools 的 "time/" 前缀持久化。
// - 世界时钟默认用内置标准时区表（IANA 标准偏移，不含夏令时规则），未校时的
//   城市如实按标准偏移显示，并由 UI 说明夏令时未知。
// - primaryTimeHost / fallbackTimeHost 是给测试替换接口地址的接缝，正常运行为空。
Item {
    id: sync

    readonly property var catalog: TimeMath.cityCatalog
    // 城市数量不再设上限（用户要求）：能选的就是目录里的全部城市。
    // 保留这个名字是为了兼容既有调用点与测试；值恒等于目录长度。
    readonly property int maxCities: TimeMath.cityCatalog.length

    // 默认 6 个城市（北京/东京/新加坡/伦敦/纽约/洛杉矶），与时间页历史默认一致。
    property var zones: ["Asia/Shanghai", "Asia/Tokyo", "Asia/Singapore",
                         "Europe/London", "America/New_York", "America/Los_Angeles"]
    // 只记住同步成功的偏移；城市增删不会丢掉已经查到的时区。
    property var syncedOffsets: ({})

    // 自动校时：默认开启，启动后静默同步一次、之后每 6 小时一次，失败不弹窗（无感）。
    property bool autoSync: true
    property bool silentSync: false
    property string lastAttempt: ""
    property bool lastAttemptOk: false
    property bool syncing: false
    property int syncedCount: 0
    property bool syncedOnce: false
    property string provider: ""
    property string error: ""
    property double skewMs: 0
    property string syncedAt: ""
    // 方案 §0.1：RTC 兜底的结果与原因；provider 为「RTC 本地时钟」时有效。
    property var rtcReading: ({})
    property string fallbackReason: ""
    // 需要用户确认的一句提示（自定义地址格式不对等），由 UI 侧清除。
    property string alertText: ""
    // 自动校时失败后的重试次数：启动早期网络/本地代理可能还没就绪，一次失败
    // 就等 6 小时会让界面一直挂着「上次校时未成功」。
    property int autoRetryCount: 0

    // 校时源（2026-12 换源）：worldtimeapi.org 长期不可用，换掉。
    //   线路一 timeapi.io    —— 每个城市一次请求，含真实夏令时状态；
    //   线路二 Cloudflare    —— 一次请求拿 UTC 基准 + 城市目录固定偏移，
    //                          夏令时期间 dst 城市可能差 1 小时，只做后备。
    property string primaryTimeHost: "https://timeapi.io"
    property string fallbackTimeHost: "https://www.cloudflare.com"
    property string apiMode: "auto"                  // "auto" | "custom"
    property string customHost: ""
    property var providerQueue: []
    property int providerIndex: -1
    property int syncIndex: -1
    property int syncToken: 0
    property double baseUtcMs: 0
    // 初值就是 true：QML 在 Component.onCompleted 之前就会把 zones/apiMode 的初值写进
    // 属性，若此时允许持久化，构造出的默认值会先覆盖磁盘上的真实设置，load() 再读回
    // 默认值——表现为“重启后城市/线路设置全丢”。load() 结束时才放开写入。
    property bool loading: true

    Timer {
        id: watchdog
        interval: 8000
        repeat: false
        onTriggered: sync.syncRequestFailed(sync.syncIndex, sync.syncToken, I18n.t("请求超时"))
    }

    Timer {
        interval: 6000
        running: true
        repeat: false
        onTriggered: if (sync.autoSync && !sync.syncing) sync.syncTimeSilently()
    }
    Timer {
        interval: 6 * 3600 * 1000
        running: sync.autoSync
        repeat: true
        onTriggered: if (!sync.syncing) sync.syncTimeSilently()
    }
    // 自动校时失败后的退避重试：1 分钟 → 5 分钟 → 25 分钟，最多 3 次。
    Timer {
        id: retryTimer
        repeat: false
        running: false
        onTriggered: {
            if (!sync.autoSync || sync.syncing || sync.lastAttemptOk) return
            sync.syncTimeSilently()
        }
    }

    Connections {
        target: typeof timeSyncClient !== "undefined" ? timeSyncClient : null
        function onFinished(requestId, status, body) {
            if (requestId !== sync.syncToken) return
            sync.handleSyncResponse(sync.syncIndex, status, body, requestId)
        }
        function onFailed(requestId, reason) {
            if (requestId !== sync.syncToken) return
            sync.syncRequestFailed(sync.syncIndex, requestId,
                reason === "timeout" ? I18n.t("请求超时")
              : reason === "blocked" ? I18n.t("联网已关闭")
              : I18n.t("网络不可用或服务不可达"))
        }
    }

    Component.onCompleted: sync.load()

    readonly property var cities: {
        const list = []
        for (let i = 0; i < zones.length; ++i) {
            const entry = cityById(zones[i])
            if (entry) list.push(entry)
        }
        return list
    }

    readonly property string status: {
        if (alertText !== "") return alertText
        if (syncing) {
            const current = providerIndex >= 0 && providerIndex < providerQueue.length
                ? providerLabel(providerQueue[providerIndex].id) : ""
            return I18n.t("同步中") + " " + syncedCount + "/" + cities.length +
                (current === "" ? "" : "，" + current)
        }
        if (error !== "") return error
        if (syncedOnce) {
            return I18n.t("已校时") + "，" + provider + "，" + I18n.t("偏差") + " " +
                TimeMath.formatSkew(skewMs) + "，" + syncedAt
        }
        if (apiMode === "custom")
            return I18n.t("自定义模式：只使用你填写的服务器，失败不会自动改用公共接口。")
        return I18n.t("未校时使用内置标准时区，伦敦/纽约/洛杉矶可能有夏令时偏差。")
    }

    // ------------------------------------------------------------ 持久化

    function settingRead(key, fallback) {
        if (typeof systemTools === "undefined" || !systemTools ||
            typeof systemTools.settingsRead !== "function") return fallback
        return systemTools.settingsRead(key, fallback)
    }

    function settingWrite(key, value) {
        if (typeof systemTools === "undefined" || !systemTools ||
            typeof systemTools.settingsWrite !== "function") return false
        return systemTools.settingsWrite(key, value)
    }

    function load() {
        loading = true
        apiMode = settingRead("time/api-mode", "auto") === "custom" ? "custom" : "auto"
        customHost = settingRead("time/api-host", "")
        autoSync = settingRead("time/sync-auto", "1") !== "0"
        const raw = settingRead("time/cities", "")
        if (raw !== "") {
            try {
                const list = JSON.parse(raw)
                const kept = []
                for (let i = 0; i < list.length; ++i)
                    if (cityById(list[i]) && kept.indexOf(list[i]) < 0) kept.push(list[i])
                if (kept.length > 0) zones = kept
            } catch (error) {
                console.warn("time sync: ignoring unreadable city list")
            }
        }
        loading = false
    }

    function persistCities() {
        settingWrite("time/cities", JSON.stringify(zones))
    }

    function persistApiSettings() {
        settingWrite("time/api-mode", apiMode)
        settingWrite("time/api-host", customHost.trim())
    }

    onZonesChanged: if (!loading) persistCities()
    onApiModeChanged: if (!loading) persistApiSettings()
    onCustomHostChanged: if (!loading) persistApiSettings()

    // ------------------------------------------------------------ 城市

    function cityById(id) {
        for (let i = 0; i < catalog.length; ++i)
            if (catalog[i].id === id) return catalog[i]
        return null
    }

    function hasZone(id) {
        return zones.indexOf(id) >= 0
    }

    // 返回 false 表示这次点击没有改变选择（只可能是「删到只剩一个」）。
    function toggleCity(id) {
        const list = zones.slice()
        const at = list.indexOf(id)
        if (at >= 0) {
            if (list.length <= 1) return false        // 至少保留一个城市
            list.splice(at, 1)
        } else {
            list.push(id)
        }
        zones = list
        return true
    }

    // 已校时用同步值，否则用内置标准偏移。
    function offsetOf(id) {
        const offset = syncedOffsets[id]
        if (offset !== undefined) return offset
        const zone = cityById(id)
        return zone ? zone.offset : 0
    }

    // 恢复内置时区：清掉同步结果与线路状态，城市选择保留。
    function resetZones() {
        syncedOffsets = ({})
        syncedCount = 0
        syncedOnce = false
        provider = ""
        error = ""
        alertText = ""
        skewMs = 0
        syncedAt = ""
        providerQueue = []
        providerIndex = -1
    }

    function clearAlert() {
        alertText = ""
    }

    function setAutoSync(value) {
        autoSync = value === true
        settingWrite("time/sync-auto", autoSync ? "1" : "0")
    }

    // ------------------------------------------------------------ 校时

    function buildProviderQueue() {
        if (apiMode === "custom") {
            const host = customHost.trim()
            if (!/^https?:\/\//i.test(host)) return []
            return [{ id: "custom", host: host, kind: "worldtimeapi" }]
        }
        return [{ id: "timeapi", host: primaryTimeHost, kind: "timeapi" },
                { id: "cloudflare", host: fallbackTimeHost, kind: "cloudflare" }]
    }

    function providerLabel(id) {
        if (id === "custom") return I18n.t("自定义服务器")
        if (id === "cloudflare") return I18n.t("线路二（UTC 基准）")
        return I18n.t("线路一")
    }

    // 手动校时（会弹失败提示）与自动校时（静默）分成两个入口：
    // QML 函数一旦带参数，QMetaObject::invokeMethod 就不能无参调用，测试与调用方都会踩。
    function syncTime() { doSync(false) }

    function syncTimeSilently() { doSync(true) }

    function doSync(silent) {
        if (syncing) return
        silentSync = silent === true
        // 「网络校时」关闭：一次请求都不发，保留内置标准时区。
        // 手动点校时时说清原因，自动校时只更新状态行（不弹窗、不打断）。
        if (typeof networkGate !== "undefined" && networkGate
                && typeof networkGate.allow === "function"
                && networkGate.allow("timesync") !== true) {
            error = I18n.t("联网已关闭")
            alertText = silentSync ? "" : I18n.t("联网已关闭")
            return
        }
        if (cities.length === 0) {
            alertText = I18n.t("先在时钟页添加至少一个城市再校时。")
            return
        }
        const queue = buildProviderQueue()
        if (queue.length === 0) {
            alertText = I18n.t("自定义服务器地址需以 http:// 或 https:// 开头，例如 https://time.example.com")
            return
        }
        providerQueue = queue
        providerIndex = -1
        syncedOffsets = ({})
        syncing = true
        error = ""
        alertText = ""
        syncedCount = 0
        syncedOnce = false
        provider = ""
        requestNextProvider()
    }

    function requestNextProvider() {
        if (!syncing) return
        ++providerIndex
        if (providerIndex >= providerQueue.length) { finishSync(); return }
        syncIndex = -1
        baseUtcMs = 0
        requestSyncStep()
    }

    function requestSyncStep() {
        if (!syncing) return
        const current = providerQueue[providerIndex]
        // Cloudflare trace 只有 UTC 基准：拿到之后按城市目录的固定偏移一次算完。
        if (current.kind === "cloudflare") {
            if (baseUtcMs === 0) { sendSyncRequest(-1); return }
            for (let i = 0; i < cities.length; ++i)
                applyZoneOffset(i, Number(cities[i].offset) || 0)
            finishSync()
            return
        }
        // timeapi.io 的返回只有城市墙上时间，没有偏移量，先取一次 UTC 基准。
        if (current.kind === "timeapi" && baseUtcMs === 0) { sendSyncRequest(-1); return }
        ++syncIndex
        if (syncIndex >= cities.length) {
            finishSync()
            return
        }
        sendSyncRequest(syncIndex)
    }

    function sendSyncRequest(index) {
        const current = providerQueue[providerIndex]
        const token = ++syncToken
        const zone = index < 0 ? "UTC" : cities[index].id
        const url = current.kind === "cloudflare"
            ? TimeMath.buildCloudflareTraceUrl(current.host)
            : current.kind === "timeapi"
              ? TimeMath.buildTimeApiUrl(current.host, zone)
              : TimeMath.buildWorldTimeUrl(current.host, zone)
        if (typeof timeSyncClient === "undefined" || !timeSyncClient
                || typeof timeSyncClient.fetch !== "function") {
            syncRequestFailed(index, token, I18n.t("网络校时组件不可用"))
            return
        }
        watchdog.restart()
        timeSyncClient.fetch(url, token)
    }

    function handleSyncResponse(index, status, body, token) {
        if (token !== syncToken) return
        watchdog.stop()
        if (status < 200 || status >= 300) {
            syncRequestFailed(index, token,
                status === 0 ? I18n.t("网络不可用或服务不可达") : ("HTTP " + status))
            return
        }
        const current = providerQueue[providerIndex]
        let parsed = null
        try {
            parsed = current.kind === "cloudflare" ? TimeMath.parseCloudflareTrace(body)
                   : current.kind === "timeapi"   ? TimeMath.parseTimeApiZone(body)
                                                  : TimeMath.parseWorldTimeApi(body)
        } catch (error) {
            syncRequestFailed(index, token, I18n.t("数据格式无效"))
            return
        }
        if (!parsed || !parsed.ok) {
            syncRequestFailed(index, token,
                (parsed && parsed.error) ? parsed.error : I18n.t("数据格式无效"))
            return
        }
        const now = Date.now()
        if (index < 0) {
            baseUtcMs = parsed.wallUtcMs
            skewMs = TimeMath.skewMs(baseUtcMs, now)
            requestSyncStep()
            return
        }
        const offset = current.kind === "timeapi"
            ? TimeMath.offsetFromBaselines(parsed.wallUtcMs, baseUtcMs)
            : parsed.offsetMinutes
        if (offset === null) {
            syncRequestFailed(index, token, I18n.t("数据格式无效"))
            return
        }
        applyZoneOffset(index, offset)
        if (current.kind === "worldtimeapi") skewMs = TimeMath.skewMs(parsed.serverUtcMs, now)
        requestSyncStep()
    }

    function applyZoneOffset(index, offset) {
        if (index < 0 || index >= cities.length) return
        const next = Object.assign({}, syncedOffsets)
        next[cities[index].id] = offset
        syncedOffsets = next
        ++syncedCount
    }

    function cancelRequest() {
        watchdog.stop()
        if (typeof timeSyncClient !== "undefined" && timeSyncClient
                && typeof timeSyncClient.abort === "function")
            timeSyncClient.abort(syncToken)
        ++syncToken
    }

    // 方案 §0.1「时间同步：多源 NTP + RTC 回退；边不可用不影响终端/云时钟」。
    // 所有网络线路都失败时用 RTC 给一个近似时间：只读 RTC，不改系统时钟；
    // provider 标注来源，让 UI 能区分"网络校时"与"本地兜底"。
    function applyRtcFallback(reason) {
        if (typeof rtcClock === "undefined" || !rtcClock)
            return false
        const reading = rtcClock.read()
        if (!reading || !reading.available)
            return false
        // RTC 只有秒级精度且可能漂移，但比完全不校时更接近真实时间。
        rtcReading = reading
        skewMs = reading.skewMs
        provider = I18n.t("RTC 本地时钟")
        syncedAt = TimeMath.formatHm(TimeMath.localParts(Date.now()))
        lastAttempt = syncedAt
        fallbackReason = reason
        return true
    }

    function syncRequestFailed(index, token, reason) {
        if (token !== syncToken) return
        cancelRequest()
        const current = providerQueue[providerIndex]
        if (!current) { syncing = false; return }
        const more = providerIndex + 1 < providerQueue.length
        const label = providerLabel(current.id)
        if (more) {
            // 换线路时要清掉这一路的半截结果，避免半新半旧的偏移混用。
            syncedOffsets = ({})
            syncedCount = 0
            error = label + "，" + reason
            // 手动校时时，每条线路失效都要弹出来；自动校时保持无感，只记结果。
            if (!silentSync)
                alertText = label + "，" + reason + "\n" + I18n.t("已切换到下一个校时接口。")
            requestNextProvider()
            return
        }
        syncedCount = 0
        syncing = false
        lastAttemptOk = false
        const rtcOk = applyRtcFallback(reason)
        if (rtcOk)
            syncedOnce = true
        error = rtcOk
            ? I18n.t("网络校时失败，已回退到 RTC 本地时钟")
            : I18n.t("网络校时失败：") + reason
        if (!silentSync)
            alertText = label + "，" + reason + "\n" +
                (rtcOk ? I18n.t("所有校时接口均不可用，已使用 RTC 本地时钟。")
                       : (apiMode === "custom" ? I18n.t("自定义模式不会自动改用公共接口，可切回自动后重试。")
                                               : I18n.t("所有校时接口均不可用，仍显示内置时区。")))
    }

    function finishSync() {
        cancelRequest()
        syncing = false
        if (syncedCount <= 0) {
            syncedOnce = false
            lastAttemptOk = false
            // 网络全失败：先尝试 RTC 兜底，连 RTC 都没有才退回内置时区。
            if (applyRtcFallback(I18n.t("网络不可用或服务不可达"))) {
                syncedOnce = true
                error = I18n.t("网络校时失败，已回退到 RTC 本地时钟")
                scheduleAutoRetry()
                return
            }
            error = I18n.t("网络校时失败：") + I18n.t("网络不可用或服务不可达")
            scheduleAutoRetry()
            return
        }
        syncedOnce = true
        provider = providerIndex >= 0 && providerIndex < providerQueue.length
            ? providerLabel(providerQueue[providerIndex].id) : ""
        syncedAt = TimeMath.formatHm(TimeMath.localParts(Date.now()))
        error = ""
        alertText = ""
        lastAttemptOk = true
        lastAttempt = syncedAt
        autoRetryCount = 0
        retryTimer.stop()
    }

    // 只在「自动校时」失败时重试：手动点的那次失败已经有弹窗，不再后台加码。
    function scheduleAutoRetry() {
        if (!autoSync || !silentSync) return
        if (autoRetryCount >= 3) return
        ++autoRetryCount
        retryTimer.interval = 60000 * Math.pow(5, autoRetryCount - 1)
        retryTimer.restart()
    }
}
