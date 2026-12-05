import QtQuick
import QtQuick.Layouts

// 假数据模块：每 5 秒生成一组血压读数，经 moduleData.appendMeasurement 写入，
// 用来验证 HV 的规则/模型建议链路（不连真实设备）。
Rectangle {
    id: page
    property real hostUiScale: 1
    readonly property real uiScale: hostUiScale
    readonly property real gap: 16 * uiScale
    property var readings: []
    property bool running: true

    color: "#071522"
    radius: 14 * uiScale
    implicitHeight: column.implicitHeight + gap * 2

    function push() {
        // 偏高的读数能稳定触发规则，低频再落一次正常值避免一直告警。
        const spike = Math.random() < 0.35
        const systolic = spike ? 145 + Math.round(Math.random() * 25) : 115 + Math.round(Math.random() * 15)
        const diastolic = spike ? 92 + Math.round(Math.random() * 12) : 72 + Math.round(Math.random() * 10)
        const pulse = 62 + Math.round(Math.random() * 26)
        if (typeof moduleData !== "undefined" && moduleData.appendMeasurement) {
            moduleData.appendMeasurement({
                systolic: systolic,
                diastolic: diastolic,
                pulse: pulse,
                unit: "mmHg",
                device_model: "fake-bp-201",
                measured_at: Date.now()
            })
        }
        readings = readings.concat([{ systolic: systolic, diastolic: diastolic,
                                      pulse: pulse, at: Date.now() }]).slice(-10)
        latest = readings[readings.length - 1]
    }

    property var latest: null

    Timer {
        interval: 5000
        running: page.running
        repeat: true
        onTriggered: page.push()
    }

    ColumnLayout {
        id: column
        x: gap
        y: gap
        width: parent.width - gap * 2
        spacing: gap / 2

        RowLayout {
            Layout.fillWidth: true
            Text {
                text: "血压假数据"
                color: "#ffffff"
                font.pointSize: 20 * uiScale
                font.bold: true
                Layout.fillWidth: true
            }
            Text {
                text: page.running ? "生成中" : "已暂停"
                color: page.running ? "#5ec9a0" : "#ffb4ab"
                font.pointSize: 14 * uiScale
            }
        }

        Text {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: "#b6c8db"
            font.pointSize: 14 * uiScale
            text: "每 5 秒写入一组血压读数（约 35% 偏高），用于验证端侧建议。"
        }

        Text {
            Layout.fillWidth: true
            color: "#ffffff"
            font.pointSize: 34 * uiScale
            font.bold: true
            text: page.latest
                  ? page.latest.systolic + " / " + page.latest.diastolic + " mmHg · " + page.latest.pulse + " 次/分"
                  : "等待第一组读数…"
        }

        Repeater {
            model: page.readings.slice().reverse()
            delegate: Text {
                required property var modelData
                Layout.fillWidth: true
                color: "#b6c8db"
                font.pointSize: 13 * uiScale
                text: Qt.formatTime(new Date(modelData.at), "HH:mm:ss") + "  " +
                      modelData.systolic + "/" + modelData.diastolic + "  " + modelData.pulse
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: gap / 2
            Rectangle {
                Layout.fillWidth: true
                height: 48 * uiScale
                radius: 12 * uiScale
                color: page.running ? "#16465a" : "#5ec9a0"
                Text {
                    anchors.centerIn: parent
                    text: page.running ? "暂停生成" : "继续生成"
                    color: "#ffffff"
                    font.pointSize: 16 * uiScale
                }
                MouseArea {
                    anchors.fill: parent
                    onClicked: page.running = !page.running
                }
            }
            Rectangle {
                Layout.fillWidth: true
                height: 48 * uiScale
                radius: 12 * uiScale
                color: "#16465a"
                Text {
                    anchors.centerIn: parent
                    text: "立即写一组"
                    color: "#ffffff"
                    font.pointSize: 16 * uiScale
                }
                MouseArea { anchors.fill: parent; onClicked: page.push() }
            }
        }
    }
}
