# Pi Terminal 设置界面设计系统

> 2026-12-04 审计后修订：见文末变更记录

**版本 1.5 · 2026-12-09**

本文档取代此前的 `settings-density-spec.md` 与 `settings-ui-spec.md`。两份旧文档已删除，
其中的数值（15/16px 字阶、24px 行图标、72px 带描述行高）与现在的实现不符。

外部参考 `material-design-3-reference.md` 保留：它记录的是 M3 原始 token，不是本项目的规则。

---

## 0. 这份文档给谁看

给要动设置界面的人（包括 AI）。它同时是一份**规则**和一份**避坑清单**：
最后一节「常见错误」里每一条都是真踩过的，改之前先扫一眼。

规则是硬的。遇到实现和规则冲突，先按规则改；确实要破例，在 PR 描述里写清理由。

---

## 1. 设计语言

**一句话**：一块深色海面，上面浮着几层半透明玻璃；所有信息按「块 → 行 → 状态」三级排布，
手指够得着、眼睛扫得动。

| 原则 | 具体含义 |
|---|---|
| 触屏优先 | 1024×600 电阻/电容屏，热区最小 48×48；不靠 hover 表达任何状态 |
| 层级靠字重与颜色 | 不靠字号拉开差距；最小的字也不低于 14px |
| 状态是数据，不是句子 | 一切「正常 / 已连接 / 3 台」进右侧 `value`，绝不写成标题下面的灰小字 |
| 一个动作一个位置 | 同类动作（保存、新增、删除、展开、确认）在全站同一个位置、同一个图形 |
| 图标不装饰 | 图标必须能一眼读出语义，读不出就留白 |
| 不留半成品 | 同一列表里不允许「一半有图标一半没有」 |

深色是唯一主题，强调色 `#85deff`（青），危险色 `#ffb4ab`，警告色 `#ffdaa0`。

---

## 2. 结构：三层

```
SettingsPage                      ← 分类导航（左栏）+ 顶栏分段 + 内容区
  ├─ SettingsPane                 ← 左栏 16 个分类
  ├─ 顶栏药丸（SettingsPage 自己画）
  └─ 页面（Loader 按 currentIndex 装载）
       ├─ SettingsSection         ← 卡外小标题 + 圆角卡片
       │    ├─ SettingsRow       ← 一行：左图标 + 标题 + 状态值 + 右侧控件槽
       │    └─ …
       └─ SettingsHint            ← 卡片外的一句后果说明
```

### 2.1 16 个分类

> **顺序即索引**：`SettingsPage.defaultCategories`、`Main.settingsCategoryKeys`、
> 审计入口的 `--preview-panel settings-sub-<key>` 三处必须同序同长。
> 这个坑踩过两次（漏 `data`、漏 `battery`），错一位后面全部落到隔壁分类。

| # | 分类 | key | 图标 | 分段 |
|---|---|---|---|---|
| 0 | 网络 | network | `s_wifi` | WiFi / 联网权限 / 热点 / 边与云 |
| 1 | 蓝牙连接 | bluetooth | `s_bluetooth` | —（单页：适配器 / 扫描 / 已知设备 / 配对助手 / profile） |
| 2 | 显示 | display | `s_display_settings` | 界面比例 / 大字号 / 语言 |
| 3 | 个性化 | personal | `s_palette` | 导航 / 壁纸与不透明度 / 动画 / **颜色** |
| 4 | 声音 | sound | `s_volume` | 音量 / 语音播报 / 音色 |
| 5 | 时间 | time | `s_schedule` | 校时 / 报时 |
| 6 | 天气 | weather | `s_cloud` | 数据源 / 接口 |
| 7 | 浏览器 | browser | `s_language` | 偏好 / 过滤 / Cookie |
| 8 | 用户 | user | `s_manage_accounts` | 我的账户 / 安全 / 其他用户 / 高级 |
| 9 | 智能建议 | advice | `s_psychology` | 模型 / 播报 / 出网 / 云端 / 运行状态 |
| 10 | 安全 | security | `s_shield` | 锁屏 / 联网权限 |
| 11 | 数据 | data | `s_database` | 保留期限 / 用户数据 / 建议数据 |
| 12 | 开发者 | developer | `s_code` | Performance / Diagnostics / State / Logs / Safety |
| 13 | 电池 | battery | `s_battery_low` | 概览 / 提醒 |
| 14 | 设备与模块 | devices | `s_extension` | 模块 / 配对 / 绑定 / 诊断 |
| 15 | 关于本机 | about | `s_info` | 本机 / 设备信息 / 软件与更新 |

「蓝牙连接」页的后端、配对助手权限与 profile 边界见
[bluetooth-settings.md](bluetooth-settings.md)；它排在「网络」之后，左栏短名
「蓝牙」。

访客（guest）只看到「设备与模块」一个分类。该分类在左栏显示短名「设备」（`shortTitle`），
其余分类用完整 title。

### 2.2 三套导航模式

| 模式 | 形态 | 持久化值 |
|---|---|---|
| `split` | 左栏分类 + 右栏内容 | `split` |
| `list` | 全屏一列分类行，点进滑入内容 | `list` |
| `card` | 全屏两列分类卡片，每行两块 | `card` |

后两者是同一层的两种总览排布，共用「总览 → 滑入详情」那套结构（`overviewMode`），
只是排布不同。代码里判断「现在是不是总览层」一律用 `overviewMode`，
不要再拿 `listMode` 当同义词——加第三种布局时那两个分支就会漏掉。

**卡片总览规格**（`layoutMode === "card"`）：

| 项 | 值 | 说明 |
|---|---|---|
| 列数 | 2 | 固定，不随宽度变；1024 下每卡约 490 宽 |
| 卡片高 | 104（`cardRowHeight`） | 一屏看得到 4 行 8 个分类 |
| 圆角 | `shapeLarge` 16 | 卡片级容器，不用行级的 `shapeMedium` |
| 图标 | 32 | 列表模式的分类图标是 28；104 高的卡里 28 显小，32 是折中 |
| 标题 | `body` 18 | 与列表模式一致 |
| 摘要 | `fontDesc` 17 + `descShort` | 卡片专用短摘要（4–6 字）。列表模式仍用 `desc`，两套文案分开维护 |
| 奇数张 | 保持半宽，右边留白 | 卡片尺寸一致比填满重要；访客只有 1 个分类也是半宽 |

持久化键：

- `layout/settings-mode`（`split` / `list` / `card`）
- `layout/settings-row`（只影响 `list`；`split` 与 `card` 下置灰）
- `layout/settings-pane`（只影响 `split`；`list` 与 `card` 下置灰）

导航模式归「个性化 → 导航」管。

### 2.3 分段三件套

页面**只暴露内容**，分段按钮由 `SettingsPage` 顶栏渲染。页面必须提供：

```qml
readonly property var segments: [
    { key:"prefs", title:I18n.t("偏好"), icon:"s_language", component: prefsSegment }
]
property alias currentIndex: segmented.currentIndex
signal segmentActivated(int index)
```

页面里**不得再有**：`Flickable`、`RightSlidePage`、返回键、页内大标题、外层底板、
带 `clip` 的包裹层。滚动归 `SettingsPage`。

根是 `Item` 时要写 `implicitHeight: segmented.implicitHeight`；`ColumnLayout` 根天然有。

---

## 3. 字阶与尺寸

### 3.1 字阶（唯一允许的四档）

| 用途 | 常量 | 逻辑像素 | 字重 | 颜色 |
|---|---|---|---|---|
| 分组标题 | `Theme.fontGroup` | 20 | DemiBold | `onSurfaceVariant` |
| 行标题 / 正文 | `Theme.body` | 18 | Normal | `foreground` |
| 状态值 | `Theme.fontState` | 18 | Normal | 见 §4 |
| 说明文字 | `Theme.fontDesc` | 17 | Normal | `onSurfaceVariant` |

- **任何小于 14px 的设置界面文字都不允许**，包括 `fontCaption`(12)、`fontLabel`(14)。
- 这四档只约束设置界面。应用页（音乐/时间/天气/视频等）继续用
  `fontLabel / fontNote / fontStrong / fontDisplay / fontWheel`；两套 token
  不要交叉引用，新增页面先判断归属。
- 分组标题用 `SettingsSection { title }` 自动套；行标题用 `SettingsRow { title }`，
  不要自己设 `fontPixelSize`。
- `Theme.scaleFactor` 在 1024×600 上等效 0.75：`gap` 实为 12、`hit` 实为 48。

### 3.2 尺寸

| 项 | 值 | 说明 |
|---|---|---|
| 行高 | 56（有 `description` 时 64） | `SettingsRow.rowHeight`，不要外部覆盖 |
| 触控热区 | 48×48 | `Theme.hit`，行尾动作、图标按钮一律照此 |
| 行首图标 | 18 | `SettingsRow` 内置 |
| 行尾动作图标 | 22 | `SettingsRowAction.glyphSize` |
| 分组标题右侧图标 | 20（40×40 热区） | `SettingsSection.trailingIcon` |
| 分类图标 | 24 | `SettingsPane` |
| 顶栏药丸图标 | 16 | `SettingsPage` |
| 圆角 | `shapeLarge` 16（卡片）/ `shapeMedium` 12（输入框）/ `shapeFull` 胶囊 | |
| 行分隔线 | 1px `outlineVariant` @ 60% | 行间 `showDivider: true` |

---

## 4. 颜色语义

| 语义 | 颜色 |
|---|---|
| 正常 / 中性 | `Theme.foreground` |
| 需要留意（未就绪、被策略限制） | `Theme.warning` |
| 失败 / 危险 / 已断开 | `Theme.danger` |
| 成功 / 已连接 | `Theme.foreground`（**不要用绿色**，主题里没有语义绿） |
| 禁用 | `Theme.outlineVariant` / `Theme.disabledSurface` |
| 强调（选中、当前项） | `Theme.accent` |
| 助手/品牌位 | `Theme.pastel`（薄荷绿，只此一处） |

不要用灰字表达「状态不重要」。不重要就不该显示。

---

## 5. 图标体系

### 5.1 来源与许可

- **Lucide Icons**，ISC 许可，锁 `lucide-static v1.86.0`。
- 文件头固定两行注释：

```svg
<!-- Lucide Icons (ISC); color written for terminal theme. -->
<!-- @license lucide-static v1.86.0 - ISC -->
```

- 规格：`viewBox="0 0 24 24"`、`fill="none"`、`stroke="#ffffff"`、`stroke-width="2"`、
  圆头圆角（`stroke-linecap/linejoin="round"`）。
- 旧的 Material Symbols 只在不带 `s_` 前缀的场景使用（底栏、通知横幅）。

### 5.2 路径与注册

`s_` 前缀是两套图标的分界：

| 前缀 | 运行时路径 |
|---|---|
| `s_xxx` | `:/icons/settings/light/s_xxx.svg` → 缺则 `dark/` → 再缺回退 `s_info` |
| 其它 | `:/icons/material/…` → 缺则回退 `extension` |

**明暗两套文件内容完全相同**（由 `SystemTools::tintedIcon` 在运行时替换 `stroke` 颜色），
所以新增图标要往 `qml/icons/settings/{light,dark}/` 各放一份同名文件。

新图标必须同时登记进 `MaterialIcon.qml` 的 `available` 数组，否则渲染成拼图占位。

### 5.3 尺寸

行首 18、行尾动作 22、分组标题右侧 20、分类 24、顶栏药丸 16、通知 20。缩放时随 `Theme.icon` 走。

### 5.4 硬规则

1. **不装饰、着色**：图标统一 `onSurfaceVariant` 灰蓝。危险操作**也不染红**——
   破坏性靠「行内二次确认 + 行标题 danger 色」保护，不靠图标颜色恐吓。
2. **禁用即变灰**：`SettingsRowAction` 禁用时 `outlineVariant`；`IconButton` 没有这个能力，
   所以行内动作一律用 `SettingsRowAction`，不要用 `IconButton`。
3. **语义读不出就留白**：`iconName: ""` 优于一个看不懂的图形。
4. **不留半成品**：同一列表里每行都要有图标，不允许一半空白。
5. 禁用图标清单（表达不了业务含义）：`s_circuit_board`（像方框）、`s_psychology`（像 i）、
   `s_settings`（齿轮被当成"高级"）、`s_sync`（被当成"数据"）。

### 5.5 本轮新增的图标

| 图标 | Lucide 名 | 用在哪 |
|---|---|---|
| `s_cookie` | cookie | Cookie 偏好行、Cookie 段图标、Cookie 列表 |
| `s_filter` | filter | 广告过滤行、过滤段图标 |
| `s_share` | share-2 | 允许第三方 Cookie |
| `s_tab` | app-window | 后台打开新标签 |
| `s_volume_off` | volume-x | 静音态（与 `s_volume` 成对） |
| `s_moon` | moon | 夜间建议（替代日出/铃铛） |
| `s_eye` / `s_eye_off` | eye / eye-off | 忽略/恢复建议 |
| `s_add` / `s_remove` | plus / minus | 行尾新增、音量加减 |
| `s_bluetooth` / `s_bluetooth_off` | bluetooth / bluetooth-off | 分类图标、适配器与设备行、蓝牙不可用态 |

---

## 6. 组件规范

### 6.1 SettingsSection

```qml
SettingsSection {
    title: I18n.t("订阅规则")
    iconName: ""                       // 可选，16px
    titleClickable: false              // 彩蛋入口，点标题
    trailingText: ""                   // 标题行右侧文字
    trailingColor: Theme.foreground
    trailingIcon: ""                   // 标题行右侧图标（40×40 热区）
    trailingIconRotation: 0            // 折叠箭头：0 收起（指向右）/ 90 展开（指向下）
    trailingEnabled: true
    onTrailingClicked: {}
}
```

标题行高度：有 trailing 时 48，否则 26；`title` 为空则整行隐藏。
标题用 `fontGroup` DemiBold + `onSurfaceVariant`。

### 6.2 SettingsRow（最重要）

```qml
SettingsRow {
    title: "主页网址"
    iconName: "s_language"
    description: ""                    // 只放「改了会怎样」，≤12 字
    value: "65%"                       // 状态值，靠右
    valueColor: Theme.foreground
    showDivider: true
    danger: false
    // 右侧控件槽 = 默认属性，子项直接写
    SettingsRowAction { … }
    Switch { … }
}
```

**控件槽宽度算法**：只累加**可见子项**的 `max(width, implicitWidth)`，然后整体贴右。
不要用 `childrenRect`——它会把不可见的 `Row` 也算进去（实测某行按钮因此偏左 66px）。

后果：行尾控件右边缘永远与上下行对齐。二次确认直接平铺两个子项用 `visible` 切换，
**不要再包一层 Row 做宽度控制**（宽度可以用 Row 包，但 Row 本身也要 `visible` 绑定）。

### 6.3 SettingsRowAction（行尾纯图标动作）

```qml
SettingsRowAction {
    iconName: "s_save"
    label: I18n.t("保存")              // 只进无障碍，不上屏
    enabled: text.length > 0           // 禁用自动变灰
    color: Theme.onSurfaceVariant      // 默认值
    danger: false                      // 一般不用
    highlight: false                   // 短暂反馈时压过禁用灰
    glyphSize: 22
    glyphRotation: 0                   // 同一个箭头表达展开/收起
    onClicked: {}
}
```

48×48 热区。**设置行里的动作优先用它**，而不是 `IconButton`（后者禁用没有任何视觉变化）。

### 6.4 SettingsPopupSelect（下拉选择）

```qml
SettingsPopupSelect {
    options: [ { label: "1 分钟" }, { label: "5 分钟" } ]
    currentIndex: 2
    label: I18n.t("自动锁屏")           // 无障碍
    onActivated: function(index) {}
}
```

- 行内显示「当前值 + 下箭头」，点击弹出圆角浮层，**当前项右侧打勾**。
- 点选立即生效并关闭，不引入确认步骤。
- 位置在 `aboutToShow` 时现算（`mapToItem` 不是响应式的，写成绑定只会算一次）。
- 不用 `ComboBox`：Material 的弹层皮肤与本项目卡片不是一套，且它是整行反色高亮而非打勾。

**何时用**：选项 **超过 3 个**时必须改用它；≤3 个保留平铺胶囊（直选更快）。

### 6.5 其它

| 组件 | 用途 | 注意 |
|---|---|---|
| `SettingsHint` | 卡片外一句后果说明 | 只在后果不直观时出现 |
| `CarField` | 输入框 | 点一下发 `keyboardRequested`，不要监听 `activeFocusChanged` |
| `CarButton` | 胶囊按钮 | `compact` 视觉 36 / 控件 48；只用于选项与表单提交 |
| `IconButton` | 页面级图标按钮 | 64 固定宽；**禁用不变灰**，行内别用 |
| `MaterialIcon` | 画图标 | 未登记的名字回退拼图 |

### 6.6 性能监控浮层

全局 HUD，不在设置页里，但开关在「开发者 → Runtime → Performance」。

| 项 | 值 |
|---|---|
| 组件 | `PerformanceOverlay.qml`（显示）+ `src/ui/PerformanceMonitor.{h,cpp}`（采样） |
| 位置 | 四档：左上 / 右上 / 左下 / 右下，默认左上 |
| 尺寸 | 两档：Small（13px）/ Large（17px） |
| 持久化 | 设备级 QSettings：`dev/perfMonitor`、`dev/perfMonitorCorner`、`dev/perfMonitorSize` |
| 层级 | `z: 60000`，压在锁屏与键盘之上（设置页里也看得见） |
| 触摸 | 无 `MouseArea` + 根 `enabled: false`，**完全穿透**，压住按钮也不影响操作 |

**刷新频率不是随便定的**：

- CPU 占用 / CPU 频率 / 内存：**1 秒**。全是读 `/proc`、`/sys` 小文件，开销微秒级。
- GPU 频率：**5 秒**。树莓派上只能 `fork` 一次 `vcgencmd measure_clock core`（5–15ms），
  1 秒一刷就是一个核的 1%，和「极其轻量」冲突。

**GPU 数据只有频率，没有占用率**。树莓派任何一代都没有公开的 GPU 占用接口，
Pi 4 也没有。不要为了填满三行去伪造一个数字，也不要留 `—` 占位——
读不到就不显示那一行。

**双平台探测**（构造时一次，命中后缓存路径）：

| 平台 | 判据 | 来源 |
|---|---|---|
| 树莓派 | `/proc/device-tree/model` 含 Raspberry | `vcgencmd measure_clock core` |
| Intel 集显 | `/sys/class/drm/card*/gt_cur_freq_mhz` | 直接读 |
| AMD 集显 | `/sys/class/drm/card*/device/hwmon/hwmon*/freq1_input` | 读 Hz 除以 1e6 |
| 都没有 | — | 隐藏 GPU 行 |

**预算与实测**：常驻内存 < 500KB，平均 CPU < 0.5%。实测 x86 开发机主界面
CPU 由 3.6–3.7% 升到 3.9–4.0%（**+0.3%**）；RSS 差值落在启动抖动（±2.7MB）内，
组件规模本身是 1 个 `Rectangle` + 6 个 `Text`。

**关闭时零开销**：`setEnabled(false)` 会 `stop()` 两个定时器，采样函数开头还有
`if (!enabled_) return` 兜底。这是这个功能能叫「极其轻量」的前提。

### 6.7 SettingsGroup 与 SettingsSection 的边界

`SettingsSection` 是设置页唯一的分组组件，**新代码只用它**。

`SettingsGroup` 是旧组件，现状（2026-12 复核）：

- **产品页面里已经没有实例化点**：`LockSettings` 已删除；`VoiceSettings`、
  `NetworkPermissionsPage` 已迁移成 `SettingsSection`；`TimePane` 是自建副本、
  不依赖它，且已改成 `flat` 看板形态（不画卡片底板）。
- 文件仍在 `CMakeLists.txt` 的 `UI_QML_FILES` 里，唯一引用是
  `tests/pet_manager_test.cpp` 的标题连点用例（保留它是为了继续覆盖那套
  5 击/2 秒窗口的计数逻辑）。
- 因此它现在的定位是**待删除的历史组件**：不要在新页面里用它；真要动它，
  先确认那个测试的去向（彩蛋计数逻辑已经复制进 `PersonalizationSettingsPage.registerTitleTap()`，
  迁移测试是删掉它的前置条件）。

迁移一个页面时只换外壳，不改行内容与交互；两者能力差异（折叠等）在迁移时一并确认。

---

## 7. 交互硬性规则

这些规则来自实际使用反馈，逐条都有代价：

1. **按钮不能用的时候直接变灰**，不要写「暂不可用，因为…」。
2. **有开关的行不再显示状态**。`Switch` 本身就是状态；只有两个例外保留 `value`：
   订阅行的 URL（那是内容）、非管理员看到的能力为「已授予/未授予」（那是权限而非开关态）。
3. **选项超过 3 个改成下拉**；≤3 个保留胶囊。
4. **表单主提交保留文字**（创建用户、保存读数、配对此边、提交配对码、绑定、Pair）。
   图标表达不出这些动词。
5. **确定 / 取消一律用图标**（`s_check` / `s_close`）。
6. **保存要有反馈**：成功后图标切成 `s_check` + `pastel` 约 1 秒再复原。
7. **破坏性操作不着红图标**，靠行内二次确认；确认行的标题与警告图标走 `danger`。
8. **节级操作放分组标题行右侧**（`SettingsSection.trailingIcon`），例如「可用网络」的刷新。
9. **行尾动作统一 48×48**，与上下行排成一条竖线。
10. **弹层位置**：下拉贴触发控件下方右对齐；模态选择器居中 + dim。
11. **页内不出现文字按钮**：这是终态目标——除表单提交外，设置页不应再有 `CarButton`。
12. **折叠只收下游**（2026-12-09）：开关关掉后收起它控制的子项；**并列开关不得被埋**——
    「自动播报」关掉只收「间隔」「级别」，不能把不依赖它的「手动提建议后播报」一起折进去。
    折叠态必须留摘要，且摘要走 `value`（§1：状态是数据不是句子），不许写成标题下的灰小字。
    手动折叠状态持久化；拨对应开关把它重置回派生值（开→展开，关→收起），之后仍可手改。
13. **折叠箭头的位置**：行级折叠用 `SettingsRowAction` + `glyphRotation`（图标 `s_chevron_right`，
    收起 0° / 展开 90°）；卡片级折叠用 `SettingsSection.trailingIcon` + `trailingIconRotation`。
    卡片标题行一旦有 trailing 就固定 48 高，展开时也保留箭头，不要让它随折叠态忽高忽低。

---

## 8. 文案规则

1. 标题用**名词**（订阅地址、Cookie 数据、自定义引擎），不用动词短语（新增订阅、添加 Cookie）。
   加号图标已经表达「添加」，标题只说明「这是什么」。
2. 一行标题 +（可选）一句 ≤12 字后果。删掉解释原理、罗列步骤、复述控件的句子。
3. 状态不写进句子，写进 `value`。
4. 数值带单位（`65%`、`15 分钟`、`365 天`）。
5. 开发者分类**全部英文**（分段名、行标题、状态值、按钮、提示）；其余分类中文。
6. 英文模式下缺翻译键会回落中文，新增文案必须同时补 `I18n.qml`。

### 8.7 英文模式自查

改完文案先跑扫描，别靠肉眼：

```bash
python3 /tmp/scan_qml.py qml/*.qml        # 输出 {missing:[], hard:[]}
```

- `missing`：走了 `I18n.t` 但字典缺键 —— **必须为 0**
- `hard`：硬编码中文 —— 逐条判断，正则/协议字段/演示数据/用户数据不算漏译

两条硬规则：

1. **整句优先**。`t()` 在精确命中之后还有一层「长度降序子串替换」兜底，
   它会拿词表里的短词去替换句子内部，所以整句没词条时不会干净地露出中文，
   而是变成「已选 2 people」这种混排 —— 比纯中文更难读。新文案一律补整句。
2. **不要用 `qsTr()`**。项目没有 lrelease / `.qm` 流程，`qsTr()` 在英文模式下
   永远返回中文。界面文案只有 `I18n.t()` 一条路，C++ 侧对应 `i18n::t()`
   （词表在 `src/i18n/Translations.cpp`，与 QML 措辞必须一致）。

---

## 9. 迁移史

| 原位置 | 现位置 | 时间 |
|---|---|---|
| 连接管理（独立路由）+ 连接设置页 | 设置 → 设备与模块（合并为 4 段） | 2026-12 |
| 浏览器三个滑入子页 | 浏览器分类单页三段 | 2026-12 |
| 关于本机单页 | 本机 / 设备信息 / 软件与更新 三段 | 2026-12 |
| 时间 → 表盘 | 个性化 → 颜色（块标题「表盘」） | 2026-12-04 |
| 主页/浏览器/声音的平铺选项 | 下拉或图标 | 2026-12-04 |

迁移时**状态与持久化不动**，只搬 UI。信号在新位置必须重新接线（漏接过两次：
壁纸入口、表盘配色，都是点了静默失败）。

---

## 10. 验证

改完设置界面必须跑：

```bash
cd pi_terminal && source scripts/env.sh
cmake --build build-x86 --parallel 8

cd build-x86
ctest -L interface --output-on-failure          # 必须 9/9（数量以 CMakeLists 里 LABELS "interface" 为准）
ctest -R "ui_responsive_touch|ui_highdpi_touch" --output-on-failure
```

2026-12-05 修复后的实测结果（详见 `docs/known-issues.md` #9）：

- `ui_responsive_touch` 与 `ui_highdpi_touch` **都是 Passed**，这两条现在是**绿基线**；
- 每个用例输出 `64 layout cases; 0 errors; 0 skipped`，截图 45 / 48 张；
- 原失败原因不是键盘坏了，而是审计时序：页内链接触摸用例把 fixture 标签导航到不可达地址，
  软键盘探针在同一个标签上跑，字符投递前标签已被换掉。修法是在 `GuiAudit.cpp`
  的键盘探针前重新灌回 fixture 并等 `url` 回到 `data:text/html`。

**改完 QML 必须保持绿**；红了要查，不要当「历来如此」跳过，也不接受新增错误。
（同一次 `ctest` 里的 `runtime_models_state_files` 仍是既有失败，与本文件无关，见 `docs/known-issues.md` #10。）

视觉核对用内置截图（Xvfb 下 xdotool 可能送不进点击，必要时临时改默认分段，抓完立刻回滚）：

```bash
DISPLAY=:0 XDG_CONFIG_HOME=/tmp/uiprof/config … \
  ./build-x86/orange_pi_terminal --window-size 1024x600 \
  --preview-page 4 --preview-settings <分类下标> --screenshot /tmp/x.png
```

运行日志里不允许出现 `ReferenceError` / `TypeError` / `Cannot assign`。

---

## 11. 第三方资源与协作方法

### 11.1 设计资源

| 资源 | 版本 | 许可以及用途 |
|---|---|---|
| Lucide Icons | `lucide-static` v1.86.0 | ISC；设置界面全部 `s_` 图标 |
| Material Design 3 tokens | material-components-web v34.0.21 | Apache-2.0；形状/动效/颜色分档 |
| Material Symbols | 旧图标集 | 底栏、通知横幅等非设置场景 |

M3 的落地差异见 `material-design-3-reference.md`。

### 11.2 协作方法

改设置界面之前先**拷问需求**（`grilling` skill）：把设计树按轮次展开，每一轮只问
「前置条件已定」的那批问题，每条附推荐答案，等用户拍板再动手。

本轮沉淀下来的问题模板：

- 这个动作放哪个位置？（行左 / 行右 / 分组标题行右）
- 禁用态怎么表达？（变灰 / 不显示 / 文字说明）
- 选项超过 3 个要不要收成下拉？
- 状态文字和控件是否重复？（有开关就别再写状态）
- 破坏性操作靠什么保护？（确认弹层 / 行内确认 / 红色图标）

还有一个反复出现的坑：**「搬 UI」不等于「搬连接」**。搬完必须实际点一遍，
或者至少确认新位置的 `onXxxRequested` 已经在宿主接上。本项目为此踩过四次：
壁纸入口、表盘配色、**关于本机改名**、**开发者页的桥板输入框**——后两次都是新页面把
`signal` 暴露出来了，但宿主实例上没写 `onXxx`，点保存后界面不动、日志也不报错。

---

## 12. 常见错误

| 症状 | 根因 | 解法 |
|---|---|---|
| 点了没反应、日志也没错 | `onClicked` 调了一个**不存在**的函数（QML 静默失败） | 补函数，或改发信号由宿主接 |
| 弹层第二次打不开 | 页面里给 `open` 赋值，打断了宿主绑定 | 只发信号，不改绑定属性 |
| 行尾按钮比上下行偏左 | 用了不可见的 `Row` 包二次确认，被算进槽宽 | 平铺子项，用 `visible` 切换 |
| 行首图标位置不齐 | 自己画图标，没走 `SettingsRow` | 用 `SettingsRow.iconName` |
| 下拉弹在左上角 | `mapToItem` 写成了属性绑定 | 改到 `aboutToShow` 里现算 |
| 下拉文字被省略 | 隐式宽度少算内边距 | `implicitWidth` 里带上左右 margin + 箭头宽 |
| 图标变成拼图 | 新图标没登记 `available` | 补 `MaterialIcon.available` + 双份 svg |
| 中文文案在英文模式显示中文 | 没补 `I18n.words` | 补词条（见 §8.7 的扫描脚本） |
| 英文模式「一半英文一半中文」 | 整句没进字典，`t()` 的**子串替换兜底**把句子拆着替换了（如「已选 2 人」→「已选 2 people」） | 补整句词条，别依赖替换 |
| 某页英文模式下永远是中文 | 用了 `qsTr()`，但项目没有 lrelease 流程、没有 `.qm` 文件 | 一律改 `I18n.t()` |
| 新页面里发信号后宿主毫无反应、日志无报错 | 宿主实例上没写 `onXxx`（页面有 `signal xxxRequested`，但 `Main.qml`/上级页只实例化没接线） | 在宿主实例上补 `onXxxRequested: …`；搬页/改名后立刻点一遍。真实案例：关于本机改名、开发者页桥板输入框 |
| 打开某个设置分类就报 `binding loop` | `SettingsPage.qml:360-362` 的 Loader 用 `item.implicitHeight` 绑高度，页面又反向依赖 Loader/父高度（填充型页面最易触发） | 页面根不要绑定 `parent.height`；填充型页面让 `implicitHeight` 为 0，由 Loader 的 `Math.max(content.height, Theme.hit * 4)` 兜底 |

---

## 13. 变更记录

| 版本 | 日期 | 变更 |
|---|---|---|
| 1.0 | 2026-12-04 | 首版：整合两轮设置界面重做（13 分类、组件 API、交互硬规则、迁移史、避坑清单），取代 `settings-density-spec.md` 与 `settings-ui-spec.md` |
| 1.1 | 2026-12-04 | 新增 §6.6 性能监控浮层：位置四档/两档尺寸、GPU 双平台探测与降频策略、触摸穿透、关闭零定时器 |
| 1.2 | 2026-12-04 | 按实现校正：显示分段为「界面比例 / 大字号」，声音分段为「音量 / 语音播报 / 音色」；§10 改写为当前两个 UI 测试 FAILED 的事实（不再写「1 个已知错误」）；§11.2/§12 补「宿主没接 `onXxx`」与 Loader 高度 `binding loop` 两条真实踩坑 |
| 1.3 | 2026-12-04 | 补两套分组组件的边界说明 |
| 1.4 | 2026-12-09 | 新增折叠能力：`SettingsSection.trailingIconRotation`；§7 补第 12 条（折叠只收下游、并列开关不许埋、摘要进 value、手动态持久化并在拨开关时重置）与第 13 条（行级用 `SettingsRowAction.glyphRotation`、卡片级用 `trailingIcon`，标题行固定 48 高） |
| 1.5 | 2026-12-09 | §2.2 改为三套导航模式（`split` / `list` / `card` 两列卡片），补卡片总览规格表（列数、卡高 104、图标 32、`descShort` 短摘要、奇数张保持半宽）；分类图标统一取 `Theme.categoryAccents`，并把漏登记的 personal / sound / data / devices 四色补齐 |
| 1.6 | 2026-12-17 | 新增「蓝牙连接」分类（key `bluetooth`，位置在「网络」之后），分类数 15 → 16；补 `s_bluetooth` / `s_bluetooth_off` 图标；蓝牙页按 key 查找分类下标，不再写死数字；配对助手、D-Bus policy 与 profile 边界见 `bluetooth-settings.md` |
