# 时间（时钟 · 计时器 · 秒表 · 闹钟）

内置应用页 `section 12`，入口在首页/应用抽屉的"时间"卡片。实现分四块：
`pi_terminal/qml/TimeTools.qml`（页面 UI）、`TimeMath.js`（纯函数 + 城市目录）、
`AlarmEngine.qml`（闹钟/计时器/整点报时的运行状态）、`TimeSync.qml`（校时与城市选择），
另加设置页里的 `TimeSyncSettings.qml`（校时 / 报时两段）与 `SystemTools` 上的一对设置读写接口。
闹钟列表与表单外框复用 `TimePane.qml`：`flat: true` 时只保留标题行与正文滚动那套账，
不画卡片底板。

## 范围

| 模块 | 行为 |
| :--- | :--- |
| 时钟 | 指针钟与大数字并排：`analogClock` 在左，`HH:MM:SS` 在右（大数字固定 24 小时制）；数字下方是日期 + 星期（`Theme.fontLabel` + `ElideRight`），12 小时制时前面加「上午 / 下午」。再下一行「系统时钟，UTC+08:00」+ 喇叭图标按钮（`clockAnnounce`，`volume_up`）——点它播报当前时间（走宿主 `announce`：有中文 Qt TTS 语音就用它；没有则走系统合成，flite 中文音色或 `espeak-ng -v cmn-latn-pinyin`；系统输出被静音时自然听不到）。指针表盘随白天/夜晚变浅/变深，配色在设置「个性化 → 颜色 → 表盘」里可改（白 / 黑 / 跟随昼夜）。不再提供「数字 / 指针」二选一（`time/clock-style` 键已不再使用）。左栏下半区还有三块派生信息（全部读已有对象，不新增接口）：**今天进度条 + 「今天已过 N% · 距明天 X 小时 Y 分」**、**下一个闹钟**（时刻 + 名称 + 「N 小时后」，没有启用中的闹钟时整行隐藏）、**校时状态**（只写「校时 HH:MM」，不显示线路名；未校时显示「未校时」） |
| 世界时钟 | 宽屏时在时钟页右栏（窄页见「看板布局与滚动」）。标题行「世界时钟」+「城市 N」+ 右侧「管理城市」按钮（`timeCityEdit`）；下面一行是**真实状态**：已校时显示「已按校时结果校正，含夏令时」，否则「未校时，夏令时可能偏差一小时」（原来是写死的「夏令时未知，校时见设置」）；再往下是 3 列网格，每格左边一个迷你指针钟、右边城市名与 `HH:MM`（12 小时制带上午 / 下午）。默认 6 个城市（北京 / 东京 / 新加坡 / 伦敦 / 纽约 / 洛杉矶，即 3×2）；目录 20 个城市。点「管理城市」打开页内弹窗（与天气的地点弹层同一套观感）：上半是已选城市（带时区偏移与移除图标，最后一个删不掉），下半是目录里全部城市，点一下就增删，底部「完成」关闭。**不再有数量上限**（能选的就是目录里的 20 个城市）；`timeSync` 未接时显示「世界时钟不可用：校时模块未连接。」 |
| 计时器 | 两态。输入态：**左侧竖排** 6 个预设胶囊（1/3/5/10/15/30 分，48px 高、点得中，选中态用强调色），中间居中三个 `Tumbler`（时 / 分 / 秒，列上方各有标题，`visibleItemCount: 3`、环绕、中间一条选择带），底部居中播放图标按钮（`timerToggle`，`play_arrow`）＝开始。输入态没有独立读数，轮盘就是输入：改动后立即按显式输入重算总时长并合并写入 `time/timer-preset`。运行态：Canvas 进度环（计时中用强调色、结束后用警告色）+ 居中大数字（`timerRemaining`，`MM:SS` / `HH:MM:SS`，结束后显示「计时结束」）+ 底部暂停 / 继续（`timerPause`）与重置（`timerReset`）图标按钮；重置回到输入态。运行状态归 AlarmEngine，页面关掉也到点弹通知并语音播报 |
| 秒表 | 居中大数字（`stopwatchDisplayBox`，`MM:SS.t`，超过 1 小时带 `HH:` 前缀，按 0.1 s 刷新），下面三个等大的圆形图标按钮：开始 / 暂停 / 继续（`stopwatchToggle`，实心强调色）、计次（`stopwatchLap`，`bookmark`，淡底）、重置（`stopwatchReset`，`refresh`，淡底）；三个按钮热区都是 48，视觉圆底统一 40。下半区是固定高度的计次列表（`stopwatchLapBox`，表头「计次 / 分段 / 总计」，最新一条在最上面）；计次不限条数，列表自己滚，空列表显示「暂无计次」 |
| 闹钟 | 列表 + 右下角浮动添加按钮（`alarmAddFab`，`add`）+ **底部滑入面板**（`alarmEditPane`，圆角、标题行 + 可滚动正文 + 底部「取消 / 保存」，按需 Loader 实例化，关掉即卸载）。列表（`alarmListPane`）标题「已设置闹钟」、副标题「N/8 个已启用」，每行：`HH:MM` 时刻块、名称与「每天 / 仅一次，N秒，再响 N分」小字、启用开关、删除图标按钮；点整行打开表单并回填（编辑态标题「编辑闹钟」）；空列表显示「暂无闹钟」。最多 8 个；每天 / 仅一次；可设名称、铃声、响铃时长与再响间隔；到点弹通知横幅 + 全局响铃弹窗（停止 / 再响） |
| 整点报时 | 设置「时间 → 报时」段：开关 + 起止小时步进器（0–23，可跨午夜，含两端；起 = 止视为全天）。只在 :00:00 播报一次；闹钟响铃或再响等待期间跳过；夜间收到的建议可攒到早上第一次报时一起播 |
| 校时 | 设置「时间 → 校时」段照系统「日期和时间」的形态：自动设置日期和时间开关（默认开，启动静默校时一次、之后每 6 小时一次）、只读的日期时间和时区、自动选择校时线路开关（关掉即自定义服务器，出现地址输入框）、时间格式（24 小时 / 上午/下午）、状态行 + 立即校时、恢复内置时区（行内二次确认）。自动校时失败不弹窗，只有手动「立即校时」失败才弹设置页的模态弹窗（`timeSyncAlert`）说明原因 |

## 看板布局与滚动

整页只有一个主滚动容器：`timePage`（`Flickable`）。里面是普通 `Item` 列（`column`）：
顶部一行四个胶囊分段（时钟 / 计时器 / 秒表 / 闹钟），下面是 `mainArea` 与 `tabLoader`。
胶囊是 `Rectangle` 圆角块（高 32×uiScale，选中项 `Theme.accent` 底 + `Theme.accentInk` 字），
和天气看板的「概览 | 预报」是同一套控件语言；原先的整宽大字标签 + 左右双卡片已经删掉。

四个标签页由 `Loader` 按需实例化（`timeClockTab` / `timeTimerTab` / `timeStopwatchTab` /
`timeAlarmTab`）。时钟页在宽屏再拆成左右两块（`clockLocalPane` + `clockWorldPane`），
左栏宽 `min(页面宽 40%, 430×uiScale)`；其余三页通栏。

滚动范围由两条真实约束决定：

    flick.contentHeight: root.twoPane ? flick.height : column.height
    column.height:      root.twoPane ? flick.height : childrenRect.height

两栏时 `contentHeight` 等于视口高，整页不滚：`tabLoader` 被 `mainArea` 撑满，四个标签页的根
`Item` 也按 `tabLoader.height` 取高。不要写成 `max(视口, 内容高)`：那会把第二块顶出视口、
再被页面 `clip` 掉，末行永远看不到。

`twoPane = width >= 760 * uiScale`（760 是 1.0 倍下的设计宽度，`uiScale` 即 `Theme.scaleFactor`），
不看高度：短屏也是两栏。整页是主滚动入口；例外只有宽屏两栏下的闹钟列表：
`alarmListPane` 是 `TimePane`，两栏时 `Layout.fillHeight` + `scrollBody: true`，正文超出面板高时
由面板内部的 `Flickable` 滚（带常驻细指示条与底部渐隐）；窄页 `scrollBody: false`。

**窄页（`twoPane` 为 false）**：单列，城市区排在左栏下方，整页按 `column.height` 滚动。
窄页的高度链是显式的，改之前先看这三处（都是「普通 `Item` 隐式高恒为 0」踩过的坑）：

    mainArea.height  = tabLoader.height                    // 窄页
    tabLoader.height = item ? item.height : 0              // 窄页，取标签页真实高度
    时钟页根 height  = childrenRect.height                 // 其余三页给一屏高

- 时钟页按内容高：`clockWorldPane` 在窄页不能锚 `bottom`（否则 `clockTab.childrenRect`
  依赖自身高度成环），高度由城市网格 + 可展开的城市目录自己算。
- 计时器 / 秒表 / 闹钟是填充型页面（内部 `anchors.fill: parent`），窄页给
  `root.height - 标签行高 - 间距` 的一屏高，不按内容高算。
- 2026-12-05 之前的写法是 `height: implicitHeight`，四个页面根在窄页一律 0 高，城市网格被裁、
  整页滚不动；现在 640×600（`uiScale` 1.0 档）实测时钟页内容完整、可滚动。

`TimePane.flat: true` 是闹钟列表与表单的底板：透明背景、无圆角边框、不画头部图标圈，
内边距从一格收到半格，但标题行与正文滚动那套账保留。时钟、计时器、秒表不用 `TimePane`，
页面上没有卡片底板。

## 闹钟引擎在页面之外

`pi_terminal/qml/AlarmEngine.qml` 在 `Main.qml` 里实例化一次，**时间页关掉也照常计时**：
页面只是它的视图。引擎负责闹钟数据、1 秒 tick、响铃、再响与状态坞图标的状态。

- 响铃 = `notify()` 通知横幅 + `announce()` 语音播报 + 全局弹窗（`alarmRingDialog`，停止 / 再响）；
  弹窗由引擎持有（`parent: Overlay.overlay`），因此不在时间页也能操作。
- 铃声用 QML `MediaPlayer`；响铃时设 `loops: Infinite`，`ringSeconds` 到点由 `stopRing()` 停。
  这是终端里**第三个音源**（音乐、视频之外），播报降音只作用于音乐/视频，不会压低闹钟。
- 默认铃声是随包内置的 15 秒节选（`qrc:/ringtones/default-ringtone.mp3`），新建闹钟默认用它；
  UI 显示为「默认铃声（15 秒）」或所选文件的文件名。素材来源与授权注意见
  `pi_terminal/assets/ringtones/NOTICE.md`：原曲版权不属于本仓库，公开发布前应替换。
- 铃声来自 `SystemTools.files()` 的目录枚举——复用文件管理器的沙箱，不复制也不修改它的代码；
  只列出 mp3 / wav / m4a / ogg 四种常见格式。受沙箱限制，选择范围就是文件管理能看到的路径。
- 状态坞在键盘按钮左侧显示闹钟图标（`alarmActive: alarmEngine.hasEnabledAlarms`），全部闹钟关闭后消失；
  点击走 `openAlarms()`：打开时间页并切到闹钟页。
- 闹钟名用项目自带 `CarField` + `FloatingKeyboard`：点一下触发 `keyboardRequested()`，
  由 `Main.qml` 调 `screenKeyboard.show()`，输入法代码未改动。
- 闹钟表单的时 / 分、响铃时长与再响间隔都是 `StepperBox`：`-` / `+` 图标按钮夹一个数字框，
  **数字本身可点**——聚焦 `TextInput` 并请求内置键盘，使用 `ImhDigitsOnly` 与 `IntValidator`
  限制范围。计时器改用三个轮盘，不再有数字框。键盘只在"点数字/点输入框"时请求，
  **不跟随焦点变化**——否则键盘关闭、焦点回弹会再次触发，表现为键盘关了又开、一直循环。
- 响铃时长与再响间隔各自与自己的数字框同一行（标签 + 框 + 单位），不共用选择器。

## 持久化

以下状态写入 `QSettings`，键名统一在 `time/` 前缀下，重启终端后恢复：

| 键 | 内容 |
| :--- | :--- |
| `time/alarms` | 闹钟数组的 JSON（时间、每天/仅一次、启用、名称、铃声、响铃时长、再响间隔、片段起点） |
| `time/timer-preset` | 计时器上次的时/分/秒（400 ms 合并写入） |
| `time/api-mode` | `auto` 或 `custom` |
| `time/api-host` | 自定义校时服务器地址 |
| `time/format` | 时间格式：`24` / `12`（上午/下午） |
| `time/sync-auto` | 自动校时：`1`（默认）/ `0` |
| `time/cities` | 已选城市（IANA 时区 id 数组） |
| `time/chime` | 整点报时：`{"enabled":bool,"from":0-23,"to":0-23}` |
| `time/clock-face` | 指针表盘配色：`auto`（跟随昼夜，默认）/ `light`（白）/ `dark`（黑） |

旧的 `time/clock-style`（数字 / 指针二选一）与 `time/repeat`（新建闹钟的「每天」默认值）
已不再读写。`time/timer-preset` 读回时若总时长为 0，回到默认 5 分钟——历史上的轮盘抖动
把预设写成过 `0,0,0`，否则「开始」与「重置」都会像没反应。

三个状态拥有者（`TimeTools` / `TimeSync` / `AlarmEngine`）的 `loading*` 标志**初值都是 `true`**：
QML 在 `Component.onCompleted` 之前就会把属性初值写进属性，若那时允许持久化，默认值会先覆盖
磁盘设置、`load()` 再读回默认值，表现为"重启后设置全丢"。`storedSettingsSurviveConstruction`
把这条顺序钉住了。

计时器运行状态、秒表读数、计次列表**不持久化**（重启即清空），这是刻意的：
恢复一个"看起来还在跑"的计时器只会误导。

## 布局约定

- **标签页懒加载**：四个标签页由 `Loader` 按需实例化，同一时刻只有当前页存在。
  `tabsShowTheirOwnPage` 断言当前页对象名、高度，以及 `contentHeight − 当前页高度 < 200`。
- **数字进容器**：`StepperBox` 是 `Theme.surfaceContainerHigh` 圆角块，数字与 `-` / `+` 同框；
  闹钟行的时刻块也是同色块。计时器倒计时与秒表大数字直接排在页面上，不套容器。
- **轮盘选择带**：`Tumbler` 的选中行用 `Theme.surfaceContainerHigh` 做选择带，不另画卡片。
- **图标优先**：开始 / 暂停 / 重置 / 计次 / 添加 / 删除 / 报时这些动作用 `IconButton`，
  只显示图标（`label` 供无障碍名与悬停提示）；`CarButton` 只留给「管理城市」「默认」
  「选择铃声」「取消」「保存修改」这类需要看清文字的按钮。

`SystemTools::settingsRead/settingsWrite` 只接受 `time/` 前缀、键名 ≤96 字符、值 ≤16 KiB。
`trusted/*`（插件信任记录）与宿主偏好同在一个 QSettings 文件里，页面脚本必须够不到它们，
这条前缀白名单就是那条边界；`runtime_test` 的 `pageSettingsArePrefixScoped` 覆盖了拒绝路径。

## 闹钟面板与轮盘

- **标题行**：时间页只有闹钟相关面板用 `TimePane`，标题行只在它们上面出现
  （`flat` 下不画图标圈与底板，只有主标题与副标题）。
  主标题在左、副标题在右；主标题 + 副标题 + 间距放不下时，副标题**整条不显示**，
  而不是把主标题截成半句。
- **计时器轮盘**：`Tumbler` 三列一行，每列上方标出「时 / 分 / 秒」，`visibleItemCount: 3`、
  `wrap: true`，中间一条选择带，距离中心越远越淡。只有用户真的滚过（`moving` 且
  `currentIndex` 变化）才回写模型；甩动后 80 ms 吸附提交，布局变化后 120 ms 重新对齐，
  另有 600 ms 兜底。程序性赋值（预设、读设置、复位）期间不回写。否则「预设 5 分钟」
  会被改成乱值（真机上已复现、污染过 `time/timer-preset`，现由
  `timerWheelsDoNotChangeValuesOnTheirOwn` 守住）。
- **闹钟时间选择**：一行两列——「时」「分」两列各自「标签在上、紧凑步进器在下」
  （`StepperBox.compact`：按钮 42×uiScale、数字框 48×uiScale）。响铃时长与再响间隔各占一行，
  不挤进同一行。

## 铃声片段的 15 秒截取

自选铃声可以指定片段起点：`AlarmEngine.ringClipMs = 15000`，记录字段 `ringtoneStartMs`
（0–300000，5 秒步进，随闹钟持久化）。

- 响铃：先载入音源、`LoadedMedia` 后 seek 到起点再播；15 秒到点由 `clipTimer` 回到起点重播，
  直到 `ringSeconds` 到点。
- 试听：同样从起点播，但只播一遍，15 秒后自动停。
- 内置铃声本身就是 15 秒节选，所以「片段起点」行只在选了自定义文件时出现；
  编辑已有闹钟会把起点回填到表单。
- `ringtoneClipOffset` 覆盖：记录落盘、响铃偏移、试听偏移、5 秒步进与 0–5 分钟范围、
  内置铃声不显示该行。

## 指针表盘的白天/夜晚配色

`AnalogClock` 有一个 `daytime` 判定：`06:00–17:59` 算白天。白天盘面浅色（`#f1f4f8`）+
深色刻度与指针（`#101a26`），夜间反过来（`#0a1119` / `#e8f1ff`），切换带 400ms 过渡。
判定输入是**该表盘自己的小时数**，所以城市钟按各自城市的时间走（半夜看北京是深色、
看纽约可能是浅色）。`time/clock-face` 由 `Main.qml` 持有并持久化，设置「个性化 → 颜色 → 表盘」
里可改 白 / 黑 / 跟随昼夜（`light` / `dark` / `auto`），时间页的本地钟与城市钟共用这一份。

## 字号与 token

`CarText/CarButton.fontPixelSize` 是**像素语义**（内部按屏幕 DPI 换算成 pt），
`Theme.body/title/hero` 是 **pt 语义**（`heading` / `hero` 走后者），两套不能混用。
说明文字、城市时间与大数字读数（时钟、倒计时、秒表）走像素通道，token 是
`Theme.fontCaption`、`Theme.fontLabel`、`Theme.fontState`、`Theme.fontGroup`、
`Theme.fontStrong`、`Theme.fontWheel`（12/14/18/20/22/34 × `scaleFactor`）。步进器里的数字是
`TextInput`，走 pt（`Theme.title * 1.4`）。响应式读数用 `min(上限 × uiScale, 可用宽度 × 系数)`
的算式，并带一个下限，上限由可用宽度决定。

## 闹钟点行回填编辑

点「已设置闹钟」里的任意一行 → 打开覆盖表单并回填该条，标题变「编辑闹钟」，按钮变「保存修改 / 取消」：

- 保存走 `AlarmEngine.updateAlarm(index, record)`：**就地修改**，保留原来的启用状态；
  时刻+名称与其他条目重复时拒绝写模型并提示，仍留在编辑态。
- 取消回新建态，表单复位为默认（07:30、每天、默认铃声、30s、5min）。
- 删除正在编辑的那条 → 自动回新建态；删除它前面的条目 → 编辑编号前移一位，仍编辑同一条
  （靠引擎的 `alarmRemoved(index)`，不依赖 ListModel 的 `countChanged`）。
- 新建入口是右下角浮动按钮（`alarmAddFab`）；表单打开时浮动按钮隐藏，点遮罩或「取消」收起。

## 校时：让用户无感

校时的状态与请求都在 `TimeSync.qml`（`Main.qml` 实例化一次）。**用户不需要点「校时」**：
`autoSync` 默认开启，启动 6 秒后静默同步一次，之后每 6 小时一次；失败只更新状态行
（「尚未校时」/「上次校时未成功」），不弹窗、不打断。设置 →「时间」分类拆成「校时」「报时」
两段（`TimeSyncSettings.qml`），校时段照系统「日期和时间」的形态：

- 自动设置日期和时间（开关）+ 只读的「日期和时间」
- 自动选择校时线路（开关；关掉即自定义服务器，出现地址输入框）
- 只读的「时区」（终端不修改系统时区，如实显示本机偏移）
- 时间格式：24 小时 / 上午/下午（任务栏与首页时钟同步切换；时间页大数字固定 24 小时，
  12 小时制只给日期行加「上午 / 下午」前缀、城市钟改成 12 小时显示）
- 状态行 + 「立即校时」：手动失败才弹模态弹窗（`timeSyncAlert`，写明线路与原因），
  常规状态留在「手动校时」行的 value 里
- 恢复内置时区（危险操作，行内二次确认）

时钟页不复述校时状态或线路：城市选择就在城市网格上，点「管理城市」就地展开目录。

## 世界时钟的网络行为

默认顺序（自动模式）：`timeapi.io` → 失败整轮改用 Cloudflare（`/cdn-cgi/trace` 的 `ts` 作为 UTC 基准）。
2026-12 换源：worldtimeapi.org 长期不可用（部分网络还把它解析到 198.18.0.0/15 保留段，TLS 直接被重置），
留作线路只会让每次校时先失败一次。备用线路没有逐时区接口，按城市目录的固定偏移换算，
**夏令时期间 dst 城市可能差 1 小时**，所以它只当主力线路挂掉时的后备。
线路状态点（灰 / 绿 / 红圆点）已随设置页改版下线；常规状态只显示「上次校时 时间」或
「上次校时未成功 时间」，失败详情进弹窗。

触发：自动校时默认开（启动 6 秒后一次 + 每 6 小时一次），手动入口是设置页的「立即校时」；
打开时间页本身不发请求，网络请求只来自 TimeSync 自己的定时器与按钮。自动校时失败后按
1 / 5 / 25 分钟退避重试（最多 3 次）：启动早期网络或本地代理可能还没就绪，一次失败就等
6 小时会让界面一直挂着「上次校时未成功」。

请求规模：线路一 = 1 次 UTC 基准 + 已选城市数（默认 6 个城市时是 7 次），备用线路只有 1 次；
自定义模式 = 已选城市数。每次 8 秒看门狗。

失败时：手动失败弹设置页的模态弹窗，写明是哪条线路、什么原因、是否已切换；
若全部线路都失败，先尝试 RTC 本地时钟兜底（只读 RTC、不改系统时钟，`provider` 标
「RTC 本地时钟」），连 RTC 都没有才保留内置时区并显式报错，不写入猜测值。

**自定义服务器**（自定义模式）需要兼容 worldtimeapi.org 的返回格式：
`GET /api/timezone/<区域>` → 至少包含 `utc_offset`（"+08:00"）与 `unixtime`。
自定义模式**严格只用自定义地址**，失败不会静默改用公共接口（与项目"传输模式不回退"的既有原则一致）；
弹窗会提示可切回自动后重试。地址必须以 http:// 或 https:// 开头，否则一次请求都不发。

- 不携带 cookie、token、设备标识；不读取返回里的客户端 IP 字段。
- 上游可用性、限流与许可由服务方决定，本项目不作保证。

## 与既有功能的边界

- **不改核心链路**：主题、模糊渲染（`BlurItem`/`BlurCache`/`CachedBlur`）、连接与会话、
  媒体管线、浏览器 profile 一行未动。
- **不新建全局 UI 层**：计时结束/闹钟复用 `Main.qml` 已有的 `notify()` 通知横幅与 `announce()`
  语音播报；时间页自己的闹钟表单与铃声选择是页面内覆盖层（`Item` / `Loader`），不新建 Window/Popup 层级；
  校时失败提示是设置页的模态 `Popup`（`timeSyncAlert`），常规状态只在设置行里。
- **`Main.qml` 的接线**：实例化 `AlarmEngine` 与 `TimeSync` 各一次；持有 `timeFormat` 与
  `clockFace` 并持久化；实例化时间页并把 `notifyRequested` / `announceRequested` /
  `keyboardRequested` 接到宿主；状态坞的闹钟图标走 `openAlarms()` 打开时间页并切到闹钟页。
- **闹钟精度**：按分钟匹配，页面隐藏时定时器降到 1 Hz 仍会响；终端休眠或长时间卡顿跨过目标分钟则不补响。
- **不做系统级闹钟**：不注册 systemd timer、不改系统时间；铃声只用随包节选与
  `SystemTools.files()` 能看到的文件。提示是通知横幅 + 中文 TTS（走既有播报降音通路）。

## 验证

```sh
# 纯函数：直接执行 TimeMath.js（与页面共用同一份实现）
node pi_terminal/tests/time_math_test.cjs

# 页面与设置边界（离线，本地 HTTP 桩，不需要真实网络）
cmake -S pi_terminal -B /tmp/terminal-dev -DBUILD_TESTING=ON
cmake --build /tmp/terminal-dev --target time_tools_test runtime_test --parallel 4
ctest --test-dir /tmp/terminal-dev -R 'time_tools_page|runtime_models_state_files' --output-on-failure
```

`time_tools_test` 覆盖：页面结构与默认值（`pageStructure`：时钟已格式化、`tab` 0–3 可切且越界钳位、
默认 5 分钟、默认 6 城市）；四个标签切换后当前页对象名、高度与滚动区（`tabsShowTheirOwnPage`）；
到点结束、通知与播报、复位（`countdownRunsInTheEngine`）；改轮盘 → `timerLabel` 与引擎剩余
同时更新、轮盘 `currentIndex` 一致、运行中复位回输入值（`timerInputDrivesTheReadoutImmediately`）；
秒表计次列表行数（`lapBoxGrowsWithLaps`，断言 ListView 行数而不是容器高度）；闹钟新增、启用计数、
响铃 / 再响 / 停止与跨实例恢复（`alarmEngineOwnsAlarms`）；铃声选择复用 `SystemTools.files()`
（`ringtonePickerUsesExistingFiles`）；城市增删（无上限、至少留一个）与跨实例读回
（`citiesAreSelectableAndBounded`）；自定义模式不回退（`customServerIsStrict`）、非法地址不发请求
（`customServerNeedsAScheme`）、双接口全失败（`syncFailureIsExplicit`）；表盘昼夜配色与显式覆盖、
每个城市钟各自判定（`analogClockFollowsDayAndNight`）；铃声片段起点落盘、响铃 / 试听偏移、
5 秒步进、0–5 分钟范围与内置铃声不显示该行（`ringtoneClipOffset`）；轮盘不自己改值
（`timerWheelsDoNotChangeValuesOnTheirOwn`）；闹钟点行 → 覆盖表单回填 → 就地保存保留启用位 →
取消 → 冲突拒绝 → 删条收干净（`alarmRowEditFlow`）；断点矩阵、并排 / 堆叠与两栏下
`contentHeight == 视口高`（`twoPaneBreakpointFollowsScale`，窄页档只校验相对位置与滚动范围）；
设置分区把开关 / 线路 / 地址 / 格式 / 弹窗 / 报时写回 `TimeSync` 与 `AlarmEngine`，且新文案有英文词条
（`settingsSectionDrivesOwners`）；构造顺序不覆盖磁盘设置（`storedSettingsSurviveConstruction`）。
`runtime_test.pageSettingsArePrefixScoped` 覆盖设置接口的前缀、长度与大小上限。

**这不是实机验收。** 板端仍需按 `docs/pi-ui-regression.md` 的既有入口跑
`screenshot_regression.py`（本页已加入 `language-{zh,en}-12` 场景），并在 1024×600 实机上确认
48px 热区、触摸、TTS 实际发声与真实上游接口可用性。

## 图标

时间页用到的图标：`schedule`、`alarm`、`volume_up`、`play_arrow`、`pause`、`stop`、
`refresh`、`bookmark`、`add`、`remove`、`delete`、`close`、`folder`、`notifications`。
全部来自随包的官方 Material Icons Round 集合（`pi_terminal/qml/icons/material/{dark,light}`），
`hourglass_empty` / `av_timer` / `public` 是时间页早先版本新增的图标，仍在图标集里，
但当前页面已不再使用（`public` 由天气与联网权限页使用）。原始 URL 与 SHA256 记录在
`pi_terminal/qml/icons/material/SOURCES.json`，由 `pi_terminal/tools/fetch_material_icons.py --only ...` 生成，
运行时绝不联网取图标。
