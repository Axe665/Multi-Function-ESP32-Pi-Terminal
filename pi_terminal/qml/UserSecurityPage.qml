import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「用户与权限」设置页（2026-12 重做）。
//
// 分段：我的账户 / 安全 / 其他用户 / 数据 / 高级（分段按钮由 SettingsPage 顶栏渲染）。
// 段内只有两层：SettingsSection 分组标题 + 卡内 SettingsRow；
// 卡里不放说明段、不放大图标，状态值一律走 SettingsRow.value 靠右显示。
//
// 「我的账户」「数据」两段按 docs/design/settings-design-system.md 重排：
// - 页面上只留身份与动作入口；U 盘、密码、备份文件、PIN 都在点击后的弹窗里，
//   参数不常驻，界面宽度不再被输入框和列表吃掉。
// - 不可撤销的操作收在段尾的「危险操作」分组，确认仍在弹窗内完成。
// - 函数体（changePin / prepareSave / requestRestore / requestPurge / confirmPurge…）
//   一行没动，弹窗只负责收集参数再调用它们；objectName 全部保留。
//
// 两种形态，共用同一批段内容：
// - section >= 0（设置页右栏）：SettingsSegmented 分段切换，section 即初始段。
// - section < 0（独立实例化：配对 UI 测试、设计预览）：五段同屏平铺。
//   平铺时控件依然全部创建并可见，测试按 objectName 查找的既有约定不变。
//
// 边界（与原实现一致）：
// - 只在有会话的界面里展示与输入；身份、PIN、恢复码的判定全在 SessionManager。
// - 恢复码由服务端生成，界面只显示一次，不落盘、不写日志。
// - 非管理员看到明确的「需要管理员权限」，不是空白页。
// - 备份/恢复/清空直接调 SecurityService 的既有接口；本页不碰数据库。
//
// 段内容在 Component 作用域里创建，外层函数看不到它们的 id。因此这些
// 「被函数读写」的输入框在创建时注册到 page.fields，函数按名字取用。
// 2026-12 起页面上已没有常驻输入框，注册点搬进各自弹窗的 contentItem：
// 弹窗内容随页面一起创建，未打开时句柄也在，exportDatabase()/requestPurge()
// 这类由测试直接调用的函数仍能拿到字段。
Item {
    id: page

    // ---- 对外契约（UserSecurityView / Main / 配对 UI 测试依赖，勿删）----
    property string message: ""
    property string recoveryCode: ""
    // 与 WeatherTools 同一模式：页面只发信号，宿主把作者那个 screenKeyboard 弹出来。
    signal keyboardRequested()
    // 弹窗关闭时把宿主键盘收回去；条目本身仍是作者的 FloatingKeyboard。
    signal keyboardDismissed()
    signal closeRequested()
    // 账户真正删掉之后发一次：宿主据此拉起等待层（至少 4 秒）再切下一个界面。
    signal accountDeleted(bool lastAdmin)

    // 旧入口（UserSecurityView）用它指定分区；新结构里分段即分区，一一对应。
    property int section: -1
    property bool embedded: false
    // 平铺形态（section < 0）：单测与设计预览时五段同屏。
    readonly property bool showAllSections: page.section < 0
    // 设置页右栏形态。独立实例化时 section 保持 -1，五段平铺。
    readonly property bool paged: page.section >= 0

    // 顶栏分段按钮的数据源：SettingsPage 顶栏按这个数组渲染药丸。
    // 「其他用户」是管理员专属——非管理员按钮保留但置灰，与其它禁用控件一致，
    // 不在段内写一段「需要管理员权限」的长说明。
    readonly property var segments: [
        { key: "account",  title: I18n.t("我的账户"), icon: "s_manage_accounts", disabled: false },
        { key: "security", title: I18n.t("安全"),     icon: "s_lock", disabled: false },
        { key: "users",    title: I18n.t("其他用户"), icon: "s_user_plus", disabled: !sessionManager.isAdmin },
        { key: "data",     title: I18n.t("数据"),     icon: "s_database", disabled: false },
        // 「高级」没有一眼能读懂的图标，留空比放个齿轮强（规范 §五）。
        { key: "advanced", title: I18n.t("高级"),     icon: "", disabled: false }
    ]
    // SettingsPage.pickSegment() 先写 currentIndex 再调这个信号，两件事都要生效。
    signal segmentActivated(int index)
    // 顶栏按钮与段内容的唯一真源：宿主写这里，内容跟着换。
    property alias currentIndex: segmented.currentIndex

    // 段内输入框的句柄：创建时注册、销毁时注销。见文件头说明。
    property var fields: ({})

    // 键盘上沿（窗口坐标）。宿主把 screenKeyboard.y 传进来；弹窗据此上移，
    // 否则聚焦 PIN / 密码框时，弹出的数字键盘会盖住「保存」。
    property real keyboardTop: 1e9
    function dialogY(popup) {
        if (!popup || !popup.parent) return 0
        const centered = Math.max(0, (popup.parent.height - popup.height) / 2)
        if (page.keyboardTop >= 1e8) return centered
        return Math.max(0, Math.min(centered, page.keyboardTop - popup.height - Theme.gap))
    }

    onSectionChanged: if (page.section >= 0) page.currentIndex = page.segmentForSection(page.section)

    function segmentForSection(value) {
        switch (value) {
        case 0: return 0
        case 1: return 1
        case 2: return 2
        case 3: return 3
        case 4: return 4      // 「高级」：只读调试区
        default: return 0
        }
    }

    // 恢复码按 4 字符分组：展示与抄写核对共用同一份拆分。
    readonly property var recoveryGroups: {
        const normalized = String(recoveryCode || "").toUpperCase().replace(/[^A-Z0-9]/g, "")
        const out = []
        for (let i = 0; i + 4 <= normalized.length && out.length < 6; i += 4)
            out.push(normalized.substr(i, 4))
        return out
    }
    // 新建用户后的恢复码必须核对第 2、5 组才能关闭（与首次开机向导一致）。
    property string resetPinError: ""

    // 手工读数：后端 readings 表是血压专用（metric=pressure，值域 0–400）。
    property var readingRows: []
    property string readingUnit: "mmHg"

    // 危险操作的待确认参数；点「确认」前不落任何状态。
    property string pendingRestorePath: ""
    property string pendingRestorePassword: ""
    property int pendingRestoreVersion: 0
    property string pendingSaveKind: ""
    property string pendingSavePath: ""
    property string pendingSavePassword: ""
    property string operationKind: ""
    property double operationStartedAt: 0
    property var pendingOperationResult: null
    property string resultTitleText: ""
    property string resultBodyText: ""
    property bool resultIsError: false
    readonly property bool backupBusy: hasSecurityService && securityService.backupBusy

    // 数据页：目标 U 盘与备份文件选择。挂载点、文件名后缀都不展示给用户。
    // 插拔由 systemTools.removableDevices 驱动，界面跟着刷新。
    readonly property var usbDevices: (typeof systemTools !== "undefined" && systemTools)
                                      ? systemTools.removableDevices : []

    function usbStillPresent(id) {
        if (id === "") return false
        for (let i = 0; i < page.usbDevices.length; ++i)
            if (page.usbDevices[i].id === id) return true
        return false
    }

    function firstWritableUsb() {
        for (let i = 0; i < page.usbDevices.length; ++i) {
            const device = page.usbDevices[i]
            if (device.mounted && !device.readOnly) return device.id
        }
        return ""
    }

    function firstMountedUsb() {
        for (let i = 0; i < page.usbDevices.length; ++i) {
            const device = page.usbDevices[i]
            if (device.mounted) return device.id
        }
        return ""
    }

    onUsbDevicesChanged: {
        if (page.exportUsbId !== "" && !page.usbStillPresent(page.exportUsbId)) page.exportUsbId = ""
        if (page.backupUsbId !== "" && !page.usbStillPresent(page.backupUsbId)) page.backupUsbId = ""
        if (page.restoreUsbId !== "" && !page.usbStillPresent(page.restoreUsbId)) {
            page.restoreUsbId = ""
            page.restoreFiles = []
            page.restoreFileLocation = ""
        }
        // 只有一块盘时直接选中：用户插盘后填密码即可导出，不必先猜要点一下列表。
        // 多块盘时仍保留手动选择，避免把数据写到错误的目标。
        const writable = page.firstWritableUsb()
        if (page.exportUsbId === "") page.exportUsbId = writable
        if (page.backupUsbId === "") page.backupUsbId = writable
        if (page.restoreUsbId === "") {
            const mounted = page.firstMountedUsb()
            if (mounted !== "") {
                page.restoreUsbId = mounted
                page.restoreFiles = (typeof systemTools !== "undefined" && systemTools)
                                    ? systemTools.removableBackups(mounted) : []
            }
        }
    }
    property string exportUsbId: ""
    property string backupUsbId: ""
    property string restoreUsbId: ""
    property var restoreFiles: []
    property string restoreFileLocation: ""

    // 头像选择器当前目录（相对 filesRoot）。
    property string avatarFolder: ""

    // 管理员删除目标；确认框每次只处理一个目标。
    property string adminTargetId: ""
    property string adminTargetDisplayName: ""

    // 删除账户的一次待确认：PIN 已经验过，等确认弹窗点头才真正动手。
    property bool pendingDeleteIsSelf: false
    property string pendingDeleteName: ""

    // 「添加用户」表单默认收起，点按钮再展开（测试会直接改这个属性）。
    property bool addUserOpen: false
    // 清空数据前的 PIN 重验是异步的：PBKDF2 交给 KdfClient 子进程，界面不再冻结。
    property bool purgeBusy: false
    readonly property var users: sessionManager.users
    readonly property int adminCount: {
        let count = 0
        for (const user of page.users) if (user.admin) ++count
        return count
    }
    // 最后一名管理员也可以自删（2026-11-01 起）：删除后注册表为空，
    // 宿主把首次开机向导重新拉起来，用户在那里重建管理员。
    readonly property bool lastAdmin: sessionManager.isAdmin && page.adminCount <= 1
    readonly property bool canDeleteOwnAccount: sessionManager.loggedIn
    readonly property bool hasSecurityService: typeof securityService !== "undefined" && securityService
    readonly property bool hasSecurityStatus: typeof securityStatus !== "undefined" && securityStatus

    // 安全状态是响应式的（QFileSystemWatcher），直接绑定即可。
    readonly property var trustRows: hasSecurityStatus ? securityStatus.trustRecords : []
    readonly property bool trustHealthy: hasSecurityStatus ? securityStatus.trustStoreHealthy : false
    readonly property string trustPath: hasSecurityStatus ? securityStatus.trustStorePath : ""
    readonly property string identityFingerprint: hasSecurityStatus ? securityStatus.identityFingerprint : ""
    readonly property string identityState: hasSecurityStatus ? securityStatus.identityState : "unavailable"
    readonly property bool uidKeyReady: hasSecurityStatus ? securityStatus.uidKeyReady : false

    implicitHeight: body.implicitHeight

    ColumnLayout {
        id: body
        width: parent.width
        spacing: Theme.gap

        // 页面级反馈（导出/备份/清空的结果都落在这里，和原来页头那条同一处）。
        SettingsHint {
            Layout.fillWidth: true
            visible: page.message.length > 0
            warning: true
            iconName: "s_warning"
            text: page.message
        }

        // ---- 设置页右栏：分段内容（分段按钮由 SettingsPage 顶栏统一渲染）----
        SettingsSegmented {
            id: segmented
            objectName: "userSecuritySegmented"
            Layout.fillWidth: true
            visible: page.paged
            // 平铺形态下不建任何段，避免与下面的五个 Loader 各建一份。
            segments: page.paged ? [
                { key: "account",  title: I18n.t("我的账户"), icon: "s_manage_accounts", component: accountSegment  },
                { key: "security", title: I18n.t("安全"),     icon: "s_lock", component: securitySegment },
                { key: "users",    title: I18n.t("其他用户"), icon: "s_user_plus", component: userSegment     },
                { key: "data",     title: I18n.t("数据"),     icon: "s_database", component: dataSegment     },
                { key: "advanced", title: I18n.t("高级"),     icon: "", component: advancedSegment }
            ] : []
        }

        // ---- 独立实例化：五段平铺（section < 0）----
        // 直接挂在 body 下，不再套一层 ColumnLayout：嵌套布局在窄宽下会触发
        // Layout polish loop（QQuickColumnLayout 反复重排）。
        Loader {
            Layout.fillWidth: true
            Layout.preferredHeight: item ? item.implicitHeight : 0
            Layout.topMargin: page.paged ? 0 : Theme.gap * 0.75
            visible: !page.paged
            active: !page.paged
            sourceComponent: accountSegment
        }
        Loader {
            Layout.fillWidth: true
            Layout.preferredHeight: item ? item.implicitHeight : 0
            Layout.topMargin: page.paged ? 0 : Theme.gap * 0.75
            visible: !page.paged
            active: !page.paged
            sourceComponent: securitySegment
        }
        Loader {
            Layout.fillWidth: true
            Layout.preferredHeight: item ? item.implicitHeight : 0
            Layout.topMargin: page.paged ? 0 : Theme.gap * 0.75
            visible: !page.paged
            active: !page.paged
            sourceComponent: userSegment
        }
        Loader {
            Layout.fillWidth: true
            Layout.preferredHeight: item ? item.implicitHeight : 0
            Layout.topMargin: page.paged ? 0 : Theme.gap * 0.75
            visible: !page.paged
            active: !page.paged
            sourceComponent: dataSegment
        }
        Loader {
            Layout.fillWidth: true
            Layout.preferredHeight: item ? item.implicitHeight : 0
            Layout.topMargin: page.paged ? 0 : Theme.gap * 0.75
            visible: !page.paged
            active: !page.paged
            sourceComponent: advancedSegment
        }
    }

    // ══ 段一：我的账户 ═══════════════════════════════════════════
    // 只留身份本身：头像、名称、角色、改名。参数与危险操作都不常驻。
    // 「删除账户」收进段尾的「危险操作」；selfDeleteDialog 的 PIN 校验与
    // 5 秒冷静期原样保留，这里只换入口。
    Component {
        id: accountSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("我的账户")

                SettingsRow {
                    title: sessionManager.activeDisplayName
                    value: sessionManager.isAdmin ? I18n.t("管理员") : I18n.t("普通用户")

                    // 头像本身就是入口。套一层等高容器：Row 会把子项顶对齐，
                    // 直接放 Avatar 会在 56 高的行里明显偏上。
                    Item {
                        width: 48
                        height: 48
                        Avatar {
                            anchors.centerIn: parent
                            size: 44
                            source: sessionManager.ownAvatarSource
                            displayName: sessionManager.activeDisplayName
                            MouseArea {
                                anchors.fill: parent
                                onClicked: {
                                    page.avatarFolder = ""
                                    page.message = ""
                                    avatarPicker.open()
                                }
                            }
                        }
                    }
                    IconButton {
                        objectName: "renameOwnAccount"
                        iconName: "s_pencil"
                        label: I18n.t("改名")
                        onClicked: {
                            renameField.text = sessionManager.activeDisplayName
                            renameError.text = ""
                            renameDialog.open()
                        }
                    }
                }

                SettingsRow {
                    showDivider: true
                    title: I18n.t("头像")
                    value: sessionManager.ownAvatarSource !== "" ? I18n.t("已设置") : I18n.t("默认")
                    // 与上面的「改名」同一枚编辑图标。
                    IconButton {
                        objectName: "changeAvatarButton"
                        iconName: "s_pencil"
                        label: I18n.t("更换头像")
                        onClicked: {
                            page.avatarFolder = ""
                            page.message = ""
                            avatarPicker.open()
                        }
                    }
                    IconButton {
                        objectName: "removeAvatarButton"
                        iconName: "s_trash"
                        label: I18n.t("移除头像")
                        visible: sessionManager.ownAvatarSource !== ""
                        onClicked: {
                            if (sessionManager.removeOwnAvatar())
                                page.message = I18n.t("头像已移除")
                        }
                    }
                }
            }

            // 段尾的危险操作：删除账户的真实校验全在弹窗里，这里只是一行入口。
            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("危险操作")

                SettingsRow {
                    danger: true
                    enabled: page.canDeleteOwnAccount
                    title: I18n.t("删除我的账户")
                    description: I18n.t("账户删除后无法恢复")
                    value: page.lastAdmin ? I18n.t("最后一名管理员") : ""
                    valueColor: Theme.warning
                    SettingsRowAction {
                        objectName: "deleteOwnAccountButton"
                        iconName: "s_trash"
                        label: I18n.t("删除")
                        enabled: page.canDeleteOwnAccount
                        onClicked: selfDeleteDialog.open()
                    }
                }
            }
        }
    }

    // ══ 段二：安全 ═══════════════════════════════════════════════
    // 改 PIN、用恢复码重置 PIN，以及只读的安全状态（信任库 / 身份 / UID key / 槽位）。
    Component {
        id: securitySegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("PIN")

                SettingsRow {
                    visible: sessionManager.loggedIn
                    iconName: "s_lock"
                    title: I18n.t("修改 PIN")
                    description: I18n.t("至少 6 位数字")
                    SettingsRowAction {
                        objectName: "changePinButton"
                        iconName: "s_pencil"
                        label: I18n.t("修改")
                        onClicked: {
                            page.message = ""
                            changePinDialog.open()
                        }
                    }
                }

                // 忘记旧 PIN 时的自救路径：恢复码验证通过后重设 PIN，不需要旧 PIN。
                // 恢复码不轮换——它封装的是同一个 DB key，用户手里那份继续有效。
                SettingsRow {
                    showDivider: true
                    visible: sessionManager.loggedIn
                    iconName: "s_refresh"
                    title: I18n.t("用恢复码重置 PIN")
                    description: I18n.t("忘记旧 PIN 时使用")
                    SettingsRowAction {
                        objectName: "resetPinWithCodeButton"
                        iconName: "s_refresh"
                        label: I18n.t("重置")
                        onClicked: {
                            page.resetPinError = ""
                            resetCode.text = ""
                            resetNewPin.text = ""
                            resetNewPin2.text = ""
                            resetPinDialog.open()
                        }
                    }
                }
            }
        }
    }

    // ══ 段三：用户 ═══════════════════════════════════════════════
    // 账户列表、管理员入口与添加用户。非管理员整段置灰（与顶栏按钮的置灰状态一致）。
    Component {
        id: userSegment
        ColumnLayout {
            spacing: Theme.gap
            // 非管理员整段不可操作，控件统一置灰，不另写一行说明。
            enabled: sessionManager.isAdmin

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("账户列表")

                SettingsRow {
                    visible: sessionManager.isAdmin
                    title: I18n.t("账户管理")
                    SettingsRowAction {
                        objectName: "accountManagerButton"
                        iconName: "s_manage_accounts"
                        label: I18n.t("打开")
                        onClicked: accountManager.open()
                    }
                }

                SettingsRow {
                    visible: !sessionManager.isAdmin
                    enabled: false
                    title: I18n.t("账户管理")
                    value: I18n.t("需要管理员权限")
                }

                Repeater {
                    model: page.users
                    delegate: SettingsRow {
                        required property var modelData
                        required property int index
                        showDivider: index > 0
                        title: modelData.displayName
                               + (modelData.userId === sessionManager.activeUserId ? I18n.t("（你）") : "")
                        value: {
                            const role = modelData.admin ? I18n.t("管理员") : I18n.t("普通用户")
                            return role + " · " + (modelData.disabled ? I18n.t("已停用") : I18n.t("可以登录"))
                        }
                        valueColor: modelData.disabled ? Theme.warning : Theme.foreground
                        Item {
                            width: 40
                            height: 40
                            Avatar {
                                anchors.centerIn: parent
                                size: 36
                                displayName: modelData.displayName
                            }
                        }
                        SettingsRowAction {
                            objectName: "deleteUserRow"
                            iconName: "s_trash"
                            label: I18n.t("删除")
                            visible: sessionManager.isAdmin
                                     && modelData.userId !== sessionManager.activeUserId
                            onClicked: page.openAdminDelete(modelData)
                        }
                    }
                }

                SettingsRow {
                    showDivider: true
                    visible: page.users.length === 0
                    title: I18n.t("还没有用户")
                }
            }

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("添加用户")

                SettingsRow {
                    visible: sessionManager.isAdmin
                    title: page.addUserOpen ? I18n.t("取消添加") : I18n.t("添加用户")
                    SettingsRowAction {
                        objectName: "addUserButton"
                        iconName: page.addUserOpen ? "s_close" : "s_add"
                        label: page.addUserOpen ? I18n.t("取消") : I18n.t("添加")
                        onClicked: {
                            page.addUserOpen = !page.addUserOpen
                            if (!page.addUserOpen) {
                                if (page.fields.newUserName) page.fields.newUserName.text = ""
                                if (page.fields.newUserPin) page.fields.newUserPin.text = ""
                                if (page.fields.newUserAdmin) page.fields.newUserAdmin.checked = false
                            }
                        }
                    }
                }

                // 默认收起，点「添加」再展开（Android 的「添加用户」）。
                Item {
                    width: parent.width
                    visible: sessionManager.isAdmin && page.addUserOpen
                    implicitHeight: addUserForm.implicitHeight + Theme.gap * 2

                    ColumnLayout {
                        id: addUserForm
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.leftMargin: Theme.gap * 2 + 18 * Theme.scaleFactor
                        anchors.rightMargin: Theme.gap
                        y: Theme.gap * 0.5
                        spacing: Theme.gap * 0.75

                        CarField {
                            id: newUserName
                            objectName: "newUserName"
                            Layout.fillWidth: true
                            placeholderText: I18n.t("显示名")
                            onKeyboardRequested: page.keyboardRequested()
                            Component.onCompleted: page.fields.newUserName = newUserName
                            Component.onDestruction: if (page.fields.newUserName === newUserName) page.fields.newUserName = null
                        }
                        CarField {
                            id: newUserPin
                            objectName: "newUserPin"
                            Layout.fillWidth: true
                            kind: "pin"
                            echoMode: TextInput.Password
                            placeholderText: I18n.t("初始 PIN")
                            onKeyboardRequested: page.keyboardRequested()
                            Component.onCompleted: page.fields.newUserPin = newUserPin
                            Component.onDestruction: if (page.fields.newUserPin === newUserPin) page.fields.newUserPin = null
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Theme.gap / 2
                            CarText {
                                Layout.fillWidth: true
                                text: I18n.t("设为管理员")
                                color: Theme.foreground
                            }
                            Switch {
                                id: newUserAdmin
                                objectName: "newUserAdmin"
                                implicitHeight: Theme.hit
                                Component.onCompleted: page.fields.newUserAdmin = newUserAdmin
                                Component.onDestruction: if (page.fields.newUserAdmin === newUserAdmin) page.fields.newUserAdmin = null
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            Item { Layout.fillWidth: true }
                            CarButton {
                                objectName: "createUserButton"
                                text: I18n.t("创建")
                                compact: true
                                auditControl: false
                                onClicked: page.createUser()
                            }
                        }
                    }
                }
            }
        }
    }

    // ══ 段四：数据 ═══════════════════════════════════════════════
    // 页面上只留三个动作行 + 清空入口；U 盘、密码、备份文件都进点击后的弹窗。
    // 动作按钮只负责打开参数弹窗，真正的校验仍走 exportDatabase() /
    // createBackup() / requestRestore() / requestPurge()，函数体没有改动。
    Component {
        id: dataSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("导出与备份")

                SettingsRow {
                    title: I18n.t("导出数据库")
                    value: page.usbDevices.length === 0 ? I18n.t("未插 U 盘")
                         : (page.exportUsbId === "" ? I18n.t("U 盘不可写") : I18n.t("U 盘就绪"))
                    valueColor: page.exportUsbId === "" ? Theme.warning : Theme.foreground
                    SettingsRowAction {
                        objectName: "exportDatabaseButton"
                        iconName: "s_download"
                        label: I18n.t("导出")
                        enabled: sessionManager.loggedIn
                        onClicked: {
                            page.message = ""
                            exportDialog.open()
                        }
                    }
                }

                SettingsRow {
                    showDivider: true
                    title: I18n.t("备份当前用户")
                    value: page.usbDevices.length === 0 ? I18n.t("未插 U 盘")
                         : (page.backupUsbId === "" ? I18n.t("U 盘不可写") : I18n.t("U 盘就绪"))
                    valueColor: page.backupUsbId === "" ? Theme.warning : Theme.foreground
                    SettingsRowAction {
                        objectName: "createBackupButton"
                        iconName: "s_save"
                        label: I18n.t("备份")
                        enabled: sessionManager.loggedIn
                        onClicked: {
                            page.message = ""
                            backupDialog.open()
                        }
                    }
                }

                SettingsRow {
                    showDivider: true
                    title: I18n.t("从备份恢复")
                    value: page.restoreFiles.length === 0
                           ? I18n.t("没有备份")
                           : page.restoreFiles.length + I18n.t(" 个备份")
                    valueColor: page.restoreFiles.length === 0 ? Theme.warning : Theme.foreground
                    SettingsRowAction {
                        objectName: "restoreBackupButton"
                        iconName: "s_refresh"
                        label: I18n.t("恢复")
                        enabled: sessionManager.loggedIn
                        onClicked: {
                            page.message = ""
                            restoreDialog.open()
                        }
                    }
                }
            }

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("危险操作")

                SettingsRow {
                    danger: true
                    visible: sessionManager.isAdmin
                    title: I18n.t("清空本用户数据")
                    description: I18n.t("不可撤销")
                    SettingsRowAction {
                        objectName: "purgeDataButton"
                        iconName: "s_trash"
                        label: I18n.t("清空")
                        visible: sessionManager.isAdmin
                        enabled: !page.backupBusy
                        onClicked: {
                            page.message = ""
                            purgeConfirm.open()
                        }
                    }
                }
            }

            // ---- 手工读数（暂时不做）----
            // 血压计界面保留在项目内，当前版本不开放。readings 表、ModuleDataApi 的
            // 写入/查询接口、I18n 词条都还在，只是入口收起。恢复方法：把下面
            // visible 改成 sessionManager.loggedIn，并确认 SecurityService 的 readings 接口仍存在。
            ColumnLayout {
                Layout.fillWidth: true
                visible: false      // ← 暂时不做
                spacing: Theme.gap * 0.75

                CarField {
                    id: readingValue
                    objectName: "readingValue"
                    Layout.fillWidth: true
                    inputMethodHints: Qt.ImhFormattedNumbersOnly
                    placeholderText: I18n.t("数值")
                    onKeyboardRequested: page.keyboardRequested()
                    Component.onCompleted: page.fields.readingValue = readingValue
                    Component.onDestruction: if (page.fields.readingValue === readingValue) page.fields.readingValue = null
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.gap / 2
                    CarText {
                        Layout.fillWidth: true
                        text: I18n.t("单位")
                        color: Theme.foreground
                    }
                    CarButton {
                        objectName: "readingUnitMmHg"
                        text: "mmHg"
                        checked: page.readingUnit === "mmHg"
                        onClicked: page.readingUnit = "mmHg"
                    }
                    CarButton {
                        objectName: "readingUnitKPa"
                        text: "kPa"
                        checked: page.readingUnit === "kPa"
                        onClicked: page.readingUnit = "kPa"
                    }
                }
                CarField {
                    id: readingDevice
                    objectName: "readingDevice"
                    Layout.fillWidth: true
                    placeholderText: I18n.t("设备型号")
                    text: I18n.t("手动录入")
                    onKeyboardRequested: page.keyboardRequested()
                    Component.onCompleted: page.fields.readingDevice = readingDevice
                    Component.onDestruction: if (page.fields.readingDevice === readingDevice) page.fields.readingDevice = null
                }
                RowLayout {
                    Layout.fillWidth: true
                    Item { Layout.fillWidth: true }
                    CarButton {
                        objectName: "addReadingButton"
                        text: I18n.t("保存读数")
                        iconName: "s_check_circle"
                        compact: true
                        onClicked: page.addReading()
                    }
                }

                CarText {
                    Layout.fillWidth: true
                    visible: page.readingRows.length === 0
                    text: I18n.t("还没有读数")
                    color: Theme.outline
                    fontPixelSize: Theme.fontGroup
                }
                Repeater {
                    model: page.readingRows
                    delegate: RowLayout {
                        required property var modelData
                        Layout.fillWidth: true
                        Layout.minimumHeight: Theme.hit
                        spacing: Theme.gap / 2
                        CarText {
                            Layout.preferredWidth: 150 * Theme.scaleFactor
                            text: Qt.formatDateTime(new Date(modelData.receivedAtMs), "MM-dd HH:mm")
                            color: Theme.outline
                            fontPixelSize: Theme.fontNote
                        }
                        CarText {
                            Layout.fillWidth: true
                            text: (modelData.hasValue ? String(modelData.value) : I18n.t("无值"))
                                  + " " + (modelData.unit || "")
                            color: Theme.foreground
                            fontPixelSize: Theme.body
                            elide: Text.ElideRight
                        }
                        CarText {
                            Layout.preferredWidth: 120 * Theme.scaleFactor
                            text: modelData.source === "user.entry" ? I18n.t("手动录入") : I18n.t("设备")
                            color: Theme.outline
                            fontPixelSize: Theme.fontNote
                            horizontalAlignment: Text.AlignRight
                        }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    Item { Layout.fillWidth: true }
                    SettingsRowAction {
                        objectName: "refreshReadingsButton"
                        iconName: "s_refresh"
                        label: I18n.t("刷新读数")
                        onClicked: page.refreshReadings()
                    }
                }
            }
        }
    }

    Connections {
        target: page.hasSecurityService ? securityService : null
        function onBackupFinished(ok, version, historyCount, recordCount, restore) {
            page.onBackupFinished(ok, version, historyCount, recordCount, restore)
        }
    }

    // 异步 PIN 重验的结果：只有本页发起过（purgeBusy）才消费，避免串到别的流程。
    Connections {
        target: sessionManager
        function onPinReauthFinished(ok, error) { page.onPurgeReauth(ok, error) }
    }

    Component.onCompleted: refreshReadings()

    function identityStateText() {
        if (identityState === "ready") return I18n.t("正常")
        if (identityState === "missing") return I18n.t("未生成")
        if (identityState === "corrupt") return I18n.t("已损坏")
        return I18n.t("不可用")
    }

    function refreshReadings() {
        if (!hasSecurityService) {
            readingRows = []
            return
        }
        readingRows = securityService.readings(10)
    }


    function deleteErrorText(code) {
        switch (code) {
        case "AUTH_FAILED": return I18n.t("PIN 不正确")
        case "BUSY": return I18n.t("请先结束正在进行的任务")
        case "LAST_ADMIN": return I18n.t("至少保留一个管理员")
        case "NOT_AUTHORIZED": return I18n.t("没有权限")
        case "NOT_FOUND": return I18n.t("账户不存在或已停用")
        case "NAME_MISMATCH": return I18n.t("显示名不匹配")
        case "STORAGE_UNAVAILABLE": return I18n.t("删除失败")
        default: return I18n.t("操作失败")
        }
    }

    function openAdminDelete(user) {
        page.adminTargetId = user.userId
        page.adminTargetDisplayName = user.displayName
        accountManager.close()
        adminDeleteDialog.open()
    }

    // 第一段：只验 PIN。验过才开二次确认，PIN 错就地报错，不让人先点两层再失败。
    function confirmOwnDelete() {
        if (!sessionManager.verifyPin(selfDeletePin.text)) {
            selfDeleteError.text = page.deleteErrorText("AUTH_FAILED")
            return
        }
        selfDeleteError.text = ""
        page.pendingDeleteIsSelf = true
        page.pendingDeleteName = sessionManager.activeDisplayName
        deleteConfirm.open()
    }

    function confirmAdminDelete() {
        if (!sessionManager.verifyPin(adminPin.text)) {
            adminDeleteError.text = page.deleteErrorText("AUTH_FAILED")
            return
        }
        adminDeleteError.text = ""
        page.pendingDeleteIsSelf = false
        page.pendingDeleteName = page.adminTargetDisplayName
        deleteConfirm.open()
    }

    // 第二段：确认弹窗点头之后才真正删。
    function executeDelete() {
        deleteConfirm.close()
        if (page.pendingDeleteIsSelf) {
            const wasLastAdmin = page.lastAdmin
            const code = sessionManager.deleteOwnAccount(selfDeletePin.text)
            if (code === "") {
                // 账户已删；注册表为空时宿主拉起首次开机向导，但会先过等待层。
                page.keyboardDismissed()
                selfDeletePin.text = ""
                selfDeleteDialog.close()
                page.accountDeleted(wasLastAdmin)
                return
            }
            selfDeleteError.text = page.deleteErrorText(code)
            return
        }
        const removedName = page.adminTargetDisplayName
        const code = sessionManager.deleteUser(adminPin.text, page.adminTargetId,
                                               adminConfirmName.text)
        if (code === "") {
            adminDeleteDialog.close()
            page.adminTargetId = ""
            page.adminTargetDisplayName = ""
            page.message = I18n.t("已删除账户 ") + removedName
            page.accountDeleted(false)
            return
        }
        adminDeleteError.text = page.deleteErrorText(code)
    }

    function createUser() {
        const name = page.fields.newUserName.text.trim()
        if (name.length === 0) { message = I18n.t("请填写显示名"); return }
        const out = sessionManager.createUser(name, page.fields.newUserPin.text, page.fields.newUserAdmin.checked)
        if (!out || !out.userId) {
            message = sessionManager.message || I18n.t("创建失败")
            return
        }
        message = ""
        recoveryCode = out.recoveryCode || ""
        page.fields.newUserName.text = ""
        page.fields.newUserPin.text = ""
        page.fields.newUserAdmin.checked = false
        if (recoveryCode.length > 0) recoveryDialog.open()
    }

    // 改自己的显示名：名字不参与鉴权，后端只改注册表字段。
    function submitRename() {
        const name = renameField.text.trim()
        if (name.length < 2) { renameError.text = I18n.t("名字至少需要 2 个字符"); return }
        const code = sessionManager.changeOwnDisplayName(name)
        if (code !== "") {
            renameError.text = code === "NAME_INVALID"
                    ? I18n.t("名字需要 2–24 个字符")
                    : I18n.t("保存失败，请重试")
            return
        }
        renameError.text = ""
        page.keyboardDismissed()
        renameDialog.close()
        page.message = I18n.t("名字已更新")
    }

    function changePin() {
        if (!sessionManager.changeOwnPin(page.fields.oldPin.text, page.fields.newPin.text)) {
            message = I18n.t("PIN 不正确或新 PIN 不合规")
            return
        }
        message = I18n.t("PIN 已更新")
        page.fields.oldPin.text = ""
        page.fields.newPin.text = ""
    }

    // 已登录时用恢复码重设自己的 PIN。服务端负责验证恢复码、限速与锁定；
    // 这里只做两次输入与长度校验，错误统一成一句，避免探测。
    function submitRecoveryReset() {
        page.resetPinError = ""
        if (resetNewPin.text !== resetNewPin2.text) {
            page.resetPinError = I18n.t("两次 PIN 不一致")
            return
        }
        if (resetNewPin.text.length < 6) {
            page.resetPinError = I18n.t("PIN 至少 6 位数字")
            return
        }
        if (!sessionManager.changeOwnPinWithRecoveryCode(resetCode.text, resetNewPin.text)) {
            page.resetPinError = I18n.t("恢复码或 PIN 不正确，请重试")
            return
        }
        message = I18n.t("PIN 已更新")
        resetCode.text = ""
        resetNewPin.text = ""
        resetNewPin2.text = ""
        resetPinDialog.close()
    }

    // U 盘上的真实文件名只在这里出现，界面只显示盘名与「备份 日期 时间」。
    function usbTimestamp() {
        const d = new Date()
        const p2 = n => (n < 10 ? "0" : "") + n
        return d.getFullYear() + p2(d.getMonth() + 1) + p2(d.getDate())
             + "-" + p2(d.getHours()) + p2(d.getMinutes()) + p2(d.getSeconds())
    }

    function usbFilePath(deviceId, fileName) {
        if (deviceId === "" || typeof systemTools === "undefined" || !systemTools) return ""
        return systemTools.resolveRemovablePath("@usb/" + deviceId + "/" + fileName, true)
    }

    function backupLabel(ms) {
        const d = new Date(ms)
        const p2 = n => (n < 10 ? "0" : "") + n
        return I18n.t("备份 ") + d.getFullYear() + "-" + p2(d.getMonth() + 1) + "-" + p2(d.getDate())
             + " " + p2(d.getHours()) + ":" + p2(d.getMinutes())
    }

    function exportDatabase() {
        page.prepareSave("export")
    }

    function createBackup() {
        page.prepareSave("backup")
    }

    function prepareSave(kind) {
        const passwordField = kind === "export" ? page.fields.exportPassword : page.fields.backupPassword
        const usbId = kind === "export" ? page.exportUsbId : page.backupUsbId
        const prefix = kind === "export" ? "terminal-export-" : "terminal-backup-"
        const pw = passwordField.text
        if (pw.length < 8) {
            message = kind === "export" ? I18n.t("导出密码至少 8 位") : I18n.t("备份密码至少 8 位")
            return
        }
        if (usbId === "") { message = I18n.t("请先选择 U 盘"); return }
        const path = page.usbFilePath(usbId, prefix + page.usbTimestamp() + ".optbk")
        if (path === "") { message = I18n.t("U 盘不可写或已拔出"); return }
        page.pendingSaveKind = kind
        page.pendingSavePath = path
        page.pendingSavePassword = pw
        page.message = ""
        saveConfirm.open()
    }

    function saveConfirmTitle() {
        return page.pendingSaveKind === "export"
            ? I18n.t("确认导出数据库？")
            : I18n.t("确认备份当前用户？")
    }

    function saveConfirmBody() {
        return page.pendingSaveKind === "export"
            ? I18n.t("将把当前账户的全部历史与模块记录加密写入 U 盘；文件可以在恢复页打开。")
            : I18n.t("将把当前账户的全部历史与模块记录加密写入 U 盘；文件可以在恢复页打开。")
    }

    function confirmSave() {
        const kind = page.pendingSaveKind
        const path = page.pendingSavePath
        const pw = page.pendingSavePassword
        page.pendingSavePassword = ""
        saveConfirm.close()
        page.startOperation(kind)
        if (!securityService.startBackup(path, pw)) {
            page.message = page.backupErrorText(securityService.lastBackupError)
            page.finishOperation(false, 0, 0, 0, false)
            return
        }
        if (kind === "export") page.fields.exportPassword.text = ""
        else page.fields.backupPassword.text = ""
    }

    function startOperation(kind) {
        page.message = ""
        page.operationKind = kind
        page.operationStartedAt = Date.now()
        page.pendingOperationResult = null
        backupProgressDialog.open()
    }

    function finishOperation(ok, version, historyCount, recordCount, restore) {
        page.pendingOperationResult = { ok: ok, version: version, history: historyCount,
                                        records: recordCount, restore: restore }
        const remaining = 2000 - (Date.now() - page.operationStartedAt)
        if (remaining > 0) {
            operationMinTimer.interval = remaining
            operationMinTimer.start()
        } else {
            page.finalizeOperation()
        }
    }

    function finalizeOperation() {
        if (!page.pendingOperationResult) return
        // 操作没结束就不收进度框：只可能由异常路径走到这里。
        if (page.hasSecurityService && securityService.backupBusy) {
            operationMinTimer.interval = 250
            operationMinTimer.start()
            return
        }
        const result = page.pendingOperationResult
        page.pendingOperationResult = null
        backupProgressDialog.close()
        if (!result.ok) {
            const code = page.hasSecurityService ? securityService.lastBackupError : ""
            page.resultTitleText = code === "CANCELLED"
                ? I18n.t("已取消")
                : (result.restore ? I18n.t("恢复失败") : I18n.t("保存失败"))
            page.resultBodyText = page.backupErrorText(code)
            page.resultIsError = true
            page.message = page.resultBodyText
            operationResultDialog.open()
            return
        }
        const detail = result.restore
            ? I18n.t("已恢复 v%1 快照：历史 %2 桶、模块记录 %3 条")
            : (page.operationKind === "export"
                ? I18n.t("数据库已导出到 U 盘：历史 %2 桶、模块记录 %3 条")
                : I18n.t("用户备份已创建：历史 %2 桶、模块记录 %3 条"))
        page.resultTitleText = result.restore ? I18n.t("恢复成功") : I18n.t("保存成功")
        page.resultBodyText = detail.replace("%1", String(result.version))
                                     .replace("%2", String(result.history))
                                     .replace("%3", String(result.records))
        page.resultIsError = false
        page.message = page.resultBodyText
        if (result.restore) {
            refreshReadings()
        } else {
            const targetUsb = page.operationKind === "export" ? page.exportUsbId : page.backupUsbId
            if (page.restoreUsbId === targetUsb
                    && typeof systemTools !== "undefined" && systemTools)
                page.restoreFiles = systemTools.removableBackups(targetUsb)
        }
        operationResultDialog.open()
    }

    function backupErrorText(code) {
        switch (code) {
        case "BAD_PASSWORD_OR_CORRUPT": return I18n.t("密码错误，或备份文件损坏")
        case "WRONG_USER": return I18n.t("这个备份属于其他用户")
        case "UNSUPPORTED_VERSION": return I18n.t("备份来自更新版本，请先升级终端")
        case "STORAGE_UNAVAILABLE": return I18n.t("存储不可用，请检查 U 盘")
        case "INVALID_ARGUMENT": return I18n.t("参数无效")
        case "BUSY": return I18n.t("已有备份或恢复任务在进行")
        case "CANCELLED": return I18n.t("操作已取消")
        case "NOT_AUTHORIZED": return I18n.t("没有权限或会话已锁定")
        default: return code || I18n.t("保存失败")
        }
    }

    function backupStageText(stage) {
        switch (stage) {
        case "export_history": return I18n.t("正在导出历史")
        case "export_records": return I18n.t("正在导出模块记录")
        case "seal": return I18n.t("正在加密并写入 U 盘")
        case "decrypt": return I18n.t("正在解密备份")
        case "validate": return I18n.t("正在校验备份")
        case "apply_history": return I18n.t("正在恢复历史")
        case "apply_records": return I18n.t("正在恢复模块记录")
        case "commit": return I18n.t("正在提交")
        default: return I18n.t("正在处理")
        }
    }

    function restoreVersionText(version) {
        switch (version) {
        case 1: return I18n.t("旧版 v1 备份：只恢复历史；现有模块记录不会被改动。")
        case 2: return I18n.t("旧版 v2 备份：历史会合并；模块记录会被备份内容替换。")
        case 3: return I18n.t("v3 完整备份：历史与模块记录都会先清空，再按备份恢复。")
        default: return I18n.t("无法识别备份版本")
        }
    }

    function restoreFinalBody() {
        switch (page.pendingRestoreVersion) {
        case 1: return I18n.t("从 v1 备份恢复只会合并历史，现有模块记录保持不变。")
        case 2: return I18n.t("从 v2 备份恢复会合并历史，并替换现有模块记录。")
        case 3: return I18n.t("从 v3 备份恢复会覆盖当前账户的全部历史与模块记录，且不可撤销。")
        default: return I18n.t("从备份恢复会修改当前账户的数据，且不可撤销。")
        }
    }

    function requestRestore() {
        const pw = page.fields.restorePassword.text
        if (pw.length < 8) { message = I18n.t("备份密码至少 8 位"); return }
        if (page.restoreFileLocation === "") { message = I18n.t("请先选择备份文件"); return }
        const path = (typeof systemTools !== "undefined" && systemTools)
                     ? systemTools.resolveRemovablePath(page.restoreFileLocation, false) : ""
        if (path === "") { message = I18n.t("U 盘已拔出或备份文件不存在"); return }
        const version = securityService.backupVersion(path)
        if (version === 0) { message = I18n.t("无法识别备份文件，文件可能已损坏"); return }
        if (version > 3) { message = I18n.t("备份来自更新版本，请先升级终端"); return }
        pendingRestorePath = path
        pendingRestorePassword = pw
        pendingRestoreVersion = version
        message = ""
        restoreConfirm.open()
    }

    function requestRestoreFinalConfirm() {
        restoreConfirm.close()
        restoreFinalConfirm.open()
    }

    function confirmRestore() {
        restoreFinalConfirm.close()
        page.startOperation("restore")
        const ok = securityService.startRestore(pendingRestorePath, pendingRestorePassword)
        pendingRestorePassword = ""
        page.fields.restorePassword.text = ""
        if (!ok) {
            page.message = page.backupErrorText(securityService.lastBackupError)
            page.finishOperation(false, 0, 0, 0, true)
        }
    }

    function onBackupFinished(ok, version, historyCount, recordCount, restore) {
        page.finishOperation(ok, version, historyCount, recordCount, restore)
    }

    function requestPurge() {
        // PIN 输入框在确认弹窗里，弹窗没打开时它还不存在（fields.purgePin 为 null）。
        // 旧实现在这里预校验 text，等于「点清空数据永远没反应」（null.text 抛错）。
        // 空 PIN 的拦截交给 confirmPurge()：那时控件一定已经创建。
        page.message = ""
        purgeConfirm.open()
    }

    function confirmPurge() {
        if (page.purgeBusy) return
        if (page.fields.purgePin.text.length === 0) { message = I18n.t("请输入当前 PIN"); return }
        // 关闭弹窗、置忙，然后交给后台算 PBKDF2。旧实现这里同步阻塞 1–6 s，
        // 弹窗关不掉、界面也没有任何变化。结果经 pinReauthFinished 回来。
        page.purgeBusy = true
        page.message = ""
        purgeConfirm.close()
        sessionManager.verifyPinAsync(page.fields.purgePin.text)
    }

    function onPurgeReauth(ok, error) {
        if (!page.purgeBusy) return
        page.purgeBusy = false
        if (!ok) {
            page.message = String(error) === "RATE_LIMITED"
                         ? I18n.t("尝试次数过多，请稍后再试")
                         : I18n.t("PIN 不正确")
            page.fields.purgePin.text = ""
            purgeConfirm.open()
            return
        }
        const cleared = securityService.purgeOwnData()
        page.message = cleared ? I18n.t("已清空本用户数据")
                               : (securityService.lastMessage || I18n.t("清空失败"))
        page.fields.purgePin.text = ""
        if (cleared) refreshReadings()
    }

    function addReading() {
        const value = Number(page.fields.readingValue.text)
        if (!isFinite(value) || value <= 0 || value > 400) {
            message = I18n.t("数值需在 0–400 之间")
            return
        }
        const model = page.fields.readingDevice.text.trim().length > 0 ? page.fields.readingDevice.text.trim()
                                                           : I18n.t("手动录入")
        if (!securityService.addManualReading(value, readingUnit, model)) {
            message = securityService.lastMessage || I18n.t("保存失败")
            return
        }
        message = I18n.t("已记录 ") + value + " " + readingUnit
        page.fields.readingValue.text = ""
        refreshReadings()
    }

    // ---- 头像选择：复用文件管理器的同一份目录数据，不改文件管理器本身 ----
    function avatarEntries() {
        if (typeof systemTools === "undefined" || !systemTools) return []
        const rows = systemTools.files(page.avatarFolder).filter(function(entry) {
            return entry.directory || /\.(png|jpe?g|webp|bmp)$/i.test(entry.name)
        })
        rows.sort(function(a, b) {
            if (a.directory !== b.directory) return a.directory ? -1 : 1
            return a.name.localeCompare(b.name)
        })
        return rows
    }

    function avatarRelative(entry) {
        return (page.avatarFolder ? page.avatarFolder + "/" : "") + entry.name
    }

    function chooseAvatarEntry(entry) {
        if (entry.directory) {
            page.avatarFolder = page.avatarRelative(entry)
            return
        }
        const code = sessionManager.setOwnAvatar(systemTools.fileDisplayPath(page.avatarRelative(entry)))
        if (code !== "") {
            switch (code) {
            case "INVALID_IMAGE": page.message = I18n.t("图片无法读取"); break
            case "NOT_AUTHORIZED": page.message = I18n.t("没有权限"); break
            default: page.message = I18n.t("保存失败"); break
            }
            return
        }
        page.message = I18n.t("头像已更新")
        avatarPicker.close()
    }

    // ══ 段五：高级 ═══════════════════════════════════════════════
    // 只读调试区：信任库 / 本机身份 / UID 索引密钥 / 槽位。
    // 状态一律走 SettingsRow.value 靠右显示；异常用警示色、损坏用危险色。
    Component {
        id: advancedSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("本机身份")

                SettingsRow {
                    title: I18n.t("本机身份")
                    value: page.identityStateText()
                    valueColor: !page.hasSecurityStatus || page.identityState === "missing"
                                ? Theme.warning
                                : (page.identityState === "corrupt" ? Theme.danger
                                                                   : Theme.foreground)
                }

                SettingsRow {
                    showDivider: true
                    title: I18n.t("身份指纹")
                    value: page.identityFingerprint.length > 0 ? page.identityFingerprint
                                                               : I18n.t("未生成")
                }

                SettingsRow {
                    showDivider: true
                    title: I18n.t("UID 索引密钥")
                    value: !page.hasSecurityStatus ? I18n.t("不可用")
                         : (page.uidKeyReady ? I18n.t("就绪") : I18n.t("未就绪"))
                    valueColor: page.hasSecurityStatus && page.uidKeyReady
                                ? Theme.foreground : Theme.warning
                }
            }
        }
    }

    // 恢复码只显示这一次；必须核对第 2、5 组才能关闭（与首次开机向导一致）。
    Popup {
        id: recoveryDialog
        objectName: "recoveryCodeDialog"
        parent: Overlay.overlay
        // 顶部对齐：作者的软键盘从 y≈256 弹出，居中会把第 2/5 组输入框压住。
        x: (parent ? parent.width - width : 0) / 2
        y: 6
        modal: true; dim: true
        closePolicy: Popup.NoAutoClose
        onClosed: page.keyboardDismissed()
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        padding: Theme.gap
        width: Math.min(640 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle { radius: Theme.shapeLarge; color: Theme.surface; border.color: Theme.outline; border.width: 1 }
        // 打开时才创建内容：未打开时 Overlay 宽度可能是 0，里面那行
        // 「第 2 组 / 第 5 组 / 按钮」的最小宽度放不下，会让 Popup 的
        // implicitHeight 反复算（Binding loop detected）。
        // 软键盘从 y≈256 弹出，内容一高底部按钮就被顶出屏幕（「我已抄写」点不到）。
        // 限高 + 可滚动：多出来的部分自己滚，输入框和按钮始终够得着。
        height: recoveryContent.height + topPadding + bottomPadding
        contentItem: Loader {
            id: recoveryContent
            width: recoveryDialog.availableWidth
            height: Math.min(implicitHeight, Math.max(200, (parent ? parent.height : 600) - Theme.gap * 8))
            active: recoveryDialog.opened
            sourceComponent: Component {
        Flickable {
            id: recoveryScroll
            implicitHeight: recoveryInner.implicitHeight
            contentWidth: width
            contentHeight: recoveryInner.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            flickableDirection: Flickable.VerticalFlick
        ColumnLayout {
            id: recoveryInner
            width: recoveryScroll.width
            spacing: Theme.gap / 2
            CarText { Layout.fillWidth: true; text: I18n.t("恢复码（只显示一次）"); fontPixelSize: Theme.fontGroup; color: Theme.warning }
            Grid {
                columns: 3
                rowSpacing: Theme.gap / 2
                columnSpacing: Theme.gap * 1.6
                Repeater {
                    model: 6
                    Text {
                        required property int index
                        text: page.recoveryGroups.length > index ? page.recoveryGroups[index] : ""
                        color: Theme.foreground
                        font.family: "monospace"
                        font.pointSize: 22 * Theme.scaleFactor
                        font.letterSpacing: 2
                    }
                }
            }
            CarText {
                Layout.fillWidth: true
                text: I18n.t("没有恢复码，忘记 PIN 时数据无法恢复。请离线抄录，并核对第 2、5 组。")
                color: Theme.outline
                fontPixelSize: Theme.fontNote
                wrapMode: Text.WordWrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap
                CarText {
                    Layout.fillWidth: true
                    text: I18n.t("确认前请先抄写或导出")
                    subdued: true
                    fontPixelSize: Theme.fontNote
                    wrapMode: Text.Wrap
                }
                IconButton {
                    objectName: "recoveryAck"
                    onClicked: recoveryAckConfirm.open()
                    label: I18n.t("我已抄写")
                    iconName: "s_check"
                }
            }
            // 恢复码最容易丢，给一条直接落 U 盘的路径（截图/转述都不如原件）。
            RecoveryExport {
                Layout.fillWidth: true
                recoveryCode: page.recoveryCode
                userName: sessionManager.activeDisplayName
            }
                }
            }
            }
        }
    }

    // 「我已抄写」的二次确认：三处恢复码共用同一个组件（5 秒冷静期）。
    RecoveryAckConfirm {
        id: recoveryAckConfirm
        onAccepted: {
            page.recoveryCode = ""
            recoveryDialog.close()
        }
    }

    // 用恢复码重设自己的 PIN：不需要旧 PIN，恢复码验证后只重封装 DB key。
    Dialog {
        id: resetPinDialog
        objectName: "resetPinWithCodeDialog"
        parent: Overlay.overlay
        x: (parent ? parent.width - width : 0) / 2
        y: 0
        modal: true
        closePolicy: Popup.NoAutoClose
        onClosed: page.keyboardDismissed()
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        padding: Theme.gap / 2
        width: Math.min(560 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        height: resetPinColumn.implicitHeight + topPadding + bottomPadding
        background: Rectangle { radius: Theme.shapeLarge; color: Theme.surface; border.color: Theme.warning; border.width: 1 }
        contentItem: ColumnLayout {
            id: resetPinColumn
            spacing: Theme.gap * 0.6
            CarText { Layout.fillWidth: true; text: I18n.t("用恢复码重置 PIN"); fontPixelSize: Theme.fontGroup; color: Theme.warning }
            CarField {
                id: resetCode
                Layout.fillWidth: true
                maximumLength: 29
                placeholderText: I18n.t("恢复码")
                font.family: "monospace"
                onTextChanged: {
                    const filtered = text.toUpperCase()
                    if (filtered !== text) text = filtered
                }
                onKeyboardRequested: page.keyboardRequested()
            }
            CarField {
                id: resetNewPin
                kind: "pin"
                Layout.fillWidth: true
                echoMode: TextInput.Password
                placeholderText: I18n.t("新 PIN")
                onKeyboardRequested: page.keyboardRequested()
            }
            CarField {
                id: resetNewPin2
                kind: "pin"
                Layout.fillWidth: true
                echoMode: TextInput.Password
                placeholderText: I18n.t("再输一次新 PIN")
                onKeyboardRequested: page.keyboardRequested()
            }
            CarText {
                Layout.fillWidth: true
                visible: page.resetPinError.length > 0
                text: page.resetPinError
                color: Theme.danger
                fontPixelSize: Theme.fontNote
                wrapMode: Text.WordWrap
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                IconButton {
                    iconName: "s_close"
                    label: I18n.t("取消")
                    onClicked: resetPinDialog.close()
                }
                IconButton {
                    objectName: "confirmResetPin"
                    onClicked: page.submitRecoveryReset()
                    label: I18n.t("重置 PIN")
                    iconName: "s_check"
                }
                Item { Layout.fillWidth: true }
            }
        }
    }

    // 修改 PIN：点行尾「修改」才出现输入框，不再常驻在页面里。
    Popup {
        id: changePinDialog
        objectName: "changePinDialog"
        parent: Overlay.overlay
        onClosed: {
            page.keyboardDismissed()
            if (oldPin) oldPin.text = ""
            if (newPin) newPin.text = ""
        }
        x: parent ? (parent.width - width) / 2 : 0
                y: page.dialogY(changePinDialog)
        modal: true
        dim: true
        closePolicy: Popup.CloseOnEscape
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        padding: Theme.gap
        width: Math.min(520 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle { radius: Theme.shapeLarge; color: Theme.surface; border.color: Theme.outline; border.width: 1 }

        contentItem: ColumnLayout {
            spacing: Theme.gap * 0.6
            CarText {
                Layout.fillWidth: true
                text: I18n.t("修改 PIN")
                fontPixelSize: Theme.fontGroup
                font.weight: Font.DemiBold
            }
            CarField {
                id: oldPin
                objectName: "oldPinField"
                Layout.fillWidth: true
                kind: "pin"
                echoMode: TextInput.Password
                placeholderText: I18n.t("当前 PIN")
                onKeyboardRequested: page.keyboardRequested()
                Component.onCompleted: page.fields.oldPin = oldPin
                Component.onDestruction: if (page.fields.oldPin === oldPin) page.fields.oldPin = null
            }
            CarField {
                id: newPin
                objectName: "newPinField"
                Layout.fillWidth: true
                kind: "pin"
                echoMode: TextInput.Password
                placeholderText: I18n.t("新 PIN")
                onKeyboardRequested: page.keyboardRequested()
                Component.onCompleted: page.fields.newPin = newPin
                Component.onDestruction: if (page.fields.newPin === newPin) page.fields.newPin = null
            }
            CarText {
                Layout.fillWidth: true
                visible: page.message.length > 0
                text: page.message
                color: page.message === I18n.t("PIN 已更新") ? Theme.foreground : Theme.warning
                fontPixelSize: Theme.fontDesc
                wrapMode: Text.WordWrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Item { Layout.fillWidth: true }
                IconButton {
                    onClicked: changePinDialog.close()
                    label: I18n.t("取消")
                    iconName: "s_close"
                }
                IconButton {
                    onClicked: {
                        page.changePin()
                        if (page.message === I18n.t("PIN 已更新"))
                            changePinDialog.close()
                    }
                    label: I18n.t("保存")
                    iconName: "s_check"
                }
            }
        }
    }

    // ── 数据段的三张参数弹窗 ─────────────────────────────────────
    // 页面上一律不常驻 U 盘列表与密码框：点动作行才展开，关闭即收回。
    // 校验仍在 exportDatabase() / createBackup() / requestRestore() 里，
    // 弹窗只负责收集参数并调用它们。
    Popup {
        id: exportDialog
        objectName: "exportDialog"
        onClosed: page.keyboardDismissed()
        parent: Overlay.overlay
        x: parent ? (parent.width - width) / 2 : 0
                y: page.dialogY(exportDialog)
        modal: true
        dim: true
        closePolicy: Popup.CloseOnEscape
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        padding: Theme.gap
        width: Math.min(560 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle { radius: Theme.shapeLarge; color: Theme.surface; border.color: Theme.outline; border.width: 1 }

        contentItem: ColumnLayout {
            spacing: Theme.gap * 0.6
            CarText {
                Layout.fillWidth: true
                text: I18n.t("导出数据库")
                fontPixelSize: Theme.fontGroup
                font.weight: Font.DemiBold
            }
            // 没插 U 盘：只留一个空盘提示，密码、文件与开始按钮都收起来；
            // 插上盘后 removableDevices 自动刷新，完整表单随即出现。
            ColumnLayout {
                Layout.fillWidth: true
                Layout.topMargin: Theme.gap
                Layout.bottomMargin: Theme.gap
                spacing: Theme.gap / 2
                visible: page.usbDevices.length === 0
                MaterialIcon {
                    Layout.preferredWidth: 40 * Theme.scaleFactor
                    Layout.preferredHeight: Layout.preferredWidth
                    Layout.alignment: Qt.AlignHCenter
                    name: "s_storage"
                    tint: Theme.onSurfaceVariant
                }
                CarText {
                    Layout.fillWidth: true
                    text: I18n.t("没有检测到 U 盘")
                    fontPixelSize: Theme.fontState
                    color: Theme.foreground
                    horizontalAlignment: Text.AlignHCenter
                }
            }
            UsbDevicePicker {
                objectName: "exportDevicePicker"
                Layout.fillWidth: true
                visible: page.usbDevices.length > 0
                devices: page.usbDevices
                storage: (typeof systemTools !== "undefined" && systemTools) ? systemTools : null
                selectedId: page.exportUsbId
                writableOnly: true
                caption: I18n.t("导出到")
                onPicked: function(id) { page.exportUsbId = id }
            }
            CarField {
                id: exportPassword
                objectName: "exportPassword"
                Layout.fillWidth: true
                visible: page.usbDevices.length > 0
                echoMode: TextInput.Password
                placeholderText: I18n.t("导出密码")
                onKeyboardRequested: page.keyboardRequested()
                Component.onCompleted: page.fields.exportPassword = exportPassword
                Component.onDestruction: if (page.fields.exportPassword === exportPassword) page.fields.exportPassword = null
            }
            // 校验失败就地显示，不用回到页面顶部找提示。
            CarText {
                Layout.fillWidth: true
                visible: page.usbDevices.length > 0 && page.message.length > 0
                text: page.message
                color: Theme.warning
                fontPixelSize: Theme.fontDesc
                wrapMode: Text.WordWrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Item { Layout.fillWidth: true }
                IconButton {
                    onClicked: exportDialog.close()
                    label: page.usbDevices.length > 0 ? I18n.t("取消") : I18n.t("关闭")
                    iconName: "s_close"
                }
                IconButton {
                    objectName: "exportStartButton"
                    visible: page.usbDevices.length > 0
                    enabled: page.exportUsbId !== "" && !page.backupBusy
                    onClicked: {
                        page.message = ""
                        page.exportDatabase()
                        if (saveConfirm.visible) exportDialog.close()
                    }
                    label: I18n.t("开始导出")
                    iconName: "s_check"
                }
            }
        }
    }

    Popup {
        id: backupDialog
        objectName: "backupDialog"
        onClosed: page.keyboardDismissed()
        parent: Overlay.overlay
        x: parent ? (parent.width - width) / 2 : 0
                y: page.dialogY(backupDialog)
        modal: true
        dim: true
        closePolicy: Popup.CloseOnEscape
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        padding: Theme.gap
        width: Math.min(560 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle { radius: Theme.shapeLarge; color: Theme.surface; border.color: Theme.outline; border.width: 1 }

        contentItem: ColumnLayout {
            spacing: Theme.gap * 0.6
            CarText {
                Layout.fillWidth: true
                text: I18n.t("备份当前用户")
                fontPixelSize: Theme.fontGroup
                font.weight: Font.DemiBold
            }
            // 没插 U 盘：只留一个空盘提示，密码、文件与开始按钮都收起来；
            // 插上盘后 removableDevices 自动刷新，完整表单随即出现。
            ColumnLayout {
                Layout.fillWidth: true
                Layout.topMargin: Theme.gap
                Layout.bottomMargin: Theme.gap
                spacing: Theme.gap / 2
                visible: page.usbDevices.length === 0
                MaterialIcon {
                    Layout.preferredWidth: 40 * Theme.scaleFactor
                    Layout.preferredHeight: Layout.preferredWidth
                    Layout.alignment: Qt.AlignHCenter
                    name: "s_storage"
                    tint: Theme.onSurfaceVariant
                }
                CarText {
                    Layout.fillWidth: true
                    text: I18n.t("没有检测到 U 盘")
                    fontPixelSize: Theme.fontState
                    color: Theme.foreground
                    horizontalAlignment: Text.AlignHCenter
                }
            }
            UsbDevicePicker {
                objectName: "backupDevicePicker"
                Layout.fillWidth: true
                visible: page.usbDevices.length > 0
                devices: page.usbDevices
                storage: (typeof systemTools !== "undefined" && systemTools) ? systemTools : null
                selectedId: page.backupUsbId
                writableOnly: true
                caption: I18n.t("备份到")
                onPicked: function(id) { page.backupUsbId = id }
            }
            CarField {
                id: backupPassword
                objectName: "backupPassword"
                Layout.fillWidth: true
                visible: page.usbDevices.length > 0
                echoMode: TextInput.Password
                placeholderText: I18n.t("备份密码")
                onKeyboardRequested: page.keyboardRequested()
                Component.onCompleted: page.fields.backupPassword = backupPassword
                Component.onDestruction: if (page.fields.backupPassword === backupPassword) page.fields.backupPassword = null
            }
            CarText {
                Layout.fillWidth: true
                visible: page.usbDevices.length > 0 && page.message.length > 0
                text: page.message
                color: Theme.warning
                fontPixelSize: Theme.fontDesc
                wrapMode: Text.WordWrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Item { Layout.fillWidth: true }
                IconButton {
                    onClicked: backupDialog.close()
                    label: page.usbDevices.length > 0 ? I18n.t("取消") : I18n.t("关闭")
                    iconName: "s_close"
                }
                IconButton {
                    objectName: "backupStartButton"
                    visible: page.usbDevices.length > 0
                    enabled: page.backupUsbId !== "" && !page.backupBusy
                    onClicked: {
                        page.message = ""
                        page.createBackup()
                        if (saveConfirm.visible) backupDialog.close()
                    }
                    label: I18n.t("开始备份")
                    iconName: "s_check"
                }
            }
        }
    }

    Popup {
        id: restoreDialog
        objectName: "restoreDialog"
        onClosed: page.keyboardDismissed()
        parent: Overlay.overlay
        x: parent ? (parent.width - width) / 2 : 0
                y: page.dialogY(restoreDialog)
        modal: true
        dim: true
        closePolicy: Popup.CloseOnEscape
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        padding: Theme.gap
        width: Math.min(600 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle { radius: Theme.shapeLarge; color: Theme.surface; border.color: Theme.outline; border.width: 1 }

        contentItem: ColumnLayout {
            spacing: Theme.gap * 0.6
            CarText {
                Layout.fillWidth: true
                text: I18n.t("从备份恢复")
                fontPixelSize: Theme.fontGroup
                font.weight: Font.DemiBold
            }
            // 没插 U 盘：只留一个空盘提示，密码、文件与开始按钮都收起来；
            // 插上盘后 removableDevices 自动刷新，完整表单随即出现。
            ColumnLayout {
                Layout.fillWidth: true
                Layout.topMargin: Theme.gap
                Layout.bottomMargin: Theme.gap
                spacing: Theme.gap / 2
                visible: page.usbDevices.length === 0
                MaterialIcon {
                    Layout.preferredWidth: 40 * Theme.scaleFactor
                    Layout.preferredHeight: Layout.preferredWidth
                    Layout.alignment: Qt.AlignHCenter
                    name: "s_storage"
                    tint: Theme.onSurfaceVariant
                }
                CarText {
                    Layout.fillWidth: true
                    text: I18n.t("没有检测到 U 盘")
                    fontPixelSize: Theme.fontState
                    color: Theme.foreground
                    horizontalAlignment: Text.AlignHCenter
                }
            }
            UsbDevicePicker {
                objectName: "restoreDevicePicker"
                Layout.fillWidth: true
                visible: page.usbDevices.length > 0
                devices: page.usbDevices
                storage: (typeof systemTools !== "undefined" && systemTools) ? systemTools : null
                selectedId: page.restoreUsbId
                writableOnly: false
                caption: I18n.t("从")
                onPicked: function(id) {
                    page.restoreUsbId = id
                    page.restoreFileLocation = ""
                    page.restoreFiles = (typeof systemTools !== "undefined" && systemTools)
                                        ? systemTools.removableBackups(id) : []
                }
            }
            // 备份文件可能不止一个：列表限高，多了自己滚。
            Flickable {
                id: restoreFileScroll
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(restoreFileColumn.implicitHeight,
                                                168 * Theme.scaleFactor)
                visible: page.usbDevices.length > 0 && page.restoreUsbId !== ""
                         && page.restoreFiles.length > 0
                clip: true
                contentWidth: width
                contentHeight: restoreFileColumn.implicitHeight
                boundsBehavior: Flickable.StopAtBounds
                flickableDirection: Flickable.VerticalFlick

                Column {
                    id: restoreFileColumn
                    width: restoreFileScroll.width
                    spacing: 2 * Theme.scaleFactor

                    Repeater {
                        model: page.restoreFiles
                        delegate: Item {
                            id: backupRow
                            required property var modelData
                            width: restoreFileColumn.width
                            height: 48 * Theme.scaleFactor

                            Rectangle {
                                anchors.fill: parent
                                anchors.margins: 2
                                radius: Theme.shapeMedium
                                color: page.restoreFileLocation === backupRow.modelData.location
                                       ? Theme.surfaceContainerHigh : "transparent"
                                border.width: 1
                                border.color: page.restoreFileLocation === backupRow.modelData.location
                                              ? Theme.accent : Theme.outlineVariant
                            }
                            CarText {
                                anchors.left: parent.left
                                anchors.leftMargin: Theme.gap
                                anchors.right: parent.right
                                anchors.rightMargin: Theme.gap
                                anchors.verticalCenter: parent.verticalCenter
                                text: page.backupLabel(backupRow.modelData.modifiedMs)
                                fontPixelSize: Theme.fontState
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                            MouseArea {
                                anchors.fill: parent
                                onClicked: page.restoreFileLocation = backupRow.modelData.location
                            }
                        }
                    }
                }
            }
            CarText {
                Layout.fillWidth: true
                visible: page.usbDevices.length > 0 && page.restoreUsbId !== ""
                         && page.restoreFiles.length === 0
                text: I18n.t("这个 U 盘上没有备份文件")
                color: Theme.onSurfaceVariant
                fontPixelSize: Theme.fontDesc
                wrapMode: Text.Wrap
            }
            CarField {
                id: restorePassword
                objectName: "restorePassword"
                Layout.fillWidth: true
                visible: page.usbDevices.length > 0
                echoMode: TextInput.Password
                placeholderText: I18n.t("备份密码")
                onKeyboardRequested: page.keyboardRequested()
                Component.onCompleted: page.fields.restorePassword = restorePassword
                Component.onDestruction: if (page.fields.restorePassword === restorePassword) page.fields.restorePassword = null
            }
            CarText {
                Layout.fillWidth: true
                visible: page.usbDevices.length > 0 && page.message.length > 0
                text: page.message
                color: Theme.warning
                fontPixelSize: Theme.fontDesc
                wrapMode: Text.WordWrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Item { Layout.fillWidth: true }
                IconButton {
                    onClicked: restoreDialog.close()
                    label: page.usbDevices.length > 0 ? I18n.t("取消") : I18n.t("关闭")
                    iconName: "s_close"
                }
                IconButton {
                    objectName: "restoreStartButton"
                    visible: page.usbDevices.length > 0
                    enabled: page.restoreFileLocation !== "" && !page.backupBusy
                    onClicked: {
                        page.message = ""
                        page.requestRestore()
                        if (restoreConfirm.visible) restoreDialog.close()
                    }
                    label: I18n.t("开始恢复")
                    iconName: "s_check"
                }
            }
        }
    }

    Popup {
        id: saveConfirm
        objectName: "saveConfirmDialog"
        parent: Overlay.overlay
        x: parent ? (parent.width - width) / 2 : 0
        y: parent ? (parent.height - height) / 2 : 0
        modal: true
        dim: true
        closePolicy: Popup.NoAutoClose
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        padding: Theme.gap
        width: Math.min(460 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle { radius: Theme.shapeLarge; color: Theme.surface; border.color: Theme.outline; border.width: 1 }
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            CarText { Layout.fillWidth: true; text: page.saveConfirmTitle(); fontPixelSize: Theme.fontGroup; font.weight: Font.DemiBold }
            CarText {
                Layout.fillWidth: true
                text: page.saveConfirmBody()
                color: Theme.warning
                fontPixelSize: Theme.fontGroup
                wrapMode: Text.WordWrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                IconButton {
                    objectName: "saveConfirmCancel"
                    Layout.fillWidth: true
                    onClicked: {
                        page.pendingSavePassword = ""
                        page.pendingSaveKind = ""
                        saveConfirm.close()
                    }
                    label: I18n.t("取消")
                    iconName: "s_close"
                }
                IconButton {
                    objectName: "saveConfirmButton"
                    Layout.fillWidth: true
                    onClicked: page.confirmSave()
                    label: I18n.t("确认")
                    iconName: "s_check"
                }
            }
        }
    }

    Popup {
        id: restoreConfirm
        objectName: "restoreConfirmDialog"
        parent: Overlay.overlay
        // 键盘可见时上移，避免弹窗里的输入框被挡。
        x: parent ? (parent.width - width) / 2 : 0
                y: page.dialogY(restoreConfirm)
        modal: true; dim: true
        closePolicy: Popup.NoAutoClose
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        padding: Theme.gap
        width: Math.min(460 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle { radius: Theme.shapeLarge; color: Theme.surface; border.color: Theme.outline; border.width: 1 }
        contentItem: Loader {
            active: restoreConfirm.opened
            sourceComponent: Component {
                ColumnLayout {
            spacing: Theme.gap / 2
            CarText { Layout.fillWidth: true; text: I18n.t("确认从备份恢复？"); fontPixelSize: Theme.fontGroup; font.weight: Font.DemiBold }
            CarText {
                Layout.fillWidth: true
                text: page.restoreVersionText(page.pendingRestoreVersion)
                color: Theme.warning
                fontPixelSize: Theme.fontGroup
                wrapMode: Text.WordWrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                IconButton {
                    objectName: "restoreCancel"
                    Layout.fillWidth: true
                    onClicked: { page.pendingRestorePassword = ""; restoreConfirm.close() }
                    label: I18n.t("取消")
                    iconName: "s_close"
                }
                IconButton {
                    objectName: "restoreConfirm"
                    Layout.fillWidth: true
                    onClicked: page.requestRestoreFinalConfirm()
                    label: I18n.t("下一步")
                    iconName: "s_check"
                }
            }
                }
            }
        }
    }

    Popup {
        id: restoreFinalConfirm
        objectName: "restoreFinalConfirmDialog"
        parent: Overlay.overlay
        x: parent ? (parent.width - width) / 2 : 0
        y: parent ? (parent.height - height) / 2 : 0
        modal: true
        dim: true
        closePolicy: Popup.NoAutoClose
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        padding: Theme.gap
        width: Math.min(460 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle { radius: Theme.shapeLarge; color: Theme.surface; border.color: Theme.outline; border.width: 1 }
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            CarText { Layout.fillWidth: true; text: I18n.t("确认覆盖当前账户？"); fontPixelSize: Theme.fontGroup; font.weight: Font.DemiBold }
            CarText {
                Layout.fillWidth: true
                text: page.restoreFinalBody()
                color: Theme.danger
                fontPixelSize: Theme.fontGroup
                wrapMode: Text.WordWrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Item { Layout.fillWidth: true }
                IconButton {
                    objectName: "restoreFinalCancel"
                    onClicked: {
                        page.pendingRestorePassword = ""
                        restoreFinalConfirm.close()
                    }
                    label: I18n.t("取消")
                    iconName: "s_close"
                }
                IconButton {
                    objectName: "restoreFinalConfirm"
                    onClicked: page.confirmRestore()
                    label: I18n.t("确认恢复")
                    iconName: "s_check"
                }
                Item { Layout.fillWidth: true }
            }
        }
    }

    // 保存/导出/备份/恢复后台任务：模态进度，取消只会回滚，不会留下半份数据。
    Popup {
        id: backupProgressDialog
        objectName: "backupProgressDialog"
        parent: Overlay.overlay
        x: parent ? (parent.width - width) / 2 : 0
        y: parent ? (parent.height - height) / 2 : 0
        modal: true
        dim: true
        closePolicy: Popup.NoAutoClose
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        padding: Theme.gap
        width: Math.min(460 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle { radius: Theme.shapeLarge; color: Theme.surface; border.color: Theme.outline; border.width: 1 }
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            CarText {
                Layout.fillWidth: true
                text: page.operationKind === "restore"
                      ? I18n.t("正在恢复备份")
                      : (page.operationKind === "export" ? I18n.t("正在导出数据库") : I18n.t("正在备份"))
                fontPixelSize: Theme.fontGroup; font.weight: Font.DemiBold
                color: Theme.foreground
            }
            ProgressBar {
                Layout.fillWidth: true
                from: 0
                to: 100
                value: Math.max(0, page.hasSecurityService ? securityService.backupProgress : 0)
                indeterminate: page.hasSecurityService && securityService.backupProgress < 0
            }
            CarText {
                Layout.fillWidth: true
                text: page.hasSecurityService
                      ? page.backupStageText(securityService.backupStage)
                      : I18n.t("正在处理")
                subdued: true
                fontPixelSize: Theme.fontNote
                wrapMode: Text.Wrap
            }
            IconButton {
                objectName: "backupCancelButton"
                Layout.fillWidth: true
                Layout.preferredHeight: Theme.hit
                enabled: page.hasSecurityService && securityService.backupBusy
                onClicked: securityService.cancelBackup()
                label: I18n.t("取消")
                iconName: "s_close"
            }
        }
    }

    Popup {
        id: operationResultDialog
        objectName: "operationResultDialog"
        parent: Overlay.overlay
        x: parent ? (parent.width - width) / 2 : 0
        y: parent ? (parent.height - height) / 2 : 0
        modal: true
        dim: true
        closePolicy: Popup.NoAutoClose
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        padding: Theme.gap
        width: Math.min(460 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: page.resultIsError ? Theme.danger : Theme.outlineVariant
            border.width: 1
        }
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            CarText {
                Layout.fillWidth: true
                text: page.resultTitleText
                fontPixelSize: Theme.fontGroup; font.weight: Font.DemiBold
                color: page.resultIsError ? Theme.danger : Theme.accent
            }
            CarText {
                Layout.fillWidth: true
                text: page.resultBodyText
                color: Theme.foreground
                fontPixelSize: Theme.fontGroup
                wrapMode: Text.WordWrap
            }
            IconButton {
                objectName: "operationResultOk"
                Layout.fillWidth: true
                Layout.preferredHeight: Theme.hit
                onClicked: operationResultDialog.close()
                label: I18n.t("知道了")
                iconName: "s_close"
            }
        }
        onClosed: {
            page.resultTitleText = ""
            page.resultBodyText = ""
        }
    }

    Timer {
        id: operationMinTimer
        interval: 2000
        repeat: false
        onTriggered: page.finalizeOperation()
    }

    // 删除账户的二次确认：PIN 已经验过，这里是最后一道门。
    Popup {
        id: deleteConfirm
        objectName: "deleteAccountConfirm"
        parent: Overlay.overlay
        // 键盘可见时上移，避免弹窗里的输入框被挡。
        x: parent ? (parent.width - width) / 2 : 0
                y: page.dialogY(deleteConfirm)
        modal: true
        dim: true
        closePolicy: Popup.NoAutoClose
        Overlay.modal: Rectangle {
            color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55)
        }
        padding: Theme.gap
        width: Math.min(460 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: Theme.outline
            border.width: 1
        }
        contentItem: Loader {
            active: deleteConfirm.opened
            sourceComponent: Component {
                ColumnLayout {
                    spacing: Theme.gap / 2
                    CarText {
                        Layout.fillWidth: true
                        text: I18n.t("确认删除账户？")
                        fontPixelSize: Theme.fontGroup; font.weight: Font.DemiBold
                        color: Theme.foreground
                    }
                    CarText {
                        Layout.fillWidth: true
                        text: page.pendingDeleteName
                        fontPixelSize: Theme.fontStrong
                        color: Theme.foreground
                        wrapMode: Text.WordWrap
                    }
                    CarText {
                        Layout.fillWidth: true
                        text: I18n.t("账户及其绑定数据会被永久删除，无法恢复。")
                        color: Theme.warning
                        fontPixelSize: Theme.fontGroup
                        wrapMode: Text.WordWrap
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.gap / 2
                        Item { Layout.fillWidth: true }
                        IconButton {
                            objectName: "deleteConfirmCancel"
                            onClicked: deleteConfirm.close()
                            label: I18n.t("取消")
                            iconName: "s_close"
                        }
                        IconButton {
                            objectName: "deleteConfirmAccept"
                            onClicked: page.executeDelete()
                            label: I18n.t("永久删除")
                            iconName: "s_trash"
                        }
                        Item { Layout.fillWidth: true }
                    }
                }
            }
        }
    }

    Popup {
        id: purgeConfirm
        objectName: "purgeConfirmDialog"
        parent: Overlay.overlay
        // 键盘可见时上移，避免弹窗里的输入框被挡。
        x: parent ? (parent.width - width) / 2 : 0
                y: page.dialogY(purgeConfirm)
        modal: true; dim: true
        closePolicy: Popup.NoAutoClose
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        padding: Theme.gap
        width: Math.min(460 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle { radius: Theme.shapeLarge; color: Theme.surface; border.color: Theme.outline; border.width: 1 }
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            CarText {
                Layout.fillWidth: true
                text: I18n.t("确认清空本用户数据？")
                fontPixelSize: Theme.fontGroup; font.weight: Font.DemiBold
                color: Theme.foreground
            }
            CarText {
                Layout.fillWidth: true
                text: I18n.t("全部历史、读数与模块记录会被删除，账户和密钥保留，操作不可撤销。")
                color: Theme.warning
                fontPixelSize: Theme.fontGroup
                wrapMode: Text.WordWrap
            }
            CarField {
                id: purgePin
                objectName: "purgePin"
                Layout.fillWidth: true
                kind: "pin"
                echoMode: TextInput.Password
                placeholderText: I18n.t("当前 PIN")
                onKeyboardRequested: page.keyboardRequested()
                Component.onCompleted: page.fields.purgePin = purgePin
                Component.onDestruction: if (page.fields.purgePin === purgePin) page.fields.purgePin = null
            }
            CarText {
                Layout.fillWidth: true
                visible: page.message.length > 0
                text: page.message
                color: Theme.danger
                fontPixelSize: Theme.fontGroup
                wrapMode: Text.WordWrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Item { Layout.fillWidth: true }
                IconButton {
                    objectName: "purgeCancel"
                    onClicked: purgeConfirm.close()
                    label: I18n.t("取消")
                    iconName: "s_close"
                }
                IconButton {
                    objectName: "purgeConfirm"
                    enabled: purgePin.text.length > 0 && !page.backupBusy && !page.purgeBusy
                    onClicked: page.confirmPurge()
                    label: page.purgeBusy ? I18n.t("验证中…") : I18n.t("确认清空")
                    iconName: "s_trash"
                }
                Item { Layout.fillWidth: true }
            }
        }
        onOpened: {
            purgePin.text = ""
            page.message = ""
        }
    }

    Popup {
        id: avatarPicker
        objectName: "avatarPicker"
        parent: Overlay.overlay
        // 键盘可见时上移，避免弹窗里的输入框被挡。
        x: parent ? (parent.width - width) / 2 : 0
                y: page.dialogY(avatarPicker)
        modal: true
        dim: true
        closePolicy: Popup.CloseOnEscape
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        padding: Theme.gap
        width: Math.min(680 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        height: Math.min(540 * Theme.scaleFactor, (parent ? parent.height : 600) - Theme.gap * 4)
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: Theme.outline
            border.width: 1
        }
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2

            RowLayout {
                Layout.fillWidth: true
                CarText {
                    Layout.fillWidth: true
                    text: I18n.t("选择头像")
                    fontPixelSize: Theme.fontGroup; font.weight: Font.DemiBold
                    color: Theme.foreground
                }
                IconButton {
                    iconName: "s_close"
                    label: I18n.t("关闭")
                    onClicked: avatarPicker.close()
                }
            }

            CarText {
                Layout.fillWidth: true
                text: (typeof systemTools !== "undefined" && systemTools)
                      ? systemTools.filesRoot + (page.avatarFolder ? "/" + page.avatarFolder : "")
                      : ""
                color: Theme.outline
                fontPixelSize: Theme.fontNote
                elide: Text.ElideMiddle
                maximumLineCount: 1
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                // 目录导航：文件夹回主目录、左箭头回上一级，图标已足够表意。
                IconButton {
                    iconName: "s_folder"
                    label: I18n.t("主目录")
                    onClicked: page.avatarFolder = ""
                }
                IconButton {
                    iconName: "s_chevron_left"
                    label: I18n.t("上一级")
                    enabled: page.avatarFolder !== ""
                    onClicked: {
                        const cut = page.avatarFolder.lastIndexOf("/")
                        page.avatarFolder = cut > 0 ? page.avatarFolder.substring(0, cut) : ""
                    }
                }
                Item { Layout.fillWidth: true }
            }

            GridView {
                id: avatarGrid
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                cellWidth: 116 * Theme.scaleFactor
                cellHeight: 124 * Theme.scaleFactor
                model: page.avatarEntries()

                delegate: Item {
                    id: avatarCell
                    required property var modelData
                    width: avatarGrid.cellWidth
                    height: avatarGrid.cellHeight

                    Rectangle {
                        anchors.fill: parent
                        anchors.margins: 4 * Theme.scaleFactor
                        radius: Theme.shapeMedium
                        color: avatarCellMouse.containsMouse ? Theme.surfaceContainerHigh : "transparent"
                    }

                    Column {
                        anchors.fill: parent
                        anchors.margins: 8 * Theme.scaleFactor
                        spacing: 4 * Theme.scaleFactor

                        FileThumbnail {
                            width: 72 * Theme.scaleFactor
                            height: 72 * Theme.scaleFactor
                            anchors.horizontalCenter: parent.horizontalCenter
                            entry: avatarCell.modelData
                            relative: page.avatarRelative(avatarCell.modelData)
                            fallback: avatarCell.modelData.directory ? "folder" : "image"
                        }
                        CarText {
                            width: parent.width
                            text: avatarCell.modelData.name
                            color: Theme.foreground
                            fontPixelSize: Theme.fontNote
                            horizontalAlignment: Text.AlignHCenter
                            elide: Text.ElideMiddle
                            maximumLineCount: 1
                        }
                    }

                    MouseArea {
                        id: avatarCellMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: page.chooseAvatarEntry(avatarCell.modelData)
                    }
                }
            }

            CarText {
                Layout.fillWidth: true
                visible: avatarGrid.count === 0
                text: I18n.t("没有图片")
                color: Theme.outline
                fontPixelSize: Theme.fontGroup
                horizontalAlignment: Text.AlignHCenter
            }

            RowLayout {
                Layout.fillWidth: true
                CarText {
                    Layout.fillWidth: true
                    text: page.message
                    color: Theme.warning
                    fontPixelSize: Theme.fontNote
                    elide: Text.ElideRight
                }
                IconButton {
                    onClicked: avatarPicker.close()
                    label: I18n.t("取消")
                    iconName: "s_close"
                }
            }
        }
    }
    // ---- 本人删号：PIN + 红色警示 + 5 秒冷静期 ----
    Popup {
        id: selfDeleteDialog
        objectName: "deleteOwnAccountDialog"
        parent: Overlay.overlay
        // 键盘可见时上移，避免弹窗里的输入框被挡。
        x: parent ? (parent.width - width) / 2 : 0
                y: page.dialogY(selfDeleteDialog)
        modal: true
        dim: true
        closePolicy: Popup.NoAutoClose
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        padding: Theme.gap
        width: Math.min(560 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        property int cooldown: 5

        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: Theme.danger
            border.width: 2
        }

        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            CarText {
                Layout.fillWidth: true
                text: I18n.t("永久删除我的账户？")
                fontPixelSize: Theme.fontGroup; font.weight: Font.DemiBold
                color: Theme.danger
                wrapMode: Text.WordWrap
            }
            CarText {
                Layout.fillWidth: true
                text: I18n.t("此操作会永久删除：")
                color: Theme.foreground
                fontPixelSize: Theme.fontGroup
            }
            CarText {
                Layout.fillWidth: true
                text: "• " + I18n.t("加密数据库与全部读数") + "\n"
                      + "• " + I18n.t("头像与个人设置") + "\n"
                      + "• " + I18n.t("已绑定卡片与权限") + "\n"
                      + "• " + I18n.t("恢复码与登录锁定记录")
                color: Theme.danger
                fontPixelSize: Theme.fontGroup
                wrapMode: Text.WordWrap
            }
            CarText {
                Layout.fillWidth: true
                text: I18n.t("已导出的备份和 USB 备份不会被删除。")
                color: Theme.warning
                fontPixelSize: Theme.fontNote
                wrapMode: Text.WordWrap
            }
            CarText {
                Layout.fillWidth: true
                text: I18n.t("账户删除后无法恢复。")
                color: Theme.danger
                fontPixelSize: Theme.fontGroup
                wrapMode: Text.WordWrap
            }
            CarText {
                Layout.fillWidth: true
                visible: page.lastAdmin
                text: I18n.t("这是终端上的最后一名管理员。删除完成后会直接进入首次开机向导，请在那里创建新的管理员。")
                color: Theme.warning
                fontPixelSize: Theme.fontNote
                wrapMode: Text.WordWrap
            }
            CarField {
                onKeyboardRequested: page.keyboardRequested()
                id: selfDeletePin
                kind: "pin"
                objectName: "deleteOwnPin"
                Layout.fillWidth: true
                echoMode: TextInput.Password
                placeholderText: I18n.t("当前 PIN")
                plainHint: true
                onAccepted: if (selfDeleteConfirm.enabled) page.confirmOwnDelete()
            }
            CarText {
                id: selfDeleteError
                Layout.fillWidth: true
                color: Theme.danger
                fontPixelSize: Theme.fontGroup
                wrapMode: Text.WordWrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                CarText {
                    Layout.fillWidth: true
                    text: selfDeleteDialog.cooldown > 0
                          ? I18n.t("冷静期") + " " + selfDeleteDialog.cooldown + " " + I18n.t("秒")
                          : I18n.t("确认后立即删除")
                    color: selfDeleteDialog.cooldown > 0 ? Theme.warning : Theme.danger
                    fontPixelSize: Theme.fontNote
                }
                IconButton {
                    onClicked: selfDeleteDialog.close()
                    label: I18n.t("取消")
                    iconName: "s_close"
                }
                IconButton {
                    id: selfDeleteConfirm
                    objectName: "deleteOwnConfirm"
                    enabled: selfDeleteDialog.cooldown <= 0 && selfDeletePin.text.length > 0
                    onClicked: page.confirmOwnDelete()
                    label: I18n.t("永久删除")
                    iconName: "s_trash"
                }
            }
        }

        Timer {
            interval: 1000
            repeat: true
            running: selfDeleteDialog.opened && selfDeleteDialog.cooldown > 0
            onTriggered: selfDeleteDialog.cooldown--
        }
        onOpened: {
            selfDeleteDialog.cooldown = 5
            selfDeletePin.text = ""
            selfDeleteError.text = ""
        }
        // 上一级弹窗被关掉时，二次确认不能留在屏幕上。
        onClosed: deleteConfirm.close()
    }

    // ---- 管理员账户管理：二级页，只列启用账户，不含自己 ----
    Popup {
        id: accountManager
        objectName: "accountManagerDialog"
        parent: Overlay.overlay
        // 键盘可见时上移，避免弹窗里的输入框被挡。
        x: parent ? (parent.width - width) / 2 : 0
                y: page.dialogY(accountManager)
        modal: true
        dim: true
        closePolicy: Popup.CloseOnEscape
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        padding: Theme.gap
        width: Math.min(680 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        height: Math.min(560 * Theme.scaleFactor, (parent ? parent.height : 600) - Theme.gap * 4)

        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: Theme.outline
            border.width: 1
        }

        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            RowLayout {
                Layout.fillWidth: true
                CarText {
                    Layout.fillWidth: true
                    text: I18n.t("账户管理")
                    fontPixelSize: Theme.fontGroup; font.weight: Font.DemiBold
                    color: Theme.foreground
                }
                IconButton {
                    iconName: "s_close"
                    label: I18n.t("关闭")
                    onClicked: accountManager.close()
                }
            }
            CarText {
                Layout.fillWidth: true
                text: I18n.t("选择要删除的账户；不能删除自己。")
                color: Theme.outline
                fontPixelSize: Theme.fontNote
                wrapMode: Text.WordWrap
            }

            Flickable {
                id: accountListFlick
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                contentWidth: width
                contentHeight: accountList.implicitHeight
                boundsBehavior: Flickable.StopAtBounds
                flickableDirection: Flickable.VerticalFlick

                Column {
                    id: accountList
                    width: accountListFlick.width
                    spacing: 2 * Theme.scaleFactor
                    Repeater {
                        // 弹层关闭后把模型清空：否则删除账户时（用户列表变化）
                        // 关闭中的 Repeater 也会重建，触发页面布局卡死。
                        model: accountManager.opened ? page.users.filter(function(user) {
                            return user.userId !== sessionManager.activeUserId
                        }) : []
                        delegate: Rectangle {
                            id: accountRow
                            required property var modelData
                            width: accountList.width
                            height: Math.max(Theme.hit, 56 * Theme.scaleFactor)
                            radius: Theme.shapeFull
                            color: "transparent"

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: Theme.gap
                                anchors.rightMargin: Theme.gap
                                spacing: Theme.gap / 2
                                CarText {
                                    Layout.fillWidth: true
                                    text: modelData.displayName + (modelData.admin ? I18n.t("（管理员）") : "")
                                    color: Theme.foreground
                                    fontPixelSize: Theme.body
                                    elide: Text.ElideRight
                                    maximumLineCount: 1
                                }
                                IconButton {
                                    onClicked: page.openAdminDelete(accountRow.modelData)
                                    label: I18n.t("删除账户")
                                    iconName: "s_trash"
                                }
                            }
                        }
                    }
                }
            }

            CarText {
                Layout.fillWidth: true
                visible: accountManager.opened && page.users.filter(function(user) {
                    return user.userId !== sessionManager.activeUserId
                }).length === 0
                text: I18n.t("没有其他账户")
                color: Theme.outline
                fontPixelSize: Theme.fontGroup
                horizontalAlignment: Text.AlignHCenter
            }

            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                IconButton {
                    onClicked: accountManager.close()
                    label: I18n.t("关闭")
                    iconName: "s_close"
                }
            }
        }
    }

    // ---- 管理员删他人：PIN + 目标显示名 + 5 秒冷静期 ----
    Popup {
        id: adminDeleteDialog
        objectName: "adminDeleteUserDialog"
        parent: Overlay.overlay
        // 键盘可见时上移，避免弹窗里的输入框被挡。
        x: parent ? (parent.width - width) / 2 : 0
                y: page.dialogY(adminDeleteDialog)
        modal: true
        dim: true
        closePolicy: Popup.NoAutoClose
        Overlay.modal: Rectangle { color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.55) }
        padding: Theme.gap
        width: Math.min(580 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        property int cooldown: 5

        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surface
            border.color: Theme.danger
            border.width: 2
        }

        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            CarText {
                Layout.fillWidth: true
                text: I18n.t("管理员删除账户")
                fontPixelSize: Theme.fontGroup; font.weight: Font.DemiBold
                color: Theme.danger
            }
            CarText {
                Layout.fillWidth: true
                text: I18n.t("目标账户：") + page.adminTargetDisplayName
                color: Theme.danger
                fontPixelSize: Theme.fontStrong
                wrapMode: Text.WordWrap
            }
            CarText {
                Layout.fillWidth: true
                text: I18n.t("此操作会永久删除：") + " "
                      + I18n.t("加密数据库与全部读数") + " / " + I18n.t("头像与个人设置") + " / "
                      + I18n.t("已绑定卡片与权限") + " / " + I18n.t("恢复码与登录锁定记录")
                color: Theme.foreground
                fontPixelSize: Theme.fontGroup
                wrapMode: Text.WordWrap
            }
            CarText {
                Layout.fillWidth: true
                text: I18n.t("已导出的备份和 USB 备份不会被删除。")
                color: Theme.warning
                fontPixelSize: Theme.fontNote
                wrapMode: Text.WordWrap
            }
            CarField {
                onKeyboardRequested: page.keyboardRequested()
                id: adminPin
                kind: "pin"
                objectName: "deleteUserAdminPin"
                Layout.fillWidth: true
                echoMode: TextInput.Password
                placeholderText: I18n.t("管理员 PIN")
                plainHint: true
            }
            CarField {
                onKeyboardRequested: page.keyboardRequested()
                id: adminConfirmName
                objectName: "deleteUserConfirmName"
                autoWidth: true
                placeholderText: I18n.t("目标显示名")
                plainHint: true
                onAccepted: if (adminDeleteConfirm.enabled) page.confirmAdminDelete()
            }
            CarText {
                id: adminDeleteError
                Layout.fillWidth: true
                color: Theme.danger
                fontPixelSize: Theme.fontGroup
                wrapMode: Text.WordWrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                CarText {
                    Layout.fillWidth: true
                    text: adminDeleteDialog.cooldown > 0
                          ? I18n.t("冷静期") + " " + adminDeleteDialog.cooldown + " " + I18n.t("秒")
                          : I18n.t("确认后立即删除")
                    color: adminDeleteDialog.cooldown > 0 ? Theme.warning : Theme.danger
                    fontPixelSize: Theme.fontNote
                }
                IconButton {
                    onClicked: adminDeleteDialog.close()
                    label: I18n.t("取消")
                    iconName: "s_close"
                }
                IconButton {
                    id: adminDeleteConfirm
                    objectName: "adminDeleteConfirm"
                    enabled: adminDeleteDialog.cooldown <= 0 && adminPin.text.length > 0
                             && adminConfirmName.text.length > 0
                    onClicked: page.confirmAdminDelete()
                    label: I18n.t("永久删除")
                    iconName: "s_trash"
                }
            }
        }

        Timer {
            interval: 1000
            repeat: true
            running: adminDeleteDialog.opened && adminDeleteDialog.cooldown > 0
            onTriggered: adminDeleteDialog.cooldown--
        }
        onOpened: {
            adminDeleteDialog.cooldown = 5
            adminPin.text = ""
            adminConfirmName.text = ""
            adminDeleteError.text = ""
        }
        onClosed: deleteConfirm.close()
    }


    // ---- 更改名字（Windows / Android 的账户名编辑）----
    Popup {
        id: renameDialog
        objectName: "renameOwnAccountDialog"
        parent: Overlay.overlay
        // 顶部对齐而不是居中：软键盘从底部弹起时不会盖住输入框与保存按钮。
        x: parent ? (parent.width - width) / 2 : 0
        y: Theme.margin
        modal: true
        dim: true
        closePolicy: Popup.CloseOnEscape
        padding: Theme.gap
        width: Math.min(480 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surface
            border.width: 1
            border.color: Theme.outlineVariant
        }
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            CarText { Layout.fillWidth: true; heading: true; text: I18n.t("更改名字") }
            CarText {
                Layout.fillWidth: true
                text: I18n.t("这个名字会显示在登录页、桌面与用户列表里。")
                subdued: true
                fontPixelSize: Theme.fontNote
                wrapMode: Text.Wrap
            }
            CarField {
                id: renameField
                objectName: "renameField"
                autoWidth: true
                maximumLength: 24
                placeholderText: I18n.t("显示名")
                onKeyboardRequested: page.keyboardRequested()
                onAccepted: page.submitRename()
            }
            CarText { id: renameError; Layout.fillWidth: true; color: Theme.danger; fontPixelSize: Theme.fontGroup; wrapMode: Text.Wrap }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Item { Layout.fillWidth: true }
                IconButton {
                    iconName: "s_close"
                    label: I18n.t("取消")
                    onClicked: { page.keyboardDismissed(); renameDialog.close() }
                }
                IconButton {
                    objectName: "renameOwnConfirm"
                    enabled: renameField.text.trim().length >= 2
                    onClicked: page.submitRename()
                    label: I18n.t("保存")
                    iconName: "s_check"
                }
            }
        }
    }
}
