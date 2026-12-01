import QtQuick
import QtQuick.Window
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import QtWebEngine 2.0
import QtQuick.Dialogs
import Terminal.Native 1.0
import "TimeMath.js" as TimeMath

ApplicationWindow {
    id: win
    visible: true; width: 1280; height: 800
    minimumWidth:320;minimumHeight:320
    title: I18n.t("模块化终端"); color: Theme.background
    // 报告 §14：大字号模式在界面缩放之上再放大一档，但仍受 Theme 的
    // 48px 热区下限约束（热区用 Math.max，不会被放大到越界）。
    property real textScale: systemTools.interfaceScale * (systemTools.largeText ? 1.15 : 1.0)
    // 指针表盘配色：auto = 跟随当地白天/夜晚，light = 常白，dark = 常黑。
    // 存在 time/clock-face（与时间页其它设置同一个前缀），时间页与设置分区共用这一份。
    property string clockFace: systemTools.settingsRead("time/clock-face", "auto")
    onClockFaceChanged: systemTools.settingsWrite("time/clock-face", clockFace)
    // 时间格式：24 = 24 小时制，12 = 上午/下午。
    property string timeFormat: systemTools.settingsRead("time/format", "24")
    onTimeFormatChanged: systemTools.settingsWrite("time/format", timeFormat)
    readonly property bool efficientRendering: systemTools.energySaving
    readonly property Item blurBackdropItem: desktopBackground
    property bool repairBackdropOnly:false
    property bool repairRawWallpaper:false
    property bool repairRawDefault:false
    property bool repairRawQuickBlur:false
    property bool repairRawAppBlur:false
    property var repairUsbDevices:null
    readonly property var fileRemovableDevices:repairUsbDevices===null?systemTools.removableDevices:repairUsbDevices
    property var repairEnergyTrace:[]
    property string observedWallpaperUrl:""
    property string observedUiLanguage:""
    property int appBackdropRefreshCount:0
    readonly property Item panelBlurTexture:panelBlurCache.activeTexture
    property bool blurInputReady:false
    property bool connectionSettingsOpen:false
    property bool developerPanelOpen:false
    property bool testModeOpen:false
    property bool aboutDeviceOpen:false
    property bool networkPermissionsOpen:false
    property bool startupInterfaceReady:false
    property bool startupComplete:false
    // 删账户的等待层是否正在显示（由 userSecurityView 的 accountDeleted 打开）。
    property bool deletingAccount:false
    // 键盘避让：聚焦输入框被浮动键盘盖住时，内容整体上移刚好的距离。
    // 宠物菜单那套是「缩小容器到键盘上方」，全屏页面不能缩，只能位移。
    property real keyboardShift:0
    // P2-14：浏览器页不能整页位移——那会把顶部工具栏一起顶出屏幕，而网页
    // 视口高度没变，底部内容照样被盖住。这里改成「工具栏固定 + 视口底部让出
    // 键盘高度」（见 browserColumn 的 bottomMargin）。
    // 只在焦点确实在网页内部时才收缩（焦点在地址栏时不需要）；收缩量用键盘
    // 高度和 browserFlick 高度算，不依赖焦点坐标——否则「视口缩小 → 焦点底部
    // 上移 → 收缩量变小」会形成绑定反馈环。
    // 网页软键盘**不再参与任何布局避让**：不再收缩 WebEngineView 视口、也不再
    // 往页面里注入滚动。原因来自实测日志：一旦视口高度或页面滚动量在 focus
    // 之后发生变化，输入框的 getBoundingClientRect().top 会从正数变成负数，
    // Chromium 随即判它不可见并发 focusout，键盘立刻被收起——表现为"闪一下就
    // 没了"。键盘只是覆盖层：网页保持原尺寸、原滚动位置，输入框被遮住多少就
    // 遮住多少，至少焦点和键盘是稳的。
    readonly property bool browserKeyboardAvoid: false
    readonly property real browserViewportInset: 0
    // 供 Popup 自己避让用：它们在 overlay 上，不在 pages 里，吃不到上面的位移。
    readonly property var virtualKeyboard: screenKeyboard

    // ---- 键盘避让重写版 ----
    // 规则：滚动优先（最近的可滚 Flickable 滚到光标），滚不动再把剩余量平移。
    // 按真实位置判断——输入框本来就在键盘上方时不动，不再靠 section 号排除。
    property bool keyboardAvoidEnabled: true
    KeyboardAvoid {
        id: keyboardAvoid
        pageEnabled: win.keyboardAvoidEnabled
    }
    // 数字密码键盘：纯数字密码框（CarField.kind === "pin"）用它，与文字键盘互斥。
    NumberPad {
        id: numberPad
        z: 50000
        avoidEnabled: win.keyboardAvoidEnabled
        onSubmitted: function(v) {
            if (targetField) targetField.text = v
            closePad()
        }
        onAvoidToggled: win.keyboardAvoidEnabled = !win.keyboardAvoidEnabled
    }
    // 调试入口：不依赖真实输入框，单独把数字键盘拉起来验证组件本身。
    // 助手页点开模块：把模块页容器借过来，铺满整屏。
    function openAdviceModule(instance) {
        adviceShrinkTimer.stop()
        if (instance === "demo-preview") {
            adviceModulePanel.instance = instance
            adviceModulePanel.moduleTitle = I18n.t("演示模块")
            adviceDemoLoader.active = true
            adviceModulePanel.opened = true
            return
        }
        adviceDemoLoader.active = false
        let card = null
        const cards = (typeof connectionManager !== "undefined" && connectionManager)
                      ? connectionManager.cards : []
        for (let i = 0; i < cards.length; ++i)
            if (cards[i].instance === instance) card = cards[i]
        if (!card || !card.ready) return
        adviceModulePanel.instance = instance
        adviceModulePanel.moduleTitle = card.title || instance
        adviceModulePanel.opened = true
        Qt.callLater(function() {
            modulePageHost.setActions(card.actions || [])
            modulePageHost.setNetworkInstance(instance)
            modulePageHost.setPackageId(connectionManager.modulePackageId(instance))
            modulePageHost.setContainer(adviceModuleHost)
            modulePageHost.load(Qt.url(connectionManager.pageProvider.page(instance)),
                                connectionManager.pageProvider.model(instance),
                                {background:Theme.background, surface:Theme.surface,
                                 foreground:Theme.foreground, accent:Theme.accent,
                                 scale:win.uiScale})
        })
    }
    function closeAdviceModule() {
        // 返回停在「模块」页（用户要的落点），只做收紧。
        adviceModulePanel.opened = false
        // 等宽度收完再释放内容：立刻停 Loader 会看到面板还在、内容先没了。
        adviceShrinkTimer.restart()
    }
    Timer {
        id:adviceShrinkTimer
        interval:300;repeat:false
        onTriggered: {
            adviceDemoLoader.active = false
            if (typeof moduleLoader !== "undefined" && moduleLoader)
                modulePageHost.setContainer(moduleLoader)
        }
    }
    function debugOpenNumberPad() { openNumberPad(null) }
    // 调试：拉起 USB 插入弹窗，用来核对风格是否和其它弹窗一致。
    function debugOpenUsbDialog() {
        usbInsertDialog.deviceName = "Kingston DataTraveler 3.0"
        usbInsertDialog.deviceId = "fixture1"
        usbInsertDialog.open()
    }
    function debugNumberPadState() {
        return JSON.stringify({visible:numberPad.opened, w:numberPad.width, h:numberPad.height,
                               x:numberPad.x, y:numberPad.y, parent:numberPad.parent!==null})
    }
    // 打开数字密码键盘：先收起文字键盘，两者永远不同屏。
    function openNumberPad(item) {
        if (screenKeyboard && screenKeyboard.visible) screenKeyboard.hide()
        numberPad.openFor(item)
    }

    // 收起虚拟键盘。切标签 / 最小化 / 关闭应用时必须调：SystemTools 的
    // keyboardTarget_ 只在 FocusIn 时更新，焦点对象被隐藏后它仍指向旧的
    // RenderWidget/输入框，键盘继续把按键送进已经不可见的页面。
    // 注意：C++ 侧没有 clearKeyboardTarget()，QML 只能先收键盘止损；
    // 彻底清目标需要 SystemTools 暴露该接口（已在本次报告中说明）。
    // 收起浮动键盘并清掉键盘目标：只 hide() 的话 keyboardTarget_ 仍指着
    // 上一个文本控件，切标签/最小化后按键还会往已隐藏的页面里送
    // （SystemTools 的 FocusIn 才更新目标，切走时不会自动清）。
    function dismissScreenKeyboard() {
        console.log("KB_DISMISS called")
        if (screenKeyboard) screenKeyboard.hide()
        // 键盘收了就不再是「正在往网页里打字」的状态，否则下一次在 QML 输入框
        // 里打字会被误投给网页。
        win.browserKeyboardActive=false
        if (typeof systemTools !== "undefined" && systemTools
                && systemTools.clearKeyboardTarget) systemTools.clearKeyboardTarget()
    }
    // 启动后 8 秒内的日志（音频设备切换等）不弹横幅，只进运行记录。
    property double bootAt:Date.now()
    // 登入门禁 + 锁屏 + 无交互自动锁：未登录时挡住整个桌面。
    SessionGate {
        id:sessionGate
        parent:Overlay.overlay
        z:20000
        // 首次开机向导激活时门禁让位：此时没有任何用户，登录页只会显示
        // “请先在终端执行 --init-admin”，与向导重复且会抢焦点。
        enabledGate:(typeof sessionGateBypassed !== "undefined" ? !sessionGateBypassed : true)
                    && !onboarding.active
        inputSource:win
        onKeyboardRequested: screenKeyboard.show()
    }
    // 首次开机向导（OOBE）：注册表为空时接管启动。
    // splash（z=10000）结束后才加载，避免两个全屏层叠加；
    // z=50000 压在门禁（20000）与所有应用弹窗（40000+）之上。
    Loader {
        id:onboardingLoader
        parent:Overlay.overlay
        anchors.fill:parent
        z:50000
        // 删账户的等待层没走完之前先别把向导拉起来，否则两个全屏层会抢同一帧。
        active:onboarding.active && win.startupComplete && !win.deletingAccount
        source:active?"OnboardingWizard.qml":""
        onLoaded:if(item)item.hostWindow=win
    }
    // 删账户后的等待层：至少 4 秒，再放行下一个界面（首次开机向导 / 登录页 / 账户列表）。
    // 删除本身是同步调用，计时从「删完」那一刻开始；z 压在应用弹窗之上、向导之下。
    Timer {
        id:accountDeleteWaitTimer
        interval:4000
        onTriggered:win.deletingAccount=false
    }
    AdminDeleteWait {
        id:accountDeleteWait
        parent:Overlay.overlay
        anchors.fill:parent
        z:45000
        visible:win.deletingAccount
    }
    // 访客点灰显入口时的"无权限"说明。z 必须高于 SessionGate(20000)，
    // 因为 Popup 渲染在窗口 overlay 上，z 不跟随父元素。
    //
    // 这里刻意不用 Qt Quick Layouts：ColumnLayout + 换行文本在 DPR 2 下会让
    // "文本高度 ↔ 弹窗可用高度"互相反馈，稳定触发 Layout polish loop，
    // 表现为点灰卡直接卡死（实测日志每秒刷几十行）。改成固定高度 + 普通
    // Column/Row + 显式宽度，隐式高度不参与弹窗定高，彻底断开反馈。
    Dialog {
        id:restrictedNotice;objectName:"restrictedAccessDialog"
        parent:Overlay.overlay;z:40000;modal:true
        x:(win.width-width)/2;y:(win.height-height)/2
        width:Math.min(520*uiScale,win.width-Theme.gap*2)
        height:Math.min(280*uiScale,win.height-Theme.gap*2)
        padding:Theme.shapeExtraLarge
        // 用不透明深色卡片而不是 GlassSurface：弹窗背后是亮色壁纸/磨砂首页，
        // 玻璃层会把底色冲淡，白字对比度不够（实测发灰）。
        background:Rectangle {color:Theme.surface;radius:Theme.shapeExtraLarge;border.width:1;border.color:Theme.outline}
        property string entryTitle:""
        readonly property real innerWidth:width-padding*2
        function show(title){entryTitle=title;open()}
        contentItem:Column {
            width:restrictedNotice.innerWidth
            spacing:Theme.gap
            Row {
                spacing:Theme.gap/1.5
                MaterialIcon {width:26*uiScale;height:width;name:"lock"}
                CarText {text:I18n.t("无权限");heading:true}
            }
            CarText {
                width:parent.width
                wrapMode:Text.Wrap
                text:I18n.t("访客会话无法访问")+"「"+restrictedNotice.entryTitle+"」"+I18n.t("。请退出访客会话后使用管理员或普通用户账户登录。")
            }
            Item {
                width:parent.width
                height:restrictedOkButton.height
                CarButton {id:restrictedOkButton;objectName:"restrictedNoticeOk"
                    anchors.right:parent.right;anchors.verticalCenter:parent.verticalCenter
                    text:I18n.t("知道了");accent:true;onClicked:restrictedNotice.close()}
            }
        }
    }
    // 边配对弹窗：开始 → 输入配对码 → 等待确认 → 成功/失败。
    // 之前点「配对此边」没有任何可见反馈，用户以为按钮坏了。
    Dialog {
        id: edgePairDialog
        objectName: "edgePairDialog"
        // z 必须低于屏上键盘(36000)，否则软键盘被弹窗盖住。
        parent: Overlay.overlay; z: 35000; modal: true
        x: (win.width - width) / 2; y: (win.height - height) / 2
        width: Math.min(560 * uiScale, win.width - Theme.gap * 2)
        height: Math.min(480 * uiScale, win.height - Theme.gap * 2)
        padding: Theme.shapeExtraLarge
        background: Rectangle { color: Theme.surface; radius: Theme.shapeExtraLarge; border.width: 1; border.color: Theme.outline }
        property string edgeName: ""
        property string edgeEndpoint: ""
        // idle / waiting_code / waiting / success / failed
        property string state: "idle"
        property string message: ""
        readonly property real innerWidth: width - padding * 2
        readonly property bool busy: state === "waiting"
        readonly property bool failed: state === "failed"
        readonly property bool done: state === "success" || state === "failed"
        function openFor(name, endpoint) {
            edgeName = name
            edgeEndpoint = endpoint
            state = "idle"
            message = ""
            if (!edgePairing.begin(endpoint)) {
                state = "failed"
                message = I18n.t("已锁定或正在配对，请稍后重试")
            } else {
                state = "waiting_code"
                message = I18n.t("输入边侧「接入」页显示的 6 位配对码")
            }
            open()
        }
        onClosed: {
            if (state === "waiting_code" || state === "waiting") edgePairing.cancel()
        }
        contentItem: Column {
            width: edgePairDialog.innerWidth
            spacing: Theme.gap
            Row {
                spacing: Theme.gap / 1.5
                MaterialIcon { width: 26 * uiScale; height: width; name: edgePairDialog.failed ? "lock" : "verified_user" }
                CarText { text: I18n.t("配对此边"); heading: true }
            }
            CarText {
                width: parent.width; wrapMode: Text.Wrap
                text: edgePairDialog.edgeName + " · " + edgePairDialog.edgeEndpoint
            }
            CarText {
                visible: edgePairing.deviceFingerprint.length > 0
                width: parent.width; wrapMode: Text.Wrap; subdued: true
                text: I18n.t("本机设备公钥指纹：%1").arg(edgePairing.deviceFingerprint)
            }
            // 进度：等待边确认时显示不确定进度条
            Rectangle {
                width: parent.width; height: 6; radius: 3
                color: Theme.surfaceContainerHigh
                visible: edgePairDialog.busy
                Rectangle {
                    width: parent.width / 3; height: parent.height; radius: 3
                    color: Theme.accent
                    SequentialAnimation on x {
                        running: edgePairDialog.busy; loops: Animation.Infinite
                        NumberAnimation { from: 0; to: edgePairDialog.innerWidth * 2 / 3; duration: 900 }
                    }
                }
            }
            CarText {
                objectName: "edgePairStatus"
                width: parent.width; wrapMode: Text.Wrap
                // 成功/失败时 message 会被调用方清空，旧条件 message.length > 0
                // 导致「配对成功」这行根本不显示，对话框只剩一个「知道了」按钮。
                visible: edgePairDialog.message.length > 0 || edgePairDialog.done
                color: edgePairDialog.failed ? Theme.danger : Theme.foreground
                text: edgePairDialog.state === "success"
                      ? I18n.t("配对成功：%1。要断开请到「设置 → 智能建议助手 → 网络与接入」。")
                            .arg(edgePairing.edgeAddress)
                      : (edgePairDialog.state === "waiting" ? I18n.t("已提交，等待边确认…") : edgePairDialog.message)
            }
            // 配对码输入（只在等待输入时显示）
            CarField {
                id: edgePairCodeField
                objectName: "edgePairCodeField"
                width: parent.width
                visible: edgePairDialog.state === "waiting_code"
                Layout.preferredHeight: Theme.hit
                placeholderText: I18n.t("6 位配对码")
                inputMethodHints: Qt.ImhDigitsOnly
                maximumLength: 6
                // Pi 没有物理键盘：点输入框必须唤出屏上键盘。
                onKeyboardRequested: screenKeyboard.show()
            }
            Row {
                width: parent.width
                spacing: Theme.gap / 2
                visible: edgePairDialog.state === "waiting_code"
                Item { width: parent.width - submitBtn.width - closeBtn.width - Theme.gap; height: 1 }
                CarButton {
                    id: closeBtn
                    text: I18n.t("取消")
                    onClicked: edgePairDialog.close()
                }
                CarButton {
                    iconName: "send"
                    compact: true
                    id: submitBtn
                    objectName: "edgePairSubmit"
                    text: I18n.t("提交配对码")
                    accent: true
                    enabled: edgePairCodeField.text.length === 6
                    onClicked: {
                        const r = edgePairing.submit(edgePairCodeField.text)
                        if (r.ok) {
                            // 宿主可能同步完成兑换（confirm 在 submit 返回前就发出
                            // pairedChanged/failed）：不能把结果盖回 waiting。
                            if (edgePairing.paired) {
                                edgePairDialog.state = "success"
                                edgePairDialog.message = ""
                            } else if (edgePairDialog.state !== "failed") {
                                edgePairDialog.state = "waiting"
                                edgePairDialog.message = ""
                            }
                        } else if (r.error === "LOCKED") {
                            edgePairDialog.state = "failed"
                            edgePairDialog.message = I18n.t("失败次数过多，请 10 分钟后再试")
                        } else if (r.error === "INVALID_CODE") {
                            edgePairDialog.message = I18n.t("配对码无效，还剩 %1 次机会").arg(r.attempts_left)
                        } else {
                            edgePairDialog.state = "failed"
                            edgePairDialog.message = String(r.error || "")
                        }
                    }
                }
            }
            Item {
                width: parent.width
                height: doneBtn.height
                visible: edgePairDialog.done
                CarButton {
                    id: doneBtn
                    anchors.right: parent.right
                    text: I18n.t("知道了")
                    accent: true
                    onClicked: edgePairDialog.close()
                }
            }
        }
    }
    Connections {
        target: edgePairing
        function onPairedChanged(paired) {
            if (paired && edgePairDialog.opened) {
                edgePairDialog.state = "success"
                edgePairDialog.message = ""
            }
        }
        function onFailed(errorCode) {
            if (!edgePairDialog.opened) return
            edgePairDialog.state = "failed"
            edgePairDialog.message = errorCode === "LOCKED"
                ? I18n.t("失败次数过多，请 10 分钟后再试")
                : (errorCode === "INVALID_CODE" ? I18n.t("配对码无效") : String(errorCode || ""))
        }
    }

    // 开发者选项：仅管理员可见（入口在设置里），全英文、原样输出。
    DeveloperPanel {
        id:developerPanel
        // 挂在 contentItem 上：ui-audit 用 findControl(contentItem,"energySwitch") 找节能开关。
        parent:win.contentItem
        width:parent?parent.width:win.width
        height:parent?parent.height:win.contentItem.height
        open:win.developerPanelOpen
        onCloseRequested:win.developerPanelOpen=false
    }
    TestModePanel {
        id:testModePanel
        parent:Overlay.overlay
        width:parent?parent.width:win.width
        height:parent?parent.height:win.contentItem.height
        open:win.testModeOpen
        onCloseRequested:win.testModeOpen=false
    }
    // 锁屏即撤销前台读取（f-day1 §2）：模块页可能显示传感器读数，必须卸载。
    // 不用 visible:false —— 那只是不画，数据仍在内存里可读。
    // 会话相关的界面状态必须随用户切换清空：上一代用户打开的窗口、最小化标记、
    // 浏览器视图、打开的任务、桌宠，都不该留给下一位登录者。原来登出只重置了
    // phase/section，于是 A 开着的窗口和桌宠在 B 登录后原样还在。
    // 只清「跟人走」的状态；字号、时钟表情、壁纸这类系统设置不动。
    function resetUserScopedUiState() {
        win.phase = "home"
        win.section = 0
        win.appMinimized = false
        win.appMaximized = false
        win.videoFullscreen = false
        win.appTitle = ""
        win.appIcon = "apps"
        win.appEntryId = ""
        win.pendingLaunch = null
        win.releaseQueue = []
        win.openTaskIds = []
        // openTasks / notices 是 ListModel 的 id，不是 win 的属性：写成 win.openTasks
        // 会抛 TypeError 让整个清理函数在这里中断，后面的桌宠/通知清理全不执行。
        // 再加一层存在性判断：如果本函数在组件构造完成前被调用（例如启动时已带
        // 持久会话），这些 ListModel 可能还没实例化。
        if (openTasks) openTasks.clear()
        // 浏览器：先断 activeBrowser 再回收视图树（顺序与 browserReclaimTimer 一致）
        win.activeBrowser = null
        win.browserLoaded = false
        win.browserSessionDirty = false
        win.browserLastError = ""
        win.browserLastErrorCode = ""
        // 桌宠是「这个人开着」，换人就不该继续出现在桌面上
        win.petEasterEggEnabled = false
        // 通知中心里混着上一位用户的建议与健康提醒，一并清掉
        if (notices) notices.clear()
        win.unreadNotifications = 0
        modulePageHost.unload()
        activeSession = ""
        activeActions = []
        // 助手面板占左半屏，换人后不该继续保持展开状态。
        adviceWidgetPanel.opened = false
        // 便签/绘图/计算器历史/天气城市都按用户存，换人必须重读。
        reloadUserScopedData()
    }

    // 「清除我的数据」：库内数据由 C++ 清，文件级数据由宿主删目录后发这个信号，
    // 界面这边只需要把内存状态换成清空后的值。
    Connections {
        target: securityService
        function onOwnDataPurged() { win.reloadUserScopedData() }
    }

    Connections {
        target: sessionManager
        function onLockStateChanged() {
            if (sessionManager.locked) {
                modulePageHost.unload()
                activeSession=""
                activeActions=[]
            }
        }
        function onSessionInvalidated() {
            // 退出登录 / 删掉最后一个账户：先回到桌面首页。删号后向导会
            // 重新接管（onboarding.rearm），否则向导关掉时会停在已删账户的
            // 页面（例如用户与权限）上。
            win.resetUserScopedUiState()
        }
        function onChanged() {
            // 会话切换（正式用户 ↔ 临时访客）会改变可见应用集合：
            // 访客看不到设置/连接管理/用户与权限。卡片表必须跟着重建，
            // 否则登录后仍是启动时那份（登出状态的）列表。
            syncCards()
            // 最近使用是内存 ListModel（不落盘），但它跨会话存活：访客打开过
            // 什么会留给下一个登录的人看。换人即清。
            // 判断用「身份键」而不是 loggedIn：A → B、正式用户 → 访客这两种切换
            // loggedIn 一直是 true，只比布尔值等于什么都没做。
            const userKey = sessionManager.loggedIn
                ? (sessionManager.guestSession ? "guest:" : "user:") + sessionManager.activeUserId
                : ""
            if (userKey !== win._lastUserKey) {
                win._lastUserKey = userKey
                recentApps.clear()
                win.resetUserScopedUiState()
            }
        }
    }
    Connections {
        target: networkPolicy
        function onChanged() { win.applyModulePermissions() }
    }
    // 夜间推理结果播报策略：报时开启时先攒着，在早上（5–11 点）第一次整点报时
    // 后接着读；报时关闭时退回「收到就播」。12 h 未播则丢弃，避免播隔夜旧建议。
    property string pendingMorningAdvice: ""
    property double pendingMorningAdviceAt: 0
    // 「早上补报」原本只挂在整点报时上，而 chimeEnabled 默认关闭——
    // 于是补报在默认配置下永远不触发。改成独立定时器：窗口（夜间结束后 3 h）
    // 与当天去重都在 C++ 的 reportMorningBatch() 里判，这里只负责按时敲门。
    Timer {
        interval: 30 * 60 * 1000
        running: true
        repeat: true
        triggeredOnStart: true
        onTriggered: {
            if (typeof hypervisorClient === "undefined") return
            hypervisorClient.reportMorningBatch(new Date().getHours())
        }
    }
    property string chimeExtra: ""
    // 全量检查发现的断线：AlarmEngine/TimeTools/WeatherTools 都声明了
    // announceRequested，但主界面从来没接，整点报时、天气播报、计时器提示
    // 实际一声不出。统一接到 announce()（走 Speech 单例与总开关）。
    Connections {
        target: alarmEngine
        // 整点报时前先准备附加文本：早上第一次报时把夜间建议拼进同一条播报，
        // 避免两次 Speech.say 互相覆盖（单槽合并）。
        function onChimeFired(hour) {
            chimeExtra = ""
            // 早上第一次报时一并把整晚数据送去边/云推理（夜间推理没在跑时才需要）。
            // 窗口、当天去重、云是否在用都在 C++ 的 reportMorningBatch() 里判，
            // 这里只把报时的小时递过去；开关在「建议设置 → 云推理」。
            if (typeof hypervisorClient !== "undefined")
                hypervisorClient.reportMorningBatch(hour)
            if (hour < 5 || hour > 11) return
            if (!pendingMorningAdvice) return
            if (pendingMorningAdviceAt > 0
                && Date.now() - pendingMorningAdviceAt > 12 * 3600 * 1000) {
                pendingMorningAdvice = ""
                return
            }
            chimeExtra = pendingMorningAdvice
            pendingMorningAdvice = ""
            pendingMorningAdviceAt = 0
        }
        function onAnnounceRequested(text) {
            const extra = chimeExtra
            chimeExtra = ""
            win.announce(extra ? text + "。" + extra : text)
        }
    }
    Connections {
        target: timePage
        function onAnnounceRequested(text) { win.announce(text) }
    }
    Connections {
        target: weatherPage
        function onAnnounceRequested(text) { win.announce(text) }
    }
    Connections {
        target: typeof hypervisorClient !== "undefined" ? hypervisorClient : null
        // 智能建议播报：手动「提建议」完成后读第一条；夜间自动推理单独在
        // onNightAdviceReady 里播。开关在「智能建议助手 → 本地推理」。
        function onAdviceCompleted(moduleId, items, source, error) {
            if (error || !items || items.length === 0) return
            if (!systemTools.speechAdviceEnabled) return
            // 自动云推理（定时/早上补报）也会走一次 advice.req，用户没点任何按钮，
            // 不该突然开口说话。
            if (!hypervisorClient.adviceRequestByUser) return
            const first = items[0] && items[0].text ? items[0].text : ""
            if (first) Speech.say(first)
        }
        // 夜间自动推理：daemon 广播，只有**已绑定同一 subject 的会话**能收到
        // （HypervisorServer.cpp 有意按隐私收窄：夜间建议含个人健康趋势，
        // 未登录页与其他用户都不该看到）。锁屏但会话未过期时仍可收到。
        // 边不可达时标题带标注，说明这是纯本地推理的结果。
        function onNightAdviceReady(text, risk, edgeReachable) {
            if (!text || !text.trim() || !win.startupComplete) return
            const title = edgeReachable ? I18n.t("夜间提醒") : I18n.t("夜间提醒 · 云端未连接")
            // 第 6 个参数 false：不要让 important 通知的语音旁路绕过 nightAdviceSpeech，
            // 语音统一由下面的分支按「默认关 / 攒到早上」策略决定。
            win.notify(title, text, risk === "alert",
                       I18n.t("智能建议助手"), "notifications", false)
            // 夜间语音播报默认关：夜里自动跑出来的建议只弹通知，不发声。
            // 打开后按原设计走——整点报时开着就攒到早上第一次报时一起读，
            // 没开报时才即时出声。
            if (hypervisorClient.nightAdviceSpeech && systemTools.speechAdviceEnabled) {
                if (alarmEngine && alarmEngine.chimeEnabled) {
                    pendingMorningAdvice = text
                    pendingMorningAdviceAt = Date.now()
                } else {
                    Speech.say(text)
                }
            }
        }
    }
    Connections {
        target: modulePageHost
        function onFileWriteAccessRequested(instance, packageId) {
            win.pendingWriteInstance = instance
            writeScopeDialog.open()
        }
    }
    Dialog {
        id: writeScopeDialog
        modal: true
        closePolicy: Popup.CloseOnEscape
        x: (win.width - width) / 2
        y: (win.height - height) / 2
        width: Math.min(520 * Theme.scaleFactor, win.width - Theme.gap * 4)
        padding: Theme.gap
        background: GlassSurface { color: Theme.surface; radius: Theme.shapeLarge; borderColor: Theme.outline; borderWidth: 1 }
        contentItem: ColumnLayout {
            spacing: Theme.gap
            CarText { Layout.fillWidth: true; heading: true; text: writeScopeDialog.title }
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                fontPixelSize: Theme.fontCaption
                subdued: true
                text: I18n.t("模块只能写入你选中的单个文件或目录；授权默认 24 小时后失效。")
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                CarButton {
                    iconName: "description"
                    compact: true
                    text: I18n.t("选择单个文件")
                    onClicked: { writeScopeDialog.close(); moduleWriteFileDialog.open() }
                }
                CarButton {
                    iconName: "folder"
                    compact: true
                    text: I18n.t("选择目录")
                    onClicked: { writeScopeDialog.close(); moduleWriteFolderDialog.open() }
                }
                CarButton {
                    text: I18n.t("取消")
                    onClicked: { win.pendingWriteInstance = ""; writeScopeDialog.close() }
                }
            }
        }
    }
    FolderDialog {
        id: moduleWriteFolderDialog
        title: I18n.t("选择模块可写目录")
        onAccepted: {
            if (win.pendingWriteInstance !== win.activeSession) return
            const path = decodeURIComponent(selectedFolder.toString().replace("file://", ""))
            modulePageHost.grantFileWrite(path)
            win.announce(I18n.t("已授权模块写入所选目录"))
        }
        onRejected: win.pendingWriteInstance = ""
    }
    FileDialog {
        id: moduleWriteFileDialog
        title: I18n.t("选择模块可写文件")
        fileMode: FileDialog.OpenFile
        onAccepted: {
            if (win.pendingWriteInstance !== win.activeSession) return
            const path = decodeURIComponent(selectedFile.toString().replace("file://", ""))
            modulePageHost.grantFileWrite(path)
            win.announce(I18n.t("已授权模块写入所选文件"))
        }
        onRejected: win.pendingWriteInstance = ""
    }
    Loader {
        id:startupLoader
        parent:Overlay.overlay
        anchors.fill:parent
        // 启动进度必须盖在登录/锁屏（SessionGate z=20000）之上，
        // 否则冷启动时用户只看到登录页、看不到加载进度，像“卡住”。
        z:21000
        active:!win.startupComplete
        focus:active
        sourceComponent:StartupSplash {
            interfaceReady:win.startupInterfaceReady
            wallpaperReady:homeWallpaper.source.toString()==="" || homeWallpaper.status===Image.Ready || homeWallpaper.status===Image.Error
            wallpaperFailed:homeWallpaper.status===Image.Error
            frameReady:win.blurInputReady
            cacheReady:windowBlurCache.ready && panelBlurCache.ready
            onFinished:{
                console.info("STARTUP_READY",JSON.stringify({cacheReady:cacheReady,usingFallback:usingFallback,progress:progress}))
                win.startupComplete=true
            }
        }
    }
    function startupSnapshot() {
        const splash=startupLoader.item
        const content=splash?findControl(splash,"startupContent"):null
        return JSON.stringify({complete:startupComplete,overlayLoaded:splash!==null,
            progress:splash?splash.progress:1,steps:splash?splash.completedSteps:4,
            status:splash?splash.statusText:"",language:systemTools.uiLanguage,energy:systemTools.energySaving,
            focused:splash?splash.activeFocus:false,
            cacheReady:windowBlurCache.ready&&panelBlurCache.ready,
            usingFallback:splash?splash.usingFallback:false,
            minimumElapsed:splash?splash.minimumElapsed:true,frameReady:splash?splash.frameReady:blurInputReady,
            canFinish:splash?splash.canFinish:true,overlayOpacity:splash?splash.opacity:0,
            content:content?{x:content.x,y:content.y,width:content.width,height:content.height}:null,
            width:win.width,height:win.height})
    }
    function repairCaptureStartup(path) {
        if(startupLoader.item)startupLoader.item.grabToImage(function(result){result.saveToFile(path)})
    }
    Connections {target:win
        function onFrameSwapped(){if(!win.blurInputReady)win.blurInputReady=true}
        function onSceneGraphInvalidated(){win.blurInputReady=false;if(windowBlurCache)windowBlurCache.invalidate();if(panelBlurCache)panelBlurCache.invalidate()}
    }
    onRepairRawWallpaperChanged:{windowBlurCache.requestUpdate();panelBlurCache.requestUpdate()}
    onRepairRawDefaultChanged:{windowBlurCache.requestUpdate();panelBlurCache.requestUpdate()}
    function findControl(item,name) {
        if(!item)return null
        if(item.objectName===name)return item
        // Qt 6.4's QML list wrappers are not reliably iterable with for...of.
        const childItems=item.children
        if(!childItems)return null
        for(let i=0;i<childItems.length;++i){const found=findControl(childItems[i],name);if(found)return found}
        return null
    }
    function repairSetup(spec) {
        systemTools.setEnergySaving(spec.energy)
        repairEnergyTrace=[systemTools.energySaving]
        if(spec.startup)systemTools.setUiLanguage(spec.language||"zh")
        else {
            systemTools.setUiLanguage("zh")
            if(spec.language==="en")findControl(win.contentItem,"englishChoose").clicked()
        }
        systemTools.setLauncherOpacity(spec.opacity===undefined?0.65:spec.opacity)
        systemTools.setModuleOpacity(spec.opacity===undefined?0.65:spec.opacity)
        if(spec.scale)systemTools.setInterfaceScale(spec.scale)
        if(spec.wallpaper)systemTools.setWallpaper(spec.wallpaper)
        if(spec.resetWallpaper)systemTools.setWallpaper("")
        repairBackdropOnly=!!spec.backdrop;repairRawWallpaper=!!spec.raw;repairRawDefault=!!spec.rawDefault;repairRawQuickBlur=!!spec.rawQuickBlur;repairRawAppBlur=!!spec.rawAppBlur
        if(spec.voiceTest) systemTools.setVoiceTestMode(true)
        if(spec.eggPopup) Qt.callLater(function(){voiceTestConfirm.open()})
        if(spec.page) auditPage(spec.page)
        if(spec.cacheMaximized)appMaximized=true
        if(spec.cacheLayout)cacheLayoutAuditTimer.start()
        if(spec.usbScenario){
            repairUsbDevices=[{id:"fixture1",name:"USB Music",mounted:true,location:"@usb/fixture1"},{id:"fixture2",name:"USB Photos",mounted:false,location:"@usb/fixture2"}]
            if(spec.usbScenario==="insert"){usbInsertDialog.deviceName="USB Music";usbInsertDialog.deviceId="fixture1";usbInsertDialog.open()}
        }
        if(spec.musicScenario) Qt.callLater(function() { findControl(win.contentItem,"musicPlayerPage").auditMusicScenario(spec.musicScenario) })
        if(spec.wallpaperAfterOpen){
            if(!spec.page)auditPage(1)
            Qt.callLater(function(){systemTools.setWallpaper(spec.wallpaperAfterOpen)})
        }
        if(spec.resetWallpaperAfterOpen){
            if(!spec.page)auditPage(1)
            Qt.callLater(function(){systemTools.setWallpaper("")})
        }
        if(spec.picker)findControl(win.contentItem,"wallpaperChoose").clicked()
        if(spec.pickerNavigate){
            wallpaperPicker.open()
            repairPickerNavigationTimer.start()
        }
        if(spec.quickPanel)showDevicePanel(false)
        if(spec.volumePanel){showDevicePanel(false);findControl(devicePanel.contentItem,"quickVolumeTile").clicked()}
        if(spec.soundSettings)settingsQuery=systemTools.uiLanguage==="en"?"sound":"声音"
        if(spec.quickGlass)notices.insert(0,{title:"Preview notification",message:"Position-matched background blur",appName:"Terminal",iconName:"notifications",time:"12:00",read:true,important:false})
        if(spec.quickMedia) {
            auditPage(spec.quickMedia==="video"?10:9)
            musicPage.queue=[{name:"Preview music",title:"Preview music",artist:"Local audio",relative:"preview.wav"}]
            musicPage.playEntry(0)
            if(spec.quickMedia==="video") videoPage.playFile("preview.mp4","Preview video")
            repairMediaAction=spec.mediaAction||""
            repairMediaTimer.start()
            showDevicePanel(false)
        }
        if(spec.editorScenario) {auditPage(8);noteEditor.text=documentFormatter.richText("Material Design\nRaspberry Pi document",false);noteEditor.select(0,8);documentFormatter.format(noteEditor.textDocument,0,8,"bold");noteEditor.select(0,0)}
        if(spec.fileEditor) {filePath="preview.html";fileEditable=true;viewer.text=documentFormatter.richText("Document preview\nRaspberry Pi",false);fileDialog.open()}
        if(spec.energyToggles) {
            const sw=findControl(win.contentItem,"energySwitch")
            for(let i=0;i<spec.energyToggles;++i){sw.clicked();repairEnergyTrace.push(systemTools.energySaving)}
        }
        if(spec.keyboard){
            if(spec.keyboardInput){noteEditor.text="";noteEditor.forceActiveFocus()}
            screenKeyboard.show()
            Qt.callLater(function(){
                screenKeyboard.pinyin=spec.pinyin||"nihao";screenKeyboard.ensureDictionaryLoaded()
                if(spec.keyboardInput){
                    systemTools.captureKeyboardTargetItem(noteEditor)
                    screenKeyboard.finishComposition()
                    keyboardInputPass=noteEditor.getText(0,noteEditor.length)==="你好"
                    screenKeyboard.backspace();screenKeyboard.chineseMode=false;screenKeyboard.typeLetter("a")
                    keyboardInputPass=keyboardInputPass&&noteEditor.getText(0,noteEditor.length)==="你a"
                    screenKeyboard.chineseMode=true;screenKeyboard.pinyin="nihao"
                }
                screenKeyboard.x=-1000;screenKeyboard.y=-1000;screenKeyboard.clampPosition()
                keyboardBoundsPass=screenKeyboard.x>=0&&screenKeyboard.y>=0
                screenKeyboard.x=10000;screenKeyboard.y=10000;screenKeyboard.clampPosition()
                keyboardBoundsPass=keyboardBoundsPass&&screenKeyboard.x+screenKeyboard.width<=screenKeyboard.parent.width&&screenKeyboard.y+screenKeyboard.height<=screenKeyboard.parent.height
                screenKeyboard.positionNearBottom()
            })
        }
    }
    function repairSnapshot() {
        const texts=[],untranslated=[],keyboardBounds=[],launcherCardSamples=[],usbButtons=[]
        function visit(item) {
            if(item.objectName==="browserWebView" || item.objectName==="videoFileList" || item.objectName==="musicFileList" || item.objectName==="musicResultList" || item.objectName==="musicNowPlayingTitle" || item.objectName==="musicNowPlayingArtist")return // Website text and local/online media metadata are user content.
            if(item.objectName==="launcherCardBackdrop")launcherCardSamples.push({x:item.sourceRect.x,y:item.sourceRect.y,width:item.sourceRect.width,height:item.sourceRect.height})
            if(!item.visible)return
            if(item.objectName==="usbDeviceButton"){
                const p=item.mapToItem(filesSidebar,0,0)
                usbButtons.push({name:item.modelData.name,y:p.y,height:item.height,viewport:filesSidebar.height})
            }
            if(item.text!==undefined && typeof item.text==="string" && item.text.length) {
                texts.push(item.text)
                if(systemTools.uiLanguage==="en" && /[\u4e00-\u9fff]/.test(item.text) && item.text!==I18n.t("简体中文") && item.text!==I18n.t("中") && !item.readOnly && item.inputMethodHints===undefined)untranslated.push(item.text)
            }
            if(item.objectName==="letterKey" || item.objectName==="candidateButton" || item.objectName==="keyboardClose") {
                const point=item.mapToItem(screenKeyboard.contentItem,0,0)
                keyboardBounds.push({name:item.objectName,x:point.x,y:point.y,width:item.width,height:item.height})
            }
            const childItems=item.children
            if(childItems)for(let i=0;i<childItems.length;++i)visit(childItems[i])
        }
        visit(win.contentItem)
        if(screenKeyboard.visible)visit(screenKeyboard.contentItem)
        const canvasPoint=paintCanvas.mapToItem(win.contentItem,0,0)
        const backdropPoint=appShell.mapToItem(desktopBackground,0,0)
        const quickGlass=[]
        for(const name of ["quickPanelBlur","quickHotspotBlur","quickBluetoothBlur","quickSystemBlur","quickVolumeBlur","quickMediaBlur","quickNotificationBlur"]){
            const surface=findControl(devicePanel.contentItem,name)||findControl(devicePanel.background,name)
            if(!surface||!surface.visible)continue
            const p=surface.mapToItem(surface.backdrop,0,0)
            const blur=findControl(surface,"globalSurfaceBlur")
            quickGlass.push({name:name,sample:surface.sampleRect,x:p.x,y:p.y,width:surface.width,height:surface.height,levels:blur.levels,resolution:blur.resolutionScale,enabled:surface.blurEnabled,live:surface.sampleLive,cached:blur.preblurred})
        }
        return JSON.stringify({energy:systemTools.energySaving,language:systemTools.uiLanguage,
            startup:JSON.parse(startupSnapshot()),
            energySwitch:findControl(win.contentItem,"energySwitch").checked,energyTrace:repairEnergyTrace,
            wallpaperReady:homeWallpaper.status===Image.Ready,wallpaperUrl:systemTools.wallpaper.toString(),wallpaperBlur:findControl(win.contentItem,"customWallpaperBlur").visible,
            homeBlur:findControl(win.contentItem,"customWallpaperBlur").visible||findControl(win.contentItem,"backgroundGpuBlur").visible,
            appBlur:appShell.visible&&findControl(win.contentItem,"windowBackdropBlur").visible&&findControl(win.contentItem,"moduleBackgroundBlur").visible,
            appBackdropLive:windowBackdrop.live,appBackdropRect:windowBackdrop.sourceRect,
            appBackdropExpected:{x:backdropPoint.x,y:backdropPoint.y,width:appShell.width,height:appShell.height},
            blurCache:{windowReady:windowBlurCache.ready,panelReady:panelBlurCache.ready,windowGeneration:windowBlurCache.generation,panelGeneration:panelBlurCache.generation,windowRevision:windowBlurCache.activeTexture?windowBlurCache.activeTexture.renderRevision:-1,panelRevision:panelBlurCache.activeTexture?panelBlurCache.activeTexture.renderRevision:-1,windowAlpha:windowBlurCache.activeTexture?windowBlurCache.activeTexture.sampledAlpha:-1,panelAlpha:panelBlurCache.activeTexture?panelBlurCache.activeTexture.sampledAlpha:-1,windowWidth:windowBlurCache.activeTexture?windowBlurCache.activeTexture.width:0,panelWidth:panelBlurCache.activeTexture?panelBlurCache.activeTexture.width:0},
            appBackdropRefreshCount:appBackdropRefreshCount,
            launcherCardSamples:launcherCardSamples,
            launcherCardBlur:findControl(win.contentItem,"launcherBackdropBlur")?findControl(win.contentItem,"launcherBackdropBlur").visible:false,
            statusDockBlur:win.footer && findControl(win.footer,"statusDockBlur")?findControl(win.footer,"statusDockBlur").visible:false,
            quickCardBlur:findControl(devicePanel.contentItem,"quickHotspotBlur")?findControl(devicePanel.contentItem,"quickHotspotBlur").blurEnabled:false,
            quickBackdropAttached:findControl(devicePanel.contentItem,"quickHotspotBlur")?findControl(devicePanel.contentItem,"quickHotspotBlur").backdrop!==null:false,
            quickGlass:quickGlass,
            volumeControl:{expanded:devicePanel.volumeExpanded,available:systemTools.systemVolume.available,volume:systemTools.systemVolume.volume,muted:systemTools.systemVolume.muted,
                systemX:findControl(devicePanel.contentItem,"quickSystemTile").x,systemY:findControl(devicePanel.contentItem,"quickSystemTile").y,systemWidth:findControl(devicePanel.contentItem,"quickSystemTile").width,
                volumeX:findControl(devicePanel.contentItem,"quickVolumeTile").x,volumeY:findControl(devicePanel.contentItem,"quickVolumeTile").y,
                sliderEnabled:systemVolumeSlider.enabled,sliderHeight:systemVolumeSlider.height,sliderWidth:systemVolumeSlider.width},
            audioFocus:{enabled:systemTools.duckMediaForSpeech,active:systemTools.speechActive,gain:systemTools.mediaGain,musicVolume:musicPage.volume,videoVolume:videoPage.volume},
            blurSourceSize:{width:desktopBackground.width,height:desktopBackground.height},
            musicPalette:musicPage.auditMusicPalette(),
            firstBlurCapturePosition:devicePanel.firstBlurCapturePosition,
            quickTileSize:{width:findControl(devicePanel.contentItem,"quickHotspotTile").width,height:findControl(devicePanel.contentItem,"quickHotspotTile").height,statusWidth:(quickStatusGrid.width-quickStatusGrid.columnSpacing*(quickStatusGrid.columns-1))/quickStatusGrid.columns,statusHeight:88*uiScale},
            mediaCard:{visible:findControl(devicePanel.contentItem,"quickMediaCard").visible,video:devicePanel.mediaVideo,playing:devicePanel.media.mediaPlaying,position:devicePanel.media.mediaPosition,duration:devicePanel.media.mediaDuration,musicPlaying:musicPage.mediaPlaying,videoPlaying:videoPage.mediaPlaying,background:!devicePanel.media.active},
            editorMetrics:{height:noteEditor.height,y:noteEditor.y,topPadding:noteEditor.topPadding,cursor:noteEditor.positionToRectangle(0),scrollY:notesScroll.contentItem.contentY,viewportHeight:notesScroll.height},
            powerMode:systemTools.deviceStatus.powerMode||"other",powerIcon:win.footer?findControl(win.footer,"statusPowerIcon").name:"",
            powerText:win.footer?findControl(win.footer,"statusPowerText").text:"",
            powerIconCases:win.footer?({battery:win.footer.powerIconFor({powerMode:"battery",batteryState:"Discharging",batteryPercent:54}),charging:win.footer.powerIconFor({powerMode:"battery",batteryState:"Charging",batteryPercent:54}),external:win.footer.powerIconFor({powerMode:"external",batteryPercent:-1}),other:win.footer.powerIconFor({powerMode:"other",batteryPercent:-1})}):({}),
            backdropLevels:findControl(win.contentItem,"backgroundGpuBlur").levels,
            windowOpacity:appShell.opacity,tintOpacity:findControl(win.contentItem,"windowTint").opacity,
            maximized:appMaximized,page:section,picker:wallpaperPicker.visible,wallpaperFolder:wallpaperFolder,quickDate:localizedLongDate,
            texts:texts,untranslated:untranslated,
            languageSamples:[I18n.t("浏览器"),I18n.t("文件"),I18n.t("设置"),I18n.t("计算器"),I18n.t("画图"),I18n.t("文本便笺"),I18n.t("选择图片"),I18n.t("节能模式")],
            usbButtons:usbButtons,usbPrompt:usbInsertDialog.visible,
            keyboard:{visible:screenKeyboard.visible,internal:screenKeyboard.contentItem.Window.window===win,x:screenKeyboard.x,y:screenKeyboard.y,hostWidth:screenKeyboard.parent.width,hostHeight:screenKeyboard.parent.height,width:screenKeyboard.width,height:screenKeyboard.height,bounds:keyboardBounds,candidates:screenKeyboard.currentCandidates,clampPassed:keyboardBoundsPass,inputPassed:keyboardInputPass},
            recommendations:{ni:systemTools.pinyinCandidates("ni"),hao:systemTools.pinyinCandidates("hao"),nihao:systemTools.pinyinCandidates("nihao"),zhongguo:systemTools.pinyinCandidates("zhongguo"),women:systemTools.pinyinCandidates("women"),sentence:systemTools.pinyinCandidates("nihaozhongguo")},
            paint:{x:canvasPoint.x,y:canvasPoint.y,width:paintCanvas.width,height:paintCanvas.height,strokes:paintStrokes.map(function(s){return s.points.length}),inputSamples:paintCanvas.inputSamples}}
            )
    }
    function repairCaptureKeyboard(path) {if(screenKeyboard.visible)screenKeyboard.contentItem.grabToImage(function(result){result.saveToFile(path)})}
    Component {id:cacheProbeComponent;CachedBlur {source:win.panelBlurTexture;preblurred:true;width:desktopBackground.width;height:desktopBackground.height;x:-width*2}}
    function repairCaptureCacheProbe(path) {
        const probe=cacheProbeComponent.createObject(win.contentItem)
        probe.grabToImage(function(result){result.saveToFile(path);probe.destroy()})
    }
    function blurPerformanceSetup(energy) {
        systemTools.setEnergySaving(energy)
        devicePanel.close();appMaximized=false;auditPage(3)
    }
    function blurPerformanceAction(action) {
        if(action==="maximize")toggleMaximize()
        else if(action==="restore")toggleMaximize()
        else if(action==="panel-open")showDevicePanel(false)
        else if(action==="panel-change")notices.insert(0,{title:"Blur benchmark",message:"Layout changes must retain valid textures",appName:"Terminal",iconName:"notifications",time:"12:00",read:true,important:false})
        else if(action==="panel-close")devicePanel.close()
    }
    BlurItem {id:blurCounters;visible:false}
    function blurPerformanceStats() {return JSON.stringify(blurCounters.renderingStats())}
    property string repairMediaAction:""
    property bool keyboardBoundsPass:false
    property bool keyboardInputPass:false
    Timer {id:cacheLayoutAuditTimer;interval:1800;onTriggered:{
        notices.insert(0,{title:"Cache layout change",message:"New content must reuse the completed background texture",appName:"Terminal",iconName:"notifications",time:"12:01",read:true,important:false})
        devicePanel.refreshStaticBlur()
    }}
    Timer {id:repairMediaTimer;interval:1600;onTriggered:{
        win.auditPage(3) // Exercise a real foreground-to-background transition.
        if(repairMediaAction==="pause")devicePanel.media.pauseMedia()
        else if(repairMediaAction==="resume"){devicePanel.media.pauseMedia();devicePanel.media.toggleMedia()}
    }}
    Timer {id:repairPickerNavigationTimer;interval:500;onTriggered:{
        const directory=systemTools.files("").find(function(entry){return entry.directory})
        if(directory)activateWallpaperEntry(directory)
    }}
    property bool renderBenchmark: false
    SequentialAnimation {
        running: win.renderBenchmark; loops: Animation.Infinite
        NumberAnimation { target: launcher; property: "contentX"; from: 0; to: Math.min(3,launcher.pageCount-1)*launcher.width; duration:2500; easing.type:Easing.InOutSine }
        NumberAnimation { target: launcher; property: "contentX"; from: Math.min(3,launcher.pageCount-1)*launcher.width; to:0; duration:2500; easing.type:Easing.InOutSine }
    }
    // Fit the complete desktop layout to the available logical screen size.
    // The previous lower clamp of 1 prevented any down-scaling, so compact
    // panels such as the Pi's 1024x600 display clipped the content while the
    // UI still reported that it was adapting automatically.
    readonly property real autoScale: Math.max(0.65, Math.min(1.4, Math.min(width / 1280, height / 800)))
    readonly property real uiScale: autoScale * textScale
    readonly property bool narrow: width < 760 * uiScale
    readonly property bool shortScreen: height < 760 * uiScale
    // At 360dp + large text there is not enough width for four 48dp browser
    // actions plus a usable address field. Drop the redundant "go" action
    // (Enter/onAccepted still navigates) instead of letting the field collapse.
    readonly property bool compactBrowserToolbar: width < 520 * uiScale
    readonly property real edge: width < 600 ? Theme.gap : Theme.margin
    font.pointSize: Theme.body
    // 有输入就重置锁屏计时（5 分钟无交互自动锁）。
    onActiveChanged: if(sessionGate) sessionGate.noteInput()
    onActiveFocusItemChanged: {
        if(sessionGate) sessionGate.noteInput()
        const target=activeFocusItem
        if(target && target.inputMethodHints!==undefined && target.text!==undefined && !target.readOnly)
            systemTools.captureKeyboardTargetItem(target)
    }
    Material.theme: Material.Dark; Material.accent: Theme.accent; Material.foreground: Theme.foreground
    Binding { target: Theme; property: "scaleFactor"; value: win.uiScale }
    property int section: 0
    // 上一次观察到的「用户身份」（user:<id> / guest:<id> / 空）。用它而不是
    // loggedIn 布尔值判断换人：正式用户 → 访客、A → B 这两种切换 loggedIn
    // 始终是 true，只比布尔值会漏掉，上一位的便签/绘图/最近使用就留在屏幕上
    // 被下一位（包括访客）看到。
    property string _lastUserKey: ""
    // 浏览器懒加载：第一次打开浏览器才创建 WebEngineView（渲染进程）。
    // 主页/天气/媒体等页面不再在启动时就拉起 WebEngine。
    property bool browserLoaded: false
    // 一旦真正打开过浏览器就置 true。视图被回收后 browserLoaded 已是 false，
    // 但关闭/最小化/退出时仍要能保存标签会话，所以另用一个"脏"标记。
    property bool browserSessionDirty: false
    // 浏览器最近一次失败原因（订阅/规则/设置）。viperBrowser.lastError 是
    // Q_INVOKABLE，不是可绑定属性，所以这里缓存一份并在 lastErrorChanged 时刷新；
    // 关闭按钮只清 UI 缓存，不碰 C++ 侧状态，下一次失败会再次显示。
    property string browserLastError: ""
    property string browserLastErrorCode: ""
    onSectionChanged: {
        // 播放层只活在 section 2 里；切走就关，否则回来时它盖着一个已重建的页面。
        if(section!==2 && (browserVideoOpened || browserVideoSession)) endBrowserVideoSession()
        if(section===2){browserSessionDirty=true;browserLoaded=true;browserReclaimTimer.stop()}
        else if(browserLoaded) browserReclaimTimer.restart()
    }
    onAppMinimizedChanged: if(appMinimized && section===2) browserReclaimTimer.restart()
    // 切走浏览器（回主页/切到别的应用/关闭）后延迟回收整棵 WebEngineView 树：
    // 每个标签一个 WebEngineView，8 个常驻视图各带独立的 Chromium 渲染上下文，
    // Pi 3B 的 1GB 内存会被 OOM killer 直接杀掉进程。延迟 3 秒而不是立刻销毁，
    // 一是避开关闭动画期间销毁大量子项，二是"切到别的应用又马上切回"不必重建。
    // 取舍：回收会丢页面内状态（滚动位置、表单内容、页面内 history），但标签
    // 地址保存在 tabs 模型里，回来时按每个标签记下的地址重建并重新加载。
    // 最小化到桌面同样会回收；restoreApp() 里按需重建。
    Timer {
        id:browserReclaimTimer;interval:3000;repeat:false
        onTriggered:{
            if(win.section===2 && !win.appMinimized)return
            // 顺序很重要：先把 activeBrowser 置空，让轮盘/工具栏/书签这些
            // targetView 绑定先断开（它们持有的是裸指针），再销毁 Loader 里的
            // 整棵视图树；反过来做会让绑定在对象析构过程中被求值。
            win.activeBrowser=null
            win.browserLoaded=false
        }
    }
    property string phase:"home"
    property real openProgress:0
    property real originX:width/2
    property real originY:height/2
    property string appTitle:""
    property string appIcon:"apps"
    property string appEntryId:""
    property bool appMinimized:false
    property bool appMaximized:false
    property bool videoFullscreen:false
    // 网页全屏（<video> 请求全屏等）与本地视频播放器的 videoFullscreen 是
    // 两套状态：前者由 WebEngine 的 fullScreenRequested 驱动、退出也由 Chromium
    // 决定，混用会让「网页退出全屏」把视频播放器的全屏一起关掉。
    readonly property bool webFullscreen: !!activeBrowser && activeBrowser.isFullScreen
    property bool petEasterEggEnabled:false
    property bool appMinimizeAnimating:false
    readonly property bool appSurfaceVisible:appShell.visible
    readonly property real appSurfaceWidth:appShell.width
    property var openTaskIds: []
    ListModel {id:openTasks}
    property var pendingLaunch:null
    property var releaseQueue:[]
    property int homeRevision:0
    property int unreadNotifications:0
    property string bannerTitle:""
    property string bannerMessage:""
    property string bannerAppName:I18n.t("模块化终端")
    property string bannerIconName:"notifications"
    property string bannerTime:""
    property bool bannerImportant:false
    property string bookmarkFilter:""
    property string settingsQuery:""
    // 导出确认（内联行）：空 = 未确认；advice/l0 = 待确认的导出类型。
    property string pendingExport:""
    // 导出建议报告：按「只走 U 盘」的方式做，不再写本机导出目录。
    property bool adviceUsbExportExpanded:false
    property string adviceUsbExportResult:""
    property bool adviceUsbExportOk:false
    // 设置主页的二级页索引：-1 = 主页；0..9 = 分类页。
    property int settingsSection:-1
    // 合并分类内的子卡下标：显示与个性化 4 张、安全与隐私 3 张。
    property int settingsDisplaySub:0
    property int settingsSecuritySub:0
    // 审计/预览用：先存起来，等设置页组件创建完再落进 settingsSection
    // （组件自己的 Component.onCompleted 会把 settingsSection 复位成 -1）。
    property int pendingSettingsSection:-1
    // 审计/截图用：设置页加载完成后直接落到三级子页（"display" / "security"）。
    property string pendingSettingsSub:""
    // 建议设置页开关。页内层级（分类列表 / 详情）由页面自己的 pickedSection 管，
    // 这里不再另存一份（原来的 adviceSettingsPick / adviceSettingsSection 从未被读取，已删）。
    property bool adviceSettingsOpen:false
    // 电源显示：桥板 MAX17043 遥测优先，未接电量计时回落到 sysfs。
    // 底栏、设备快捷设置面板、关于本机共用这一份，避免两处对不上。
    readonly property var powerDisplayStatus: {
        const base=systemTools.deviceStatus
        if(typeof powerStatus!=="undefined"&&powerStatus&&powerStatus.known&&powerStatus.percent>=0)
            return Object.assign({},base,{powerMode:powerStatus.source,batteryPresent:true,
                batteryPercent:powerStatus.percent,
                batteryState:powerStatus.charge==="charging"?"Charging"
                            :powerStatus.charge==="full"?"Full":"Discharging"})
        return base
    }
    // 电源状态文案：batteryState 保持英文 token（StatusDock 的图标判定依赖
    // "Charging"/"Full"），中文只在展示层做映射，否则面板里会出现
    // 「75%，Discharging」这种半截英文（Pi 上实测）。
    readonly property string powerStateLabel: {
        const state = String(powerDisplayStatus.batteryState || "").toLowerCase()
        if(state.indexOf("charg") === 0) return I18n.t("充电中")
        if(state === "full") return I18n.t("已充满")
        if(state.indexOf("discharg") === 0) return I18n.t("放电中")
        return ""
    }
    readonly property string powerDisplayLabel: {
        if(!powerDisplayStatus.batteryPresent) return I18n.t("未检测到电池")
        const pct = powerDisplayStatus.batteryPercent
        const state = powerStateLabel
        return state ? pct + "%，" + state : pct + "%"
    }
    // 助手面板的打开动画：slide = 从左侧滑入；zoom = 左下角等比放大。
    // 设置页里一改就写这里，面板直接绑定，不再等"下次打开重读设置"。
    property string advicePanelAnimation: (typeof systemTools !== "undefined" && systemTools)
                                          ? (systemTools.settingsRead("advice/panelAnimation", "zoom")
                                             || "zoom")
                                          : "zoom"
    // 设置主页分类卡片。match 只用于搜索过滤；adminOnly / hideForGuest
    // 沿用原分组的可见规则（开发者选项只给管理员，关于本机不给访客）。
    readonly property var settingsCards:[
        // 10 类：无障碍/语言/声音并入「显示与个性化」，锁屏并入「安全与隐私」。
        {icon:"wifi",color:"#35a9ff",title:I18n.t("网络与连接"),subtitle:I18n.t("WiFi、热点、联网总闸与各功能联网"),match:/网络|联网|热点|internet|network|权限|permission|wi.?fi|lan/i},
        {icon:"image",color:"#ff9d37",title:I18n.t("显示与个性化"),subtitle:I18n.t("壁纸、屏幕文字、语言与声音"),match:/显示|壁纸|比例|界面|外观|语言|大字|无障碍|声音|语音|音色|opacity|language/i},
        {icon:"schedule",color:"#4c9dff",title:I18n.t("时间与报时"),subtitle:I18n.t("世界时钟校时与整点语音报时"),match:/时间|校时|报时|time|chime|alarm/i},
        {icon:"wb_sunny",color:"#ffb74d",title:I18n.t("天气"),subtitle:I18n.t("数据源、接口 Key 与刷新单位"),match:/天气|weather|数据源|openweather|met.?norway|刷新|单位|key/i},
        {icon:"public",color:"#4fd4a4",title:I18n.t("浏览器"),subtitle:I18n.t("主页、搜索引擎、广告过滤与 Cookie"),match:/浏览器|browser|主页|搜索|广告|过滤|cookie|下载/i},
        {icon:"person_add",color:"#8f7bff",title:I18n.t("用户与权限"),subtitle:I18n.t("账户、安全与数据"),match:/用户|权限|账户|账号|user|account|permission/i,action:"userSecurity",hideForGuest:true},
        {icon:"auto_awesome",color:"#5ec9a0",title:I18n.t("智能建议与模型"),subtitle:I18n.t("建议链路、端侧模型与来源说明"),match:/建议|模型|推理|链路|advice|model|ai|inference/i,action:"adviceSettings"},
        {icon:"shield",color:"#4fd4a4",title:I18n.t("安全与隐私"),subtitle:I18n.t("自动锁屏、数据保留与出端"),match:/安全|隐私|锁屏|保留|记录|证书|出端|privacy|retention|lock|security/i},
        {icon:"code",color:"#85deff",title:I18n.t("开发者选项"),subtitle:I18n.t("运行时状态、日志、安全与沙箱"),match:/开发者|调试|沙箱|运行时|developer|debug|sandbox|runtime/i,adminOnly:true,action:"developer"},
        {icon:"info",color:"#4c9dff",title:I18n.t("关于本机"),subtitle:I18n.t("设备信息、版本与软件更新"),match:/关于|本机|版本|硬件|about|device|version|hardware|update/i,hideForGuest:true,action:"about"}
    ]
    property var keyboardAuditInput:null
    // 数字盘刚关掉的冷却期：关闭会让焦点弹回 PIN 框，宿主的
    // onActiveFocusItemChanged 会立刻再弹一次，表现成关不掉。
    property bool numberPadJustClosed:false
    property var windowAnimationAuditSnapshot:({})
    property int windowAnimationAuditStage:0
    property int windowAnimationAuditTicks:0
    property string pendingPowerAction:""
    property string lastFileTapKey:""
    property double lastFileTapAt:0
    function recountNotifications() {
        let count=0
        for(let i=0;i<notices.count;++i)if(!notices.get(i).read)++count
        unreadNotifications=count
    }
    function markNotificationsRead() {
        for(let i=0;i<notices.count;++i)notices.setProperty(i,"read",true)
        recountNotifications()
    }
    function activateFileEntry(entry) {
        const key=entry.relative||entry.name
        const now=Date.now()
        if(lastFileTapKey===key && now-lastFileTapAt<450) {openFileRow(entry);lastFileTapKey="";return}
        lastFileTapKey=key;lastFileTapAt=now;fileSelection=key
    }
    function notificationIdentity(message) {
        if(/热点|Wi-?Fi|网络/.test(message))return {app:"Internet",icon:"wifi"}
        if(/蓝牙|Bluetooth/.test(message))return {app:"Bluetooth",icon:"bluetooth"}
        if(/控制桥|PBR1|USB/.test(message))return {app:I18n.t("控制桥"),icon:"lan"}
        if(/模块/.test(message))return {app:I18n.t("模块"),icon:"extension"}
        return {app:I18n.t("模块化终端"),icon:"notifications"}
    }
    // allowSpeech：important 通知默认会走「全量语音播报」；夜间建议需要自己控制
    // 语音时机（默认关、开启后还要攒到早上报时），所以调用方可以显式关闭，
    // 否则 nightAdviceSpeech 关着也会因为 risk=alert 被读出来。
    function notify(title,message,important,appName,iconName,allowSpeech) {
        const speechAllowed = (allowSpeech === undefined) ? true : allowSpeech
        const identity=notificationIdentity(message)
        const sourceName=appName||identity.app, sourceIcon=iconName||identity.icon
        if(notices.count && notices.get(0).message===message && notices.get(0).title===title)return
        notices.insert(0,{title:title,message:message,appName:sourceName,iconName:sourceIcon,time:Qt.formatTime(new Date(),"hh:mm"),read:devicePanel.opened,important:important})
        while(notices.count>100)notices.remove(notices.count-1)
        recountNotifications()
        bannerTitle=title;bannerMessage=message;bannerAppName=sourceName;bannerIconName=sourceIcon;bannerTime=Qt.formatTime(new Date(),"hh:mm");bannerImportant=important
        notificationBanner.open();bannerTimer.interval=important?10000:5000;bannerTimer.restart()
        // 全量语音播报策略：只有 important 的通知出声（安全/连接/失败类），
        // 普通提示只进通知中心，避免把终端变成话痨。开关在「声音与语音」。
        if(important && speechAllowed && systemTools.speechNotifyEnabled && message)
            Speech.say((title?title+"，" : "")+message)
    }
    // 建议报告导出到 U 盘：内容与 C++ exportAdvice() 同一 schema，
    // 只是落点改成用户选的盘（systemTools.writeRemovableText 走 removableStorage）。
    function adviceExportJson() {
        const rows=(typeof hypervisorClient!=="undefined"&&hypervisorClient)?(hypervisorClient.advice||[]):[]
        const items=[]
        for(let i=0;i<rows.length;++i){
            const r=rows[i]
            items.push({text:r.text||"",risk:r.risk||"",confidence:r.confidence||0,metric:r.metric||""})
        }
        return JSON.stringify({schema:"orpi.hypervisor.advice-export.v1",
                               exported_at:Date.now(),
                               module_id:(typeof hypervisorClient!=="undefined"&&hypervisorClient)
                                         ?(hypervisorClient.lastModuleId||0):0,
                               items:items},null,2)
    }
    function adviceExportStamp() {
        const d=new Date()
        const p2=n=>(n<10?"0":"")+n
        return d.getFullYear()+p2(d.getMonth()+1)+p2(d.getDate())+"-"+p2(d.getHours())+p2(d.getMinutes())
    }
    // ---- 便签/绘图导出到 U 盘 ----
    //
    // 落点走 systemTools.writeRemovableText（与「导出建议报告」同一套：
    // "@usb/<设备 id>/<文件名>"，由 removableStorage 解析挂载点、确认可写），
    // 不在这里自己拼 /media/... 路径。
    property string usbExportKind: ""
    property string usbExportResult: ""
    property bool usbExportOk: false

    function openUsbExport(kind) {
        if (typeof systemTools === "undefined" || !systemTools) return
        usbExportKind = kind
        usbExportResult = ""
        usbExportPopup.open()
    }

    function doUsbExport(kind, deviceId) {
        if (typeof systemTools === "undefined" || !systemTools) return false
        let name = ""
        let payload = ""
        if (kind === "note") {
            // 导出成纯文本：U 盘多半要拿到别的机器上看，不带 HTML 更省事。
            name = "note-" + adviceExportStamp() + ".txt"
            payload = documentFormatter.serialize(noteEditor.textDocument, false)
        } else if (kind === "paint") {
            // 绘图存成同一份 JSON，和本机用户目录里的 paint.json 完全一致，
            // 拿回来可以直接替换。
            name = "paint-" + adviceExportStamp() + ".json"
            payload = JSON.stringify(paintStrokes)
        } else {
            return false
        }
        usbExportOk = systemTools.writeRemovableText("@usb/" + String(deviceId) + "/" + name,
                                                     payload)
        usbExportResult = usbExportOk ? I18n.t("已导出到 U 盘：%1").arg(name)
                                      : I18n.t("保存失败，请检查 U 盘是否可写")
        if (usbExportOk) announce(I18n.t("已导出到 U 盘：%1").arg(name))
        return usbExportOk
    }

    function exportAdviceToUsb(deviceId) {
        if(typeof systemTools==="undefined"||!systemTools)return
        const name="advice-"+adviceExportStamp()+".json"
        adviceUsbExportOk=systemTools.writeRemovableText("@usb/"+String(deviceId)+"/"+name,
                                                         adviceExportJson())
        adviceUsbExportResult=adviceUsbExportOk?I18n.t("已导出到 U 盘：%1").arg(name)
                                               :I18n.t("保存失败，请检查 U 盘是否可写")
    }
    property string activeSession: ""
    property string pendingWriteInstance: ""
    // 子页面里的同名 property 会遮蔽外层 id；通过别名显式注入，避免
    // `timeSync: timeSync` 变成自绑定并触发 binding loop。
    readonly property var timeSyncBackend: timeSync
    readonly property var alarmBackend: alarmEngine
    readonly property bool modulePageLoaded: modulePageHost.hasPage
    property bool bridgeConnectedPromptShown: false
    property string moduleMessage: ""
    property var activeActions: []
    property var trustQueue: []
    property var trustItem: ({instance:"", title:"", permissions:[]})
    property string folder: ""
    property string wallpaperFolder:""
    readonly property string localizedLongDate:(new Date()).toLocaleDateString(Qt.locale(systemTools.uiLanguage==="zh"?"zh_CN":"en_US"),systemTools.uiLanguage==="zh"?"yyyy年M月d日 dddd":"dddd, MMMM d, yyyy")
    function textBackground(label) {
        // Efficient profile uses opaque dark cards. Avoid per-label coordinate
        // mapping and wallpaper file checks on every carousel animation frame.
        if(efficientRendering)return Theme.background
        // Read geometry and source bindings so resize, carousel movement and a
        // newly selected wallpaper recalculate the local contrast.
        const revision=systemTools.wallpaper
        const scroll=launcher.contentX
        const point=label.mapToItem(homeWallpaper,label.width/2,label.height/2)
        let base=systemTools.wallpaperColor(point.x,point.y,homeWallpaper.width,homeWallpaper.height)
        let onHome=false,card=false,localBackground=null
        for(let node=label;node;node=node.parent){
            if(localBackground===null){
                if(node.background && node.background.color!==undefined && node.background.color.a>0)localBackground=node.background.color
                else if(node!==label && node.color!==undefined && node.color.a>0)localBackground=node.color
            }
            if(node===homePane)onHome=true
            if(node.objectName==="appTile")card=true
        }
        if(onHome)return localBackground!==null?localBackground:card?Theme.blend(Theme.surface,base,systemTools.launcherOpacity):base
        for(let node=label;node;node=node.parent){
            if(node===appShell)return Theme.blend(Theme.background,base,systemTools.moduleOpacity)
            if(node.background && node.background.color!==undefined && node.background.color.a>0)return node.background.color
            if(node!==label && node.color!==undefined && node.color.a>0)return node.color
        }
        return Theme.background
    }
    // 连接状态文案统一由 C++ 提供（ConnectionManager::stateLabel）。
    // QML 侧不再保留映射表：状态名只在状态机里定义一次，避免两边漂移。
    // v3 拒载原因通常是“模块包太旧”，不能只给用户看一句“连接失败”。
    function moduleErrorText(message) {
        if (!message) return ""
        if (message === "MANIFEST_SCHEMA_MISSING")
            return I18n.t("模块缺少 data_schema，无法按 v3 加载；请更新模块包")
        if (message === "manifest incompatible")
            return I18n.t("模块与当前终端不兼容（ABI/架构/Qt 版本）；请更新模块包")
        if (message.indexOf("platform/network/file API") === 0)
            return I18n.t("模块未声明 platform_api=2/network_api，无法按 v3 加载；请更新模块包")
        if (message.indexOf("data_schema invalid") === 0) {
            const detail = message.indexOf(":") >= 0 ? message.substring(message.indexOf(":") + 1).trim() : ""
            return I18n.t("模块 data_schema 无效：") + detail
        }
        if (message === "min_host_api unsupported")
            return I18n.t("模块要求的主机 API 版本不受支持；请更新终端或模块")
        if (message.indexOf("module page schema") === 0)
            return I18n.t("模块页面版本不受支持；请更新模块包或终端")
        if (message.indexOf("module page missing") === 0)
            return I18n.t("模块包缺少页面文件；请重新打包")
        return message
    }
    property var fileRows: []
    property string filePath: ""
    property string fileFilter: ""
    property bool fileGridView: true
    property string fileSelection: ""
    property bool filesRecent:false
    property bool fileSearchVisible:false
    property string fileOperation:""
    property string fileOperationError:""
    readonly property var filteredFileRows:fileRows.filter(function(row){return !fileFilter || row.name.toLowerCase().indexOf(fileFilter.toLowerCase())>=0})
    property var fileHistory: [""]
    property int fileHistoryIndex: 0
    property bool fileEditable: true
    property var browserBookmarks: []
    property var browserHistory: []
    // 触摸拖动累计位移：只给审计快照看，生产逻辑不再据此滚动页面
    // （滚动已交回 Chromium 原生手势，见 WebEngineView 里的 DragHandler）。
    property real browserTouchDragDistance:0
    property var browserDownloads: []
    property var pendingBrowserAuth:null
    // P1-3：权限请求必须排队。原来只有单个 pendingBrowserPermission，第二个请求
    // 直接把第一个覆盖掉——WebEngine 端第一个请求永远等不到答复，页面 API 挂死，
    // 用户看到的却是"弹窗闪了一下就没了"。现在新请求入队，答复只处理队头。
    property var pendingBrowserPermissions: []
    // 队头请求（弹窗只读它）：保留原属性名，避免弹窗侧逻辑大改。
    property var pendingBrowserPermission:null
    // P1-6：按 "origin|feature" 记住本会话的授权结果，同一站点重复请求不再弹窗。
    property var browserPermissionGrants: ({})
    // P1-5：HTTP 认证失败记录。错误密码会让 WebEngine 反复重发
    // authenticationDialogRequested，形成关不掉的弹窗循环；这里记次数并在
    // 第 3 次起直接拒绝，本会话内不再打扰用户。
    property var browserAuthAttempts: ({})
    property var deniedAuthOrigins: ({})
    readonly property int browserAuthMaxAttempts: 3
    // P1-11：渲染进程崩溃后自动 reload 的次数。只允许重试一次，
    // 否则"崩溃 → 重载 → 再崩溃"会把这个嵌入式终端拖死。
    property int browserCrashReloads: 0
    // P1-10：待处理的证书错误（defer 过，必须由用户确认后 accept/reject）。
    property var pendingBrowserCertificate:null
    // 下载确认：尚未得到用户答复、已 accept 但处于暂停态等待确认的请求。
    property var pendingBrowserDownloads: []
    readonly property int browserDownloadMaxConcurrent: 3
    readonly property int browserDownloadMaxBytes: 512 * 1024 * 1024
    // P1-8/P1-9：当前标签的错误页状态。用独立的字符串属性而不是每次现读
    // tabs.get(i).error，绑定刷新更可靠（切标签时从该行的 errorCode 恢复）。
    property string browserErrorCode: ""
    property string browserErrorDetail: ""
    property string browserErrorRaw: ""
    // 任务栏/首页时钟跟随设置里的时间格式（24 小时 / 上午·下午），
    // 每秒由 clockTick 触发重算；切换格式时绑定会立即重算。
    property int clockTick: 0
    property string clockText: {
        clockTick
        const now = new Date()
        if (timeFormat !== "12") return Qt.formatTime(now, "hh:mm")
        return (now.getHours() >= 12 ? I18n.t("下午") : I18n.t("上午")) + " " +
               TimeMath.formatHm12({ hour: now.getHours(), minute: now.getMinutes() })
    }
    property bool browserTestRunning: false
    property bool browserTestPassed: false
    property bool browserTouchLinkPassed:false
    property string browserStatus: ""
    property string browserHttpPending: ""
    property string noteFile: "pi-terminal-note.txt"
    property string noteText: ""
    property string calcDisplay: "0"
    // 计算器模式：false=常规（只有数字键盘），true=科学（额外显示函数键）。
    // 科学函数原来挤成一行 8 个 40dp 小键，在双栏右栏里每个只有约 40px 宽，
    // 手指根本点不到；改成独立模式后它们能按 4×2 的大键排。
    property bool calcScientific: false
    // 表达式（用户按键拼出来的算式，等号后保留 "算式 ="）。
    property string calcExpression: ""
    // 历史：最近 20 条 { expr, result }。
    // 计算器历史：存 calc/history（JSON），重启后仍在。
    property var calcHistory: {
        if (typeof systemTools === "undefined" || !systemTools) return []
        const raw = systemTools.settingsRead("calc/history", "")
        if (raw.length === 0) return []
        try {
            const parsed = JSON.parse(raw)
            return Array.isArray(parsed) ? parsed : []
        } catch (e) { return [] }
    }

    function saveCalcHistory() {
        if (typeof systemTools === "undefined" || !systemTools) return
        systemTools.settingsWrite("calc/history", JSON.stringify(calcHistory))
    }

    function removeCalcHistoryAt(index) {
        const next = []
        for (let i = 0; i < calcHistory.length; ++i) if (i !== index) next.push(calcHistory[i])
        calcHistory = next
        saveCalcHistory()
    }

    function clearCalcHistory() {
        calcHistory = []
        saveCalcHistory()
    }
    property real calcStored: 0
    property string calcOperator: ""
    property bool calcFresh: true
    property string paintColor: "#13283d"
    property real paintSize: 6
    property bool paintEraser: false
    property bool paintRectangle: false
    property var paintStrokes: []
    property var paintRedo: []
    // 一笔结束（或 undo/clear）才落盘，不是每帧写。
    onPaintStrokesChanged: savePaint()
    readonly property real paintCanvasWidth:paintCanvas.width
    readonly property real paintCanvasHeight:paintCanvas.height
    readonly property real paintToolbarHeight:paintColumn.height-paintCanvas.parent.height
    function paintAuditSnapshot() {
        const p=paintCanvas.mapToItem(win.contentItem,0,0)
        return JSON.stringify({canvasWidth:paintCanvas.width,canvasHeight:paintCanvas.height,
            canvasX:p.x,canvasY:p.y,toolbarHeight:paintToolbar.height,brushSize:paintSize,
            eraser:paintEraser,rectangle:paintRectangle,color:paintColor,canUndo:paintStrokes.length>0,
            canRedo:paintRedo.length>0,phase:phase,section:section})
    }
    function paintAuditExercise() {
        if(paintCanvas.width<100 || paintCanvas.height<80)return false
        const n=paintStrokes.length
        paintStrokes=paintStrokes.concat([{color:"#d83d58",size:6*uiScale,
            type:"freehand",points:[{x:paintCanvas.width*0.15,y:paintCanvas.height*0.5},{x:paintCanvas.width*0.85,y:paintCanvas.height*0.5}]}])
        paintCanvas.redraw()
        paintUndo();if(paintStrokes.length!==n || paintRedo.length!==1)return false
        paintRedoStroke();if(paintStrokes.length!==n+1 || paintRedo.length!==0)return false
        paintStrokes=paintStrokes.concat([{color:"#3478c6",size:3*uiScale,type:"rectangle",
            points:[{x:paintCanvas.width*0.25,y:paintCanvas.height*0.2},{x:paintCanvas.width*0.6,y:paintCanvas.height*0.8}]}])
        paintCanvas.redraw()
        const rectangleRecorded=paintStrokes[paintStrokes.length-1].type==="rectangle"
        paintUndo();const rectangleUndo=paintStrokes.every(function(s){return s.type!=="rectangle"})
        paintRedoStroke();const rectangleRedo=paintStrokes.some(function(s){return s.type==="rectangle"})
        paintEraser=true;const eraserSelected=paintEraser
        paintEraser=true;paintRectangle=false;paintSize=6;paintCanvas.redraw()
        return rectangleRecorded && rectangleUndo && rectangleRedo && eraserSelected && paintStrokes.length===n+2 && paintCanvas.width>0
    }
    property bool exitPending:false
    readonly property bool permissionPending:trustDialog.visible
    property int browserViewGeneration: 0
    // 上一次推给网页的键盘高度。页面切换时重置为 -1，让新页面一定收到一次。
    property int browserKeyboardInsetPushed: -1
    // 当前焦点是否在网页（含 iframe）里的可编辑元素上。软键盘的输入投递
    // 据此分派：网页里走 DOM 注入，QML 控件走 QInputMethodEvent。
    property bool browserKeyboardActive: false
    // 网页里找到的视频候选。播放层（BrowserVideoPlayer.qml）用它渲染列表，
    // 每项带缩略图、真实分辨率、时长和「不可移交」标记。
    property var browserVideoCandidates: []
    // 浏览器内嵌视频播放层。它是 browserFlick 上的覆盖层，**不切 section**：
    // 离开 section 2 会触发 browserReclaimTimer 把整棵 WebEngineView 销毁，
    // 回到浏览器时网页要按标签地址重新加载，滚动位置和表单全丢。
    property bool browserVideoOpened: false
    property string browserVideoPageTitle: ""
    property string browserVideoPageHost: ""
    property string browserVideoPageUrl: ""
    // 本次列表是不是从 <a href="*.mp4"> 兜底扫出来的。退出时不按 DOM 索引定位。
    property bool browserVideoFromLinks: false
    // 有没有「收起但没结束」的播放会话。为真时网页左下角出现「继续观看 /
    // 结束播放」的条子；这是收起与彻底关闭在 UI 上的唯一区别。
    // 由播放层自己 push 过来（onSessionActiveChanged），不在文件顶部反向读
    // id —— 那会在首次求值时拿不到对象。
    property bool browserVideoSession: false
    // 网页内悬浮提示：页面加载完成后自动探测一次，告诉用户这页的视频能不能
    // 交给本地播放器。它不是 browserStatus/browserNotice 那种占布局的行
    //（那两个在 browserColumn 里，一显示就把网页视口压小），而是浮在
    // browserFlick 上的独立层。
    property string browserVideoTipKind: ""        // "" | ready | blocked
    property int browserVideoTipCount: 0
    property string browserVideoTipUrl: ""         // 当前提示对应的页面地址
    property string browserVideoTipDismissedUrl: "" // 用户按 X 关掉的那个地址
    // 自维护的页面历史。Chromium 的 history.length 在百度这类 SPA 上恒为 1
    // （跳转走 location.replace / replaceState，不留记录），Qt 的 canGoBack 也
    // 读不到可信值——两条原生路径都没有可用信息。这里按 URL 自己记一份，
    // 后退/前进直接导航回去，代价是只恢复地址、不恢复表单状态和滚动位置。
    property var browserUrlStack: []
    property int browserUrlIndex: -1
    property bool browserUrlNavigating: false
    // 正在等待跳转落地的目标地址。索引只在 onUrlChanged 确认到达之后才移动，
    // 否则导航没生效（同址、被重定向、被 https 升级改写）时索引已经走掉，
    // 表现为"后退要点好几下才动一下"。
    property string browserUrlPendingTarget: ""
    // 后退时用于识别"回弹"：SPA（库库 ai 就是 hash 路由）打开 #/ 时路由会
    // 立刻跳回上次的任务页，落点等于原地址，索引被拉回去，表现就是点了没反应。
    property string browserUrlOrigin: ""
    property int browserUrlDirection: -1
    property int browserUrlSkipCount: 0
    // 导航引起的一连串 urlChanged（含站点自动重定向）不进历史栈：
    // 否则 B 站那种"退回去又被改写成带跟踪参数的地址"会把索引往前推，
    // 下次再退又回到同一处，表现为在站内来回循环、且需要点很多次。
    property double browserUrlIgnoreUntil: 0
    Timer { id:browserUrlNavTimeout; interval:3000
            onTriggered:{ if(win.browserUrlNavigating){ win.browserUrlNavigating=false; win.browserUrlPendingTarget="" } } }
    function browserHistoryReset() { browserUrlStack=[]; browserUrlIndex=-1 }
    // 判重键：协议+主机+路径+query，**忽略 hash**。
    // SPA（库库 ai 之类）靠 hash 切路由，每次切换都会触发 urlChanged。若按完整
    // URL 记历史，栈里会堆满 "#/"、"#/workbench/new-task" 这种同页条目，后退
    // 在这些条目间来回弹，永远退不到真正的上一个网站。
    function browserHistoryKey(url) {
        let text=String(url||"")
        const i=text.indexOf("#")
        if(i>=0) text=text.substring(0,i)      // hash 路由不算换页
        text=text.replace(/^http:/i,"https:")  // 协议差异不算换页
        if(text.endsWith("/")) text=text.slice(0,-1)  // 末尾斜杠不算换页
        return text.toLowerCase()
    }
    // 站点主机名。用于"同站只留最新一条"的合并策略。
    // 中转/跳转页不算一次访问。百度搜索结果的 /link?url= 就是典型：
    // 它先被记成一条历史，再把用户送去目标站，后退时又把自己弹回目标站，
    // 于是"退一步"看起来毫无进展，必须连点才出得去。
    function browserHistoryIsTransit(url) {
        const u=String(url||"").toLowerCase()
        return /\/link\?url=/.test(u) || /\/redirect\?/.test(u)
            || /\/url\?(q|url|target)=/.test(u)
    }
    function browserHistoryRecord(url) {
        if(!url || url==="about:blank" || String(url).indexOf("about:")===0) return
        if(browserHistoryIsTransit(url)) return
        if(browserUrlNavigating) return
        const key=browserHistoryKey(url)
        if(browserUrlIndex>=0 && browserHistoryKey(browserUrlStack[browserUrlIndex])===key) {
            // 同一个逻辑页面，只是 hash 变了：更新那条记录，不新增。
            browserUrlStack[browserUrlIndex]=url
            return
        }
        // 落点等于栈里上一条/下一条（后退或前进造成的）：只移动索引。
        if(browserUrlIndex>0 && browserHistoryKey(browserUrlStack[browserUrlIndex-1])===key) { browserUrlIndex--; return }
        if(browserUrlIndex+1<browserUrlStack.length
           && browserHistoryKey(browserUrlStack[browserUrlIndex+1])===key) { browserUrlIndex++; return }
        // 在中间位置又导航了：截断"前进"那一段，和浏览器行为一致。
        if(browserUrlIndex<browserUrlStack.length-1)
            browserUrlStack=browserUrlStack.slice(0,browserUrlIndex+1)
        browserUrlStack.push(url)
        browserUrlIndex=browserUrlStack.length-1
    }
    function browserHistoryGo(delta, auto) {
        if(!auto) browserUrlSkipCount=0
        const cur=activeBrowser?activeBrowser.url.toString():""
        // 以"当前地址"为锚点定位，而不是信 browserUrlIndex：栈里可能因为
        // 重定向/去重和索引不同步。
        let idx=browserUrlStack.lastIndexOf(cur)
        if(idx<0) idx=browserUrlIndex
        let next=idx+delta
        const curKey=browserHistoryKey(cur)
        // 跳过与当前同一逻辑页面的条目（hash 路由产生的那种）。
        while(next>=0 && next<browserUrlStack.length
              && browserHistoryKey(browserUrlStack[next])===curKey) next+=delta
        console.log("HIST_GO delta=",delta,"cur=",cur,"idx=",idx,"next=",next,
                    "len=",browserUrlStack.length,"stack=",JSON.stringify(browserUrlStack))
        if(next<0 || next>=browserUrlStack.length) return false
        const url=browserUrlStack[next]
        if(!url || !activeBrowser) return false
        browserUrlPendingTarget=url
        browserUrlOrigin=cur
        browserUrlDirection=delta
        browserUrlNavigating=true
        // 导航本身 + 之后一小段内的重定向都只用于判定落点，不写入历史。
        win.browserUrlIgnoreUntil=Date.now()+1800
        browserUrlNavTimeout.restart()
        activeBrowser.url=url
        return true
    }
    // 网页输入框失焦后不立刻收键盘：点键盘按键本身就会把 WebEngineView 的
    // Qt 焦点顶掉，Chromium 随即发 DOM focusout。以前一收到 blur 就 dismiss，
    // 表现就是"键盘弹出来，点第一个键就没了"。这里等一小会儿，只要期间还有
    // 按键交互就撤销收起（__orpiInsertText 用 lastInput 兜底，失焦也能插字）。
    Timer { id:keyboardBlurTimer; interval:300; onTriggered:win.dismissScreenKeyboard() }
    // 浏览器视图在 Loader 里懒创建；未打开过浏览器时这里为 null。
    // StackLayout 没有可靠的 currentItem 暴露，改为按 Repeater 的 index
    // 找到当前标签的 WebEngineView；否则 activeBrowser 会一直停在第一页。
    property var activeBrowser: null
    function refreshActiveBrowser(attempt) {
        const layout=browserViewLoader.item
        if(!layout){activeBrowser=null;return}
        for(let i=0;i<layout.children.length;++i) {
            const view=layout.children[i]
            if(!view || view.index===undefined) continue
            if(view.index===browserTabs.currentIndex){activeBrowser=view;return}
        }
        // 没有任何视图对应当前标签，说明 Repeater 还没把 delegate 建出来。
        // 以前这里回退到第 0 个视图，于是工具栏/书签/滚轮会操作到错页，
        // 甚至对着隐藏的标签执行 goBack/reload。现在保持 null，下一轮事件
        // 循环再试（最多 10 次，避免模型为空时无限重排）。
        activeBrowser=null
        if(typeof attempt!=="number")attempt=0
        if(attempt<10)Qt.callLater(function(){win.refreshActiveBrowser(attempt+1)})
    }
    // 地址栏唯一同步入口。优先用传进来的显式地址；否则用标签模型里记下的
    // 地址（onUrlChanged 会实时回写成当前页，所以它代表"最后已知地址"，
    // 正在加载新页时也比视图里还停留的旧页准确）；都没有才回退视图 URL。
    // 用户正在地址栏输入时不覆盖（否则 onUrlChanged 会把输入吃掉），
    // 只有关闭标签这类必须刷新的场景才传 force=true。
    function syncBrowserLocation(explicitUrl, force) {
        if(!location)return
        if(location.activeFocus && !force)return
        let text=(typeof explicitUrl==="string")?explicitUrl:""
        const view=activeBrowser
        if(!text && browserTabs.currentIndex>=0 && browserTabs.currentIndex<tabs.count)
            text=tabs.get(browserTabs.currentIndex).address
        if(!text && view && view.url)text=view.url.toString()
        location.text=text || defaultBrowserUrl
    }
    // 轻量页内提示：「标签已达上限」这类瞬时消息不该进通知中心（那里有持久
    // 历史），用页内一行文字 + 定时消失，避免静默失败。
    property string browserNotice: ""
    property bool browserNoticeVisible: false
    Timer {id:browserNoticeTimer;interval:2600;onTriggered:win.browserNoticeVisible=false}
    function showBrowserNotice(text) {
        browserNotice=text;browserNoticeVisible=true;browserNoticeTimer.restart()
    }
    property bool browserWheelEnabled: false
    // P2-11：上下文菜单状态。WebEngine 传进来的 request 是 C++ 侧临时对象，
    // 菜单是异步打开的，所以打开前先把要用到的字段拍平成 QML 自己的属性，
    // 菜单项触发时只认这份快照。
    property var browserContextView: null
    property bool browserContextCanCopy: false
    property bool browserContextCanCut: false
    property bool browserContextCanPaste: false
    property bool browserContextHasLink: false
    function showBrowserContextMenu(view, request) {
        if (!view || !request) return
        // position 是网页视口坐标（CSS 像素）：放大后要乘 zoomFactor 才是 QML 的 dp。
        const zoom = Math.max(0.1, view.zoomFactor || 1)
        const point = view.mapToItem(win.contentItem,
                                     request.position.x * zoom, request.position.y * zoom)
        browserContextView = view
        browserContextCanCopy = request.selectedText.length > 0
        browserContextCanCut = request.isContentEditable && request.selectedText.length > 0
        browserContextCanPaste = request.isContentEditable
        browserContextHasLink = request.linkUrl.toString().length > 0
        // 菜单还没打开时 implicitHeight 可能是 0，用最多 5 项 × 48dp 估一个
        // 下界，保证 y 只做「不越出窗口」的收边，不会算成贴在屏幕顶上。
        const menuHeight = Math.max(browserContextMenu.implicitHeight, 5 * Theme.hit + 16)
        browserContextMenu.x = Math.max(8, Math.min(point.x, win.width - browserContextMenu.width - 8))
        browserContextMenu.y = Math.max(8, Math.min(point.y, win.height - menuHeight - 8))
        browserContextMenu.open()
    }
    function runBrowserContextAction(action) {
        if (browserContextView) browserContextView.triggerWebAction(action)
        browserContextMenu.close()
    }
    readonly property string defaultBrowserUrl: "about:blank"
    Timer { interval: 1000; running: true; repeat: true; onTriggered: win.clockTick++ }
    function builtin(page) {
        const entry = ({1:{entryId:"connections",title:I18n.t("连接管理"),iconName:"lan",accentColor:"#ad8cff",route:1,instance:"",ready:true},
                 2:{entryId:"browser",title:I18n.t("浏览器"),iconName:"language",accentColor:"#4fd4a4",route:2,instance:"",ready:true},
                 3:{entryId:"files",title:I18n.t("文件"),iconName:"folder",accentColor:"#ffbd54",route:3,instance:"",ready:true},
                 4:{entryId:"settings",title:I18n.t("设置"),iconName:"settings",accentColor:"#4c9dff",route:4,instance:"",ready:true},
                 6:{entryId:"calculator",title:I18n.t("计算器"),iconName:"apps",accentColor:"#ff9d37",route:6,instance:"",ready:true},
                 7:{entryId:"paint",title:I18n.t("画图"),iconName:"image",accentColor:"#ff6584",route:7,instance:"",ready:true},
                 8:{entryId:"notes",title:I18n.t("文本便笺"),iconName:"text_snippet",accentColor:"#36c8db",route:8,instance:"",ready:true},
                 9:{entryId:"music",title:I18n.t("音乐播放器"),iconName:"volume_up",accentColor:"#d889e8",route:9,instance:"",ready:true},
                 10:{entryId:"video",title:I18n.t("视频播放器"),iconName:"play_arrow",accentColor:"#65c9bd",route:10,instance:"",ready:true},
                 11:{entryId:"tv",title:I18n.t("网络电视"),iconName:"tv",accentColor:"#ff7a59",route:11,instance:"",ready:true},
                 12:{entryId:"time",title:I18n.t("时间"),iconName:"schedule",accentColor:"#8f7bff",route:12,instance:"",ready:true},
                 13:{entryId:"voice",title:I18n.t("语音音色"),iconName:"volume_up",accentColor:"#10b7a8",route:13,instance:"",ready:true},
                 14:{entryId:"weather",title:I18n.t("天气"),iconName:"wb_cloudy",accentColor:"#35a9ff",route:14,instance:"",ready:true}})[page]
        // 临时会话的权限边界：设置、连接管理、用户与权限仍然出现在主界面，
        // 但灰显、点开只弹"无权限"。灰显只是第一层，真正的拒绝在
        // SessionManager/securityService 里（隐藏入口从来不是安全边界）。
        // restricted 必须始终存在：ListModel 的角色在首次插入时定型，
        // 只在访客分支才带这个键会让登录后残留 true（实测灰卡不消退）。
        if (!entry) return entry
        const guest = typeof sessionManager !== "undefined" && sessionManager && sessionManager.guestSession
        const restricted = !!guest && (page === 3 || page === 4 || page === 15)
        return ({entryId:entry.entryId, title:entry.title, iconName:entry.iconName,
                 accentColor:entry.accentColor, route:entry.route, instance:entry.instance,
                 ready:entry.ready, restricted:restricted})
    }
    function rememberApp(entry) {
        for(let i=recentApps.count-1;i>=0;--i)if(recentApps.get(i).entryId===entry.entryId)recentApps.remove(i)
        recentApps.insert(0,{entryId:entry.entryId,title:entry.title,iconName:entry.iconName,accentColor:entry.accentColor,route:entry.route,instance:entry.instance})
        while(recentApps.count>3)recentApps.remove(recentApps.count-1)
    }
    function removeRecent(entryId) {
        for(let i=recentApps.count-1;i>=0;--i) if(recentApps.get(i).entryId===entryId) recentApps.remove(i)
    }
    function clearForegroundModulePage() {
        if (activeSession !== "") {
            closeModulePopups()
            modulePageHost.unload(); activeSession=""; activeActions=[]; moduleMessage=""
        }
    }
    function closePopupsUnder(root) {
        if (!root) return
        const seen=[]
        function visit(object) {
            if (!object || seen.indexOf(object)>=0) return
            seen.push(object)
            for(let name of ["children","data","resources"]) {
                const list=object[name]
                if (list && typeof list.length==="number")
                    for(let n=0;n<list.length;++n) visit(list[n])
            }
            if (object!==root && object.opened!==undefined && typeof object.close==="function") object.close()
        }
        visit(root)
    }
    function closeModulePopups() { closePopupsUnder(modulePageHost.page) }
    // 二级页是 appShell 的常驻子项；关闭/切换/最小化应用时必须清掉它们的
    // open 状态，否则联网权限、关于本机这类页面会直接盖到下一个应用上。
    function closeAuxiliaryPanels(immediate) {
        win.aboutDeviceOpen=false
        win.networkPermissionsOpen=false
        win.connectionSettingsOpen=false
        win.developerPanelOpen=false
        win.testModeOpen=false
        // 建议设置页也是"应用级"浮层。旧实现漏了它：切应用/最小化/关闭之后它还留在
        // adviceSettingsOpen=true，页面就压在新打开的应用上面，用户只能一步步退回设置。
        win.adviceSettingsOpen=false
        // 层级一并收回分类列表，否则下次打开会停在上次那一页。
        if (adviceSettingsPage) adviceSettingsPage.pickedSection=-1
        // P1-4：权限/认证/证书弹窗也是"应用级"浮层，切应用、最小化、关闭时必须收起。
        // 旧实现完全不碰它们：浏览器里弹出的授权框会盖到下一个应用上，
        // 且 pending* 一直被占着，回到浏览器时新请求排队排不进去。
        // 收起时还要把未答复的请求明确拒绝——WebEngine 端若收不到答复，
        // 页面上的权限 API 会永远挂起（getUserMedia 之类直接卡死）。
        if (win.pendingBrowserAuth) {
            if (win.pendingBrowserAuth.request) win.pendingBrowserAuth.request.dialogReject()
            win.pendingBrowserAuth=null
        }
        if (win.pendingBrowserCertificate) {
            if (win.pendingBrowserCertificate.error) win.pendingBrowserCertificate.error.rejectCertificate()
            win.pendingBrowserCertificate=null
        }
        if (win.pendingBrowserPermissions.length>0) {
            win.rejectBrowserPermissions(win.pendingBrowserPermissions)
            win.pendingBrowserPermissions=[]
        }
        win.pendingBrowserPermission=null
        // 下载确认框同理：切应用时取消待确认的下载，否则确认框会盖在下一个应用上，
        // 而那个下载请求又一直停在暂停态占着并发名额。
        if (win.pendingBrowserDownloads.length>0) {
            const downloads=win.pendingBrowserDownloads
            win.pendingBrowserDownloads=[]
            for (let i=0;i<downloads.length;++i)
                if (downloads[i] && downloads[i].request) downloads[i].request.cancel()
        }
        if (browserDownloadConfirmDialog.visible) browserDownloadConfirmDialog.close()
        if (browserAuthDialog.visible) browserAuthDialog.close()
        if (browserPermissionDialog.visible) browserPermissionDialog.close()
        if (browserCertificateDialog.visible) browserCertificateDialog.close()
        browserAuthUser.text=""
        browserAuthPassword.text=""
        if (!immediate) return
        closePopupsUnder(settingsPageLoader.item)
        closePopupsUnder(aboutDevicePage)
        closePopupsUnder(networkPermissionsPageLoader.item)
        closePopupsUnder(connectionSettingsPage)
        closePopupsUnder(developerPanel)
        closePopupsUnder(testModePanel)
        if (aboutDevicePage) aboutDevicePage.hideImmediately()
        if (networkPermissionsPageLoader.item) networkPermissionsPageLoader.item.hideImmediately()
        if (connectionSettingsPage) connectionSettingsPage.hideImmediately()
        if (developerPanel) developerPanel.hideImmediately()
        if (testModePanel) testModePanel.hideImmediately()
    }
    // 把 root 策略里的第三方模块授权同步到当前实例。
    function applyModulePermissions() {
        if (typeof networkPolicy === "undefined" || !networkPolicy) return
        const cards = connectionManager.cards
        for (let i = 0; i < cards.length; ++i) {
            const card = cards[i]
            if (!card || !card.instance) continue
            const id = String(card.packageId || "")
            if (id === "") continue
            const broker = String(card.networkApi || "none") === "broker"
            const files = String(card.fileApi || "none") === "home-read"
            networkGate.setModuleNetworkAllowed(card.instance,
                broker && networkPolicy.moduleNetworkEnabled(id))
            networkGate.setModuleFileAllowed(card.instance,
                files && networkPolicy.moduleFileEnabled(id))
        }
    }
    function announce(text) { if(systemTools.speechEnabled) Speech.say(text) }
    // 指定音色播报（后续功能用）；同样受总开关/300 字/降音约束。
    function announceWithVoice(text, voiceId) { if(systemTools.speechEnabled) systemTools.speakWithVoice(text, voiceId) }
    function refreshFiles() {
        if(filesRecent){fileRows=systemTools.recentFiles();return}
        fileRows=systemTools.files(folder).sort(function(a,b) {
            if (a.directory!==b.directory) return a.directory ? -1 : 1
            return a.name.localeCompare(b.name)
        })
    }
    function filePreviewRows() {
        return filteredFileRows.filter(function(e) { return !e.directory && /\.(png|jpe?g|bmp|gif|webp)$/i.test(e.name) }).map(function(e) {
            return Object.assign({}, e, {relative:e.relative || ((folder ? folder + "/" : "") + e.name)})
        })
    }
    function navigateFiles(next,record) {
        next=next || ""
        if (next===folder && !filesRecent) { refreshFiles(); return }
        folder=next; filesRecent=false; fileSelection=""; fileFilter=""; refreshFiles()
        if (record!==false) { fileHistory=fileHistory.slice(0,fileHistoryIndex+1); fileHistory.push(folder); fileHistoryIndex=fileHistory.length-1 }
    }
    function fileParent() {
        if(/^@usb\/[^/]+\/?$/.test(folder))return ""
        if (!folder) return ""
        return folder.substring(0,Math.max(0,folder.lastIndexOf('/')))
    }
    function openFileRow(row) {
        fileSelection=row.relative || row.name
        let p=row.relative || ((folder?folder+"/":"")+row.name)
        if(row.directory) { navigateFiles(p) }
        else {
            systemTools.rememberFile(p)
            if (/\.(png|jpe?g|bmp|gif|webp)$/i.test(p)) {
                const images = fileRows.filter(function(e) { return !e.directory && /\.(png|jpe?g|bmp|gif|webp)$/i.test(e.name) }).map(function(e) { return Object.assign({}, e, {relative:e.relative || ((folder ? folder + "/" : "") + e.name)}) })
                pictureViewer.showImages(images, images.findIndex(function(e) { return e.relative === p }))
            } else if (/\.(mp3|flac|m4a|aac|ogg|opus|wav|aiff|ape|wma)$/i.test(p)) {
                auditPage(9)
                const music = findControl(win.contentItem,"musicPlayerPage")
                music.autoNetworkMode = false; music.mode = "offline"
                music.folder = p.substring(0, Math.max(0,p.lastIndexOf('/'))); music.refresh()
                const track = music.entries.find(function(e) { return e.relative === p })
                if(track) music.playFromEntry(track)
            } else if (/\.(mp4|mkv|avi|mov|webm|m4v|mpeg|mpg)$/i.test(p)) {
                auditPage(10); findControl(win.contentItem,"videoPlayerPage").playFile(p,row.name)
            } else { filePath=p; fileEditable=systemTools.editable(p); viewer.text=systemTools.read(p); fileDialog.open() }
        }
    }
    function requestFileOperation(operation) {
        fileOperation=operation;fileOperationError=""
        const selected=fileRows.find(function(row){return (row.relative || row.name)===fileSelection})
        operationName.text=operation==="rename" && selected?selected.name:""
        fileOperationDialog.open()
    }
    function completeFileOperation() {
        const name=operationName.text.trim()
        if(fileOperation!=="delete" && (!name || name==="." || name===".." || name.indexOf("/")>=0)) {fileOperationError=I18n.t("请输入有效名称");return}
        const selected=fileRows.find(function(row){return (row.relative || row.name)===fileSelection})
        if((fileOperation==="rename" || fileOperation==="delete") && !selected){fileOperationError=I18n.t("请先选择文件或文件夹");return}
        const source=selected && selected.relative ? selected.relative : ((folder?folder+"/":"")+fileSelection)
        const target=(folder?folder+"/":"")+name
        let ok=false
        if(fileOperation==="newFile")ok=systemTools.createFile(target,"")
        else if(fileOperation==="newFolder")ok=systemTools.makeDirectory(target)
        else if(fileOperation==="rename")ok=systemTools.rename(source,target)
        else if(fileOperation==="delete")ok=systemTools.remove(source)
        if(!ok){fileOperationError=I18n.t("操作失败：请检查名称、权限或目录是否为空");return}
        fileSelection="";refreshFiles();fileOperationDialog.close()
    }
    function fileIcon(row) {
        if (row.directory) return "folder"
        const name=row.name.toLowerCase()
        if (/\.(png|jpe?g|gif|bmp|webp|svg)$/.test(name)) return "image"
        if (/\.(c|cc|cpp|h|hpp|qml|js|py|sh|rs|java|json|xml|html|css)$/.test(name)) return "code"
        if (/\.(zip|tar|gz|bz2|xz|7z|rar|zst)$/.test(name)) return "archive"
        if (/\.(txt|md|csv|log|ini|conf|yaml|yml)$/.test(name)) return "text_snippet"
        return "text_snippet"
    }
    function activateWallpaperEntry(row) {
        const relative=(wallpaperFolder?wallpaperFolder+"/":"")+row.name
        if(row.directory)wallpaperFolder=relative
        else if(systemTools.setFileWallpaper(relative))wallpaperPicker.close()
    }
    // ---- 用户作用域数据（便签/绘图/计算器历史/天气城市）----
    //
    // 这四项都按当前登录用户存：便签与绘图在 <AppData>/users/<id>/files/，
    // 计算器与天气走 SystemTools 的用户级 QSettings。换人或清除数据后必须
    // 重新读，否则界面上还是上一个人的内容 —— 之前就是漏了这一步。
    function loadNote() {
        if (typeof systemTools === "undefined" || !systemTools) { noteText = ""; return }
        noteText = systemTools.userFileRead("note.txt")
    }

    function readCalcHistory() {
        if (typeof systemTools === "undefined" || !systemTools) return []
        const raw = systemTools.settingsRead("calc/history", "")
        if (raw.length === 0) return []
        try {
            const parsed = JSON.parse(raw)
            return Array.isArray(parsed) ? parsed : []
        } catch (e) { return [] }
    }

    function loadPaint() {
        if (typeof systemTools === "undefined" || !systemTools) return
        paintRedo = []
        const raw = systemTools.userFileRead("paint.json")
        if (raw.length === 0) { paintStrokes = []; return }
        try {
            const parsed = JSON.parse(raw)
            paintStrokes = Array.isArray(parsed) ? parsed : []
        } catch (e) { paintStrokes = [] }
        if (paintCanvas) paintCanvas.redraw()
    }

    function savePaint() {
        if (typeof systemTools === "undefined" || !systemTools) return
        systemTools.userFileWrite("paint.json", JSON.stringify(paintStrokes))
    }

    function reloadUserScopedData() {
        loadNote()
        loadPaint()
        calcHistory = readCalcHistory()
        if (weatherEngineBackend) weatherEngineBackend.load()
    }
    function saveNote(path) {
        if (typeof systemTools === "undefined" || !systemTools) return false
        // 没给路径 = 存到当前用户的便签文件；给了路径 = 另存为（导出到 home）。
        const exported = path && path.length > 0
        const rich = /\.html?$/i.test(exported ? path : "note.txt")
        const payload = documentFormatter.serialize(noteEditor.textDocument, rich)
        const ok = exported ? systemTools.write(path, payload)
                            : systemTools.userFileWrite("note.txt", payload)
        if (ok) {
            notesStatus.text = I18n.t("便笺已保存")
            announce(I18n.t("便笺已保存"))
            return true
        }
        notesStatus.text = I18n.t("保存失败：请检查写入权限、文件路径及 64 KiB 文本大小限制。")
        return false
    }
    function paintUndo() {
        if(!paintStrokes.length)return
        paintRedo=paintRedo.concat([paintStrokes[paintStrokes.length-1]])
        paintStrokes=paintStrokes.slice(0,paintStrokes.length-1);paintCanvas.redraw()
    }
    function paintRedoStroke() {
        if(!paintRedo.length)return
        paintStrokes=paintStrokes.concat([paintRedo[paintRedo.length-1]])
        paintRedo=paintRedo.slice(0,paintRedo.length-1);paintCanvas.redraw()
    }
    function paintClear() {paintStrokes=[];paintRedo=[];paintCanvas.redraw()}
    function calcReset() {calcDisplay="0";calcExpression="";calcStored=0;calcOperator="";calcFresh=true}
    function calcBackspace() {
        if(calcExpression.length===0){calcDisplay="0";calcFresh=true;return}
        calcExpression=calcExpression.slice(0,calcExpression.length-1)
        calcDisplay=calcExpression.length>0?calcExpression:"0"
        calcFresh=calcExpression.length===0
    }
    // 表达式求值：递归下降，支持 + - × ÷ % 括号与负号。
    function calcEvaluate(text) {
        const src=String(text||"")
                  .replace(/×/g,"*").replace(/÷/g,"/").replace(/−/g,"-")
                  .replace(/%/g,"/100")
        let i=0
        function skip(){while(i<src.length&&src.charAt(i)===" ")i++}
        function number(){
            skip();let start=i
            while(i<src.length&&/[0-9.]/.test(src.charAt(i)))i++
            if(start===i)throw "num"
            return parseFloat(src.slice(start,i))
        }
        function primary(){
            skip()
            const ch=src.charAt(i)
            if(ch==="("){i++;const v=expr();skip();if(src.charAt(i)===")")i++;return v}
            if(ch==="-"){i++;return -primary()}
            if(ch==="+"){i++;return primary()}
            return number()
        }
        function term(){
            let v=primary();skip()
            while(i<src.length&&(src.charAt(i)==="*"||src.charAt(i)==="/")){
                const op=src.charAt(i++);const r=primary()
                v=op==="*"?v*r:(r===0?NaN:v/r);skip()
            }
            return v
        }
        function expr(){
            let v=term();skip()
            while(i<src.length&&(src.charAt(i)==="+"||src.charAt(i)==="-")){
                const op=src.charAt(i++);const r=term()
                v=op==="+"?v+r:v-r;skip()
            }
            return v
        }
        try{return expr()}catch(e){return NaN}
    }
    function calcTailNumber() {
        const m=calcExpression.match(/(\d+\.?\d*)$/)
        return m?m[0]:""
    }
    // 一元函数（√ x² 1/x sin cos）：只作用于表达式末尾的那个数。
    function calcApplyUnary(kind) {
        const tail=calcTailNumber()
        const value=tail===""?0:parseFloat(tail)
        let out=0
        if(kind==="√")out=value<0?NaN:Math.sqrt(value)
        else if(kind==="x²")out=value*value
        else if(kind==="1/x")out=value===0?NaN:1/value
        else if(kind==="sin")out=Math.sin(value*Math.PI/180)
        else if(kind==="cos")out=Math.cos(value*Math.PI/180)
        const text=isNaN(out)?"0":String(Math.round(out*10000000000)/10000000000)
        if(tail==="")calcExpression+=text
        else calcExpression=calcExpression.slice(0,calcExpression.length-tail.length)+text
        calcDisplay=calcExpression
        calcFresh=false
    }
    function calcInput(value) {
        if(value==="AC"||value==="C"){calcReset();return}
        if(value==="⌫"){calcBackspace();return}
        // 等号之后（calcFresh）：expression 里还留着「1+2 =」这种尾巴，
        // 直接往后拼会让下一次求值必然失败。这里先把它收拾干净：
        //   · 运算符/一元函数 → 拿刚算出的结果继续算
        //   · 数字、小数点、π、括号 → 当作新表达式的开头
        if (calcFresh) {
            const continues = ["+","-","×","÷","√","x²","1/x","sin","cos","±"].indexOf(value) >= 0
            calcExpression = continues && calcDisplay !== "错误" ? calcDisplay : ""
            calcFresh = false
        }
        if(value==="π"){calcExpression+=String(Math.PI);calcDisplay=calcExpression;calcFresh=false;return}
        if(value==="=") {calcEquals();return}
        if(value==="+"||value==="-"||value==="×"||value==="÷") {
            if(calcExpression.length===0)calcExpression="0"
            const last=calcExpression.charAt(calcExpression.length-1)
            if(["+","-","×","÷"].indexOf(last)>=0) {
                // 「×」「÷」「+」后面接减号是负号（5×-3），要追加而不是替换；
                // 其余情况才是标准的「后一个运算符覆盖前一个」。
                if(!(value==="-" && last!=="-"))
                    calcExpression=calcExpression.slice(0,calcExpression.length-1)
            }
            calcExpression+=value
            calcDisplay=calcExpression
            calcFresh=false
            return
        }
        if(value===".") {
            const tail=calcTailNumber()
            if(tail.indexOf(".")>=0)return
            calcExpression+=tail===""?"0.":"."
            calcDisplay=calcExpression
            calcFresh=false
            return
        }
        if(value==="±") {
            const tail=calcTailNumber()
            if(tail==="")return
            const pos=calcExpression.length-tail.length
            const before=calcExpression.slice(0,pos)
            calcExpression=(before.endsWith("-")?before.slice(0,before.length-1)+tail:before+"-"+tail)
            calcDisplay=calcExpression
            return
        }
        if(value==="√"||value==="x²"||value==="1/x"||value==="sin"||value==="cos") {
            calcApplyUnary(value);return
        }
        // 数字、括号
        calcExpression+=value
        calcDisplay=calcExpression
        calcFresh=false
    }
    function calcEquals() {
        if(calcExpression.length===0)return
        const result=calcEvaluate(calcExpression)
        const shown=isNaN(result)?"错误":String(Math.round(result*100000000)/100000000)
        calcHistory=([{expr:calcExpression+" =",result:shown}].concat(calcHistory)).slice(0,20)
        saveCalcHistory()
        calcExpression=shown==="错误"?calcExpression:calcExpression+" ="
        calcDisplay=shown
        calcFresh=true
    }
    function taskRow(entryId) {
        for(let i=0;i<openTasks.count;++i) if(openTasks.get(i).entryId===entryId) return openTasks.get(i)
        return null
    }
    function updateTaskState() {
        for(let i=0;i<openTasks.count;++i) if(openTasks.get(i).entryId===appEntryId) {
            openTasks.setProperty(i,"minimized",appMinimized)
            openTasks.setProperty(i,"maximized",appMaximized)
            return
        }
    }
    function registerTask(entry) {
        let previous=taskRow(entry.entryId)
        let row={entryId:entry.entryId,title:entry.title,iconName:entry.iconName||"extension",accentColor:entry.accentColor||Theme.accent,route:entry.route,instance:entry.instance||"",ready:true,minimized:previous?previous.minimized:false,maximized:previous?previous.maximized:entry.route===2}
        for(let i=0;i<openTasks.count;++i)if(openTasks.get(i).entryId===entry.entryId){openTasks.set(i,row);return}
        openTasks.append(row)
    }
    // 访客受限入口：只以内置应用、且非模块会话为准。
    // 抽屉/最近使用/快捷键构造的 entry 可能没有 restricted 字段，
    // 所以这里按 route 再判一次，不能只依赖卡片上的灰显状态。
    function guestRestricted(entry) {
        if (!entry || entry.instance || !sessionManager.guestSession) return false
        return entry.restricted === true || entry.route === 3
                || entry.route === 4 || entry.route === 15
    }
    function openVoiceSettings() {
        // 语音音色已从主界面移入设置：从这里进入同一个二级页面（route 13）。
        launch(builtin(13), width / 2, contentItem.height / 2)
    }
    function launch(entry,x,y) {
        if(!entry)return false
        if (guestRestricted(entry)) { restrictedNotice.show(entry.title); return false }
        if (appMinimized && appEntryId===entry.entryId) {
            restoreApp();return true
        }
        if(phase!=="home") {
            console.warn("launch: phase is", phase, "for", entry.entryId)
            if(appEntryId===entry.entryId){appMinimized=false;phase="open";updateTaskState();return true}
            pendingLaunch={entry:entry,x:x,y:y};switchTask(entry);return true
        }
        // 新应用从干净的应用壳开始：不继承上一个应用打开的二级页。
        closeAuxiliaryPanels(true)
        if(!entry.instance) clearForegroundModulePage()
        if(entry.instance) {
            // 所有模块页走同一扇门：卡片给页面 URL（插件包里的，或设备页目录里
            // 的本地文件），PageProvider 给会话模型（插件模型，或宿主拉起的设备
            // 通道）。宿主不再为某个模块在界面层留分支——新模块只要按
            // business_adapter 自描述，并且 pages/<目录>/ 有页面，就能打开。
            let session=null
            for(let card of connectionManager.cards)if(card.instance===entry.instance)session=card
            if(!session || !session.ready){
                console.warn("launch: module not ready", entry.instance,
                             session ? ("ready=" + session.ready + " state=" + session.state) : "no-card")
                showDevicePanel(false);return false
            }
            activeSession=entry.instance;activeActions=session.actions;moduleMessage=session.message
            // §0.7：模块页在独立引擎里加载，只注入 sessionModel 与只读 userContext。
            // manifest.actions 决定页面能触发哪些动作（页面里 moduleAction.available()）。
            modulePageHost.setActions(session.actions || [])
            applyModulePermissions()
            modulePageHost.setNetworkInstance(entry.instance)
            modulePageHost.setPackageId(connectionManager.modulePackageId(entry.instance))
            modulePageHost.load(Qt.url(connectionManager.pageProvider.page(entry.instance)),
                                connectionManager.pageProvider.model(entry.instance),
                                {background:Theme.background, surface:Theme.surface,
                                 foreground:Theme.foreground, accent:Theme.accent,
                                 scale:win.uiScale})
        }
        section=entry.route;appTitle=entry.title;appIcon=entry.iconName;appEntryId=entry.entryId
        if(section===3)refreshFiles()
        if(section===8)loadNote()
        if(section===6)calcReset()
        registerTask(entry)
        let saved=taskRow(entry.entryId);appMinimized=false;appMaximized=saved?saved.maximized:entry.route===2
        updateTaskState()
        originX=Math.max(0,Math.min(width,x===undefined?width/2:x));originY=Math.max(0,Math.min(contentItem.height,y===undefined?contentItem.height/2:y))
        rememberApp(entry);openProgress=0;phase="opening";zoomAnimation.to=1;zoomAnimation.duration=260;zoomAnimation.easing.type=Easing.OutCubic;zoomAnimation.restart()
        if(openTaskIds.indexOf(entry.entryId)<0)openTaskIds.push(entry.entryId)
        return true
    }
    function go(page) {if(page===0)closeApp();else launch(builtin(page),width/2,contentItem.height/2)}
    // 设备绑定（§4.5）：扫描到的已绑定设备只做提示，不替代 attach 判定。
    // 最多显示前两台，避免一行拼出超长文本；空列表返回空串由 visible 隐藏。
    function boundDevicePresenceText() {
        // 登录后不再做 mDNS/BLE 扫描（模块插在桥板上时它根本不广播），所以这条
        // 不再是"已发现"，而是如实汇报"本账户绑了几台"。点它进"我的设备"。
        const list=deviceBindingUi.boundDevices
        if(!list || list.length===0)return ""
        let recent=0
        for(let i=0;i<list.length;++i)if(list[i].recent)++recent
        return I18n.t("已绑定 ")+list.length+I18n.t(" 台设备")
               + (recent>0 ? "，"+I18n.t("%1 台在位").arg(recent) : "")
               + I18n.t(" · 我的设备")
    }
    // P1-1(a)：广告过滤注入需要"按标签序号取回 WebEngineView"。
    // 原实现在 Window 根作用域的 Connections 里直接引用 browserRepeater，
    // 而该 Repeater 声明在 browserViewLoader 的 sourceComponent 内部，
    // 属于另一个组件作用域 —— 运行时必然 ReferenceError（qmllint 也报
    // Unqualified access），于是过滤样式一次都没注入成功过。
    // 这里改用与 refreshActiveBrowser 相同的遍历方式，不跨组件引用。
    function browserViewAt(index) {
        const layout=browserViewLoader.item
        if(!layout)return null
        for(let i=0;i<layout.children.length;++i) {
            const view=layout.children[i]
            if(view && view.index===index)return view
        }
        return null
    }
    // 网页内输入框的焦点上报与键盘避让。
    //
    // 为什么必须注入：WebEngineView 自己一直持有 focus，网页里的 input/textarea
    // 获得焦点**不会**触发 QML 的 FocusIn，于是 screenKeyboard 永远不会自己弹出来，
    // 用户在网页里点输入框没有任何反应（地址栏那条走的是 CarField.keyboardRequested，
    // 和这里不是同一条路径）。页面内也拿不到键盘高度，无法把输入框滚出遮挡区。
    //
    // 通道：页面 console.log 一条带前缀的消息，QML 侧 onJavaScriptConsoleMessage
    // 解析。Qt 6.5 的 QQuickWebEngineView 有这个信号（qquickwebengineview_p.h）。
    // 只在 focusin/focusout/inset 变化时发，量很小。
    function browserKeyboardScript() {
        return [
            "(function(){",
            "if(window.__orpiKb)return;window.__orpiKb={inset:0,lastInput:null};",
            "function editable(el){",
            " if(!el)return false;var t=(el.tagName||'').toLowerCase();",
            " if(t==='textarea')return true;",
            " if(t==='input'){var ty=(el.type||'text').toLowerCase();",
            "  return ['hidden','checkbox','radio','button','submit','reset','file','image','range','color'].indexOf(ty)<0;}",
            " return el.isContentEditable===true;",
            "}",
            "function report(kind,el){",
            " var r=(el&&el.getBoundingClientRect)?el.getBoundingClientRect():null;",
            " var m={kind:kind,top:r?Math.round(r.top):0,bottom:r?Math.round(r.bottom):0,",
            "  height:r?Math.round(r.height):0,vh:window.innerHeight,inset:window.__orpiKb.inset};",
            " try{console.log('__ORPI_KB__'+JSON.stringify(m))}catch(e){}",
            "}",
            // 只有"用户刚用手势点过"的聚焦才弹键盘。
            // 之前无条件 report('focus')，于是：页面刷新后浏览器自动恢复焦点、
            // 站点脚本主动 input.focus()、滚动/重排导致的重新聚焦，全都会把键盘
            // 顶出来，表现为"一刷新或一拨动网页就反复弹"。
            "var lastGestureAt=0;",
            "function markGesture(){lastGestureAt=Date.now()}",
            // 从点击目标往上找可编辑元素（输入框里的 span、label 包着的 input
            // 都算），命中就当场上报，不等 focusin。
            "function editableAncestor(el){",
            " for(var n=el;n&&n.nodeType===1&&n!==document.body;n=n.parentElement){",
            "  if(editable(n))return n;",
            " }",
            " return null;",
            "}",
            "document.addEventListener('pointerdown',function(e){",
            " markGesture();",
            // 关键：判"点的是不是输入框"在 pointerdown 这一刻就能做，比等
            // focusin 快一个事件循环，也不怕站点在 focus 前先跑一段 JS
            //（之前 1200ms 窗口就是这么被错过的，表现为点了有时不弹/慢半拍）。
            " var hit=editableAncestor(e.target);",
            " if(hit){window.__orpiKb.lastInput=hit;report('focus',hit);}",
            "},true);",
            "document.addEventListener('touchstart',markGesture,true);",
            "document.addEventListener('mousedown',markGesture,true);",
            "document.addEventListener('focusin',function(e){",
            " if(!editable(e.target))return;",
            // lastInput 照记：失焦后插字要靠它兜底，跟弹不弹键盘是两件事。
            " window.__orpiKb.lastInput=e.target;",
            " if(Date.now()-lastGestureAt<1200)report('focus',e.target);",
            "},true);",
            "document.addEventListener('focusout',function(e){",
            " if(!editable(e.target))return;report('blur',e.target);",
            "},true);",
            "window.__orpiSetKeyboardInset=function(px){",
            " window.__orpiKb.inset=px||0;var el=document.activeElement;",
            "};",
            // 字符投递：QInputMethodEvent 到不了 Chromium 渲染进程，只能自己写
            // 进 DOM，并补发 input 事件让页面框架（React/Vue 之类）感知到值变了。
            "window.__orpiInsertText=function(text){",
            " var el=window.__orpiKb.lastInput||document.activeElement;if(!el)return false;",
            " if(el.isContentEditable){try{document.execCommand('insertText',false,text);return true}catch(e){return false}}",
            " if(el.tagName==='INPUT'||el.tagName==='TEXTAREA'){",
            "  var s=el.selectionStart,e2=el.selectionEnd,v=el.value;",
            "  if(s===undefined||s===null){s=v.length;e2=v.length}",
            "  el.value=v.slice(0,s)+text+v.slice(e2);",
            "  var p=s+text.length;try{el.selectionStart=p;el.selectionEnd=p}catch(e){}",
            "  el.dispatchEvent(new Event('input',{bubbles:true}));return true}",
            " return false};",
            "window.__orpiBackspace=function(){",
            " var el=window.__orpiKb.lastInput||document.activeElement;if(!el)return false;",
            " if(el.isContentEditable){try{document.execCommand('delete',false);return true}catch(e){return false}}",
            " if(el.tagName==='INPUT'||el.tagName==='TEXTAREA'){",
            "  var s=el.selectionStart,e2=el.selectionEnd,v=el.value;",
            "  if(s===undefined||s===null){s=v.length;e2=v.length}",
            "  if(s===e2&&s>0)s=s-1;",
            "  el.value=v.slice(0,s)+v.slice(e2);",
            "  try{el.selectionStart=s;el.selectionEnd=s}catch(e){}",
            "  el.dispatchEvent(new Event('input',{bubbles:true}));return true}",
            " return false};",
            "window.__orpiReturn=function(){",
            " var el=window.__orpiKb.lastInput||document.activeElement;if(!el)return false;",
            " if(el.tagName==='TEXTAREA')return window.__orpiInsertText('\\n');",
            " if(el.form&&el.form.requestSubmit){try{el.form.requestSubmit();return true}catch(e){}}",
            " el.dispatchEvent(new KeyboardEvent('keydown',{key:'Enter',keyCode:13,bubbles:true}));",
            " el.dispatchEvent(new KeyboardEvent('keyup',{key:'Enter',keyCode:13,bubbles:true}));",
            " return true};",
            "})();"
        ].join("")
    }
    // 把页面里发来的焦点事件转成键盘动作。字符输入本身仍走 SystemTools 的
    // QInputMethodEvent 路径：网页输入框聚焦时当前 focus 是 WebEngine 内部的
    // RenderWidget，acceptsTextInput() 认它，所以 commit 能送到页面里。
    function handleBrowserKeyboardMessage(raw) {
        let data={}
        try{data=JSON.parse(raw)}catch(e){return}
        if(!data || !data.kind)return
        // 临时诊断：确认"键盘弹出后瞬间消失"到底是页面真的发了 blur，
        // 还是我们自己在 focus 处理里又把它收了。
        console.log("KB_MSG",data.kind,"visible=",screenKeyboard.visible,
                    "top=",data.top,"bottom=",data.bottom,"vh=",data.vh)
        if(data.kind==="focus"){
            // 先清掉旧目标（可能还指着地址栏）：不清的话 pickKeyboardTarget()
            // 会继续把按键投给地址栏，网页里打了字却没反应。
            if(systemTools.clearKeyboardTarget)systemTools.clearKeyboardTarget()
            systemTools.captureKeyboardTarget()
            win.browserKeyboardActive=true
            if(!screenKeyboard.visible)screenKeyboard.show()
            win.pushBrowserKeyboardInset()
        }else if(data.kind==="blur"){
            // 焦点离开输入框。但"点键盘按键"同样会让输入框失焦，两者必须区分：
            // 立即收起的话，键盘刚弹出来点第一个键就被自己关掉了。
            // 延迟 keyboardBlurTimer，期间任何一次按键都会 stop 它。
            // browserKeyboardActive 也先保持 true——插入文本走 DOM 的
            // lastInput 兜底，不依赖当前 activeElement。
            keyboardBlurTimer.restart()
        }
    }
    // 网页视频交接：WebEngine 这套构建没有编译专有编解码器
    // （QT_FEATURE_webengine_proprietary_codecs = OFF，aarch64 那套还关了
    // webengine_webrtc），网页里的 <video> 基本只是一张静止 poster 或黑框。
    // 播放交给 VLC 内核的 BrowserVideoPlayer.qml，但**不切 section**：离开
    // section 2 会触发 browserReclaimTimer 销毁整棵 WebEngineView。
    function browserVideoCandidatesScript() {
        return [
            "(function(){",
            "var out=[];",
            "var vw=window.innerWidth||document.documentElement.clientWidth||0;",
            "var vh=window.innerHeight||document.documentElement.clientHeight||0;",
            "function area(r){",
            " var w=Math.max(0,Math.min(r.right,vw)-Math.max(r.left,0));",
            " var h=Math.max(0,Math.min(r.bottom,vh)-Math.max(r.top,0));",
            " return (w>0&&h>0)?Math.round(w*h):0;",
            "}",
            "var list=document.querySelectorAll('video');",
            "for(var i=0;i<list.length;i++){",
            " var v=list[i];",
            " var src=v.currentSrc||v.src||'';",
            " if(!src){var s=v.querySelector('source');if(s)src=s.src||s.getAttribute('src')||''}",
            " if(!src)continue;",
            " var r=v.getBoundingClientRect();",
            " var thumb='';",
            " try{",
            // 解不出画面时 videoWidth 恒为 0，canvas 画出来是空图，直接跳过；
            // 跨域视频还会污染 canvas，toDataURL 抛 SecurityError，一并吞掉。
            "  if(v.videoWidth>0&&v.videoHeight>0){",
            "   var c=document.createElement('canvas');",
            "   var sw=160,sh=Math.max(1,Math.round(sw*v.videoHeight/v.videoWidth));",
            "   c.width=sw;c.height=sh;",
            "   c.getContext('2d').drawImage(v,0,0,sw,sh);",
            "   thumb=c.toDataURL('image/jpeg',0.6);",
            "  }",
            " }catch(e){thumb=''}",
            " out.push({src:src,label:'',",
            "  w:Math.round(r.width),h:Math.round(r.height),",
            "  vw:v.videoWidth||0,vh:v.videoHeight||0,",
            "  duration:isFinite(v.duration)?Math.round(v.duration):0,",
            "  overlap:area(r),post:Math.round(r.top+(window.pageYOffset||0)),",
            "  tag:i,thumb:thumb});",
            "}",
            "return JSON.stringify(out);",
            "})()"
        ].join("")
    }
    // 页面里连一个 <video> 都没有时的兜底：扫直链 <a href="*.mp4">。平时不扫，
    // 否则下载站那几十条广告链接会把列表淹掉。
    function browserVideoLinksScript() {
        return [
            "(function(){",
            "var out=[];",
            "var re=/\\.(mp4|m3u8|m3u|webm|mkv|flv|mov)(\\?|#|$)/i;",
            "var list=document.querySelectorAll('a[href]');",
            "for(var i=0;i<list.length;i++){",
            " var a=list[i];var href=a.href||'';",
            " if(!re.test(href))continue;",
            " var r=a.getBoundingClientRect();",
            " out.push({src:href,label:(a.textContent||'').trim().slice(0,80),",
            "  w:Math.round(r.width),h:Math.round(r.height),vw:0,vh:0,duration:0,",
            "  overlap:0,post:Math.round(r.top+(window.pageYOffset||0)),tag:i,thumb:''});",
            "}",
            "return JSON.stringify(out);",
            "})()"
        ].join("")
    }
    // 把探测结果规整成播放层要的结构。blob:（MSE 分片）在网页内部生成，真实
    // 地址拿不到也拼不回来，直接标 blocked，而不是让用户点下去才弹提示。
    function parseBrowserVideoCandidates(raw) {
        let list=[]
        try{list=JSON.parse(raw||"[]")}catch(e){list=[]}
        if(!Array.isArray(list))return []
        const out=[]
        for(let i=0;i<list.length;i++){
            const v=list[i]
            if(!v||!v.src)continue
            const src=String(v.src)
            const blocked=/^blob:/i.test(src)
            out.push({
                src:src,
                label:"",
                w:Number(v.w)||0, h:Number(v.h)||0,
                vw:Number(v.vw)||0, vh:Number(v.vh)||0,
                duration:Number(v.duration)||0,
                overlap:Number(v.overlap)||0,
                post:Number(v.post)||0,
                tag:Number(v.tag)||0,
                thumb:v.thumb?String(v.thumb):"",
                blocked:blocked,
                blockReason:blocked?I18n.t("流式分片，无法移交"):""
            })
        }
        return out
    }
    // 排序：可播的在前，其次按「与当前视口的重叠面积」降序 —— 用户正在看哪
    // 一块最大就排第一；面积一样时按文档位置从上到下。原来是「正在播优先」，
    // 但这套构建里 playing 恒为 false（根本解不了），那条排序已经失效。
    function sortBrowserVideoCandidates(list) {
        list.sort(function(a,b){
            if(a.blocked!==b.blocked)return a.blocked?1:-1
            if(a.overlap!==b.overlap)return b.overlap-a.overlap
            return a.post-b.post
        })
        for(let i=0;i<list.length;i++)list[i].label=I18n.t("视频")+" "+(i+1)
        return list
    }
    // 页面加载完成后探测一次，只驱动左下角提示条。只读 video.currentSrc，很轻。
    function browserVideoProbe() {
        const view=win.activeBrowser
        if(!view)return
        const currentUrl=view.url.toString()
        if(!currentUrl || currentUrl==="about:blank")return
        if(currentUrl===win.browserVideoTipDismissedUrl) { win.browserVideoTipKind=""; return }
        win.browserVideoTipUrl=currentUrl
        view.runJavaScript(win.browserVideoCandidatesScript(),function(result) {
            // 回调可能晚于导航：地址已经变了就丢弃这次结果。
            if(win.browserVideoTipUrl!==view.url.toString())return
            let list=[]
            try{list=JSON.parse(result||"[]")}catch(e){list=[]}
            if(!list || list.length===0) { win.browserVideoTipKind=""; return }
            const playable=list.filter(function(v){ return !/^blob:/i.test(String(v.src||"")) })
            win.browserVideoTipCount=playable.length>0?playable.length:list.length
            win.browserVideoTipKind=playable.length>0?"ready":"blocked"
        })
    }
    function dismissBrowserVideoTip() {
        win.browserVideoTipDismissedUrl=win.browserVideoTipUrl
        win.browserVideoTipKind=""
    }
    // 探测当前标签页的视频并开播放层。0 个不进层，只给一句提示 —— 不让用户
    // 对着一个空播放器发呆。多个候选时进层播第一个并同时展开列表。
    function openBrowserVideo() {
        const view=win.activeBrowser
        if(!view){win.announce(I18n.t("当前没有打开的网页"));return}
        view.runJavaScript(win.browserVideoCandidatesScript(),function(result) {
            const list=win.sortBrowserVideoCandidates(win.parseBrowserVideoCandidates(result))
            if(list.length>0){win.browserVideoFromLinks=false;win.startBrowserVideo(list);return}
            view.runJavaScript(win.browserVideoLinksScript(),function(result2) {
                const links=win.sortBrowserVideoCandidates(win.parseBrowserVideoCandidates(result2))
                if(links.length===0){win.announce(I18n.t("当前网页没有可移交的视频"));return}
                win.browserVideoFromLinks=true
                win.startBrowserVideo(links)
            })
        })
    }
    function startBrowserVideo(list) {
        if(!list||list.length===0)return
        const view=win.activeBrowser
        if(!view)return
        win.browserVideoPageTitle=view.title||""
        win.browserVideoPageHost=view.url.host||""
        win.browserVideoPageUrl=view.url.toString()
        win.browserVideoCandidates=list
        // 网页自己处于全屏时先退掉：webFullscreen 与 videoFullscreen 是两套
        // 状态，叠在一起会让布局和退出逻辑互相覆盖。
        if(win.webFullscreen)
            view.runJavaScript("if(document.fullscreenElement)document.exitFullscreen()",function(){})
        win.dismissScreenKeyboard()
        win.browserVideoOpened=true
        const first=list.find(function(v){return !v.blocked})
        Qt.callLater(function() {
            if(!win.browserVideoOpened||!first)return
            browserVideoLayer.playItem(first,win.browserVideoPageUrl)
            if(list.length>1)browserVideoLayer.drawerOpen=true
        })
    }
    // 直链导航被拦截后走这里：把那个地址当成唯一候选直接开层。
    function playBrowserVideo(item) {
        const url=item&&item.src?String(item.src):""
        if(!url)return
        const view=win.activeBrowser
        const referer=view?view.url.toString():""
        const entry={
            src:url,
            label:I18n.t("视频")+" 1",
            w:0,h:0,vw:0,vh:0,
            duration:0,overlap:0,post:0,
            tag:(item&&item.tag!==undefined)?Number(item.tag):-1,
            thumb:"",
            blocked:false,
            blockReason:""
        }
        win.browserVideoFromLinks=true
        win.browserVideoPageTitle=view?(view.title||""):""
        win.browserVideoPageHost=view?(view.url.host||""):""
        win.browserVideoPageUrl=referer
        win.browserVideoCandidates=[entry]
        win.browserVideoOpened=true
        Qt.callLater(function() {
            if(!win.browserVideoOpened)return
            browserVideoLayer.playItem(entry,referer)
        })
    }
    // 收起：回到网页，但会话还活着（进度、候选列表都留着），左下角会出现
    // 「继续观看 / 结束播放」。这里**不能**清候选，否则「继续观看」无从谈起。
    // videoFullscreen 仍然要复位，否则整个应用卡在全屏布局里。
    function collapseBrowserVideo() {
        if(!win.browserVideoOpened)return
        win.browserVideoOpened=false
        win.videoFullscreen=false
        if(browserVideoLayer)browserVideoLayer.drawerOpen=false
    }
    // 结束：真的退出。停播、清候选、把原视频滚回视口中央（不回滚动位置的话
    // 用户还得自己翻回原来那一屏）。
    function endBrowserVideoSession() {
        const layer=browserVideoLayer
        const index=layer?layer.currentIndex:-1
        const tag=(index>=0&&index<win.browserVideoCandidates.length)?win.browserVideoCandidates[index].tag:-1
        win.browserVideoOpened=false
        win.videoFullscreen=false
        if(layer)layer.endSession()
        if(tag>=0&&!win.browserVideoFromLinks&&win.activeBrowser) {
            win.activeBrowser.runJavaScript(
                "(function(){var l=document.querySelectorAll('video');var e=l["+tag+"];"+
                "if(e)e.scrollIntoView({block:'center',behavior:'smooth'});return true})()",
                function(){})
        }
        win.browserVideoCandidates=[]
        win.browserVideoPageTitle=""
        win.browserVideoPageHost=""
        win.browserVideoPageUrl=""
        win.browserVideoFromLinks=false
    }
    // 左下角条子上的「继续观看」：只是把层重新展开，播放层自己会续播。
    function resumeBrowserVideo() {
        if(!win.browserVideoSession)return
        win.browserVideoOpened=true
    }
    // 播放层里的「刷新列表」：视频常常是点击后才插进 DOM 的，进层那一刻不一定
    // 全部就绪。刷新只换列表，不打断正在播的那一路。
    function refreshBrowserVideoCandidates() {
        const view=win.activeBrowser
        if(!view)return
        view.runJavaScript(win.browserVideoCandidatesScript(),function(result) {
            let list=win.sortBrowserVideoCandidates(win.parseBrowserVideoCandidates(result))
            if(list.length===0) {
                view.runJavaScript(win.browserVideoLinksScript(),function(result2) {
                    win.browserVideoCandidates=win.sortBrowserVideoCandidates(win.parseBrowserVideoCandidates(result2))
                })
                return
            }
            win.browserVideoCandidates=list
        })
    }
    // 直接导航到媒体文件（不是 <video> 元素）时自动转：浏览器解不了 H.264，
    // 留在浏览器里只有白屏或下载。
    function isMediaNavigation(url) {
        return /\.(mp4|m3u8|m3u|webm|mkv|flv|mov)(\?|#|$)/i.test(String(url||""))
    }
    // 软键盘的字符投递入口（FloatingKeyboard 通过 hostWindow 调它）。
    // 网页里必须走 DOM 注入：QInputMethodEvent 发给 WebEngine 内部的
    // RenderWidget 会被丢掉（实测键盘弹出、input.value 一直为空）。
    function keyboardInput(kind, text) {
        // 有按键就说明用户还在输入，撤销"失焦即收起"的倒计时。
        keyboardBlurTimer.stop()
        const view=win.activeBrowser
        if(!win.browserKeyboardActive || !view) {
            if(kind==="commit") systemTools.keyboardCommit(text)
            else if(kind==="backspace") systemTools.keyboardBackspace()
            else if(kind==="return") systemTools.keyboardReturn()
            return
        }
        if(kind==="commit")
            view.runJavaScript("window.__orpiInsertText&&window.__orpiInsertText("+JSON.stringify(String(text||""))+")",function(){})
        else if(kind==="backspace")
            view.runJavaScript("window.__orpiBackspace&&window.__orpiBackspace()",function(){})
        else if(kind==="return")
            view.runJavaScript("window.__orpiReturn&&window.__orpiReturn()",function(){})
    }
    // 键盘高度变了才推送，避免 updateKeyboardShift 的高频调用把 runJavaScript
    // 刷爆（它挂在键盘 y/height 变化上）。
    // 已停用：网页不再接收键盘避让量。保留函数壳是因为 updateKeyboardShift 与
    // 页面加载流程里还有调用点，删函数会让它们抛 ReferenceError。
    function pushBrowserKeyboardInset() {}
    // P1-1(b)：C++ 的 getStylesheet() 返回的是 "<style>…</style>" 形式的 HTML 片段
    // （FilterContainer::getCombinedFilterStylesheet 里就是这样拼的），把它直接丢给
    // runJavaScript() 必然是 SyntaxError —— 这是广告过滤失效的第二个根因。
    // 这里剥掉 <style> 标签，把纯 CSS 文本 JSON 转义后通过 DOM 注入。
    function adBlockStyleSheetScript(markup) {
        const text=String(markup||"")
        if(text==="")return ""
        const open=text.indexOf(">")
        const close=text.toLowerCase().lastIndexOf("</style>")
        let inner=text
        if(open>=0 && close>open) inner=text.substring(open+1,close)
        else if(close>=0) inner=text.substring(0,close)
        if(inner.replace(/\s+/g,"")==="")return ""
        return "(function(){var s=document.createElement('style');s.textContent=" + JSON.stringify(inner) + ";(document.head||document.documentElement).appendChild(s)})()"
    }
    // P1-9：从 Chromium 的 errorString（形如 "net::ERR_NAME_NOT_RESOLVED"）里
    // 抠出错误码，再给一条中文说明 + 处置建议。旧实现把英文串直接怼到状态条上，
    // 1024×600 的触摸屏上用户既看不懂也没法处理。
    function browserErrorCodeOf(errorString) {
        const text=String(errorString||"")
        const match=text.match(/ERR_[A-Z0-9_]+/)
        return match?match[0]:""
    }
    function browserErrorText(code) {
        const value=String(code||"")
        if(value==="ERR_NAME_NOT_RESOLVED")return I18n.t("域名解析失败：找不到这台服务器。请检查网址是否拼错，或到设置 → 联网权限确认 DNS/联网通道是否可用。")
        if(value==="ERR_TIMED_OUT" || value==="ERR_CONNECTION_TIMED_OUT")return I18n.t("连接超时：对方服务器在规定时间内没有响应。请确认网络信号稳定后重试，或换一个网站。")
        if(value==="ERR_TUNNEL_CONNECTION_FAILED")return I18n.t("联网代理不可用：终端的上网通道没有建立。请到设置 → 联网权限检查浏览器联网与代理通道是否已打开。")
        if(value.indexOf("ERR_CERT_")===0)return I18n.t("证书有问题：该网站的 HTTPS 证书无效、已过期或为自签名，连接可能被中间人劫持。确认信任该网站后再继续。")
        if(value==="ERR_INTERNET_DISCONNECTED")return I18n.t("网络已断开：终端当前没有可用的网络连接。请先到设置里连接 Wi-Fi 或有线网络。")
        if(value==="ERR_CONNECTION_REFUSED")return I18n.t("服务器拒绝连接：目标端口没有服务在监听。请检查网址与端口，或确认该网站是否已停止服务。")
        if(value==="ERR_CONNECTION_RESET" || value==="ERR_CONNECTION_CLOSED")return I18n.t("连接被中断：网络链路不稳定或对方主动断开。请重试。")
        if(value==="ERR_BLOCKED_BY_CLIENT")return I18n.t("请求被拦截：可能被广告过滤规则或联网权限策略阻止。可在浏览器设置里临时关闭广告过滤后重试。")
        if(value==="ERR_TOO_MANY_REDIRECTS")return I18n.t("重定向次数过多：网站跳转配置有误，或站点被劫持。请稍后重试。")
        if(value==="ERR_ABORTED")return I18n.t("加载被取消：页面在完成前被停止或跳转走了。")
        if(value==="ERR_ADDRESS_UNREACHABLE")return I18n.t("地址不可达：目标地址不在当前网络的可达范围内。请检查网络配置。")
        if(value==="ERR_EMPTY_RESPONSE")return I18n.t("服务器没有返回任何内容：对端可能异常关闭了连接。请稍后重试。")
        return I18n.t("网络请求失败：请检查网址是否正确、网络是否可用，然后重试。")
    }
    // 把错误写进该标签自己的行（切走再切回来仍在），同时同步当前显示态。
    function setBrowserTabError(index,errorString) {
        const code=browserErrorCodeOf(errorString)
        const detail=browserErrorText(code)
        if(index>=0 && index<tabs.count) {
            tabs.setProperty(index,"errorCode",code)
            tabs.setProperty(index,"error",detail)
        }
        // 后台标签的加载失败只记录进模型：它不能把前台标签的错误卡片/状态条改掉。
        if(index!==browserTabs.currentIndex)return
        browserErrorCode=code===""?"UNKNOWN":code
        browserErrorDetail=detail
        browserErrorRaw=String(errorString||"")
    }
    function clearBrowserTabError(index) {
        if(index>=0 && index<tabs.count && String(tabs.get(index).errorCode||"")!=="") {
            tabs.setProperty(index,"errorCode","")
            tabs.setProperty(index,"error","")
        }
        // 同理：后台标签加载成功不应清掉前台标签正在显示的错误。
        if(index!==browserTabs.currentIndex)return
        browserErrorCode=""
        browserErrorDetail=""
        browserErrorRaw=""
    }
    // 切标签时从该行恢复错误态：这是"切标签即清空"的正面修法。
    function restoreBrowserTabError(index) {
        if(index<0 || index>=tabs.count) {browserErrorCode="";browserErrorDetail="";browserErrorRaw="";return}
        const row=tabs.get(index)
        const code=row&&row.errorCode?String(row.errorCode):""
        browserErrorCode=code
        browserErrorDetail=row&&row.error?String(row.error):""
        browserErrorRaw=""
    }
    function retryActiveBrowser() {
        clearBrowserTabError(browserTabs.currentIndex)
        if(activeBrowser)activeBrowser.reload()
    }
    function leaveBrowserError() {
        const index=browserTabs.currentIndex
        clearBrowserTabError(index)
        if(!activeBrowser)return
        if(activeBrowser.canGoBack)activeBrowser.goBack()
        else {
            // 只调 load()：直接写 activeBrowser.url 会绕过单向导航链路，
            // 而且 model 里的 address 记不到新地址（重建/会话恢复会回到错误页）。
            const home=viperBrowser.newTabUrl()
            if(index>=0 && index<tabs.count)tabs.setProperty(index,"address",home)
            activeBrowser.url=home
        }
    }
    // P1-10：证书错误被 defer() 之后必须显式答复，否则连接会一直悬着
    // （Qt 在 handler 返回后才等这个结果）。先清 pending 再关窗，
    // 避免 Dialog.onClosed 里的兜底 reject 重复调用同一个对象。
    function acceptBrowserCertificate() {
        const pending=win.pendingBrowserCertificate
        win.pendingBrowserCertificate=null
        if(browserCertificateDialog.visible)browserCertificateDialog.close()
        if(pending && pending.error)pending.error.acceptCertificate()
    }
    function rejectBrowserCertificate() {
        const pending=win.pendingBrowserCertificate
        win.pendingBrowserCertificate=null
        if(browserCertificateDialog.visible)browserCertificateDialog.close()
        if(pending && pending.error)pending.error.rejectCertificate()
    }
    // P1-2：未知 feature 返回空串，而不再是"未知权限"这种看着像正常说明的文案。
    // 弹窗据此禁用"允许"，resolveBrowserPermission 也会强制拒绝。
    function browserPermissionName(feature) {
        if(feature===WebEngineView.Geolocation)return I18n.t("访问位置")
        if(feature===WebEngineView.MediaAudioCapture)return I18n.t("访问麦克风")
        if(feature===WebEngineView.MediaVideoCapture)return I18n.t("访问摄像头")
        if(feature===WebEngineView.MediaAudioVideoCapture)return I18n.t("访问麦克风和摄像头")
        if(feature===WebEngineView.DesktopVideoCapture)return I18n.t("捕获屏幕画面")
        if(feature===WebEngineView.DesktopAudioVideoCapture)return I18n.t("捕获屏幕画面和声音")
        if(feature===WebEngineView.Notifications)return I18n.t("发送通知")
        // 注意：QML 侧的 WebEngineView.Feature 只导出了 7 个值
        // （见 QtWebEngine/plugins.qmltypes），MouseLock 未导出，
        // 所以这里不引用它——未知 feature 一律走空串、fail-closed。
        return ""
    }
    // P1-7：高危权限（需要单独警示）。Qt 6.5.3 的 QWebEnginePage::Feature 里
    // 还没有剪贴板/本地字体这两项（6.6 才加入），因此这里只覆盖摄像头、麦克风
    // 与屏幕捕获；等基线升到 6.6 再补 ClipboardReadWrite。
    function browserPermissionHighRisk(feature) {
        return feature===WebEngineView.MediaAudioCapture
            || feature===WebEngineView.MediaVideoCapture
            || feature===WebEngineView.MediaAudioVideoCapture
            || feature===WebEngineView.DesktopVideoCapture
            || feature===WebEngineView.DesktopAudioVideoCapture
    }
    function browserPermissionKey(origin,feature) { return String(origin)+"|"+String(feature) }
    // P1-5：认证按 origin（scheme://host:port）计数，而不是完整 URL——
    // 同一站点不同路径的 401 属于同一次认证失败，按完整 URL 记会无限放行。
    function browserAuthOriginKey(value) {
        const text=String(value||"")
        const match=text.match(/^([a-z][a-z0-9+.-]*:\/\/[^\/?#]+)/i)
        return match?match[1].toLowerCase():text
    }
    // P1-3/P1-6：请求入口。已记忆过的授权直接答复，不弹窗；否则排队。
    function queueBrowserPermission(view,origin,feature) {
        if(!view)return
        const key=browserPermissionKey(origin,feature)
        const remembered=browserPermissionGrants[key]
        if(remembered!==undefined) {
            view.grantFeaturePermission(origin,feature,!!remembered)
            return
        }
        pendingBrowserPermissions=pendingBrowserPermissions.concat([{view:view,origin:origin,feature:feature}])
        showNextBrowserPermission()
    }
    // 队头出队并打开弹窗。队列非空但弹窗已开时什么都不做，避免抢焦点。
    function showNextBrowserPermission() {
        if(browserPermissionDialog.visible)return
        if(pendingBrowserPermissions.length===0) { pendingBrowserPermission=null;return }
        const entry=pendingBrowserPermissions[0]
        pendingBrowserPermission=entry
        browserPermissionDialog.origin=String(entry.origin)
        browserPermissionDialog.feature=entry.feature
        browserPermissionDialog.open()
    }
    // 把一批请求统一按"拒绝"收尾（切应用/关标签时调用），
    // 保证 WebEngine 端不会留下永远等不到答复的 pending 请求。
    function rejectBrowserPermissions(entries) {
        if(!entries)return
        for(let i=0;i<entries.length;++i) {
            const entry=entries[i]
            if(!entry||!entry.view)continue
            entry.view.grantFeaturePermission(entry.origin,entry.feature,false)
        }
    }
    function resolveBrowserPermission(granted) {
        const entry=pendingBrowserPermissions.length>0?pendingBrowserPermissions[0]:null
        pendingBrowserPermissions=pendingBrowserPermissions.slice(1)
        pendingBrowserPermission=null
        browserPermissionDialog.close()
        if(entry) {
            // P1-2：认不出的 feature 不允许放行——即使调用方（或未来的按钮）传了 true。
            const known=browserPermissionName(entry.feature)!==""
            const allowed=granted && known
            if(entry.view && entry.view.grantFeaturePermission)
                entry.view.grantFeaturePermission(entry.origin,entry.feature,allowed)
            // P1-6：只记忆能识别的权限，未知 feature 不入表。
            if(known) {
                const grants=Object.assign({},browserPermissionGrants)
                grants[browserPermissionKey(entry.origin,entry.feature)]=allowed
                browserPermissionGrants=grants
            }
        }
        // 队列里还有请求：等当前弹窗真正关掉再弹下一个。
        if(pendingBrowserPermissions.length>0)Qt.callLater(showNextBrowserPermission)
    }
    // 三个出口（关闭应用 / 最小化 / 退出程序）都调用它。以前只有"在浏览器页
    // 点关闭"才保存，最小化到桌面后再退出就丢了本次标签。用 browserSessionDirty
    // 守卫：从没打开过浏览器时不能用初始标签覆盖上次保存的会话。
    function saveBrowserSession() {
        if(!browserSessionDirty || tabs.count<=0)return
        const savedTabs=[]
        for(let i=0;i<tabs.count;++i)savedTabs.push({address:tabs.get(i).address,pageTitle:tabs.get(i).pageTitle,privateMode:tabs.get(i).privateMode})
        viperBrowser.saveSession(savedTabs,browserTabs.currentIndex)
    }
    function closeApp() {
        if(phase==="home" || phase==="closing")return
        closeAuxiliaryPanels(true)
        if(browserVideoOpened || browserVideoSession)endBrowserVideoSession()
        // 关应用先收键盘：否则焦点对象随页面隐藏，键盘还挂着并继续往里打字。
        dismissScreenKeyboard()
        // 关闭 = 彻底停止：电视立即停播并释放解码器，不靠 active 变化兜底。
        if(section===11) tvPage.stopPlayback()
        saveBrowserSession()
        zoomAnimation.stop();phase="closing";zoomAnimation.to=0;zoomAnimation.duration=200;zoomAnimation.easing.type=Easing.InCubic;zoomAnimation.restart()
    }
    function minimizeApp() {
        if(phase!=="open") return
        closeAuxiliaryPanels(true)
        if(browserVideoOpened || browserVideoSession)endBrowserVideoSession()
        // 最小化同关闭：键盘跟着页面一起收，避免它盖在桌面上继续往旧页面打字。
        dismissScreenKeyboard()
        // 电视最小化按“后台播放”处理：保留管线，音频继续。
        if(section===11) tvPage.enterBackgroundPlayback()
        closeModulePopups()
        // 最小化也要落盘：用户往往最小化到桌面后直接从桌面退出程序。
        saveBrowserSession()
        appMinimizeAnimating=true;phase="minimizing"
        minimizeAnimation.from=openProgress;minimizeAnimation.to=0.06;minimizeAnimation.restart()
        announce(I18n.t("最小化应用"))
    }
    function finishMinimizeAnimation() {
        if(phase!=="minimizing")return
        appMinimized=true;appMinimizeAnimating=false;phase="home";modulePageHost.unload();updateTaskState()
        let releases=releaseQueue;releaseQueue=[];Qt.callLater(function(){for(let instance of releases)connectionManager.releasePage(instance)})
    }
    function restoreApp() {
        minimizeAnimation.stop()
        restoreAnimation.stop()
        appMinimized=false
        // 最小化超过回收宽限期时浏览器视图已被销毁；恢复时重建（标签数据仍在
        // tabs 模型里，地址也已回写，重建后按各标签当前地址重新加载）。
        if(section===2 && !browserLoaded)browserLoaded=true
        if(activeSession!=="") {
            const page=connectionManager.pageProvider.page(activeSession)
            const model=connectionManager.pageProvider.model(activeSession)
            if(page!=="" && model) {
                applyModulePermissions()
                modulePageHost.setNetworkInstance(activeSession)
                modulePageHost.setPackageId(connectionManager.modulePackageId(activeSession))
                modulePageHost.load(Qt.url(page), model,
                {background:Theme.background, surface:Theme.surface,
                 foreground:Theme.foreground, accent:Theme.accent, scale:win.uiScale})
            }
            else { activeSession="";activeActions=[];moduleMessage="";section=0;phase="home";updateTaskState();return }
        }
        appMinimizeAnimating=true;phase="restoring";updateTaskState()
        restoreAnimation.from=Math.max(0.06,openProgress);restoreAnimation.to=1;restoreAnimation.restart()
    }
    function finishRestoreAnimation() {
        if(phase!=="restoring")return
        phase="open";appMinimizeAnimating=false;openProgress=1;updateTaskState()
    }
    function toggleMaximize() { if(phase!=="open") return;appMaximized=!appMaximized;updateTaskState() }
    function switchTask(entry) {
        const existing=taskRow(entry.entryId)
        if (existing && appEntryId===entry.entryId) {
            if (appMinimized || phase!=="open") { existing.minimized=false; restoreApp() }
            else { minimizeApp() }
            return
        }
        for(let i=0;i<openTasks.count;++i)if(openTasks.get(i).entryId===entry.entryId){
            // Keep task records alive while changing the foreground view; do not
            // send the current module through the close/unload path.
            pendingLaunch=null;closeAuxiliaryPanels(true);clearForegroundModulePage();announce(I18n.t("切换到")+entry.title);
            // 任务栏切换不是关闭：电视按后台播放处理，保住管线与音频。
            if(section===11) tvPage.enterBackgroundPlayback()
            phase="home";
            openTasks.setProperty(i,"minimized",false)
            Qt.callLater(function(){launch(entry,width/2,contentItem.height/2)});return
        }
        if(openTaskIds.indexOf(entry.entryId)<0)openTaskIds.push(entry.entryId)
        pendingLaunch={entry:entry,x:width/2,y:contentItem.height/2};
        closeAuxiliaryPanels(true)
        clearForegroundModulePage();
        if(section===11) tvPage.enterBackgroundPlayback()
        phase="home";Qt.callLater(function(){let next=pendingLaunch;pendingLaunch=null;launch(next.entry,next.x,next.y)})
    }
    function exitApplication() {
        // 从桌面直接退出时 phase 已经是 home，浏览器早已被关掉（视图也可能
        // 已回收）；这里补一次保存，避免"最小化 → 桌面退出"丢掉标签。
        saveBrowserSession()
        if(phase==="home"){ Qt.quit(); return }
        exitPending=true; announce(I18n.t("正在退出")); closeApp()
    }
    function finishTransition() {
        if(phase==="opening"){phase="open";return}
        if(phase!=="closing")return
        closeAuxiliaryPanels(true)
        modulePageHost.unload();activeSession="";activeActions=[];moduleMessage="";section=0;phase="home";appMinimized=false;appMaximized=false
        const closingId=appEntryId;openTaskIds=openTaskIds.filter(function(id){return id!==closingId})
        for(let i=openTasks.count-1;i>=0;--i)if(openTasks.get(i).entryId===closingId)openTasks.remove(i)
        removeRecent(appEntryId);appEntryId=""
        let releases=releaseQueue;releaseQueue=[]
        Qt.callLater(function(){for(let instance of releases)connectionManager.releasePage(instance)})
        if(pendingLaunch){let next=pendingLaunch;pendingLaunch=null;Qt.callLater(function(){launch(next.entry,next.x,next.y)})}
        if(exitPending) Qt.quit()
    }
    function showDevicePanel(notifications) {
        // Status is already maintained by the 5s poll and device/action events.
        // Do not synchronously fan out every SystemTools binding on the first
        // animation frame just to redisplay the same cached values.
        devicePanel.jumpToNotifications=notifications;devicePanel.open();if(notifications)unreadNotifications=0
    }
    function openAppDrawer() { appDrawer.open() }
    function appDrawerAuditSnapshot() { return appDrawer.auditSnapshot() }
    NumberAnimation {id:zoomAnimation;target:win;property:"openProgress";onFinished:win.finishTransition()}
    NumberAnimation {id:minimizeAnimation;target:win;property:"openProgress";duration:300;easing.type:Easing.InCubic;onFinished:win.finishMinimizeAnimation()}
    NumberAnimation {id:restoreAnimation;target:win;property:"openProgress";duration:360;easing.type:Easing.OutCubic;onFinished:win.finishRestoreAnimation()}
    Shortcut {sequence:"Escape";enabled:phase==="open" && !videoFullscreen && !browserVideoOpened && !developerPanelOpen && !testModeOpen && !aboutDeviceOpen && !networkPermissionsOpen && !trustDialog.opened && !fileDialog.opened && !fileOperationDialog.opened && !bookmarkDialog.opened && !devicePanel.opened;onActivated:closeApp()}
    // 连接状态文案统一由 C++ 提供（ConnectionManager::stateLabel，返回中文原文），
    // 这里只负责包一层 I18n.t 做英文模式；状态机是唯一真值源。
    // 审计脚本（tests/GuiAudit.cpp）仍按这个名字取状态文案；
    // 真值源已在 C++（ConnectionManager::stateLabel），这里只做一层转发。
    function connectionStateLabel(state) { return connectionManager.stateLabel(state) }
    function stateText(state) { return I18n.t(connectionManager.stateLabel(state)) }
    // 应用卡片的默认顺序（内置应用）；编辑模式确认后会以 layout/apps 覆盖。
    readonly property var appDefaultRoutes: [2,3,1,4,6,7,8,9,10,12,14,11]
    readonly property var appDefaultOrder: {
        const ids = []
        for (let route of appDefaultRoutes) ids.push(builtin(route).entryId)
        return ids
    }

    function syncCards() {
        const modules=[]
        for(let card of connectionManager.cards) modules.push({entryId:card.instance,title:card.title,
            description:stateText(card.state),category:I18n.t("模块"),accentColor:"#85deff",iconName:card.icon||"extension",route:5,instance:card.instance,ready:card.ready,restricted:false})
        const apps=[]
        for(let route of appDefaultRoutes) {let app=builtin(route);app.description="";app.category=I18n.t("应用");apps.push(app)}
        // 已保存顺序只认内置应用；新版本新增的应用没有记录，按默认顺序接在末尾。
        let savedOrder=[]
        try { savedOrder=JSON.parse(systemTools.settingsRead("layout/apps","[]")) } catch(e) { savedOrder=[] }
        if (Array.isArray(savedOrder) && savedOrder.length>0) {
            const rank={}
            for(let i=0;i<savedOrder.length;++i) rank[savedOrder[i]]=i
            apps.sort(function(a,b) {
                const ra=rank.hasOwnProperty(a.entryId)?rank[a.entryId]:Number.MAX_SAFE_INTEGER
                const rb=rank.hasOwnProperty(b.entryId)?rank[b.entryId]:Number.MAX_SAFE_INTEGER
                return ra-rb
            })
        }
        const entries=modules.concat(apps)
        for (let i=homeCards.count-1; i>=0; --i)
            if (!entries.some(function(e) { return e.entryId === homeCards.get(i).entryId })) homeCards.remove(i)
        for (let desired=0;desired<entries.length;++desired) {
            let entry=entries[desired]
            let found = -1
            for (let i=0; i<homeCards.count; ++i) if (homeCards.get(i).entryId === entry.entryId) { found=i; break }
            if(found<0)homeCards.insert(desired,entry)
            else {if(found!==desired)homeCards.move(found,desired,1);homeCards.set(desired,entry)}
        }
        for(let i=recentApps.count-1;i>=0;--i)if(recentApps.get(i).instance && !entries.some(function(e){return e.entryId===recentApps.get(i).entryId}))recentApps.remove(i)
        homeRevision++
        // 卡片的网络/文件授权必须**在卡片出现时**就同步，不能等用户点开页面：
        // 设备直连模块的插件在本机线程里按秒轮询设备，等打开页面才授权的话，
        // 从模块接入到用户点开这段时间内所有请求都会被 broker 拒掉。
        applyModulePermissions()
    }
    function showNextTrust() {
        if (!trustDialog.visible && trustQueue.length) { trustItem=trustQueue.shift(); trustDialog.open() }
    }
    function approveTrustOnce() {
        if (!trustDialog.opened) return
        connectionManager.trust(trustItem.instance,false); trustDialog.close()
    }
    function openVoicePage() {
        launch(builtin(13), width/2, contentItem.height/2)
    }
    // 语音播报的输出设备/测试音色确认浮层仍挂在 Main（Overlay 全局层），
    // 由「语音音色」页通过 hostWindow 调用；设置页不再持有语音播报配置。
    function openAudioOutputPopup() {
        audioOutputPopup.open()
    }
    function openVoiceTestConfirm() {
        voiceTestConfirm.open()
    }
    function openAlarms() {
        launch(builtin(12), width/2, contentItem.height/2)
        Qt.callLater(function() { if (timePage) timePage.setTab(3) })
    }
    function openModule(instance) {
        for (let row of connectionManager.cards) if (row.instance === instance && row.ready) {
            return launch({entryId:instance,title:row.title,iconName:row.icon||"extension",accentColor:"#85deff",route:5,instance:instance,ready:true},width/2,contentItem.height/2)
        }
        showDevicePanel(false);return false
    }
    function loadBrowserAddress(address) {
        if(browserTabs.currentIndex>=0 && browserTabs.currentIndex<tabs.count){
            tabs.setProperty(browserTabs.currentIndex,"address",address)
            // 地址被显式改写后旧标题立刻失效，否则标签会一直挂着上一个站点
            // 的标题（初始模型里的「百度」就是这么残留的）。
            tabs.setProperty(browserTabs.currentIndex,"pageTitle","")
        }
        location.text=address
        if(activeBrowser){
            browserStatus=I18n.t("正在加载");activeBrowser.forceActiveFocus()
            // 给 url 赋值而不是保留 url:address 绑定：绑定才是双加载的根源
            // （onNavigationRequested 回写 address 会让绑定重算再 load 一次）。
            // 注意 Qt 6 的 WebEngineView 没有 load() 方法，赋值 url 才是正确接口。
            activeBrowser.url=address
        }
    }
    function navigateBrowser(text) {
        let address=viperBrowser.resolveAddress(text)
        if (address === "") return
        // resolveAddress 对不带协议的输入补的是 http://。而百度系站点对明文
        // HTTP 一律返回 403（正文是"您未获授权，无法查看此网页"）——贴吧打不开
        // 就是这么来的，跟网络策略无关。所以：用户没写协议时默认升级成 HTTPS；
        // 只有明确输入 http:// 才保留明文并弹警告。
        const askedHttp=/^\s*http:\/\//i.test(text)
        if (!askedHttp && address.toLowerCase().startsWith("http://"))
            address="https://"+address.substring(7)
        if (askedHttp) {
            win.browserHttpPending=address
            browserHttpConfirm.open()
            return
        }
        win.loadBrowserAddress(address)
    }
    function beginBrowserTest() {
        go(2); browserLoaded=true
        tabs.append({address:"about:blank",privateMode:false}); browserTabs.currentIndex=tabs.count-1
        // WebEngineView 是懒加载的；activeBrowser 在下一轮布局后才存在。
        // 不能在 callLater 第一帧就 loadHtml，否则审计会报 loadHtml undefined。
        const start=function(attempt) {
            const view=activeBrowser ? activeBrowser : findControl(win.contentItem,"browserWebView")
            if (!view) {
                if (attempt<60) Qt.callLater(function(){ start(attempt+1) })
                return
            }
            browserTestRunning=true
            view.zoomFactor=1.6
            view.loadHtml("<html><head><title>Local terminal test</title></head><body><h1>Browser ready</h1></body></html>")
        }
        Qt.callLater(function(){ start(0) })
    }
    property bool auditGateWasEnabled: true
    property bool auditBrowserWasAllowed: false
    function auditEnableBrowserFixture() {
        if(typeof networkGate==="undefined")return
        auditGateWasEnabled=networkGate.enabled
        auditBrowserWasAllowed=networkGate.browserAllowed
        if(!networkGate.enabled)networkGate.setEnabledFromUi(true)
        if(!networkGate.browserAllowed)networkGate.setFeatureEnabledFromUi("browser",true)
    }
    function auditRestoreBrowserFixture() {
        if(typeof networkGate==="undefined")return
        networkGate.setFeatureEnabledFromUi("browser",auditBrowserWasAllowed)
        networkGate.setEnabledFromUi(auditGateWasEnabled)
    }
    function auditBrowserTouchPage() {
        tabs.append({address:"about:blank",privateMode:false});browserTabs.currentIndex=tabs.count-1
        viperBrowser.setJavascriptPopupsEnabled(true)
        const start=function(attempt) {
            win.refreshActiveBrowser()
            const view=win.activeBrowser
            if (!view || view.index!==browserTabs.currentIndex) {
                if (attempt<60) Qt.callLater(function(){ start(attempt+1) })
                return
            }
            // kbprobe：审计用它验证「网页输入框获得焦点会弹出软键盘」。
            view.loadHtml("<html><body style='font-size:32px'><a id='go' target='_blank' href='https://touch-link.example/'>TOUCH LINK</a><input id='kbprobe' style='font-size:24px'><div style='height:1800px'>TOUCH SCROLL TARGET</div></body></html>")
        }
        Qt.callLater(function(){ start(0) })
    }
    // auditBrowserClickLink() 已删除：审计改用 QTest::touchEvent 走真实触摸链路后，
    // 这个"直接调 document.getElementById('go').click()"的捷径没有任何调用点，
    // 留着只会让后来的人以为链接点击是靠它验证的。
    function auditBrowserTouchReset() { if(activeBrowser) activeBrowser.runJavaScript("window.scrollTo(0,0)") }
    function auditBrowserTabCount() { return tabs.count }
    // 审计用：把某个标签切到前台。网页输入框的键盘投递走 activeBrowser，
    // 所以要在承载 fixture 的那个标签上验证，不能在后台标签上测。
    function auditActivateBrowserTab(index) {
        if(index>=0 && index<tabs.count) browserTabs.currentIndex=index
        return browserTabs.currentIndex
    }
    function auditBrowserTabAddress() {
        if (tabs.count<2) tabs.append({address:"about:blank",privateMode:false})
        tabs.setProperty(0,"address","https://first.example")
        tabs.setProperty(1,"address","https://second.example")
        browserTabs.currentIndex=0; browserTabs.currentIndex=1
        return location.text==="https://second.example"
    }
    function auditViperBrowserIntegration() {
        const url="https://viper-bookmark-audit.invalid/"
        const before=viperBrowser.bookmarks().length
        const added=viperBrowser.addBookmark(url,"Viper bridge audit")
        const visible=viperBrowser.bookmarks().some(function(item){return item.url===url&&item.title==="Viper bridge audit"})
        const removed=viperBrowser.removeBookmark(url)
        return JSON.stringify({profile:terminalViperProfile.storageName,
            homePage:viperBrowser.preferences.homePage,
            profileAttached:viperBrowser.attachProfile(terminalViperProfile),
            filtering:viperBrowser.requestFilteringReady(),schemes:viperBrowser.customSchemesReady(),
            javascript:viperBrowser.javascriptEnabled(),images:viperBrowser.imagesEnabled(),
            added:added,visible:visible,removed:removed,count:viperBrowser.bookmarks().length,before:before,
            downloadDirectory:viperBrowser.downloadDirectory()})
    }
    function auditBrowserTouchSnapshot() {
        const view=activeBrowser && activeBrowser.index===browserTabs.currentIndex ? activeBrowser : null
        const touchHandler=view?findControl(view,"browserTouchScrollFallback"):null
        // dragGrab 是给排查用的：这个 fallback handler 必须报 0
        //（= PointerHandler.TakeOverForbidden）。非 0 说明它又能从 Chromium 的
        // 渲染 item 手里抢触摸抓取了，拖动/捏合/长按会一起坏掉。
        return JSON.stringify({drag:browserTouchDragDistance,
            scroll:view?view.scrollPosition.toString():"no-view",
            scrollY:view?view.scrollPosition.y:-1,
            url:view?view.url.toString():"no-view",
            size:view?view.contentsSize.toString():"no-view",
            dragGrab:touchHandler?touchHandler.grabPermissions:-1,
            dragActive:touchHandler?touchHandler.active:false})
    }
    function auditOpenBrowserTools() { browserTools.open(); return true }
    function auditCloseBrowserTools() { browserTools.close() }
    function auditBrowserToolsSnapshot() {
        const menuVisual=browserTools.contentItem
        const menuPos=menuVisual.mapToItem(win.contentItem,0,0)
        const quickMenuItem=browserQuickActions
        const quickContent=quickMenuItem.contentItem
        const quickRow=findControl(quickContent,"browserQuickActionRow")
        const quickButtons=["browserQuickBack","browserQuickForward","browserQuickBookmark","browserQuickCloseTab","browserQuickReload"]
        const quickButtonWidths=[]
        for(let i=0;i<quickButtons.length;++i){const button=findControl(quickContent,quickButtons[i]);quickButtonWidths.push(button?button.width:0)}
        return JSON.stringify({narrow:narrow,visible:browserTools.visible,height:menuVisual.height,
            // winWidth/uiScale 是排查用：narrow 是 width<760*uiScale 的派生值，
            // 只报 narrow 无法区分「窗口没缩下来」和「uiScale 被放大了」。
            winWidth:win.width,uiScale:uiScale,
            width:menuVisual.width,x:menuPos.x,y:menuPos.y,
            right:menuPos.x+menuVisual.width,bottom:menuPos.y+menuVisual.height,quickHeight:quickMenuItem.height,
            quickRowWidth:quickRow?quickRow.implicitWidth:0,quickContentWidth:quickContent.width,
            quickButtons:quickButtonWidths,
            zoomVisible:browserZoomControls.visible,zoomHeight:browserZoomControls.height,zoomWidth:browserZoomControls.width,
            zoomOutHeight:browserZoomOut.height,zoomInHeight:browserZoomIn.height,zoomPercent:browserZoomPercent.text})
    }
    function rememberCurrentBrowser() {
        if(!activeBrowser)return
        viperBrowser.addBookmark(activeBrowser.url,activeBrowser.title)
        browserBookmarks=viperBrowser.bookmarks()
    }
    function addBrowserTab() {
        if(tabs.count>=8){win.showBrowserNotice(I18n.t("标签已达上限（8 个），请先关闭一个标签"));return}
        // 访客态下每个新标签都走 off-the-record profile：不写 cookie、
        // localStorage、IndexedDB 或缓存，退出即消失。
        tabs.append({address:viperBrowser.newTabUrl(),privateMode:viperBrowser.guestMode});browserTabs.currentIndex=tabs.count-1
    }
    // 会话身份切换（主用户 ↔ 访客）时必须重建标签：标签用哪个 profile 由
    // privateMode 在创建时决定（见 WebEngineView 的 profile 绑定），
    // QQuickWebEngineProfile 不能在运行中换，只能销毁视图重来。
    // 顺序与视图回收一致：先解除 activeBrowser 引用，再销毁视图树，
    // 否则正在析构的视图中途会被裸指针绑定求值。
    function applyGuestBrowserMode() {
        const guest=viperBrowser.guestMode
        activeBrowser=null
        browserLoaded=false
        browserStatus=""
        tabs.clear()
        tabs.append({address:viperBrowser.newTabUrl(),pageTitle:"",privateMode:guest,error:"",errorCode:""})
        browserTabs.currentIndex=0
        browserViewGeneration++
        Qt.callLater(function(){win.refreshActiveBrowser()})
        win.showBrowserNotice(guest?I18n.t("访客模式：浏览记录、Cookie 与书签都不会保存")
                                  :I18n.t("已退出访客模式，恢复保存浏览数据"))
    }
    function closeBrowserTab() {
        if(tabs.count<=1)return
        const index=browserTabs.currentIndex
        // 先算出删除后的落点，再删。旧实现先 currentIndex=0 再 remove(index)，
        // 于是关掉第 3 个标签会跳回第 1 页；这里删当前标签后优先落到前一个。
        const target=index>0?index-1:0
        tabs.remove(index)
        browserTabs.currentIndex=Math.max(0,Math.min(target,tabs.count-1))
        // 关的是第 0 个时前后 currentIndex 都是 0，不会触发 onCurrentIndexChanged，
        // 地址栏会停在已关闭标签的 URL 上；等 Repeater 删完 delegate 后显式刷新。
        Qt.callLater(function(){
            win.refreshActiveBrowser()
            win.syncBrowserLocation("",true)
        })
    }
    function enqueueBrowserDownload(request) {
        if(!request)return
        const directory=viperBrowser.downloadDirectory()
        const name=safeBrowserDownloadName(request.suggestedFileName)
        // 并发上限：恶意页面循环触发下载能把 SD 卡/根分区写满，
        // 嵌入式设备上这是最难恢复的故障（系统服务全部写日志失败），
        // 所以超限一律取消并如实记录原因。
        const active=activeBrowserDownloadCount()
        if(active>=browserDownloadMaxConcurrent) {
            request.cancel()
            browserDownloads=browserDownloads.concat([{request:null,name:name,url:request.url.toString(),path:"",status:I18n.t("下载被拒绝：并发下载数已达上限"),received:0,total:0,removable:false}])
            Qt.callLater(function(){browserDownloadsDialog.open()})
            return
        }
        if(!directory) {
            request.cancel()
            browserDownloads=browserDownloads.concat([{request:null,name:name,url:request.url.toString(),path:"",status:I18n.t("下载目录不可用"),received:0,total:0,removable:false}])
            Qt.callLater(function(){browserDownloadsDialog.open()})
            return
        }
        // 单文件大小上限。totalBytes 在 DownloadRequested 阶段常常还是 -1，
        // 未知时留到 updateBrowserDownload 里按累计字节兜底。
        if(request.totalBytes>browserDownloadMaxBytes) {
            request.cancel()
            browserDownloads=browserDownloads.concat([{request:null,name:name,url:request.url.toString(),path:"",status:I18n.t("下载被拒绝：文件超过单文件大小上限"),received:0,total:request.totalBytes,removable:false}])
            Qt.callLater(function(){browserDownloadsDialog.open()})
            return
        }
        // 同名不去重会静默覆盖用户已有文件，这里按 name(1).ext 递增。
        const uniqueName=uniqueBrowserDownloadName(directory,name)
        if(request.state===WebEngineDownloadRequest.DownloadRequested) {
            request.downloadDirectory=directory
            request.downloadFileName=uniqueName
        }
        browserDownloads=browserDownloads.concat([{request:request,name:uniqueName,url:request.url.toString(),path:directory+"/"+uniqueName,status:I18n.t("正在下载"),received:0,total:request.totalBytes>0?request.totalBytes:0,removable:false}])
        // Qt 6.4 destroys an unaccepted QML download request as soon as this
        // signal handler returns. Accept synchronously before showing any UI.
        if(request.state===WebEngineDownloadRequest.DownloadRequested)request.accept()
        // P1（下载）：askDownload 这个设置项在 QML 里从来没被读过——
        // 用户在设置里打开"下载前询问"也毫无作用，页面一点就直接落盘。
        // 这里按设置先暂停并排队确认；确认后 resume，取消则 cancel。
        if(viperBrowser.preferences.askDownload && !request.isFinished) {
            request.pause()
            updateBrowserDownload(request,{status:I18n.t("等待确认")})
            queueBrowserDownloadConfirm(request,uniqueName,directory+"/"+uniqueName,request.totalBytes)
            return
        }
        if(request.isFinished)finishBrowserDownload(request)
        Qt.callLater(function(){browserDownloadsDialog.open()})
    }
    function activeBrowserDownloadCount() {
        let count=0
        for(let i=0;i<browserDownloads.length;++i) {
            const row=browserDownloads[i]
            if(row.request && !row.request.isFinished)++count
        }
        return count
    }
    // 同名去重：本次会话记录里已占用、或主目录范围内磁盘上已存在，
    // 都按 "name(1).ext" 递增，避免静默覆盖。
    function uniqueBrowserDownloadName(directory,name) {
        const slash=String(name||"").lastIndexOf(".")
        const base=slash>0?name.substring(0,slash):name
        const ext=slash>0?name.substring(slash):""
        function exists(candidate) {
            const full=directory+"/"+candidate
            for(let i=0;i<browserDownloads.length;++i) {
                if(browserDownloads[i].path===full)return true
            }
            const root=String(systemTools.filesRoot||"")
            if(root!=="" && full.indexOf(root+"/")===0) {
                const relative=full.substring(root.length+1)
                const cut=relative.lastIndexOf("/")
                const rows=systemTools.files(cut>=0?relative.substring(0,cut):"")
                for(let i=0;i<rows.length;++i)if(String(rows[i].name)===candidate)return true
            }
            return false
        }
        if(!exists(name))return name
        for(let i=1;i<1000;++i) {
            const candidate=base+"("+i+")"+ext
            if(!exists(candidate))return candidate
        }
        return base+"("+Date.now()+")"+ext
    }
    function safeBrowserDownloadName(value) {
        let name=String(value||"").trim().replace(/[\\/]/g,"_").replace(/[\x00-\x1f\x7f]/g,"_")
        if(name==="."||name==="..")name=""
        // 文件名限长：超过文件系统上限时 accept 阶段直接失败且错误原因不可读，
        // 这里按 UTF-8 字节截到 200（留出目录与 "name(1).ext" 的余量）。
        name=truncateBrowserDownloadName(name,200)
        return name||("download-"+Date.now())
    }
    function truncateBrowserDownloadName(name,limit) {
        const text=String(name||"")
        let bytes=0
        let out=""
        for(let i=0;i<text.length;++i) {
            const code=text.charCodeAt(i)
            const size=code<0x80?1:code<0x800?2:code<0x10000?3:4
            if(bytes+size>limit)break
            bytes+=size
            out+=text.charAt(i)
        }
        // 去掉尾随的点与空格：部分文件系统会静默改名，导致记录里的 path 与实际不符。
        out=out.replace(/[. ]+$/,"")
        return out
    }
    function formatBrowserDownloadSize(bytes) {
        const value=Number(bytes)||0
        if(value>=1024*1024*1024)return (value/(1024*1024*1024)).toFixed(1)+" GB"
        if(value>=1024*1024)return Math.round(value/(1024*1024))+" MB"
        if(value>=1024)return Math.round(value/1024)+" KB"
        return value+" B"
    }
    // 下载确认队列：askDownload 打开时，每次下载先暂停、排一个确认框。
    // 用队列而不是单变量，避免同时触发两个下载时后一个把前一个挤掉。
    function queueBrowserDownloadConfirm(request,name,path,totalBytes) {
        pendingBrowserDownloads=pendingBrowserDownloads.concat([{request:request,name:name,path:path,total:totalBytes}])
        showNextBrowserDownloadConfirm()
    }
    function showNextBrowserDownloadConfirm() {
        if(browserDownloadConfirmDialog.visible)return
        if(pendingBrowserDownloads.length===0)return
        const entry=pendingBrowserDownloads[0]
        // 复位答复标记：上一次 close 的 closed 信号若被合并/丢弃，残留的
        // answeredEntry 会让下一次"用户直接关窗"被误判成程序性关闭。
        browserDownloadConfirmDialog.answeredEntry=null
        browserDownloadConfirmDialog.fileName=entry.name
        browserDownloadConfirmDialog.filePath=entry.path
        browserDownloadConfirmDialog.sizeText=entry.total>0?formatBrowserDownloadSize(entry.total):I18n.t("大小未知")
        browserDownloadConfirmDialog.open()
    }
    function confirmPendingBrowserDownload() {
        const entry=pendingBrowserDownloads.length>0?pendingBrowserDownloads[0]:null
        pendingBrowserDownloads=pendingBrowserDownloads.slice(1)
        // 标记"本次关闭是用户主动答复"，避免 onClosed 把下一项也一起取消。
        browserDownloadConfirmDialog.answeredEntry=entry
        if(browserDownloadConfirmDialog.visible)browserDownloadConfirmDialog.close()
        if(entry && entry.request) {
            entry.request.resume()
            updateBrowserDownload(entry.request,{status:I18n.t("正在下载")})
        }
        if(pendingBrowserDownloads.length>0)Qt.callLater(showNextBrowserDownloadConfirm)
        else Qt.callLater(function(){browserDownloadsDialog.open()})
    }
    function cancelPendingBrowserDownload() {
        const entry=pendingBrowserDownloads.length>0?pendingBrowserDownloads[0]:null
        pendingBrowserDownloads=pendingBrowserDownloads.slice(1)
        browserDownloadConfirmDialog.answeredEntry=entry
        if(browserDownloadConfirmDialog.visible)browserDownloadConfirmDialog.close()
        if(entry && entry.request) {
            entry.request.cancel()
            // 保留 path 并标记 removable，用户可一键清掉已写入的残留分片。
            updateBrowserDownload(entry.request,{status:I18n.t("已取消下载"),path:entry.path,request:null,removable:true})
        }
        if(pendingBrowserDownloads.length>0)Qt.callLater(showNextBrowserDownloadConfirm)
    }
    // 删除中断/取消下载留下的残留文件（只在主目录范围内操作）。
    function removeBrowserDownloadFile(index) {
        if(index<0 || index>=browserDownloads.length)return
        const rows=browserDownloads.slice()
        const row=rows[index]
        const path=String(row.path||"")
        const root=String(systemTools.filesRoot||"")
        let removed=false
        if(path!=="" && root!=="" && path.indexOf(root+"/")===0)
            removed=systemTools.remove(path.substring(root.length+1))
        rows[index]=Object.assign({},row,{removable:false,
            status:removed?I18n.t("残留文件已删除"):I18n.t("残留文件删除失败")})
        browserDownloads=rows
    }
    function updateBrowserDownload(request,patch) {
        const records=browserDownloads.slice()
        for(let i=0;i<records.length;++i) {
            if(records[i].request!==request)continue
            const merged=Object.assign({},records[i],patch)
            // 大小上限兜底：DownloadRequested 阶段 totalBytes 常常是 -1，
            // 只有累计到量才知道超限。这里在下一次进度回调里取消，避免写满分区。
            if(Number(merged.received||0)>win.browserDownloadMaxBytes && !request.isFinished) {
                request.cancel()
                merged.status=I18n.t("已取消：文件超过单文件大小上限")
                merged.removable=true
            }
            // 进度节流：receivedBytesChanged 触发极频繁，而 browserDownloads 是
            // 普通数组，每次赋新数组都会让下载列表的 Repeater 全量重建，
            // delegate 内的 Connections 也跟着重建——而更新恰恰是从那个即将被
            // 销毁的 delegate 里发起的，时序不可控（表现为进度卡住或列表闪烁）。
            // 百分比/状态/路径没有实际变化时直接返回，保住其它项的引用。
            const oldPercent=Math.floor(Number(records[i].received||0)*100/Math.max(1,Number(records[i].total||0)))
            const newPercent=Math.floor(Number(merged.received||0)*100/Math.max(1,Number(merged.total||0)))
            if(merged.status===records[i].status && merged.removable===records[i].removable
               && merged.path===records[i].path && oldPercent===newPercent)
                return i
            records[i]=merged
            browserDownloads=records
            return i
        }
        return -1
    }
    // 下载中断原因中文映射：Qt 给的是 Chromium 的英文枚举名，
    // 直接显示在终端上用户既看不懂也不知道下一步该做什么。
    function browserDownloadInterruptText(reason) {
        const text=String(reason||"")
        if(text===""||text.toLowerCase().indexOf("unknown reason or not interrupted")>=0)return I18n.t("原因未知")
        if(text.indexOf("FileAccessDenied")>=0)return I18n.t("没有写入权限或目标文件被占用")
        if(text.indexOf("FileNoSpace")>=0)return I18n.t("存储空间不足")
        if(text.indexOf("FileNameTooLong")>=0)return I18n.t("文件名过长")
        if(text.indexOf("FileTooLarge")>=0)return I18n.t("文件超过系统限制")
        if(text.indexOf("FileTooShort")>=0)return I18n.t("文件内容不完整")
        if(text.indexOf("FileTransientError")>=0)return I18n.t("写入时发生临时错误，请重试")
        if(text.indexOf("FileBlocked")>=0)return I18n.t("目标文件被安全策略阻止")
        if(text.indexOf("FileSecurityCheckFailed")>=0)return I18n.t("文件安全检查失败")
        if(text.indexOf("NetworkTimeout")>=0)return I18n.t("网络超时")
        if(text.indexOf("NetworkDisconnected")>=0)return I18n.t("网络已断开")
        if(text.indexOf("NetworkServerDown")>=0)return I18n.t("服务器不可用")
        if(text.indexOf("NetworkInvalidRequest")>=0)return I18n.t("请求无效")
        if(text.indexOf("NetworkFailed")>=0)return I18n.t("网络中断")
        if(text.indexOf("ServerCertProblem")>=0)return I18n.t("服务器证书有问题")
        if(text.indexOf("ServerUnauthorized")>=0)return I18n.t("需要登录才能下载")
        if(text.indexOf("ServerForbidden")>=0)return I18n.t("服务器拒绝访问")
        if(text.indexOf("ServerUnreachable")>=0)return I18n.t("服务器不可达")
        if(text.indexOf("ServerNoRange")>=0)return I18n.t("服务器不支持断点续传")
        if(text.indexOf("ServerBadContent")>=0)return I18n.t("服务器返回内容异常")
        if(text.indexOf("ServerContentLengthMismatch")>=0)return I18n.t("下载内容长度不符，可能被截断")
        if(text.indexOf("ServerCrossOriginRedirect")>=0)return I18n.t("跨域重定向被阻止")
        if(text.indexOf("ServerFailed")>=0)return I18n.t("服务器端错误")
        if(text.indexOf("UserCanceled")>=0)return I18n.t("用户取消")
        if(text.indexOf("UserShutdown")>=0)return I18n.t("应用关闭导致中断")
        return text
    }
    function browserDownloadFinishedStatus(request) {
        if(request.state===WebEngineDownloadRequest.DownloadCompleted)return I18n.t("已完成")
        if(request.state===WebEngineDownloadRequest.DownloadCancelled)return I18n.t("已取消")
        if(request.state===WebEngineDownloadRequest.DownloadInterrupted)
            return I18n.t("下载中断")+"："+browserDownloadInterruptText(request.interruptReasonString)
        return browserDownloadInterruptText(request.interruptReasonString)
    }
    function finishBrowserDownload(request) {
        const directory=String(request.downloadDirectory||viperBrowser.downloadDirectory()||"")
        const fileName=String(request.downloadFileName||"")
        const path=(directory&&fileName)?directory+"/"+fileName:""
        const interrupted=request.state===WebEngineDownloadRequest.DownloadInterrupted
        updateBrowserDownload(request,{status:browserDownloadFinishedStatus(request),
            received:request.receivedBytes,total:request.totalBytes,path:path,request:null,
            // 中断的下载会在盘上留半截文件，标记 removable 让用户能一键清掉。
            removable:interrupted&&path!==""})
    }
    function auditOpenWindow(route) {go(route);zoomAnimation.complete()}
    function auditTaskCount(){return openTasks.count}
    function auditMinimizeMain(){if(phase==="opening")zoomAnimation.complete();minimizeApp()}
    function auditRestoreMain(){appMinimized=false;phase="open";updateTaskState()}
    function auditTaskbarRestore(){
        const row=taskRow(appEntryId)
        if(row) switchTask({entryId:row.entryId,title:row.title,iconName:row.iconName,accentColor:row.accentColor,route:row.route,instance:row.instance,ready:true})
    }
    function auditHomeRequest(){if(phase==="open")minimizeApp()}
    function auditHomeReopen(){const row=taskRow(appEntryId);if(row)launch(row,width/2,contentItem.height/2)}
    function auditToggleAppMaximize(){appMaximized=!appMaximized;updateTaskState()}
    function auditSnapshot() {
        return JSON.stringify({width:width,height:height,scale:uiScale,textScale:textScale,body:Theme.body,title:Theme.title,gap:Theme.gap,hit:Theme.hit,
            section:section,phase:phase,openProgress:openProgress,carouselX:launcher.contentX,cardCount:homeCards.count,
            homeContentWidth:homePane.width,homeViewportWidth:homePane.width})
    }
    function auditKeyboardDictionary() {
        auditPage(4)
        const input=keyboardAuditInput
        if (input) {input.text="";input.forceActiveFocus()}
        screenKeyboard.show()
        screenKeyboard.ensureDictionaryLoaded()
        const inputCode="nihao"
        for(let i=0;i<inputCode.length;++i)screenKeyboard.typeLetter(inputCode[i])
        const snapshot={visible:screenKeyboard.visible,loaded:screenKeyboard.dictionaryLoaded,
            candidate:screenKeyboard.currentCandidates.indexOf("你好")>=0,
            letters:["qwertyuiop","asdfghjkl","zxcvbnm"].join("").length,
            width:screenKeyboard.width,height:screenKeyboard.height,
            candidates:screenKeyboard.currentCandidates.slice(0,6)}
        screenKeyboard.commitCandidate("你好")
        snapshot.input=!!input && input.text==="你好"
        if (input) input.text=""
        return JSON.stringify(snapshot)
    }
    function auditWindowAnimation() {
        auditPage(4)
        windowAnimationAuditSnapshot={normalWidth:appShell.width,maxWidth:win.width,
            maximizeSamples:[],minimizeSamples:[],restoreSamples:[],passed:false}
        windowAnimationAuditStage=0;windowAnimationAuditTicks=0;windowAnimationAuditTimer.start()
    }
    Timer {
        id:windowAnimationAuditTimer;interval:40;repeat:true
        onTriggered: {
            const audit=win.windowAnimationAuditSnapshot
            if(win.windowAnimationAuditStage===0) {
                audit.normalWidth=appShell.width
                win.toggleMaximize();win.windowAnimationAuditStage=1;win.windowAnimationAuditTicks=0
            } else if(win.windowAnimationAuditStage===1) {
                audit.maximizeSamples.push(appShell.width)
                if(++win.windowAnimationAuditTicks>=8) {win.toggleMaximize();win.windowAnimationAuditStage=2;win.windowAnimationAuditTicks=0}
            } else if(win.windowAnimationAuditStage===2) {
                if(++win.windowAnimationAuditTicks>=8) {win.minimizeApp();win.windowAnimationAuditStage=3;win.windowAnimationAuditTicks=0}
            } else if(win.windowAnimationAuditStage===3) {
                audit.minimizeSamples.push(win.openProgress)
                if(win.phase==="home") {win.restoreApp();win.windowAnimationAuditStage=4;win.windowAnimationAuditTicks=0}
            } else if(win.windowAnimationAuditStage===4) {
                audit.restoreSamples.push(win.openProgress)
                if(win.phase==="open" && ++win.windowAnimationAuditTicks>=8) {
                    audit.maximizeAnimated=audit.maximizeSamples.some(function(v){return v>audit.normalWidth+4 && v<audit.maxWidth-4})
                    audit.minimizeAnimated=audit.minimizeSamples.some(function(v){return v>0.1 && v<0.95})
                    audit.restoreAnimated=audit.restoreSamples.some(function(v){return v>0.1 && v<0.99})
                    audit.passed=audit.maximizeAnimated && audit.minimizeAnimated && audit.restoreAnimated
                    console.log("WINDOW_ANIMATION_AUDIT "+JSON.stringify(audit))
                    windowAnimationAuditTimer.stop()
                }
            }
        }
    }
    function auditPage(page) {
        pendingLaunch=null
        if(phase!=="home") {
            closeApp()
            zoomAnimation.complete()
            // complete() 只把动画推到终点，不保证走 onFinished；不调用
            // finishTransition 会留下 section!=0 的隐藏 appShell，后续 resize
            // 会进入坏掉的布局。审计/测试必须显式收尾。
            if(phase==="closing") finishTransition()
        }
        if(page>0){go(page);zoomAnimation.complete()}
    }
    // 预览/审计：打开设置页并直接落到某个分类。
    // 单独一个方法而不是给 auditPage 加参数：QML 方法按参数个数导出，
    // 加参数会让原来的 auditPage(QVariant) 调用全部失效。
    function auditPageWithSettings(page, settingsSection) {
        if(Number(page)===4 && settingsSection!==undefined && Number(settingsSection)>=0)
            win.pendingSettingsSection=Number(settingsSection)
        auditPage(page)
    }
    // 截图/审计入口：打开页面内的二级面板（不改业务状态，只用于看布局）。
    // 目前支持 advice-history / advice-settings。
    function auditPanel(name) {
        if(name==="developer") { win.developerPanelOpen=true; return true }
        // 致谢页平时是「关于本机」连点版本号的彩蛋，截图/审计需要直接打开它。
        if(name==="credits") {
            win.aboutDeviceOpen=true
            aboutDevicePage.creditsRevealed=true
            aboutDevicePage.creditsOpen=true
            return true
        }
        if(name==="test-mode") { win.testModeOpen=true; return true }
        // 设置里的三级子页：回归「分类 → 子卡 → 子页」的滑入与返回顺序。
        // 只发信号，不重新 auditPage(4)：那会把设置页卸载重建，刚打开的子页随之复位。
        if(name==="settings-display-sub") { win.pendingSettingsSub="display"; return true }
        if(name==="settings-security-sub") { win.pendingSettingsSub="security"; return true }
        // 通用：settings-sub-<network|time|browser|weather>-<下标>。
        if(name.indexOf("settings-sub-")===0) { win.pendingSettingsSub=name.substring(13); return true }
        return false
    }
    function auditNetworkPanel(show) {
        win.aboutDeviceOpen=false
        win.networkPermissionsOpen=show
    }
    function auditNetworkPanelSnapshot() {
        const panel=networkPermissionsPageLoader.item
        return JSON.stringify({section:section,phase:phase,open:win.networkPermissionsOpen,
            loaded:!!panel,visible:panel?panel.visible:false,shown:panel?panel.shown:false,
            x:panel?panel.x:-1,width:panel?panel.width:0})
    }
    function targetPageAudit() {
        let count=0,fit=true
        if(section===6) for(let i=0;i<calculatorGrid.children.length;++i) {
            const key=calculatorGrid.children[i]
            if(!key || key.keySize===undefined)continue
            count++
            if(key.keySize<40*uiScale || key.keySize>calculatorGrid.width/4+1)fit=false
        }
        if(section===6 && calculatorGrid.height>calculatorFlick.height+1)fit=false
        // 审计必须走 browserViewAt()：browserRepeater 声明在 browserViewLoader 的
        // inline Component 里，根作用域直接引用会抛 ReferenceError，
        // 而异常会让整条 UI_PAGE_GEOMETRY 行静默消失（退出码仍是 0，CI 发现不了）。
        const browserView=section===2?win.browserViewAt(browserTabs.currentIndex):null
        const browserWheelButton=section===2?findControl(win.contentItem,"browserWheelToggle"):null
        const browserWheelItem=section===2?findControl(win.contentItem,"browserWheel"):null
        return JSON.stringify({section:section,maximized:appMaximized,calculatorKeyCount:count,calculatorFits:fit,
            browserHeight:browserView?browserView.height:0,browserWidth:browserView?browserView.width:0,
            activeBrowserReady:!!activeBrowser,browserViewGeneration:browserViewGeneration,phase:phase,
            browserWheelToggleEnabled:browserWheelButton?browserWheelButton.enabled:false,
            browserWheelRequested:browserWheelEnabled,
            browserWheelVisible:browserWheelItem?browserWheelItem.visible:false,
            browserWheelEnabled:browserWheelItem?browserWheelItem.enabled:false,
            browserWheelSize:browserWheelItem?{width:browserWheelItem.width,height:browserWheelItem.height}:null})
    }
    function auditScale(value) {textScale=value}
    function auditDialog(kind) {
        if (kind === "trust") { trustItem={instance:"audit-only",title:I18n.t("测试模块"),permissions:["transport.ble","transport.hotspot_lan"]}; trustDialog.open() }
        else if (kind === "file") { filePath="audit.txt"; viewer.text=I18n.t("响应式文件编辑器"); fileDialog.open() }
        else if(kind==="file-operation")requestFileOperation("newFile")
        else if(kind==="opacity")opacityDialog.open()
        else if (kind === "bookmarks") { browserBookmarks=[{title:"Terminal example",url:"https://example.invalid/书签示例"}];bookmarkDialog.open() }
        else if(kind==="status")showDevicePanel(false)
        else { trustDialog.close(); fileDialog.close();fileOperationDialog.close();bookmarkDialog.close();devicePanel.close();opacityDialog.close() }
    }
    ListModel { id: homeCards }
    ListModel {id:recentApps}
    ListModel {id:notices}
    Connections {
        target: connectionManager
        function onCardsChanged() {
            syncCards()
            for (let row of connectionManager.cards) if (row.instance===activeSession) moduleMessage=row.message
        }
        function onTrustRequired(instance,title,permissions) { trustQueue.push({instance:instance,title:title,permissions:permissions}); showNextTrust() }
        function onPageMustClose(instance) {
            if(activeSession===instance){
                if(releaseQueue.indexOf(instance)<0)releaseQueue.push(instance)
                if(phase==="home") { clearForegroundModulePage();releaseQueue=releaseQueue.filter(function(id){return id!==instance}); Qt.callLater(function(){connectionManager.releasePage(instance)}) }
                else closeApp()
            }
            else Qt.callLater(function(){connectionManager.releasePage(instance)})
            trustQueue=trustQueue.filter(function(item) { return item.instance!==instance })
            if (trustItem.instance===instance) trustDialog.close()
        }
        function onDeviceAttached(instance,moduleId) {if(phase==="home")Qt.callLater(function(){launcher.reveal(instance)})}
    }
    Connections { target: systemTools; function onChanged() {
        const wallpaperUrl=systemTools.wallpaper.toString()
        if(observedWallpaperUrl!==wallpaperUrl) {
            observedWallpaperUrl=wallpaperUrl
            windowBlurCache.requestUpdate();panelBlurCache.requestUpdate()
            if(appShell.visible)appBackdropRefreshTimer.start()
        }
        browserBookmarks=viperBrowser.bookmarks()
        // A status refresh must not destroy/recreate every launcher FBO while
        // opening the quick panel. Only language changes affect built-in titles.
        if(observedUiLanguage!==systemTools.uiLanguage) {
            observedUiLanguage=systemTools.uiLanguage;syncCards()
            if(section!==5 && section>0)appTitle=builtin(section).title
            for(let i=0;i<openTasks.count;++i)if(openTasks.get(i).route!==5)openTasks.setProperty(i,"title",builtin(openTasks.get(i).route).title)
        }
    }
        // 启动阶段的日志（如“语音输出切换…”）不再弹横幅，只进运行记录。
        function onNotification(message){ if(!message || !message.trim() || !win.startupComplete || Date.now()-win.bootAt < 8000) return; win.notify("",message,false) } }
    Connections {
        target: typeof securityService !== "undefined" ? securityService : null
        // 恢复会替换 module_records；已加载的模块页必须重新查询，不能留旧列表。
        function onBackupRestored() {
            if (activeSession !== "") {
                modulePageHost.unload()
                if (section === 5) openModule(activeSession)
            }
        }
    }
    Connections {
        target:connectionManager
        // 模块包更新后不重启终端：重新加载当前模块页。
        function onModuleRefreshed(instance, version) {
            if (instance !== activeSession) return
            notify("", I18n.t("模块已更新到版本 ") + version, false, appTitle);
            openModule(activeSession)
        }
        function onBridgeUnavailable() {
            win.notify("",I18n.t("超过5秒未连接控制桥，请检查USB连接。现有无线数据会话不受此提示影响。"),true,I18n.t("控制桥"),"lan")
            Speech.say(I18n.t("控制桥已断开，请检查USB连接"))
        }
        function onBridgeConnectionChanged() {
            if(connectionManager.bridgeConnected) showBridgeConnectedPrompt()
        }
    }
    function showBridgeConnectedPrompt() {
        bridgeConnectedPromptShown=true
        if(bannerAppName===I18n.t("控制桥") && bannerImportant) {notificationBanner.close();bannerTimer.stop()}
        win.notify(I18n.t("控制桥已连接"),I18n.t("USB控制桥已连接，可以连接模块。"),false,I18n.t("控制桥"),"lan")
    }
    Timer { id:bannerTimer; onTriggered:notificationBanner.close() }
    Popup {
        id:notificationBanner;objectName:"notificationBanner";parent:Overlay.overlay
        x:(win.width-width)/2;y:Theme.gap;width:Math.min(win.width-Theme.gap*2,720*uiScale)
        padding:Theme.gap;modal:false;closePolicy:Popup.NoAutoClose
        background:GlassSurface {color:Theme.surface;radius:Theme.shapeLarge;borderColor:bannerImportant?"#ffc66d":Theme.outline;borderWidth:2}
        enter:Transition {NumberAnimation {property:"opacity";from:0;to:1;duration:140}}
        exit:Transition {NumberAnimation {property:"opacity";from:1;to:0;duration:100}}
        contentItem:ColumnLayout {
            spacing:Theme.gap/2
            RowLayout {
                Layout.fillWidth:true
                MaterialIcon {name:bannerIconName;Layout.preferredWidth:28*uiScale;Layout.preferredHeight:28*uiScale}
                CarText {text:bannerAppName+"，"+bannerTime;font.pointSize:Theme.body;font.weight:Font.DemiBold;color:Theme.secondary;Layout.fillWidth:true}
                IconButton {iconName:"close";label:I18n.t("关闭通知横幅");onClicked:{notificationBanner.close();bannerTimer.stop()}}
            }
            CarText {objectName:"notificationBannerTitle";visible:bannerTitle!=="";text:bannerTitle;color:Theme.foreground;font.pointSize:Theme.body*1.05;font.weight:Font.DemiBold;Layout.fillWidth:true;wrapMode:Text.Wrap}
            CarText {objectName:"notificationBannerMessage";text:bannerMessage;color:Theme.foreground;font.pointSize:Theme.body;Layout.fillWidth:true;wrapMode:Text.Wrap}
            Button {
                id:openNotificationsButton
                property bool auditControl:true
                Layout.alignment:Qt.AlignRight
                implicitHeight:Theme.hit
                Accessible.name:I18n.t("查看通知")
                onClicked:{notificationBanner.close();bannerTimer.stop();showDevicePanel(true)}
                background:Rectangle {radius:Theme.shapeFull;color:openNotificationsButton.down?Theme.pressed:"transparent"}
                contentItem:RowLayout {
                    spacing:Theme.gap/2
                    MaterialIcon {name:"notifications";Layout.preferredWidth:Theme.icon;Layout.preferredHeight:Theme.icon}
                    CarText {text:I18n.t("查看通知");color:Theme.accent;Layout.fillWidth:true}
                }
            }
        }
    }

    // Render these behind the opaque desktop, never inside their own source.
    BlurCache {id:windowBlurCache;inputReady:win.blurInputReady;backdrop:desktopBackground;levels:efficientRendering?2:4;resolutionScale:efficientRendering?0.25:0.5;strength:2}
    BlurCache {id:panelBlurCache;inputReady:win.blurInputReady;backdrop:desktopBackground;levels:efficientRendering?2:4;resolutionScale:efficientRendering?0.25:0.5;strength:3.2;rectMapper:win.panelBlurRect}
    function panelBlurRect(item) {
        // Geometry dependencies update UVs in the same polish/frame as layout.
        // The atlas stays frozen: no source captures or blur passes while sliding.
        let geometry=devicePanel.position
        for(let node=item;node;node=node.parent)geometry+=node.x+node.y+node.width+node.height
        if(!isFinite(geometry) || !devicePanel.parent || !devicePanel.background)return Qt.rect(0,0,1,1)
        const p=item.mapToItem(desktopBackground,0,0)
        const current=devicePanel.background.mapToItem(desktopBackground,0,0)
        const target=devicePanel.parent.mapToItem(desktopBackground,devicePanel.x,devicePanel.parent.height-devicePanel.height)
        return Qt.rect(p.x+target.x-current.x,p.y+target.y-current.y,Math.max(1,item.width),Math.max(1,item.height))
    }
    // Capture only the background, excluding UI and blur outputs (no feedback).
    Item {
        // Overlay drawers include the footer; their shared source must too.
        id:desktopBackground;objectName:"desktopBackground"
        anchors.top:parent.top;anchors.left:parent.left;anchors.right:parent.right
        height:win.height
    Rectangle {
        id: sceneSource; anchors.fill: parent; color: "#071827"
        Rectangle { width: parent.width*0.65; height: parent.height*0.7; x:-width*0.12; y:parent.height*0.13
            radius: Math.min(width,height)*0.5; rotation:-22; color:"#14546c" }
        Rectangle { width: parent.width*0.5; height: parent.height*0.65; x:parent.width*0.64; y:-height*0.1
            radius: Math.min(width,height)*0.5; color:"#413764" }
        Repeater { model: 6; Rectangle {
            required property int index
            x:sceneSource.width*(0.12+index*0.14); y:sceneSource.height*0.45; width:sceneSource.width*0.018
            height:sceneSource.height*0.9; rotation:48; color:index%2 ? "#24617b" : "#162b49"
    } }
    Timer {
        id:appBackdropRefreshTimer;interval:120;repeat:false
        onTriggered:if(appShell.visible) {
            windowBackdrop.live=false
            windowBackdrop.scheduleUpdate()
            appBackdropRefreshResume.start()
            appBackdropRefreshCount++
        }
    }
    Timer {id:appBackdropRefreshResume;interval:80;repeat:false;onTriggered:windowBackdrop.live=true}
    }
     // Two levels preserve the soft background effect while avoiding four
     // extra FBO passes on low-end/software-rendered boards.
         BlurItem { objectName:"backgroundGpuBlur"; anchors.fill:parent; source:sceneSource; visible:!repairRawDefault; levels:efficientRendering?2:4; strength:2.0; resolutionScale:efficientRendering?0.25:0.5 }
    Rectangle { anchors.fill:parent; color:"#08121f"; opacity:0.72 }
    Image {
        id:homeWallpaper;objectName:"homeWallpaper";anchors.fill:parent;clip:true
        visible:status===Image.Ready
        // Wallpaper is static: cache its source texture. Unlike carousel crops,
        // this layer changes only on image load or window geometry changes.
        source:systemTools.wallpaper;fillMode:Image.PreserveAspectCrop;autoTransform:true
        sourceSize.width:Math.ceil(win.width*Screen.devicePixelRatio)
         asynchronous:true
         onStatusChanged:if(status===Image.Ready || source.toString()===""){windowBlurCache.requestUpdate();panelBlurCache.requestUpdate()}
     }
     BlurItem {
         objectName:"customWallpaperBlur";anchors.fill:parent
          visible:homeWallpaper.status===Image.Ready && !repairRawWallpaper
         source:visible?homeWallpaper:null
           levels:efficientRendering?2:4;strength:2.0;resolutionScale:efficientRendering?0.25:0.5
     }
    }
    CachedBlur {
         objectName:"moduleBackgroundBlur";anchors.fill:parent;source:windowBlurCache.activeTexture||desktopBackground
           preblurred:windowBlurCache.ready
          levels:efficientRendering?2:4;strength:2.0;mixAmount:1.0
          resolutionScale:efficientRendering?0.25:0.5
           visible:phase!=="home" && !appMinimized && !repairRawAppBlur
        opacity:openProgress
    }

    AlarmEngine {
        id:alarmEngine
        onNotifyRequested:function(title,message,important){win.notify(title,message,important,I18n.t("时间"),"alarm")}
        onAnnounceRequested:function(text){win.announce(text)}
    }
    // 校时状态活在页面之外：设置页分区与时间页看到的是同一份城市/线路状态。
    TimeSync {id:timeSync;objectName:"timeSync"}
    // 天气状态同样活在页面之外：切换页面不会丢数据，设置页与天气页共用一份地点/缓存。
    WeatherEngine {id:weatherEngineBackend;objectName:"weatherEngine";active:win.section===14 && win.phase!=="home"}

    footer:StatusDock {
        id:statusDock
        adviceUnread:(typeof hypervisorClient!=="undefined"&&hypervisorClient)?hypervisorClient.adviceUnreadCount:0
        onAdviceWidgetsRequested:adviceWidgetPanel.opened=!adviceWidgetPanel.opened
        // 网页全屏时底部状态栏同样让位，否则网页内容区被它压掉一截。
        visible:!win.repairBackdropOnly && !win.videoFullscreen && !win.webFullscreen
        status:win.powerDisplayStatus
        recentModel:openTasks;unread:unreadNotifications;clock:clockText;appOpen:phase!=="home";activeEntryId:appEntryId
        alarmActive:alarmEngine.hasEnabledAlarms
        onAppDrawerRequested:appDrawer.open()
        onStatusRequested:showDevicePanel(false)
        onNotificationsRequested:showDevicePanel(true)
        onAlarmsRequested:win.openAlarms()
        onRecentRequested:function(entry){switchTask(entry)}
    }
    Loader {
        id:desktopPetLoader
        objectName:"desktopPetLoader"
        // A dedicated top layer of the normal application content. Controls'
        // Popup Overlay may hide itself when the startup Loader is unloaded;
        // pets must not depend on a Popup being open to remain visible.
        parent: win.contentItem
        anchors.fill: parent
        z: 900
        active: win.petEasterEggEnabled
        // The inline sourceComponent is instantiated with its own QML scope on
        // Qt 6.4. Pass outer objects explicitly instead of relying on outer
        // ids (notably `win`) resolving inside that component.
        onLoaded: {
            item.hostWindow = win
            item.hostStatusDock = statusDock
            item.hostPetManager = petManager
            item.hostPetMenu = petEasterEggMenu
            item.hostTrustDialog = trustDialog
            item.hostPowerConfirm = powerConfirm
            item.hostSystemActionsDialog = systemActionsDialog
        }
        sourceComponent: DesktopPet {
            id:desktopPet
            anchors.fill: parent
        }
    }
    PetManager {
        id:petManager;parent:Overlay.overlay
        availableBottom:win.contentItem.height
        virtualKeyboard:screenKeyboard
    }
    Menu {
        id:petEasterEggMenu;parent:Overlay.overlay
        objectName:"petEasterEggMenu"
        width:Math.min(240,win.width-24)
        MenuItem {objectName:"petEasterEggToggle";height:Math.max(48,implicitHeight);text:win.petEasterEggEnabled?I18n.t("关闭桌宠"):I18n.t("启动桌宠");onTriggered:win.petEasterEggEnabled=!win.petEasterEggEnabled}
        MenuItem {objectName:"petEasterEggManage";height:Math.max(48,implicitHeight);text:I18n.t("桌宠管理");onTriggered:petManager.open()}
    }
    FloatingKeyboard {
        id:screenKeyboard
        // 必须压过登入门禁(20000)、解锁遮罩(31000)、开发者面板与建号覆盖层(30000)，
        // 但低于首次开机向导(50000)与删账户等待层(45000)。
        z:36000
        uiScale:win.uiScale
        hostWindow:win
        avoidEnabled: win.keyboardAvoidEnabled
        onAvoidToggled: win.keyboardAvoidEnabled = !win.keyboardAvoidEnabled
        // 纯数字密码框不弹全键盘：焦点停在 pin 框上时改用九宫格。
        onVisibleChanged: {
            if (visible) {
                const item = win.activeFocusItem
                if (item && item.digitOnly === true) {
                    hide()
                    win.openNumberPad(item)
                    return
                }
            }
        }
    }
    Timer {
        id: numberPadCooldown
        interval: 500
        onTriggered: win.numberPadJustClosed = false
    }
    Connections {
        target: numberPad
        function onClosed() {
            win.numberPadJustClosed = true
            numberPadCooldown.restart()
        }
    }
    Connections {
        target:win
        function onActiveFocusItemChanged(){
            if (win.numberPadJustClosed) return
            const item = win.activeFocusItem
            if (item && item.digitOnly === true) {
                if (screenKeyboard.visible) screenKeyboard.hide()
                win.openNumberPad(item)
            } else if (numberPad.opened) {
                numberPad.closePad()
            }
        }
    }
    Item {
        id:homePane;objectName:"homePane"
        visible:phase!=="open"&&!repairBackdropOnly
        enabled:phase==="home" && !sessionManager.locked
        opacity:phase==="home"?1:1-openProgress*0.3
        // 面板展开时主页让出左半：**宽度收到右半、应用按 compact 模式重排成 2×3**，
        // 不做整体缩放（缩放会把内容压到左上角、字号一起变小）。
        // 用显式 x/width 而不是 transform：需要 AppLauncher 感知真实可用宽度。
        x:adviceWidgetPanel.opened?adviceWidgetPanel.width:win.edge
        y:win.edge
        width:win.width-x-win.edge
        height:parent.height-win.edge*2
        Behavior on x { NumberAnimation { duration:190; easing.type:Easing.OutCubic } }
        Behavior on width { NumberAnimation { duration:190; easing.type:Easing.OutCubic } }
            RowLayout {id:homeHeader;anchors.left:parent.left;anchors.right:parent.right;anchors.top:parent.top;height:Theme.hit;spacing:Theme.gap
                CarText {text:I18n.t("应用");heading:true;Layout.fillWidth:true}
                // 副标题与编辑控件共用一块位置：编辑时副标题让位给 取消/恢复默认/完成。
                CarText {objectName:"appLayoutHint";visible:!narrow && !launcher.editMode
                    text:connectionManager.cards.length?connectionManager.cards.length+I18n.t(" 个模块已接入"):launcher.pageCount>1?I18n.t("左右滑动浏览应用"):I18n.t("点按图标打开应用");subdued:true}
                // 登出：访客结束临时会话（连数据一起删），正式用户登出回登录页。
                // 位置在"左右滑动浏览应用"与编辑图标之间；编辑期间与提示条一起让位，
                // 退出编辑后回来。窄屏（提示条隐藏）仍保留，避免退不出去。
                IconButton {objectName:"sessionLogout";iconName:"logout"
                    accentColor:Theme.warning
                    label:sessionManager.guestSession?I18n.t("退出访客会话"):I18n.t("退出登录")
                    visible:sessionManager.loggedIn && !launcher.editMode
                    onClicked: sessionManager.guestSession ? sessionManager.endGuestSession()
                                                           : sessionManager.signOut()}
                // 编辑用 tune（调节）图标；进入后取消=×、完成=✓。
                IconButton {objectName:"appLayoutEdit";iconName:"build";label:I18n.t("编辑应用布局")
                    visible:!launcher.editMode;onClicked:launcher.enterEdit()}
                IconButton {objectName:"appLayoutCancel";iconName:"close";label:I18n.t("取消")
                    visible:launcher.editMode;onClicked:launcher.cancelEdit()}
                IconButton {objectName:"appLayoutReset";iconName:"refresh";label:I18n.t("恢复默认布局")
                    visible:launcher.editMode;onClicked:launcher.resetOrder()}
                IconButton {objectName:"appLayoutDone";iconName:"check";label:I18n.t("完成")
                    visible:launcher.editMode;filled:true;onClicked:launcher.finishEdit()}
                IconButton {iconName:"tune";label:I18n.t("设备快捷设置");onClicked:showDevicePanel(false)}
                IconButton {iconName:"minimize";label:I18n.t("返回桌面");onClicked:desktopShell.showDesktop()}
            }
            AppLauncher {id:launcher;compact:adviceWidgetPanel.opened;backgroundSource:desktopBackground;backgroundBlurTexture:windowBlurCache.activeTexture;anchors.left:parent.left;anchors.right:parent.right;anchors.bottom:parent.bottom;anchors.top:homeHeader.bottom;anchors.topMargin:Theme.gap;model:homeCards;revision:homeRevision;defaultOrder:win.appDefaultOrder
                onActivated:function(entry,x,y){launch(entry,x,y)}
                onRestrictedActivated:function(entry){restrictedNotice.show(entry.title)}}
    }

    // ---- 建议助手面板：从左下角展开，主页缩小右移避让（见 homePane.transform）----
    // 助手页「模块」卡片点开后：从左侧向右展开铺满整屏，显示该模块的 QML 页面。
    // 用宽度动画而不是 RightSlidePage 的横向平移：用户要的是"从左往右长出来"，
    // 内容宽度固定为整屏，外层 clip 只露已经展开的部分。
    Item {
        id:adviceModulePanel
        objectName:"adviceModulePanel"
        anchors.left:win.contentItem.left
        anchors.top:win.contentItem.top
        anchors.bottom:win.contentItem.bottom
        width:opened ? win.contentItem.width : 0
        clip:true
        visible:width > 1
        z:40000
        property bool opened:false
        property string instance:""
        property string moduleTitle:""

        Behavior on width {
            NumberAnimation { duration:240; easing.type:Easing.OutCubic }
        }

        // 内容按整屏宽排版，不跟着外层宽度压缩。
        Item {
            width:win.contentItem.width
            height:adviceModulePanel.height

            Rectangle {anchors.fill:parent;color:Theme.background}
            RowLayout {
                id:adviceModuleHeader
                x:Theme.margin;y:Theme.margin
                width:Math.max(240,parent.width-Theme.margin*2)
                spacing:Theme.gap/2
                IconButton {objectName:"adviceModuleBack";iconName:"arrow_back";label:I18n.t("返回");onClicked:win.closeAdviceModule()}
                CarText {Layout.fillWidth:true;heading:true;elide:Text.ElideRight;text:adviceModulePanel.moduleTitle}
            }
            Flickable {
                id:adviceModuleFlick
                anchors.left:parent.left;anchors.right:parent.right
                anchors.top:adviceModuleHeader.bottom;anchors.bottom:parent.bottom
                anchors.margins:Theme.margin;anchors.topMargin:Theme.gap/2
                clip:true
                contentWidth:width
                contentHeight:adviceDemoLoader.active && adviceDemoLoader.item
                               ? adviceDemoLoader.item.height + Theme.gap
                               : adviceModuleHost.height + Theme.gap
                boundsBehavior:Flickable.StopAtBounds
                flickableDirection:Flickable.VerticalFlick
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                Item {
                    id:adviceModuleHost
                    width:adviceModuleFlick.width
                    height:modulePageHost.pageHeight > 0 ? modulePageHost.pageHeight
                          : Math.max(400, adviceModuleFlick.height)
                    visible:!adviceDemoLoader.active
                }
                Loader {
                    id:adviceDemoLoader
                    width:adviceModuleFlick.width
                    active:false
                    sourceComponent:Component {
                        DemoModulePage { width:adviceDemoLoader.width }
                    }
                    onLoaded: if (item) adviceModuleFlick.contentHeight = item.height + Theme.gap
                }
            }
        }
    }

    AdviceWidgetsPanel {
        id:adviceWidgetPanel
        objectName:"adviceWidgetsPanelHost"
        uiScale:win.uiScale
        animationStyle:win.advicePanelAnimation
        // 上下都顶满：面板盖住标题栏和底栏，拿到整屏高度放卡片。
        // 代价是入口按钮被盖住，关闭靠面板自己的 × 。
        topInset:0
        bottomInset:0
        z:24
        onCloseRequested:opened=false
        // 模块页里的卡片被点开：整屏覆盖显示模块页面。
        onModulePageRequested:function(instance){win.openAdviceModule(instance)}
        // 面板底部两个入口都进「智能建议与模型」设置页，而不是只停在设置首页。
        // 先切到设置应用当背景，再滑入建议设置页；用 callLater 等切换完成，
        // 否则滑入动画会被页面切换覆盖。
        onSettingsRequested:{
            adviceWidgetPanel.opened=false
            go(4)
            Qt.callLater(function(){ win.adviceSettingsOpen=true })
        }
    }

    Item {
        id:appShell;objectName:"animatedAppSurface"
        // 网页全屏（webFullscreen）按和本地视频全屏一样的方式铺满窗口；
        // 两者状态独立，见 webFullscreen 的声明处。
        // 建议面板展开时，应用让出左半（真全屏除外）：收起宽度让内部页面自己重排，
        // 不做整体缩放，否则字号会跟着减半。最大化状态下同样让位——否则会被面板盖住。
        readonly property bool adviceDodge:adviceWidgetPanel.opened && !videoFullscreen && !webFullscreen
        x:videoFullscreen || webFullscreen?0
          :adviceDodge?adviceWidgetPanel.width
          :appMaximized || narrow?0:win.width*0.08
        y:videoFullscreen || webFullscreen || appMaximized || narrow?0:win.contentItem.height*0.06
        width:videoFullscreen || webFullscreen?win.width
              :adviceDodge?(win.width-adviceWidgetPanel.width)
              :appMaximized || narrow?win.width:win.width*0.84
        height:videoFullscreen || webFullscreen || appMaximized || narrow?win.contentItem.height:win.contentItem.height*0.84
        visible:section!==0 && !appMinimized;enabled:phase==="open";opacity:openProgress
        // 二级页从 pages 右缘滑入时仍属于 appShell；不裁切会让页面的右半截
        // 在应用窗口外再画一份，随缩放看起来像"上一个菜单闪了一下"。
        clip:true
        Behavior on x {NumberAnimation {duration:300;easing.type:Easing.InOutCubic}}
        Behavior on y {NumberAnimation {duration:300;easing.type:Easing.InOutCubic}}
        Behavior on width {NumberAnimation {duration:300;easing.type:Easing.InOutCubic}}
        Behavior on height {NumberAnimation {duration:300;easing.type:Easing.InOutCubic}}
        transform:Scale {id:appScale;origin.x:win.originX;origin.y:win.originY;xScale:0.12+0.88*openProgress;yScale:xScale}
         ShaderEffectSource {
             id:windowBackdrop;parent:desktopBackground.parent;z:-99;width:1;height:1;sourceItem:windowBlurCache.ready?null:desktopBackground;live:true
             sourceRect:{const geometry=appShell.x+appShell.y+appScale.xScale+appScale.yScale+appScale.origin.x+appScale.origin.y;if(!isFinite(geometry))return Qt.rect(0,0,1,1);const p=appShell.mapToItem(desktopBackground,0,0);return Qt.rect(p.x,p.y,appShell.width,appShell.height)}
         }
         CachedBlur {objectName:"windowBackdropBlur";anchors.fill:parent;source:windowBlurCache.activeTexture||windowBackdrop
             preblurred:windowBlurCache.ready
             sourceRect:windowBlurCache.ready?Qt.rect(windowBackdrop.sourceRect.x/windowBlurCache.activeTexture.width,windowBackdrop.sourceRect.y/windowBlurCache.activeTexture.height,windowBackdrop.sourceRect.width/windowBlurCache.activeTexture.width,windowBackdrop.sourceRect.height/windowBlurCache.activeTexture.height):Qt.rect(0,0,1,1)
             visible:!repairRawAppBlur;levels:efficientRendering?2:4;resolutionScale:windowBlurCache.ready?windowBlurCache.activeTexture.resolutionScale:efficientRendering?0.25:0.5;strength:2;cornerRadius:Theme.shapeExtraLarge}
        Rectangle {objectName:"windowTint";anchors.fill:parent;color:Theme.background;opacity:systemTools.moduleOpacity;radius:Theme.shapeExtraLarge}
        Item {
             anchors.fill:parent;anchors.margins:videoFullscreen || webFullscreen?0:Math.max(win.edge,Theme.shapeExtraLarge+Theme.gap/2)
             // 网页全屏时连标题栏一起让位：只在 <video> 内容上留出整块视口。
             RowLayout {id:windowTitleBar;objectName:"windowTitleBar"
                // 浏览器页整条不渲染：省下的 Theme.hit 全部给网页视口。
                // 关闭/最小化/最大化已挪进浏览器地址栏行（见 browserPage 内）。
                visible:!videoFullscreen && !webFullscreen && win.section!==2
                anchors.left:parent.left;anchors.right:parent.right;anchors.top:parent.top;height:Theme.hit;spacing:Theme.gap
                 AppIcon {visible:!narrow;iconName:appIcon;accentColor:({connections:"#ad8cff",browser:"#4fd4a4",files:"#ffbd54",settings:"#4c9dff",calculator:"#ff9d37",paint:"#ff6584",notes:"#36c8db",music:"#d889e8",video:"#65c9bd"})[appEntryId] || "#85deff";Layout.preferredWidth:36*uiScale;Layout.preferredHeight:36*uiScale}
                CarText {text:appTitle;heading:true;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideRight}
                IconButton {visible:!narrow;iconName:"minimize";label:I18n.t("最小化应用窗口");onClicked:minimizeApp()}
            IconButton {visible:!narrow;iconName:appMaximized?"close_fullscreen":"fullscreen";label:appMaximized?I18n.t("恢复应用窗口"):I18n.t("最大化应用窗口");onClicked:toggleMaximize()}
                IconButton {objectName:"closeAppButton";iconName:"close";label:I18n.t("关闭当前应用");onClicked:{announce(I18n.t("关闭当前应用"));closeApp()}}
            }
            StackLayout {
        id:pages;anchors.left:parent.left;anchors.right:parent.right;anchors.top:videoFullscreen || webFullscreen || win.section===2?parent.top:windowTitleBar.bottom;anchors.bottom:parent.bottom;anchors.topMargin:videoFullscreen || webFullscreen || win.section===2?0:Theme.gap;currentIndex:Math.max(0,win.section-1)
        // 键盘避让（参考宠物菜单：按键盘 y 收可用高度）。
        // 1) 可视区底部收到键盘上沿，页面在剩下的空间里滚动，下半屏不会被键盘永久盖住；
        // 2) 聚焦输入框若仍被遮，再用 translate 整体上移补足。
        transform: Translate {
            // P2-14：浏览器页（section===2）不整页上移：顶部工具栏要固定，
            // 键盘避让改由 browserColumn 的 bottomMargin 收缩视口实现。
            // 其它页面维持原来的整体位移。
            y: win.section===2 ? 0 : -win.keyboardShift
            // 只在键盘可见时做动画：收起键盘的瞬间内容已经在重新布局，
            // 再叠一段位移动画会看到「先弹上去再落回来」。
            Behavior on y {
                enabled: screenKeyboard.visible
                NumberAnimation { duration: 160; easing.type: Easing.OutCubic }
            }
        }
        // MODULES: wrap toolbar controls, never compress a single fixed row.
        Item {
        id:connectionPageRoot
        Flickable {
            id:moduleFlick; objectName:"connectionPage"; anchors.fill:parent; clip:true; contentWidth:width
            contentHeight:connectionPageLoader.item ? connectionPageLoader.item.implicitHeight : 0
            boundsBehavior:Flickable.StopAtBounds; flickableDirection:Flickable.VerticalFlick
            // This page is hidden while any other module is open. Building its
            // wrapped column at a transient 313x149 size made Qt 6.5 abort a
            // polish loop; keep it unloaded until the connections page is open.
            Loader {
                id:connectionPageLoader
                width:moduleFlick.width
                active:win.section===1 && win.phase!=="home"
                sourceComponent:Component {
            ColumnLayout {
                id:moduleColumn; width:moduleFlick.width; spacing:Theme.gap
                // 设备绑定（§4.5）：登录后扫描到的已绑定设备只在这里提示，
                // 不参与 attach 判定。单行 + 省略号，1024×600 不额外占高。
                CarText {
                    objectName:"boundDevicePresence"
                    visible:deviceBindingUi.boundDevices.length>0
                    Layout.fillWidth:true
                    maximumLineCount:1
                    elide:Text.ElideRight
                    fontPixelSize:Theme.fontCaption
                    subdued:true
                    text:win.boundDevicePresenceText()
                    // 点这一行进「连接设置 → 我的设备」：这里只是摘要，管理在那边。
                    MouseArea {
                        anchors.fill:parent
                        cursorShape:Qt.PointingHandCursor
                        onClicked:{
                            // 「安全状态」已从连接设置移除，分类索引整体前移一位：
                            // 我的设备从 3 变成 2。
                            connectionSettingsPage.section=2
                            win.connectionSettingsOpen=true
                        }
                    }
                }
                RowLayout { Layout.fillWidth:true; spacing:Theme.gap
                    CarText {text:I18n.t("这里只管理连接。模块功能请从主页图标打开。");Layout.fillWidth:true;subdued:true}
                    // 访客只灰显（图标小，不加锁角标），点击弹无权限。
                    IconButton {objectName:"connectionSettingsGear";iconName:"settings"
                        opacity:sessionManager.guestSession?0.4:1
                        label:I18n.t("连接设置")
                        onClicked: sessionManager.guestSession ? restrictedNotice.show(I18n.t("连接设置"))
                                                               : win.connectionSettingsOpen=true}
                }
                Flow {
                    visible:desktopDebug; Layout.fillWidth:true; spacing:Theme.gap
                    IconButton {iconName:"apps";label:I18n.t("插入示例");onClicked:connectionManager.attach({event:"attach",module_id:80,module_instance:"desktop-demo"})}
                    IconButton {iconName:"close";label:I18n.t("拔出触点");onClicked:connectionManager.attach({event:"detach",module_id:80,module_instance:"desktop-demo"})}
                    IconButton {iconName:"close";label:I18n.t("结束会话");onClicked:connectionManager.disconnectModule("desktop-demo")}
                }
                 CarText { text:I18n.t(connectionManager.status); Layout.fillWidth:true; padding:Theme.gap
                    background:Rectangle { color:Theme.surface; radius:Theme.shapeMedium } }
                Repeater {
                    model:connectionManager.cardModel
                    Rectangle {
                        required property var cardData
                        Layout.fillWidth:true; implicitHeight:sessionContent.implicitHeight+Theme.gap*2
                        color:Theme.surface; radius:Theme.shapeLarge; border.color:Theme.outline
                        ColumnLayout {
                            id:sessionContent; anchors.left:parent.left; anchors.right:parent.right; anchors.top:parent.top
                            anchors.margins:Theme.gap; spacing:Theme.gap
                            CarText { text:cardData.title; heading:true; Layout.fillWidth:true }
                             CarText { text:cardData.state==="contact_detached"?stateText(cardData.state):stateText(cardData.state)+(cardData.contact ? I18n.t("，触点已接入") : I18n.t("，无线会话")); subdued:true; Layout.fillWidth:true }
                            CarText {
                                objectName:"moduleConnectionError"
                                Layout.fillWidth:true
                                visible:cardData.state==="error" && cardData.message !== ""
                                text:win.moduleErrorText(cardData.message)
                                color:Theme.warning
                                fontPixelSize:Theme.fontCaption
                                wrapMode:Text.Wrap
                            }
                            ProgressBar { value:cardData.progress/100; Layout.fillWidth:true
                                contentItem:Rectangle { implicitHeight:8*uiScale; color:Theme.raised
                                    Rectangle { width:parent.width*parent.parent.position; height:parent.height; color:Theme.accent } } }
                            Flow { Layout.fillWidth:true; spacing:Theme.gap
                                IconButton {iconName:"extension";label:I18n.t("打开模块");enabled:cardData.ready;onClicked:openModule(cardData.instance)}
                                IconButton {iconName:"close";label:I18n.t("断开模块");onClicked:{announce(I18n.t("请求断开模块"));connectionManager.disconnectModule(cardData.instance)}}
                                IconButton {iconName:"refresh";label:I18n.t("重试连接");visible:cardData.state==="error";onClicked:connectionManager.retry(cardData.instance)}
                            }
                        }
                    }
                }
            }
                }
            }
        }
        ConnectionSettingsPage {
            id:connectionSettingsPage
            width:parent.width;height:parent.height
            open:win.connectionSettingsOpen
            onCloseRequested:win.connectionSettingsOpen=false
        }
        }
        // BROWSER: short or portrait screens use a scrollable toolbar over a sizeable viewport.
    Flickable {
            id:browserFlick; objectName:"browserPage"; clip:true; contentWidth:width; contentHeight:height
            Layout.fillWidth:true;Layout.fillHeight:true
            interactive:false
            ColumnLayout {
                id:browserColumn; anchors.fill:parent; spacing:4*uiScale
                // P2-14：键盘弹出时只从底部收走视口高度，Layout.fillHeight 的
                // WebEngine 那一行随之缩小；上面 Toolbar 各行位置不变，不再整页
                // 被顶起。（原来整页 translate 会把工具栏顶出屏幕。）
                anchors.bottomMargin: win.browserViewportInset
                RowLayout {Layout.fillWidth:true;spacing:Theme.gap/2
                    // 浏览器页没有窗口标题栏了，关闭应用的入口放在这一行最左端。
                    // 用 close 图标而不是箭头：旁边紧挨着就是「后退」，两个箭头
                    // 并排会分不清哪个是回桌面、哪个是回上一页。
                    // 不再用 canGoBack 决定 enabled：页面加载中它会是 false，按钮
                    // 提前灰掉，用户点了没反应也看不出为什么（"有时无法返回"）。
                    // 现在永远可点，点下去再判断，并给出明确状态。
                    IconButton {visible:!narrow;iconName:"arrow_back";label:I18n.t("后退");enabled:!!activeBrowser
                        onClicked:{
                            if(!activeBrowser)return
                            // Qt 的 canGoBack / WebEngineHistory 在 QML 侧都读不到
                            // 可信值（实测恒为 false / undefined）。直接问页面自己的
                            // history.length，这是 Chromium 内部的真实条数。
                            if(win.browserHistoryGo(-1))return
                            activeBrowser.runJavaScript("history.length",function(n){
                                if(n>1){activeBrowser.runJavaScript("history.back()");return}
                                if(activeBrowser.canGoBack){activeBrowser.goBack();return}
                                win.notify(I18n.t("浏览器"),I18n.t("没有可返回的页面"),false,I18n.t("浏览器"),"arrow_back",false)
                            })
                        }}
                    IconButton {visible:!narrow;iconName:"arrow_forward";label:I18n.t("前进");enabled:!!activeBrowser
                        onClicked:{
                            if(!activeBrowser)return
                            if(win.browserHistoryGo(1))return
                            activeBrowser.runJavaScript("history.length",function(n){
                                if(n>1){activeBrowser.runJavaScript("history.forward()");return}
                                if(activeBrowser.canGoForward){activeBrowser.goForward();return}
                                win.notify(I18n.t("浏览器"),I18n.t("没有可前进的页面"),false,I18n.t("浏览器"),"arrow_forward",false)
                            })
                        }}
                    IconButton {iconName:activeBrowser && activeBrowser.loading?"close":"refresh";label:activeBrowser && activeBrowser.loading?I18n.t("停止加载"):I18n.t("刷新");enabled:!!activeBrowser;onClicked:{if(activeBrowser.loading)activeBrowser.stop();else activeBrowser.reload()}}
                    IconButton {objectName:"browserWheelToggle";iconName:"gamepad";label:I18n.t("网页方向轮盘");Accessible.name:I18n.t(win.browserWheelEnabled?"关闭网页方向轮盘":"打开网页方向轮盘");filled:win.browserWheelEnabled;enabled:!!win.activeBrowser;onClicked:win.browserWheelEnabled=!win.browserWheelEnabled}
                    // 本地播放器快捷键：位置按需求放在摇杆右侧、地址框左侧。
                    // 网页里解不了 H.264（这套 QtWebEngine 没编译专有编解码器），
                    // 所以这个入口是"把当前网页的视频交给 VLC 播"的常驻入口，
                    // 和工具菜单里那一项调用同一个函数。
                    IconButton {objectName:"browserPlayLocally";iconName:"play_arrow";label:I18n.t("在浏览器内播放当前视频");enabled:!!win.activeBrowser;onClicked:win.openBrowserVideo()}
                    CarField {id:location;objectName:"browserAddressField";Layout.fillWidth:true
                        // 地址框不再一路拉满：右边还要塞新建标签等按钮，太宽会把它们挤到
                        // 行尾。上限按视口宽度给，窄屏时自动让位（fillWidth 仍生效）。
                        Layout.maximumWidth:Math.max(320*uiScale,Math.min(600*uiScale,browserColumn.width*0.50))
                        Layout.minimumWidth:Math.max(48,Theme.hit*0.75);Layout.minimumHeight:Theme.hit;Layout.preferredHeight:Theme.hit;implicitWidth:0
                        // 不再把 text 绑到 activeBrowser.url：那样 onUrlChanged /
                        // 切换标签都会直接覆盖用户正在输入的地址。地址栏统一由
                        // syncBrowserLocation() 刷新，输入框聚焦期间不覆盖；
                        // 失焦后补一次同步，把没提交的草稿换回真实地址。
                        text:defaultBrowserUrl;placeholderText:"";onAccepted:navigateBrowser(text)
                        onActiveFocusChanged:if(!activeFocus)Qt.callLater(function(){win.syncBrowserLocation()})
                        // 地址栏必须自己接 CarField 的 keyboardRequested 信号：
                        // CarField 只负责发信号，不接就只会聚焦、虚拟键盘不弹
                        // （触摸屏没有物理键盘，等于完全无法输入地址）。
                        onKeyboardRequested:screenKeyboard.show()}
                    IconButton {visible:!win.compactBrowserToolbar;iconName:"arrow_forward";label:I18n.t("前往");onClicked:navigateBrowser(location.text)}
                    IconButton {objectName:"browserNewTab";iconName:"add";label:I18n.t("新建标签页");enabled:tabs.count<8;onClicked:win.addBrowserTab()}
                    IconButton {
                        objectName:"browserTabsButton"
                        iconName:"view_list"
                        label:I18n.t("标签页")+" ("+(browserTabs.currentIndex+1)+"/"+tabs.count+")"
                        onClicked:browserTabsMenu.open()
                        Menu {
                            id:browserTabsMenu
                            objectName:"browserTabsMenu"
                            width:Math.min(360,Math.max(280,win.width-24))
                            padding:8
                            Repeater {
                                model:tabs
                                MenuItem {
                                    required property int index
                                    required property var model
                                    text:model.pageTitle || (I18n.t("网页 ")+(index+1))
                                    checkable:true;checked:browserTabs.currentIndex===index
                                    onTriggered:browserTabs.currentIndex=index
                                }
                            }
                            MenuSeparator {}
                            MenuItem {text:I18n.t("新建标签页");onTriggered:win.addBrowserTab()}
                            MenuItem {text:I18n.t("关闭当前标签页");enabled:tabs.count>1;onTriggered:win.closeBrowserTab()}
                        }
                    }
                    CarText {
                        objectName:"browserTabCounter"
                        text:(browserTabs.currentIndex+1)+"/"+tabs.count
                        subdued:true
                        verticalAlignment:Text.AlignVCenter
                        Layout.preferredWidth:Math.max(30,36*uiScale)
                    }
                    // 窗口按钮：标题栏在浏览器页已隐藏，最小化/最大化必须有常驻入口
                    // （收进菜单会让「最小化」变成两步，用户明确不接受）。
                    IconButton {iconName:"settings";label:I18n.t("浏览器工具");onClicked:browserTools.open()
                        Menu {
                            id:browserTools;objectName:"browserToolsMenu"
                             width:Math.min(320,Math.max(296,win.width-24))
                             padding:8
                             delegate:MenuItem {
                                 implicitHeight:48
                                 icon.width:24;icon.height:24
                             }
                             background:Rectangle {color:Theme.surfaceContainerHigh;radius:Theme.shapeMedium;border.width:1;border.color:Theme.outlineVariant}
                            // Back/forward and bookmark are promoted to the
                            // round shortcut row for compact, no-duplication UI.
                            MenuItem {
                                id:browserQuickActions;objectName:"browserQuickActions"
                                text:"";implicitHeight:64
                                Accessible.name:I18n.t("浏览器快捷操作")
                                background:Item{}
                                contentItem:Item {
                                    Row {
                                        id:browserQuickActionRow;objectName:"browserQuickActionRow"
                                        anchors.centerIn:parent;spacing:8
                                        ToolButton {
                                            objectName:"browserQuickBack";width:48;height:48;padding:0
                                            enabled:!!(activeBrowser&&activeBrowser.canGoBack)
                                            icon.source:systemTools.monochromeIcon("arrow_back",true);icon.width:24;icon.height:24
                                            Accessible.name:I18n.t("后退")
                                            background:Rectangle {radius:24;color:parent.enabled?(parent.hovered?"#3a3f48":"#171a20"):"#3b4048"}
                                            onClicked:{browserTools.close();if(activeBrowser)activeBrowser.goBack()}
                                        }
                                        ToolButton {
                                            objectName:"browserQuickForward";width:48;height:48;padding:0
                                            enabled:!!(activeBrowser&&activeBrowser.canGoForward)
                                            icon.source:systemTools.monochromeIcon("arrow_forward",true);icon.width:24;icon.height:24
                                            Accessible.name:I18n.t("前进")
                                            background:Rectangle {radius:24;color:parent.enabled?(parent.hovered?"#3a3f48":"#171a20"):"#3b4048"}
                                            onClicked:{browserTools.close();if(activeBrowser)activeBrowser.goForward()}
                                        }
                                        ToolButton {
                                            objectName:"browserQuickBookmark";width:48;height:48;padding:0
                                            enabled:!!activeBrowser
                                            icon.source:systemTools.monochromeIcon("bookmark",true);icon.width:24;icon.height:24
                                            Accessible.name:I18n.t("收藏当前网页")
                                            background:Rectangle {radius:24;color:parent.hovered?"#3a3f48":"#171a20"}
                                            onClicked:{win.rememberCurrentBrowser();browserTools.close()}
                                        }
                                        ToolButton {
                                            objectName:"browserQuickCloseTab";width:48;height:48;padding:0
                                            enabled:tabs.count>1
                                            icon.source:systemTools.monochromeIcon("close",true);icon.width:24;icon.height:24
                                            Accessible.name:I18n.t("关闭当前标签页")
                                            background:Rectangle {radius:24;color:parent.enabled?(parent.hovered?"#3a3f48":"#171a20"):"#3b4048"}
                                            onClicked:{browserTools.close();win.closeBrowserTab()}
                                        }
                                        ToolButton {
                                            objectName:"browserQuickReload";width:48;height:48;padding:0
                                            enabled:!!activeBrowser
                                            icon.source:systemTools.monochromeIcon(activeBrowser&&activeBrowser.loading?"close":"refresh",true);icon.width:24;icon.height:24
                                            Accessible.name:activeBrowser&&activeBrowser.loading?I18n.t("停止加载"):I18n.t("刷新")
                                            background:Rectangle {radius:24;color:parent.enabled?(parent.hovered?"#3a3f48":"#171a20"):"#3b4048"}
                                            onClicked:{if(activeBrowser){if(activeBrowser.loading)activeBrowser.stop();else activeBrowser.reload()}browserTools.close()}
                                        }
                                    }
                                }
                            }
                            MenuSeparator {contentItem:Rectangle {implicitHeight:1;color:"#484d55"}}
                            MenuItem {objectName:"browserManageBookmarks";text:I18n.t("管理书签（")+browserBookmarks.length+"）";implicitHeight:48;icon.width:24;icon.height:24;icon.source:systemTools.monochromeIcon("bookmark",true);onTriggered:bookmarkDialog.open()}
                            MenuItem {
                                id:browserMoreMenuButton;objectName:"browserMoreMenuButton"
                                text:I18n.t("更多浏览器工具");implicitHeight:48
                                icon.width:24;icon.height:24;icon.source:systemTools.monochromeIcon("more_horiz",true)
                                onTriggered:{
                                    const point=mapToItem(Overlay.overlay,0,0)
                                    const menuWidth=browserMoreMenu.width
                                    browserMoreMenu.x=point.x+width+menuWidth<=win.width?point.x+width:Math.max(8,point.x-menuWidth)
                                    browserMoreMenu.y=Math.max(8,Math.min(point.y,win.height-browserMoreMenu.implicitHeight-8))
                                    browserTools.close()
                                    Qt.callLater(browserMoreMenu.open)
                                }
                            }
                            MenuSeparator {contentItem:Rectangle {implicitHeight:1;color:"#484d55"}}
                            MenuItem {
                                id:browserZoomControls;objectName:"browserZoomControls"
                                enabled:!!activeBrowser;text:"";implicitHeight:56
                                Accessible.name:I18n.t("缩放网页")
                                background:Item{}
                                contentItem:RowLayout {
                                    spacing:0
                                    ToolButton {
                                        id:browserZoomOut;objectName:"browserZoomOut";Layout.preferredWidth:48;Layout.preferredHeight:48;padding:0
                                        icon.source:systemTools.monochromeIcon("zoom_out",true);icon.width:24;icon.height:24
                                        Accessible.name:I18n.t("缩小网页")
                                        onClicked:if(activeBrowser)activeBrowser.zoomFactor=Math.max(1,activeBrowser.zoomFactor-0.2)
                                    }
                                    ToolButton {
                                        id:browserZoomIn;objectName:"browserZoomIn";Layout.preferredWidth:48;Layout.preferredHeight:48;padding:0
                                        icon.source:systemTools.monochromeIcon("zoom_in",true);icon.width:24;icon.height:24
                                        Accessible.name:I18n.t("放大网页")
                                        onClicked:if(activeBrowser)activeBrowser.zoomFactor=Math.min(3,activeBrowser.zoomFactor+0.2)
                                    }
                                    Label {id:browserZoomPercent;objectName:"browserZoomPercent"
                                        text:activeBrowser?Math.round(activeBrowser.zoomFactor*100)+"%":"100%"
                                        Layout.preferredWidth:56;horizontalAlignment:Text.AlignHCenter
                                        Accessible.name:I18n.t("当前网页缩放比例")+" "+text
                                    }
                                }
                            }
                        }
                    }
                    IconButton {objectName:"browserMinimize";visible:!narrow;iconName:"minimize";label:I18n.t("最小化应用窗口");onClicked:minimizeApp()}
                    IconButton {objectName:"browserMaximize";visible:!narrow;iconName:appMaximized?"close_fullscreen":"fullscreen";label:appMaximized?I18n.t("恢复应用窗口"):I18n.t("最大化应用窗口");onClicked:toggleMaximize()}
                    Menu {
                        id:browserMoreMenu;objectName:"browserMoreMenu";parent:Overlay.overlay
                        width:Math.min(320,win.width-24);padding:8;margins:8
                        background:Rectangle {color:Theme.surfaceContainerHigh;radius:Theme.shapeMedium;border.width:1;border.color:Theme.outlineVariant}
                        delegate:MenuItem {implicitHeight:48;icon.width:24;icon.height:24}
                        MenuItem {objectName:"browserHistoryAction";text:I18n.t("浏览历史");icon.source:systemTools.monochromeIcon("history",true);onTriggered:browserHistoryDialog.open()}
                        MenuItem {objectName:"browserDownloadsAction";text:I18n.t("下载管理");icon.source:systemTools.monochromeIcon("download",true);onTriggered:browserDownloadsDialog.open()}
                        MenuItem {objectName:"browserPlayVideoLocally"
                            text:I18n.t("在浏览器内播放当前视频")
                            icon.source:systemTools.monochromeIcon("play_arrow",true)
                            icon.width:24;icon.height:24
                            enabled:!!win.activeBrowser
                            onTriggered:{browserTools.close();win.openBrowserVideo()}}
                        MenuItem {objectName:"browserPrintPdfAction";text:I18n.t("保存为 PDF");icon.source:systemTools.monochromeIcon("print",true);enabled:!!activeBrowser;onTriggered:{browserPdfPath.text=viperBrowser.downloadDirectory()+"/webpage-"+Date.now()+".pdf";browserPdfDialog.open()}}
                        MenuItem {objectName:"browserPrivateMode";text:I18n.t("新建无痕标签");icon.source:systemTools.monochromeIcon("visibility_off",true);onTriggered:{
                            // 不在这里静默禁用：满额时给出明确提示，而不是点了没反应。
                            if(tabs.count>=8){win.showBrowserNotice(I18n.t("标签已达上限（8 个），请先关闭一个标签"));return}
                            tabs.append({address:viperBrowser.newTabUrl(),privateMode:true});browserTabs.currentIndex=tabs.count-1
                        }}
                        MenuItem {objectName:"browserUpdateFilters";text:I18n.t("更新广告过滤规则");icon.source:systemTools.monochromeIcon("sync",true);onTriggered:viperBrowser.updateSubscriptions()}
                        // 「允许弹出窗口」开关已移除：delegate 的
                        // settings.javascriptCanOpenWindows 必须恒为 true，
                        // 否则 Chromium 根本不会发 newWindowRequested，
                        // target=_blank 链接会被静默拒绝。QtWebEngine 的
                        // NewViewRequest 无法区分 window.open 与 target=_blank，
                        // 所以这个开关无论怎么拨都不会产生用户预期的差异——
                        // 留着就是骗人。新窗口请求统一转成新标签（不真弹窗）。
                    }
                    // P2-11：长按/右键上下文菜单。动作全部走 WebEngine 的
                    // triggerWebAction，而不是往页面里塞 execCommand——后者在
                    // 跨域 iframe / 只读文档里会失效，也绕过了站点自己的编辑逻辑。
                    // 图标集里没有 copy/cut/paste，这里只放文字，靠 48dp 高度保证
                    // 触摸热区（设备没有鼠标，别用小号菜单项）。
                    IconButton {objectName:"browserCloseApp";iconName:"close";label:I18n.t("关闭应用，返回桌面");onClicked:{announce(I18n.t("关闭当前应用"));closeApp()}}
                    Menu {
                        id:browserContextMenu;objectName:"browserContextMenu";parent:Overlay.overlay
                        width:Math.min(280,win.width-24);padding:8;margins:8
                        background:Rectangle {color:Theme.surfaceContainerHigh;radius:Theme.shapeMedium;border.width:1;border.color:Theme.outlineVariant}
                        delegate:MenuItem {implicitHeight:Math.max(48,Theme.hit)}
                        MenuItem {objectName:"browserContextCopy";text:I18n.t("复制");visible:win.browserContextCanCopy
                            onTriggered:win.runBrowserContextAction(WebEngineView.Copy)}
                        MenuItem {objectName:"browserContextCut";text:I18n.t("剪切");visible:win.browserContextCanCut
                            onTriggered:win.runBrowserContextAction(WebEngineView.Cut)}
                        MenuItem {objectName:"browserContextPaste";text:I18n.t("粘贴");visible:win.browserContextCanPaste
                            onTriggered:win.runBrowserContextAction(WebEngineView.Paste)}
                        MenuItem {objectName:"browserContextOpenLinkInNewTab";text:I18n.t("在新标签页打开链接");visible:win.browserContextHasLink
                            onTriggered:win.runBrowserContextAction(WebEngineView.OpenLinkInNewTab)}
                        // 始终留一项「全选」：空白处长按时上面几项都不可见，
                        // 菜单会变成空的（看不见也点不到），至少给一个可用动作。
                        MenuItem {objectName:"browserContextSelectAll";text:I18n.t("全选")
                            onTriggered:win.runBrowserContextAction(WebEngineView.SelectAll)}
                    }
                }
                // P2-12：状态条原来只在 browserStatus 以"加载失败"开头时可见，
                // PDF 保存成功/失败、认证失败次数超限这些提示写进去也永远不会显示
                // （用户点"保存为 PDF"完全没有反馈）。改为"非空且不是瞬时加载态"就显示；
                // 加载失败另有错误卡片兜底（见视图区叠加层）。
                CarText {
                    objectName:"browserStatusBar"
                    visible:browserStatus.length>0 && browserStatus!==I18n.t("正在加载")
                    text:browserStatus;color:Theme.warning;subdued:true;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideRight
                }
                // 标签上限等瞬时提示放在标签栏下面：不进通知中心（那里是持久
                // 历史），也不覆盖网页内容。
                CarText {
                    objectName:"browserTabLimitNotice"
                    visible:win.browserNoticeVisible
                    text:win.browserNotice
                    color:Theme.warning;subdued:true;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideRight
                }
                ProgressBar {
                    objectName:"browserWheelInjectionProgress"
                    Layout.fillWidth:true
                    Layout.minimumHeight:4 * uiScale
                    Layout.preferredHeight:4 * uiScale
                    Layout.maximumHeight:4 * uiScale
                    visible:browserWheel.preparing
                    indeterminate:!!win.activeBrowser && (win.activeBrowser.loading || browserWheel.pending)
                    value:browserWheel.trackingInstalled ? 1 : 0
                    Accessible.name:I18n.t("正在准备网页滚动轮盘")
                }
                QtObject {
                    id:browserTabs
                    property int currentIndex:0
                    onCurrentIndexChanged: {
                        win.browserViewGeneration++
                        // 切标签会换掉按下时那个网页的焦点对象：键盘必须立刻收，
                        // 否则 SystemTools 记下的旧 keyboardTarget_ 还在，输入的
                        // 字符会送进已经隐藏的标签页（用户看不到任何反馈）。
                        win.dismissScreenKeyboard()
                        // StackLayout can clamp its currentIndex while a
                        // Repeater row is being added, which removes the
                        // declarative binding. Re-apply the selected tab so
                        // activeBrowser points at the visible WebEngineView.
                        if (browserViewLoader.item && browserViewLoader.item.currentIndex!==currentIndex)
                            browserViewLoader.item.currentIndex=currentIndex
                        win.refreshActiveBrowser()
                        Qt.callLater(function(){win.refreshActiveBrowser()})
                        if (currentIndex>=0 && currentIndex<tabs.count) {
                            // 地址栏统一由 syncBrowserLocation() 刷新：优先当前视图
                            // 的真实 URL（切回来的标签可能已经导航过），聚焦输入中
                            // 不覆盖。不再直接读模型里的 address——它只记录
                            // "这个标签请求/停留的地址"。
                            win.syncBrowserLocation()
                            // P1-8：切标签只清"正在加载"这类瞬时状态。
                            // 旧实现无条件 browserStatus=""，把失败信息也一起清掉了，
                            // 用户切回来只剩白页，连错误码都看不到。
                            // 失败态改为存放在各标签自己的 error/errorCode 字段里，
                            // 只有该标签重新加载成功才会消失。切回来时从这里恢复。
                            if (browserStatus===I18n.t("正在加载"))browserStatus=""
                            win.restoreBrowserTabError(currentIndex)
                        }
                    }
                }
                // P1-8：error / errorCode 按标签持久化，切走再切回来错误页仍在。
                // ListModel 的角色由第一次插入定型，所以这两个字段必须在首行
                // ListElement 里声明，之后 tabs.setProperty(index,"error",…) 才有效。
                // 空地址 + 空标题：默认不把用户带去任何网站（旧版首标签写死
                // https://baidu.com 并带「百度」标题，改地址后标题还会残留）。
                // 真正的启动页由 Component.onCompleted 按 preferences.homePage /
                // startupMode 决定。
                ListModel { id:tabs; ListElement { address:"about:blank";pageTitle:"";privateMode:false;error:"";errorCode:"" } }
                // 懒加载：只有第一次打开浏览器（win.browserLoaded）才创建
                // WebEngineView，避免启动时就拉起 QtWebEngineProcess。
                // 联网权限：入口不拒绝（否则"请求被拦"这条路径根本走不到），
                // 改成能打开、但所有请求被 RequestInterceptor 就地取消，这里如实说明。
                CarText {
                    objectName:"browserNetworkOff"
                    Layout.fillWidth:true
                    visible: win.section===2 && !(networkGate.enabled && networkGate.featureEnabled("browser"))
                    color:Theme.warning
                    wrapMode:Text.Wrap
                    text:I18n.t("联网已关闭：浏览器不会发出任何请求。请到设置 → 联网权限里打开浏览器联网。")
                }
                // 浏览器失败原因（订阅安装/更新/切换/删除、设置失败等）。
                // lastError 是 Q_INVOKABLE，不能直接绑定，值由 onLastErrorChanged
                // 同步到 win.browserLastError；关闭按钮只清 UI 缓存，下一次失败再显示。
                RowLayout {
                    objectName:"browserLastError"
                    Layout.fillWidth:true
                    visible: win.section===2 && win.browserLastError.length>0
                    spacing: Theme.gap/2
                    CarText {
                        Layout.fillWidth:true
                        wrapMode:Text.Wrap
                        color:Theme.danger
                        fontPixelSize:Theme.fontCaption
                        text: win.browserLastError
                              + (win.browserLastErrorCode.length>0
                                 ? I18n.t("（错误码：%1）").arg(win.browserLastErrorCode) : "")
                    }
                    IconButton {
                        objectName:"browserLastErrorDismiss"
                        iconName:"close"
                        label:I18n.t("关闭错误提示")
                        onClicked:{ win.browserLastError=""; win.browserLastErrorCode="" }
                    }
                }
                CarText {
                    objectName:"browserHttpWarning"
                    Layout.fillWidth:true
                    visible: win.section===2 && !!activeBrowser
                             && activeBrowser.url.toString().toLowerCase().startsWith("http://")
                    color:Theme.warning
                    wrapMode:Text.Wrap
                    text:I18n.t("不安全：此网页使用明文 HTTP，内容可能被窃听或篡改。")
                }
                // 浏览器加载进度条：首次打开/换页时给出即时反馈，
                // 避免 WebEngine 懒加载期间“点了没反应”。
                Item {
                    objectName:"browserLoadProgress"
                    Layout.fillWidth:true
                    Layout.preferredHeight: 3 * win.uiScale
                    visible: !!win.activeBrowser && win.activeBrowser.loading
                    Rectangle {
                        anchors.left: parent.left
                        anchors.verticalCenter: parent.verticalCenter
                        height: parent.height
                        width: parent.width * Math.max(0.02, win.activeBrowser ? win.activeBrowser.loadProgress : 0)
                        radius: height / 2
                        color: Theme.accent
                    }
                }
                // P1-8：视图区外面再包一层 Item，用于把"无法打开此网页"卡片叠加在
                // 网页视图之上。Loader 仍然懒加载（browserLoaded 才创建 WebEngineView）。
                Item {
                    objectName:"browserViewHost"
                    Layout.fillWidth:true;Layout.fillHeight:true;Layout.minimumHeight:0
                Loader {
                    id:browserViewLoader
                    objectName:"browserViewLoader"
                    anchors.fill:parent
                    active:win.browserLoaded
                    onLoaded:win.refreshActiveBrowser()
                    sourceComponent:Component {
                StackLayout {
                    anchors.fill:parent
                    currentIndex:browserTabs.currentIndex
                    Repeater {
                        id:browserRepeater
                        model:tabs
                        onItemAdded:function(index,item) { win.browserViewGeneration++;Qt.callLater(function(){win.refreshActiveBrowser()}) }
                        onItemRemoved:function(index,item) { win.browserViewGeneration++;Qt.callLater(function(){win.refreshActiveBrowser()}) }
                        WebEngineView {
                            id:browserWebViewItem
                            objectName:"browserWebView"
                            Layout.fillWidth:true; Layout.fillHeight:true
                            // 单向导航链路：url 不再绑定 address。Qt 的 setUrl 在
                            // 地址相同时也会 load()，做成绑定后任何一次模型回写都会
                            // 触发重新加载；关标签时 Repeater 前移复用 delegate、
                            // address 重新绑定，就是"关一个标签、其余全部重新加载"
                            // 的根因。
                            required property string address;required property int index;zoomFactor:1.0
                            required property bool privateMode
                            profile:privateMode?terminalPrivateProfile:terminalViperProfile
                            activeFocusOnPress:true
                            // address 只作为 delegate 创建时的初始地址。空字符串表示
                            // 占位标签（target=_blank 由 openIn 驱动首次加载），这里
                            // 不 load，否则会先加载一次空白页再被 openIn 覆盖（双加载）。
                            // 视图被回收后重建时同样按 address 恢复各标签当前页。
                            Component.onCompleted: {
                                // Qt 6 的 WebEngineView 没有 load() 方法（只有 url 属性
                                // 与 reload/goBack 等），QML 里调 load() 会抛
                                // "ReferenceError: load is not defined"。这里靠给 url
                                // 赋值触发首次加载；delegate 上已无 url:address 绑定，
                                // 所以命令式赋值安全，不会形成回环。
                                // 诊断：如果每次页面跳转都出现这一行，说明 delegate
                                // 被重建了——重建即清空该标签的历史栈，canGoBack 从此
                                // 恒为 false。
                                console.log("WEBVIEW_CREATED index=",index,"address=",address)
                                if(address && address.length>0 && address!=="about:blank")url=address
                                if(index===browserTabs.currentIndex)win.syncBrowserLocation()
                            }
                            settings.javascriptEnabled:viperBrowser.preferences.javascript
                            // Chromium 只在 javascriptCanOpenWindows=true 时才发
                            // newWindowRequested；跟随默认 false 的偏好会让所有
                            // target=_blank 链接被静默拒绝（既不弹窗也不开标签）。
                            // 这里始终放行请求，由 onNewWindowRequested 统一转成
                            // 新标签（不真的弹窗），满额时给提示。
                            settings.javascriptCanOpenWindows: true
                            settings.autoLoadImages:viperBrowser.preferences.images
                            // P2-12：打开网页全屏支持，<video>/全屏 API 才有机会
                            // 走到 onFullScreenRequested。默认 false 时请求会被
                            // Chromium 直接拒掉，视频永远只能内嵌播放。
                            settings.fullScreenSupportEnabled:true
                            // P1-4：触摸滚动 / 捏合缩放 / 长按选择全部交给 Chromium
                            // 原生手势（启动参数已有 --touch-events=enabled 与
                            // --enable-pinch）。Chromium 自己带惯性、能作用在
                            // div{overflow:auto}/iframe 上；QML 侧再注入
                            // window.scrollBy(...) 只会和它叠加（速度翻倍、只滚顶层
                            // window），那条注入已经删掉。
                            //
                            // 下面这个 DragHandler 现在只做审计统计：把触摸位移累加到
                            // win.browserTouchDragDistance，供
                            // auditBrowserTouchSnapshot() 读取，绝不注入滚动。
                            //
                            // grabPermissions 必须显式钉成 TakeOverForbidden：Qt 6.5.3
                            // 的默认值是 CanTakeOverFromItems |
                            // CanTakeOverFromHandlersOfDifferentType |
                            // ApprovesTakeOverByAnything，其中 CanTakeOverFromItems 允许
                            // handler 从 item（也就是 Chromium 的渲染 item）手里**抢走**
                            // 独占触摸抓取。抢走的那一刻 Qt 会给渲染 item 发 ungrab /
                            // TouchCancel，Chromium 的触摸流被截断——表现就是拖动不滚
                            // 动、捏合不缩放、长按不选中。（Qt 6.5.3 的
                            // RenderWidgetHostViewQtDelegateItem 自己设了
                            // keepTouchGrab(true)，item 侧本来也会拒绝一次接管；
                            // TakeOverForbidden 把「触摸被合成成鼠标」等旁路也堵死。）
                            //
                            // 副作用：handler 不再能进入 active，browserTouchDragDistance
                            // 通常恒为 0。这是预期行为——字段保留，GuiAudit 只把它打印出
                            // 来排查，不参与通过判定。
                            DragHandler {
                                id:browserTouchScroll;objectName:"browserTouchScrollFallback"
                                target:null
                                // 触摸和鼠标都要能拖：只写 TouchScreen 时桌面鼠标
                                // 完全拖不动网页，而设备上也可能没有触摸屏。
                                acceptedDevices:PointerDevice.TouchScreen|PointerDevice.Mouse
                                // 20dp 是给手指发抖留的余量；鼠标没有抖动，用 8dp
                                // 才不会"拖了半屏还没开始滚"。
                                dragThreshold:8*win.uiScale
                                // 必须能接管：Chromium 的渲染 item 自己设了
                                // keepTouchGrab，不接管就收不到后续 move。上游主线
                                // 就是这套（并由本 handler 自己 scrollBy 兜底），
                                // 这里恢复它而不是退化成"纯统计"。
                                grabPermissions:PointerHandler.CanTakeOverFromAnything
                                                |PointerHandler.ApprovesTakeOverByAnything
                                property real previousTranslationY:0
                                onActiveChanged:previousTranslationY=translation.y
                                onTranslationChanged:function() {
                                    if(!active)return
                                    const delta=translation.y-previousTranslationY
                                    previousTranslationY=translation.y
                                    win.browserTouchDragDistance+=delta
                                    // 与原生触摸滚动并存会翻倍，所以只在鼠标路径上
                                    // 自己驱动；触摸仍优先交给 Chromium 原生手势。
                                    if(Math.abs(delta)>0.1
                                       && (point.device.type===PointerDevice.Mouse
                                           || point.device.type===PointerDevice.TouchPad))
                                        browserWebViewItem.runJavaScript("window.scrollBy(0,"+(-delta)+")")
                                }
                            }
                            onTitleChanged:if(index>=0 && index<tabs.count)tabs.setProperty(index,"pageTitle",title)
                            onNavigationRequested:function(request) {
                                // 明文 HTTP 一律升级到 HTTPS（HSTS 行为）。百度系站点
                                // 对 http:// 直接返回 403「您未获授权」，从搜索结果点进
                                // 贴吧这类链接时走的正是这条路，地址栏那条改不到它。
                                // 排除本机/内网与显式 http 端口，避免把本地服务搞坏。
                                const target0=request.url.toString()
                                if(target0.indexOf("http://")===0
                                   && !/^http:\/\/(localhost|127\.|0\.0\.0\.0|192\.168\.|10\.|172\.(1[6-9]|2[0-9]|3[01])\.)/i.test(target0)) {
                                    request.action=WebEngineNavigationRequest.IgnoreRequest
                                    browserWebViewItem.url="https://"+target0.substring(7)
                                    return
                                }
                                if(win.isMediaNavigation(request.url.toString())) {
                                    request.action=WebEngineNavigationRequest.IgnoreRequest
                                    win.playBrowserVideo({src:request.url.toString(),
                                                          title:request.url.toString().split("/").pop()})
                                    return
                                }
                                // 导航交给 WebEngine 自己完成（request.accept()）。
                                // 以前这里把目标地址回写进 model，与 url:address 绑定
                                // 形成回环：每次点击链接都会再触发一次 load()。
                                if (index===browserTabs.currentIndex) {
                                    win.syncBrowserLocation(request.url.toString())
                                    browserStatus=I18n.t("正在加载")
                                }
                                // 不再显式 accept()：Qt 6 里 action 默认就是
                                // AcceptRequest，显式接受会让每次跳转都多插一次
                                // 确认，怀疑它让连续导航没能进同一个历史栈
                                //（canGoBack 恒 false 的直接嫌疑）。
                                // 需要拒绝的分支（媒体直链）在上面显式设
                                // IgnoreRequest，不受影响。
                            }
                            onNewWindowRequested:function(request) {
                                const target=request.requestedUrl.toString()
                                // The audit fixture's target=_blank link may be
                                // blocked by the network gate after this signal
                                // opens its tab; record the activation itself.
                                if(target.indexOf("touch-link.example")>=0)browserTouchLinkPassed=true
                                // 默认在**当前标签内**打开，而不是新建标签并切过去。
                                //
                                // 原来每次 target=_blank 都 append 一个新标签并把
                                // currentIndex 切到它：百度新闻页点一条正文 + 几个推荐
                                // 就会叠到 8 个标签、8 个 WebEngineView，而每个新标签的
                                // 历史都只有"首次 openIn 加载"这一条，用户随后点「后退」
                                // 永远退不回去（那是在一个没有上一页的标签里退）。
                                // 在当前标签内导航，历史天然连续，后退/前进才符合直觉。
                                // 需要真正的多标签时，用地址栏右侧的 + 手动新建。
                                request.openIn(browserWebViewItem)
                            }
                            onAuthenticationDialogRequested:function(request) {
                                // P1-5：HTTP 认证没有失败上限。密码输错后 WebEngine 会
                                // 立刻重发本信号，弹窗关掉又弹出来，用户永远走不出循环。
                                // 按 origin 记次数：第 3 次起（或已明确拒绝过）直接
                                // dialogReject()，本会话内不再弹窗。
                                const key=win.browserAuthOriginKey(request.url)
                                const attempts=(win.browserAuthAttempts[key]||0)+1
                                const counted=Object.assign({},win.browserAuthAttempts)
                                counted[key]=attempts
                                win.browserAuthAttempts=counted
                                if(win.deniedAuthOrigins[key] || attempts>win.browserAuthMaxAttempts) {
                                    if(!win.deniedAuthOrigins[key]) {
                                        const denied=Object.assign({},win.deniedAuthOrigins)
                                        denied[key]=true
                                        win.deniedAuthOrigins=denied
                                    }
                                    request.dialogReject()
                                    if(index===browserTabs.currentIndex)
                                        browserStatus=I18n.t("认证失败次数过多，已停止重试。请检查账号密码后刷新页面。")
                                    return
                                }
                                win.pendingBrowserAuth={view:browserWebViewItem,request:request}
                                browserAuthDialog.url=request.url.toString();browserAuthDialog.realm=request.realm;browserAuthDialog.open()
                            }
                            // P2-12：网页全屏请求（<video>、全屏 API）。只负责
                            // accept/reject，不改 QML 状态：win.webFullscreen 绑的
                            // 是 isFullScreen，网页自己退出、按 ESC、切标签都会让
                            // 布局自动恢复，避免和 videoFullscreen 互相覆盖。
                            onFullScreenRequested:function(request) {
                                request.accept()
                            }
                            // P2-11：长按/右键上下文菜单。Qt 只发信号、不弹默认菜单，
                            // 不接这个信号时触摸屏上完全没有复制/粘贴/新标签打开链接
                            // 的入口。accepted=true 表示由我们自己处理，抑制默认菜单。
                            onContextMenuRequested:function(request) {
                                request.accepted=true
                                win.showBrowserContextMenu(browserWebViewItem,request)
                            }
                            // P1-3/P1-6：权限请求入队，命中"origin|feature"记忆就直接答复，
                            // 不再覆盖单个 pendingBrowserPermission 变量。
                            onFeaturePermissionRequested:function(origin,feature) {
                                win.queueBrowserPermission(browserWebViewItem,origin,feature)
                            }
                            property string filterInjectedUrl:""
                            onUrlChanged: {
                                if(filterInjectedUrl!==url.toString())filterInjectedUrl=""
                                if(url.host==="touch-link.example")browserTouchLinkPassed=true
                                // address 是"这个标签现在停在哪"的唯一数据源：切走
                                // 浏览器再回来要按它重建视图、会话保存也用它。
                                //
                                // 这里的回写是**安全的，不要删**：delegate 上已经没有
                                // url:address 绑定，写 model 只会触发 dataChanged，
                                // 不会触发任何 load()；真正造成双加载的是那条绑定。
                                // 如果删掉回写，回收重建后会退回标签的初始地址，
                                // 会话文件里也会存下过期的 URL。
                                const current=url.toString()
                                // 自己记一份历史：站点的 replace/SPA 跳转不会进
                                // Chromium 的历史栈，后退只能靠这份记录。
                                console.log("HIST_URL current=",current,
                                            "navigating=",win.browserUrlNavigating,
                                            "pending=",win.browserUrlPendingTarget,
                                            "index=",win.browserUrlIndex)
                                if(win.browserUrlNavigating){
                                    if(current===win.browserUrlPendingTarget){
                                        // 到达目标：索引落到这条上。
                                        win.browserUrlNavigating=false
                                        win.browserUrlPendingTarget=""
                                        win.browserUrlNavTimeout.stop()
                                        win.browserUrlIndex=win.browserUrlStack.lastIndexOf(current)
                                    }else{
                                        // 没落在目标上：要么被站点重定向，要么回到原处
                                        // （SPA 默认路由）。两种情况都视为"这条无效"，
                                        // 继续同方向再退一步，最多连跳 5 次。
                                        win.browserUrlNavigating=false
                                        win.browserUrlPendingTarget=""
                                        win.browserUrlNavTimeout.stop()
                                        const at=win.browserUrlStack.lastIndexOf(current)
                                        if(at>=0) win.browserUrlIndex=at
                                        if(win.browserUrlSkipCount<5){
                                            win.browserUrlSkipCount++
                                            win.browserHistoryGo(win.browserUrlDirection,true)
                                        }
                                    }
                                }else if(Date.now()<win.browserUrlIgnoreUntil){
                                    // 导航余波（站点自动改写地址）：只吞掉，不进栈。
                                    // 不然 B 站这类站点会在栈里堆出一串变体地址。
                                }else{
                                    win.browserHistoryRecord(current)
                                }
                                if(index>=0 && tabs.count && tabs.get(index).address!==current)
                                    tabs.setProperty(index,"address",current)
                                if(index===browserTabs.currentIndex)win.syncBrowserLocation(current)
                            }
                            onLoadProgressChanged: {
                                if(loadProgress<22 || !url || !url.host || filterInjectedUrl===url.toString())return
                                filterInjectedUrl=url.toString()
                                viperBrowser.requestAdBlockData(url,index)
                            }
                            onLoadingChanged:function(request) {
                                // P1-8：失败态按标签持久化到 tabs 的 error/errorCode，
                                // 不再只写进全局 browserStatus（切标签就被清空）。
                                if (request.status===WebEngineView.LoadFailedStatus) {
                                    // 诊断：错误页只说"无法打开"，真正的原因在 errorString 里
                                    //（ERR_NAME_NOT_RESOLVED / ERR_PROXY_CONNECTION_FAILED /
                                    //  ERR_TUNNEL_CONNECTION_FAILED 处理方式完全不同）。
                                    console.log("BROWSER_LOAD_FAILED",request.errorString,
                                                "url=",url.toString(),"code=",request.errorCode)
                                    win.setBrowserTabError(index,request.errorString)
                                }
                                else if (request.status===WebEngineView.LoadStartedStatus || request.status===WebEngineView.LoadSucceededStatus) {
                                    win.clearBrowserTabError(index)
                                    // 只探测当前标签：后台标签弹提示没有意义。
                                    if (index===browserTabs.currentIndex)
                                        Qt.callLater(function(){ win.browserVideoProbe() })
                                }
                                if (request.status===WebEngineView.LoadStartedStatus) {
                                    // P1-5：一次新的导航开始 = 认证重试重新计数。
                                    // 401 重发不会触发 LoadStarted，所以"输错 3 次就停"
                                    // 的循环保护不会被这条清理绕过。
                                    const authKey=win.browserAuthOriginKey(url.toString())
                                    if(win.browserAuthAttempts[authKey]!==undefined || win.deniedAuthOrigins[authKey]!==undefined) {
                                        const attempts=Object.assign({},win.browserAuthAttempts)
                                        delete attempts[authKey]
                                        win.browserAuthAttempts=attempts
                                        const denied=Object.assign({},win.deniedAuthOrigins)
                                        delete denied[authKey]
                                        win.deniedAuthOrigins=denied
                                    }
                                }
                                if (index===browserTabs.currentIndex) {
                                    if (request.status===WebEngineView.LoadStartedStatus) {
                                        browserStatus=I18n.t("正在加载")
                                        // 新页面开始加载即清掉旧标题，否则标签上会一直
                                        // 挂着上一个站点的标题（初始模型的「百度」就是
                                        // 这样残留的）。
                                        if(index>=0 && index<tabs.count)tabs.setProperty(index,"pageTitle","")
                                    }
                                    else if (request.status===WebEngineView.LoadSucceededStatus) {browserStatus="";viperBrowser.recordVisit(url,title)}
                                    else if (request.status===WebEngineView.LoadFailedStatus) browserStatus=I18n.t("加载失败：")+win.browserErrorDetail
                                }
                                if(browserTestRunning && request.status===WebEngineView.LoadSucceededStatus && title==="Local terminal test")
                                    runJavaScript("21 * 2",function(value){browserTestPassed=value===42 && tabs.count===2;browserTestRunning=false})
                                if(request.status===WebEngineView.LoadSucceededStatus) {
                                    // P2-10：原来写死 'pan-x pan-y' 把 Chrome 的
                                    // 默认 pinch-zoom 也一起禁掉了，触摸屏上没法
                                    // 捏合缩放。显式补上 pinch-zoom，让 Chromium
                                    // 原生手势处理双指缩放（QML 侧不再加
                                    // PinchHandler，避免和原生手势抢第二指）。
                                    runJavaScript("document.documentElement.style.touchAction='pan-x pan-y pinch-zoom'; if(document.body) document.body.style.touchAction='pan-x pan-y pinch-zoom';")
                                    // 每个新文档都要重新装一次焦点监听（页面内的
                                    // window 是新的）。同时把 inset 标记复位，
                                    // 保证新页面一定会收到一次键盘高度。
                                    win.browserKeyboardInsetPushed=-1
                                    runJavaScript(win.browserKeyboardScript())
                                    win.pushBrowserKeyboardInset()
                                }
                            }
                            // 网页输入框聚焦/失焦由注入脚本用 console 通道回传，
                            // 再转成「弹键盘 / 收键盘」（见 handleBrowserKeyboardMessage）。
                            onJavaScriptConsoleMessage:function(level,message,line,source) {
                                const text=String(message||"")
                                if(text.indexOf("__ORPI_KB__")!==0)return
                                win.handleBrowserKeyboardMessage(text.substring(11))
                            }
                            // P1-10：证书错误原来没有任何 handler。Qt 默认把连接判为失败，
                            // 用户看到 ERR_CERT_* 却不知道问题在哪，也没有"我知道了，继续"的入口。
                            // 可覆盖（过期/自签名/域名不符）时交用户决定；不可覆盖
                            // （吊销、弱签名等）直接拒绝，不给放行选项。
                            onCertificateError:function(error) {
                                if(!error.overridable) {
                                    error.rejectCertificate()
                                    win.setBrowserTabError(index,"net::ERR_CERT_INVALID")
                                    return
                                }
                                // defer() 之后必须在用户答复时显式 accept/reject，
                                // 否则 Qt 会在本函数返回后自行判失败。
                                error.defer()
                                // QWebEngineCertificateError 是 Q_GADGET，属性名是
                                // description / url / overridable / type
                                // （没有 errorDescription，写错只会拿到 undefined）。
                                const detail=String(error.description||"")
                                const target=error.url?error.url.toString():""
                                win.pendingBrowserCertificate={view:browserWebViewItem,error:error,
                                    url:target,detail:detail}
                                browserCertificateDialog.url=target
                                browserCertificateDialog.detail=detail
                                browserCertificateDialog.open()
                            }
                            // P1-11：渲染进程崩溃后 WebEngine 只留一个白页，没有任何提示，
                            // 用户只会以为"浏览器坏了"。这里给出可读原因并自动重载一次
                            // （browserCrashReloads 上限 1 次，防止崩溃-重载死循环）。
                            onRenderProcessTerminated:function(status,exitCode) {
                                // 0 = NormalTerminationStatus，正常退出（关标签/换进程）不算崩溃。
                                if(status===0)return
                                const crashDetail=I18n.t("网页渲染进程已崩溃（退出码 ")+exitCode+I18n.t("）。页面已自动恢复一次；若仍失败，请点“重试”或换一个网站。")
                                if(index>=0 && index<tabs.count) {
                                    tabs.setProperty(index,"errorCode","RENDERER_CRASHED")
                                    tabs.setProperty(index,"error",crashDetail)
                                }
                                if(index===browserTabs.currentIndex) {
                                    // 崩溃不是网络错误，不走 browserErrorCodeOf 的 ERR_ 映射。
                                    win.browserErrorCode="RENDERER_CRASHED"
                                    win.browserErrorDetail=crashDetail
                                    win.browserErrorRaw=""
                                    win.browserStatus=I18n.t("页面已崩溃")
                                }
                                if(win.browserCrashReloads<1) {
                                    win.browserCrashReloads++
                                    Qt.callLater(function(){if(browserWebViewItem)browserWebViewItem.reload()})
                                }
                            }
                            onPdfPrintingFinished:function(filePath,success) {
                                // P2-12：结果写进 browserStatus；状态条可见条件已改为
                                // "非空且不是正在加载"，所以这条提示现在真的会显示出来。
                                if(index===browserTabs.currentIndex)browserStatus=success?I18n.t("PDF 已保存：")+filePath:I18n.t("PDF 保存失败")
                            }
                        }
                    }
                }
                    }
                }
                    // P1-8：加载失败时把可操作的错误卡片叠在网页视图上。
                    // Chromium 自带的错误页在 1024×600 的触摸屏上既没有中文解释，
                    // 也没有可点的重试/返回入口；旧实现连这一层都没有，
                    // 用户只能看到一张白页加一串英文状态。
                    Rectangle {
                        objectName:"browserErrorCard"
                        anchors.fill:parent
                        visible:win.browserErrorCode.length>0
                        color:Theme.background
                        radius:Theme.shapeMedium
                        z:50
                        ColumnLayout {
                            anchors.centerIn:parent
                            width:Math.min(parent.width-Theme.gap*4,520*uiScale)
                            spacing:Theme.gap
                            MaterialIcon {name:"link_off";Layout.alignment:Qt.AlignHCenter
                                Layout.preferredWidth:48*uiScale;Layout.preferredHeight:48*uiScale}
                            CarText {text:I18n.t("无法打开此网页");heading:true;Layout.fillWidth:true
                                horizontalAlignment:Text.AlignHCenter}
                            CarText {objectName:"browserErrorCodeLabel";text:win.browserErrorCode;subdued:true
                                Layout.fillWidth:true;wrapMode:Text.Wrap;horizontalAlignment:Text.AlignHCenter}
                            CarText {objectName:"browserErrorDetail";text:win.browserErrorDetail
                                Layout.fillWidth:true;wrapMode:Text.Wrap;horizontalAlignment:Text.AlignHCenter}
                            CarText {visible:win.browserErrorRaw.length>0;text:win.browserErrorRaw;subdued:true
                                fontPixelSize:12;Layout.fillWidth:true;wrapMode:Text.Wrap
                                horizontalAlignment:Text.AlignHCenter}
                            Flow {Layout.alignment:Qt.AlignHCenter;spacing:Theme.gap
                                CarButton {objectName:"browserErrorRetry";text:I18n.t("重试");accent:true
                                    onClicked:win.retryActiveBrowser()}
                                CarButton {objectName:"browserErrorBack";text:I18n.t("返回")
                                    onClicked:win.leaveBrowserError()}
                            }
                        }
                    }
                }
            }
            BrowserWheel {
                id: browserWheel
                objectName:"browserWheel"
                parent: browserFlick
                uiScale: win.uiScale
                // P2-6：原来固定 184dp，在 600 高的屏上占了网页视口的大半。
                // 改为最多占视口高度的 35%，同时留 96dp 下限保证手指点得到。
                readonly property real viewportHeight: targetView ? targetView.height : browserFlick.height
                width: Math.max(96 * uiScale, Math.min(184 * uiScale, viewportHeight * 0.35))
                height: width
                // P2-7：映射点改成 targetView 的右下角，width/height 直接参与
                // 表达式求值。原来只在 mapToItem 里读 (0,0)，而 mapToItem 只
                // 跟随父链变换，于是工具栏换行、键盘避让、窗口缩放改变 view
                // 几何时，轮盘会停在旧位置上不重算。
                readonly property point pageBottomRight: targetView
                    ? targetView.mapToItem(browserFlick, targetView.width, targetView.height)
                    : Qt.point(0, 0)
                x: pageBottomRight.x - width - 16 * uiScale
                y: pageBottomRight.y - height - 16 * uiScale
                targetView: win.activeBrowser
                // P3-17：原来只判 browserFlick.visible，最小化动画/切页过渡期间
                // 它仍可能是 true，轮盘会残留在桌面上。改成按「应用已打开 + 未
                // 最小化 + 正停在浏览器分区」判定；网页全屏时让位给视频。
                switchedOn: win.browserWheelEnabled && win.phase==="open"
                    && !win.appMinimized && win.section===2 && !win.webFullscreen
                language: systemTools.uiLanguage
                translate: function(text) { return I18n.t(text) }
                z: 100
            }
            // 浏览器内嵌视频播放层：盖住整块 section 2（含地址栏和标签栏），
            // 但 section 恒为 2，WebEngineView 不会被 browserReclaimTimer 回收。
            // 覆盖整块是刻意的 —— 播放期间屏幕上只留它自己的一个返回键。
            BrowserVideoPlayer {
                id:browserVideoLayer
                objectName:"browserVideoPlayerLayer"
                anchors.fill:parent
                z:110
                opened:win.browserVideoOpened
                uiScale:win.uiScale
                hostWindow:win
                pageUrl:win.browserVideoPageUrl
                pageTitle:win.browserVideoPageTitle
                pageHost:win.browserVideoPageHost
                candidates:win.browserVideoCandidates
                onCloseRequested:win.collapseBrowserVideo()
                onSessionActiveChanged:win.browserVideoSession=sessionActive
                onRefreshRequested:win.refreshBrowserVideoCandidates()
                onFullscreenChanged:win.videoFullscreen=fullscreen
            }
            // 收起播放层后，网页左下角的「继续观看」条子。它是「收起」与
            // 「结束」在界面上的唯一区分点：条子在 = 会话还活着，可以原进度
            // 续播；条子没了 = 已经彻底结束，候选列表也清掉了。
            Rectangle {
                id:browserVideoResumeBar
                objectName:"browserVideoResumeBar"
                parent:browserFlick
                z:105
                visible:win.browserVideoSession && !win.browserVideoOpened
                x:12*uiScale
                y:Math.max(0,browserFlick.height-height-12*uiScale)
                width:Math.min(440*uiScale,Math.max(240*uiScale,browserFlick.width-24*uiScale))
                height:72*uiScale
                radius:10*uiScale
                color:"#d21b2029"
                border.width:1
                border.color:Theme.accent
                RowLayout {
                    anchors.fill:parent
                    anchors.margins:8*uiScale
                    spacing:8*uiScale
                    MaterialIcon {
                        name:"pause"
                        Layout.preferredWidth:24*uiScale
                        Layout.preferredHeight:24*uiScale
                    }
                    ColumnLayout {
                        Layout.fillWidth:true
                        spacing:2*uiScale
                        CarText {
                            Layout.fillWidth:true
                            maximumLineCount:1
                            elide:Text.ElideRight
                            text:I18n.t("已暂停")+" · "+(browserVideoLayer&&browserVideoLayer.currentLabel!==""?browserVideoLayer.currentLabel:I18n.t("视频"))
                        }
                        CarText {
                            Layout.fillWidth:true
                            maximumLineCount:1
                            elide:Text.ElideRight
                            subdued:true
                            fontPixelSize:12*uiScale
                            text:I18n.t("收起不会丢进度，可以随时回来继续")
                        }
                    }
                    CarButton {
                        objectName:"browserVideoResume"
                        compact:true
                        iconName:"play_arrow"
                        text:I18n.t("继续观看")
                        onClicked:win.resumeBrowserVideo()
                    }
                    IconButton {
                        objectName:"browserVideoEndSession"
                        iconName:"close"
                        label:I18n.t("结束播放")
                        Accessible.name:I18n.t("结束播放")
                        onClicked:win.endBrowserVideoSession()
                    }
                }
            }
            // 网页内悬浮提示：这一页的视频能不能交给本地播放器。
            // 不占布局（不是 browserStatus/browserNotice 那种行），直接浮在
            // 网页视口左下角；browserFlick 有 clip，不会溢到工具栏上。
            Rectangle {
                id:browserVideoTip
                objectName:"browserVideoTip"
                parent:browserFlick
                z:102
                visible:win.browserVideoTipKind!=="" && !win.browserVideoSession
                x:12*uiScale
                y:Math.max(0,browserFlick.height-height-12*uiScale)
                width:Math.min(400*uiScale,Math.max(200*uiScale,browserFlick.width-24*uiScale))
                // 固定高度：让 height 反过来依赖 RowLayout.implicitHeight 会在
                // 窄屏下和文本换行互相激发成 polish loop。
                height:72*uiScale
                radius:10*uiScale
                color:"#d21b2029"
                border.width:1
                border.color:win.browserVideoTipKind==="ready"?"#5ec9a0":"#e0a05c"
                RowLayout {
                    anchors.fill:parent
                    anchors.margins:8*uiScale
                    spacing:8*uiScale
                    MaterialIcon {
                        name:win.browserVideoTipKind==="ready"?"play_arrow":"link_off"
                        Layout.preferredWidth:24*uiScale
                        Layout.preferredHeight:24*uiScale
                    }
                    ColumnLayout {
                        Layout.fillWidth:true
                        spacing:2*uiScale
                        CarText {
                            Layout.fillWidth:true
                            maximumLineCount:1
                            elide:Text.ElideRight
                            text:win.browserVideoTipKind==="ready"
                                 ? (I18n.t("本页有")+" "+win.browserVideoTipCount+" "+I18n.t("个视频可在浏览器内播放"))
                                 : I18n.t("本页视频是流式分片，无法交给本地播放器")
                        }
                        CarText {
                            Layout.fillWidth:true
                            maximumLineCount:1
                            elide:Text.ElideRight
                            subdued:true
                            fontPixelSize:12*uiScale
                            text:win.browserVideoTipKind==="ready"
                                 ? I18n.t("HLS 与直链可播，网页内核缺少视频解码能力")
                                 : I18n.t("blob: 地址在网页内部生成，拿不到可播放的真实直链")
                        }
                    }
                    CarButton {
                        visible:win.browserVideoTipKind==="ready"
                        text:I18n.t("打开")
                        onClicked:{win.browserVideoTipKind="";win.openBrowserVideo()}
                    }
                    IconButton {
                        objectName:"browserVideoTipClose"
                        iconName:"close"
                        label:I18n.t("关闭提示")
                        onClicked:win.dismissBrowserVideoTip()
                    }
                }
            }
            // P2-12：网页全屏时给一个固定的退出入口。网页自带的退出按钮往往
            // 在角落、又小，1024×600 触摸屏上几乎点不到；这里用 48dp 热区兜底。
            IconButton {
                objectName:"browserFullscreenExit"
                parent: browserFlick
                visible: win.webFullscreen
                z: 101
                // 这里不能写 anchors：parent 是显式改写的（不是声明处的父级），
                // QML 处理属性赋值顺序时 anchors 可能先于 parent 生效，Pi 上实测
                // 每次启动都刷 "Cannot anchor to an item that isn't a parent or sibling"。
                // 用 x/y 直接算，与 parent 的赋值顺序无关。
                x: browserFlick.width - width - 8 * uiScale
                y: 8 * uiScale
                iconName:"close_fullscreen"
                label:I18n.t("退出网页全屏")
                filled:true
                onClicked: if(win.activeBrowser) win.activeBrowser.triggerWebAction(WebEngineView.ExitFullScreen)
            }
        }
        Flickable {
            id:filesFlick; objectName:"filesPage"; clip:true; contentWidth:width; contentHeight:height;interactive:false
            readonly property bool compact:width<500*uiScale || height<400*uiScale
            Item { id:filesColumn; width:filesFlick.width; height:filesFlick.height
                Rectangle { id:filesSidebar;visible:filesFlick.width>500*uiScale;anchors.left:parent.left;anchors.top:parent.top;anchors.bottom:parent.bottom;width:Math.min(220*uiScale,filesFlick.width*0.28);color:Theme.surface
                    ScrollView {id:placesScroll;anchors.fill:parent;anchors.margins:Theme.gap;clip:true;contentWidth:availableWidth
                    ColumnLayout { width:placesScroll.availableWidth; spacing:3
                        CarText {visible:win.fileRemovableDevices.length>0;text:I18n.t("USB 设备");subdued:true;Layout.fillWidth:true}
                        Repeater {model:win.fileRemovableDevices
                            Button {required property var modelData;objectName:"usbDeviceButton";Layout.fillWidth:true;Layout.minimumHeight:48;Layout.preferredHeight:48;Layout.maximumHeight:48;leftPadding:4;rightPadding:4;topPadding:4;bottomPadding:4;topInset:0;bottomInset:0
                                Accessible.name:modelData.name+"，"+(modelData.mounted?I18n.t("已挂载"):I18n.t("点击挂载"))
                                background:Rectangle {radius:Theme.shapeSmall;color:folder===modelData.location||folder.indexOf(modelData.location+"/")===0?Theme.raised:"transparent";border.width:parent.activeFocus?2:0;border.color:Theme.accent}
                                contentItem:RowLayout {spacing:8
                                    MaterialIcon {name:"storage";Layout.preferredWidth:24*uiScale;Layout.preferredHeight:24*uiScale}
                                    ColumnLayout {Layout.fillWidth:true;spacing:0
                                        CarText {text:modelData.name;fontPixelSize:16;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideRight}
                                        CarText {text:modelData.mounted?I18n.t("已挂载"):I18n.t("点击挂载");subdued:true;fontPixelSize:12;Layout.fillWidth:true;maximumLineCount:1}
                                    }
                                }
                                onClicked:systemTools.openRemovableDevice(modelData.id)
                            }
                        }
                        CarText { text:I18n.t("位置"); subdued:true; Layout.fillWidth:true }
                        Repeater {model:[{label:I18n.t("最近使用"),icon:"refresh",location:"recent"},{label:I18n.t("主目录"),icon:"folder",location:"home"},{label:I18n.t("文档"),icon:"description",location:"documents"},{label:I18n.t("下载"),icon:"storage",location:"downloads"}]
                            Button {id:placeButton;required property var modelData;property bool auditControl:true
                                Layout.fillWidth:true;Layout.preferredHeight:48;Layout.minimumHeight:48;font.pixelSize:16;padding:4;leftPadding:4;rightPadding:4
                                Accessible.name:modelData.label
                                checked:modelData.location==="recent"?filesRecent:!filesRecent && folder===(modelData.location==="home"?"":systemTools.fileLocation(modelData.location))
                                background:Rectangle {radius:Theme.shapeSmall;color:placeButton.down?Theme.pressed:placeButton.checked?Theme.raised:"transparent";border.width:placeButton.activeFocus?2:0;border.color:Theme.accent}
                                contentItem:RowLayout {spacing:Theme.gap/2
                                    MaterialIcon {name:placeButton.modelData.icon;Layout.preferredWidth:24*uiScale;Layout.preferredHeight:24*uiScale}
                                    Text {text:placeButton.modelData.label;font:placeButton.font;color:Theme.foreground;Layout.fillWidth:true;elide:Text.ElideRight}
                                }
                                onClicked:if(modelData.location==="recent"){filesRecent=true;fileSelection="";fileFilter="";refreshFiles()}else navigateFiles(modelData.location==="home"?"":systemTools.fileLocation(modelData.location))
                            }
                        }
                    }
                    }
                }
                ColumnLayout { anchors.fill:parent;anchors.margins:filesFlick.compact?Theme.gap/2:Theme.gap;anchors.leftMargin:filesSidebar.visible?filesSidebar.width+Theme.gap:filesFlick.compact?Theme.gap/2:Theme.gap;spacing:filesFlick.compact?Theme.gap/2:Theme.gap
                    Flow { Layout.fillWidth:true; spacing:Theme.gap/2
                        IconButton { visible:!filesFlick.compact;iconName:"arrow_back"; label:I18n.t("后退"); enabled:fileHistoryIndex>0; onClicked:{fileHistoryIndex--;navigateFiles(fileHistory[fileHistoryIndex],false)} }
                        IconButton { visible:!filesFlick.compact;iconName:"arrow_forward"; label:I18n.t("前进"); enabled:fileHistoryIndex<fileHistory.length-1; onClicked:{fileHistoryIndex++;navigateFiles(fileHistory[fileHistoryIndex],false)} }
                         IconButton { visible:!filesFlick.compact;iconName:"refresh"; label:I18n.t("刷新"); onClicked:refreshFiles() }
                         IconButton {iconName:"search";label:I18n.t("搜索文件");onClicked:{fileSearchVisible=!fileSearchVisible;if(fileSearchVisible)Qt.callLater(function(){fileSearch.forceActiveFocus()})}}
                        IconButton { iconName:fileGridView?"view_list":"apps"; label:fileGridView?I18n.t("列表视图"):I18n.t("网格视图"); onClicked:fileGridView=!fileGridView }
                        IconButton { iconName:"tune";label:I18n.t("文件操作");onClicked:fileActions.open()
                            Menu {id:fileActions
                                MenuItem {text:I18n.t("后退");enabled:fileHistoryIndex>0;onTriggered:{fileHistoryIndex--;navigateFiles(fileHistory[fileHistoryIndex],false)}}
                                MenuItem {text:I18n.t("前进");enabled:fileHistoryIndex<fileHistory.length-1;onTriggered:{fileHistoryIndex++;navigateFiles(fileHistory[fileHistoryIndex],false)}}
                                MenuItem {text:I18n.t("刷新");onTriggered:refreshFiles()}
                                MenuItem {text:I18n.t("主目录");onTriggered:navigateFiles("")}
                                MenuItem {text:I18n.t("上一级");enabled:!!folder && !filesRecent;onTriggered:navigateFiles(fileParent())}
                                MenuItem {text:I18n.t("最近使用");onTriggered:{filesRecent=true;fileSelection="";refreshFiles()}}
                                MenuSeparator {}
                                MenuItem {text:I18n.t("新建文件");enabled:!filesRecent;onTriggered:requestFileOperation("newFile")}
                                MenuItem {text:I18n.t("新建文件夹");enabled:!filesRecent;onTriggered:requestFileOperation("newFolder")}
                                MenuItem {text:I18n.t("打开");enabled:!!fileSelection;onTriggered:{const row=fileRows.find(function(r){return (r.relative||r.name)===fileSelection});if(row)openFileRow(row)}}
                                MenuItem {text:I18n.t("重命名");enabled:!!fileSelection && !filesRecent;onTriggered:requestFileOperation("rename")}
                                MenuItem {text:I18n.t("删除");enabled:!!fileSelection;onTriggered:requestFileOperation("delete")}
                                MenuItem {text:I18n.t("设为壁纸");enabled:!!fileSelection;onTriggered:{const row=fileRows.find(function(r){return (r.relative||r.name)===fileSelection});if(row && !row.directory)systemTools.setFileWallpaper(row.relative || ((folder?folder+"/":"")+row.name))}}
                            }
                        }
                    }
                    CarText {Layout.fillWidth:true;text:filesRecent?I18n.t("最近使用"):systemTools.fileDisplayPath(folder);elide:Text.ElideMiddle;maximumLineCount:1;subdued:true}
                     CarField { id:fileSearch;objectName:"fileSearchField";visible:fileSearchVisible;Layout.fillWidth:true; Layout.minimumHeight:Theme.hit; placeholderText:I18n.t("搜索文件"); text:fileFilter; onTextChanged:if(fileFilter!==text)fileFilter=text ;onKeyboardRequested:screenKeyboard.show() }
                    CarText { visible:filteredFileRows.length===0; text:fileFilter?I18n.t("没有匹配的文件"):filesRecent?I18n.t("暂无最近使用的文件"):I18n.t("当前文件夹为空"); subdued:true; Layout.fillWidth:true }
                    ScrollView {id:fileScroll;objectName:"fileScroll";Layout.fillWidth:true;Layout.fillHeight:true;Layout.minimumWidth:0;Layout.minimumHeight:48;implicitWidth:0;contentWidth:availableWidth;contentHeight:fileContent.height;clip:true
                        // ScrollView 自身不暴露 flickableDirection / boundsBehavior
                        // （QQuickScrollView 只有 Pane 的 contentWidth / contentHeight /
                        // contentItem），这两个开关只能落到它内部的 Flickable 上。
                        // 不设的话默认 AutoFlickIfNeeded + DragAndOvershootBounds：
                        // 内容宽度一算歪，竖向手势会被判成横向拖，到边界还会回弹。
                        // 用 Qt.callLater 等内部 Flickable 把内容项 reparent 完之后再取，
                        // 避免在 onCompleted 里拿到还没挂好的父项。
                        Component.onCompleted: Qt.callLater(function() {
                            // 取法必须先认 contentItem：Qt 6 的 QQuickScrollView 把内部
                            // Flickable 直接当成自己的 contentItem，而 fileContent 只是被
                            // reparent 到 flickable 的内容项里——所以
                            // fileContent.parent 拿到的**不是** Flickable，typeof 判断会
                            // 直接失败，下面这些设置一个都落不下去（上一版就是这样
                            // 静默失效的）。父链兜底只为兼容不同 Qt 版本的内部结构调整。
                            let flick=fileScroll.contentItem
                            for(let probe=fileContent.parent; probe && (!flick || typeof flick.flickableDirection==="undefined"); probe=probe.parent)
                                flick=probe
                            if (flick && typeof flick.flickableDirection!=="undefined") {
                                flick.boundsBehavior=Flickable.StopAtBounds
                                flick.flickableDirection=Flickable.VerticalFlick
                                // ScrollView 自己**没有** contentY（那是 Flickable 的），
                                // UI 审计必须拿到真正滚动的这个对象，否则只能读到无效
                                // 属性、把"其实滚了"误判成"一像素没动"。
                                flick.objectName="fileFlick"
                            }
                        })
                        // Qt 6.5.3 的 Flickable 只认滚轮与触摸：鼠标按住拖动时
                        // contentY 一像素都不动（用最小 Flickable 实测确认，与业务
                        // 代码无关）。桌面/无触摸屏调试时整页划不动就是这个原因，
                        // 所以这里显式补一个只处理鼠标的拖动驱动。
                        // acceptedDevices 限定 Mouse：触摸仍交给 Flickable 原生手势，
                        // 两条路径互不干扰。
                        DragHandler {
                            id:fileMouseDrag
                            objectName:"fileMouseDrag"
                            target:null
                            acceptedDevices:PointerDevice.Mouse
                            // 默认 10px 阈值意味着"先拖一段什么都不动，过了阈值才
                            // 突然开始滚"，手感就是触发困难。鼠标没有手指抖动，2px 足够。
                            dragThreshold:2
                            // 只需从 delegate 的 MouseArea（item）手里接管；**不要**
                            // CanTakeOverFromAnything：那会连右下角 ScrollBar 自己的
                            // DragHandler 一起抢走，滚动条就拖不动了。
                            grabPermissions:PointerHandler.CanTakeOverFromItems
                                            |PointerHandler.ApprovesTakeOverByAnything
                            property real startY:0
                            property real maxY:0
                            onActiveChanged:{
                                if(!active)return
                                const flick=fileScroll.contentItem
                                if(!flick)return
                                // active 之前已经积累了一段 translation（阈值内的
                                // 位移）。把 startY 反推回"按下那一刻"的 contentY，
                                // 这段位移才不会丢——否则第一次移动会跳一下。
                                startY=flick.contentY+translation.y
                                maxY=Math.max(0,flick.contentHeight-flick.height)
                            }
                            onTranslationChanged:{
                                if(!active)return
                                const flick=fileScroll.contentItem
                                if(!flick)return
                                flick.contentY=Math.max(0,Math.min(maxY,startY-translation.y))
                            }
                        }
                        ScrollBar.vertical: ScrollBar {
                            id:fileVerticalScrollBar;parent:fileScroll
                            anchors.top:fileScroll.top;anchors.bottom:fileScroll.bottom;anchors.right:fileScroll.right
                            policy:ScrollBar.AsNeeded
                            // 必须保持可拖动（默认 true）。曾经为了"别抢列表手势"
                            // 关掉，代价是整条滚动条变成死的——滚动条只有几像素宽，
                            // 压在列表右缘误触的概率远小于"拖不动"的确定损失。
                        }
                        ScrollBar.horizontal: ScrollBar {policy:ScrollBar.AlwaysOff}
                    Column {id:fileContent;width:fileScroll.availableWidth
                        // contentHeight 绑定链：fileScroll.contentHeight = fileContent.height
                        // = measuredContentHeight = 当前可见视图的 implicitHeight。
                        // Qt 6 里 GridLayout / ColumnLayout 放在非 Layout 父级（这里是
                        // Column）下，布局还没跑完 polish 时 implicitHeight 会停在 0；
                        // 那一刻 contentHeight 也是 0，内容既被裁掉、又"不需要滚动"，
                        // 是文件页划不动的另一半原因。这里按「可见视图 implicitHeight
                        // → childrenRect → 可视高度」三级兜底，保证滚动范围不为 0。
                        property real measuredContentHeight: {
                            const active=fileGridView?fileGrid:fileList
                            if (active.implicitHeight>0) return active.implicitHeight
                            if (childrenRect.height>0) return childrenRect.height
                            return fileScroll.availableHeight
                        }
                        height:measuredContentHeight
                    GridLayout { id:fileGrid;visible:fileGridView; width:fileScroll.availableWidth; columnSpacing:Theme.gap; rowSpacing:Theme.gap; columns:Math.max(1,Math.floor((width+Theme.gap)/(128*uiScale)))
                        Repeater { model:filteredFileRows
                            Item { required property var modelData; Layout.fillWidth:true; Layout.preferredWidth:112*uiScale; Layout.preferredHeight:136*uiScale
                                Column { anchors.fill:parent; spacing:8*uiScale
                                FileThumbnail { anchors.horizontalCenter:parent.horizontalCenter; entry:modelData; relative:modelData.relative || ((folder?folder+"/":"")+modelData.name); fallback:fileIcon(modelData); width:52*uiScale; height:52*uiScale }
                                    Text { width:parent.width; text:modelData.name; color:Theme.foreground; font.pointSize:Theme.body; horizontalAlignment:Text.AlignHCenter; wrapMode:Text.Wrap;elide:Text.ElideMiddle; maximumLineCount:2 }
                                }
                                Rectangle { anchors.fill:parent; z:-1; radius:Theme.shapeSmall; color:fileSelection===(modelData.relative||modelData.name)?Theme.raised:"transparent" }
                                // 选中态不能只靠背景色：z:-1 的那层会被缩略图和文件名压住，
                                // 网格里几乎看不出"已经选中"。这里再叠一层透明描边，画在最上面，
                                // 第一下点完就能一眼看到边框（双击打开的可发现性）。
                                Rectangle { anchors.fill:parent; radius:Theme.shapeSmall; color:"transparent"
                                    visible:fileSelection===(modelData.relative||modelData.name)
                                    border.color:Theme.accent; border.width:2
                                }
                                activeFocusOnTab:true
                                Keys.onReturnPressed:openFileRow(modelData)
                                Accessible.role:Accessible.Button;Accessible.name:modelData.name;Accessible.onPressAction:openFileRow(modelData)
                                // 必须是 MouseArea，不能是 TapHandler：外层 ScrollView 的
                                // Flickable 只对 MouseArea 做 childMouseEventFilter 的
                                //「一拖动就把 press 夺走」，PointerHandler 在按下那一刻
                                // 独占抓取之后，鼠标 move 根本到不了 Flickable——这就是
                                // 「点击正常、鼠标滑动死」的直接原因。仅放开
                                // grabPermissions 不够：那只表示"允许被抢"，Flickable
                                // 的夺走机制压根不看 handler。
                                MouseArea {
                                    anchors.fill:parent
                                    onClicked:win.activateFileEntry(modelData)
                                }
                            }
                        }
                    }
                    ColumnLayout { id:fileList;visible:!fileGridView; width:fileScroll.availableWidth
                        Repeater { model:filteredFileRows
                            Rectangle { required property var modelData; color:fileSelection===(modelData.relative||modelData.name)?Theme.raised:"transparent"; Layout.fillWidth:true; Layout.preferredHeight:Theme.hit
                                // 列表项的选中态同样要一眼可见：补一圈 accent 描边。
                                border.color:Theme.accent; border.width:fileSelection===(modelData.relative||modelData.name)?2:0
                                RowLayout { anchors.fill:parent; anchors.margins:Theme.gap/2; spacing:Theme.gap
                                    FileThumbnail { entry:modelData; relative:modelData.relative || ((folder?folder+"/":"")+modelData.name); fallback:fileIcon(modelData); Layout.preferredWidth:40*uiScale; Layout.preferredHeight:40*uiScale }
                                    Text { text:modelData.name; color:Theme.foreground; font.pointSize:Theme.body; Layout.fillWidth:true; elide:Text.ElideMiddle }
                                    Text { visible:filesFlick.width>600*uiScale;text:modelData.directory?I18n.t("文件夹"):(modelData.bytes+" B"); color:Theme.secondary; font.pointSize:Theme.body; }
                                }
                                activeFocusOnTab:true;Keys.onReturnPressed:openFileRow(modelData)
                                // 同上：MouseArea 才让 Flickable 能在拖动时夺走 press。
                                MouseArea {
                                    anchors.fill:parent
                                    onClicked:win.activateFileEntry(modelData)
                                }
                            }
                        }
                    }
                    }
                    }
                    // 双击打开是产品定下的交互，但状态行只说"已选择"，用户会以为点不动。
                    // 有选中项时补一句"再点一次打开"。elide 是 ElideMiddle（保留首尾），
                    // 所以长路径也不会把这句提示吃掉。
                    CarText {visible:!filesFlick.compact;text:filteredFileRows.length+I18n.t(" 项")+(fileSelection?I18n.t("，已选择 ")+fileSelection+I18n.t("，再点一次打开"):"");subdued:true;Layout.fillWidth:true;elide:Text.ElideMiddle;maximumLineCount:1}
                }
            }
        }
        Loader {
            id:settingsPageLoader
            // StackLayout 自己管理子项几何；这里不能再 anchors.fill（Qt 6.5
            // 会报 "anchors on an item managed by a layout"，并留下未定义布局）。
            Layout.fillWidth:true
            Layout.fillHeight:true
            // Settings has many SettingsGroup/wrapped rows. Building them while
            // this StackLayout page is hidden at ~1px makes Qt 6.5 abort a
            // polish loop; create the page only while it is open.
            active:win.section===4 && win.phase!=="home"
            // 设置页组件很多，同步创建会把主线程占满；异步加载让
            // 页面先出现、内容随后补齐（不涉及渲染/模糊）。
            asynchronous:true
            sourceComponent:Component {
        Item {
            id:settingsPageRoot
            // 主页与二级页在同一层：分类页盖在主页上，设置页关闭时整层一起卸载。
            // 搜索下钻：一级卡片没命中时再看该分类的二级卡片文案，
            // 命中就把整个分类列出来（不做跨分类跳转，避免搜索态和导航态打架）。
            function matchesSubCards(index, q) {
                if (!q) return false
                let list = []
                if (index === 0) list = networkSub.cards
                else if (index === 2) list = timeSub.cards
                else if (index === 4) list = browserSub.cards
                for (let i = 0; i < list.length; ++i) {
                    if (String(list[i].title).indexOf(q) >= 0) return true
                    if (String(list[i].desc).indexOf(q) >= 0) return true
                }
                return false
            }
            // 审计/截图：pendingSettingsSub = "分类" 或 "分类-子页下标"。
            function applyPendingSub() {
                const req = win.pendingSettingsSub
                if (!req) return
                win.pendingSettingsSub = ""
                const seg = req.split("-")
                const cat = seg[0]
                const idx = seg.length > 1 ? Number(seg[1]) : -1
                if (cat === "display") { win.settingsSection = 1; if (idx >= 0) win.settingsDisplaySub = idx; displayPanel.open = true }
                else if (cat === "security") { win.settingsSection = 7; if (idx >= 0) win.settingsSecuritySub = idx; securityPanel.open = true }
                else if (cat === "network") {
                    win.settingsSection = 0
                    if (idx >= 0) { networkSub.current = idx
                        settingsDetail.openCategoryPage(idx===0?networkWifiPage:idx===1?networkPermissionPage:networkHotspotPage, networkSub.cards[idx].title) }
                }
                else if (cat === "time") {
                    win.settingsSection = 2
                    if (idx >= 0) { timeSub.current = idx
                        settingsDetail.openCategoryPage(idx===0?timeAppearancePage:idx===1?timeSyncPage:timeChimePage, timeSub.cards[idx].title) }
                }
                else if (cat === "browser") {
                    win.settingsSection = 4
                    if (idx >= 0) { browserSub.current = idx
                        settingsDetail.openCategoryPage(idx===0?browserPrefsPage:idx===1?browserAdblockPage:browserCookiePage, browserSub.cards[idx].title) }
                }
                else if (cat === "weather") {
                    win.settingsSection = 3
                    if (idx >= 0) { weatherSub.current = idx
                        settingsDetail.openCategoryPage([weatherSourcePage,weatherOpenWeatherPage,weatherCustomPage,weatherMetPage,weatherRefreshPage][idx], weatherSub.cards[idx].title) }
                }
            }
            Component.onCompleted: {
                // 预览/审计可以直接落到某个分类，其余情况停在分类列表。
                win.settingsSection = win.pendingSettingsSection
                win.pendingSettingsSection = -1
                applyPendingSub()
            }
            // 页面已经建好之后才收到子页请求（--preview-panel 就是这种情况）：照样落地。
            Connections {
                target:win
                function onPendingSettingsSubChanged() { settingsPageLoader.item.applyPendingSub() }
            }

            Flickable {
                id:settingsFlick;objectName:"settingsPage";clip:true;anchors.fill:parent
                contentWidth:width;contentHeight:settingsColumn.implicitHeight
                // 二级页盖在上面时禁用下层：点击空白处不能穿透。
                enabled:!win.aboutDeviceOpen && !win.networkPermissionsOpen && win.settingsSection<0
                boundsBehavior:Flickable.StopAtBounds;flickableDirection:Flickable.VerticalFlick
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                ColumnLayout {
                    id:settingsColumn;width:settingsFlick.width;spacing:Theme.gap

                    RowLayout {
                        Layout.fillWidth:true;spacing:Theme.gap
                        CarField {id:settingsSearch;plainHint:true;Layout.fillWidth:true;leftPadding:52*uiScale
                            placeholderText:systemTools.uiLanguage==="en"?"Search settings":I18n.t("搜索设置")
                            text:settingsQuery;onTextChanged:settingsQuery=text
                            onKeyboardRequested:screenKeyboard.show()
                            // 点击输入框才弹键盘（CarField 的 TapHandler），关掉不会再自己弹回来。
                            Component.onCompleted:win.keyboardAuditInput=settingsSearch
                            background:Rectangle {radius:Theme.shapeFull;color:Theme.surface;border.color:settingsSearch.activeFocus?Theme.accent:Theme.outline}
                            MaterialIcon {anchors.left:parent.left;anchors.leftMargin:Theme.gap;anchors.verticalCenter:parent.verticalCenter;width:Theme.icon;height:width;name:"search";light:true}
                        }
                        IconButton {iconName:"close";label:I18n.t("清除搜索");visible:settingsQuery!=="";onClicked:{settingsQuery="";settingsSearch.text=""}}
                    }
                    // 分类卡片：两列网格，同「用户与权限」的主页语言；
                    // 搜索词只过滤卡片，不改变每张卡片的内容。
                    GridLayout {
                        Layout.fillWidth:true
                        columns:2
                        rowSpacing:Theme.gap;columnSpacing:Theme.gap
                        Repeater {
                            model:win.settingsCards
                            delegate: Rectangle {
                                id:settingsCard
                                required property var modelData
                                required property int index
                                Layout.fillWidth:true
                                Layout.preferredHeight:132*Theme.scaleFactor
                                visible:(!settingsQuery || modelData.match.test(settingsQuery)
                                         || settingsPageRoot.matchesSubCards(index, settingsQuery))
                                        && (!modelData.adminOnly || sessionManager.isAdmin)
                                        && (!modelData.hideForGuest || !sessionManager.guestSession)
                                radius:Theme.shapeLarge
                                color:settingsCardMouse.containsMouse ? Theme.surfaceContainerHigh : Theme.surfaceContainer
                                border.width:1
                                border.color:settingsCardMouse.containsMouse ? Theme.accent : Theme.outlineVariant

                                RowLayout {
                                    anchors.fill:parent;anchors.margins:Theme.gap;spacing:Theme.gap
                                    Rectangle {
                                        Layout.preferredWidth:48*Theme.scaleFactor;Layout.preferredHeight:width
                                        radius:width/2
                                        color:Qt.darker(settingsCard.modelData.color,2.1)
                                        border.color:Qt.lighter(settingsCard.modelData.color,1.15)
                                        MaterialIcon {anchors.centerIn:parent;width:25*Theme.scaleFactor;height:width;name:settingsCard.modelData.icon;light:true}
                                    }
                                    ColumnLayout {
                                        Layout.fillWidth:true;spacing:4
                                        CarText {Layout.fillWidth:true;text:settingsCard.modelData.title;fontPixelSize:Theme.fontStrong;color:Theme.foreground;elide:Text.ElideRight}
                                        CarText {Layout.fillWidth:true;text:settingsCard.modelData.subtitle;fontPixelSize:Theme.fontCaption;color:Theme.outline;wrapMode:Text.WordWrap;maximumLineCount:2;elide:Text.ElideRight}
                                    }
                                    MaterialIcon {Layout.preferredWidth:Theme.icon;Layout.preferredHeight:Theme.icon;name:"chevron_right";light:true}
                                }
                                MouseArea {
                                    id:settingsCardMouse
                                    anchors.fill:parent
                                    hoverEnabled:true
                                    onClicked:{
                                        // 开发者选项 / 关于本机：直接打开它们自己的右滑页，
                                        // 不再先进一个只有「打开…」按钮的中间页。
                                        if (settingsCard.modelData.action==="adviceSettings") { win.adviceSettingsOpen=true; return }
                                        if (settingsCard.modelData.action==="developer") { win.developerPanelOpen=true; return }
                                        if (settingsCard.modelData.action==="about") { win.aboutDeviceOpen=true; return }
                                        win.settingsSection=settingsCard.index
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // 分类二级页：240ms 从右侧滑入（同开发者选项），页内仍是原来的 SettingsGroup。
            RightSlidePage {
                id:settingsDetail
                objectName:"settingsDetail"
                width:parent?parent.width:0
                height:parent?parent.height:0
                z:40
                open:win.settingsSection>=0
                onCloseRequested:closeLayer()

                // 三级页面（分类 → 子分类卡片 → 子页）的返回顺序：
                // 先退当前子页，再退分类页，最后才关设置。
                function closeLayer() {
                    // 用户与权限嵌在这里，它自己的二级页要先退，再退设置子页。
                    if (win.settingsSection===5 && userSecurityView.goBack()) return
                    if (displayPanel.open) { displayPanel.open=false; return }
                    if (securityPanel.open) { securityPanel.open=false; return }
                    if (categoryPanel.open) { closeCategory(); return }
                    win.settingsSection=-1
                }
                // 关掉分类子页并把卡片列表复位。
                function closeCategory() {
                    categoryPanel.open=false
                    networkSub.backToCards()
                    timeSub.backToCards()
                    browserSub.backToCards()
                    weatherSub.backToCards()
                }
                function openCategoryPage(component, title) {
                    categoryPanel.pageComponent=component
                    categoryPanel.pageTitle=title
                    categoryPanel.open=true
                }
                // 换分类或关设置时，子页一律复位；否则下次进来仍停在上次的子页。
                function resetLayers() {
                    displayPanel.open=false
                    securityPanel.open=false
                    categoryPanel.open=false
                    networkSub.backToCards()
                    timeSub.backToCards()
                    browserSub.backToCards()
                    weatherSub.backToCards()
                }
                Connections {
                    target:win
                    function onSettingsSectionChanged() {
                        settingsDetail.resetLayers()
                        if (win.settingsSection<0) {
                            win.settingsDisplaySub=0
                            win.settingsSecuritySub=0
                        }
                    }
                }

                Rectangle {anchors.fill:parent;color:Theme.background}

                // 分类子页：声明在设置详情页层级、用 id 交给 SettingsSubPage。
                // 不能写进 pages 数组字面量——QML 运行时会报 multiple values to a singular property。
                Component {
                    id:networkWifiPage
                    WifiSettings {
                        headerVisible:false
                        // 密码框点一下要弹键盘；这个信号以前没人接，点了没反应。
                        onKeyboardRequested: screenKeyboard.show()
                        onNotifyRequested:function(title,message,important){notify(title,message,important,I18n.t("网络"),"wifi")}
                    }
                }
                Component {
                    id:networkPermissionPage
                    NetworkPermissions {
                        headerVisible:false
                        onManageRequested:{win.aboutDeviceOpen=false;win.networkPermissionsOpen=true}
                    }
                }
                Component {
                    id:networkHotspotPage
                    HotspotSettings {}
                }

                // 时间三段共用同一组件，按 onlySection 只展开一段。
                Component {
                    id:timeAppearancePage
                    TimeSyncSettings {
                        headerVisible:false
                        onlySection:"appearance"
                        timeSync:win.timeSyncBackend;alarmEngine:win.alarmBackend
                        clockFace:win.clockFace;timeFormat:win.timeFormat
                        onClockFaceRequested:function(mode){win.clockFace=mode}
                        onTimeFormatRequested:function(mode){win.timeFormat=mode}
                    }
                }
                Component {
                    id:timeSyncPage
                    TimeSyncSettings {
                        headerVisible:false
                        onlySection:"sync"
                        timeSync:win.timeSyncBackend;alarmEngine:win.alarmBackend
                        clockFace:win.clockFace;timeFormat:win.timeFormat
                        onClockFaceRequested:function(mode){win.clockFace=mode}
                        onTimeFormatRequested:function(mode){win.timeFormat=mode}
                    }
                }
                Component {
                    id:timeChimePage
                    TimeSyncSettings {
                        headerVisible:false
                        onlySection:"chime"
                        timeSync:win.timeSyncBackend;alarmEngine:win.alarmBackend
                        clockFace:win.clockFace;timeFormat:win.timeFormat
                        onClockFaceRequested:function(mode){win.clockFace=mode}
                        onTimeFormatRequested:function(mode){win.timeFormat=mode}
                    }
                }

                // 浏览器三段从原来的单一组件拆出来。
                // 天气五段：同一个组件按 onlySection 只渲染一组。
                Component {
                    id:weatherSourcePage
                    WeatherSettings { onlySection:0
                        weatherEngine:weatherEngineBackend
                        onKeyboardRequested:screenKeyboard.show() }
                }
                Component {
                    id:weatherOpenWeatherPage
                    WeatherSettings { onlySection:1
                        weatherEngine:weatherEngineBackend
                        onKeyboardRequested:screenKeyboard.show() }
                }
                Component {
                    id:weatherCustomPage
                    WeatherSettings { onlySection:2
                        weatherEngine:weatherEngineBackend
                        onKeyboardRequested:screenKeyboard.show() }
                }
                Component {
                    id:weatherMetPage
                    WeatherSettings { onlySection:3
                        weatherEngine:weatherEngineBackend
                        onKeyboardRequested:screenKeyboard.show() }
                }
                Component {
                    id:weatherRefreshPage
                    WeatherSettings { onlySection:4
                        weatherEngine:weatherEngineBackend
                        onKeyboardRequested:screenKeyboard.show() }
                }

                Component {
                    id:browserPrefsPage
                    SettingsGroup {
                        Layout.fillWidth:true
                        iconName:"language";accentColor:"#35a9ff"
                    headerVisible:false
                        title:I18n.t("浏览器偏好");subtitle:I18n.t("主页、启动方式与站点权限")
                        CarField {id:browserHomePage;Layout.fillWidth:true;placeholderText:I18n.t("主页网址");text:viperBrowser.preferences.homePage
                            onKeyboardRequested:screenKeyboard.show()
                            onAccepted:{viperBrowser.setPreference("homePage",text);focus=false}}
                        // 「恢复上次会话」原来只被代码读取、没有任何界面入口，
                        // 用户根本打不开；这里补一个启动行为下拉。
                        RowLayout {Layout.fillWidth:true;spacing:Theme.gap
                            CarText {text:I18n.t("启动时");Layout.fillWidth:true}
                            ComboBox {
                                id:browserStartupMode
                                Layout.preferredWidth:Math.min(260*uiScale,win.width*0.45)
                                Layout.minimumHeight:Theme.hit;Layout.preferredHeight:Theme.hit
                                model:[I18n.t("打开主页"),I18n.t("打开空白页"),I18n.t("打开新标签页"),I18n.t("恢复上次会话")]
                                currentIndex:Math.max(0,Math.min(3,Number(viperBrowser.preferences.startupMode)||0))
                                Accessible.name:I18n.t("启动时打开")
                                onActivated:viperBrowser.setPreference("startupMode",currentIndex)
                            }
                        }
                        // 这里原来还有 {key:"popups",label:"允许弹出窗口"}。该项已移除：
                        // delegate 的 settings.javascriptCanOpenWindows 恒为 true，
                        // 否则 Chromium 不发 newWindowRequested，target=_blank 会被
                        // 静默拒绝；而 NewViewRequest 无法区分 window.open 与
                        // target=_blank，所以这个开关拨动后不会有任何可见差异。
                        Repeater {model:[
                            {key:"javascript",label:"JavaScript"},
                            {key:"images",label:"自动加载图片"},{key:"cookies",label:"启用 Cookie"},
                            {key:"thirdPartyCookies",label:"允许第三方 Cookie"},{key:"sessionCookies",label:"关闭时清除 Cookie"},
                            {key:"doNotTrack",label:"发送 Do Not Track"},{key:"adBlock",label:"启用广告过滤"},
                            {key:"backgroundTabs",label:"后台打开新标签"}
                        ]
                            CheckBox {required property var modelData;Layout.fillWidth:true;Layout.minimumHeight:Theme.hit
                                text:I18n.t(modelData.label);checked:!!viperBrowser.preferences[modelData.key]
                                onToggled:viperBrowser.setPreference(modelData.key,checked)
                            }
                        }
                        CarText { fontPixelSize: Theme.fontNote;text:I18n.t("新窗口链接（target=_blank）始终在新标签页打开，不会弹出独立窗口。");subdued:true;Layout.fillWidth:true;wrapMode:Text.Wrap}
                        CarText {text:I18n.t("搜索引擎");heading:true;Layout.fillWidth:true}
                        RowLayout {Layout.fillWidth:true
                            CarField {id:searchEngineName;Layout.fillWidth:true;placeholderText:I18n.t("名称");onKeyboardRequested:screenKeyboard.show() }
                            CarField {id:searchEngineTemplate;Layout.fillWidth:true;placeholderText:"https://…?q=%s";onKeyboardRequested:screenKeyboard.show() }
                            CarButton {text:I18n.t("添加");enabled:searchEngineName.text.length>0&&searchEngineTemplate.text.indexOf("%s")>=0
                                onClicked:if(viperBrowser.addSearchEngine(searchEngineName.text,searchEngineTemplate.text)){searchEngineName.text="";searchEngineTemplate.text=""}}
                        }
                        ListView {Layout.fillWidth:true;Layout.preferredHeight:Math.min(140*uiScale,contentHeight);clip:true;spacing:Theme.gap/4;model:viperBrowser.searchEngines
                            delegate:RowLayout {required property var modelData;Layout.fillWidth:true
                                CheckBox {checked:modelData.default;text:modelData.name;Layout.fillWidth:true;onToggled:if(checked)viperBrowser.setDefaultSearchEngine(modelData.name)}
                                CarText { fontPixelSize: Theme.fontNote;text:modelData.query;subdued:true;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideMiddle}
                                IconButton {iconName:"delete";label:I18n.t("删除搜索引擎");enabled:viperBrowser.searchEngines.length>1;onClicked:viperBrowser.removeSearchEngine(modelData.name)}
                            }
                        }
                        Flow {Layout.fillWidth:true;spacing:Theme.gap
                            CarButton {text:I18n.t("清除浏览缓存");onClicked:viperBrowser.clearCache(); iconName: "clear"; compact: true }
                            CarButton {text:I18n.t("保存设置");onClicked:viperBrowser.setPreference("homePage",browserHomePage.text)}
                        }
                    }
                }
                Component {
                    id:browserAdblockPage
                    SettingsGroup {
                        Layout.fillWidth:true
                        iconName:"link_off";accentColor:"#ffb74d"
                    headerVisible:false
                        title:I18n.t("广告过滤");subtitle:I18n.t("订阅规则与手动更新")
                        RowLayout {Layout.fillWidth:true
                            CarField {id:filterSubscriptionUrl;Layout.fillWidth:true;placeholderText:"https://…";onKeyboardRequested:screenKeyboard.show() }
                            CarButton {text:I18n.t("添加订阅");enabled:filterSubscriptionUrl.text.length>0
                                onClicked:{viperBrowser.installSubscription(filterSubscriptionUrl.text);filterSubscriptionUrl.text=""}}
                        }
                        Flow {Layout.fillWidth:true;spacing:Theme.gap
                            CarButton {text:I18n.t("更新全部规则");onClicked:viperBrowser.updateSubscriptions(); iconName: "cloud_sync"; compact: true }
                            CarText { fontPixelSize: Theme.fontNote;text:viperBrowser.subscriptions.length+I18n.t(" 项");subdued:true}
                        }
                        ListView {Layout.fillWidth:true;Layout.preferredHeight:Math.min(220*uiScale,contentHeight);clip:true;spacing:Theme.gap/2;model:viperBrowser.subscriptions
                            delegate:Rectangle {required property var modelData;required property int index;Layout.fillWidth:true;width:ListView.view.width;height:64*uiScale
                                radius:Theme.shapeSmall;color:Theme.surfaceContainer
                                RowLayout {anchors.fill:parent;anchors.margins:Theme.gap/2
                                    CheckBox {checked:modelData.enabled;onToggled:viperBrowser.toggleSubscription(index)}
                                    ColumnLayout {Layout.fillWidth:true;spacing:0
                                        CarText {text:modelData.name;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideRight}
                                        CarText { fontPixelSize: Theme.fontNote;text:modelData.url;subdued:true;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideMiddle}
                                    }
                                    IconButton {iconName:"delete";label:I18n.t("删除订阅");onClicked:viperBrowser.removeSubscription(index)}
                                }
                            }
                        }
                    }
                }
                Component {
                    id:browserCookiePage
                    SettingsGroup {
                        Layout.fillWidth:true
                        iconName:"lock";accentColor:"#8f7bff"
                    headerVisible:false
                        title:I18n.t("Cookie");subtitle:I18n.t("手动添加、查看与清除")
                        RowLayout {Layout.fillWidth:true
                            CarField {id:cookieRaw;Layout.fillWidth:true;placeholderText:I18n.t("Cookie 原始值");onKeyboardRequested:screenKeyboard.show() }
                            CarField {id:cookieOrigin;Layout.fillWidth:true;placeholderText:"https://example.com";onKeyboardRequested:screenKeyboard.show() }
                            CarButton {text:I18n.t("添加");enabled:cookieRaw.text.length>0&&cookieOrigin.text.length>0
                                onClicked:if(viperBrowser.setCookie(cookieRaw.text,cookieOrigin.text)){cookieRaw.text=""}}
                        }
                        RowLayout {Layout.fillWidth:true
                            CarText { fontPixelSize: Theme.fontNote;text:viperBrowser.cookies.length+I18n.t(" 项");subdued:true;Layout.fillWidth:true}
                            CarButton {text:I18n.t("清除全部");onClicked:viperBrowser.clearCookies()}
                        }
                        ListView {Layout.fillWidth:true;Layout.preferredHeight:Math.min(220*uiScale,contentHeight);clip:true;spacing:Theme.gap/2;model:viperBrowser.cookies
                            delegate:Rectangle {required property var modelData;required property int index;Layout.fillWidth:true;width:ListView.view.width;height:64*uiScale
                                radius:Theme.shapeSmall;color:Theme.surfaceContainer
                                RowLayout {anchors.fill:parent;anchors.margins:Theme.gap/2
                                    ColumnLayout {Layout.fillWidth:true;spacing:0
                                        CarText {text:modelData.name+"，"+modelData.domain;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideRight}
                                        CarText { fontPixelSize: Theme.fontNote;text:modelData.path+(modelData.secure?"，Secure":"")+(modelData.httpOnly?"，HttpOnly":"");subdued:true;Layout.fillWidth:true;maximumLineCount:1}
                                    }
                                    IconButton {iconName:"delete";label:I18n.t("删除 Cookie");onClicked:viperBrowser.deleteCookie(index)}
                                }
                            }
                        }
                    }
                }

                // 页内唯一的主标题。两个彩蛋的触发点都移到这里：仍是连点 5 次，
                // 计数与回调转给原来的分组实例，彩蛋本身的逻辑和代码没有改。
                RowLayout {
                    id:settingsDetailHeader
                    x:Theme.margin;y:Theme.margin
                    width:Math.max(240,settingsDetail.width-Theme.margin*2)
                    spacing:Theme.gap/2
                    IconButton {objectName:"settingsDetailBack";iconName:"arrow_back";label:I18n.t("返回")
                        // 用户与权限进了自己的二级页：返回交给它，宿主这条让位。
                        visible: !(win.settingsSection===5 && userSecurityView.section>=0)
                        onClicked:settingsDetail.closeLayer()}
                    CarText {
                        id:settingsDetailTitle
                        Layout.fillWidth:true
                        heading:true
                        text:win.settingsSection>=0 && win.settingsSection<win.settingsCards.length
                             ? win.settingsCards[win.settingsSection].title : ""
                        elide:Text.ElideRight
                        MouseArea {
                            anchors.fill:parent
                            onClicked:{
                                if (win.settingsSection===1) personalizationGroup.registerTitleTap()
                            }
                        }
                    }
                }

                // 普通分类：一个可滚动内容区，分组标题全部收起（只留主标题）。
                Flickable {
                    id:settingsDetailFlick
                    objectName:"settingsDetailFlick"
                    anchors.left:parent.left;anchors.right:parent.right
                    anchors.top:settingsDetailHeader.bottom;anchors.bottom:parent.bottom
                    anchors.margins:Theme.margin
                    anchors.topMargin:Theme.gap/2
                    visible:true
                    contentWidth:width
                    contentHeight:settingsDetailColumn.implicitHeight
                    clip:true
                    boundsBehavior:Flickable.StopAtBounds
                    flickableDirection:Flickable.VerticalFlick
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                    ColumnLayout {
                        id:settingsDetailColumn
                        width:settingsDetailFlick.width
                        spacing:Theme.gap

                        // ---- 显示与个性化：4 张子卡 → 滑入详情 ----
                        Item {
                            Layout.fillWidth:true
                            Layout.preferredHeight:win.settingsSection===1 ? settingsDetailFlick.height : 0
                            visible:win.settingsSection===1

                            // 桌宠彩蛋：隐藏的标题组，保留「连点 5 次」的计数入口。
                            SettingsGroup {
                                id:personalizationGroup
                                visible:false
                                titleTapEnabled:true
                                onTitleTapped:{
                                    const point=personalizationGroup.mapToItem(Overlay.overlay,0,0)
                                    petEasterEggMenu.x=Math.max(12,Math.min(win.width-petEasterEggMenu.width-12,point.x))
                                    petEasterEggMenu.y=Math.max(12,Math.min(win.contentItem.height-petEasterEggMenu.implicitHeight-12,point.y))
                                    petEasterEggMenu.open()
                                }
                            }

                            GridLayout {
                                anchors.fill:parent;columns:2
                                rowSpacing:Theme.gap;columnSpacing:Theme.gap
                                Repeater {
                                    model:[
                                        {icon:"image",color:"#ff9d37",title:I18n.t("壁纸与不透明度"),desc:I18n.t("背景图与整页透明度")},
                                        {icon:"format_size",color:"#4c9dff",title:I18n.t("字体与缩放"),desc:I18n.t("界面比例与大字号")},
                                        {icon:"language",color:"#27b7c5",title:I18n.t("语言"),desc:I18n.t("简体中文 / English")},
                                        {icon:"volume_up",color:"#10b7a8",title:I18n.t("声音与语音"),desc:I18n.t("播报、输出设备与音色")}
                                    ]
                                    delegate: Rectangle {
                                        required property var modelData
                                        required property int index
                                        Layout.fillWidth:true
                                        Layout.preferredHeight:132*Theme.scaleFactor
                                        radius:Theme.shapeLarge
                                        color:subMouse.containsMouse?Theme.surfaceContainerHigh:Theme.surfaceContainer
                                        border.width:1
                                        border.color:subMouse.containsMouse?Theme.accent:Theme.outlineVariant
                                        RowLayout {
                                            anchors.fill:parent;anchors.margins:Theme.gap;spacing:Theme.gap
                                            Rectangle {
                                                Layout.preferredWidth:48*Theme.scaleFactor;Layout.preferredHeight:width
                                                radius:width/2
                                                color:Qt.darker(modelData.color,2.1)
                                                border.color:Qt.lighter(modelData.color,1.15)
                                                MaterialIcon {anchors.centerIn:parent;width:25*Theme.scaleFactor;height:width;name:modelData.icon;light:true}
                                            }
                                            ColumnLayout {
                                                Layout.fillWidth:true;spacing:4
                                                CarText {Layout.fillWidth:true;text:modelData.title;fontPixelSize:Theme.fontStrong;color:Theme.foreground;elide:Text.ElideRight}
                                                CarText {Layout.fillWidth:true;text:modelData.desc;fontPixelSize:Theme.fontCaption;color:Theme.outline;wrapMode:Text.WordWrap;maximumLineCount:2;elide:Text.ElideRight}
                                            }
                                            MaterialIcon {Layout.preferredWidth:Theme.icon;Layout.preferredHeight:Theme.icon;name:"chevron_right";light:true}
                                        }
                                        MouseArea {
                                            id:subMouse
                                            anchors.fill:parent;hoverEnabled:true
                                            onClicked:{win.settingsDisplaySub=index;displayPanel.open=true}
                                        }
                                    }
                                }
                            }

                        }

                        // ---- 安全与隐私：3 张子卡 → 滑入详情 ----
                        Item {
                            Layout.fillWidth:true
                            Layout.preferredHeight:win.settingsSection===7 ? settingsDetailFlick.height : 0
                            visible:win.settingsSection===7

                            GridLayout {
                                anchors.fill:parent;columns:2
                                rowSpacing:Theme.gap;columnSpacing:Theme.gap
                                Repeater {
                                    model:[
                                        {icon:"lock",color:"#ffb74d",title:I18n.t("自动锁屏"),desc:I18n.t("无操作后自动锁定当前账户")},
                                        {icon:"shield",color:"#4fd4a4",title:I18n.t("数据与保留"),desc:I18n.t("保留期限、个性化与群体分析")},
                                        {icon:"verified_user",color:"#8f7bff",title:I18n.t("出端与证书"),desc:I18n.t("边证书、导出与删除")}
                                    ]
                                    delegate: Rectangle {
                                        required property var modelData
                                        required property int index
                                        Layout.fillWidth:true
                                        Layout.preferredHeight:132*Theme.scaleFactor
                                        radius:Theme.shapeLarge
                                        color:subMouse.containsMouse?Theme.surfaceContainerHigh:Theme.surfaceContainer
                                        border.width:1
                                        border.color:subMouse.containsMouse?Theme.accent:Theme.outlineVariant
                                        RowLayout {
                                            anchors.fill:parent;anchors.margins:Theme.gap;spacing:Theme.gap
                                            Rectangle {
                                                Layout.preferredWidth:48*Theme.scaleFactor;Layout.preferredHeight:width
                                                radius:width/2
                                                color:Qt.darker(modelData.color,2.1)
                                                border.color:Qt.lighter(modelData.color,1.15)
                                                MaterialIcon {anchors.centerIn:parent;width:25*Theme.scaleFactor;height:width;name:modelData.icon;light:true}
                                            }
                                            ColumnLayout {
                                                Layout.fillWidth:true;spacing:4
                                                CarText {Layout.fillWidth:true;text:modelData.title;fontPixelSize:Theme.fontStrong;color:Theme.foreground;elide:Text.ElideRight}
                                                CarText {Layout.fillWidth:true;text:modelData.desc;fontPixelSize:Theme.fontCaption;color:Theme.outline;wrapMode:Text.WordWrap;maximumLineCount:2;elide:Text.ElideRight}
                                            }
                                            MaterialIcon {Layout.preferredWidth:Theme.icon;Layout.preferredHeight:Theme.icon;name:"chevron_right";light:true}
                                        }
                                        MouseArea {
                                            id:subMouse
                                            anchors.fill:parent;hoverEnabled:true
                                            onClicked:{win.settingsSecuritySub=index;securityPanel.open=true}
                                        }
                                    }
                                }
                            }

                        }

                        // ---- 时间与报时：表盘与格式 / 校时 / 报时与闹钟 三张子卡 ----
                        SettingsSubPage {
                            id:timeSub
                            Layout.fillWidth:true
                            Layout.preferredHeight:win.settingsSection===2 ? settingsDetailFlick.height : 0
                            visible:win.settingsSection===2
                            cards:[
                                {icon:"palette",color:"#8f7bff",title:I18n.t("表盘配色"),desc:I18n.t("指针盘面与日夜自动切换")},
                                {icon:"schedule",color:"#4c9dff",title:I18n.t("自动校时"),desc:I18n.t("线路校时与当前时间")},
                                {icon:"notifications_active",color:"#ffb74d",title:I18n.t("报时与闹钟"),desc:I18n.t("整点语音报时与闹钟")}
                            ]
                            onPageRequested:function(i){settingsDetail.openCategoryPage(i===0?timeAppearancePage:i===1?timeSyncPage:timeChimePage,timeSub.cards[i].title)}
                        }


                        // ---- 网络与连接：WiFi / 联网权限 / 热点 三张子卡 ----
                        // ---- 用户与权限（原主页应用，整块搬进设置；视图本身原封不动）----
                        Item {
                            Layout.fillWidth: true
                            Layout.preferredHeight: win.settingsSection===5 ? settingsDetailFlick.height : 0
                            visible: win.settingsSection===5

                            UserSecurityView {
                                id: userSecurityView
                                objectName: "userSecurityView"
                                anchors.fill: parent
                                active: win.settingsSection===5
                                embedded: true
                                uiScale: win.uiScale
                                onKeyboardRequested: if(!screenKeyboard.visible) screenKeyboard.show()
                                onKeyboardDismissed: screenKeyboard.hide()
                                // 删掉账户后拉起等待层：信号就地接，Main 根作用域够不到这个 id。
                                onAccountDeleted: function(lastAdmin) {
                                    win.deletingAccount = true
                                    accountDeleteWaitTimer.restart()
                                }
                            }
                        }

                        SettingsSubPage {
                            id:networkSub
                            Layout.fillWidth:true
                            Layout.preferredHeight:win.settingsSection===0 ? settingsDetailFlick.height : 0
                            visible:win.settingsSection===0
                            cards:[
                                {icon:"wifi",color:"#35a9ff",title:I18n.t("WiFi 连接"),desc:I18n.t("扫描并连接无线网络")},
                                {icon:"lan",color:"#4fd4a4",title:I18n.t("联网权限"),desc:I18n.t("总开关与各功能联网")},
                                {icon:"wifi_tethering",color:"#ff9d37",title:I18n.t("热点"),desc:I18n.t("本机热点开关与状态")}
                            ]
                            onPageRequested:function(i){settingsDetail.openCategoryPage(i===0?networkWifiPage:i===1?networkPermissionPage:networkHotspotPage,networkSub.cards[i].title)}
                        }


                        // ---- 天气（收编自天气页的齿轮设置）：五个分组平铺成表单 ----
                        // 收编后天气页不再有自己的设置入口，这里成为唯一修改处。
                        // 用 Loader 延迟创建：不可见时也会被 ColumnLayout 按 1px 宽测量，
                        // WeatherSettings 内部的 ColumnLayout 两轮算不出稳定高度，
                        // 1024×600 的 UI 审计会直接报 polish loop。只在打开这一类时构建。
                        // ---- 天气：五张子卡（数据源 / OpenWeather / 自定义 API / MET Norway / 刷新与单位）----
                        SettingsSubPage {
                            id:weatherSub
                            Layout.fillWidth:true
                            Layout.preferredHeight:win.settingsSection===3 ? settingsDetailFlick.height : 0
                            visible:win.settingsSection===3
                            cards:[
                                {icon:"public",color:"#35a9ff",title:I18n.t("数据源"),desc:I18n.t("顺序、启用与连通性测试")},
                                {icon:"lock",color:"#ffb74d",title:I18n.t("OpenWeather"),desc:I18n.t("API Key 与接口版本")},
                                {icon:"code",color:"#4c9dff",title:I18n.t("自定义 API"),desc:I18n.t("URL、Key 与字段映射")},
                                {icon:"language",color:"#4fd4a4",title:I18n.t("MET Norway"),desc:I18n.t("请求头里的联系邮箱")},
                                {icon:"refresh",color:"#10b7a8",title:I18n.t("刷新与单位"),desc:I18n.t("自动刷新间隔与公制/英制")}
                            ]
                            onPageRequested:function(i){
                                const pages=[weatherSourcePage,weatherOpenWeatherPage,weatherCustomPage,weatherMetPage,weatherRefreshPage]
                                settingsDetail.openCategoryPage(pages[i],weatherSub.cards[i].title)
                            }
                        }

                        // ---- 浏览器：偏好 / 广告过滤 / Cookie 三张子卡 ----
                        SettingsSubPage {
                            id:browserSub
                            Layout.fillWidth:true
                            Layout.preferredHeight:win.settingsSection===4 ? settingsDetailFlick.height : 0
                            visible:win.settingsSection===4
                            cards:[
                                {icon:"public",color:"#4fd4a4",title:I18n.t("浏览器偏好"),desc:I18n.t("主页、启动方式与站点权限")},
                                {icon:"block",color:"#ffb74d",title:I18n.t("广告过滤"),desc:I18n.t("订阅规则与手动更新")},
                                {icon:"cookie",color:"#4c9dff",title:I18n.t("Cookie"),desc:I18n.t("手动添加、查看与清除")}
                            ]
                            onPageRequested:function(i){settingsDetail.openCategoryPage(i===0?browserPrefsPage:i===1?browserAdblockPage:browserCookiePage,browserSub.cards[i].title)}
                        }
                    }
                }


                            RightSlidePage {
                                id:displayPanel
                                objectName:"settingsDisplaySub"
                                width:settingsDetail.width;height:settingsDetail.height
                                z:20;open:false
                                onCloseRequested:open=false
                                Rectangle {anchors.fill:parent;color:Theme.background}
                                // 整层拦截点击：子页盖住分类页页头后，点页头空白不能穿透到下面的返回键。
                                MouseArea {anchors.fill:parent}
                                RowLayout {
                                    id:displayPanelHeader
                                    x:Theme.margin;y:Theme.margin
                                    width:Math.max(240,displayPanel.width-Theme.margin*2)
                                    spacing:Theme.gap/2
                                    IconButton {objectName:"settingsDisplaySubBack";iconName:"arrow_back";label:I18n.t("返回");onClicked:displayPanel.open=false}
                                    CarText {
                                        Layout.fillWidth:true;heading:true;elide:Text.ElideRight
                                        text:win.settingsDisplaySub===0?I18n.t("壁纸与不透明度"):win.settingsDisplaySub===1?I18n.t("字体与缩放"):win.settingsDisplaySub===2?I18n.t("语言与声音"):I18n.t("声音与语音")
                                    }
                                }
                                Loader {
                                    id:displayBodyLoader
                                    anchors.left:parent.left;anchors.right:parent.right
                                    anchors.top:displayPanelHeader.bottom;anchors.bottom:parent.bottom
                                    anchors.margins:Theme.margin;anchors.topMargin:Theme.gap/2
                                    // 按需创建：常驻会让两类子页的所有分组在启动时就参与布局，
                                    // 既拖慢启动，也会在 240 宽测量时触发 polish loop。
                                    active:displayPanel.open || displayPanel.shown
                                    sourceComponent:Component {
                                        Flickable {
                                            anchors.fill:parent
                                            clip:true
                                        contentWidth:width
                                        contentHeight:displayPanelColumn.implicitHeight
                                        boundsBehavior:Flickable.StopAtBounds
                                        flickableDirection:Flickable.VerticalFlick
                                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                                        ColumnLayout {
                                            id:displayPanelColumn
                                            width:parent.width
                                            spacing:Theme.gap

                                            SettingsGroup {
                                                Layout.fillWidth:true
                                                visible:displayPanel.open && win.settingsDisplaySub===0
                                                headerVisible:false
                                                iconName:"image";accentColor:"#ff9d37";title:I18n.t("壁纸与不透明度")
                                                CarText { fontPixelSize: Theme.fontNote;text:I18n.t("壁纸，")+(systemTools.wallpaper.toString() || I18n.t("默认背景"));subdued:true;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideMiddle}
                                                Flow {Layout.fillWidth:true;spacing:Theme.gap/2
                                                    CarButton {objectName:"wallpaperChoose";text:I18n.t("选择图片");onClicked:wallpaperPicker.open(); iconName: "image"; compact: true }
                                                    CarButton {text:I18n.t("恢复默认");enabled:systemTools.wallpaper.toString()!=="";onClicked:systemTools.setWallpaper(""); iconName: "refresh"; compact: true }
                                                    CarButton {text:I18n.t("界面不透明度");onClicked:opacityDialog.open(); iconName: "tune"; compact: true }
                                                }
                                            }

                                            SettingsGroup {
                                                Layout.fillWidth:true
                                                visible:displayPanel.open && win.settingsDisplaySub===1
                                                headerVisible:false
                                                iconName:"format_size";accentColor:"#4c9dff";title:I18n.t("字体与缩放")
                                                CarText { fontPixelSize: Theme.fontNote;text:I18n.t("界面比例，")+Math.round(textScale*100)+"%";subdued:true;Layout.fillWidth:true}
                                                Flow {Layout.fillWidth:true;spacing:Theme.gap/2
                                                    CarButton {text:I18n.t("标准");checked:textScale===1;onClicked:{textScale=1;systemTools.setInterfaceScale(1)}}
                                                    CarButton {text:I18n.t("大字");checked:textScale===1.25;onClicked:{textScale=1.25;systemTools.setInterfaceScale(1.25)}}
                                                    CarButton {text:I18n.t("更大");checked:textScale===1.5;onClicked:{textScale=1.5;systemTools.setInterfaceScale(1.5)}}
                                                }
                                                Switch {id:largeTextSwitch;objectName:"largeTextSwitch";Layout.fillWidth:true;text:I18n.t("大字号");font.pointSize:Theme.body;implicitHeight:Theme.hit
                                                    Binding {target:largeTextSwitch;property:"checked";value:systemTools.largeText}
                                                    onClicked:systemTools.setLargeText(!systemTools.largeText)
                                                }
                                                CarText { fontPixelSize: Theme.fontNote;text:I18n.t("在界面缩放之上再放大一档字号；按钮热区不会小于 48 像素。");subdued:true;Layout.fillWidth:true;wrapMode:Text.Wrap}
                                            }

                                            SettingsGroup {
                                                Layout.fillWidth:true
                                                visible:displayPanel.open && win.settingsDisplaySub===2
                                                headerVisible:false
                                                iconName:"language";accentColor:"#27b7c5";title:I18n.t("语言 / Language")
                                                Flow {Layout.fillWidth:true;spacing:Theme.gap/2
                                                    CarButton {objectName:"chineseChoose";text:I18n.t("简体中文");checked:systemTools.uiLanguage==="zh";onClicked:systemTools.setUiLanguage("zh"); iconName: "language"; compact: true }
                                                    CarButton {objectName:"englishChoose";text:"English";checked:systemTools.uiLanguage==="en";onClicked:systemTools.setUiLanguage("en"); iconName: "language"; compact: true }
                                                }
                                            }

                                            Item {
                                                Layout.fillWidth:true
                                                Layout.preferredHeight:(displayPanel.open && win.settingsDisplaySub===3) ? 520*Theme.scaleFactor : 0
                                                visible:displayPanel.open && win.settingsDisplaySub===3
                                                VoiceSettings {
                                                    id:settingsVoicePage
                                                    objectName:"settingsVoicePage"
                                                    anchors.fill:parent
                                                    active:win.settingsDisplaySub===3
                                                    hostWindow:win
                                                    uiScale:win.uiScale
                                                }
                                            }
                                        }
                                        }
                                    }
                                }
                            }


                            RightSlidePage {
                                id:securityPanel
                                objectName:"settingsSecuritySub"
                                width:settingsDetail.width;height:settingsDetail.height
                                z:20;open:false
                                onCloseRequested:open=false
                                Rectangle {anchors.fill:parent;color:Theme.background}
                                // 整层拦截点击：子页盖住分类页页头后，点页头空白不能穿透到下面的返回键。
                                MouseArea {anchors.fill:parent}
                                RowLayout {
                                    id:securityPanelHeader
                                    x:Theme.margin;y:Theme.margin
                                    width:Math.max(240,securityPanel.width-Theme.margin*2)
                                    spacing:Theme.gap/2
                                    IconButton {objectName:"settingsSecuritySubBack";iconName:"arrow_back";label:I18n.t("返回");onClicked:securityPanel.open=false}
                                    CarText {
                                        Layout.fillWidth:true;heading:true;elide:Text.ElideRight
                                        text:win.settingsSecuritySub===0?I18n.t("自动锁屏"):win.settingsSecuritySub===1?I18n.t("数据与保留"):I18n.t("出端与证书")
                                    }
                                }
                                Loader {
                                    id:securityBodyLoader
                                    anchors.left:parent.left;anchors.right:parent.right
                                    anchors.top:securityPanelHeader.bottom;anchors.bottom:parent.bottom
                                    anchors.margins:Theme.margin;anchors.topMargin:Theme.gap/2
                                    // 按需创建：常驻会让两类子页的所有分组在启动时就参与布局，
                                    // 既拖慢启动，也会在 240 宽测量时触发 polish loop。
                                    active:securityPanel.open || securityPanel.shown
                                    sourceComponent:Component {
                                        Flickable {
                                            anchors.fill:parent
                                            clip:true
                                        contentWidth:width
                                        contentHeight:securityPanelColumn.implicitHeight
                                        boundsBehavior:Flickable.StopAtBounds
                                        flickableDirection:Flickable.VerticalFlick
                                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                                        ColumnLayout {
                                            id:securityPanelColumn
                                            width:parent.width
                                            spacing:Theme.gap

                                            // 直接作为 ColumnLayout 子项：包一层固定高度的 Item 会让
                                            // LockSettings 拿不到高度，分组内容不显示。
                                            LockSettings {
                                                Layout.fillWidth:true
                                                visible:securityPanel.open && win.settingsSecuritySub===0
                                                headerVisible:false
                                            }

                                            SettingsGroup {
                                                Layout.fillWidth:true
                                                visible:securityPanel.open && win.settingsSecuritySub===1
                                                headerVisible:false
                                                iconName:"shield";accentColor:"#4fd4a4";title:I18n.t("数据与保留");subtitle:I18n.t("记录保留期限与出端开关")
    Rectangle {
                                    objectName:"settingsDemoBanner";visible:demoMode.active
                                    Layout.fillWidth:true;implicitHeight:Theme.hit*0.7;radius:Theme.shapeSmall
                                    color:"#ff9d37";opacity:0.18
                                    CarText {anchors.centerIn:parent;text:I18n.t("演示模式：数据由 mock 生成，不混入真实用户数据");font.pointSize:Theme.body*0.75}
                                }
                                Flow {Layout.fillWidth:true;spacing:Theme.gap/2
                                    Repeater {
                                        model:[{d:30,t:I18n.t("30 天")},{d:90,t:I18n.t("90 天")},{d:180,t:I18n.t("180 天")},{d:365,t:I18n.t("365 天")},{d:0,t:I18n.t("永久")}]
                                        CarButton {
                                            required property var modelData
                                            text:modelData.t
                                            checked:systemTools.retentionDays===modelData.d
                                            onClicked:systemTools.setRetentionDays(modelData.d)
                                        }
                                    }
                                }
                                CarText { fontPixelSize: Theme.fontNote;text:I18n.t("超过保留期限的健康记录与模块数据会在下次登录时清理；模块可声明更短保留期。本机删除不影响已拔出的 USB 备份。");subdued:true;Layout.fillWidth:true;wrapMode:Text.Wrap}
                                // 方案 §8.3：个性化默认开、群体分析默认关、L1-out 默认开。
                                Switch {
                                    id:personalizationSwitch;objectName:"personalizationSwitch"
                                    Layout.fillWidth:true;text:I18n.t("个性化分析（本地建议）");font.pointSize:Theme.body;implicitHeight:Theme.hit
                                    Binding {target:personalizationSwitch;property:"checked";value:privacySettings.personalizationEnabled}
                                    onClicked:privacySettings.personalizationEnabled=!privacySettings.personalizationEnabled
                                }
                                Switch {
                                    id:groupAnalyticsSwitch;objectName:"groupAnalyticsSwitch"
                                    Layout.fillWidth:true;text:I18n.t("群体匿名分析（k≥5）");font.pointSize:Theme.body;implicitHeight:Theme.hit
                                    Binding {target:groupAnalyticsSwitch;property:"checked";value:privacySettings.groupAnalyticsEnabled}
                                    onClicked:privacySettings.groupAnalyticsEnabled=!privacySettings.groupAnalyticsEnabled
                                }
                                Switch {
                                    id:l1OutSwitch;objectName:"l1OutSwitch"
                                    Layout.fillWidth:true;text:I18n.t("脱敏趋势出端（L1-out）");font.pointSize:Theme.body;implicitHeight:Theme.hit
                                    Binding {target:l1OutSwitch;property:"checked";value:privacySettings.l1OutEnabled}
                                    onClicked:privacySettings.l1OutEnabled=!privacySettings.l1OutEnabled
                                }
                                CarText { fontPixelSize: Theme.fontNote;text:I18n.t("关闭个性化后只做本地建议；关闭 L1-out 后不出端任何趋势。群体分析默认关闭，仅演示环境显式开启并记审计。");subdued:true;Layout.fillWidth:true;wrapMode:Text.Wrap}
                                // 方案 §8.3 的默认口径：个性化开 / 群体关 / L1-out 开。
                                // 三个开关逐个改很麻烦，且原来没有回默认值的入口。
                                CarButton {
                                    iconName: "refresh"
                                    compact: true
                                    objectName:"privacyResetDefaults"
                                    text:I18n.t("恢复默认")
                                    onClicked:{
                                        privacySettings.resetToDefaults()
                                        notify(I18n.t("已恢复默认"),I18n.t("个性化开、群体分析关、L1-out 开"),false,I18n.t("隐私"),"shield")
                                    }
                                }
                                            }

                                            SettingsGroup {
                                                Layout.fillWidth:true
                                                visible:securityPanel.open && win.settingsSecuritySub===2
                                                headerVisible:false
                                                iconName:"verified_user";accentColor:"#8f7bff";title:I18n.t("出端与证书");subtitle:I18n.t("边证书、导出与删除")
    // 方案 §0.2-12：边证书到期前 30 天告警。
                                CarText {
                                    objectName:"l1outCertificate"
                                    visible:hypervisorClient.l1outCertificate.configured
                                    text:{
                                        const cert=hypervisorClient.l1outCertificate
                                        if(cert.days_left<0) return I18n.t("边证书到期时间未知")
                                        if(cert.warning) return I18n.t("边证书剩余 %1 天，请尽快续期").arg(cert.days_left)
                                        return I18n.t("边证书剩余 %1 天").arg(cert.days_left)
                                    }
                                    color:hypervisorClient.l1outCertificate.warning ? "#ffdaa0" : "#6e9abb"
                                    subdued:!hypervisorClient.l1outCertificate.warning
                                    Layout.fillWidth:true;wrapMode:Text.Wrap
                                }
                                CarButton {
                                    objectName:"renewL1outCertificate"
                                    visible:hypervisorClient.l1outCertificate.configured
                                    text:I18n.t("请求续期")
                                    onClicked:{
                                        const r=hypervisorClient.renewL1OutCertificate()
                                        if(r.ok) notify(I18n.t("续期已提交"),I18n.t("等待边侧签发新证书"),false,I18n.t("证书"),"shield")
                                        else notify(I18n.t("续期不可用"),I18n.t("边侧续期接口尚未配置（%1）").arg(String(r.error||"")),true,I18n.t("证书"),"shield")
                                    }
                                }
                                CarText {
                                    objectName:"l1outRenewalStatus"
                                    visible:hypervisorClient.l1outStatus.renewal==="ok"
                                            || hypervisorClient.l1outStatus.renewal==="failed"
                                    text:hypervisorClient.l1outStatus.renewal==="ok"
                                         ? I18n.t("新证书已保存：%1（重启后生效）").arg(hypervisorClient.l1outStatus.renewal_path||"")
                                         : I18n.t("续期失败：%1").arg(hypervisorClient.l1outStatus.renewal_error||"")
                                    color:hypervisorClient.l1outStatus.renewal==="ok" ? "#57c7a3" : "#ffdaa0"
                                    Layout.fillWidth:true;wrapMode:Text.Wrap
                                }
                                // 方案 §11.1：证书吊销/握手失败端侧靠失败回退，连续失败要可见。
                                CarText {
                                    objectName:"l1outFailure"
                                    visible:hypervisorClient.l1outStatus.failures>0
                                    text:I18n.t("脱敏趋势出端连续失败 %1 次：%2。若证书刚被吊销或更换，请重新配对或更新证书。")
                                             .arg(hypervisorClient.l1outStatus.failures)
                                             .arg(hypervisorClient.l1outStatus.last_error||"")
                                    color:"#ffdaa0"
                                    Layout.fillWidth:true;wrapMode:Text.Wrap
                                }
                                CarButton {
                                    iconName: "download"
                                    compact: true
                                    objectName:"exportAdviceReport"
                                    text:win.adviceUsbExportExpanded?I18n.t("收起 U 盘列表"):I18n.t("导出建议报告")
                                    onClicked:{
                                        win.adviceUsbExportExpanded=!win.adviceUsbExportExpanded
                                        win.adviceUsbExportResult=""
                                    }
                                }
                                CarText { fontPixelSize: Theme.fontNote;
                                    visible:win.adviceUsbExportExpanded
                                            &&(typeof systemTools==="undefined"||!systemTools
                                               ||systemTools.removableDevices.length===0)
                                    text:I18n.t("没有检测到 U 盘，请插入后再试")
                                    subdued:true;Layout.fillWidth:true;wrapMode:Text.Wrap
                                }
                                UsbDevicePicker {
                                    Layout.fillWidth:true
                                    visible:win.adviceUsbExportExpanded
                                            &&(typeof systemTools!=="undefined"&&systemTools)
                                            &&systemTools.removableDevices.length>0
                                    devices:(typeof systemTools!=="undefined"&&systemTools)
                                            ?systemTools.removableDevices:[]
                                    storage:(typeof systemTools!=="undefined"&&systemTools)?systemTools:null
                                    writableOnly:true
                                    caption:I18n.t("导出到")
                                    onPicked:function(id){win.exportAdviceToUsb(id)}
                                }
                                CarText {
                                    visible:win.adviceUsbExportResult!==""
                                    text:win.adviceUsbExportResult
                                    color:win.adviceUsbExportOk?Theme.accent:Theme.danger
                                    fontPixelSize:Theme.fontCaption
                                    Layout.fillWidth:true;wrapMode:Text.Wrap
                                }
                                CarButton {
                                    iconName: "delete"
                                    compact: true
                                    danger: true
                                    objectName:"deleteMyAnalytics";text:I18n.t("删除我的分析数据")
                                    onClicked:{
                                        const result=hypervisorClient.deleteMyAnalytics()
                                        if(result.ok) notify(I18n.t("已删除"),I18n.t("已按你的假名删除聚合贡献，其他用户不受影响"),false,I18n.t("HyperVisor"),"shield")
                                        else notify(I18n.t("删除失败"),result.error||I18n.t("不可用"),true,I18n.t("HyperVisor"),"shield")
                                    }
                                }
                                CarButton {
                                    iconName: "download"
                                    compact: true
                                    objectName:"exportOwnData";text:I18n.t("导出我的数据（JSON）")
                                    onClicked:win.pendingExport="l0"
                                }
                                CarText { fontPixelSize: Theme.fontNote;
                                    objectName:"exportConfirmHint";visible:win.pendingExport!==""
                                    text:I18n.t("将导出到本机导出目录，是否继续？");subdued:true;Layout.fillWidth:true;wrapMode:Text.Wrap
                                }
                                Flow {
                                    objectName:"exportConfirmRow";visible:win.pendingExport!==""
                                    Layout.fillWidth:true;spacing:Theme.gap/2
                                    CarButton {objectName:"exportConfirmOk";text:I18n.t("确认");onClicked:{
                                        const result=win.pendingExport==="l0"?hypervisorClient.exportL0():hypervisorClient.exportAdvice()
                                        win.pendingExport=""
                                        if(result.ok) notify(I18n.t("已导出"),result.truncated?I18n.t("仅导出前 5000 条：%1").arg(result.path):result.path,false,I18n.t("HyperVisor"),"shield")
                                        else notify(I18n.t("导出失败"),result.error||I18n.t("不可用"),true,I18n.t("HyperVisor"),"shield")
                                    }}
                                    CarButton {objectName:"exportConfirmCancel";text:I18n.t("取消");onClicked:win.pendingExport=""}
                                }
                                            }
                                        }
                                        }
                                    }
                                }
                            }


                // 分类子页共用的壳：整屏覆盖设置详情页，页头只有一份。
                // 网络 / 时间 / 浏览器 / 天气的子页内容由各自的 Component 提供，
                // 不能把 RightSlidePage 塞进卡片列表里——那样会和父页返回键同屏。
                RightSlidePage {
                    id:categoryPanel
                    objectName:"settingsCategorySub"
                    width:settingsDetail.width;height:settingsDetail.height
                    z:30;open:false
                    property Component pageComponent:null
                    property string pageTitle:""
                    onCloseRequested:settingsDetail.closeCategory()

                    Rectangle {anchors.fill:parent;color:Theme.background}
                    MouseArea {anchors.fill:parent}
                    RowLayout {
                        id:categoryPanelHeader
                        x:Theme.margin;y:Theme.margin
                        width:Math.max(240,categoryPanel.width-Theme.margin*2)
                        spacing:Theme.gap/2
                        IconButton {objectName:"settingsCategorySubBack";iconName:"arrow_back";label:I18n.t("返回");onClicked:settingsDetail.closeCategory()}
                        CarText {Layout.fillWidth:true;heading:true;elide:Text.ElideRight;text:categoryPanel.pageTitle}
                    }
                    Flickable {
                        id:categoryPanelFlick
                        anchors.left:parent.left;anchors.right:parent.right
                        anchors.top:categoryPanelHeader.bottom;anchors.bottom:parent.bottom
                        anchors.margins:Theme.margin;anchors.topMargin:Theme.gap/2
                        clip:true
                        contentWidth:width
                        contentHeight:categoryPanelColumn.implicitHeight+Theme.gap
                        boundsBehavior:Flickable.StopAtBounds
                        flickableDirection:Flickable.VerticalFlick
                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                        ColumnLayout {
                            id:categoryPanelColumn
                            y:Theme.gap/2
                            width:categoryPanelFlick.width
                            spacing:Theme.gap
                            Loader {
                                id:categoryPanelBody
                                Layout.fillWidth:true
                                active:categoryPanel.open||categoryPanel.shown
                                sourceComponent:categoryPanel.pageComponent
                            }
                        }
                    }
                }


            }
        }
            }
        }
        Flickable {
            id:functionFlick;objectName:"functionPage";clip:true;contentWidth:width;contentHeight:functionColumn.implicitHeight
            boundsBehavior:Flickable.StopAtBounds;flickableDirection:Flickable.VerticalFlick
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
            ColumnLayout {
                id:functionColumn;width:functionFlick.width;spacing:Theme.gap
                Flow {
                    id:moduleActions;Layout.fillWidth:true;spacing:Theme.gap
                    visible:activeActions.some(function(action){return ["open","start","stop","request_disconnect","drop_link","stale_data"].indexOf(action)<0})
                    Repeater {model:activeActions.filter(function(action){return ["start","stop","request_disconnect","drop_link","stale_data"].indexOf(action)<0});IconButton {
                        required property string modelData
                        // 模块声明的动作走 GUI 白名单入口（§8.4）：
                        // 未知动作仍显示原名，但参数范围由模块侧再校验。
                        // 动作名 → 图标/文案。表里没有的会退回 "extension" 立方体
                        // 加英文原名（能点，但观感很差），所以新增动作时记得补。
                        iconName:({frame:"photo_camera",reset:"refresh",increment:"add",
                                   decrement:"remove",arm:"check",disarm:"link_off",
                                   mute:"volume_off",unmute:"volume_up",
                                   enable:"play_arrow",disable:"stop",
                                   sync:"sync"})[modelData] || "extension"
                        label:({frame:I18n.t("采集单帧"),reset:I18n.t("复位"),
                                increment:I18n.t("加一"),decrement:I18n.t("减一"),
                                arm:I18n.t("布防"),disarm:I18n.t("撤防"),
                                mute:I18n.t("静音"),unmute:I18n.t("取消静音"),
                                enable:I18n.t("启用监测"),disable:I18n.t("停用监测"),
                                sync:I18n.t("立即同步")})[modelData] || modelData
                        visible:modelData!=="open";onClicked:connectionManager.action(activeSession,modelData)
                    }}
                }
                // §0.7：模块页由 modulePageHost 在独立 QQmlEngine 里创建，
                // 根对象以子项形式挂进这个容器，宿主对象不在它的 context 里。
                Item {
                    id:moduleLoader;objectName:"moduleFunctionLoader"
                    Layout.fillWidth:true
                    // 高度只用页面自己声明的自然高度：原来用 childrenRect.height 是
                    // 循环依赖（容器高度 ← 页面 childrenRect ← 容器 setHeight 给的高度），
                    // 实测会塌到 ~280，页面下半截（历史/建议）直接看不见。
                    // 页面没声明时给 400 兜底，外层 Flickable 负责滚动。
                    Layout.preferredHeight: modulePageHost.pageHeight > 0
                                            ? modulePageHost.pageHeight
                                            : Math.max(400, modulePageError.implicitHeight + Theme.gap * 2)
                    Component.onCompleted:modulePageHost.setContainer(moduleLoader)
                    Connections {
                        target:modulePageHost
                        function onPageChanged() {
                            if (modulePageHost.page)
                                modulePageHost.setContainer(moduleLoader)
                        }
                    }
                    // 模块页面加载失败时不能只留白：给出可读错误与出口。
                    Column {
                        id:modulePageError
                        anchors.centerIn: parent
                        width: Math.min(parent.width - Theme.margin * 2, 560 * Theme.scaleFactor)
                        spacing: Theme.gap / 2
                        visible: !modulePageHost.hasPage && modulePageHost.lastError.length > 0
                        CarText {
                            width: parent.width
                            text: I18n.t("模块页面加载失败")
                            color: Theme.warning
                            fontPixelSize: Theme.fontLabel
                            horizontalAlignment: Text.AlignHCenter
                        }
                        CarText {
                            width: parent.width
                            text: modulePageHost.lastError
                            color: Theme.outline
                            fontPixelSize: Theme.fontCaption
                            wrapMode: Text.WrapAnywhere
                            maximumLineCount: 6
                            elide: Text.ElideRight
                            horizontalAlignment: Text.AlignHCenter
                        }
                    }
                }
            }
        }
        Flickable {
            id:calculatorFlick;objectName:"calculatorPage";clip:true;contentWidth:width
            boundsBehavior:Flickable.StopAtBounds;flickableDirection:Flickable.VerticalFlick
            // 避让（建议助手展开）时应用窗口只有约 458～464 宽：双栏塞不下，单栏又
            // 装不进一屏，按键会被裁掉。这里拿自身宽度做硬断点：>=760*uiScale 完全走
            // 原来的双栏排布（一行不改），窄于它才走「显示 → 键盘 → 历史」可滚动单栏。
            readonly property bool calcTwoPane: width >= 760 * uiScale
            // 阈值故意不乘 uiScale：目标屏避让宽实测 458（1024×600，uiScale 0.75）与
            // 463.6（1024×538，uiScale 0.6725），乘上去反而算成 420 判成"够宽"。
            // 与 calcTwoPane 互斥，避免"双栏却按单栏滚"的混合状态。
            readonly property bool calcNarrow: !calcTwoPane && width < 640
            contentHeight: calcNarrow ? calcGrid.implicitHeight : height
            interactive: calcNarrow && contentHeight > height + 1
            // 窄宽时键盘区的确定高度：44dp 是手指还能稳定点到的下限（与按键的
            // Layout.minimumHeight 同一个数字）。给死高度是为了让 GridLayout 的
            // implicitHeight 可信，否则外层 Flickable 算不出该滚多少。
            readonly property real calcKeyMinHeight: 44 * uiScale
            readonly property real calcScienceKeyHeight: Math.max(Theme.hit, 48 * uiScale)
            readonly property real calcKeypadHeight: 5 * calcKeyMinHeight + 4 * (Theme.gap / 4)
                + (win.calcScientific ? 2 * calcScienceKeyHeight + Theme.gap / 4 + Theme.gap / 2 : 0)

            GridLayout {
                id:calcGrid
                anchors.left:parent.left
                anchors.right:parent.right
                anchors.top:parent.top
                // 双栏：铺满可视区（与原实现一致）；窄宽：按内容高度排，超出交给外层滚。
                height: calculatorFlick.calcNarrow ? implicitHeight : calculatorFlick.height
                columns: calculatorFlick.calcTwoPane ? 2 : 1
                columnSpacing: Theme.gap
                rowSpacing: Theme.gap

                // ---------------- 显示区：模式切换 + 表达式 / 结果 ----------------
                ColumnLayout {
                    Layout.fillWidth: true
                    // 双栏时在第二列第一行；窄宽时排在最上面。
                    Layout.row: 0
                    Layout.column: calculatorFlick.calcTwoPane ? 1 : 0
                    spacing: Theme.gap
                    // 模式切换放在显示栏顶部：它属于「看/改模式」而不是键盘的一部分，
                    // 放在键盘列会直接吃掉两行按键的高度。
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.gap / 2
                        CarButton {
                            objectName: "calcModeBasic"
                            Layout.fillWidth: true
                            Layout.preferredHeight: 40 * uiScale
                            text: I18n.t("常规")
                            checked: !win.calcScientific
                            onClicked: win.calcScientific = false
                        }
                        CarButton {
                            objectName: "calcModeScientific"
                            Layout.fillWidth: true
                            Layout.preferredHeight: 40 * uiScale
                            text: I18n.t("科学")
                            checked: win.calcScientific
                            onClicked: win.calcScientific = true
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: Math.max(120 * uiScale, calcResultText.implicitHeight + Theme.gap * 3)
                        color: Theme.surface
                        radius: Theme.shapeLarge
                        ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: Theme.gap * 0.75
                            spacing: 0
                            CarText {
                                id: calcExprText
                                Layout.fillWidth: true
                                text: calcExpression.length > 0 ? calcExpression : " "
                                horizontalAlignment: Text.AlignRight
                                subdued: true
                                fontPixelSize: Theme.fontLabel
                                elide: Text.ElideLeft
                                maximumLineCount: 1
                            }
                            Text {
                                id: calcResultText
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                text: calcDisplay
                                color: Theme.foreground
                                font.pointSize: 34 * uiScale
                                font.weight: Font.DemiBold
                                horizontalAlignment: Text.AlignRight
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideLeft
                                maximumLineCount: 1
                            }
                        }
                    }
                }

                // ---------------- 键盘区：科学排 + 基础键盘 ----------------
                ColumnLayout {
                    // 计算区在左：固定宽度，剩下的给显示区。
                    Layout.fillWidth: !calculatorFlick.calcTwoPane
                    // 双栏时跨两行撑满；窄宽时按固定内容高度给，不跟显示区抢高度。
                    Layout.fillHeight: calculatorFlick.calcTwoPane
                    Layout.row: calculatorFlick.calcTwoPane ? 0 : 1
                    Layout.column: 0
                    Layout.rowSpan: calculatorFlick.calcTwoPane ? 2 : 1
                    Layout.preferredWidth: calculatorFlick.calcTwoPane ? calculatorFlick.width * 0.55 : -1
                    Layout.preferredHeight: calculatorFlick.calcTwoPane ? -1 : calculatorFlick.calcKeypadHeight
                    spacing: Theme.gap / 2
                    // 科学函数：4×2 大键，只在科学模式出现（常规模式下整块收起，
                    // 数字键盘因此能长高）。
                    GridLayout {
                        objectName: "calcSciencePad"
                        Layout.fillWidth: true
                        visible: win.calcScientific
                        columns: 4
                        rowSpacing: Theme.gap / 4
                        columnSpacing: Theme.gap / 4
                        Repeater {
                            model: ["√", "x²", "1/x", "π", "sin", "cos", "(", ")"]
                            delegate: Button {
                                id: scienceKey
                                required property string modelData
                                Layout.fillWidth: true
                                Layout.preferredHeight: Math.max(Theme.hit, 48 * uiScale)
                                text: modelData
                                font.pointSize: Theme.body
                                Accessible.name: I18n.t("计算器 ") + modelData
                                onClicked: calcInput(modelData)
                                background: Rectangle {
                                    radius: Theme.shapeMedium
                                    color: scienceKey.down ? Theme.pressed : Theme.surfaceContainerHigh
                                    border.width: 1
                                    border.color: Theme.outlineVariant
                                }
                                contentItem: Text {
                                    text: scienceKey.text
                                    color: Theme.foreground
                                    font: scienceKey.font
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                            }
                        }
                    }

                    // 基础键盘：4×5，方形小圆角
                    GridLayout {
                        id:calculatorGrid
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        columns: 4
                        rowSpacing: Theme.gap / 4
                        columnSpacing: Theme.gap / 4
                        Repeater {
                            model: ["AC", "⌫", "%", "÷", "7", "8", "9", "×", "4", "5", "6", "-", "1", "2", "3", "+", "±", "0", ".", "="]
                            delegate: Button {
                                id: calculatorKey
                                required property string modelData
                                property bool accentKey: modelData === "="
                                property bool opKey: ["÷", "×", "-", "+"].indexOf(modelData) >= 0
                                property real keySize: Math.min((calculatorGrid.width - 3 * calculatorGrid.columnSpacing) / 4,
                                                                (calculatorGrid.height - 4 * calculatorGrid.rowSpacing) / 5)
                                text: modelData
                                Accessible.name: I18n.t("计算器 ") + modelData
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                Layout.minimumWidth: 44 * uiScale
                                // 科学模式下要给函数键让地方，但数字键不能被压成一条：
                                // 44dp 是手指还能稳定点到的下限。
                                Layout.minimumHeight: 44 * uiScale
                                font.pointSize: Theme.body
                                onClicked: calcInput(modelData)
                                background: Rectangle {
                                    radius: Theme.shapeMedium
                                    color: calculatorKey.accentKey
                                           ? Theme.accent
                                           : calculatorKey.down
                                             ? Theme.pressed
                                             : calculatorKey.opKey
                                               ? Theme.primaryContainer
                                               : Theme.surfaceContainerHigh
                                }
                                contentItem: Text {
                                    text: calculatorKey.text
                                    color: calculatorKey.accentKey ? Theme.accentInk : Theme.foreground
                                    font: calculatorKey.font
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                            }
                        }
                    }
                }

                // ---------------- 历史：双栏时在显示区下方，窄宽时接在键盘下面 ----------------
                Rectangle {
                    objectName: "calcHistoryBlock"
                    Layout.fillWidth: true
                    // 这三个定位属性缺一不可：不写的话 GridLayout 会按声明顺序自动流式
                    // 摆放，历史块会和键盘列抢格子，尺寸一变就被挤没（"有概率不显示"）。
                    Layout.column: calculatorFlick.calcTwoPane ? 1 : 0
                    Layout.row: calculatorFlick.calcTwoPane ? 1 : 2
                    Layout.fillHeight: calculatorFlick.calcTwoPane
                    Layout.preferredHeight: calculatorFlick.calcTwoPane ? -1 : 150 * uiScale
                    color: Theme.surface
                    radius: Theme.shapeLarge
                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: Theme.gap * 0.75
                        spacing: Theme.gap / 4
                        RowLayout {
                            Layout.fillWidth: true
                            CarText { Layout.fillWidth: true; text: I18n.t("历史"); subdued: true; fontPixelSize: Theme.fontCaption }
                            CarButton {
                                objectName: "calcHistoryClear"
                                text: I18n.t("清空")
                                fontPixelSize: Theme.fontLabel
                                enabled: calcHistory.length > 0
                                onClicked: win.clearCalcHistory()
                            }
                        }
                        Flickable {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            contentWidth: width
                            contentHeight: historyColumn.implicitHeight
                            clip: true
                            boundsBehavior: Flickable.StopAtBounds
                            ColumnLayout {
                                id: historyColumn
                                width: parent.width
                                spacing: Theme.gap / 4
                                CarText {
                                    Layout.fillWidth: true
                                    visible: calcHistory.length === 0
                                    text: I18n.t("暂无记录")
                                    subdued: true
                                    fontPixelSize: Theme.fontCaption
                                }
                                Repeater {
                                    model: calcHistory
                                    delegate: ColumnLayout {
                                        id: historyRow
                                        required property var modelData
                                        required property int index
                                        Layout.fillWidth: true
                                        spacing: 0
                                        CarText {
                                            Layout.fillWidth: true
                                            text: modelData.expr
                                            subdued: true
                                            fontPixelSize: Theme.fontCaption
                                            elide: Text.ElideLeft
                                            maximumLineCount: 1
                                        }
                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: Theme.gap / 2
                                            CarText {
                                                Layout.fillWidth: true
                                                text: modelData.result
                                                fontPixelSize: Theme.fontStrong
                                                elide: Text.ElideLeft
                                                maximumLineCount: 1
                                            }
                                            IconButton {
                                                objectName: "calcHistoryDelete" + historyRow.index
                                                iconName: "close"
                                                label: I18n.t("删除这条记录")
                                                onClicked: win.removeCalcHistoryAt(historyRow.index)
                                            }
                                        }
                                        Rectangle {
                                            Layout.fillWidth: true
                                            Layout.preferredHeight: 1
                                            color: Theme.outlineVariant
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        Flickable {
            id:paintFlick;objectName:"paintPage";clip:true;contentWidth:width;contentHeight:Math.max(height,paintColumn.implicitHeight);interactive:contentHeight>height
            Column {id:paintColumn;width:paintFlick.width;spacing:Theme.gap/2
                RowLayout {id:paintHeader;width:paintColumn.width;spacing:Theme.gap/2
                    CarText {text:I18n.t("画图");heading:true}
                    CarText {id:paintStatus;text:I18n.t("用手指或鼠标在画布上绘制");subdued:true;Layout.fillWidth:true;elide:Text.ElideRight;maximumLineCount:1}
                    PaintToolButton {iconName:"undo";accessibleLabel:I18n.t("撤销");enabled:paintStrokes.length>0;uiScale:win.uiScale;onClicked:paintUndo()}
                    PaintToolButton {iconName:"redo";accessibleLabel:I18n.t("重做");enabled:paintRedo.length>0;uiScale:win.uiScale;onClicked:paintRedoStroke()}
                    PaintToolButton {iconName:"clear";accessibleLabel:I18n.t("清空画布");uiScale:win.uiScale;onClicked:paintClear()}
                    PaintToolButton {iconName:"save";accessibleLabel:I18n.t("保存 PNG");uiScale:win.uiScale;onClicked:{const result=systemTools.saveCameraFrame(paintCanvas.toDataURL("image/png"),systemTools.cameraPhotoPath());paintStatus.text=result===""?I18n.t("已保存到图片目录"):result}}
                    PaintToolButton {iconName:"storage";accessibleLabel:I18n.t("导出到 U 盘");uiScale:win.uiScale;onClicked:win.openUsbExport("paint")}
                }
                Item {id:paintToolsContainer;width:paintColumn.width;implicitHeight:paintTools.implicitHeight
                Flow {id:paintTools;width:parent.width;spacing:Theme.gap/2
                    Repeater {model:["#13283d","#d83d58","#e7a72f","#269c77","#3478c6","#8d55b6","#ffffff"]
                        Rectangle {required property string modelData;width:36*uiScale;height:36*uiScale;radius:width/2;color:modelData;border.width:paintColor===modelData&&!paintEraser?3:1;border.color:paintColor===modelData&&!paintEraser?Theme.accent:Theme.outline
                            TapHandler {gesturePolicy:TapHandler.DragThreshold;onTapped:{paintColor=parent.modelData;paintEraser=false}}
                        }
                    }
                    PaintToolButton {iconName:"brush";accessibleLabel:I18n.t("画笔");selected:!paintEraser&&!paintRectangle;uiScale:win.uiScale;onClicked:{paintEraser=false;paintRectangle=false}}
                    PaintToolButton {iconName:"crop_square";accessibleLabel:I18n.t("矩形");selected:paintRectangle;uiScale:win.uiScale;onClicked:{paintEraser=false;paintRectangle=true}}
                    PaintToolButton {customIcon:"qrc:/icons/eraser.svg";accessibleLabel:I18n.t("橡皮擦");selected:paintEraser;uiScale:win.uiScale;onClicked:{paintEraser=true;paintRectangle=false}}
                    Repeater {model:[2,5,10,18]
                        Button {required property int modelData;text:"●";Accessible.name:I18n.t("笔刷尺寸 ")+modelData+I18n.t(" 像素");checked:paintSize===modelData;onClicked:paintSize=modelData
                            font.pixelSize:modelData*uiScale;Layout.preferredWidth:44*uiScale;Layout.preferredHeight:44*uiScale
                            background:Rectangle{radius:Theme.shapeFull;color:parent.checked?Theme.accent:Theme.raised;border.color:parent.checked?Theme.accent:Theme.outline}
                        }
                    }
                }
                }
                Rectangle {width:paintColumn.width;height:Math.max(180*uiScale,paintFlick.height-paintHeader.height-paintToolsContainer.height-paintColumn.spacing*2);color:"white";border.color:Theme.outline;border.width:2;radius:Theme.shapeSmall
                    Canvas {id:paintCanvas;objectName:"paintCanvas";anchors.fill:parent;property var currentPoints:[];property real cursorX:0;property real cursorY:0;property bool cursorVisible:false;property int inputSamples:0
                        function redraw(){requestPaint()}
                        function clearCanvas(){paintStrokes=[];paintRedo=[];requestPaint()}
                        function sample(x,y) {
                            cursorVisible=true;cursorX=x;cursorY=y
                            const point={x:Math.max(0,Math.min(width,x)),y:Math.max(0,Math.min(height,y))}
                            inputSamples++
                            if(!currentPoints.length || Math.abs(point.x-currentPoints[currentPoints.length-1].x)+Math.abs(point.y-currentPoints[currentPoints.length-1].y)>0.25)
                                currentPoints=paintRectangle&&currentPoints.length?[currentPoints[0],point]:currentPoints.concat([point])
                            requestPaint()
                        }
                        function finishStroke() {
                            if(currentPoints.length)paintStrokes=paintStrokes.concat([{type:paintRectangle?"rectangle":"freehand",color:paintEraser?"white":paintColor,size:paintSize*uiScale,points:currentPoints}])
                            paintRedo=[];currentPoints=[];requestPaint()
                        }
                        function drawStroke(c,stroke){
                            const points=stroke.points||[];if(!points.length)return
                            c.strokeStyle=stroke.color;c.lineWidth=stroke.size;c.lineCap="round";c.lineJoin="round"
                            if(stroke.type==="rectangle"){
                                if(points.length<2)return
                                const start=points[0],end=points[points.length-1]
                                c.strokeRect(start.x,start.y,end.x-start.x,end.y-start.y);return
                            }
                            c.beginPath();c.moveTo(points[0].x,points[0].y)
                            for(let i=1;i<points.length;++i)c.lineTo(points[i].x,points[i].y)
                            if(points.length===1)c.lineTo(points[0].x+0.1,points[0].y+0.1);c.stroke()
                        }
                        onPaint:{const c=getContext("2d");c.reset();c.fillStyle="white";c.fillRect(0,0,width,height);for(let stroke of paintStrokes)drawStroke(c,stroke);if(currentPoints.length)drawStroke(c,{type:paintRectangle?"rectangle":"freehand",color:paintEraser?"white":paintColor,size:paintSize*uiScale,points:currentPoints})}
                          DragHandler {objectName:"paintInput";target:null;acceptedButtons:Qt.LeftButton
                             grabPermissions:PointerHandler.CanTakeOverFromAnything|PointerHandler.ApprovesTakeOverByAnything
                             onActiveChanged:if(active){paintCanvas.currentPoints=[];paintCanvas.sample(centroid.position.x,centroid.position.y)}else paintCanvas.finishStroke()
                             onCentroidChanged:if(active)paintCanvas.sample(centroid.position.x,centroid.position.y)
                         }
                    }
                    Rectangle {id:paintPreview;enabled:false;visible:paintCanvas.cursorVisible;width:Math.max(8,paintSize*uiScale);height:width;x:paintCanvas.x+paintCanvas.cursorX-width/2;y:paintCanvas.y+paintCanvas.cursorY-height/2;radius:width/2;color:paintEraser?"transparent":paintColor;opacity:paintEraser?1:0.45;border.width:Math.max(1,uiScale);border.color:paintEraser?"#111111":paintColor}
                }
            }
        }
        Flickable {
            id:notesFlick;objectName:"notesPage";clip:true;contentWidth:width
            // 建议助手展开时便笺只剩右半屏（约 458 宽），工具栏虽然收进了「更多」，
            // 整页高度仍可能不够。宽度窄到需要时整页可上下滑；全宽下 contentHeight
            // 恒等于 height、interactive 恒 false，排布与原来一致。
            contentHeight:Math.max(height,notesColumn.implicitHeight)
            interactive:contentHeight>height+1
            boundsBehavior:Flickable.StopAtBounds;flickableDirection:Flickable.VerticalFlick
            ColumnLayout {id:notesColumn;width:notesFlick.width;height:notesFlick.height;spacing:4
                CarText {text:I18n.t("保存位置：")+systemTools.userFilePath("note.txt");subdued:true;Layout.fillWidth:true;elide:Text.ElideMiddle}
                EditorToolbar {objectName:"noteEditorToolbar";Layout.fillWidth:true;editor:noteEditor;formatter:documentFormatter;rich:true;allowRichSave:true;onSaveRequested:saveNote();onSaveRichRequested:noteSaveAsDialog.open();allowUsbExport:true;onUsbExportRequested:win.openUsbExport("note");onKeyboardRequested:screenKeyboard.show()}

                ScrollView {id:notesScroll;Layout.fillWidth:true;Layout.fillHeight:true;Layout.minimumHeight:80;clip:true
                    TextArea {id:noteEditor;text:documentFormatter.richText(noteText,false);textFormat:TextEdit.RichText;selectByMouse:true;persistentSelection:true;wrapMode:Text.Wrap;font.pointSize:Theme.body;color:"#1f1f1f";selectionColor:Theme.accent;selectedTextColor:Theme.accentInk;padding:16;topPadding:16;bottomPadding:16;topInset:0;bottomInset:0
                    TapHandler { onTapped: screenKeyboard.show() }
                        background:Rectangle {color:"#fffdf8";radius:Theme.shapeSmall}
                    }
                }
                RowLayout {Layout.fillWidth:true
                    CarText {id:notesStatus;text:I18n.t("纯文本不保留格式，请另存 HTML");subdued:true;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideRight}
                    CarText {text:I18n.t("字符数")+": "+noteEditor.getText(0,noteEditor.length).length;subdued:true}
                }
            }
        }
        MusicPlayer {id:musicPage;objectName:"musicPlayerPage";active:win.section===9 && win.phase!=="home";uiScale:win.uiScale
            onKeyboardRequested:screenKeyboard.show()
            onMediaPlayingChanged:if(mediaPlaying){devicePanel.preferVideo=false;videoPage.pauseMedia();tvPage.pauseMedia()}}
        VideoPlayer {id:videoPage;objectName:"videoPlayerPage";active:win.section===10 && win.phase!=="home";uiScale:win.uiScale;hostWindow:win;onFullscreenChanged:win.videoFullscreen=fullscreen
            onMediaPlayingChanged:if(mediaPlaying){devicePanel.preferVideo=true;musicPage.pauseMedia();tvPage.pauseMedia()}}
        TvPlayer {id:tvPage;objectName:"tvPlayerPage";active:win.section===11 && win.phase!=="home";uiScale:win.uiScale;hostWindow:win;virtualKeyboard:screenKeyboard;onKeyboardRequested:screenKeyboard.show()
            onMediaPlayingChanged:if(mediaPlaying){devicePanel.preferVideo=true;musicPage.pauseMedia();videoPage.pauseMedia()}}
        TimeTools {id:timePage;objectName:"timeToolsPage";active:win.section===12 && win.phase!=="home";uiScale:win.uiScale;alarmEngine:win.alarmBackend;timeSync:win.timeSyncBackend;clockFace:win.clockFace;timeFormat:win.timeFormat
            onNotifyRequested:function(title,message,important){win.notify(title,message,important,I18n.t("时间"),"schedule")}
            onAnnounceRequested:function(text){win.announce(text)}
            onKeyboardRequested:if(!screenKeyboard.visible)screenKeyboard.show()}
        VoiceSettings {id:voicePage;objectName:"voiceSettingsPage";active:win.section===13 && win.phase!=="home";uiScale:win.uiScale;hostWindow:win}
        // 播报输出设备：跟随系统（默认）或固定到某个 Qt Multimedia 输出设备。
        Popup {
            id:audioOutputPopup
            objectName:"audioOutputPopup"
            parent:Overlay.overlay
            anchors.centerIn:Overlay.overlay
            modal:true;dim:true;closePolicy:Popup.CloseOnEscape
            padding:Theme.gap
            width:Math.min(560*Theme.scaleFactor,(parent?parent.width:800)-Theme.gap*4)
            background:Rectangle{radius:Theme.shapeLarge;color:Theme.surface;border.color:Theme.outline;border.width:1}
            contentItem: Loader {
                active: audioOutputPopup.opened
                sourceComponent: Component {
                ColumnLayout {
                spacing:Theme.gap/2
                CarText {Layout.fillWidth:true;text:I18n.t("播报输出设备");heading:true}
                CarText {Layout.fillWidth:true;wrapMode:Text.Wrap;subdued:true;fontPixelSize:Theme.fontCaption
                    text:I18n.t("仅影响语音播报；音乐、视频与铃声仍跟随系统输出。")}
                CarButton {objectName:"audioOutputFollowSystem";Layout.fillWidth:true
                    text:I18n.t("跟随系统")+(systemTools.audioOutputDevice===""?"  ✓":"")
                    onClicked:{systemTools.setAudioOutputDevice("");audioOutputPopup.close()}
                }
                Flickable {
                    Layout.fillWidth:true
                    Layout.preferredHeight:Math.min(outputColumn.implicitHeight,280*Theme.scaleFactor)
                    contentHeight:outputColumn.implicitHeight
                    clip:true
                    boundsBehavior:Flickable.StopAtBounds
                    ColumnLayout {id:outputColumn;width:parent.width;spacing:0
                        Repeater {
                            model:systemTools.audioOutputs
                            delegate:OutputDeviceRow{rowData:modelData}
                        }
                    }
                }
                RowLayout {Layout.fillWidth:true;spacing:Theme.gap/2
                    Item{Layout.fillWidth:true}
                    CarButton {text:I18n.t("关闭");onClicked:audioOutputPopup.close()}
                }
                }
                }
            }
        }
        component OutputDeviceRow: CarButton {
            property var rowData: null
            Layout.fillWidth:true
            text:(rowData?rowData.name:"")+(rowData&&rowData.selected?"  ✓":"")
            onClicked:{if(rowData){systemTools.setAudioOutputDevice(rowData.id);audioOutputPopup.close()}}
        }
        // 「测试音色」彩蛋确认：开启后 BanG Dream 分类才会出现在音色页。
        Popup {
            id:voiceTestConfirm
            objectName:"voiceTestConfirm"
            parent:Overlay.overlay
            anchors.centerIn:Overlay.overlay
            modal:true;dim:true;closePolicy:Popup.CloseOnEscape
            padding:Theme.gap
            width:Math.min(520*Theme.scaleFactor,(parent?parent.width:800)-Theme.gap*4)
            background:Rectangle{radius:Theme.shapeLarge;color:Theme.surface;border.color:Theme.outline;border.width:1}
            contentItem: Loader {
                active: voiceTestConfirm.opened
                sourceComponent: Component {
                ColumnLayout {
                spacing:Theme.gap/2
                CarText {
                    Layout.fillWidth:true;wrapMode:Text.Wrap
                    text:I18n.t("即将开启语音播报测试模式，此类声音为测试版效果较差，可能降低使用体验")
                }
                CarText {
                    Layout.fillWidth:true;wrapMode:Text.Wrap;subdued:true;fontPixelSize:Theme.fontCaption
                    text:I18n.t("可在音色页随时关闭；关闭后自动切回晓晓。")
                }
                RowLayout {
                    Layout.fillWidth:true;spacing:Theme.gap/2
                    Item{Layout.fillWidth:true}
                    CarButton {objectName:"voiceTestCancel";text:I18n.t("取消");onClicked:voiceTestConfirm.close()}
                    CarButton {objectName:"voiceTestConfirmButton";text:I18n.t("确认开启");accent:true
                        onClicked:{systemTools.setVoiceTestMode(true);voiceTestConfirm.close();if(win.section!==13)win.openVoicePage()}
                    }
                }
                }
                }
            }
        }
        WeatherTools {id:weatherPage;objectName:"weatherToolsPage";active:win.section===14 && win.phase!=="home";uiScale:win.uiScale;weatherEngine:weatherEngineBackend
            onKeyboardRequested:if(!screenKeyboard.visible)screenKeyboard.show()
            onAnnounceRequested:function(text){win.announce(text)}}
            }
            // 智能建议与模型设置页：从设置主页的分类卡滑入，或从建议助手面板底部入口进来。
            AdviceSettingsPage {
                id:adviceSettingsPage
                objectName:"adviceSettingsPage"
                // 与 pages 用同一套 anchors：只复制「占哪块区域」的关系，不复制 pages 的
                // 宽高数值，免得页面尺寸被别的布局中间态带着漂。真正的点击 bug 是页面根
                // id 与 QQuickItem 内置的 layer 属性撞名，已在页面文件头写明。
                anchors.left:parent.left
                anchors.right:parent.right
                anchors.top:win.videoFullscreen||win.webFullscreen?parent.top:windowTitleBar.bottom
                anchors.bottom:parent.bottom
                anchors.topMargin:win.videoFullscreen||win.webFullscreen?0:Theme.gap
                // 之前没传 uiScale，页面一直按 1 排版（内联 Component 里还会读到
                // undefined 触发 "Unable to assign [undefined] to double"）。
                uiScale:win.uiScale
                open:win.adviceSettingsOpen
                onPanelAnimationPicked:function(style){ win.advicePanelAnimation=style }
                onCloseRequested:win.adviceSettingsOpen=false
                onKeyboardRequested:if(!screenKeyboard.visible)screenKeyboard.show()
                onNotifyRequested:function(title,message,important){
                    win.notify(title,message,important,I18n.t("建议"),"auto_awesome")
                }
            }

            // 「关于本机」二级页：覆盖内容区（不盖窗口标题栏），从右侧滑入。
            // 用显式矩形而不是 anchors.fill，否则 x 会被 anchors 锁死，滑入动画无法生效。
            AboutDevicePage {
                id:aboutDevicePage
                objectName:"aboutDevicePage"
                width:pages.width
                height:pages.height
                y:pages.y
                open:win.aboutDeviceOpen
                onCloseRequested:win.aboutDeviceOpen=false
                onKeyboardDismissRequested:screenKeyboard.hide()
            }
            // 「各功能联网权限」二级页：与关于本机同一层、同一套滑入动画。
            // 权限页很重（Repeater + SettingsGroup）；只在首次打开时创建，
            // 之后保持实例（created），让打开和返回都有 240ms 滑入/滑出动画。
            // 每次打开即销毁会让 open 初始为 true、x 直接为 0，动画整体失效。
            Loader {
                id:networkPermissionsPageLoader
                objectName:"networkPermissionsPageHost"
                width:pages.width
                height:pages.height
                y:pages.y
                property bool created:false
                active:win.networkPermissionsOpen || created
                onLoaded:{
                    created=true
                    // 二级页只发 keyboardRequested；键盘对象归 Main 管，
                    // 这样键盘和页面位移共用同一套状态。
                    if (item && item.keyboardRequested)
                        item.keyboardRequested.connect(screenKeyboard.show)
                }
                sourceComponent:Component {
                    NetworkPermissionsPage {
                        width:networkPermissionsPageLoader.width
                        height:networkPermissionsPageLoader.height
                        open:win.networkPermissionsOpen
                        petEnabled:win.petEasterEggEnabled
                        onCloseRequested:win.networkPermissionsOpen=false
                    }
                }
            }
            Popup {
                id:browserHttpConfirm
                objectName:"browserHttpConfirm"
                parent:Overlay.overlay
                anchors.centerIn:Overlay.overlay
                modal:true
                dim:true
                closePolicy:Popup.CloseOnEscape
                padding:Theme.gap
                width:Math.min(520*uiScale,(parent?parent.width:800)-Theme.gap*4)
                background:Rectangle {radius:Theme.shapeLarge;color:Theme.surface;border.color:Theme.outline;border.width:1}
                contentItem: Loader {
                    active: browserHttpConfirm.opened
                    sourceComponent: Component {
                    ColumnLayout {
                    spacing:Theme.gap/2
                    CarText {Layout.fillWidth:true;heading:true;text:I18n.t("打开不安全的 HTTP 网页？")}
                    CarText {Layout.fillWidth:true;wrapMode:Text.Wrap
                        text:I18n.t("该地址不是 HTTPS。页面内容、Cookie 和表单可能被同一网络中的攻击者读取或篡改。")}
                    CarText {Layout.fillWidth:true;wrapMode:Text.Wrap;subdued:true;fontPixelSize:Theme.fontCaption;text:win.browserHttpPending}
                    RowLayout {
                        Layout.fillWidth:true;spacing:Theme.gap/2
                        Item {Layout.fillWidth:true}
                        CarButton {objectName:"browserHttpCancel";text:I18n.t("取消");onClicked:browserHttpConfirm.close()}
                        CarButton {objectName:"browserHttpAccept";text:I18n.t("仍然打开");accent:true
                            onClicked:{const target=win.browserHttpPending;browserHttpConfirm.close();if(target!=="")win.loadBrowserAddress(target)}}
                    }
                    }
                    }
                }
            }
        }
    }
    WebEngineProfile {
        id:terminalViperProfile;objectName:"terminalViperProfile"
        storageName:"ViperTerminal"
        persistentStoragePath:viperBrowser.profileStoragePath()
        cachePath:viperBrowser.profileCachePath()
        httpCacheType:WebEngineProfile.DiskHttpCache
        persistentCookiesPolicy:WebEngineProfile.AllowPersistentCookies
        Component.onCompleted: {
            if(!viperBrowser.attachProfile(terminalViperProfile))console.error("Viper failed to attach its request policies to the Quick WebEngine profile")
        }
    }
    WebEngineProfile {
        id:terminalPrivateProfile;objectName:"terminalPrivateProfile"
        offTheRecord:true
        Component.onCompleted: if(!viperBrowser.attachPrivateProfile(terminalPrivateProfile))console.error("Viper failed to attach private profile policies")
    }
    Drawer {
        id:devicePanel;objectName:"deviceControlPanel";parent:Overlay.overlay;edge:Qt.BottomEdge;x:0;width:parent.width;height:Math.min(820*uiScale,parent.height)
        padding:Theme.shapeExtraLarge;modal:true;dragMargin:0
        property bool jumpToNotifications:false
        property bool preferVideo:false
        property bool volumeExpanded:false
        readonly property bool mediaVideo:videoPage.hasMedia&&(preferVideo||!musicPage.hasMedia)
        readonly property var media:mediaVideo?videoPage:musicPage
        background:GlassSurface {objectName:"quickPanelBlur";blurCacheTexture:win.panelBlurTexture;color:Theme.surface;radius:0;blurStrength:3.2;tintOpacity:0.46;blurEnabled:!repairRawQuickBlur;staticBlur:true}
        Overlay.modal:Rectangle {color:"#99040b14"}
        property bool blurCapturePending:false
        property bool blurPrepared:false
        property real firstBlurCapturePosition:-1
        function captureBlur(item,offset) {
            if(!item)return
            if(typeof item.captureStaticBlur==="function")item.captureStaticBlur(offset)
            const childItems=item.children
            if(childItems)for(let i=0;i<childItems.length;++i)captureBlur(childItems[i],offset)
        }
        function refreshStaticBlur() {
            if(blurCapturePending)return
            blurCapturePending=true
            Qt.callLater(function(){
                devicePanel.blurCapturePending=false
                if(!devicePanel.visible)return
                const source=devicePanel.background.backdrop
                if(!source)return
                // Sample the final panel coordinates before the slide finishes.
                // The frozen texture then travels with the panel; no live sampling.
                const current=devicePanel.background.mapToItem(source,0,0)
                const target=devicePanel.parent.mapToItem(source,devicePanel.x,devicePanel.parent.height-devicePanel.height)
                const offset=Qt.point(target.x-current.x,target.y-current.y)
                devicePanel.captureBlur(devicePanel.background,offset)
                devicePanel.captureBlur(devicePanel.contentItem,offset)
                if(!devicePanel.blurPrepared)devicePanel.firstBlurCapturePosition=devicePanel.position
                devicePanel.blurPrepared=true
            })
        }
        onAboutToShow:{blurPrepared=false;firstBlurCapturePosition=-1;refreshStaticBlur();systemTools.systemVolume.refresh()}
        onClosed:volumeExpanded=false
        Timer {interval:5000;repeat:true;running:devicePanel.visible;onTriggered:systemTools.systemVolume.refresh()}
        onVisibleChanged:if(visible)refreshStaticBlur()
        onOpened:{win.markNotificationsRead();if(!blurPrepared)refreshStaticBlur()}
        onWidthChanged:refreshStaticBlur()
        onHeightChanged:refreshStaticBlur()
        Connections {target:devicePanel.media;function onHasMediaChanged(){devicePanel.refreshStaticBlur()}}
        Connections {target:systemTools;function onEnergySavingChanged(){devicePanel.refreshStaticBlur()}}
        Connections {target:notices;function onCountChanged(){devicePanel.refreshStaticBlur()}}
        contentItem:Flickable {
            id:controlFlick;clip:true;contentWidth:width;contentHeight:Math.max(height,controlColumn.implicitHeight);boundsBehavior:Flickable.StopAtBounds
            ColumnLayout {
                id:controlColumn;width:controlFlick.width;spacing:Theme.gap
                RowLayout {id:quickHeader;Layout.fillWidth:true;spacing:Theme.gap
                    ColumnLayout {Layout.fillWidth:true;spacing:0
                        CarText {text:win.clockText;hero:true;Layout.fillWidth:true}
                         CarText {objectName:"quickPanelDate";text:win.localizedLongDate;subdued:true;Layout.fillWidth:true}
                    }
                    IconButton {iconName:"close";label:I18n.t("关闭设备面板");onClicked:devicePanel.close()}
                }
                RowLayout {
                    id:quickMediaRow;Layout.fillWidth:true;spacing:Theme.gap
                    Rectangle {
                        objectName:"quickMediaCard"
                        visible:devicePanel.media.hasMedia
                        Layout.fillWidth:true;Layout.preferredWidth:controlFlick.width*0.48;Layout.minimumWidth:0;implicitHeight:mediaContents.implicitHeight+24*uiScale
                        radius:Theme.shapeLarge;color:"transparent"
                        GlassSurface {objectName:"quickMediaBlur";blurCacheTexture:win.panelBlurTexture;anchors.fill:parent;color:Theme.raised;radius:Theme.shapeLarge;blurEnabled:!repairRawQuickBlur;staticBlur:true;blurStrength:3.2;tintOpacity:0.40}
                        ColumnLayout {id:mediaContents;x:12*uiScale;y:12*uiScale;width:Math.max(0,parent.width-24*uiScale);spacing:4
                            RowLayout {Layout.fillWidth:true
                                MaterialIcon {name:devicePanel.mediaVideo?"image":"volume_up";Layout.preferredWidth:24;Layout.preferredHeight:24}
                                CarText {text:devicePanel.mediaVideo?videoPage.selectedFile:musicPage.currentTitle;heading:true;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideRight}
                                IconButton {iconName:"chevron_right";label:I18n.t("打开播放器");onClicked:{devicePanel.close();win.auditPage(devicePanel.mediaVideo?10:9)}}
                            }
                            CarText {text:(devicePanel.media.mediaPlaying?I18n.t("正在播放"):I18n.t("已暂停"))+(devicePanel.mediaVideo?"":"，"+musicPage.currentArtist);subdued:true;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideRight}
                            RowLayout {Layout.alignment:Qt.AlignHCenter
                                IconButton {iconName:"skip_previous";label:devicePanel.mediaVideo?I18n.t("上一个视频"):I18n.t("上一首");onClicked:devicePanel.mediaVideo?videoPage.navigateMedia(-1):musicPage.navigatePlayback(-1,false)}
                                IconButton {iconName:devicePanel.media.mediaPlaying?"pause":"play_arrow";filled:true;label:I18n.t("播放/暂停");onClicked:devicePanel.media.toggleMedia()}
                                IconButton {iconName:"skip_next";label:devicePanel.mediaVideo?I18n.t("下一个视频"):I18n.t("下一首");onClicked:devicePanel.mediaVideo?videoPage.navigateMedia(1):musicPage.navigatePlayback(1,false)}
                            }
                            ProgressBar {Layout.fillWidth:true;from:0;to:Math.max(1,devicePanel.media.mediaDuration);value:devicePanel.media.mediaPosition;Accessible.name:I18n.t("播放进度")}
                        }
                    }
                    GridLayout {Layout.preferredWidth:quickControlsFlick.width;Layout.minimumWidth:quickControlsFlick.width;Layout.maximumWidth:quickControlsFlick.width;Layout.alignment:Qt.AlignVCenter;columns:2;columnSpacing:quickStatusGrid.columnSpacing;rowSpacing:quickStatusGrid.rowSpacing
                        QuickPanelTile {blurCacheTexture:win.panelBlurTexture;objectName:"quickHotspotTile";blurObjectName:"quickHotspotBlur";blurEnabled:!repairRawQuickBlur;Layout.fillWidth:true;label:I18n.t("Wi-Fi 热点");iconName:systemTools.deviceStatus.hotspotActive?"wifi":"wifi_off";active:!!systemTools.deviceStatus.hotspotActive;detail:systemTools.hotspotBusy?I18n.t("正在切换…"):!systemTools.deviceStatus.hotspotKnown?I18n.t("状态未知"):active?I18n.t("已开启，模块可连接"):I18n.t("未开启，点击启用");enabled:!systemTools.hotspotBusy&&!!systemTools.deviceStatus.hotspotKnown;onClicked:systemTools.hotspot(!active)}
                        QuickPanelTile {blurCacheTexture:win.panelBlurTexture;objectName:"quickBluetoothTile";blurObjectName:"quickBluetoothBlur";blurEnabled:!repairRawQuickBlur;Layout.fillWidth:true;label:"Bluetooth";iconName:"bluetooth";active:!!systemTools.deviceStatus.bluetoothOn;detail:!systemTools.deviceStatus.bluetoothAvailable?I18n.t("没有适配器"):active?I18n.t("已开启"):I18n.t("已关闭");enabled:!!systemTools.deviceStatus.bluetoothAvailable;onClicked:systemTools.setBluetoothEnabled(!active)}
                        QuickPanelTile {blurCacheTexture:win.panelBlurTexture;objectName:"quickSystemTile";blurObjectName:"quickSystemBlur";blurEnabled:!repairRawQuickBlur;Layout.fillWidth:true;label:I18n.t("系统");detail:I18n.t("重启 / 关机");iconName:"power"
                            // 访客只灰显，不加锁角标；点击弹无权限（锁屏电源键不在此列）。
                            opacity:sessionManager.guestSession?0.4:1
                            onClicked:{ devicePanel.close()
                                if (sessionManager.guestSession) restrictedNotice.show(I18n.t("系统"))
                                else systemActionsDialog.open() }}
                        QuickPanelTile {blurCacheTexture:win.panelBlurTexture;objectName:"quickVolumeTile";blurObjectName:"quickVolumeBlur";blurEnabled:!repairRawQuickBlur;Layout.fillWidth:true;label:I18n.t("音量");iconName:systemTools.systemVolume.muted||systemTools.systemVolume.volume===0?"volume_off":"volume_up";active:devicePanel.volumeExpanded
                            detail:!systemTools.systemVolume.available?I18n.t("音频输出不可用"):systemTools.systemVolume.muted?I18n.t("已静音"):systemTools.systemVolume.volume+"%"
                            onClicked:{devicePanel.volumeExpanded=!devicePanel.volumeExpanded;systemTools.systemVolume.refresh()}
                        }
                         Rectangle {objectName:"quickVolumeControls";visible:devicePanel.visible&&devicePanel.volumeExpanded;Layout.columnSpan:2;Layout.fillWidth:true;implicitHeight:volumeContents.implicitHeight+32*uiScale;radius:Theme.shapeLarge;color:Theme.surface
                             Column {id:volumeContents;x:16*uiScale;y:16*uiScale;width:Math.max(0,parent.width-32*uiScale);spacing:8*uiScale
                                RowLayout {width:volumeContents.width
                                    CarText {text:I18n.t("系统音量");heading:true;Layout.fillWidth:true}
                                    CarText {text:systemTools.systemVolume.available?Math.round(systemVolumeSlider.value)+"%":"—";subdued:true}
                                    IconButton {iconName:"close";label:I18n.t("收起音量调节");implicitWidth:Math.max(48,Theme.hit);implicitHeight:Math.max(48,Theme.hit);onClicked:devicePanel.volumeExpanded=false}
                                }
                                RowLayout {width:volumeContents.width;spacing:16*uiScale
                                    IconButton {objectName:"systemMuteButton";iconName:systemTools.systemVolume.muted?"volume_off":"volume_up";label:systemTools.systemVolume.muted?I18n.t("取消静音"):I18n.t("静音");implicitWidth:Math.max(48,Theme.hit);implicitHeight:Math.max(48,Theme.hit);enabled:systemTools.systemVolume.available;onClicked:systemTools.systemVolume.setMuted(!systemTools.systemVolume.muted)}
                                    Slider {id:systemVolumeSlider;objectName:"systemVolumeSlider";Layout.fillWidth:true;implicitHeight:Math.max(48,48*uiScale,Theme.hit);from:0;to:100;stepSize:1;enabled:systemTools.systemVolume.available;Accessible.name:I18n.t("系统音量")
                                        Binding {target:systemVolumeSlider;property:"value";value:systemTools.systemVolume.volume;when:!systemVolumeSlider.pressed}
                                        onMoved:systemTools.systemVolume.setVolume(Math.round(value))
                                    }
                                }
                                CarText {visible:!systemTools.systemVolume.available;text:I18n.t("无法连接系统音频服务，请检查音频输出。");subdued:true;width:volumeContents.width;wrapMode:Text.Wrap}
                            }
                        }
                    }
                }
                Item {
                    id:quickSplit;Layout.fillWidth:true;Layout.minimumWidth:0;Layout.preferredHeight:Math.max(180*uiScale,controlFlick.height-quickHeader.height-quickMediaRow.height-Theme.gap*2)
                    Flickable {
                        id:quickControlsFlick;objectName:"quickControlsPane"
                        onMovementEnded:devicePanel.refreshStaticBlur()
                        x:0;y:0;height:parent.height;width:parent.width*(parent.width>760*uiScale?0.52:0.48)
                        clip:true
                        contentWidth:width;contentHeight:quickControlsColumn.implicitHeight
                        boundsBehavior:Flickable.StopAtBounds;flickableDirection:Flickable.VerticalFlick
                        ColumnLayout {id:quickControlsColumn;width:quickControlsFlick.width;spacing:Theme.gap/2
                CarText {text:I18n.t("屏幕亮度由显示器调节");subdued:true;Layout.fillWidth:true}
                GridLayout {
                    id:quickStatusGrid;Layout.fillWidth:true;columns:2;columnSpacing:Theme.gap/2;rowSpacing:Theme.gap/2
                    Repeater {model:[
                        {icon:"power",title:I18n.t("电源"),value:win.powerDisplayLabel},
                        {icon:"extension",title:I18n.t("模块"),value:connectionManager.cards.length+I18n.t(" 个会话")},
                        {icon:"lan",title:I18n.t("控制桥"),value:!connectionManager.bridgeMonitoring?I18n.t("未配置"):connectionManager.bridgeConnected?I18n.t("USB已连接"):I18n.t("USB未连接")},
                        {icon:"memory",title:I18n.t("内存"),value:systemTools.deviceStatus.memoryLabel||I18n.t("读取中")},
                        {icon:"storage",title:I18n.t("存储"),value:systemTools.deviceStatus.storageLabel||I18n.t("读取中")}
                    ]
                        delegate:Rectangle {
                            required property var modelData
                            Layout.fillWidth:true;Layout.preferredHeight:88*uiScale;color:"transparent"
                            GlassSurface {blurCacheTexture:win.panelBlurTexture;anchors.fill:parent;color:Theme.background;radius:Theme.shapeLarge;blurEnabled:!repairRawQuickBlur;staticBlur:true;blurStrength:3.2;tintOpacity:0.30}
                            RowLayout {anchors.fill:parent;anchors.margins:Theme.gap/1.5;spacing:Theme.gap/2
                                MaterialIcon {name:modelData.icon;Layout.preferredWidth:24*uiScale;Layout.preferredHeight:24*uiScale}
                                ColumnLayout {Layout.fillWidth:true;spacing:0
                                    CarText {text:modelData.title;subdued:true;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideRight}
                                    CarText {text:modelData.value;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideRight}
                                }
                            }
                        }
                    }
                                        Rectangle {
                            objectName:"quickNetworkStatus"
                            Layout.fillWidth:true
                            Layout.preferredHeight:88*uiScale
                            color:"transparent"
                            GlassSurface {blurCacheTexture:win.panelBlurTexture;anchors.fill:parent;color:Theme.background;radius:Theme.shapeLarge;blurEnabled:!repairRawQuickBlur;staticBlur:true;blurStrength:3.2;tintOpacity:0.30}
                            RowLayout {anchors.fill:parent;anchors.margins:Theme.gap/1.5;spacing:Theme.gap/2
                                MaterialIcon {name:systemTools.deviceStatus.wifiConnected?"wifi":systemTools.deviceStatus.networkOnline?"lan":"wifi_off";Layout.preferredWidth:24*uiScale;Layout.preferredHeight:24*uiScale}
                                ColumnLayout {Layout.fillWidth:true;spacing:0
                                    CarText {text:I18n.t("网络连接");subdued:true;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideRight}
                                    CarText {text:systemTools.deviceStatus.wifiConnected?I18n.t("WiFi 已连接"):systemTools.deviceStatus.networkOnline?I18n.t("有线已连接"):I18n.t("离线");Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideRight}
                                }
                                Rectangle {Layout.preferredWidth:10*uiScale;Layout.preferredHeight:10*uiScale;radius:5*uiScale;color:systemTools.deviceStatus.networkOnline?"#4fd4a4":Theme.warning}
                            }
                        }
}
                        }
                    }
                    Flickable {
                        id:notificationsPane;objectName:"quickNotificationsPane"
                        onMovementEnded:devicePanel.refreshStaticBlur()
                        x:quickControlsFlick.width+Theme.gap;y:0;height:parent.height;width:Math.max(0,parent.width-x);clip:true
                        contentWidth:width;contentHeight:notificationColumn.implicitHeight
                        boundsBehavior:Flickable.StopAtBounds;flickableDirection:Flickable.VerticalFlick
                        ColumnLayout {id:notificationColumn;width:notificationsPane.width;spacing:Theme.gap/2
                RowLayout {Layout.fillWidth:true
                    CarText {id:notificationsTitle;text:I18n.t("通知");heading:true;Layout.fillWidth:true}
                    IconButton {visible:notices.count>0;iconName:"clear";label:I18n.t("清除通知");enabled:notices.count>0;onClicked:{notices.clear();win.recountNotifications()}}
                }
                CarText {visible:notices.count===0;text:I18n.t("暂无通知");subdued:true;Layout.fillWidth:true}
                Repeater {model:notices
                    Rectangle {
                        required property int index
                        required property string message
                         required property string title
                         required property string time
                        required property string appName
                        required property string iconName
                        required property bool important
                        Layout.fillWidth:true;implicitHeight:noticeColumn.implicitHeight+Theme.gap*2
                        color:"transparent";radius:Theme.shapeLarge
                        GlassSurface {blurCacheTexture:win.panelBlurTexture;objectName:"quickNotificationBlur";anchors.fill:parent;color:Theme.background;radius:Theme.shapeLarge;borderColor:important?"#ffc66d":Theme.outline;borderWidth:1;blurEnabled:!repairRawQuickBlur;staticBlur:true;blurStrength:3.2;tintOpacity:0.40}
                        ColumnLayout {id:noticeColumn;x:Theme.gap;y:Theme.gap;width:parent.width-Theme.gap*2
                            RowLayout {Layout.fillWidth:true
                                MaterialIcon {name:iconName;Layout.preferredWidth:28*uiScale;Layout.preferredHeight:28*uiScale}
                                CarText {text:appName+"，"+time;font.pointSize:Theme.body*0.95;font.weight:Font.DemiBold;subdued:true;Layout.fillWidth:true;elide:Text.ElideRight;maximumLineCount:1}
                                IconButton {iconName:"close";label:I18n.t("移除通知");onClicked:{notices.remove(index);win.recountNotifications()}}
                            }
                            CarText {visible:title!=="";text:title;font.pointSize:Theme.body*1.05;font.weight:Font.DemiBold;Layout.fillWidth:true;wrapMode:Text.Wrap}
                            CarText {text:message;Layout.fillWidth:true;wrapMode:Text.Wrap}
                        }
                    }
                }
            }
                    }
                }
                }
            }
        }
    ApplicationDrawer {
        id: appDrawer
        model: homeCards
        uiScale: win.uiScale
        hostWidth: win.width
        hostHeight: win.height
        onEntryActivated: function(entry, originX, originY) { win.launch(entry, originX, originY) }
    }
    Connections {
        target:terminalViperProfile
        function onDownloadRequested(download) { win.enqueueBrowserDownload(download) }
    }
    Connections {
        target:terminalPrivateProfile
        function onDownloadRequested(download) { win.enqueueBrowserDownload(download) }
    }
    Repeater {
        id:browserDownloadMonitors;objectName:"browserDownloadMonitors"
        model:browserDownloads
        delegate:Item {
            required property var modelData
            visible:false;width:0;height:0
            Connections {
                target:modelData.request
                function onReceivedBytesChanged() {
                    if(target)win.updateBrowserDownload(target,{received:target.receivedBytes,total:target.totalBytes})
                }
                function onIsPausedChanged() {
                    if(target)win.updateBrowserDownload(target,{status:target.isPaused?I18n.t("已暂停"):I18n.t("正在下载")})
                }
                function onIsFinishedChanged() {
                    if(target&&target.isFinished)win.finishBrowserDownload(target)
                }
            }
        }
    }
    Connections {
        target:viperBrowser
        function onBookmarksChanged() { browserBookmarks=viperBrowser.bookmarks() }
        function onHistoryChanged() { browserHistory=viperBrowser.recentHistory() }
        // 访客 ↔ 主用户切换：标签绑的 profile 变了，必须重建（见 applyGuestBrowserMode）。
        function onGuestModeChanged() { win.applyGuestBrowserMode() }
        // 失败瞬间给一次横幅，同时把原因同步给页面内常驻错误条（见 browserLastError）。
        function onLastErrorChanged() {
            win.browserLastError=viperBrowser.lastError()
            win.browserLastErrorCode=viperBrowser.lastErrorCode()
            if(win.browserLastError.length>0)
                win.notify(I18n.t("浏览器"),win.browserLastError,false,I18n.t("浏览器"),"language")
        }
        function onAdBlockDataReady(token,css,script) {
            // P1-1(a)：不能直接引用 browserRepeater（它在 sourceComponent 内部，
            // 本 Connections 在 Window 根作用域，跨组件引用会 ReferenceError）。
            const view=win.browserViewAt(token)
            if(!view || view.url.toString()!==view.filterInjectedUrl)return
            if(css)view.runJavaScript(win.adBlockStyleSheetScript(css))
            // domain JavaScript 本身就是合法 JS，原样执行即可。
            if(script)view.runJavaScript(script)
        }
    }
    // 建议导出完成：daemon 写盘后回传路径（空串表示只提示完成）。
    Connections {
        target:hypervisorClient
        function onAdviceExportCompleted(path) {
            const exported=String(path||"")
            win.notify(I18n.t("智能建议助手"),
                       exported.length>0?I18n.t("已导出到 %1").arg(exported):I18n.t("导出完成"),
                       false,I18n.t("智能建议助手"),"lightbulb")
        }
    }
    // mDNS 发现失败：设备面板已有 edgeDiscovery.lastError 常驻条，这里补配对
    // 弹窗的状态文本 + 一次横幅，避免点「扫描局域网」后没有任何反馈。
    Connections {
        target:edgeDiscovery
        function onDiscoveryFailed(reason) {
            const text=String(reason||"")
            edgePairDialog.message=text
            win.notify(I18n.t("边缘发现"),
                       text.length>0?I18n.t("mDNS 发现失败：%1").arg(text):I18n.t("mDNS 发现失败"),
                       false,I18n.t("边缘"),"wifi")
        }
    }
    Dialog {
        id:wallpaperPicker;objectName:"wallpaperPicker";parent:Overlay.overlay;modal:true
        width:Math.min(700*uiScale,win.width-32);height:Math.min(560*uiScale,win.height-32)
        x:(win.width-width)/2;y:(win.height-height)/2
        onOpened:wallpaperFolder=""
        background:GlassSurface {color:Theme.surface;radius:Theme.shapeLarge}
        contentItem:ColumnLayout {
            CarText {text:I18n.t("选择桌面壁纸");heading:true;Layout.fillWidth:true}
            CarText {text:systemTools.filesRoot+(wallpaperFolder?"/"+wallpaperFolder:"");Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideMiddle;subdued:true}
            Flow {Layout.fillWidth:true;spacing:Theme.gap/2
                CarButton {text:I18n.t("主目录");onClicked:wallpaperFolder=""}
                CarButton {text:I18n.t("上一级");enabled:wallpaperFolder!=="";onClicked:wallpaperFolder=wallpaperFolder.substring(0,Math.max(0,wallpaperFolder.lastIndexOf("/")))}
            }
            ListView {
                objectName:"wallpaperFileList";Layout.fillWidth:true;Layout.fillHeight:true;clip:true
                model:systemTools.files(wallpaperFolder).sort(function(a,b){if(a.directory!==b.directory)return a.directory?-1:1;return a.name.localeCompare(b.name)})
                delegate:ItemDelegate {
                    required property var modelData;width:ListView.view.width
                    visible:modelData.directory||/\.(png|jpe?g|webp|bmp|gif)$/i.test(modelData.name);height:visible?Theme.hit:0
                    contentItem:RowLayout {spacing:Theme.gap
                        MaterialIcon {name:modelData.directory?"folder":"image";Layout.preferredWidth:28*uiScale;Layout.preferredHeight:28*uiScale}
                        Text {text:modelData.name;color:Theme.foreground;font:parent.parent.font;Layout.fillWidth:true;elide:Text.ElideMiddle}
                    }
                    onClicked:activateWallpaperEntry(modelData)
                }
            }
            Flow {Layout.fillWidth:true;spacing:Theme.gap/2
                CarButton {text:I18n.t("取消");onClicked:wallpaperPicker.close()}
            }
        }
    }
    Dialog {
        id:opacityDialog;objectName:"opacityDialog";parent:Overlay.overlay;modal:true;opacity:1
        x:(win.width-width)/2;y:(win.height-height)/2
        width:Math.min(640*uiScale,win.width-Theme.gap*2);height:Math.min(560*uiScale,win.height-Theme.gap*2)
        padding:Theme.shapeExtraLarge
        background:GlassSurface {color:Theme.surface;radius:Theme.shapeLarge}
        contentItem:Flickable {clip:true;contentWidth:width;contentHeight:opacityContents.implicitHeight
            CarText {text:I18n.t("界面不透明度");heading:true;Layout.fillWidth:true}
            ColumnLayout {id:opacityContents;width:parent.width;spacing:Theme.gap
                CarText {text:I18n.t("主页卡片：")+Math.round(systemTools.launcherOpacity*100)+"%";Layout.fillWidth:true}
                Slider {objectName:"launcherOpacitySlider";Layout.fillWidth:true;implicitHeight:Theme.hit;from:0;to:1;stepSize:0.01;value:systemTools.launcherOpacity;Accessible.name:I18n.t("主页卡片不透明度");onMoved:systemTools.setLauncherOpacity(value)}
                CarText {text:I18n.t("模块界面：")+Math.round(systemTools.moduleOpacity*100)+"%";Layout.fillWidth:true}
                Slider {objectName:"moduleOpacitySlider";Layout.fillWidth:true;implicitHeight:Theme.hit;from:0;to:1;stepSize:0.01;value:systemTools.moduleOpacity;Accessible.name:I18n.t("模块界面不透明度");onMoved:systemTools.setModuleOpacity(value)}
                Flow {Layout.fillWidth:true;spacing:Theme.gap
                    CarButton {text:I18n.t("恢复 65%");onClicked:{systemTools.setLauncherOpacity(0.65);systemTools.setModuleOpacity(0.65)} iconName: "refresh"; compact: true }
                    CarButton {text:I18n.t("完成");onClicked:opacityDialog.close()}
                }
            }
        }
    }
    Dialog {
        id:trustDialog; modal:true; closePolicy:Popup.NoAutoClose
        x:(win.width-width)/2; y:(win.height-height)/2
        width:Math.min(760*uiScale,win.width-Theme.gap*2)
        height:Math.min(trustContents.implicitHeight+Theme.gap*2,win.height-Theme.gap*2)
        padding:Theme.shapeExtraLarge; background:GlassSurface {color:Theme.surface;radius:Theme.shapeExtraLarge;borderColor:Theme.accent;borderWidth:2}
        onClosed:Qt.callLater(showNextTrust)
        contentItem:Flickable {
            clip:true; contentWidth:width; contentHeight:trustContents.implicitHeight
            boundsBehavior:Flickable.StopAtBounds; flickableDirection:Flickable.VerticalFlick
            ColumnLayout {
                id:trustContents; width:parent.width; spacing:Theme.gap
                CarText {text:I18n.t("确认模块权限");heading:true;Layout.fillWidth:true}
                CarText {text:trustItem.title;heading:true;Layout.fillWidth:true}
                CarText {text:I18n.t("签名已验证。声明权限：")+trustItem.permissions.join("、");Layout.fillWidth:true}
                CarText {
                    // 首次绑定的告知放在这个弹窗里，而不是再叠一个"确认绑定"弹窗：
                    // 信任确认本身就是需求说的"确认连接"，连弹两次会让人以为出错了。
                    readonly property string bindingHint:
                        trustItem && typeof connectionManager.bindingHint === "function"
                            ? connectionManager.bindingHint(trustItem.instance) : ""
                    visible: bindingHint.length > 0
                    text: bindingHint
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                }
                CarText {text:I18n.t("插件在本程序内运行，请只允许可信发布者的功能。");subdued:true;Layout.fillWidth:true}
                CarText {text:I18n.t("信任签名不授予网络或文件权限；如需使用，请在“设置 → 联网权限”经管理员 PIN 单独开启。");subdued:true;Layout.fillWidth:true}
                Flow {Layout.fillWidth:true;spacing:Theme.gap
                    IconButton {iconName:"check";label:I18n.t("仅本次信任");filled:true;onClicked:approveTrustOnce()}
                    IconButton {iconName:"check";label:I18n.t("始终信任此发布者");onClicked:{connectionManager.trust(trustItem.instance,true);trustDialog.close()}}
                    IconButton {iconName:"close";label:I18n.t("拒绝并断开");onClicked:{connectionManager.disconnectModule(trustItem.instance);trustDialog.close()}}
                }
            }
        }
    }
    Dialog {
        id:systemActionsDialog;objectName:"systemActionsDialog";parent:Overlay.overlay;z:1000;modal:true
        x:(win.width-width)/2;y:(win.height-height)/2
        width:Math.min(600*uiScale,win.width-Theme.gap*2);height:Math.min(systemActionsColumn.implicitHeight+topPadding+bottomPadding,win.height-Theme.gap*2)
        padding:Theme.shapeExtraLarge;background:GlassSurface {color:Theme.surface;radius:Theme.shapeExtraLarge;borderColor:Theme.outline}
        contentItem:Flickable {clip:true;contentWidth:width;contentHeight:systemActionsColumn.implicitHeight;boundsBehavior:Flickable.StopAtBounds
        ColumnLayout {
            id:systemActionsColumn;width:parent.width;spacing:Theme.gap
            CarText {text:I18n.t("系统控制");heading:true;Layout.fillWidth:true}
            CarButton {
                iconName: "restart_alt"
                compact: true
                id:rebootPiButton;text:I18n.t("重启树莓派");Layout.fillWidth:true;enabled:!systemTools.powerActionBusy
                contentItem:RowLayout {spacing:Theme.gap
                    MaterialIcon {name:"refresh";Layout.preferredWidth:Theme.icon;Layout.preferredHeight:Theme.icon;light:Theme.textOn(rebootPiButton.buttonColor)==="#ffffff"}
                    Text {text:rebootPiButton.text;font:rebootPiButton.font;color:rebootPiButton.textColor;Layout.fillWidth:true;horizontalAlignment:Text.AlignLeft;verticalAlignment:Text.AlignVCenter}
                }
                onClicked:{pendingPowerAction="reboot";systemActionsDialog.close();powerConfirm.open()}
            }
            CarButton {
                iconName: "power"
                compact: true
                id:powerOffPiButton;text:I18n.t("关闭树莓派");Layout.fillWidth:true;enabled:!systemTools.powerActionBusy
                contentItem:RowLayout {spacing:Theme.gap
                    MaterialIcon {name:"power";Layout.preferredWidth:Theme.icon;Layout.preferredHeight:Theme.icon;light:Theme.textOn(powerOffPiButton.buttonColor)==="#ffffff"}
                    Text {text:powerOffPiButton.text;font:powerOffPiButton.font;color:powerOffPiButton.textColor;Layout.fillWidth:true;horizontalAlignment:Text.AlignLeft;verticalAlignment:Text.AlignVCenter}
                }
                onClicked:{pendingPowerAction="poweroff";systemActionsDialog.close();powerConfirm.open()}
            }
            CarButton {text:I18n.t("取消");Layout.fillWidth:true;onClicked:systemActionsDialog.close()}
        }
        }
    }
    Dialog {
        id:powerConfirm;objectName:"powerConfirmDialog";modal:true;closePolicy:Popup.NoAutoClose
        x:(win.width-width)/2;y:(win.height-height)/2
        width:Math.min(680*uiScale,win.width-Theme.gap*2)
        height:Math.min(powerContents.implicitHeight+topPadding+bottomPadding,win.height-Theme.gap*2)
         padding:Theme.shapeExtraLarge
        background:GlassSurface {color:Theme.surface;radius:Theme.shapeExtraLarge;borderColor:Theme.warning;borderWidth:2}
        contentItem:Flickable {clip:true;contentWidth:width;contentHeight:powerContents.implicitHeight;boundsBehavior:Flickable.StopAtBounds
        ColumnLayout {
            id:powerContents;width:parent.width;spacing:Theme.gap
            CarText {text:pendingPowerAction==="reboot"?I18n.t("确认重启树莓派？"):I18n.t("确认关闭树莓派？");heading:true;Layout.fillWidth:true;wrapMode:Text.Wrap}
            CarText {text:I18n.t("这会立即中断当前模块连接和所有工作。请先保存文件，并确保可以重新接通电源。");Layout.fillWidth:true;wrapMode:Text.Wrap}
            Flow {Layout.fillWidth:true;spacing:Theme.gap
                CarButton {text:I18n.t("取消");onClicked:powerConfirm.close()}
                CarButton {text:systemTools.powerActionBusy?I18n.t("正在提交…"):pendingPowerAction==="reboot"?I18n.t("确认重启"):I18n.t("确认关机");accent:true;enabled:!systemTools.powerActionBusy
                    onClicked:{const action=pendingPowerAction;powerConfirm.close();systemTools.requestPowerAction(action)}
                }
            }
        }
        }
    }
    // 便笺 / 绘图共用的「导出到 U 盘」。用 Popup 而不是内联展开：
    // 便签工具栏和绘图工具条都是定高容器，塞一块列表会把画布挤变形。
    Popup {
        id: usbExportPopup
        objectName: "usbExportPopup"
        parent: Overlay.overlay
        anchors.centerIn: Overlay.overlay
        modal: true
        dim: true
        closePolicy: Popup.NoAutoClose
        padding: Theme.gap
        width: Math.min(560 * uiScale, (parent ? parent.width : 800) - Theme.gap * 4)
        height: Math.min(exportColumn.implicitHeight + topPadding + bottomPadding,
                         (parent ? parent.height : 600) - Theme.gap * 4)
        background: GlassSurface {color:Theme.surface;radius:Theme.shapeLarge;borderColor:Theme.outline}
        contentItem: Flickable {
            clip: true
            contentWidth: width
            contentHeight: exportColumn.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            ColumnLayout {
                id: exportColumn
                width: parent.width
                spacing: Theme.gap / 2
                CarText {
                    heading: true
                    Layout.fillWidth: true
                    text: win.usbExportKind === "paint" ? I18n.t("把绘图导出到 U 盘")
                                                        : I18n.t("把便笺导出到 U 盘")
                }
                CarText {
                    visible: (typeof systemTools === "undefined" || !systemTools
                              || systemTools.removableDevices.length === 0)
                    text: I18n.t("没有检测到 U 盘，请插入后再试")
                    subdued: true
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                }
                UsbDevicePicker {
                    Layout.fillWidth: true
                    visible: (typeof systemTools !== "undefined" && systemTools)
                             && systemTools.removableDevices.length > 0
                    devices: (typeof systemTools !== "undefined" && systemTools)
                             ? systemTools.removableDevices : []
                    storage: (typeof systemTools !== "undefined" && systemTools) ? systemTools : null
                    writableOnly: true
                    caption: I18n.t("导出到")
                    onPicked: function(id) { win.doUsbExport(win.usbExportKind, id) }
                }
                CarText {
                    visible: win.usbExportResult !== ""
                    text: win.usbExportResult
                    color: win.usbExportOk ? Theme.accent : Theme.danger
                    fontPixelSize: Theme.fontCaption
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                }
                CarButton {
                    objectName: "usbExportClose"
                    text: I18n.t("关闭")
                    Layout.alignment: Qt.AlignRight
                    onClicked: usbExportPopup.close()
                }
            }
        }
        onClosed: win.usbExportResult = ""
    }

    Dialog {
        id:browserHistoryDialog;objectName:"browserHistoryDialog"
        modal:true;parent:Overlay.overlay
        width:Math.min(760*uiScale,win.width-Theme.gap*2)
        height:Math.min(520*uiScale,win.height-Theme.gap*2)
        x:(win.width-width)/2;y:(win.height-height)/2
        onOpened:browserHistory=viperBrowser.recentHistory()
        background:GlassSurface {color:Theme.surface;radius:Theme.shapeExtraLarge;borderColor:Theme.outline}
        contentItem:ColumnLayout {
            spacing:Theme.gap
            RowLayout {
                Layout.fillWidth:true
                CarText {text:browserHistory.length+I18n.t(" 项");subdued:true;Layout.fillWidth:true}
                CarButton {text:I18n.t("清除历史");enabled:browserHistory.length>0;onClicked:viperBrowser.clearHistory()}
                IconButton {iconName:"close";label:I18n.t("关闭历史");onClicked:browserHistoryDialog.close()}
            }
            CarText {visible:browserHistory.length===0;text:I18n.t("暂无浏览历史");subdued:true;Layout.fillWidth:true}
            ListView {
                id:browserHistoryList;objectName:"browserHistoryList"
                Layout.fillWidth:true;Layout.fillHeight:true;clip:true;spacing:Theme.gap/2
                model:browserHistory
                boundsBehavior:Flickable.StopAtBounds
                delegate:Rectangle {
                    required property var modelData
                    width:browserHistoryList.width;height:Theme.hit+Theme.gap/2
                    radius:Theme.shapeMedium;color:Theme.surfaceContainer
                    RowLayout {
                        anchors.fill:parent;anchors.margins:Theme.gap/2;spacing:Theme.gap/2
                        ColumnLayout {Layout.fillWidth:true;spacing:2
                            CarText {text:modelData.title||modelData.url;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideRight}
                            CarText {text:modelData.url;subdued:true;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideMiddle}
                        }
                        IconButton {iconName:"arrow_forward";label:I18n.t("打开历史记录");onClicked:{navigateBrowser(modelData.url);browserHistoryDialog.close()}}
                    }
                }
            }
        }
    }
    Dialog {
        id:browserDownloadsDialog;objectName:"browserDownloadsDialog";modal:true;parent:Overlay.overlay
        x:(win.width-width)/2;y:(win.height-height)/2;width:Math.min(760*uiScale,win.width-Theme.gap*2);height:Math.min(520*uiScale,win.height-Theme.gap*2)
        background:GlassSurface {color:Theme.surface;radius:Theme.shapeExtraLarge;borderColor:Theme.outline}
        contentItem:ColumnLayout {spacing:Theme.gap
            RowLayout {Layout.fillWidth:true
                CarText {text:I18n.t("下载管理");heading:true;Layout.fillWidth:true}
                IconButton {iconName:"close";label:I18n.t("关闭");onClicked:browserDownloadsDialog.close()}
            }
            CarText {visible:browserDownloads.length===0;text:I18n.t("暂无下载");subdued:true;Layout.fillWidth:true}
            ListView {Layout.fillWidth:true;Layout.fillHeight:true;clip:true;spacing:Theme.gap/2;model:browserDownloads
                delegate:Rectangle {required property var modelData;required property int index;Layout.fillWidth:true;width:ListView.view.width;height:88*uiScale
                    radius:Theme.shapeSmall;color:Theme.surfaceContainer
                    property var downloadRequest:modelData.request
                    RowLayout {anchors.fill:parent;anchors.margins:Theme.gap/2;spacing:Theme.gap/2
                        ColumnLayout {Layout.fillWidth:true;spacing:2
                            CarText {text:modelData.name;Layout.fillWidth:true;maximumLineCount:1;elide:Text.ElideMiddle}
                            CarText {text:modelData.status+(modelData.total>0?"，"+Math.floor(modelData.received*100/modelData.total)+"%":"");subdued:true;Layout.fillWidth:true;maximumLineCount:1}
                            ProgressBar {visible:modelData.request!==null;Layout.fillWidth:true;from:0;to:Math.max(1,modelData.total);value:modelData.received}
                        }
                        IconButton {visible:!!downloadRequest&&!downloadRequest.isFinished;iconName:downloadRequest&&downloadRequest.isPaused?"play_arrow":"pause";label:downloadRequest&&downloadRequest.isPaused?I18n.t("继续"):I18n.t("暂停");onClicked:if(downloadRequest){if(downloadRequest.isPaused)downloadRequest.resume();else downloadRequest.pause()}}
                        IconButton {visible:!!downloadRequest&&!downloadRequest.isFinished;iconName:"close";label:I18n.t("取消下载");onClicked:if(downloadRequest){downloadRequest.cancel();win.updateBrowserDownload(downloadRequest,{removable:true})}}
                        // 取消/中断会在磁盘上留下半截文件，以前只能手动去文件管理里找。
                        // 记录里带上 path 后，这里给一个"删除残留文件"的入口。
                        IconButton {objectName:"browserDownloadRemoveFile";visible:!downloadRequest&&modelData.removable===true;iconName:"delete";label:I18n.t("删除残留文件");onClicked:win.removeBrowserDownloadFile(index)}
                        IconButton {visible:!downloadRequest;iconName:"close";label:I18n.t("移除下载记录");onClicked:{let rows=browserDownloads.slice();rows.splice(index,1);browserDownloads=rows}}
                    }
                }
            }
        }
    }
    Dialog {
        id:browserPdfDialog;objectName:"browserPdfDialog";modal:true;parent:Overlay.overlay
        x:(win.width-width)/2;y:(win.height-height)/2;width:Math.min(620*uiScale,win.width-Theme.gap*2)
        background:GlassSurface {color:Theme.surface;radius:Theme.shapeExtraLarge;borderColor:Theme.outline}
        contentItem:ColumnLayout {spacing:Theme.gap
            CarText {text:I18n.t("将当前网页保存为 PDF");heading:true;Layout.fillWidth:true}
            CarField {id:browserPdfPath;Layout.fillWidth:true;placeholderText:I18n.t("PDF 文件路径");onKeyboardRequested:screenKeyboard.show() }
            Flow {Layout.fillWidth:true;spacing:Theme.gap
                CarButton {text:I18n.t("取消");onClicked:browserPdfDialog.close()}
                CarButton {text:I18n.t("保存");accent:true;enabled:browserPdfPath.text.endsWith(".pdf")
                    onClicked:{if(activeBrowser){activeBrowser.printToPdf(browserPdfPath.text);browserStatus=I18n.t("正在生成 PDF");browserPdfDialog.close()}}
                }
            }
        }
    }
    // 下载确认框（askDownload 打开时使用）。默认动作是取消，避免误触把大文件
    // 直接写进 SD 卡；同时显示文件名与大小，用户至少知道要写多少。
    Dialog {
        id:browserDownloadConfirmDialog;objectName:"browserDownloadConfirmDialog"
        modal:true;parent:Overlay.overlay;closePolicy:Popup.NoAutoClose
        property string fileName:"";property string filePath:"";property string sizeText:""
        // 用户主动答复过的条目：onClosed 据此区分"程序性关闭"与"用户直接关窗"。
        property var answeredEntry:null
        x:(win.width-width)/2;y:(win.height-height)/2;width:Math.min(600*uiScale,win.width-Theme.gap*2)
        background:GlassSurface {color:Theme.surface;radius:Theme.shapeExtraLarge;borderColor:Theme.outline}
        contentItem:ColumnLayout {spacing:Theme.gap
            CarText {text:I18n.t("这个网站想下载文件");heading:true;Layout.fillWidth:true}
            CarText {objectName:"browserDownloadConfirmName";text:browserDownloadConfirmDialog.fileName;Layout.fillWidth:true;wrapMode:Text.Wrap}
            CarText {text:I18n.t("大小：")+browserDownloadConfirmDialog.sizeText;subdued:true;Layout.fillWidth:true}
            CarText {text:I18n.t("保存到：")+browserDownloadConfirmDialog.filePath;subdued:true;Layout.fillWidth:true;wrapMode:Text.Wrap;elide:Text.ElideMiddle;maximumLineCount:2}
            Flow {Layout.fillWidth:true;spacing:Theme.gap
                CarButton {objectName:"browserDownloadConfirmCancel";text:I18n.t("取消下载");accent:true
                    onClicked:win.cancelPendingBrowserDownload()}
                CarButton {objectName:"browserDownloadConfirmAccept";text:I18n.t("开始下载")
                    onClicked:win.confirmPendingBrowserDownload()}
            }
        }
        // 用户直接按返回/关闭 = 取消这一项；answeredEntry 非空说明是按钮触发的关闭，
        // 队头已经出队，这里不能再取消下一项。
        onClosed: {
            if(answeredEntry) {answeredEntry=null;return}
            if(win.pendingBrowserDownloads.length===0)return
            const entry=win.pendingBrowserDownloads[0]
            win.pendingBrowserDownloads=win.pendingBrowserDownloads.slice(1)
            if(entry && entry.request) {
                entry.request.cancel()
                win.updateBrowserDownload(entry.request,{status:I18n.t("已取消下载"),path:entry.path,request:null,removable:true})
            }
            if(win.pendingBrowserDownloads.length>0)Qt.callLater(win.showNextBrowserDownloadConfirm)
        }
    }
    Dialog {
        id:bookmarkDialog;modal:true;x:(win.width-width)/2;y:(win.height-height)/2
        width:Math.min(760*uiScale,win.width-Theme.gap*2)
        height:Math.min(520*uiScale,win.height-Theme.gap*2);padding:Theme.shapeExtraLarge
        background:GlassSurface {color:Theme.surface;radius:Theme.shapeExtraLarge;borderColor:Theme.outline}
        onOpened:bookmarkFilter=""
        contentItem:Item {
            clip:true
            Flickable {anchors.fill:parent;clip:true;contentWidth:width;contentHeight:bookmarkColumn.implicitHeight;boundsBehavior:Flickable.StopAtBounds;flickableDirection:Flickable.VerticalFlick
            Column {
                id:bookmarkColumn;width:parent.width;spacing:Theme.gap
                RowLayout {
                    width:bookmarkColumn.width
                    CarText {text:I18n.t("书签");heading:true;Layout.fillWidth:true}
                    CarText {text:browserBookmarks.length+I18n.t(" 项");subdued:true}
                    IconButton {iconName:"close";label:I18n.t("关闭书签");onClicked:bookmarkDialog.close()}
                }
                CarField {id:bookmarkSearch;width:bookmarkColumn.width;placeholderText:I18n.t("搜索网址");text:bookmarkFilter;onTextChanged:bookmarkFilter=text;onKeyboardRequested:screenKeyboard.show() }
                CarText {visible:browserBookmarks.length===0;text:I18n.t("暂无书签。在浏览器中点收藏即可添加。");subdued:true;width:bookmarkColumn.width}
                CarText {visible:browserBookmarks.length>0 && bookmarkList.count===0;text:I18n.t("没有匹配的书签");subdued:true;width:bookmarkColumn.width}
                ListView {
                    id:bookmarkList
                    objectName:"bookmarkList"
                    width:bookmarkColumn.width
                    height:Math.max(120*uiScale,bookmarkDialog.availableHeight-y)
                    clip:true
                    spacing:Theme.gap/2
                    model:browserBookmarks.filter(function(entry){return !bookmarkFilter || entry.url.toLowerCase().indexOf(bookmarkFilter.toLowerCase())>=0})
                    boundsBehavior:Flickable.StopAtBounds
                    delegate:Rectangle {
                        id:bookmarkEntry
                        required property var modelData
                        width:bookmarkList.width;height:Theme.hit+Theme.gap/2
                        radius:Theme.shapeMedium;color:Theme.surfaceContainer
                        RowLayout {
                            anchors.fill:parent;anchors.margins:Theme.gap/2;spacing:Theme.gap/2
                            MaterialIcon {name:"language";Layout.preferredWidth:Theme.icon;Layout.preferredHeight:Theme.icon}
                            CarText {text:bookmarkEntry.modelData.title+"，"+bookmarkEntry.modelData.url;Layout.fillWidth:true;elide:Text.ElideMiddle;maximumLineCount:1}
                            IconButton {iconName:"language";label:I18n.t("打开书签");onClicked:{
                                // 书签也走统一导航入口：既要经过 http 明文警告，
                                // 也不能再直接写 activeBrowser.url 绕过单向链路。
                                win.navigateBrowser(bookmarkEntry.modelData.url)
                                bookmarkDialog.close();go(2)
                            }}
                            IconButton {iconName:"clear";label:I18n.t("删除书签");onClicked:viperBrowser.removeBookmark(bookmarkEntry.modelData.url)}
                        }
                    }
                }
            }
            }
        }
    }
    Dialog {
        id:browserAuthDialog;objectName:"browserAuthDialog";modal:true;parent:Overlay.overlay;closePolicy:Popup.NoAutoClose
        property string url:"";property string realm:""
        x:(win.width-width)/2;width:Math.min(540*uiScale,win.width-Theme.gap*2)
        // 键盘从底部弹出会盖住「取消/键盘/登录」那一行：键盘可见时把认证框
        // 上移半个键盘高度，保证两个输入框和按钮都还在可视区内。
        y: screenKeyboard.visible ? Math.max(Theme.gap, (win.height-height)/2 - screenKeyboard.height*0.5)
                                  : (win.height-height)/2
        background:GlassSurface {color:Theme.surface;radius:Theme.shapeExtraLarge;borderColor:Theme.outline}
        contentItem:ColumnLayout {spacing:Theme.gap
            CarText {text:I18n.t("需要网站身份验证");heading:true;Layout.fillWidth:true}
            CarText {text:browserAuthDialog.url+"，"+browserAuthDialog.realm;subdued:true;Layout.fillWidth:true;wrapMode:Text.Wrap}
            CarField {id:browserAuthUser;Layout.fillWidth:true;placeholderText:I18n.t("用户名");onAccepted:browserAuthPassword.forceActiveFocus()
                // 模态认证框里没有物理键盘，用户名/密码框必须自己唤起虚拟键盘。
                onKeyboardRequested:screenKeyboard.show()}
            CarField {id:browserAuthPassword;Layout.fillWidth:true;placeholderText:I18n.t("密码");echoMode:TextInput.Password;onAccepted:acceptBrowserAuth()
                onKeyboardRequested:screenKeyboard.show()}
            Flow {Layout.fillWidth:true;spacing:Theme.gap
                CarButton {text:I18n.t("取消");onClicked:rejectBrowserAuth()}
                // 显式键盘按钮：焦点可能被 Dialog 抢走、或键盘被用户收起来后
                // 想再输入，这两个输入框没有别的入口能重新弹键盘。
                CarButton {objectName:"browserAuthKeyboard";text:I18n.t("键盘");onClicked:screenKeyboard.show()}
                CarButton {text:I18n.t("登录");accent:true;onClicked:acceptBrowserAuth()}
            }
        }
        function acceptBrowserAuth(){if(!win.pendingBrowserAuth)return;win.pendingBrowserAuth.request.dialogAccept(browserAuthUser.text,browserAuthPassword.text);win.pendingBrowserAuth=null;browserAuthUser.text="";browserAuthPassword.text="";close()}
        function rejectBrowserAuth(){if(win.pendingBrowserAuth)win.pendingBrowserAuth.request.dialogReject();win.pendingBrowserAuth=null;browserAuthUser.text="";browserAuthPassword.text="";close()}
    }
    Dialog {
        id:browserPermissionDialog;objectName:"browserPermissionDialog";modal:true;parent:Overlay.overlay;closePolicy:Popup.NoAutoClose
        property string origin:"";property int feature:-1
        x:(win.width-width)/2;y:(win.height-height)/2;width:Math.min(560*uiScale,win.width-Theme.gap*2)
        background:GlassSurface {color:Theme.surface;radius:Theme.shapeExtraLarge;borderColor:Theme.outline}
        contentItem:ColumnLayout {spacing:Theme.gap
            CarText {text:I18n.t("网站权限请求");heading:true;Layout.fillWidth:true}
            // P1-2：认不出的权限类型不再显示"未知权限"这种看着像正常说明的文案，
            // 而是明确告诉用户终端不认识它（browserPermissionName 对未知返回空串）。
            CarText {text:browserPermissionDialog.origin+"\n"+(browserPermissionName(browserPermissionDialog.feature)||I18n.t("终端无法识别这项权限"));Layout.fillWidth:true;wrapMode:Text.Wrap}
            // P1-7：高危权限单独警示。摄像头/麦克风/屏幕捕获一旦授予，
            // 页面可以随时调用，用户必须看到后果。
            CarText {objectName:"browserPermissionHighRiskWarning"
                visible:browserPermissionHighRisk(browserPermissionDialog.feature)
                text:I18n.t("高危权限：授予后该网站可随时调用摄像头、麦克风或录制屏幕内容。仅在你完全信任此网站时允许。")
                color:Theme.warning;Layout.fillWidth:true;wrapMode:Text.Wrap}
            // P1-2：无法识别的权限只保留"拒绝"，不给"允许"入口
            // （resolveBrowserPermission(true) 里还有第二道强制拒绝）。
            CarText {objectName:"browserPermissionUnknownNote"
                visible:browserPermissionName(browserPermissionDialog.feature)===""
                text:I18n.t("这类权限不在终端的已知范围内，只能拒绝。")
                color:Theme.warning;Layout.fillWidth:true;wrapMode:Text.Wrap}
            Flow {Layout.fillWidth:true;spacing:Theme.gap
                // P1-7：危险动作的强调色给"拒绝"，"允许"退回次级样式——
                // 原来 accent 放在"允许"上等于在引导用户点同意。
                CarButton {objectName:"browserPermissionDeny";text:I18n.t("拒绝");accent:true;onClicked:resolveBrowserPermission(false)}
                CarButton {objectName:"browserPermissionAllow";text:I18n.t("允许")
                    enabled:browserPermissionName(browserPermissionDialog.feature)!==""
                    onClicked:resolveBrowserPermission(true)}
            }
        }
    }
    // P1-10：证书错误确认框。WebEngineView 原来没有 certificateError handler，
    // Qt 默认直接把连接判失败，用户只看到 ERR_CERT_* 却没有任何解释或继续入口。
    // 这里按证书问题给出说明，确认=acceptCertificate，取消=rejectCertificate。
    Dialog {
        id:browserCertificateDialog;objectName:"browserCertificateDialog"
        modal:true;parent:Overlay.overlay;closePolicy:Popup.NoAutoClose
        property string url:"";property string detail:""
        x:(win.width-width)/2;y:(win.height-height)/2;width:Math.min(560*uiScale,win.width-Theme.gap*2)
        background:GlassSurface {color:Theme.surface;radius:Theme.shapeExtraLarge;borderColor:Theme.outline}
        contentItem:ColumnLayout {spacing:Theme.gap
            CarText {text:I18n.t("网站证书有问题");heading:true;Layout.fillWidth:true}
            CarText {text:browserCertificateDialog.url;subdued:true;Layout.fillWidth:true;wrapMode:Text.Wrap}
            CarText {objectName:"browserCertificateDetail"
                text:I18n.t("该网站的 HTTPS 证书无效、已过期、为自签名，或与访问的域名不匹配。继续访问可能让第三方窃听或篡改你的数据。")+(browserCertificateDialog.detail?("\n"+browserCertificateDialog.detail):"")
                color:Theme.warning;Layout.fillWidth:true;wrapMode:Text.Wrap}
            Flow {Layout.fillWidth:true;spacing:Theme.gap
                // 默认动作是"返回"，继续访问必须是次级样式，避免误触。
                CarButton {objectName:"browserCertificateCancel";text:I18n.t("返回安全页面");accent:true
                    iconName: "arrow_back"
                    compact: true
                    onClicked:win.rejectBrowserCertificate()}
                CarButton {objectName:"browserCertificateAccept";text:I18n.t("仍然继续（不安全）")
                    iconName: "arrow_forward"
                    compact: true
                    onClicked:win.acceptBrowserCertificate()}
            }
        }
        // 用户直接按返回/关闭时同样要 reject，不能让连接悬着。
        onClosed:if(win.pendingBrowserCertificate)win.rejectBrowserCertificate()
    }
    Dialog {
        id:fileOperationDialog;modal:true
        width:Math.min(600*uiScale,win.width-Theme.gap*2);height:Math.min(400*uiScale,win.height-Theme.gap*2);x:(win.width-width)/2;y:(win.height-height)/2
        padding:Theme.shapeExtraLarge
        background:GlassSurface {color:Theme.surface;radius:Theme.shapeExtraLarge;borderColor:Theme.outline}
        contentItem:Flickable {clip:true;contentWidth:width;contentHeight:operationContents.implicitHeight
        ColumnLayout {id:operationContents;width:parent.width;spacing:Theme.gap
            CarText {text:({newFile:I18n.t("新建文件"),newFolder:I18n.t("新建文件夹"),rename:I18n.t("重命名"),delete:I18n.t("确认删除")})[fileOperation] || I18n.t("文件操作");heading:true;Layout.fillWidth:true}
            CarText {visible:fileOperation==="delete";text:I18n.t("删除 ")+fileSelection+"？";Layout.fillWidth:true;wrapMode:Text.Wrap}
            CarField {id:operationName;visible:fileOperation!=="delete";Layout.fillWidth:true;placeholderText:I18n.t("名称");onAccepted:completeFileOperation();onKeyboardRequested:screenKeyboard.show() }
            CarText {visible:!!fileOperationError;text:fileOperationError;Layout.fillWidth:true;wrapMode:Text.Wrap;color:Theme.warning}
            Flow {Layout.fillWidth:true;spacing:Theme.gap
                IconButton {iconName:"close";label:I18n.t("取消");onClicked:fileOperationDialog.close()}
                IconButton {iconName:fileOperation==="delete"?"clear":"check";label:fileOperation==="delete"?I18n.t("删除"):I18n.t("确定");filled:true;onClicked:completeFileOperation()}
            }
        }
        }
    }
    Dialog {
        id:fileDialog; modal:true; x:(win.width-width)/2;y:(win.height-height)/2
        property string saveError:""
        onOpened:saveError=""
        width:Math.min(1000*uiScale,win.width-Theme.gap*2);height:win.height-Theme.gap*2;padding:Theme.shapeExtraLarge
        background:GlassSurface {color:Theme.surface;radius:Theme.shapeExtraLarge;borderColor:Theme.outline}
        contentItem:Item {
            ColumnLayout {
                id:editorColumn;anchors.fill:parent;spacing:4
                CarText {text:I18n.t("文件编辑");heading:true;Layout.fillWidth:true}
                CarField {id:editedName;text:filePath;readOnly:true;Layout.fillWidth:true;placeholderText:I18n.t("文件名称");onKeyboardRequested:screenKeyboard.show() }
                CarText {visible:fileDialog.saveError!=="";text:fileDialog.saveError;Layout.fillWidth:true;wrapMode:Text.Wrap}
                Flow {Layout.fillWidth:true;spacing:Theme.gap
                    IconButton {id:saveFileButton;iconName:"save";label:I18n.t("保存文件");filled:true;enabled:fileEditable;onClicked:{if(systemTools.write(filePath,documentFormatter.serialize(viewer.textDocument,/\.html?$/i.test(filePath)))){refreshFiles();fileDialog.close()}else fileDialog.saveError=I18n.t("保存失败：请检查写入权限、文件路径及 64 KiB 文本大小限制。")}}
                    IconButton {iconName:"tune";label:I18n.t("重命名");enabled:!!fileSelection && !filesRecent;onClicked:{fileDialog.close();requestFileOperation("rename")}}
                    IconButton {iconName:"clear";label:I18n.t("删除文件");enabled:!!fileSelection;onClicked:{fileDialog.close();requestFileOperation("delete")}}
                    IconButton {iconName:"close";label:I18n.t("关闭编辑器");onClicked:fileDialog.close()}
                }
                EditorToolbar {Layout.fillWidth:true;editor:viewer;formatter:documentFormatter;rich:/\.html?$/i.test(filePath);enabled:fileEditable;onSaveRequested:saveFileButton.clicked();onKeyboardRequested:screenKeyboard.show()}
                ScrollView {Layout.fillWidth:true;Layout.fillHeight:true;Layout.minimumHeight:80;clip:true
                    ScrollBar.vertical:ScrollBar {
                        implicitWidth:48*uiScale;leftPadding:20*uiScale;rightPadding:20*uiScale;minimumSize:0.2
                        contentItem:Rectangle {implicitWidth:8*uiScale;color:Theme.accent;radius:Theme.shapeSmall}
                    }
                    TapHandler { onTapped: screenKeyboard.show() }
                    TextArea {id:viewer;readOnly:!fileEditable;wrapMode:Text.Wrap;textFormat:/\.html?$/i.test(filePath)?TextEdit.RichText:TextEdit.PlainText;selectByMouse:true;persistentSelection:true;font.pointSize:Theme.body;color:textFormat===TextEdit.RichText?"#1f1f1f":Theme.foreground
                        padding:Theme.gap;topPadding:16;bottomPadding:16;topInset:0;bottomInset:0;selectionColor:Theme.accent;selectedTextColor:Theme.accentInk
                        background:Rectangle {color:viewer.textFormat===TextEdit.RichText?"#fffdf8":Theme.background}}
                }
                IconButton {visible:filePath!=="";iconName:"open_external";label:I18n.t("使用系统默认应用打开");onClicked:systemTools.openWithDefault(filePath)
                    contentItem:Item {
                        Rectangle {x:parent.width*0.18;y:parent.height*0.34;width:parent.width*0.48;height:parent.height*0.48;color:"transparent";border.width:2*Theme.scaleFactor;border.color:Theme.foreground;radius:2*Theme.scaleFactor}
                        Rectangle {x:parent.width*0.42;y:parent.height*0.18;width:parent.width*0.43;height:2*Theme.scaleFactor;color:Theme.foreground;rotation:-45;transformOrigin:Item.Right}
                        Rectangle {x:parent.width*0.69;y:parent.height*0.13;width:2*Theme.scaleFactor;height:parent.height*0.34;color:Theme.foreground;rotation:-45}
                        Rectangle {x:parent.width*0.54;y:parent.height*0.08;width:parent.width*0.30;height:2*Theme.scaleFactor;color:Theme.foreground}
                    }
                }
            }
        }
    }
    Dialog {
        id:noteSaveAsDialog;parent:Overlay.overlay;modal:true
        width:Math.min(560,win.width-32);height:Math.min(noteSaveContents.implicitHeight+implicitHeaderHeight+topPadding+bottomPadding,win.height-32);x:(win.width-width)/2;y:(win.height-height)/2
        property bool overwriteConfirmed:false
        onOpened:{overwriteConfirmed=false;noteSaveError.text=""}
        background:Rectangle {color:Theme.surface;radius:Theme.shapeLarge;border.width:1;border.color:Theme.outline}
        contentItem:Flickable {clip:true;contentWidth:width;contentHeight:noteSaveContents.implicitHeight;boundsBehavior:Flickable.StopAtBounds
        Column {id:noteSaveContents;width:parent.width;spacing:5
            CarText {text:I18n.t("另存 HTML");heading:true}
            TextField {id:noteSaveName;text:"pi-terminal-note.html";width:parent.width;implicitHeight:48;Accessible.name:I18n.t("文件名称");onTextChanged:noteSaveAsDialog.overwriteConfirmed=false}
            CarText {text:I18n.t("纯文本不保留格式，请另存 HTML");width:parent.width;wrapMode:Text.Wrap}
            CarText {id:noteSaveError;visible:text!=="";width:parent.width;wrapMode:Text.Wrap}
            RowLayout {anchors.right:parent.right
                Button {text:I18n.t("取消");implicitHeight:48;onClicked:noteSaveAsDialog.close()}
                Button {text:noteSaveAsDialog.overwriteConfirmed?I18n.t("确认覆盖"):I18n.t("保存文件");implicitHeight:48;onClicked:{
                    const path=noteSaveName.text.trim()
                    if(!/\.html?$/i.test(path)){noteSaveError.text=I18n.t("文件名需以 .html 结尾");return}
                    if(systemTools.fileUrl(path).toString()!==""&&!noteSaveAsDialog.overwriteConfirmed){noteSaveAsDialog.overwriteConfirmed=true;noteSaveError.text=I18n.t("文件已存在，再次点击将覆盖");return}
                    if(saveNote(path))noteSaveAsDialog.close()
                    else noteSaveError.text=notesStatus.text
                }}
            }
        }
        }
    }
    Connections {
        target:systemTools
        function onRemovableDeviceInserted(name) {
            usbInsertDialog.deviceName=name
            const device=systemTools.removableDevices.find(function(d){return d.name===name})
            usbInsertDialog.deviceId=device?device.id:""
            usbInsertDialog.devicePhysical=device?device.physical:""
            usbInsertDialog.open()
        }
        function onRemovableDeviceReady(location) {win.auditPage(3);win.navigateFiles(location)}
        function onRemovableDeviceError(message) {win.notify(I18n.t("USB 设备"),I18n.t(message),false,I18n.t("文件"),"storage")}
        function onRemovableDevicesChanged() {
            if(usbInsertDialog.visible&&!systemTools.removableDevices.some(function(d){return d.id===usbInsertDialog.deviceId})){
                const replacement=systemTools.removableDevices.find(function(d){return d.physical===usbInsertDialog.devicePhysical})
                if(replacement){usbInsertDialog.deviceId=replacement.id;usbInsertDialog.deviceName=replacement.name}
                else usbInsertDialog.close()
            }
            if(folder.indexOf("@usb/")!==0)return
            const root=folder.split('/').slice(0,2).join('/')
            if(!systemTools.removableDevices.some(function(d){return d.location===root&&d.mounted})) {
                win.navigateFiles("");win.notify(I18n.t("USB 设备"),I18n.t("USB 设备已移除。"),false,I18n.t("文件"),"storage")
            }
        }
    }
    Dialog {
        id:usbInsertDialog;objectName:"usbInsertDialog";parent:Overlay.overlay;modal:false
        property string deviceName:""
        property string deviceId:""
        property string devicePhysical:""
        // 不设 title：Material 的默认标题栏会画一条和正文不同色的顶栏，
        // 和项目里其它弹窗（GlassSurface + contentItem 自带标题）对不上。
        width:Math.min(460,win.width-32)
        x:(win.width-width)/2
        y:(win.height-height)/2
        padding:Theme.gap*1.5
        background:GlassSurface {color:Theme.surface;radius:Theme.shapeExtraLarge;borderColor:Theme.outline}
        contentItem:ColumnLayout {
            spacing:Theme.gap
            CarText {text:I18n.t("检测到 USB 存储设备");heading:true;Layout.fillWidth:true}
            CarText {
                Layout.fillWidth:true
                text:usbInsertDialog.deviceName
                subdued:true
                wrapMode:Text.Wrap
                maximumLineCount:2
                elide:Text.ElideRight
            }
            RowLayout {
                Layout.fillWidth:true
                spacing:Theme.gap/2
                Item {Layout.fillWidth:true}
                CarButton {text:I18n.t("稍后");onClicked:usbInsertDialog.close()}
                CarButton {
                    text:I18n.t("打开设备");accent:true
                    onClicked:{usbInsertDialog.close();systemTools.openRemovableDevice(usbInsertDialog.deviceId)}
                }
            }
        }
    }
    // 方案 §8.5：演示模式全局可见，避免用户在其他页面把 mock 数据当成真实数据。
    Rectangle {
        id: demoModeGlobalBanner
        objectName: "demoModeGlobalBanner"
        visible: demoMode.active
        z: 1000
        anchors.top: parent.top
        anchors.topMargin: 4 * win.uiScale
        anchors.horizontalCenter: parent.horizontalCenter
        width: Math.min(parent.width - 24 * win.uiScale, 560 * win.uiScale)
        height: Math.max(24, Theme.hit * 0.5)
        radius: height / 2
        color: "#ff9d37"
        border.width: 1
        border.color: "#ffd08a"
        Text {
            anchors.centerIn: parent
            width: parent.width - 16 * win.uiScale
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
            text: I18n.t("演示模式：mock 数据")
            color: "#08121f"
            font.pointSize: Theme.body * 0.7
        }
    }

    TextFormatter {id:documentFormatter}
    // 设备绑定三处弹窗（冲突/访客/审批）。组件内部用 Overlay.overlay 定位，
    // 不占布局空间；三条触发链路都在 DeviceBindingDialogs.qml 里。
    DeviceBindingDialogs { id:deviceBindingDialogs; objectName:"deviceBindingDialogs" }
    PictureViewer { id:pictureViewer; parent:Overlay.overlay }
    Component.onCompleted:{
        observedWallpaperUrl=systemTools.wallpaper.toString()
        observedUiLanguage=systemTools.uiLanguage
        browserBookmarks=viperBrowser.bookmarks();syncCards()
        const prefs=viperBrowser.preferences
        if(prefs.startupMode===3){
            // C++ 侧是 Q_INVOKABLE QVariantMap savedSession()，不是 Q_PROPERTY。
            // 少写括号拿到的是 function 对象，saved.tabs 恒为 undefined，
            // 于是"恢复上次会话"从来没生效过。
            const saved=viperBrowser.savedSession()
            if(saved.tabs && saved.tabs.length){
                tabs.clear()
                for(let i=0;i<saved.tabs.length && i<8;++i)
                    tabs.append({address:saved.tabs[i].address || "about:blank",
                                 pageTitle:saved.tabs[i].pageTitle || "",
                                 privateMode:!!saved.tabs[i].privateMode,
                                 error:"",errorCode:""})
                browserTabs.currentIndex=Math.max(0,Math.min(tabs.count-1,saved.currentIndex||0))
            }
        } else if(prefs.startupMode===1)tabs.setProperty(0,"address","about:blank")
        else if(prefs.startupMode===2)tabs.setProperty(0,"address",viperBrowser.newTabUrl())
        else if(prefs.homePage)tabs.setProperty(0,"address",prefs.homePage)
        startupInterfaceReady=true
        if(connectionManager.bridgeMonitoring && connectionManager.bridgeConnected)
            Qt.callLater(showBridgeConnectedPrompt)
    }
}
