---
name: Pi Terminal 设置界面设计
description: 改动 Multi-Function-ESP32-Pi-Terminal 的设置界面（SettingsPage 的 13 个分类、SettingsSection/SettingsRow 组件、设置页图标、行尾动作、下拉选择、文案）时使用。适用于“改设置页”“加一个设置项”“设置里的按钮改成图标”“图标看不懂”“设置页排版乱了”这类任务。动手前先读这里的硬规则，改完按末尾的命令验证。
---

# Pi Terminal 设置界面设计

> 2026-12-04 审计后修订：见文末变更记录

**版本 1.1 · 2026-12-04**｜完整规范见 `docs/design/settings-design-system.md`

---

## 什么时候用

- 往设置里加 / 改 / 删一个设置项
- 把设置页里的文字按钮改成图标
- 新增或替换设置页图标
- 设置页出现对齐、间距、文字过大过小的问题
- 把一个设置项从一个分类搬到另一个分类

---

## 30 秒硬规则

违反任意一条都会被打回：

1. **只用设计规范的四档字阶（20 / 18 / 18 / 17），任何设置界面文字不小于 17px**；
   `Theme.fontCaption`(12) / `Theme.fontLabel`(14) 在设置页是禁用项（见 `docs/design/settings-design-system.md` §3.1）。
2. **按钮不能用就变灰**，不要写「暂不可用，因为…」。
3. **有开关的行不再显示状态**（`Switch` 本身就是状态）。
4. **选项超过 3 个改 `SettingsPopupSelect`**，≤3 个保留胶囊。
5. **表单主提交保留文字**（创建、配对、绑定、保存读数）；其余动作一律图标。
6. **确定 / 取消用图标**（`s_check` / `s_close`）。
7. **图标不着色**，危险操作也不染红——靠行内二次确认保护。
8. **同一列表每行都要有图标**，不允许一半空白。
9. **行内动作一律用 `SettingsRowAction`**，不要用 `IconButton`（它禁用不变灰）。
10. **页内不出现 `Flickable` / 返回键 / 大标题**，滚动归 `SettingsPage`。

---

## 骨架

```
SettingsPage（左栏 13 分类 + 顶栏分段）
 └─ 页面（Item 或 ColumnLayout 根）
     ├─ SettingsSection { title:"分组名"; … }
     │    ├─ SettingsRow { … }
     │    └─ …
     └─ SettingsHint { text:"一句后果" }
```

页面必须暴露分段三件套：

```qml
readonly property var segments: [
    { key:"prefs", title:I18n.t("偏好"), icon:"s_language", component: prefsSegment }
]
property alias currentIndex: segmented.currentIndex
signal segmentActivated(int index)
```

页面里不许画分段按钮、不许自带滚动。

---

## 组件速查

### 一行设置

```qml
SettingsRow {
    iconName: "s_language"          // 18px，可选
    title: "主页网址"
    description: ""                 // 只放「改了会怎样」，≤12 字
    value: "65%"                    // 状态值，靠右
    valueColor: Theme.foreground    // warning / danger 按语义
    showDivider: true
    // 右侧控件槽 = 默认属性
    SettingsRowAction { … }
    Switch { … }
}
```

行高 56，有 `description` 时 64。不要外部覆盖高度。

### 行尾动作用图标

```qml
SettingsRowAction {
    iconName: "s_save"
    label: I18n.t("保存")            // 只进无障碍；本组件没有 text 属性
    enabled: hasUnsavedChange        // 换成实际条件；没有条件就删掉这一行
    glyphRotation: 0                 // 同一个箭头表达展开/收起
    onClicked: {}
}
```

48×48。禁用态是 `outlineVariant`。

### 选项超过 3 个

```qml
SettingsPopupSelect {
    options: [ { label: "1 分钟" }, { label: "5 分钟" } ]
    currentIndex: 2
    label: I18n.t("自动锁屏")
    onActivated: function(index) {}
}
```

弹出浮层、当前项打勾、点选即生效。

### 分组标题上的节级操作

```qml
SettingsSection {
    title: I18n.t("可用网络")
    trailingText: "3 个网络"
    trailingIcon: "s_refresh"
    trailingEnabled: !scanning
    onTrailingClicked: scan()
}
```

### 一句后果说明

```qml
SettingsHint {
    iconName: "s_warning"
    warning: true
    text: I18n.t("会断开已连接设备")   // ≤12 字
}
```

---

## 加一个设置项的流程

1. 想清楚它属于哪个分类、哪个分段；不确定就先问用户。
2. 选控件：
   - 开关 → `Switch`（行内不写状态）
   - 2~3 档 → 三个 / 两个 `CarButton { compact:true; checked:… }`
   - >3 档 → `SettingsPopupSelect`
   - 一次动作 → `SettingsRowAction`
   - 输入 → `CarField`，放在行下面独占一行（不要塞进行尾槽）
3. 配图标：`s_` 前缀，语义读得出；没有就新导入（双份 svg + 登记 `available`）。
4. 写文案：名词标题 +（可选）≤12 字后果；数值带单位；补 `I18n.words`。
5. **接线**：新位置的回调要在宿主 `Main.qml` 或页面里真的接上。
6. 按末尾命令验证 + 实际点一遍。

---

## 新增图标

```bash
# 1. 明暗各一份，内容相同（着色在运行时做）
qml/icons/settings/light/s_xxx.svg
qml/icons/settings/dark/s_xxx.svg
```

文件头固定：

```svg
<!-- Lucide Icons (ISC); color written for terminal theme. -->
<!-- @license lucide-static v1.86.0 - ISC -->
```

规格：`viewBox="0 0 24 24"`、`fill="none"`、`stroke="#ffffff"`、`stroke-width="2"`、圆头。

**2. 登记**进 `qml/MaterialIcon.qml` 的 `available` 数组，否则渲染成拼图占位。

---

## 常见错误

| 症状 | 根因 | 解法 |
|---|---|---|
| 点了没反应、日志全绿 | 调了一个不存在的函数（QML 静默失败） | 补函数，或改发信号 |
| 弹层第二次打不开 | 页面里给 `open` 赋值打断了绑定 | 只发信号 |
| 行尾按钮比上下行偏左 | 用不可见 `Row` 包二次确认，被算进槽宽 | 平铺子项，用 `visible` 切换 |
| 下拉弹在左上角 | `mapToItem` 写成属性绑定 | 改到 `aboutToShow` 里现算 |
| 下拉文字被省略 | 隐式宽度少算内边距 | `implicitWidth` 带上左右 margin 与箭头 |
| 中英混排 | 没补 `I18n.words` | 补词条 |
| 行首图标不齐 | 自己画图标 | 用 `SettingsRow.iconName` |

**搬 UI ≠ 搬连接**。搬完必须点一遍，或确认 `onXxxRequested` 已在宿主实例上接线——
本项目漏接过四次：壁纸选择入口、表盘配色、**关于本机改名**、**开发者页桥板输入框**。
后两次都是页面有 `signal`、宿主只实例化没写 `onXxx`，点保存后界面不动、日志也不报错。

---

## 验证

```bash
cd pi_terminal && source scripts/env.sh
cmake --build build-x86 --parallel 8

cd build-x86
ctest -L interface --output-on-failure              # 必须 9/9（数量以 `grep -c 'LABELS "interface"' CMakeLists.txt` 为准）
ctest -R "ui_responsive_touch|ui_highdpi_touch" --output-on-failure
```

2026-12-05 审计时点：`ui_responsive_touch` 与 `ui_highdpi_touch` **都是 Passed**
（`64 layout cases; 0 errors; 0 skipped`，截图 45 / 48 张）。
这两条是绿基线，改完 QML 必须保持绿；红的时候不要当成「历来如此」跳过。
运行日志里不允许 `ReferenceError` / `TypeError` / `Cannot assign`。

视觉核对：

```bash
DISPLAY=:0 XDG_CONFIG_HOME=/tmp/uiprof/config … \
  ./build-x86/orange_pi_terminal --window-size 1024x600 \
  --preview-page 4 --preview-settings <分类下标> --screenshot /tmp/x.png
```

分类下标见 `docs/design/settings-design-system.md` §2.1。
Xvfb/xdotool 下点击可能送不进窗口，必要时临时改默认分段，抓完立刻回滚。

---

## 变更记录

| 版本 | 日期 | 变更 |
|---|---|---|
| 1.0 | 2026-12-04 | 首版：30 秒硬规则、组件速查、加设置项流程、常见错误、验证命令 |
| 1.1 | 2026-12-04 | 按实现校正：`SettingsRowAction` 没有 `text` 属性（示例改为实际条件）；「搬 UI ≠ 搬连接」补「关于本机改名」「开发者页桥板输入框」两个案例 |
| 1.2 | 2026-12-06 | 字阶硬规则由「不小于 14px」改为「不小于 17px、只用四档」（对齐 design v1.3）；`ctest -L interface` 由 13/13 改为当前的 9/9；删掉 1.1 里「UI 测试当前 FAILED」的旧结论（2026-12-05 起两条都是绿基线） |
