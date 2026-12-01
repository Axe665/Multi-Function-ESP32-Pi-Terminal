import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import Terminal.Native 1.0

// 浏览器内嵌视频播放层。
//
// 克隆自 VideoPlayer.qml 的「播放态」，原文件的视频库态整体删除（folder /
// videoRows / refresh / parentFolder / 文件列表委托 / videoFileList 全不要）。
// 维护约定：VideoPlayer.qml 那条链已冻结，本文件与它有意分叉；改原文件时
// 须评估是否需要同步到这里，但**不要**为了「复用」把两者重新合并——浏览器
// 播放器要跟着网页走，本地播放器要跟着文件目录走，两者的返回语义根本不同。
//
// 与本地播放器的主要差异：
//   1. 不做整屏过渡遮罩：在浏览器里探测候选已经完成，没有加载过程需要交代；
//   2. 顶部自带栏，返回键唯一；页面标题与域名替代文件名；
//   3. 视频列表是「当前网页的视频」，从右侧抽屉滑出，不是文件目录；
//   4. 打开/关闭由宿主属性 opened 控制，自己不碰 section，也不持有窗口状态；
//   5. 不注入任何 JS 到网页里（WebEngine 这套构建没有专有编解码器，注入
//      pause 只会干扰站点播放器状态，换不来任何收益）。

Item {
    id: root
    objectName: "browserVideoPlayerPage"

    // ── 宿主接口 ────────────────────────────────────────────────────────
    property bool opened: false
    property real uiScale: 1
    property var hostWindow: null
    // 来源页信息，由 Main.qml 在开层时写入。
    property string pageTitle: ""
    property string pageHost: ""
    property string pageUrl: ""
    // 候选列表，由 Main.qml 探测后写入。每项：
    // {src,label,w,h,vw,vh,duration,blocked,blockReason,thumb,tag}
    property var candidates: []
    // 当前播放项
    property string currentSrc: ""
    property string currentLabel: ""
    property int currentIndex: -1
    // 有可恢复的播放会话：收起播放层时暂停而不是销毁，进度和列表都留着，
    // 网页左下角会给一个「继续观看 / 结束播放」的条子。false 才表示真的结束。
    property bool sessionActive: false
    // 播放结束回调的防抖：VLC 在 Ended 期间会反复发 statusChanged。
    property bool endedHandled: false
    readonly property bool hasNext: {
        if (!candidates) return false
        for (let i = currentIndex + 1; i < candidates.length; ++i)
            if (!candidates[i].blocked) return true
        return false
    }

    signal closeRequested()
    signal refreshRequested()
    // 注意：不要再写 signal fullscreenChanged —— 下面 property bool fullscreen
    // 自动带同名的变更信号，显式声明会报 Duplicate signal name。

    // ── 播放状态 ────────────────────────────────────────────────────────
    property bool playing: false
    property bool muted: false
    property real volume: 0.8
    property int outputHeight: 480
    property string playbackError: ""
    property bool fullscreen: false
    property bool fullscreenControlsVisible: true
    property bool previousWindowMaximized: false
    property bool drawerOpen: false
    property real announcementGain: systemTools.mediaGain
    Behavior on announcementGain { NumberAnimation { duration: 120 } }

    readonly property bool compact: width < 1200 || height < 700
    // 组件初始化第一帧 root.width 还是 0，直接按比例算会得到 0 宽，抽屉里的
    // ColumnLayout 拿到 -12（margins 的两倍）的可用尺寸，Qt 会报
    // "Layout polish loop detected ... geometry=-12x-12"。给个兜底尺寸。
    readonly property real drawerWidth: width > 0 ? Math.min(400 * uiScale, width * 0.42) : 400
    // 候选数量的唯一入口。property var 在组件构造的头一帧可能还是 undefined，
    // 直接写 candidates.length 会让绑定在那一帧算出 false 并从此不再重新求值
    // （候选列表没有变化时没有任何信号把它拉回来）——空态就是这么丢的。
    readonly property int candidateCount: candidates ? candidates.length : 0
    readonly property bool candidatesEmpty: candidateCount === 0
    readonly property int playableCount: {
        let n = 0
        if (!candidates) return 0
        for (let i = 0; i < candidates.length; ++i)
            if (!candidates[i].blocked) n++
        return n
    }
    readonly property var outputFormats: [
        {height: 480, label: "480p", detail: I18n.t("省资源")},
        {height: 720, label: "720p", detail: I18n.t("平衡")},
        {height: 1080, label: "1080p", detail: I18n.t("高规格")}
    ]
    readonly property real outputFormatMenuWidth:
        Math.max(150 * root.uiScale,
                 ( ("1080p，" + I18n.t("高规格")).length * Theme.body * 0.72) + Theme.gap * 2)

    // 可见性由 opacity 驱动：关闭时淡出到 0 再隐藏，避免整层「啪」一下消失。
    visible: opacity > 0.001
    opacity: opened ? 1 : 0
    enabled: opened
    Behavior on opacity { NumberAnimation { duration: 300; easing.type: Easing.OutCubic } }
    scale: opened ? 1 : 0.985
    Behavior on scale { NumberAnimation { duration: 300; easing.type: Easing.OutCubic } }

    // ── 对外函数 ────────────────────────────────────────────────────────
    function playItem(item, referer) {
        if (!item || !item.src || item.blocked) return false
        currentSrc = String(item.src)
        currentLabel = item.label ? String(item.label) : ""
        currentIndex = candidates.indexOf(item)
        playbackError = ""
        mediaPlayer.httpReferer = referer ? String(referer) : ""
        mediaPlayer.source = currentSrc
        mediaPlayer.play()
        sessionActive = true
        return true
    }
    function playAt(index) {
        if (!candidates || index < 0 || index >= candidates.length) return false
        const item = candidates[index]
        if (item.blocked) return false
        drawerOpen = false
        return playItem(item, pageUrl)
    }
    function stopPlayback() {
        sessionActive = false
        mediaPlayer.stop()
        currentSrc = ""
        currentLabel = ""
        currentIndex = -1
        playbackError = ""
        playing = false
    }
    // 彻底结束：停播并清掉当前项。与 requestClose 的区别就是「还能不能回来」。
    function endSession() {
        stopPlayback()
        drawerOpen = false
    }
    // 播完自动接列表里的下一个；最后一个播完就停在最后一帧，不循环。
    function checkPlaybackEnded() {
        if (endedHandled || currentSrc === "") return
        if (mediaPlayer.playing || mediaPlayer.loading) return
        if (mediaPlayer.duration <= 0) return
        if (mediaPlayer.position < mediaPlayer.duration - 400) return
        endedHandled = true
        playNext()
        Qt.callLater(function() { endedHandled = false })
    }
    function playNext() {
        if (!candidates) return false
        for (let i = currentIndex + 1; i < candidates.length; ++i) {
            if (!candidates[i].blocked) return playAt(i)
        }
        return false
    }
    // VLC 的 errorString 是面向开发的英文（"VLC could not decode or read this
    // media."、403、超时……），直接上屏用户看不懂也不知道下一步做什么。
    function describeError(raw) {
        const text = String(raw || "")
        if (/403|forbidden|unauthor/i.test(text)) return I18n.t("服务器拒绝了这个视频地址，站点可能启用了防盗链")
        if (/404|not found|no such/i.test(text)) return I18n.t("视频地址已失效")
        if (/timeout|timed out|refused|unreachable/i.test(text)) return I18n.t("连接视频地址失败或超时")
        if (/unsupported|codec|format|decode/i.test(text)) return I18n.t("本地播放器不支持这个视频格式")
        return text !== "" ? text : I18n.t("无法播放这个视频")
    }
    function retryPlayback() {
        if (currentSrc === "") return
        playbackError = ""
        const source = currentSrc
        const referer = pageUrl
        mediaPlayer.stop()
        mediaPlayer.httpReferer = referer
        mediaPlayer.source = source
        mediaPlayer.play()
        sessionActive = true
    }
    function requestClose() {
        if (fullscreen) { setFullscreen(false); return }
        root.closeRequested()
    }
    function setFullscreen(value) {
        if (fullscreen === value) return
        fullscreen = value
        if (hostWindow) {
            if (value) {
                previousWindowMaximized = hostWindow.visibility === Window.Maximized
                hostWindow.showFullScreen()
            } else if (previousWindowMaximized) {
                hostWindow.showMaximized()
            } else {
                hostWindow.showNormal()
            }
        }
        fullscreenControlsVisible = true
        if (value) fullscreenControlsTimer.restart()
        else fullscreenControlsTimer.stop()
    }
    function revealFullscreenControls() {
        if (!fullscreen) return
        fullscreenControlsVisible = true
        fullscreenControlsTimer.restart()
    }
    function formatTime(ms) {
        const seconds = Math.max(0, Math.floor(ms / 1000))
        return Math.floor(seconds / 60).toString().padStart(2, "0") + ":" + (seconds % 60).toString().padStart(2, "0")
    }
    function formatSeconds(seconds) {
        if (!seconds || seconds <= 0) return ""
        return formatTime(seconds * 1000)
    }
    function chooseOutputHeight(height) {
        if (height === 1080) {
            Qt.callLater(function() { highOutputWarning.open() })
            return
        }
        outputHeight = height
    }
    function outputFormatIndex(height) {
        for (let i = 0; i < outputFormats.length; ++i)
            if (outputFormats[i].height === height) return i
        return 0
    }
    function itemDetail(item) {
        if (!item) return ""
        let parts = []
        // 真实分辨率优先；解不出来时 videoWidth 为 0，退回 DOM 显示尺寸。
        if (item.vw > 0 && item.vh > 0) parts.push(item.vw + "×" + item.vh)
        else if (item.w > 0 && item.h > 0) parts.push(item.w + "×" + item.h)
        const dur = formatSeconds(item.duration)
        if (dur !== "") parts.push(dur)
        return parts.join(" · ")
    }

    onOpenedChanged: {
        if (opened) {
            playbackError = ""
            fullscreenControlsVisible = true
            // 从「继续观看」回来：会话还在就直接续播，不重新拉流。
            if (sessionActive && mediaPlayer.source.toString() !== "") mediaPlayer.play()
            return
        }
        drawerOpen = false
        if (fullscreen) setFullscreen(false)
        // 收起 = 暂停。销毁解码器会让进度和缓冲全丢，用户再点「继续观看」
        // 就得从头拉一遍网络流。
        if (sessionActive) mediaPlayer.pause()
        else stopPlayback()
    }
    onCurrentIndexChanged: {
        if (outputFormatCombo) outputFormatCombo.currentIndex = outputFormatIndex(outputHeight)
    }
    onOutputHeightChanged: {
        if (outputFormatCombo) outputFormatCombo.currentIndex = outputFormatIndex(outputHeight)
    }

    // 全屏时返回键只有一个语义：先退全屏。非全屏时退出播放层。
    Shortcut {
        sequence: "Escape"
        enabled: root.opened
        onActivated: root.requestClose()
    }
    Timer {
        id: fullscreenControlsTimer
        interval: 3500; repeat: false
        onTriggered: if (root.fullscreen) root.fullscreenControlsVisible = false
    }

    Rectangle { anchors.fill: parent; color: "#080a0e" }

    // ── 视频区 ──────────────────────────────────────────────────────────
    Item {
        id: videoArea
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        // 全屏时顶栏隐藏、底部条浮起来，视口自己铺满。
        anchors.topMargin: root.fullscreen ? 0 : topBar.height
        anchors.bottomMargin: root.fullscreen ? 0 : bottomBar.height

        VlcVideoItem {
            id: mediaPlayer
            objectName: "browserVlcVideoOutput"
            anchors.fill: parent
            muted: root.muted
            volume: root.volume * root.announcementGain
            outputHeight: root.outputHeight
            onStatusChanged: {
                root.playing = playing
                root.checkPlaybackEnded()
            }
            onErrorChanged: root.playbackError = root.describeError(errorString)
        }
        MouseArea {
            anchors.fill: parent
            z: 1
            hoverEnabled: true
            acceptedButtons: Qt.LeftButton
            cursorShape: root.fullscreen && !root.fullscreenControlsVisible ? Qt.BlankCursor : Qt.ArrowCursor
            onPositionChanged: root.revealFullscreenControls()
            onClicked: {
                root.revealFullscreenControls()
                if (root.drawerOpen) root.drawerOpen = false
            }
        }
        ColumnLayout {
            anchors.centerIn: parent
            spacing: Theme.gap
            visible: mediaPlayer.loading
            BusyIndicator { running: visible; Layout.alignment: Qt.AlignHCenter }
            CarText { text: I18n.t("正在载入视频"); subdued: true; Layout.alignment: Qt.AlignHCenter }
        }
        // 播放失败：中文说明 + 两个出口。不给重试入口的话，用户只能关层重进，
        // 重新探测一遍候选。
        ColumnLayout {
            objectName: "browserVideoErrorPane"
            // 同空态：必须高于视频区的 MouseArea，否则「重试 / 下一个」点不动。
            z: 2
            anchors.centerIn: parent
            visible: root.playbackError !== ""
            spacing: Theme.gap / 2
            width: parent.width * 0.8
            MaterialIcon {
                name: "link_off"
                Layout.alignment: Qt.AlignHCenter
                Layout.preferredWidth: 40 * root.uiScale
                Layout.preferredHeight: 40 * root.uiScale
            }
            CarText {
                Layout.fillWidth: true
                text: root.playbackError
                color: Theme.warning
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignHCenter
            }
            RowLayout {
                Layout.alignment: Qt.AlignHCenter
                spacing: Theme.gap / 2
                CarButton {
                    compact: true
                    objectName: "browserVideoRetry"
                    iconName: "refresh"
                    text: I18n.t("重试")
                    onClicked: root.retryPlayback()
                }
                CarButton {
                    compact: true
                    objectName: "browserVideoNextCandidate"
                    iconName: "skip_next"
                    text: I18n.t("下一个")
                    enabled: root.hasNext
                    onClicked: root.playNext()
                }
            }
        }
        // 播放层开着但还没选中任何视频（候选全不可播的极端情况）。
        ColumnLayout {
            // 抽屉打开时只在左侧剩余区域居中，否则提示文字会被抽屉切掉一半。
            // z 必须高于视频区的 MouseArea(z:1)：那层是全屏的点击捕获，
            // 否则「打开视频列表」按钮收不到点击，点了像没反应。
            z: 2
            anchors.verticalCenter: parent.verticalCenter
            x: 0
            width: root.drawerOpen ? Math.max(0, parent.width - root.drawerWidth) : parent.width
            spacing: Theme.gap / 2
            visible: !mediaPlayer.loading && root.currentSrc === "" && root.playbackError === ""
            MaterialIcon {
                name: "videocam_off"
                Layout.alignment: Qt.AlignHCenter
                Layout.preferredWidth: 48 * root.uiScale
                Layout.preferredHeight: 48 * root.uiScale
            }
            CarText { text: I18n.t("尚未选择可播放的视频"); subdued: true; Layout.alignment: Qt.AlignHCenter }
            CarButton {
                objectName: "browserVideoEmptyOpenList"
                compact: true
                iconName: "playlist_play"
                text: I18n.t("打开视频列表")
                Layout.alignment: Qt.AlignHCenter
                onClicked: root.drawerOpen = true
            }
        }
    }

    // ── 顶栏：返回 / 标题+域名 / 计数 / 抽屉 ─────────────────────────────
    // 返回键全屏之外只出现在这里，底部控件条不再放返回，避免一屏两个返回。
    Rectangle {
        id: topBar
        objectName: "browserVideoTopBar"
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: root.compact ? 56 * root.uiScale : Math.max(60, Theme.hit)
        color: Theme.surfaceContainer
        visible: !root.fullscreen
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: root.compact ? Theme.gap / 2 : Theme.gap
            anchors.rightMargin: root.compact ? Theme.gap / 2 : Theme.gap
            spacing: Theme.gap / 2

            IconButton {
                objectName: "browserVideoBack"
                iconName: "arrow_back"
                label: I18n.t("回到网页")
                implicitWidth: root.compact ? 48 * root.uiScale : Theme.hit
                implicitHeight: root.compact ? 48 * root.uiScale : Theme.hit
                onClicked: root.requestClose()
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 1
                CarText {
                    objectName: "browserVideoPageTitle"
                    text: root.pageTitle !== "" ? root.pageTitle : I18n.t("网页视频")
                    // 不用 heading 的主题点数：24pt 在 52dp 的顶栏里会把域名行挤没。
                    fontPixelSize: (root.compact ? 15 : 17) * root.uiScale
                    heading: true
                    // 标题是顶栏里唯一的弹性项：minimumWidth/preferredWidth 压到 0，
                    // 空间不够时先掐标题，而不是把返回键和抽屉开关挤成 0 宽。
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    Layout.preferredWidth: 0
                    maximumLineCount: 1
                    elide: Text.ElideRight
                }
                CarText {
                    objectName: "browserVideoPageHost"
                    visible: root.pageHost !== ""
                    text: root.pageHost
                    subdued: true
                    fontPixelSize: 12 * root.uiScale
                    Layout.fillWidth: true
                    maximumLineCount: 1
                    elide: Text.ElideMiddle
                }
            }
            CarText {
                objectName: "browserVideoCount"
                text: root.candidateCount + " " + I18n.t("个视频")
                subdued: true
                Layout.preferredWidth: implicitWidth
                Layout.minimumWidth: 0
            }
            IconButton {
                objectName: "browserVideoDrawerToggle"
                iconName: "playlist_play"
                label: root.drawerOpen ? I18n.t("关闭视频列表") : I18n.t("视频列表")
                Accessible.name: label
                // 常亮白底 + 深色图标：这个按钮是列表的唯一常驻入口，深色顶栏上
                // 只留一个细白图标根本看不见。抽屉开没开由抽屉自己表示。
                filled: true
                accentColor: "#ffffff"
                enabled: root.candidateCount > 0
                implicitWidth: root.compact ? 48 * root.uiScale : Theme.hit
                implicitHeight: root.compact ? 48 * root.uiScale : Theme.hit
                onClicked: root.drawerOpen = !root.drawerOpen
            }
        }
    }

    // ── 底部／全屏控件条：进度 / 播放 / 音量 / 全屏 ───────────────────────
    // 只有一份：非全屏时贴在底部成栏，全屏时浮在画面之上并 3.5 秒后自动隐藏。
    ColumnLayout {
        id: bottomBar
        objectName: "browserVideoBottomBar"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        z: root.fullscreen ? 5 : 0
        visible: root.fullscreen ? root.fullscreenControlsVisible : true
        // 用 anchors 定位的 ColumnLayout，height 不会自动等于 implicitHeight，
        // 不显式绑定就只有塌成 0 高、内容溢出到视口外。videoArea 的
        // bottomMargin 也读这个高度，绑不上会把画面区算大。
        height: implicitHeight
        spacing: root.compact ? 2 : Theme.gap / 2
        anchors.leftMargin: root.compact ? Theme.gap / 2 : Theme.gap
        anchors.rightMargin: root.compact ? Theme.gap / 2 : Theme.gap
        anchors.bottomMargin: root.compact ? Theme.gap / 2 : Theme.gap * 0.75

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: Theme.outlineVariant
            visible: root.fullscreen
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.gap / 2
            CarText { text: root.formatTime(mediaPlayer.position); fontPixelSize: 12 * root.uiScale; subdued: true }
            Slider {
                Layout.fillWidth: true
                from: 0
                to: Math.max(1, mediaPlayer.duration)
                value: mediaPlayer.position
                enabled: mediaPlayer.seekable
                onMoved: mediaPlayer.position = value
            }
            CarText { text: root.formatTime(mediaPlayer.duration); fontPixelSize: 12 * root.uiScale; subdued: true }
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: root.compact ? 2 : Theme.gap / 2
            IconButton {
                iconName: "stop"
                label: I18n.t("停止")
                implicitWidth: root.compact ? 48 * root.uiScale : Theme.hit
                implicitHeight: root.compact ? 48 * root.uiScale : Theme.hit
                onClicked: root.stopPlayback()
            }
            IconButton {
                iconName: root.playing ? "pause" : "play_arrow"
                label: root.playing ? I18n.t("暂停") : I18n.t("继续播放")
                implicitWidth: root.compact ? 48 * root.uiScale : Theme.hit
                implicitHeight: root.compact ? 48 * root.uiScale : Theme.hit
                filled: true
                onClicked: root.playing ? mediaPlayer.pause() : mediaPlayer.play()
            }
            Item { Layout.fillWidth: true }
            IconButton {
                iconName: root.muted ? "volume_off" : "volume_up"
                label: root.muted ? I18n.t("打开声音") : I18n.t("静音")
                onClicked: root.muted = !root.muted
            }
            Slider {
                Layout.preferredWidth: Math.min((root.compact ? 100 : 180) * root.uiScale, root.width * 0.24)
                from: 0; to: 1; value: root.volume
                onMoved: root.volume = value
            }
            CarText {
                visible: !root.compact
                text: Math.round(root.volume * 100) + "%"
                subdued: true
                Layout.preferredWidth: 48 * root.uiScale
                horizontalAlignment: Text.AlignRight
            }
            IconButton {
                objectName: "browserVideoFullscreenButton"
                iconName: root.fullscreen ? "close_fullscreen" : "fullscreen"
                label: root.fullscreen ? I18n.t("退出全屏") : I18n.t("全屏播放")
                implicitWidth: root.compact ? 48 * root.uiScale : Theme.hit
                implicitHeight: root.compact ? 48 * root.uiScale : Theme.hit
                onClicked: root.setFullscreen(!root.fullscreen)
            }
        }
    }

    // 全屏时点画面空处不该出现两个控件条；这里不再挂额外的浮层按钮，
    // 底部条就是唯一浮层，退出全屏后顶栏自然回来。

    // ── 视频列表抽屉（从右侧滑出） ──────────────────────────────────────
    Item {
        id: drawer
        objectName: "browserVideoDrawer"
        width: root.drawerWidth
        // 从顶栏下沿开始：顶栏的标题、计数、开关必须始终可见，否则抽屉一打开
        // 就把自己的关闭入口盖住了。
        y: topBar.height
        height: videoArea.height > 0 ? videoArea.height : 120
        x: root.width - (root.drawerOpen ? root.drawerWidth : 0)
        z: 20
        visible: x < root.width
        Behavior on x { NumberAnimation { duration: 260; easing.type: Easing.OutCubic } }

        Rectangle {
            anchors.fill: parent
            color: Theme.surfaceContainerHigh
            border.width: 1
            border.color: Theme.outlineVariant
        }
        ColumnLayout {
            anchors.fill: parent
            anchors.margins: Theme.gap / 2
            spacing: Theme.gap / 2

            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                MaterialIcon {
                    name: "playlist_play"
                    Layout.preferredWidth: 24
                    Layout.preferredHeight: 24
                }
                CarText {
                    text: I18n.t("视频列表")
                    fontPixelSize: (root.compact ? 16 : 18) * root.uiScale
                    heading: true
                    Layout.fillWidth: true
                }
                IconButton {
                    objectName: "browserVideoRefresh"
                    iconName: "refresh"
                    label: I18n.t("刷新列表")
                    implicitWidth: root.compact ? 48 * root.uiScale : Theme.hit
                    implicitHeight: root.compact ? 48 * root.uiScale : Theme.hit
                    onClicked: root.refreshRequested()
                }
                IconButton {
                    objectName: "browserVideoDrawerClose"
                    iconName: "close"
                    label: I18n.t("关闭视频列表")
                    implicitWidth: root.compact ? 48 * root.uiScale : Theme.hit
                    implicitHeight: root.compact ? 48 * root.uiScale : Theme.hit
                    onClicked: root.drawerOpen = false
                }
            }
            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.outlineVariant }
            ComboBox {
                id: outputFormatCombo
                objectName: "browserVideoFormatSelector"
                Layout.fillWidth: true
                implicitHeight: Math.max(48, Theme.hit)
                font.pixelSize: Math.max(16, 16 * root.uiScale)
                model: root.outputFormats
                textRole: "label"
                currentIndex: root.outputFormatIndex(root.outputHeight)
                Accessible.name: I18n.t("视频输出规格")
                displayText: root.outputHeight + "p"
                delegate: ItemDelegate {
                    required property var modelData
                    width: ListView.view.width
                    height: Math.max(Theme.hit, 56 * root.uiScale)
                    leftPadding: Theme.gap
                    rightPadding: Theme.gap
                    contentItem: RowLayout {
                        spacing: Theme.gap / 2
                        ColumnLayout {
                            spacing: 1
                            CarText { text: modelData.label; fontPixelSize: 16 * root.uiScale; heading: true; Layout.fillWidth: true }
                            CarText { text: modelData.detail; fontPixelSize: 12 * root.uiScale; subdued: true; maximumLineCount: 1; elide: Text.ElideRight; Layout.fillWidth: true }
                        }
                        Item {
                            // MaterialIcon 的 sourceSize 由 width 推、implicitWidth
                            // 又由 sourceSize 推；直接放进 Layout 并给
                            // Layout.preferredWidth 会成环（日志刷屏
                            // "Binding loop detected for property sourceSize.height"）。
                            // 包一层固定尺寸的 Item，图标走 anchors.fill 就断了。
                            Layout.preferredWidth: 20
                            Layout.preferredHeight: 20
                            visible: modelData.height === root.outputHeight
                            MaterialIcon { anchors.fill: parent; name: "check" }
                        }
                    }
                }
                onActivated: function(index) {
                    root.chooseOutputHeight(root.outputFormats[index].height)
                    Qt.callLater(function() { outputFormatCombo.currentIndex = root.outputFormatIndex(root.outputHeight) })
                }
            }
            ListView {
                id: candidateList
                objectName: "browserVideoList"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                model: root.candidates
                boundsBehavior: Flickable.StopAtBounds
                spacing: root.compact ? 4 * root.uiScale : Theme.gap / 2
                delegate: ItemDelegate {
                    id: candidateDelegate
                    required property var modelData
                    required property int index
                    width: ListView.view.width
                    height: Math.max(Theme.hit, 72 * root.uiScale)
                    enabled: !modelData.blocked
                    onClicked: root.playAt(index)
                    background: Rectangle {
                        radius: Theme.shapeLarge
                        color: modelData.src === root.currentSrc
                               ? Theme.primaryContainer
                               : candidateDelegate.down ? Theme.pressed
                               : candidateDelegate.hovered ? Theme.surface
                               : "transparent"
                        border.width: 1
                        border.color: modelData.src === root.currentSrc ? Theme.accent : Theme.outlineVariant
                        opacity: modelData.blocked ? 0.55 : 1.0
                    }
                    contentItem: RowLayout {
                        spacing: Theme.gap / 2
                        // 缩略图：能截到帧就显示，截不到（引擎解不出画面、跨域
                        // 污染 canvas、或视频未加载）退回图标块。
                        Rectangle {
                            Layout.preferredWidth: 72 * root.uiScale
                            Layout.preferredHeight: 54 * root.uiScale
                            radius: Theme.shapeMedium
                            color: Theme.surface
                            clip: true
                            Image {
                                anchors.fill: parent
                                anchors.margins: 1
                                source: modelData.thumb ? String(modelData.thumb) : ""
                                fillMode: Image.PreserveAspectCrop
                                asynchronous: true
                                cache: false
                                visible: source.toString() !== "" && status === Image.Ready
                            }
                            MaterialIcon {
                                anchors.centerIn: parent
                                visible: !modelData.thumb
                                name: modelData.blocked ? "link_off" : "play_arrow"
                                width: 24 * root.uiScale
                                height: width
                            }
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 1
                            CarText {
                                text: modelData.label ? String(modelData.label) : I18n.t("视频")
                                fontPixelSize: 15 * root.uiScale
                                heading: true
                                Layout.fillWidth: true
                                maximumLineCount: 1
                                elide: Text.ElideRight
                            }
                            CarText {
                                text: modelData.blocked
                                      ? I18n.t("流式分片，无法移交")
                                      : root.itemDetail(modelData)
                                fontPixelSize: 12 * root.uiScale
                                // 不覆盖 CarText 的 color 绑定（它按背景明暗自适应），
                                // 置灰只用透明度表达。
                                opacity: modelData.blocked ? 0.7 : 1.0
                                Layout.fillWidth: true
                                maximumLineCount: 1
                                elide: Text.ElideRight
                            }
                        }
                        MaterialIcon {
                            visible: modelData.src === root.currentSrc
                            name: "play_arrow"
                            Layout.preferredWidth: 20 * root.uiScale
                            Layout.preferredHeight: 20 * root.uiScale
                        }
                    }
                }
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
            }
            // 空态：不把用户踢回网页——视频常常是延迟插入 DOM 的，点一下刷新就回来。
            ColumnLayout {
                objectName: "browserVideoEmpty"
                Layout.fillWidth: true
                Layout.fillHeight: true
                visible: root.candidatesEmpty
                spacing: Theme.gap / 2
                Item { Layout.fillHeight: true }
                MaterialIcon {
                    name: "videocam_off"
                    Layout.alignment: Qt.AlignHCenter
                    Layout.preferredWidth: 40 * root.uiScale
                    Layout.preferredHeight: 40 * root.uiScale
                }
                CarText { text: I18n.t("本页暂无视频"); subdued: true; Layout.alignment: Qt.AlignHCenter }
                CarButton {
                    compact: true
                    iconName: "refresh"
                    text: I18n.t("重新探测")
                    Layout.alignment: Qt.AlignHCenter
                    onClicked: root.refreshRequested()
                }
                Item { Layout.fillHeight: true }
            }
        }
    }

    // ── 1080p 确认弹窗（三档规格全保留，故与原播放器同样的兜底） ──────────
    Popup {
        id: highOutputWarning
        objectName: "browserVideoHighOutputWarning"
        parent: Overlay.overlay
        width: Math.min(440 * root.uiScale, parent.width - Theme.gap * 2)
        height: Math.min(300 * root.uiScale, parent.height - Theme.gap * 2)
        x: Math.round((parent.width - width) / 2)
        y: Math.round((parent.height - height) / 2)
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape
        background: Rectangle {
            color: Theme.surfaceContainerHigh
            radius: Theme.shapeLarge
            border.color: Theme.outlineVariant
            border.width: 1
        }
        contentItem: ColumnLayout {
            anchors.fill: parent
            anchors.margins: Theme.gap
            spacing: Theme.gap / 2
            CarText { text: I18n.t("高规格输出提醒"); heading: true; Layout.fillWidth: true }
            Rectangle { Layout.fillWidth: true; height: 1; color: Theme.outlineVariant }
            CarText {
                text: I18n.t("1080p 会增加 Pi 3B 的视频处理、内存带宽和帧拷贝负载，可能掉帧或发热。建议优先使用 480p 或 720p。仍要切换到 1080p 吗？")
                fontPixelSize: 16 * root.uiScale
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            Item { Layout.fillHeight: true }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                CarButton {
                    compact: true
                    objectName: "browserVideoHighOutputCancel"
                    text: I18n.t("取消")
                    onClicked: {
                        outputFormatCombo.currentIndex = root.outputFormatIndex(root.outputHeight)
                        highOutputWarning.close()
                    }
                }
                CarButton {
                    compact: true
                    objectName: "browserVideoHighOutputConfirm"
                    text: I18n.t("切换到1080p")
                    accent: true
                    onClicked: { root.outputHeight = 1080; highOutputWarning.close() }
                }
            }
        }
    }
}
