import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "WeatherMath.js" as WeatherMath

// 设置 → 天气：两段（数据源 / 接口），按 docs/design/settings-design-system.md 重排。
//
// 与上一版的差别：
// - 五个分段（数据源 / OpenWeather / 自定义 / MET / 刷新）合并成两段：
//   数据源（四个源的启用、排序、测试）与接口（Key、地址、邮箱、刷新与单位）。
// - 数据源那几行不再在行下面另起一排胶囊：排序与测试改成纯图标按钮，
//   arrow_upward / arrow_downward / s_refresh，和开关排在同一条竖线上。
// - 状态一律走 SettingsRow.value / valueColor，灰小字与解释性长句删干净。
// - 输入框仍是「标题行 + 整行 CarField」，保存按钮收进标题行右端，输入框不被挤半行。
//
// 状态归属不变：地点、数据源顺序、Key 与缓存都归 WeatherEngine.qml（Main 里实例化
// 一次），这里改开关就是改同一份状态，不另存副本。Key 明文存 QSettings 的告知只在
// 保存后出现一次。
ColumnLayout {
    id: settings
    objectName: "weatherSettingsPanel"
    spacing: Theme.gap

    // ---------------------------------------------------------------- 宿主接口
    property var weatherEngine: null
    // -1 = 两段全开（新装配：本页自己出分段，Main 直接放 WeatherSettings）。
    // 0 = 数据源；1..4 = 接口（旧装配 Main 的五个 Component 仍按 0..4 逐个传）。
    property int onlySection: -1
    // 兼容旧调用点：分栏后没有卡片头，这个属性保留但不再产生视觉影响。
    property bool headerVisible: false
    // 键盘由宿主 Main 打开：输入框点一下就抛上去。
    signal keyboardRequested()

    // 字段映射块展开状态。
    property bool showMapping: false
    // 保存过 Key 之后才提示一次「明文存储」。
    property bool keyNotice: false

    readonly property var engine: weatherEngine

    // 自动刷新的四档：下标写回就是把 refreshOptions[index] 交给引擎。
    readonly property var refreshOptions: [5, 15, 30, 60]
    readonly property int refreshIndex: {
        const at = refreshOptions.indexOf(settings.engine ? settings.engine.refreshMinutes : 30)
        return at >= 0 ? at : 2
    }

    // ---------------------------------------------------------------- 分段三件套
    // SettingsPage 顶栏只认这三个：segments / currentIndex / segmentActivated。
    readonly property var allSegments: [
        { key: "sources", title: I18n.t("数据源"), icon: "s_cloud" },
        { key: "api",     title: I18n.t("接口"),   icon: "s_link" }
    ]
    property int currentIndex: 0
    signal segmentActivated(int index)
    // 旧装配只给一段时，顶栏就只该出现那一段。
    readonly property var segments: settings.onlySection < 0
                                   ? settings.allSegments
                                   : [settings.allSegments[settings.onlySection === 0 ? 0 : 1]]
    // 当前该显示哪一段：新装配跟顶栏走，旧装配按 onlySection 落段。
    readonly property int activeSection: settings.onlySection < 0
                                        ? settings.currentIndex
                                        : (settings.onlySection === 0 ? 0 : 1)

    function sourceEnabled(id) {
        if (!settings.engine) return false
        for (let i = 0; i < settings.engine.sources.length; ++i)
            if (settings.engine.sources[i].id === id) return settings.engine.sources[i].enabled
        return false
    }

    function sourceStatus(id) {
        if (!settings.engine) return ""
        if (id === "openweather" && settings.engine.openWeatherKey === "") return I18n.t("未配置 Key")
        if (id === "custom") {
            if (settings.engine.customUrl === "") return I18n.t("未配置 URL")
            // 模板里写了 {key} 却没填 Key：与 OpenWeather 同待遇，在降级链里跳过。
            if (WeatherMath.customUrlNeedsKey(settings.engine.customUrl) && settings.engine.customKey === "")
                return I18n.t("未配置 Key")
        }
        if (settings.engine.probeSourceId === id) {
            if (settings.engine.probing) return I18n.t("测试中…")
            if (settings.engine.probeMessage !== "") return settings.engine.probeMessage
        }
        return settings.sourceEnabled(id) ? I18n.t("已启用") : I18n.t("已停用")
    }

    // 状态配色：未配置 → 警示，测试失败 → 危险，其余正常色。
    function sourceColor(id) {
        if (!settings.engine) return Theme.foreground
        if (id === "openweather" && settings.engine.openWeatherKey === "") return Theme.warning
        if (id === "custom") {
            if (settings.engine.customUrl === "") return Theme.warning
            if (WeatherMath.customUrlNeedsKey(settings.engine.customUrl) && settings.engine.customKey === "")
                return Theme.warning
        }
        if (settings.engine.probeSourceId === id && !settings.engine.probing
                && settings.engine.probeMessage !== "")
            return settings.engine.probeOk ? Theme.foreground : Theme.danger
        return Theme.foreground
    }

    function saveOpenWeatherKey() {
        if (!settings.engine) return
        settings.engine.setOpenWeatherKey(openWeatherKeyField.text)
        openWeatherKeyField.text = ""
        settings.keyNotice = true
    }

    function saveCustomKey() {
        if (!settings.engine) return
        settings.engine.setCustomKey(customKeyField.text)
        customKeyField.text = ""
        settings.keyNotice = true
    }

    function saveMetContact() {
        if (!settings.engine) return
        settings.engine.setMetNoContact(contactField.text)
    }

    // 字段映射：留空表示按 Open-Meteo 兼容响应解析（"只改 base URL"模式）。
    readonly property var mappingFields: [
        { key: "currentTemp", label: "当前温度", hint: "current.temperature_2m" },
        { key: "currentCode", label: "天气码", hint: "current.weather_code" },
        { key: "hourlyTime", label: "逐小时时间", hint: "hourly.time" },
        { key: "hourlyTemp", label: "逐小时温度", hint: "hourly.temperature_2m" },
        { key: "hourlyCode", label: "逐小时天气码", hint: "hourly.weather_code" },
        { key: "hourlyPop", label: "逐小时降水概率", hint: "hourly.precipitation_probability" },
        { key: "dailyDate", label: "逐日日期", hint: "daily.time" },
        { key: "dailyMax", label: "逐日最高温", hint: "daily.temperature_2m_max" },
        { key: "dailyMin", label: "逐日最低温", hint: "daily.temperature_2m_min" },
        { key: "dailyCode", label: "逐日天气码", hint: "daily.weather_code" }
    ]

    // ---------------------------------------------------------------- 段一：数据源
    // 启用、排序、测试全在这一行里：开关在右端，排序与测试是它左边的图标按钮。
    SettingsSection {
        objectName: "weatherSourceSection"
        Layout.fillWidth: true
        visible: settings.activeSection === 0
        title: I18n.t("数据源")
        iconName: "s_database"

        Repeater {
            model: settings.engine ? settings.engine.sources : []
            delegate: SettingsRow {
                id: sourceRow
                required property var modelData
                required property int index

                showDivider: sourceRow.index > 0
                title: WeatherMath.sourceLabel(sourceRow.modelData.id)
                valueColor: settings.sourceColor(sourceRow.modelData.id)

                // 行尾动作统一 SettingsRowAction：48×48 热区，禁用自动变灰
                // （IconButton 禁用没有任何视觉变化）。label 同时是无障碍名。
                SettingsRowAction {
                    objectName: "weatherMoveUp_" + sourceRow.modelData.id
                    iconName: "arrow_upward"
                    label: I18n.t("上移")
                    Accessible.name: I18n.t("上移")
                    enabled: settings.engine !== null && sourceRow.index > 0
                    onClicked: if (settings.engine)
                                   settings.engine.moveSource(sourceRow.modelData.id, -1)
                }
                SettingsRowAction {
                    objectName: "weatherMoveDown_" + sourceRow.modelData.id
                    iconName: "arrow_downward"
                    label: I18n.t("下移")
                    Accessible.name: I18n.t("下移")
                    enabled: settings.engine !== null
                             && sourceRow.index < settings.engine.sources.length - 1
                    onClicked: if (settings.engine)
                                   settings.engine.moveSource(sourceRow.modelData.id, 1)
                }
                SettingsRowAction {
                    objectName: "weatherProbe_" + sourceRow.modelData.id
                    iconName: "s_refresh"
                    label: I18n.t("测试")
                    Accessible.name: I18n.t("测试")
                    enabled: settings.engine !== null && !settings.engine.probing
                    onClicked: if (settings.engine)
                                   settings.engine.probe(sourceRow.modelData.id)
                }
                Switch {
                    objectName: "weatherSourceSwitch_" + sourceRow.modelData.id
                    implicitHeight: Theme.hit
                    checked: sourceRow.modelData.enabled
                    Accessible.name: WeatherMath.sourceLabel(sourceRow.modelData.id)
                    onToggled: if (settings.engine)
                                   settings.engine.setSourceEnabled(sourceRow.modelData.id, checked)
                }
            }
        }
    }

    // ---------------------------------------------------------------- 段二：接口
    // OpenWeather
    SettingsSection {
        objectName: "weatherOpenWeatherSection"
        Layout.fillWidth: true
        visible: settings.activeSection === 1
        title: "OpenWeather"
        iconName: "s_cloud"

        SettingsRow {
            iconName: "s_lock"
            title: "API Key"
            value: settings.engine !== null && settings.engine.openWeatherKey !== ""
                   ? I18n.t("已保存") : I18n.t("未配置")
            valueColor: settings.engine !== null && settings.engine.openWeatherKey !== ""
                        ? Theme.foreground : Theme.warning

            SettingsRowAction {
                objectName: "weatherOpenWeatherSave"
                iconName: "s_save"
                label: I18n.t("保存")
                onClicked: settings.saveOpenWeatherKey()
            }
        }
        FieldBlock {
            CarField {
                id: openWeatherKeyField
                Layout.fillWidth: true
                echoMode: TextInput.Password
                placeholderText: settings.engine !== null && settings.engine.openWeatherKey !== ""
                                 ? I18n.t("已保存 Key（重新输入可覆盖）")
                                 : I18n.t("粘贴 OpenWeather API Key")
                onKeyboardRequested: settings.keyboardRequested()
                onAccepted: settings.saveOpenWeatherKey()
            }
        }

        SettingsRow {
            showDivider: true
            title: I18n.t("接口版本")
            CarButton {
                objectName: "weatherOpenWeatherOneCall"
                compact: true
                text: "One Call 3.0"
                checked: settings.engine !== null && settings.engine.openWeatherMode === "onecall"
                onClicked: if (settings.engine) settings.engine.setOpenWeatherMode("onecall")
            }
            CarButton {
                objectName: "weatherOpenWeather25"
                compact: true
                text: "2.5"
                checked: settings.engine !== null && settings.engine.openWeatherMode === "2.5"
                onClicked: if (settings.engine) settings.engine.setOpenWeatherMode("2.5")
            }
        }
    }

    // 明文存储是安全问题，不是状态；只在保存过后出现一次，一句话说完。
    SettingsHint {
        Layout.fillWidth: true
        visible: settings.keyNotice && settings.activeSection === 1
        warning: true
        text: I18n.t("Key 明文存储")
    }

    // 自定义 API
    SettingsSection {
        objectName: "weatherCustomSection"
        Layout.fillWidth: true
        visible: settings.activeSection === 1
        title: I18n.t("自定义 API")
        iconName: "s_code"

        SettingsRow {
            title: I18n.t("天气接口地址")
            value: settings.engine !== null && settings.engine.customUrl !== ""
                   ? I18n.t("已保存") : I18n.t("未配置")
            valueColor: settings.engine !== null && settings.engine.customUrl !== ""
                        ? Theme.foreground : Theme.warning

            SettingsRowAction {
                objectName: "weatherCustomProbe"
                iconName: "s_refresh"
                label: I18n.t("测试")
                Accessible.name: I18n.t("测试")
                enabled: settings.engine !== null && !settings.engine.probing
                         && settings.engine.customUrl !== ""
                onClicked: if (settings.engine) settings.engine.probe("custom")
            }
        }
        FieldBlock {
            CarField {
                id: customUrlField
                Layout.fillWidth: true
                placeholderText: "https://api.example.com/weather?lat={lat}&lon={lon}"
                text: settings.engine !== null ? settings.engine.customUrl : ""
                onKeyboardRequested: settings.keyboardRequested()
                onEditingFinished: if (settings.engine) settings.engine.setCustomUrl(text)
            }
        }

        SettingsRow {
            showDivider: true
            iconName: "s_lock"
            title: "API Key"
            value: settings.engine !== null && settings.engine.customKey !== ""
                   ? I18n.t("已保存") : I18n.t("未配置")
            valueColor: settings.engine !== null && settings.engine.customKey !== ""
                        ? Theme.foreground : Theme.warning

            SettingsRowAction {
                objectName: "weatherCustomSave"
                iconName: "s_save"
                label: I18n.t("保存")
                onClicked: settings.saveCustomKey()
            }
        }
        FieldBlock {
            CarField {
                id: customKeyField
                objectName: "weatherCustomKey"
                Layout.fillWidth: true
                echoMode: TextInput.Password
                placeholderText: settings.engine !== null && settings.engine.customKey !== ""
                                 ? I18n.t("已保存 Key（重新输入可覆盖）")
                                 : I18n.t("粘贴自定义 API Key（可选）")
                onKeyboardRequested: settings.keyboardRequested()
                onAccepted: settings.saveCustomKey()
            }
        }

        SettingsRow {
            showDivider: true
            title: I18n.t("字段映射")
            Switch {
                objectName: "weatherMappingSwitch"
                implicitHeight: Theme.hit
                checked: settings.showMapping
                Accessible.name: I18n.t("字段映射")
                onToggled: settings.showMapping = checked
            }
        }
    }

    // 字段映射：10 个键，走「标签 + 输入框」的紧凑列，不铺成 20 行标题块。
    SettingsSection {
        objectName: "weatherMappingSection"
        Layout.fillWidth: true
        visible: settings.activeSection === 1 && settings.showMapping
        title: I18n.t("字段映射")
        iconName: "s_layout"

        Repeater {
            model: settings.mappingFields
            delegate: FieldRow {
                required property var modelData
                label: I18n.t(modelData.label)
                hint: modelData.hint
                text: settings.engine !== null && settings.engine.customMapping[modelData.key]
                      ? settings.engine.customMapping[modelData.key] : ""
                onEdited: function(value) {
                    if (settings.engine) settings.engine.setCustomMappingField(modelData.key, value)
                }
            }
        }
    }

    // MET Norway
    SettingsSection {
        objectName: "weatherMetSection"
        Layout.fillWidth: true
        visible: settings.activeSection === 1
        title: "MET Norway"
        iconName: "s_cloud"

        SettingsRow {
            title: I18n.t("联系邮箱")
            value: settings.engine !== null && settings.engine.metNoContact !== ""
                   ? I18n.t("已保存") : I18n.t("未配置")
            valueColor: settings.engine !== null && settings.engine.metNoContact !== ""
                        ? Theme.foreground : Theme.warning

            SettingsRowAction {
                objectName: "weatherMetSave"
                iconName: "s_save"
                label: I18n.t("保存")
                onClicked: settings.saveMetContact()
            }
        }
        FieldBlock {
            CarField {
                id: contactField
                Layout.fillWidth: true
                placeholderText: I18n.t("联系邮箱")
                text: settings.engine !== null ? settings.engine.metNoContact : ""
                onKeyboardRequested: settings.keyboardRequested()
                onAccepted: settings.saveMetContact()
            }
        }
    }

    // 自动刷新
    SettingsSection {
        objectName: "weatherRefreshSection"
        Layout.fillWidth: true
        visible: settings.activeSection === 1
        title: I18n.t("自动刷新")
        iconName: "s_refresh"

        // 四档收成一行下拉：一排胶囊在窄屏上要换行，下拉只占一行。
        SettingsRow {
            iconName: "s_timer"
            title: I18n.t("刷新间隔")
            SettingsPopupSelect {
                objectName: "weatherRefresh"
                label: I18n.t("刷新间隔")
                options: [
                    { label: "5 " + I18n.t("分钟") },
                    { label: "15 " + I18n.t("分钟") },
                    { label: "30 " + I18n.t("分钟") },
                    { label: "60 " + I18n.t("分钟") }
                ]
                currentIndex: settings.refreshIndex
                onActivated: function(index) {
                    if (settings.engine)
                        settings.engine.setRefreshMinutes(settings.refreshOptions[index])
                }
            }
        }

        // v2.3：天气语音播报。手动「播报天气」按钮一直在天气页；
        // 这一项只控制「整点报时后自动念一遍」。整点报时关着时置灰不可点，
        // 不额外加一句说明（与设置页「前级关则后级灰」的统一口径一致）。
        SettingsRow {
            showDivider: true
            iconName: "s_volume"
            title: I18n.t("自动播报天气")
            // 前级是「声音 → 整点报时」与语音总开关：任一没开就整行置灰。
            enabled: (typeof alarmEngine !== "undefined" && alarmEngine
                      && alarmEngine.chimeEnabled === true)
                     && systemTools.speechEnabled
            Switch {
                objectName: "weatherAutoAnnounceSwitch"
                checked: systemTools.weatherAutoAnnounce
                Binding on checked {
                    value: systemTools.weatherAutoAnnounce
                    restoreMode: Binding.RestoreNone
                }
                onToggled: systemTools.setWeatherAutoAnnounce(checked)
                implicitHeight: Theme.hit
            }
        }
    }

    // 单位
    SettingsSection {
        objectName: "weatherUnitsSection"
        Layout.fillWidth: true
        visible: settings.activeSection === 1
        title: I18n.t("单位")

        ChoiceRow {
            CarButton {
                objectName: "weatherUnitsMetric"
                compact: true
                text: I18n.t("公制 °C km/h")
                checked: settings.engine !== null && settings.engine.units === "metric"
                onClicked: if (settings.engine) settings.engine.setUnits("metric")
            }
            CarButton {
                objectName: "weatherUnitsImperial"
                compact: true
                text: I18n.t("英制 °F mph")
                checked: settings.engine !== null && settings.engine.units === "imperial"
                onClicked: if (settings.engine) settings.engine.setUnits("imperial")
            }
        }
    }

    // ---------------------------------------------------------------- 复用件

    // 输入框块：标题行由上面的 SettingsRow 出，这里只放整行输入框。
    component FieldBlock: Item {
        id: fieldBlock
        default property alias content: line.data
        width: parent ? parent.width : 0
        height: line.implicitHeight + Theme.gap
        RowLayout {
            id: line
            x: Theme.gap
            y: Theme.gap / 2
            width: Math.max(1, fieldBlock.width - Theme.gap * 2)
            spacing: Theme.gap / 2
        }
    }

    // 字段映射的一行：左侧定宽标签 + 右侧整行输入框。
    component FieldRow: Item {
        id: fieldRow
        property string label: ""
        property string hint: ""
        property string text: ""
        signal edited(string value)
        width: parent ? parent.width : 0
        height: fieldInput.implicitHeight + Theme.gap / 2

        CarText {
            id: fieldLabel
            anchors.left: parent.left
            anchors.leftMargin: Theme.gap
            anchors.verticalCenter: parent.verticalCenter
            width: 132 * Theme.scaleFactor
            fontPixelSize: Theme.fontState
            maximumLineCount: 1
            elide: Text.ElideRight
            text: fieldRow.label
        }
        CarField {
            id: fieldInput
            anchors.left: fieldLabel.right
            anchors.leftMargin: Theme.gap / 2
            anchors.right: parent.right
            anchors.rightMargin: Theme.gap
            anchors.verticalCenter: parent.verticalCenter
            text: fieldRow.text
            placeholderText: fieldRow.hint
            onKeyboardRequested: settings.keyboardRequested()
            onEditingFinished: fieldRow.edited(text)
        }
    }
}
