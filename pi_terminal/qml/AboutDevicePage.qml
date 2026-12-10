import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「关于本机」设置分类页：本机 / 设备信息 / 软件与更新 三段，分段按钮由
// SettingsPage 顶栏渲染（与其它分类一致）；页面只提供内容。
//
// 边界（与作者约定一致）：
// - 本机名称只是本应用设置里的一个字段，不改 /etc/hostname、不改程序内部
//   applicationName / productName，也不影响登录页与托盘里作者写死的产品名。
// - 型号「模块化终端（第一代）」集中放在 modelName 一处，将来换真实型号只改这里。
// - 硬件信息全部来自 MachineInfo::snapshot()（运行时读 /proc、statvfs、QSysInfo），
//   读不到就显示「未知」，不编造。
// - 编辑复用项目现有虚拟键盘：输入框聚焦时发 keyboardRequested，由 Main 打开
//   FloatingKeyboard，不改键盘本身。
// - 软件更新只做占位弹窗，不放假的下载/进度 UI。
// - 呈现层按 docs/design/settings-design-system.md 重排：分组用 SettingsSection
//   （轻量小标题 + 圆角卡），信息项用 SettingsRow；状态值一律走 value 靠右，
//   不再写成标题下面的灰小字。图标能用就留、看不懂就空着，不放装饰性图标。
Item {
    id: page
    objectName: "aboutDevicePage"
    // 嵌入设置右栏后没有滑入外壳；保留 open 是为了兼容内部判断与既有调用点。
    property bool open: true
    // 三段的标题/图标交给 SettingsPage 顶栏渲染；页面只提供数据与内容。
    readonly property var segments: [
        { key: "device",   title: I18n.t("本机"),       icon: "s_info",     component: deviceSegment },
        { key: "info",     title: I18n.t("设备信息"),   icon: "s_cpu",      component: infoSegment },
        { key: "software", title: I18n.t("软件与更新"), icon: "s_download", component: softwareSegment }
    ]
    property alias currentIndex: segmented.currentIndex
    signal segmentActivated(int index)
    property int segment: 0
    onSegmentChanged: segmented.currentIndex = segment

    // 嵌在设置页右栏里：高度由当前段内容决定，外层 Flickable 才滚得动。
    implicitHeight: segmented.implicitHeight
    signal closeRequested()

    signal keyboardRequested()
    signal keyboardDismissRequested()

    readonly property string defaultName: I18n.t("模块化终端（第一代）")
    readonly property string modelName: I18n.t("模块化终端（第一代）")

    property string deviceName: ""
    property var info: ({})
    property bool editing: false
    property string draft: ""
    // 「开发者与感谢」名单页是否打开。名单页是本页的下一层，
    // 关闭关于本机时一并收起，避免下次打开残留。
    property bool creditsOpen: false
    signal creditsRequested()

    // 彩蛋：连点「版本号」5 次才放出「开发者与感谢」入口，名单页里的「取消」
    // 把它收回。状态只在本次运行里保持，不写设置、不落盘。
    property bool creditsRevealed: false
    property int creditsTapCount: 0

    function registerVersionTap() {
        if (creditsRevealed) return
        creditsTapCount += 1
        creditsTapReset.restart()
        if (creditsTapCount >= 5) {
            creditsTapCount = 0
            creditsTapReset.stop()
            creditsRevealed = true
        }
    }

    // 连点窗口 1.5 秒：停手就清零，零散点击凑不满 5 次。
    Timer {
        id: creditsTapReset
        interval: 1500
        onTriggered: page.creditsTapCount = 0
    }

    z: 30
    width: parent ? parent.width : 0
    height: parent ? parent.height : 0

    function reload() {
        info = machineInfo.snapshot()
        let saved = systemTools.settingsRead("about/device-name", "")
        deviceName = saved.length > 0 ? saved : defaultName
    }
    // 点铅笔只进入编辑态，不立刻聚焦：键盘一弹就盖住编辑行，先让用户看到
    // 输入框与保存/取消，点输入框时再按作者原有方式弹出虚拟键盘。
    function startEditing() {
        draft = deviceName
        editing = true
    }
    // 键盘弹出后原本要把编辑行滚进可视区。嵌入设置页右栏后滚动归宿主，
    // 这页不再自己持有 Flickable；设备名称那一行本来就在内容前部，键盘盖不到。
    function revealEditor() {
        Qt.callLater(function() {
            if (nameRow) nameRow.forceActiveFocus()
        })
    }
    function saveName() {
        const value = draft.trim()
        if (value.length === 0) return
        if (systemTools.settingsWrite("about/device-name", value)) deviceName = value
        editing = false
        page.keyboardDismissRequested()
    }
    function resetName() {
        systemTools.settingsWrite("about/device-name", "")
        deviceName = defaultName
        editing = false
        page.keyboardDismissRequested()
    }
    function bytes(value) {
        if (!value || value <= 0) return ""
        const gb = value / 1073741824
        return gb >= 10 ? gb.toFixed(0) + " GB" : gb.toFixed(1) + " GB"
    }
    function cpuLine() {
        const model = info.cpuModel && info.cpuModel.length ? info.cpuModel : I18n.t("未知")
        const cores = info.cpuCores > 0 ? " × " + info.cpuCores : ""
        // 不换行空格把「· 架构」绑在一起：折行时整段一起走，不会断成孤零零的 "·"。
        const arch = info.cpuArch ? "\u00A0·\u00A0" + info.cpuArch : ""
        return model + cores + arch
    }
    // 中英文语序不同，用占位符模板而不是拼接："16 GB（可用 5.2 GB）" /
    // "5.2 GB free of 16 GB"（词表里是 AVAIL free of TOTAL）。
    function usageLine(totalBytes, availableBytes) {
        const total = bytes(totalBytes)
        if (total.length === 0) return I18n.t("未知")
        const available = bytes(availableBytes)
        if (available.length === 0) return total
        return I18n.t("TOTAL（可用 AVAIL）").replace("TOTAL", total).replace("AVAIL", available)
    }
    function memoryLine() { return usageLine(info.memTotalBytes, info.memAvailableBytes) }
    function storageLine() { return usageLine(info.diskTotalBytes, info.diskAvailableBytes) }
    function gpuLine() {
        const name = info.gpuName || ""
        const driver = info.gpuDriver || ""
        const pci = info.gpuPciId || ""
        if (name.length && driver.length) return name + " · " + driver
        if (name.length) return name
        if (driver.length) return driver + (pci.length ? " · " + pci : "")
        if (pci.length) return pci
        return I18n.t("未知")
    }
    // 无线 / 有线各一行：多张同类型网卡用「；」串起来，没有就写未检测到。
    function nicLine(kind) {
        const all = info.nics || []
        const items = all.filter(function(n) { return n.kind === kind })
        if (items.length === 0) return I18n.t("未检测到")
        return items.map(function(n) {
            const ips = (n.addresses && n.addresses.length) ? n.addresses.join(", ") : ""
            let text = n.name
            if (ips.length) text += " · " + ips
            if (n.mac && n.mac.length) text += " · " + n.mac
            return text
        }).join(I18n.t("；"))
    }
    function kernelLine() {
        if (!info.kernelVersion) return I18n.t("未知")
        // QSysInfo::kernelType() 返回小写 "linux"，界面上按惯例写成 Linux。
        const type = info.kernelType
        const pretty = type.length > 0 ? type.charAt(0).toUpperCase() + type.slice(1) : ""
        return (pretty.length > 0 ? pretty + " " : "") + info.kernelVersion
    }
    function buildLine() {
        return info.buildDate && info.buildDate.length ? "build " + info.buildDate : I18n.t("未知")
    }

    // 兼容旧调用点：Main 的 closePopupsUnder 会调它复位滑入状态。
    // 嵌入右栏后没有滑入层，这里只需把名单页收回去、关掉占位弹窗。
    function hideImmediately() {
        creditsOpen = false
        if (updateDialog.opened) updateDialog.close()
    }

    Component.onCompleted: {
        editing = false
        reload()
    }
    onOpenChanged: {
        if (!open) {
            // 关于本机整体收起时，名单页也要无动画归位，不能留在右侧滑出位置。
            creditsOpen = false
            if (updateDialog.opened) updateDialog.close()
        }
    }

    Shortcut {
        sequence: "Escape"
        // 名单页打开时 Esc 先关名单（它自己的 Shortcut），不要再关整个关于本机。
        enabled: page.open && !page.creditsOpen
        onActivated: page.closeRequested()
    }

    Component {
        id: deviceSegment
        ColumnLayout {
            spacing: Theme.gap

        // ---- 本机：名称（可编辑）+ 型号 ----
        SettingsSection {
            Layout.fillWidth: true
            title: I18n.t("本机")

            SettingsRow {
                id: nameRow
                objectName: "aboutDeviceName"
                title: page.deviceName
                SettingsRowAction {
                    objectName: "aboutDeviceRename"
                    iconName: "s_pencil"
                    label: I18n.t("改名")
                    visible: !page.editing
                    onClicked: page.startEditing()
                }
                // 编辑态把「恢复默认」放到名称行右侧，编辑行只留
                // 输入框 + 保存/取消：一行放得下，才不会被虚拟键盘压住。
                SettingsRowAction {
                    objectName: "aboutDeviceNameReset"
                    iconName: "s_refresh"
                    label: I18n.t("恢复默认")
                    visible: page.editing
                    onClicked: page.resetName()
                }
            }

            SettingsRow {
                showDivider: true
                title: I18n.t("型号")
                value: page.modelName
            }

            // 编辑态：输入框 + 保存 / 取消（同一行，落在键盘上方）。
            // 用 anchors 分配宽度而不是 Row：Row 里 CarField 若引用按钮宽度，
            // 初始化时按钮还是 0 宽，输入框会吃满整行、把按钮挤出卡片。
            Item {
                width: parent ? parent.width : 0
                height: nameField.implicitHeight
                visible: page.editing

                CarField {
                    id: nameField
                    objectName: "aboutDeviceNameField"
                    anchors.left: parent.left
                    anchors.leftMargin: Theme.gap
                    anchors.right: saveNameButton.left
                    anchors.rightMargin: Theme.gap / 2
                    anchors.verticalCenter: parent.verticalCenter
                    text: page.draft
                    maximumLength: 40
                    // 不显示占位字样；键盘只在用户点输入框时打开。
                    // 不能用 onActiveFocusChanged：关闭键盘会让输入框重新拿到
                    // 焦点，又把键盘顶起来，看起来就是“关不上”。
                    onTextChanged: page.draft = text
                    Keys.onReturnPressed: page.saveName()
                    TapHandler {
                        onTapped: { page.revealEditor(); page.keyboardRequested() }
                    }
                }
                SettingsRowAction {
                    id: cancelNameButton
                    objectName: "aboutDeviceNameCancel"
                    anchors.right: parent.right
                    anchors.rightMargin: Theme.gap
                    anchors.verticalCenter: parent.verticalCenter
                    // 显式给宽高：anchors 定位的邻居在初始化时宽度还是 0，
                    // 输入框若引用它会先吃满整行。
                    width: Theme.hit
                    height: Theme.hit
                    iconName: "s_close"
                    label: I18n.t("取消")
                    onClicked: { page.editing = false; page.keyboardDismissRequested() }
                }
                SettingsRowAction {
                    id: saveNameButton
                    objectName: "aboutDeviceNameSave"
                    anchors.right: cancelNameButton.left
                    anchors.rightMargin: Theme.gap / 2
                    anchors.verticalCenter: parent.verticalCenter
                    width: Theme.hit
                    height: Theme.hit
                    iconName: "s_check"
                    label: I18n.t("保存")
                    enabled: page.draft.trim().length > 0
                    onClicked: page.saveName()
                }
            }
        }
        }
    }

    Component {
        id: infoSegment
        ColumnLayout {
            spacing: Theme.gap

        // ---- 设备信息：处理器 / 图形处理器 / 内存 / 存储 / 内核 / 版本号 / 网卡 ----
        // 值统一走 SettingsRow.value（16px、右对齐、超长省略），不再用 14px 小字。
        SettingsSection {
            Layout.fillWidth: true
            title: I18n.t("设备信息")

            SettingsRow {
                objectName: "aboutInfoCpu"
                title: I18n.t("处理器")
                value: page.cpuLine()
            }

            SettingsRow {
                objectName: "aboutInfoGpu"
                showDivider: true
                title: I18n.t("图形处理器")
                value: page.gpuLine()
            }

            SettingsRow {
                objectName: "aboutInfoMemory"
                showDivider: true
                title: I18n.t("内存")
                value: page.memoryLine()
            }

            SettingsRow {
                objectName: "aboutInfoStorage"
                showDivider: true
                title: I18n.t("存储")
                value: page.storageLine()
            }

            SettingsRow {
                objectName: "aboutInfoKernel"
                showDivider: true
                title: I18n.t("内核")
                value: page.kernelLine()
            }

            SettingsRow {
                objectName: "aboutInfoWifi"
                showDivider: true
                title: I18n.t("无线网卡")
                value: page.nicLine("wifi")
            }

            SettingsRow {
                objectName: "aboutInfoEthernet"
                showDivider: true
                title: I18n.t("有线网卡")
                value: page.nicLine("ethernet")
            }
        }
        }
    }

    Component {
        id: softwareSegment
        ColumnLayout {
            spacing: Theme.gap

        // ---- 软件更新（占位） ----
        SettingsSection {
            Layout.fillWidth: true
            title: I18n.t("软件")

            // 版本号从「设备信息」搬到这里：连点 5 次的彩蛋入口也一起搬，
            // 点开后的「开发者与感谢」就长在本段下面。
            Item {
                width: parent ? parent.width : 0
                height: versionRow.implicitHeight

                SettingsRow {
                    id: versionRow
                    objectName: "aboutInfoVersion"
                    title: I18n.t("版本号")
                    value: page.buildLine()
                }
                MouseArea {
                    anchors.fill: parent
                    onClicked: page.registerVersionTap()
                }
            }

            SettingsRow {
                showDivider: true
                iconName: "s_download"
                title: I18n.t("检查更新")
                // 行标题已经说明动作，行尾只留一个图标。
                SettingsRowAction {
                    objectName: "aboutUpdateButton"
                    iconName: "s_refresh"
                    label: I18n.t("检查更新")
                    onClicked: updateDialog.open()
                }
            }
        }

        // ---- 开发者与感谢：彩蛋，连点版本号 5 次后才出现 ----
        SettingsSection {
            Layout.fillWidth: true
            visible: page.creditsRevealed
            title: I18n.t("开发者与感谢")

            // 整行可点：这行没有其它控件，包一层 MouseArea 比只让箭头可点更好按。
            Item {
                id: creditsEntryRow
                objectName: "creditsEntry"
                width: parent ? parent.width : 0
                height: creditsRow.implicitHeight

                SettingsRow {
                    id: creditsRow
                    // 不显示人数：名单长度随时会变，写死在入口上既容易过期，
                    // 也没必要让用户在进页之前先数人头。
                    title: I18n.t("感谢参与开发、测试与素材创作的人")
                    MaterialIcon {
                        width: 18 * Theme.scaleFactor
                        height: width
                        name: "s_chevron_right"
                    }
                }
                MouseArea {
                    id: creditsEntryMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    // 致谢页挂在窗口层全屏显示：嵌在设置右栏里只有几百像素高，
                    // 下面的打砖块根本没法玩。
                    onClicked: page.creditsRequested()
                }
            }
        }
        }
    }

    SettingsSegmented {
        id: segmented
        width: page.width
        segments: page.segments
        onSegmentActivated: function(index) { page.segment = index }
    }

    Dialog {
        id: updateDialog
        objectName: "aboutUpdateDialog"
        parent: Overlay.overlay
        z: 30000
        anchors.centerIn: parent
        width: Math.min(parent ? parent.width - 48 : 360, 420 * Theme.scaleFactor)
        padding: Theme.gap
        modal: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        Overlay.modal: Rectangle {
            color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 0.72)
        }
        background: Rectangle {
            color: Theme.surface
            radius: Theme.shapeLarge
            border.width: 1
            border.color: Theme.outlineVariant
        }

        contentItem: ColumnLayout {
            spacing: Theme.gap

            CarText {
                Layout.fillWidth: true
                fontPixelSize: Theme.fontGroup
                font.weight: Font.DemiBold
                text: I18n.t("软件更新")
            }
            CarText {
                Layout.fillWidth: true
                text: I18n.t("功能完善中，敬请期待。")
                color: Theme.foreground
                wrapMode: Text.Wrap
            }
            IconButton {
                Layout.fillWidth: true
                onClicked: updateDialog.close()
                label: I18n.t("知道了")
                iconName: "s_close"
            }
        }
    }
}
