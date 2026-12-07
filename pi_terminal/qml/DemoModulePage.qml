import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 演示用的模块页：没有真实桥板时，用它验证「助手页点开卡片 → 整屏右滑
// → 返回」这条链路。布局刻意做得像真实模块页：顶部状态条、几个读数卡片、
// 底部动作按钮，方便看溢出滚动和按钮热区。
Item {
    id: page
    objectName: "demoModulePage"

    property real temperature: 24.6
    property real humidity: 58
    property int frames: 0
    property bool armed: false
    property string lastAction: ""

    implicitHeight: column.implicitHeight + Theme.gap * 2

    ColumnLayout {
        id: column
        x: Theme.gap
        y: Theme.gap
        width: Math.max(1, page.width - Theme.gap * 2)
        spacing: Theme.gap

        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.gap / 2
            Rectangle {
                Layout.preferredWidth: 12 * Theme.scaleFactor
                Layout.preferredHeight: width
                radius: width / 2
                // 已连接状态点：走 pastel 语义色，不再写死 #4fd4a4。
                color: Theme.pastel
            }
            CarText {
                Layout.fillWidth: true
                text: I18n.t("演示模块 · 已连接")
                fontPixelSize: Theme.fontCaption
                color: Theme.outline
            }
            CarText {
                text: I18n.t("采集 %1 帧").arg(page.frames)
                fontPixelSize: Theme.fontCaption
                color: Theme.outline
            }
        }

        GridLayout {
            Layout.fillWidth: true
            columns: 2
            rowSpacing: Theme.gap
            columnSpacing: Theme.gap

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 132 * Theme.scaleFactor
                radius: Theme.shapeLarge
                color: Theme.surfaceContainer
                border.width: 1
                border.color: Theme.outlineVariant
                ColumnLayout {
                    anchors.fill: parent; anchors.margins: Theme.gap
                    spacing: 4
                    CarText { text: I18n.t("温度"); fontPixelSize: Theme.fontCaption; color: Theme.outline }
                    CarText { text: page.temperature.toFixed(1) + " °C"; fontPixelSize: Theme.fontDisplay }
                    CarText { text: I18n.t("最近一次采集"); fontPixelSize: Theme.fontCaption; color: Theme.outline }
                }
            }
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 132 * Theme.scaleFactor
                radius: Theme.shapeLarge
                color: Theme.surfaceContainer
                border.width: 1
                border.color: Theme.outlineVariant
                ColumnLayout {
                    anchors.fill: parent; anchors.margins: Theme.gap
                    spacing: 4
                    CarText { text: I18n.t("湿度"); fontPixelSize: Theme.fontCaption; color: Theme.outline }
                    CarText { text: page.humidity + " %"; fontPixelSize: Theme.fontDisplay }
                    CarText { text: page.armed ? I18n.t("布防中") : I18n.t("未布防"); fontPixelSize: Theme.fontCaption; color: Theme.outline }
                }
            }
        }

        // 分组外壳统一走 SettingsSection（新代码唯一的分组组件）。
        // 这里只换外壳：旧分组组件的 headerVisible:false / iconName / accentColor
        // 只服务于被隐藏的标题行，SettingsSection 不写 title 即等价于隐藏标题行；
        // 卡片内边距原本由旧组件自带（Theme.gap），改成自己铺一层，视觉不变。
        SettingsSection {
            Layout.fillWidth: true
            Item {
                implicitWidth: parent.width
                implicitHeight: actions.implicitHeight + Theme.gap * 2
                Column {
                    id: actions
                    x: Theme.gap
                    y: Theme.gap
                    width: Math.max(1, parent.width - Theme.gap * 2)
                    spacing: Theme.gap / 2
                    Flow {
                        width: parent.width
                        spacing: Theme.gap / 2
                        CarButton {
                            objectName: "demoFrame"
                            text: I18n.t("采集单帧")
                            onClicked: {
                                page.frames += 1
                                page.temperature = 24 + Math.random() * 2
                                page.humidity = Math.round(55 + Math.random() * 8)
                                page.lastAction = I18n.t("采集了一帧")
                            }
                        }
                        CarButton {
                            text: page.armed ? I18n.t("撤防") : I18n.t("布防")
                            onClicked: {
                                page.armed = !page.armed
                                page.lastAction = page.armed ? I18n.t("已布防") : I18n.t("已撤防")
                            }
                        }
                        CarButton {
                            text: I18n.t("复位")
                            onClicked: {
                                page.frames = 0
                                page.armed = false
                                page.temperature = 24.6
                                page.humidity = 58
                                page.lastAction = I18n.t("已复位")
                            }
                        }
                    }
                    CarText {
                        width: parent.width
                        visible: page.lastAction !== ""
                        text: page.lastAction
                        fontPixelSize: Theme.fontCaption
                        color: Theme.outline
                    }
                }
            }
        }

        // 一段长内容：用来验证模块页比容器高时外层能滚。
        // 同上一块，外壳换成 SettingsSection；旧组件里的
        // iconName:"info" / accentColor:"#8f7bff" / title 都在隐藏的标题行上，
        // 不写 title 后与旧外观一致。Column 里的子项不能用 Layout.fillWidth，
        // 用宽度跟随父项取代。
        SettingsSection {
            Layout.fillWidth: true
            Item {
                implicitWidth: parent.width
                implicitHeight: about.implicitHeight + Theme.gap * 2
                Column {
                    id: about
                    x: Theme.gap
                    y: Theme.gap
                    width: Math.max(1, parent.width - Theme.gap * 2)
                    spacing: Theme.gap / 2
                    CarText {
                        width: parent.width
                        wrapMode: Text.Wrap
                        fontPixelSize: Theme.fontCaption
                        subdued: true
                        text: I18n.t("这里没有真实的 ESP32 桥板。页面故意做得比屏幕高一些，往下滚能看到更多内容——用来确认助手页里的模块覆盖层是可滚动的，而不是把内容裁掉。")
                    }
                    CarText {
                        width: parent.width
                        wrapMode: Text.Wrap
                        fontPixelSize: Theme.fontCaption
                        subdued: true
                        text: I18n.t("真实模块页由模块安装包提供，通过 modulePageHost 在独立引擎里加载；这个演示页只替换显示内容，外面那层卡片、覆盖层、返回键和真实模块完全一样。")
                    }
                    CarText {
                        width: parent.width
                        wrapMode: Text.Wrap
                        fontPixelSize: Theme.fontCaption
                        subdued: true
                        text: I18n.t("如果你在这里看到滚动、返回正常，那么真实模块接上后这条链路也是通的。")
                    }
                }
            }
        }
    }
}
