import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「语音音色」页（section 13）：只负责选择与试听，引擎与回退归 SystemTools。
//
// 边界（与作者约定一致）：
// - 只做界面：音色列表、当前选择与试听都调用 SystemTools 的既有 Q_INVOKABLE；
//   试听按一次正常播报处理（走 speechActive_ 降音、15 s 超时与播报开关）。
// - 全部复用项目既有组件（SettingsSection / SettingsRow / SettingsRowAction /
//   SettingsHint / CarText / MaterialIcon）与 Theme token；热区不小于 Theme.hit，
//   不引入新依赖、新模糊算法。
// - 不新建 Window：确认弹窗用 Overlay 上的 Popup，与时间页的提示同一套机制。
// - 文案全部走 I18n.t()，中英文词表同步补齐；用户内容不翻译。
// - 微软音色常驻；BanG Dream 只在「测试模式」（彩蛋）开启后出现，并给关闭入口。
//
// 2026-12-04 迁移：外壳从旧的分组卡片组件（36px 彩图标卡头 + 自绘行）换成
// 设置设计系统的 SettingsSection + SettingsRow，属性、信号、SystemTools 调用与
// objectName 全部原样保留。旧卡头用 headerVisible: false 收起，连点标题开彩蛋的
// 热区实际不可见；现在标题按设计系统回到卡外，彩蛋入口随之恢复（仍是连点 5 次，
// 仍然调宿主已有的 hostWindow.openVoiceTestConfirm()）。
Item {
    id: root
    signal backRequested()
    objectName: "voiceSettingsPage"

    property bool active: false
    property real uiScale: 1
    // 宿主窗口：输出设备与测试音色确认浮层挂在 Main 的 Overlay 上，由本页触发。
    property var hostWindow: null

    // 列表在页面创建时取一次快照：语言切换、选中态都不重建 Repeater 模型
    //（重建模型会在布局 polish 中销毁带 Layout 的委托，Qt 6.4 下会崩）。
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

    // 「跟随系统」优先显示实际设备名，否则只看「跟随系统」不知道落到了哪个喇叭。
    readonly property string outputLabel: systemTools.audioOutputDevice === ""
        ? I18n.t("跟随系统") + (systemTools.audioOutputName !== "" ? "（" + systemTools.audioOutputName + "）" : "")
        : systemTools.audioOutputName
    // 窄宽（分屏到 ~500）：行内说明省略，只留标题，行高从 64 收回 56。
    readonly property bool compact: width < 600

    // 标题五连击的计数：1.8 s 内连点 5 次算一次触发（与旧分组组件标题上的
    // titleTapEnabled 同一套阈值）。触发后仍调宿主已有的确认框。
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

    PageHeader {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        showBack: true
        onBackClicked: root.backRequested()
        title: I18n.t("语音音色")
        subtitle: root.currentName
    }

    Flickable {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: header.bottom
        anchors.bottom: parent.bottom
        contentWidth: width
        contentHeight: column.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        ColumnLayout {
            id: column
            width: parent.width
            spacing: Theme.gap

            SettingsHint {
                iconName: "s_info"
                text: I18n.t("点「试听」会用该音色播报一句话；中文走本地引擎，英文或音色缺失时自动回退系统语音。")
            }

            // ------------------------------------------------------ 语音播报
            // 语音播报的全部配置都在这里：开关、输出设备、降音与引擎就绪状态。
            // 设置页不再保留「声音与语音」分区（2026-10-29 迁移）。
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
        // 键盘可见时上移，避免弹窗里的输入框被挡。
        x: parent ? (parent.width - width) / 2 : 0
        y: {
            const host = parent ? parent.Window.window : null
            const kb = host ? host.virtualKeyboard : null
            const centered = parent ? Math.max(0, (parent.height - height) / 2) : 0
            if (!host || !kb || !kb.visible) return centered
            return Math.max(0, Math.min(centered, host.height - kb.y - height - Theme.gap))
        }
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
        contentItem: Loader {
            active: disableTestMode.opened
            sourceComponent: Component {
                ColumnLayout {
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
