import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「声音」设置页（设置左栏「声音」分类）。
//
// 两段：音量 / 语音与音色（试听说明 + 语音播报 + 微软声音 + 测试音色）。
// 分段按钮由 SettingsPage 顶栏渲染，本页只按 currentIndex 装载内容。
Item {
    id: root
    objectName: "displayVoicePage"

    property bool active: true
    property var hostWindow: null
    // 行内说明在窄宽下省略，行高从 64 收回 56。
    readonly property bool compact: width < 600

    readonly property var segments: [
        { key: "volume", title: I18n.t("音量"), icon: "s_volume", component: volumeSegment },
        { key: "voice",  title: I18n.t("语音与音色"), icon: "s_headphones", component: voiceSegment }
    ]
    property alias currentIndex: segmented.currentIndex
    signal segmentActivated(int index)
    implicitHeight: segmented.implicitHeight

    // 标题五连击：1.8 s 内 5 次唤出测试音色确认框（宿主 Overlay）。
    property int titleTapCount: 0
    property real titleTapStarted: 0
    function registerTitleTap() {
        const now = Date.now()
        if (now - titleTapStarted > 1800) titleTapCount = 0
        titleTapStarted = now
        if (++titleTapCount < 5) return
        titleTapCount = 0
        if (root.hostWindow) root.hostWindow.openVoiceTestConfirm()
    }

    // 音色列表在创建时取一次快照：语言切换、选中态都不重建 Repeater 模型。
    property var allVoices: []
    Component.onCompleted: root.allVoices = systemTools.voiceOptions
    onActiveChanged: if (active && root.allVoices.length === 0) root.allVoices = systemTools.voiceOptions

    readonly property var microsoftVoices: {
        const list = []
        for (let i = 0; i < allVoices.length; ++i)
            if (allVoices[i].family === "microsoft" && allVoices[i].available) list.push(allVoices[i])
        return list
    }
    readonly property var testVoices: {
        const list = []
        if (!systemTools.voiceTestMode) return list
        for (let i = 0; i < allVoices.length; ++i)
            if (allVoices[i].family === "bangdream" && allVoices[i].available) list.push(allVoices[i])
        return list
    }
    readonly property string currentName: I18n.t(systemTools.voiceName)
    readonly property string outputLabel: systemTools.audioOutputDevice === ""
        ? I18n.t("跟随系统") + (systemTools.audioOutputName !== "" ? "（" + systemTools.audioOutputName + "）" : "")
        : systemTools.audioOutputName

    SettingsSegmented {
        id: segmented
        objectName: "voiceSegmented"
        width: root.width
        segments: root.segments
    }

    // ------------------------------------------------------ 段一：音量
    Component {
        id: volumeSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("音量")
                iconName: "s_volume"

                // 一行：静音开关（喇叭两态）+ 百分比 +（减号 · 滑块 · 加号）。
                // 静音原来是行尾一个文字按钮，现在并进左边那个喇叭：它既是状态也是开关，
                // 静音后换带叉图标并变警告色，后面几项整体左移。
                Item {
                    id: volumeRow
                    width: parent ? parent.width : 0
                    height: 64

                    // 48×48 热区贴着卡片左边：图标中心落在 24，与其它行 18px 图标的中心
                    // （gap + 9 ≈ 25）只差 1px，竖着扫下去是一条线；图标本身放到 22 才点得准。
                    Item {
                        id: muteToggle
                        objectName: "volumeMuteButton"
                        anchors.left: parent.left
                        anchors.verticalCenter: parent.verticalCenter
                        width: Theme.hit
                        height: Theme.hit

                        Rectangle {
                            anchors.fill: parent
                            radius: Theme.shapeFull
                            color: Theme.pressed
                            visible: muteArea.pressed && systemTools.systemVolume.available
                        }
                        MaterialIcon {
                            anchors.centerIn: parent
                            width: 22
                            height: 22
                            name: systemTools.systemVolume.muted ? "s_volume_off" : "s_volume"
                            tint: !systemTools.systemVolume.available ? Theme.outlineVariant
                                : systemTools.systemVolume.muted ? Theme.warning
                                : Theme.onSurfaceVariant
                        }
                        MouseArea {
                            id: muteArea
                            anchors.fill: parent
                            enabled: systemTools.systemVolume.available
                            onClicked: systemTools.systemVolume.setMuted(!systemTools.systemVolume.muted)
                        }
                        Accessible.role: Accessible.Button
                        Accessible.name: systemTools.systemVolume.muted
                                          ? I18n.t("取消静音") : I18n.t("静音")
                    }
                    // 分组标题已经写了「音量」，行内只留百分比；静音不再写「已静音」，
                    // 图标已经带叉，文字压暗即可。
                    CarText {
                        id: volumeValue
                        anchors.left: muteToggle.right
                        anchors.verticalCenter: parent.verticalCenter
                        width: Math.max(implicitWidth, 52 * Theme.scaleFactor)
                        text: systemTools.systemVolume.available
                              ? (systemTools.systemVolume.volume + "%")
                              : I18n.t("不可用")
                        fontPixelSize: Theme.fontDesc
                        color: !systemTools.systemVolume.available ? Theme.outline
                             : systemTools.systemVolume.muted ? Theme.outline
                             : Theme.onSurfaceVariant
                    }
                    SettingsRowAction {
                        id: volumeUp
                        objectName: "volumeUpButton"
                        anchors.right: parent.right
                        anchors.rightMargin: Theme.gap / 2
                        anchors.verticalCenter: parent.verticalCenter
                        width: 48
                        height: 48
                        glyphSize: 18
                        iconName: "s_add"
                        label: I18n.t("调高音量")
                        enabled: systemTools.systemVolume.available
                                 && systemTools.systemVolume.volume < 100
                        onClicked: systemTools.systemVolume.setVolume(
                                       Math.min(100, systemTools.systemVolume.volume + 5))
                    }
                    SettingsRowAction {
                        id: volumeDown
                        objectName: "volumeDownButton"
                        anchors.right: volumeUp.left
                        anchors.verticalCenter: parent.verticalCenter
                        width: 48
                        height: 48
                        glyphSize: 18
                        iconName: "s_remove"
                        label: I18n.t("调低音量")
                        enabled: systemTools.systemVolume.available
                                 && systemTools.systemVolume.volume > 0
                        onClicked: systemTools.systemVolume.setVolume(
                                       Math.max(0, systemTools.systemVolume.volume - 5))
                    }
                    Slider {
                        id: volumeSlider
                        objectName: "volumeSlider"
                        anchors.left: volumeValue.right
                        anchors.leftMargin: Theme.gap
                        anchors.right: volumeDown.left
                        anchors.rightMargin: Theme.gap / 2
                        anchors.verticalCenter: parent.verticalCenter
                        from: 0
                        to: 100
                        stepSize: 1
                        value: systemTools.systemVolume.volume
                        enabled: systemTools.systemVolume.available
                                 && !systemTools.systemVolume.muted
                        onMoved: systemTools.systemVolume.setVolume(Math.round(value))
                        Accessible.name: I18n.t("音量")
                    }
                }
            }
        }
    }

    // ------------------------------------------------------ 段二：语音与音色
    Component {
        id: voiceSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsHint {
                Layout.fillWidth: true
                iconName: "s_info"
                text: I18n.t("点「试听」会用该音色播报一句话；中文走本地引擎，英文或音色缺失时自动回退系统语音。")
            }

            // ------------------------------------------------------ 语音播报
            // 语音播报的全部配置都在这里：开关、输出设备、降音与引擎就绪状态。
            SettingsSection {
                Layout.fillWidth: true
                // 五连击标题开启「测试音色」彩蛋；未触发时测试音色不展示也不可用。
                title: I18n.t("语音播报")
                titleClickable: true
                onTitleClicked: root.registerTitleTap()

                SettingsRow {
                    iconName: "s_volume"
                    title: I18n.t("中文语音播报")
                    Switch {
                        objectName: "speechEnabledSwitch"
                        checked: systemTools.speechEnabled
                        Accessible.name: I18n.t("中文语音播报")
                        onToggled: systemTools.setSpeechEnabled(checked)
                    }
                }
                // 播报分类：重要通知（安全/连接/失败）单独开关，
                // 与「智能建议播报」互不影响。
                SettingsRow {
                    iconName: "s_bell"
                    title: I18n.t("播报重要通知")
                    showDivider: true
                    // 总开关关掉时这条也失效：图标与文字自动降到 38% 透明度。
                    enabled: systemTools.speechEnabled
                    Switch {
                        objectName: "speechNotifySwitch"
                        // 行变淡不代表点不动：开关自己也要一起禁用。
                        enabled: systemTools.speechEnabled
                        checked: systemTools.speechNotifyEnabled
                        Accessible.name: I18n.t("播报重要通知")
                        onToggled: systemTools.setSpeechNotifyEnabled(checked)
                    }
                }
                SettingsRow {
                    iconName: "s_headphones"
                    title: I18n.t("播报输出设备")
                    description: root.outputLabel
                    showDivider: true
                    SettingsRowAction {
                        objectName: "audioOutputEntry"
                        // 行首已经有耳机图标，行尾用「选择」把弹层交给宿主。
                        iconName: "s_chevron_right"
                        glyphRotation: 90
                        label: I18n.t("选择")
                        onClicked: { if (root.hostWindow) root.hostWindow.openAudioOutputPopup() }
                    }
                }
                SettingsRow {
                    iconName: "s_volume_off"
                    title: I18n.t("播报时降低媒体音量")
                    showDivider: true
                    Switch {
                        id: duckSpeechSwitch
                        objectName: "duckSpeechSwitch"
                        Accessible.name: I18n.t("播报时降低媒体音量")
                        Binding { target: duckSpeechSwitch; property: "checked"; value: systemTools.duckMediaForSpeech }
                        onClicked: systemTools.setDuckMediaForSpeech(!systemTools.duckMediaForSpeech)
                    }
                }
                SettingsHint {
                    // Column 不参与 Layout：卡内左右缩进与宽度要自己给，才和上下行对齐。
                    x: Theme.gap
                    width: Math.max(1, parent ? parent.width - Theme.gap * 2 : 0)
                    iconName: "s_volume_off"
                    text: I18n.t("播报期间将音乐和视频降至原音量的 20%，结束后恢复；不改变播放或静音状态。")
                }
                SettingsHint {
                    objectName: "speechReadyStatus"
                    x: Theme.gap
                    width: Math.max(1, parent ? parent.width - Theme.gap * 2 : 0)
                    iconName: Speech.ready ? "s_check" : "s_warning"
                    warning: !Speech.ready
                    text: Speech.ready
                          ? I18n.t("语音引擎就绪")
                          : I18n.t("语音引擎不可用：缺少 flite 或声库，播报不会出声")
                }
            }

            // ------------------------------------------------------ 微软声音
            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("微软声音")

                SettingsRow {
                    iconName: "s_headphones"
                    title: I18n.t("当前音色")
                    value: root.currentName
                }
                Repeater {
                    model: root.microsoftVoices
                    delegate: VoiceRow {
                        required property var modelData
                        rowData: modelData
                    }
                }
                SettingsHint {
                    // Column 不参与 Layout：卡内左右缩进与宽度要自己给，才和上下行对齐。
                    x: Theme.gap
                    width: Math.max(1, parent ? parent.width - Theme.gap * 2 : 0)
                    visible: root.microsoftVoices.length === 0
                    iconName: "s_warning"
                    warning: true
                    text: I18n.t("没有找到微软音色数据，请检查安装目录。")
                }
            }

            // ------------------------------------------------ 测试音色（彩蛋）
            SettingsSection {
                Layout.fillWidth: true
                visible: systemTools.voiceTestMode
                title: I18n.t("BanG Dream 测试音色")

                Repeater {
                    model: root.testVoices
                    delegate: VoiceRow {
                        required property var modelData
                        required property int index
                        // 分隔线画在行顶部：首行贴着卡片上缘，不需要。
                        showDivider: index > 0
                        rowData: modelData
                    }
                }
                SettingsHint {
                    // Column 不参与 Layout：卡内左右缩进与宽度要自己给，才和上下行对齐。
                    x: Theme.gap
                    width: Math.max(1, parent ? parent.width - Theme.gap * 2 : 0)
                    visible: root.testVoices.length === 0
                    iconName: "s_warning"
                    warning: true
                    text: I18n.t("没有找到测试音色数据，请检查安装目录。")
                }

                SettingsRow {
                    iconName: "s_close"
                    title: I18n.t("关闭测试模式")
                    showDivider: true
                    SettingsRowAction {
                        objectName: "voiceDisableTestMode"
                        iconName: "s_chevron_right"
                        glyphRotation: 90
                        label: I18n.t("关闭测试模式")
                        onClicked: disableTestMode.open()
                    }
                }
                SettingsHint {
                    // Column 不参与 Layout：卡内左右缩进与宽度要自己给，才和上下行对齐。
                    x: Theme.gap
                    width: Math.max(1, parent ? parent.width - Theme.gap * 2 : 0)
                    iconName: "s_info"
                    text: I18n.t("测试音色由本地零样本模型逐音节生成，声调与音质不如正式音色；关闭测试模式会自动切回晓晓。")
                }
            }
        }
    }

    // 关闭测试模式要二次确认：它会把当前音色从角色切回晓晓。
    Popup {
        id: disableTestMode
        objectName: "voiceDisableTestModeConfirm"
        parent: Overlay.overlay

        // 内容常驻：位置要在 aboutToShow 时按真实高度算，懒加载会让高度还是 0。
        // 位置在弹出前现算：mapToItem 不是响应式的，写成绑定只会在页面尚未排好版时
        // 求值一次。内容区取最近的可滚动视口（左栏与标题栏之外）居中。
        readonly property var hostWindow: root.Window.window
        readonly property var vk: hostWindow ? hostWindow.virtualKeyboard : null
        readonly property bool keyboardVisible: vk !== null && vk.visible === true
        onKeyboardVisibleChanged: if (opened) place()
        function place() {
            const ov = Overlay.overlay
            if (!ov)
                return
            let view = root
            while (view && view.contentY === undefined)
                view = view.parent
            const area = view || root
            const origin = area.mapToItem(ov, 0, 0)
            x = Math.max(Theme.gap, Math.min(ov.width - width - Theme.gap,
                                             origin.x + (area.width - width) / 2))
            let bottom = ov.height - height - Theme.gap
            if (keyboardVisible)
                bottom = Math.min(bottom,
                                  hostWindow.height - vk.y - height - Theme.gap)
            y = Math.max(Theme.gap, Math.min(bottom,
                                             origin.y + (area.height - height) / 2))
        }
        onAboutToShow: place()

        modal: true
        dim: true
        closePolicy: Popup.CloseOnEscape
        padding: Theme.gap
        width: Math.min(520 * Theme.scaleFactor, (parent ? parent.width : 800) - Theme.gap * 4)
        background: Rectangle {
            radius: Theme.shapeLarge
            color: Theme.surfaceContainerLow
            border.width: 0
        }
        contentItem: ColumnLayout {
            spacing: Theme.gap / 2
            CarText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: I18n.t("关闭后 BanG Dream 测试音色会从列表中移除，当前音色切回晓晓。确定关闭？")
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.gap / 2
                Item { Layout.fillWidth: true }
                IconButton {
                    objectName: "voiceDisableTestModeCancel"
                    iconName: "s_close"
                    label: I18n.t("取消")
                    onClicked: disableTestMode.close()
                }
                IconButton {
                    objectName: "voiceDisableTestModeConfirmButton"
                    iconName: "s_check"
                    label: I18n.t("确认关闭")
                    onClicked: {
                        systemTools.setVoiceTestMode(false)
                        disableTestMode.close()
                    }
                }
            }
        }
    }

    // 一行 = 名称 + 来源 + 试听 + 使用/使用中。热区与文字都走 Theme token。
    component VoiceRow: SettingsRow {
        id: voiceRow
        property var rowData: null
        readonly property bool selectedVoice: rowData !== null && systemTools.voiceId === rowData.id
        iconName: "s_headphones"
        showDivider: true
        title: rowData ? I18n.t(rowData.name) : ""
        description: root.compact ? ""
                     : (rowData ? rowData.family : "") === "microsoft"
                       ? I18n.t("微软语音") : I18n.t("测试音色")

        SettingsRowAction {
            objectName: "voicePreview-" + (voiceRow.rowData ? voiceRow.rowData.id : "")
            iconName: "s_play"
            label: I18n.t("试听") + " " + (voiceRow.rowData ? I18n.t(voiceRow.rowData.name) : "")
            onClicked: systemTools.previewVoice(voiceRow.rowData ? voiceRow.rowData.id : "")
        }
        SettingsRowAction {
            objectName: "voiceSelect-" + (voiceRow.rowData ? voiceRow.rowData.id : "")
            iconName: voiceRow.selectedVoice ? "s_check_circle" : "s_check"
            // 选中只变色，不改尺寸——放大过会挤动整行。
            color: voiceRow.selectedVoice ? Theme.accent : Theme.onSurfaceVariant
            label: (voiceRow.selectedVoice ? I18n.t("使用中") : I18n.t("使用"))
                   + " " + (voiceRow.rowData ? I18n.t(voiceRow.rowData.name) : "")
            onClicked: systemTools.setVoice(voiceRow.rowData ? voiceRow.rowData.id : "")
        }
    }
}
