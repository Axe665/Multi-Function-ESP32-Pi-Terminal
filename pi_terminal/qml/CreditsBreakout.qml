import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 「依赖打砖块」——致谢页最下面的彩蛋。
//
// 砖块就是致谢清单里的开源组件，每关一组；打掉一块，顶部浮现它的版本、
// 许可证和用途。打完最后一关显示「感谢所有贡献者」。
//
// 数据直接来自 CreditsPage 的 groups（同一份数组），不另写砖块表 ——
// 否则以后改致谢，游戏里会留着已经删掉的组件。
//
// 玩法是经典打砖块（公版玩法，没有引入任何第三方 QML 包）：拖挡板接球，
// 球碰砖块即消。纯 QML + Timer 物理，不引入 C++。
Item {
    id: root
    objectName: "creditsBreakout"
    property bool opened: false
    property var groups: []
    property int level: 0
    property int clearedTotal: 0
    property string lastNote: ""
    property string lastTitle: ""
    property bool finished: false
    property bool ballRunning: false
    // 触摸：挡板直接跟手指的绝对 x；摇杆：按住左右键持续移动。
    property string controlMode: "touch"
    property bool leftHeld: false
    property bool rightHeld: false

    readonly property var currentItems: {
        if (!groups || level < 0 || level >= groups.length) return []
        const g = groups[level]
        return g && g.items ? g.items : []
    }
    readonly property int brickCount: bricks.count

    signal closed()

    function startFrom(list) {
        groups = list
        level = 0
        clearedTotal = 0
        finished = false
        lastNote = ""
        lastTitle = ""
        opened = true
        // 打开的这一帧 board 还是 0 尺寸：直接摆砖会把球放在 (0,0)，
        // 之后每帧都判定出界、反复重置，看起来就是「游戏压根没法开始」。
        Qt.callLater(root.rebuildBricks)
    }
    function rebuildBricks() {
        bricks.clear()
        const items = currentItems
        const cols = Math.max(2, Math.min(4, Math.ceil(Math.sqrt(items.length))))
        for (let i = 0; i < items.length; ++i) {
            bricks.append({
                name: items[i].name,
                detail: (items[i].version ? items[i].version + " · " : "") + (items[i].license || ""),
                note: items[i].note || "",
                col: i % cols,
                row: Math.floor(i / cols)
            })
        }
        paddle.x = board.width / 2 - paddle.width / 2
        resetBall()
    }
    function resetBall() {
        ballRunning = false
        ball.x = board.width / 2
        ball.y = board.height - 80
        ballVX = (Math.random() < 0.5 ? -1 : 1) * 4
        ballVY = -5
    }
    // 挡板跟手指的绝对 x，居中在触点下。原来用 DragHandler 的
    // translation.x 累加，那是「累计位移」不是增量，每帧再乘 0.25 加回去，
    // 于是越拖越偏；而且那层 handler 被下面的全屏 MouseArea 挡着根本收不到事件。
    function movePaddleTo(x) {
        if (!paddle || board.width <= 0) return
        paddle.x = Math.max(0, Math.min(board.width - paddle.width, x - paddle.width / 2))
    }
    function launch() {
        if (ballRunning) return
        ballRunning = true
        physics.running = true
    }
    function isCleared() {
        for (let i = 0; i < bricks.count; ++i)
            if (bricks.get(i).alive !== false) return false
        return true
    }
    function nextLevel() {
        level += 1
        if (level >= groups.length) {
            finished = true
            ballRunning = false
            physics.running = false
            return
        }
        rebuildBricks()
    }
    function step() {
        if (!ballRunning) return
        const r = ballSize / 2
        let nx = ball.x + ballVX
        let ny = ball.y + ballVY
        if (nx - r <= 0) { nx = r; ballVX = Math.abs(ballVX) }
        if (nx + r >= board.width) { nx = board.width - r; ballVX = -Math.abs(ballVX) }
        if (ny - r <= 0) { ny = r; ballVY = Math.abs(ballVY) }
        // 掉出底部：复位重来，不扣命（彩蛋不惩罚）
        if (ny - r > board.height) { resetBall(); physics.running = false; return }

        // 挡板
        const py = board.height - paddle.height - 8
        if (ballVY > 0 && ny + r >= py && ball.y + r <= py + paddle.height / 2
                && nx >= paddle.x - r && nx <= paddle.x + paddle.width + r) {
            ny = py - r
            ballVY = -Math.abs(ballVY)
            // 打在挡板两侧时横向带一点偏移，避免球路死板
            const hit = (nx - (paddle.x + paddle.width / 2)) / (paddle.width / 2)
            ballVX = Math.max(-7, Math.min(7, ballVX + hit * 2))
        }

        // 砖块
        for (let i = 0; i < bricks.count; ++i) {
            const b = bricks.get(i)
            const item = brickRepeater.itemAt(i)
            if (!item) continue
            const bx = item.x, by = item.y, bw = item.width, bh = item.height
            if (nx + r > bx && nx - r < bx + bw && ny + r > by && ny - r < by + bh) {
                bricks.remove(i)
                clearedTotal += 1
                lastTitle = b.name
                lastNote = (b.detail ? b.detail + "　" : "") + (b.note || "")
                // 从哪一侧进的就往哪一侧弹
                if (ball.y + r <= by || ball.y - r >= by + bh) ballVY = -ballVY
                else ballVX = -ballVX
                rebuildIndex()
                if (isCleared()) nextLevel()
                break
            }
        }
        ball.x = nx
        ball.y = ny
    }

    visible: opened
    opacity: opened ? 1 : 0
    Behavior on opacity { NumberAnimation { duration: 180 } }

    readonly property real ballSize: 14 * Theme.scaleFactor

    // 砖块列表：每次删一项后重排 col/row，Repeater 重新生成
    ListModel { id: bricks }
    function rebuildIndex() {
        const cols = Math.max(2, Math.min(4, Math.ceil(Math.sqrt(bricks.count + 1))))
        for (let i = 0; i < bricks.count; ++i) {
            bricks.setProperty(i, "col", i % cols)
            bricks.setProperty(i, "row", Math.floor(i / cols))
        }
    }

    Rectangle { anchors.fill: parent; color: "#0a1119" }
    Rectangle {
        id: board
        onWidthChanged: if (root.opened && width > 0 && !root.ballRunning) root.resetBall()
        onHeightChanged: if (root.opened && height > 0 && !root.ballRunning) root.resetBall()
        anchors.top: header.bottom
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        color: "#0d1720"
        clip: true

        Grid {
            id: brickGrid
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.margins: Theme.gap
            columns: 4
            spacing: Theme.gap / 2
            Repeater {
                id: brickRepeater
                model: bricks
                delegate: Rectangle {
                    required property var modelData
                    width: (board.width - Theme.gap * 2 - Theme.gap / 2 * 3) / 4
                    height: 56 * Theme.scaleFactor
                    radius: Theme.shapeMedium
                    color: Theme.surfaceContainerHigh
                    border.color: Theme.outlineVariant
                    border.width: 1
                    Column {
                        anchors.centerIn: parent
                        spacing: 1
                        CarText {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: modelData.name
                            fontPixelSize: Theme.fontNote
                            heading: true
                        }
                        CarText {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: modelData.detail
                            fontPixelSize: Theme.fontCaption
                            subdued: true
                        }
                    }
                }
            }
        }

        Rectangle {
            id: paddle
            y: board.height - height - 8
            width: 140 * Theme.scaleFactor
            height: 14 * Theme.scaleFactor
            radius: height / 2
            color: Theme.accent
        }
        Rectangle {
            id: ball
            width: root.ballSize; height: root.ballSize
            radius: width / 2
            color: "#ffffff"
        }
        // 触摸模式：按下就吸附到触点，拖动持续跟手。抬起来算一次点击 = 发球。
        MouseArea {
            anchors.fill: parent
            enabled: root.controlMode === "touch"
            onPressed: function(mouse) { root.movePaddleTo(mouse.x) }
            onPositionChanged: function(mouse) { if (pressed) root.movePaddleTo(mouse.x) }
            onClicked: root.launch()
        }
    }

    // 摇杆：左下角左右两个键，按住持续移动。
    Row {
        anchors.left: board.left
        anchors.bottom: board.bottom
        anchors.margins: Theme.gap
        spacing: Theme.gap / 2
        z: 10
        visible: root.controlMode === "stick"
        CarButton {
            compact: true
            iconName: "chevron_left"
            text: ""
            enabled: true
            onPressedChanged: root.leftHeld = pressed
        }
        CarButton {
            compact: true
            iconName: "chevron_right"
            text: ""
            onPressedChanged: root.rightHeld = pressed
        }
    }
    Timer {
        interval: 16; repeat: true
        running: root.leftHeld || root.rightHeld
        onTriggered: {
            const step = 14 * Theme.scaleFactor
            if (root.leftHeld) paddle.x = Math.max(0, paddle.x - step)
            if (root.rightHeld) paddle.x = Math.min(board.width - paddle.width, paddle.x + step)
        }
    }

    // 顶部：标题 / 进度 / 打掉的那块的说明
    Item {
        id: header
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: 108 * Theme.scaleFactor
        ColumnLayout {
            anchors.fill: parent
            anchors.margins: Theme.gap
            spacing: 2
            RowLayout {
                Layout.fillWidth: true
                CarText {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: I18n.t("依赖打砖块")
                    fontPixelSize: Theme.fontNote
                    heading: true
                    elide: Text.ElideRight
                }
                CarText {
                    text: (root.groups && root.groups.length > 0
                           ? (root.level < root.groups.length ? (root.level + 1) + "/" + root.groups.length : root.groups.length + "/" + root.groups.length)
                           : "0/0")
                    fontPixelSize: Theme.fontCaption
                    subdued: true
                }
                CarButton {
                    compact: true
                    iconName: "gamepad"
                    text: root.controlMode === "touch" ? I18n.t("触摸") : I18n.t("摇杆")
                    onClicked: {
                        root.controlMode = root.controlMode === "touch" ? "stick" : "touch"
                        root.leftHeld = false
                        root.rightHeld = false
                    }
                }
                CarButton {
                    compact: true
                    iconName: "close"
                    text: I18n.t("退出")
                    onClicked: { root.opened = false; root.closed() }
                }
            }
            CarText {
                Layout.fillWidth: true
                text: root.lastTitle !== ""
                      ? root.lastTitle + (root.lastNote !== "" ? "　" + root.lastNote : "")
                      : I18n.t("拖动挡板接球，打掉一块看它的来历")
                fontPixelSize: Theme.fontNote
                subdued: true
                maximumLineCount: 2
                elide: Text.ElideRight
            }
        }
    }

    Timer {
        id: physics
        interval: 16; repeat: true; running: false
        onTriggered: root.step()
    }

    // 通关层
    Rectangle {
        anchors.fill: parent
        visible: root.finished
        color: "#f00a1119"
        ColumnLayout {
            anchors.centerIn: parent
            spacing: Theme.gap
            CarText {
                Layout.alignment: Qt.AlignHCenter
                text: I18n.t("感谢所有贡献者")
                fontPixelSize: Theme.fontDisplay
                heading: true
            }
            CarText {
                Layout.alignment: Qt.AlignHCenter
                text: root.clearedTotal + " " + I18n.t("个开源组件，按各自的许可证分发")
                fontPixelSize: Theme.fontNote
                subdued: true
            }
            CarButton {
                Layout.alignment: Qt.AlignHCenter
                compact: true
                iconName: "refresh"
                text: I18n.t("再来一局")
                onClicked: root.startFrom(root.groups)
            }
        }
    }
}
