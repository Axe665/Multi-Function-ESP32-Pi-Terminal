import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「声音」段：语音播报 + 音色 + 测试音色（彩蛋）。
//
// 内容来自旧的 VoiceSettings.qml（整页二级页），按 docs/design/settings-design-system.md 重排：
// - 不再有整屏弹窗：播报输出设备就地展开列表，关闭测试音色就地在行内确认；
// - 每个开关、列表、按钮都保留，绑定到同一组 SystemTools 接口；
// - 说明文字压成一句 SettingsHint，只在「后果不直观」时出现（引擎缺声库、测试音色）。
//
// 彩蛋保留：旧页面用 SettingsGroup 的 titleTapEnabled 接「连点标题 5 次」，
// 分组头取消后改成盖在「中文语音播报」行标题上的透明热区，隐蔽程度不变，
// 触发后仍然调宿主已有的 hostWindow.openVoiceTestConfirm()（Main.qml 里那个
// 「即将开启语音播报测试模式」确认框）。测试音色列表依旧只在
// systemTools.voiceTestMode 为真时出现，平时既看不到也选不到。
Item {
    id: root
    // 与 route 13 那个独立音色页（VoiceSettings.qml 的 voiceSettingsPage）区分开，
    // 免得 findControl 之类的按名字查找拿到两个同名对象。
    objectName: "displayVoicePage"

    // 与旧页面同名：接入点写法不变。
    property bool active: true
    // 宿主的确认框 / 弹层都挂在 Main 的 Overlay 上，由本页触发。
    property var hostWindow: null

    // 播报输出设备的列表就地展开，不弹设备选择框。
    property bool showOutputs: false

    // 关闭测试音色就地确认（开启那步由宿主的确认框负责）。
    property bool confirmingTestDisable: false

    // 标题五连击的计数：1.5 s 内连点 5 次算一次触发。
    property int titleTapCount: 0
    property real titleTapStarted: 0

    // 旧 SettingsGroup.registerTitleTap() 的同一套计数逻辑，只是换成本页自己实现。
    function registerTitleTap() {
        const now = Date.now()
        if (titleTapStarted <= 0 || now - titleTapStarted > 1500) {
            titleTapStarted = now
            titleTapCount = 0
        }
        titleTapCount += 1
        if (titleTapCount < 5)
            return
        titleTapCount = 0
        titleTapStarted = 0
        // 只调宿主既有的确认框：开启测试模式这一步仍然要用户点头。
        if (hostWindow && typeof hostWindow.openVoiceTestConfirm === "function")
            hostWindow.openVoiceTestConfirm()
    }

    // 音色列表在页面创建时取一次快照：voiceChanged 会随「切换音色 / 开关测试模式」
    // 触发，直接绑 systemTools.voiceOptions 会让 Repeater 反复重建委托，
    // 而 Qt 在布局 polish 里销毁带 Layout 的委托会出问题（旧页面的既有结论）。
    property var allVoices: []
    Component.onCompleted: { root.allVoices = systemTools.voiceOptions; root.refreshVolume() }
    onActiveChanged: {
        if (active && root.allVoices.length === 0) root.allVoices = systemTools.voiceOptions
        if (active) root.refreshVolume()
    }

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

    // 「跟随系统」优先显示实际设备名，否则只看「跟随系统」不知道落到了哪个喇叭。
    readonly property string outputLabel: systemTools.audioOutputDevice === ""
        ? I18n.t("跟随系统") + (systemTools.audioOutputName !== "" ? "（" + systemTools.audioOutputName + "）" : "")
        : systemTools.audioOutputName
    readonly property var outputChoices: {
        const list = [{ id: "", name: I18n.t("跟随系统"), selected: systemTools.audioOutputDevice === "" }]
        const outputs = systemTools.audioOutputs
        for (let i = 0; i < outputs.length; ++i) list.push(outputs[i])
        return list
    }

    // 音量可用性：systemVolume.available 是构造时读一次的快照，脉冲音频晚就绪
    // 或热插拔之后就永远显示「不可用」、滑块也点不动。这里在页面显示时主动刷一次，
    // 仍不可用就低频重试，直到拿到设备。
    function refreshVolume() {
        if (typeof systemTools !== "undefined" && systemTools && systemTools.systemVolume)
            systemTools.systemVolume.refresh()
    }
    Timer {
        interval: 2500
        repeat: true
        running: active && typeof systemTools !== "undefined" && systemTools
                 && systemTools.systemVolume && !systemTools.systemVolume.available
        onTriggered: root.refreshVolume()
    }

    // 三段：音量 / 语音播报 / 音色。分段按钮由 SettingsPage 顶栏渲染。
    readonly property var segments: [
        { key: "volume", title: I18n.t("音量"),     icon: "s_volume",     component: volumeSegment },
        { key: "speech", title: I18n.t("语音播报"), icon: "s_bell",       component: speechSegment },
        { key: "voice",  title: I18n.t("音色"),     icon: "s_headphones", component: voiceSegment }
    ]
    property alias currentIndex: segmented.currentIndex
    signal segmentActivated(int index)

    implicitHeight: segmented.implicitHeight

    SettingsSegmented {
        id: segmented
        objectName: "voiceSegmented"
        width: root.width
        segments: root.segments
    }


    // ---------- 段一：音量 ----------
    Component {
        id: volumeSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("音量")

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

    // ---------- 段二：语音播报 ----------
    Component {
        id: speechSegment
        ColumnLayout {
            spacing: Theme.gap

        SettingsSection {
            Layout.fillWidth: true
            title: I18n.t("语音播报")
            // 彩蛋：连点分组标题 5 次唤出测试音色确认框（原来点的是旧卡片的标题）
            titleClickable: true
            onTitleClicked: root.registerTitleTap()

            // 彩蛋热区：标题区域连点 5 次，右侧开关照常可点。
            Item {
                width: parent ? parent.width : 0
                height: speechRow.height

                SettingsRow {
                    id: speechRow
                    iconName: "s_volume"
                    title: I18n.t("中文语音播报")
                    Switch {
                        objectName: "speechEnabledSwitch"
                        checked: systemTools.speechEnabled
                        Accessible.name: I18n.t("中文语音播报")
                        onToggled: systemTools.setSpeechEnabled(checked)
                    }
                }

                MouseArea {
                    anchors.left: parent.left
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    width: Math.max(0, parent.width * 0.55)
                    onClicked: root.registerTitleTap()
                }
            }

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
                    // 行首已经有耳机图标，行尾换成展开箭头：收起时朝下，展开后朝上。
                    iconName: "s_chevron_right"
                    glyphRotation: root.showOutputs ? -90 : 90
                    label: root.showOutputs ? I18n.t("收起") : I18n.t("选择")
                    onClicked: root.showOutputs = !root.showOutputs
                }
            }

            // 展开后的设备列表：点一行即切换，选中项显示「使用中」。
            Repeater {
                model: root.showOutputs ? root.outputChoices : []
                delegate: OutputRow { rowData: modelData }
            }

            SettingsRow {
                iconName: "s_volume"
                title: I18n.t("播报时降低媒体音量")
                showDivider: true
                Switch {
                    id: duckSpeechSwitch
                    objectName: "duckSpeechSwitch"
                    Accessible.name: I18n.t("播报时降低媒体音量")
                    // 这个值不随点击直接翻：以后端为准，避免快速连点出现两次相反写入。
                    Binding { target: duckSpeechSwitch; property: "checked"; value: systemTools.duckMediaForSpeech }
                    onClicked: systemTools.setDuckMediaForSpeech(!systemTools.duckMediaForSpeech)
                }
            }
        }
        }
    }

    // ---------- 段三：音色 ----------
    Component {
        id: voiceSegment
        ColumnLayout {
            spacing: Theme.gap

        SettingsSection {
            Layout.fillWidth: true
            title: I18n.t("微软声音")

            SettingsRow {
                title: I18n.t("当前音色")
                value: I18n.t(systemTools.voiceName)
            }

            Repeater {
                model: root.microsoftVoices
                delegate: VoiceRow { rowData: modelData }
            }
        }

        SettingsSection {
            Layout.fillWidth: true
            visible: systemTools.voiceTestMode
            title: I18n.t("BanG Dream 测试音色")

            Repeater {
                model: root.testVoices
                delegate: VoiceRow { rowData: modelData }
            }

            SettingsRow {
                iconName: "s_close"
                title: I18n.t("关闭测试模式")
                showDivider: true
                SettingsRowAction {
                    objectName: "voiceTestDisable"
                    iconName: "s_chevron_right"
                    glyphRotation: 90
                    label: I18n.t("关闭")
                    onClicked: root.confirmingTestDisable = true
                }
            }

            // 关闭会把当前音色从角色切回晓晓，就地确认一次。
            SettingsRow {
                visible: root.confirmingTestDisable
                showDivider: true
                danger: true
                iconName: "s_warning"
                title: I18n.t("关闭后会切回晓晓")
                SettingsRowAction {
                    objectName: "voiceTestDisableConfirm"
                    iconName: "s_check"
                    label: I18n.t("确认关闭")
                    onClicked: {
                        systemTools.setVoiceTestMode(false)
                        root.confirmingTestDisable = false
                    }
                }
                SettingsRowAction {
                    objectName: "voiceTestDisableCancel"
                    iconName: "s_close"
                    label: I18n.t("取消")
                    onClicked: root.confirmingTestDisable = false
                }
            }
        }

        SettingsHint {
            visible: systemTools.voiceTestMode
            text: I18n.t("音质不如正式音色")
        }
    }

    }

    // ------------------------------------------------------------ 复用件

    // 一行音色：名称 + 来源，右侧「试听 / 使用」。图标按钮统一用 SettingsRowAction。
    component VoiceRow: SettingsRow {
        id: voiceRow
        property var rowData: null
        readonly property bool selectedVoice: rowData !== null && systemTools.voiceId === rowData.id

        title: rowData ? I18n.t(rowData.name) : ""
        description: rowData === null ? ""
                     : rowData.family === "microsoft" ? I18n.t("微软语音") : I18n.t("测试音色")

        SettingsRowAction {
            objectName: "voicePreview-" + (voiceRow.rowData ? voiceRow.rowData.id : "")
            iconName: "s_play"
            label: I18n.t("试听") + " " + (voiceRow.rowData ? I18n.t(voiceRow.rowData.name) : "")
            onClicked: if (voiceRow.rowData) systemTools.previewVoice(voiceRow.rowData.id)
        }
        SettingsRowAction {
            objectName: "voiceSelect-" + (voiceRow.rowData ? voiceRow.rowData.id : "")
            iconName: voiceRow.selectedVoice ? "s_check_circle" : "s_check"
            // 选中只变色，不改尺寸——放大过会挤动整行。
            color: voiceRow.selectedVoice ? Theme.accent : Theme.onSurfaceVariant
            label: (voiceRow.selectedVoice ? I18n.t("使用中") : I18n.t("使用"))
                   + " " + (voiceRow.rowData ? I18n.t(voiceRow.rowData.name) : "")
            onClicked: if (voiceRow.rowData) systemTools.setVoice(voiceRow.rowData.id)
        }
    }

    // 一行输出设备：点「使用」即切换。
    component OutputRow: SettingsRow {
        id: outputRow
        property var rowData: null
        readonly property bool selectedOutput: rowData !== null && rowData.selected === true

        showDivider: true
        title: rowData ? rowData.name : ""

        SettingsRowAction {
            objectName: "audioOutput-" + (outputRow.rowData ? outputRow.rowData.id : "")
            iconName: outputRow.selectedOutput ? "s_check_circle" : "s_check"
            color: outputRow.selectedOutput ? Theme.accent : Theme.onSurfaceVariant
            label: (outputRow.selectedOutput ? I18n.t("使用中") : I18n.t("使用"))
                   + " " + (outputRow.rowData ? outputRow.rowData.name : "")
            onClicked: if (outputRow.rowData) systemTools.setAudioOutputDevice(outputRow.rowData.id)
        }
    }
}
