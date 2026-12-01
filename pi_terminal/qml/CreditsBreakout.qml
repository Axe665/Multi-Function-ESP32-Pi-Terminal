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
    // 单关打完先停下弹窗，等用户点「下一关」再推进（原来是打光立刻自动进关，
    // 用户来不及看这关打了什么）。
    property bool levelCleared: false
    readonly property string nextGroupName: {
        if (!groups || !groups.length) return ""
        const n = level + 1
        return n < groups.length ? (groups[n].name || "") : ""
    }
    property bool ballRunning: false
    // 触摸：挡板直接跟手指的绝对 x；摇杆：按住左右键持续移动。
    // 球的每帧速度。这两个属性必须声明：写成裸标识符时 QML 会当成全局变量，
    // 赋值报 "Invalid write to global property"，读取抛 ReferenceError，
    // 物理循环每帧中断一次 —— 表现就是「球永远不动、发不了球」。
    property real ballVX: 0
    property real ballVY: 0
    property string controlMode: "touch"
    property bool leftHeld: false
    property bool rightHeld: false

    readonly property var currentItems: {
        // groups 从宿主传进来时可能是 QJSValue 而不是原生数组：直接读 .length
        // 会抛异常，异常一旦发生在 rebuildBricks 里就会把它后面的 resetBall()
        // 一起中断，表现为「砖块 0 块、球停在 (0,0)、点了不发球」。
        try {
            if (!groups || level < 0) return []
            const n = groups.length
            if (!n || level >= n) return []
            const g = groups[level]
            if (!g || !g.items) return []
            return g.items
        } catch (e) {
            return []
        }
    }
    readonly property int brickCount: bricks.count

    signal closed()

    // 看致谢时把物理停掉，但不动球的位置——回来接着打。
    // 注意不能停掉正在飞的球再置 ballRunning=false，否则回来就发不了球了。
    onOpenedChanged: {
        if (opened) {
            if (ballRunning) physics.running = true
        } else {
            physics.running = false
            autoLaunch.stop()
        }
    }

    function startFrom(list) {
        console.log("BREAKOUT start groups=", list ? list.length : "nil")
        groups = list
        level = 0
        clearedTotal = 0
        finished = false
        lastNote = ""
        lastTitle = ""
        opened = true
        // 同步摆砖。异步的两种写法（Qt.callLater / 0ms Timer）实测都没触发，
        // 结果是砖块 0 块、球停在 (0,0)，用户看到的就是「进去了但发不了球」。
        // 布局没完成时 resetBall 会自行跳过，由 onHeightChanged 补一次。
        rebuildBricks()
    }
    function rebuildBricks() {
        bricks.clear()
        const items = currentItems
        const count = items ? items.length : 0
        const cols = 4   // 与 delegate 的 brickGrid.brickW 计算保持一致
        for (let i = 0; i < count; ++i) {
            bricks.append({
                alive: true,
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
        // board 还没布局出来时不要摆球，否则球会被放在 (0,0) 并立刻判出界。
        if (board.height <= 0 || board.width <= 0) return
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
    function pauseBall() {
        ballRunning = false
        physics.running = false
    }
    // 砖块数据里根本没有 alive 字段（删除用的是 bricks.remove），原来拿
    // bricks.get(i).alive 判断，undefined !== false 恒为真，所以永远不清关：
    // 砖块打光了既不进下一关也不弹通关层。
    function isCleared() {
        for (let i = 0; i < bricks.count; ++i)
            if (bricks.get(i).alive) return false
        return true
    }
    function advanceLevel() {
        levelCleared = false
        nextLevel()
    }
    function nextLevel() {
        // 换关先清干净上一关的残留：物理停掉、自动发球取消、顶部那条
        // 「上一块打掉的是什么」也要清掉，否则新关卡一进来还挂着旧组件名。
        physics.running = false
        autoLaunch.stop()
        ballRunning = false
        lastTitle = ""
        lastNote = ""
        level += 1
        const total = (groups && groups.length) ? groups.length : 0
        console.log("BREAKOUT next level=", level, "total=", total, "finished=", finished)
        if (total === 0 || level >= total) {
            finished = true
            ballRunning = false
            physics.running = false
            autoLaunch.stop()
            return
        }
        rebuildBricks()
        autoLaunch.restart()   // 新关卡自动发球，省一次点击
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
        if (ny - r > board.height) {
            resetBall()
            physics.running = false
            // 自动重发：原来停在起点等用户再点一下，但没有任何提示，
            // 表现就是「打到一半球不见了、界面什么也没有」。
            if (root.opened && !root.finished) autoLaunch.restart()
            return
        }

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
            if (!b || !b.alive) continue
            const item = brickRepeater.itemAt(i)
            if (!item) continue
            const bx = item.x, by = item.y, bw = item.width, bh = item.height
            if (nx + r > bx && nx - r < bx + bw && ny + r > by && ny - r < by + bh) {
                bricks.setProperty(i, "alive", false)
                clearedTotal += 1
                lastTitle = b.name
                lastNote = (b.detail ? b.detail + "　" : "") + (b.note || "")
                // 从哪一侧进的就往哪一侧弹
                if (ball.y + r <= by || ball.y - r >= by + bh) ballVY = -ballVY
                else ballVX = -ballVX
                // 不要 rebuildIndex()：重排 col/row 会让后面的砖块重新编号，
                // 位置被重算，看起来就是「砖块在动」。删掉的就留空位。
                console.log("BREAKOUT hit left=", bricks.count, "level=", level)
                if (isCleared()) {
                    ballRunning = false
                    physics.running = false
                    autoLaunch.stop()
                    if (level + 1 >= (groups && groups.length ? groups.length : 0)) nextLevel()
                    else levelCleared = true
                }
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
        objectName: "creditsBreakoutBoard"
        onWidthChanged: if (root.opened && width > 0 && !root.ballRunning) root.resetBall()
        onHeightChanged: if (root.opened && height > 0 && !root.ballRunning) root.resetBall()
        anchors.top: header.bottom
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        color: "#0d1720"
        clip: true

        // 不用 Grid：Grid 是自动排列的，bricks.remove() 之后后面的砖块会前移
        // 补位，看起来像砖块在动。这里按 col/row 绝对定位，删一块就原地消失。
        Item {
            id: brickGrid
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.margins: Theme.gap
            height: 3 * (brickH + brickGap)
            readonly property real brickGap: Theme.gap / 2
            readonly property real brickW: (width - brickGap * 3) / 4
            readonly property real brickH: 56 * Theme.scaleFactor
            Repeater {
                id: brickRepeater
                model: bricks
                delegate: Rectangle {
                    // ListModel 提供的是 name/detail 这些角色，没有 modelData；
                    // 原来按 modelData 取值，delegate 直接创建失败，砖块不渲染，
                    // itemAt() 也就返回空，碰撞检测整个失效。
                    required property string name
                    required property string detail
                    required property int col
                    required property int row
                    required property bool alive
                    visible: alive
                    x: col * (width + brickGrid.brickGap)
                    y: row * (height + brickGrid.brickGap)
                    width: brickGrid.brickW
                    height: brickGrid.brickH
                    radius: Theme.shapeMedium
                    color: Theme.surfaceContainerHigh
                    border.color: Theme.outlineVariant
                    border.width: 1
                    Column {
                        anchors.centerIn: parent
                        spacing: 1
                        CarText {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: name
                            fontPixelSize: Theme.fontNote
                            heading: true
                        }
                        CarText {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: detail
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
            objectName: "creditsBreakoutBall"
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
                CarButton {
                    objectName: "creditsBreakoutShowCredits"
                    compact: true
                    iconName: "info"
                    text: I18n.t("查看致谢")
                    onClicked: root.opened = false
                }
                CarText {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: I18n.t("依赖打砖块")
                    fontPixelSize: Theme.fontNote
                    heading: true
                    elide: Text.ElideRight
                }
                CarText {
                    objectName: "creditsBreakoutLeft"
                    text: root.brickCount + " " + I18n.t("块")
                    fontPixelSize: Theme.fontCaption
                    subdued: true
                }
                CarText {
                    text: (root.groups && root.groups.length > 0
                           ? (root.level < root.groups.length ? (root.level + 1) + "/" + root.groups.length : root.groups.length + "/" + root.groups.length)
                           : "0/0")
                    fontPixelSize: Theme.fontCaption
                    subdued: true
                }
                CarButton {
                    objectName: "creditsBreakoutLaunch"
                    compact: true
                    iconName: root.ballRunning ? "pause" : "play_arrow"
                    text: root.ballRunning ? I18n.t("暂停") : I18n.t("发球")
                    onClicked: root.ballRunning ? root.pauseBall() : root.launch()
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
        id: bootTimer
        interval: 16; repeat: false
        onTriggered: {
            if (!root.opened) return
            if (board.width <= 0) { bootTimer.restart(); return }
            root.rebuildBricks()
        }
    }

    Timer {
        id: autoLaunch
        interval: 650; repeat: false
        onTriggered: if (root.opened && !root.finished) root.launch()
    }

    Timer {
        id: physics
        interval: 16; repeat: true; running: false
        onTriggered: root.step()
    }

    // 通关层
    // 单关通关弹窗：显示这一关是哪一组、下一关叫什么，点按钮才推进。
    Loader {
        objectName: "creditsBreakoutLevelWin"
        anchors.fill: parent
        z: 90
        active: root.levelCleared
        sourceComponent: Rectangle {
            color: "#f00a1119"
            ColumnLayout {
                anchors.centerIn: parent
                spacing: Theme.gap
                CarText {
                    Layout.alignment: Qt.AlignHCenter
                    text: (root.level + 1) + " " + I18n.t("关已通关")
                    fontPixelSize: Theme.fontDisplay
                    heading: true
                }
                CarText {
                    Layout.alignment: Qt.AlignHCenter
                    visible: root.nextGroupName !== ""
                    text: I18n.t("下一关：") + root.nextGroupName
                    fontPixelSize: Theme.fontNote
                    subdued: true
                }
                CarButton {
                    objectName: "creditsBreakoutNextLevel"
                    Layout.alignment: Qt.AlignHCenter
                    compact: true
                    iconName: "arrow_forward"
                    text: I18n.t("下一关")
                    onClicked: root.advanceLevel()
                }
            }
        }
    }

    // 用 Loader 而不是 visible 绑定：实测 visible: root.finished 与命令式赋值
    // 在这份组件里都不生效（finished=true 却不显示）。Loader 的 active 变化会
    // 真的创建/销毁对象，不依赖任何属性绑定刷新。
    Loader {
        objectName: "creditsBreakoutWin"
        anchors.fill: parent
        z: 100
        active: root.finished
        sourceComponent: Rectangle {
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
                RowLayout {
                    Layout.alignment: Qt.AlignHCenter
                    spacing: Theme.gap / 2
                    CarButton {
                        objectName: "creditsBreakoutOpenCredits"
                        compact: true
                        iconName: "info"
                        text: I18n.t("查看完整致谢")
                        onClicked: root.opened = false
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
    }

}
