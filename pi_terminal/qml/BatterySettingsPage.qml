import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「电池」设置分类（2026-12 新增）。
//
// 为什么单独成页：低电量提醒、提醒语音、电压显示与「充电检测方式」都属于电源，
// 散在安全/声音/开发者三处会让人找不到；而「检测方式」这种调试项又要和用户项
// 分开（它只放在开发者页，这里只读展示结果）。
//
// 两段：
//   1. 概览 —— 电量 / 电压 / 供电状态（只读，状态进 value，规范 §1）
//   2. 提醒 —— 低电量提醒 + 提醒语音（开关关掉时语音折叠，同 §7 第 12 条）
//
// 没有电池的机器（台式机）不隐藏页面：两段都显示「未检测到电池」，
// 否则用户会以为功能坏了。
ColumnLayout {
    id: root
    objectName: "batterySettingsPage"

    property real uiScale: 1
    property alias currentIndex: segmented.currentIndex
    readonly property var segments: segmented.segments

    // 只读镜像：powerStatus 的字符串是英文枚举（charging/discharging/...），
    // 展示层在这里映射成中文，不把枚举直接上屏。
    readonly property bool hasBattery: powerStatus.hasBattery === true
    readonly property int percent: hasBattery ? powerStatus.percent : -1
    readonly property double voltage: hasBattery ? powerStatus.voltage : -1
    readonly property string chargeKey: hasBattery ? String(powerStatus.charge) : ""
    // 推断出来的充电态措辞要保守：硬件没有 PG/VBUS，只能说「可能在充电」。
    readonly property bool chargeInferred: powerStatus.chargeInferred === true
    readonly property string chargeText: {
        if (!hasBattery) return I18n.t("未检测到电池")
        if (chargeKey === "charging")
            return chargeInferred ? I18n.t("可能在充电") : I18n.t("充电中")
        if (chargeKey === "discharging") return I18n.t("放电中")
        if (chargeKey === "full") return I18n.t("已充满")
        return I18n.t("状态未知")
    }
    readonly property string percentText: hasBattery
        ? percent + "%" : I18n.t("未检测到电池")
    readonly property string voltageText: (hasBattery && voltage > 0)
        ? voltage.toFixed(2) + " V" : "—"

    SettingsSegmented {
        id: segmented
        objectName: "batterySettingsSegmented"
        Layout.fillWidth: true
        segments: [
            { key: "status",  title: I18n.t("概览"), icon: "s_activity", component: statusSegment },
            { key: "notify",  title: I18n.t("提醒"), icon: "s_bell",     component: notifySegment }
        ]
    }

    // ---- 段一：概览（全部只读）----
    Component {
        id: statusSegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("电池")
                iconName: "s_battery_low"

                SettingsRow {
                    showDivider: true
                    title: I18n.t("当前电量")
                    value: root.percentText
                    valueColor: root.hasBattery && root.percent <= 20
                                ? Theme.warning : Theme.foreground
                }
                SettingsRow {
                    showDivider: true
                    title: I18n.t("电压")
                    value: root.voltageText
                }
                SettingsRow {
                    showDivider: true
                    title: I18n.t("供电状态")
                    value: root.chargeText
                    // 推断值配上说明，别让人以为这是电量计直接报的。
                    description: root.chargeInferred ? I18n.t("由电压变化推断") : ""
                }
            }

            // 87% 标定只对桥板那块 MAX17043 有效：笔记本走 ACPI，读数由内核给，
            // 不存在这层映射，显示出来只会让人以为自己的电池有问题。
            SettingsHint {
                visible: root.hasBattery && powerStatus.bridgePresent
                text: I18n.t("电量计满电读数约 87%，已按满电标定为 100%")
            }
            SettingsHint {
                visible: !root.hasBattery
                text: I18n.t("这台设备没有电池，供电状态与提醒都不适用")
            }
        }
    }

    // ---- 段二：提醒 ----
    Component {
        id: notifySegment
        ColumnLayout {
            spacing: Theme.gap

            SettingsSection {
                Layout.fillWidth: true
                title: I18n.t("低电量提醒")
                iconName: "s_bell"

                SettingsRow {
                    showDivider: true
                    title: I18n.t("低电量提醒")
                    enabled: root.hasBattery
                    value: systemTools.batteryLowNotify
                           ? I18n.t("低于 20% 时提醒") : ""
                    Switch {
                        objectName: "batteryLowNotifySwitch"
                        checked: systemTools.batteryLowNotify
                        Binding on checked {
                            value: systemTools.batteryLowNotify
                            restoreMode: Binding.RestoreNone
                        }
                        onToggled: systemTools.setBatteryLowNotify(checked)
                        implicitHeight: Theme.hit
                    }
                }

                // 语音是提醒的下游：提醒关着时直接收起来，符合 §7 第 12 条
                // 「折叠只收下游」——它不依赖别的开关，只依赖上面那一行。
                SettingsRow {
                    showDivider: true
                    title: I18n.t("提醒语音")
                    visible: systemTools.batteryLowNotify
                    enabled: root.hasBattery && systemTools.speechEnabled
                    SettingsRowAction {
                        objectName: "batteryLowTrySpeech"
                        iconName: "s_send"
                        label: I18n.t("试听")
                        enabled: root.hasBattery
                        onClicked: root.trySpeech()
                    }
                    Switch {
                        objectName: "batteryLowSpeechSwitch"
                        checked: systemTools.batteryLowSpeech
                        Binding on checked {
                            value: systemTools.batteryLowSpeech
                            restoreMode: Binding.RestoreNone
                        }
                        onToggled: systemTools.setBatteryLowSpeech(checked)
                        implicitHeight: Theme.hit
                    }
                }
            }

            SettingsHint {
                text: I18n.t("20% 与 10% 各提醒一次；充电或电量回升后重新计")
            }
            SettingsHint {
                visible: systemTools.speechEnabled === false
                warning: true
                iconName: "s_warning"
                text: I18n.t("已关闭语音播报总开关，提醒只会弹横幅")
            }
        }
    }

    // 试听：直接把这句话念一遍，让用户判断音色与音量是否合适。
    function trySpeech() {
        if (typeof systemTools === "undefined" || !systemTools) return
        systemTools.speak(I18n.t("电量低于百分之二十，请及时充电"))
    }
}
