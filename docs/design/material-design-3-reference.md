# Material Design 3 参考（本项目落地版）

整理时间：2026-12-02
数据来源：`material-components/material-web` 的官方 token（M3 v34.0.21，`tokens/versions/latest/sass/`）与 `tokens/versions/v0_192/`。
本地资产：`design-hub/material/`（图标、字体、token、组件文档）。
本文只记录能被直接使用的数值，以及本项目 `pi_terminal/qml/Theme.qml` 与之的差异。

---

## 1. 形状（Shape）

M3 的圆角刻度，单位 dp：

| token | 值 | 本项目 |
|---|---|---|
| corner-none | 0 | — |
| corner-extra-small | **4** | `Theme.shapeExtraSmall` = 4 ✅（`Theme.qml:70`） |
| corner-small | 8 | `Theme.shapeSmall` = 8 ✅ |
| corner-medium | 12 | `Theme.shapeMedium` = 12 ✅ |
| corner-large | 16 | `Theme.shapeLarge` = 16 ✅ |
| corner-extra-large | 28 | `Theme.shapeExtraLarge` = 28 ✅ |
| corner-full | 9999 | `Theme.shapeFull` = 999（等价） |

M3 还定义多角组合：`corner-extra-large-top`、`corner-extra-small-top`（顶部圆角、底部直角）、`corner-large-top`、`corner-large-start`、`corner-large-end`。本项目未使用这些组合，卡片和弹层都是四角同值。

**差异**：缺 4dp 的 extra-small。M3 里它用于菜单容器、填充式输入框顶角、小标记。本项目菜单/卡片最小用 8。

**现状统计**（`qml/` 内 `radius:` 出现次数）：`shapeLarge` 97 次、`shapeMedium` 24 次、`shapeExtraLarge` 12 次、`shapeSmall` 9 次、`shapeFull` 7 次。分布与 M3 的用法习惯一致。

---

## 2. 排版（Typography）

### 2.1 字阶

M3 用 15 个角色，每个角色四个属性：字号、行高、字重、字距（tracking）。下表已把 rem 换算成 px（1rem = 16px）：

| 角色 | 字号 | 行高 | 字重 | 字距 |
|---|---|---|---|---|
| display-large | 57 | 64 | 400 | -0.25 |
| display-medium | 45 | 52 | 400 | 0 |
| display-small | 36 | 44 | 400 | 0 |
| headline-large | 32 | 40 | 400 | 0 |
| headline-medium | 28 | 36 | 400 | 0 |
| headline-small | 24 | 32 | 400 | 0 |
| title-large | 22 | 28 | 400 | 0 |
| title-medium | 16 | 24 | 500 | 0.15 |
| title-small | 14 | 20 | 500 | 0.10 |
| body-large | 16 | 24 | 400 | 0.50 |
| body-medium | 14 | 20 | 400 | 0.25 |
| body-small | 12 | 16 | 400 | 0.40 |
| label-large | 14 | 20 | 500 | 0.10 |
| label-medium | 12 | 16 | 500 | 0.50 |
| label-small | 11 | 16 | 500 | 0.50 |

只有 `display-large` 带负字距，`body` / `label` 带正字距，`title` / `headline` 基本为 0。

### 2.2 字体

字重三档：regular 400 / medium 500 / bold 700，三档必须都提供。
两个 typeface token：`brand`（品牌字体）、`plain`（正文）。
本项目用 `assets/fonts/GoogleSans.ttf`，正是 Google 自家品牌字体。

### 2.3 与本项目的差异

本项目 `Theme.qml` 是**两套通道**：

| 通道 | 属性 | 语义 |
|---|---|---|
| pt 通道 | `body`=18、`title`=24、`hero`=32 | Qt `font.pointSize` |
| 像素通道 | `fontCaption`=12、`fontLabel`=14、`fontNote`=21、`fontStrong`=22、`fontDisplay`=24、`fontWheel`=34 | `CarText.fontPixelSize`，内部按 `72/(DPI*25.4)` 换算成 pt |

对照 M3：

- `body` 18pt 在 96dpi 下约 24px，接近 M3 `headline-small`(24) / `title-large`(22)，比 `body-large`(16) 大一档——触屏 10 寸、观看距离远，这个放大是合理的；
- `hero` 32 对应 `headline-large`(32)；
- 缺 `display` 一档（36/45/57）与 `label-small`(11)。

**结论**：字阶不必照搬 15 档，但字号应有明确映射表，否则会出现「21 和 22 只差 1，为什么要两档」这类问题。

---

## 3. 颜色（Color）

M3 定义 50 个颜色角色，全部成对出现（`X` / `on-X`）：

- **Primary**：primary、on-primary、primary-container、on-primary-container、primary-fixed、primary-fixed-dim、on-primary-fixed、on-primary-fixed-variant
- **Secondary / Tertiary**：同上结构
- **Error**：error、on-error、error-container、on-error-container
- **Neutral**：background、on-background、surface、on-surface、surface-variant、on-surface-variant、surface-dim、surface-bright、surface-container-lowest/-low/（默认）/-high/-highest、surface-tint
- **Inverse**：inverse-surface、inverse-on-surface、inverse-primary
- **Utility**：outline、outline-variant、shadow、scrim

色板由 5 个 key color 生成，每个色板是 tone 0–100（0 黑、100 白），关键 tone：10/20/30/40/50/60/70/80/90/95/99。

### 3.1 本项目对照

项目用自定义深色配色，不是 M3 baseline（baseline dark 是 `#141218` 系，项目是海军蓝 `#08121f` 系）。角色映射：

| M3 角色 | 本项目 | 备注 |
|---|---|---|
| surface / background | `background` `#08121f` | 自定义深底 |
| surface-container | `surface` `#102238` | |
| surface-container-high | `surfaceContainer` `#162b40` | |
| surface-container-highest | `surfaceContainerHigh` `#1d344a` | |
| primary-container | `primaryContainer` `#16465a` | |
| primary | `accent` `#85deff` | 亮青色，替代 M3 紫 |
| on-primary | `accentInk` `#081b29` | |
| outline | `outline` `#6e9abb` | |
| outline-variant | `outlineVariant` `#3b536a` | |
| error | `danger` `#ffb4ab` | M3 `error` 亮色模式也正好是 `#ffb4ab` |
| error-container | `dangerContainer` `#8c1d18` | |
| on-surface | `foreground` `#ffffff` | |

缺 M3 的 `secondary` / `tertiary` / `surface-tint` / `inverse-*` / `scrim`。项目里 `secondary` 直接等于白色，属于占位值。

`blend()` 和 `textOn()` 两个函数是手写的对比度计算，等价于 M3 的 state layer 叠加与 on-color 选择。

---

## 4. 高度（Elevation）

M3 用 6 级，dp：

| level | 0 | 1 | 2 | 3 | 4 | 5 |
|---|---|---|---|---|---|---|
| dp | 0 | 1 | 3 | 6 | 8 | 12 |

注意 level 2 是 3dp、level 3 是 6dp，不是等差。

**本项目完全不用阴影**（`qml/` 内没有 `DropShadow` / `layer.effect`），分层靠色阶：`background → surface → surfaceContainer → surfaceContainerHigh → raised → pressed`。

这在 M3 里是允许的替代做法（surface tint / tonal elevation），对 1024×600、无 GPU 加速的 Pi 也更省。**不需要改**。

---

## 5. 动效（Motion）

### 5.1 时长

| 档 | 值 |
|---|---|
| short1 / 2 / 3 / 4 | 50 / 100 / 150 / 200 ms |
| medium1 / 2 / 3 / 4 | 250 / 300 / 350 / 400 ms |
| long1 / 2 / 3 / 4 | 450 / 500 / 550 / 600 ms |
| extra-long1 / 2 / 3 / 4 | 700 / 800 / 900 / 1000 ms |

### 5.2 缓动曲线

| token | cubic-bezier |
|---|---|
| emphasized | `(0.2, 0, 0, 1)` |
| emphasized-accelerate | `(0.3, 0, 0.8, 0.15)` |
| emphasized-decelerate | `(0.05, 0.7, 0.1, 1)` |
| legacy（standard） | `(0.4, 0, 0.2, 1)` |

### 5.3 与本项目的差异

项目里 `duration:` 取值统计：300（5 处）、120（5）、260（3）、240（3）、900（2）、320（2）、200（2）、2500（2）、190/180（各 2）。

即 180、190、240、260、320 这些值不在 M3 分档上，且没有统一的缓动常量。**建议**把常用时长收进 `Theme`：

```qml
readonly property int durationShort4: 200
readonly property int durationMedium2: 300
readonly property int durationLong1: 450
```

Qt 的 `Easing.BezierSpline` 可以表达上面四条曲线。

---

## 6. 状态层（State）

叠加在组件表面上的半透明蒙层，不透明度固定：

| 状态 | opacity |
|---|---|
| hover | 0.08 |
| focus | 0.12 |
| pressed | 0.12 |
| dragged | 0.16 |

**本项目**：`IconButton` 只有 `down`（按下）时换 `Theme.pressed` 底色，没有 hover / focus 蒙层；焦点用 2px `Theme.accent` 边框表示。触屏设备 hover 无意义，focus 边框可访问性合格，**可保留**，但按下态色值建议与 0.12 蒙层对齐。

---

## 7. 组件几何

以下是 M3 v34 的实际 token 值，可直接用于 QML 尺寸。

### 7.1 按钮（五种尺寸）

| 尺寸 | 容器高 | 图标 | 左右内边距 |
|---|---|---|---|
| xsmall | 32 | 20 | 12 |
| small | 40 | 20 | 16 |
| medium | 56 | 24 | 24 |
| large | 96 | 32 | 48 |
| xlarge | 136 | 40 | 64 |

本项目 `Theme.hit = max(48, 64 * scaleFactor)`，即最小 48、缩放后 64——比 M3 medium（56）高一档，符合「手指点击」而非「鼠标点击」。

### 7.2 图标按钮

同五档，容器高 32 / 40 / 56 / 96 / 136，图标 20 / 24 / 32 / 40。默认 40×40，状态层与容器同尺寸。
本项目用圆形（`shapeFull`）+ 64 见方容器，尺寸偏大但触屏合理；形状对应 M3 的「full」变体。

### 7.3 输入框

填充式：容器高 **56**，顶角 extra-small（4），label 与输入文字用 body-large（16），支持文字用 body-small（12）。

本项目 `CarField` 未按此实现，密码框和搜索框是自定义高度。

### 7.4 列表

| 行型 | 容器高 |
|---|---|
| 单行 | 56 |
| 双行 | 72 |
| 三行 | 88 |

列表容器圆角 large（16），菜单容器圆角 extra-small（4）。

---

## 8. 图标

### 8.1 两代体系

| 项目 | 旧版 Material Icons | 新版 Material Symbols |
|---|---|---|
| 符号数 | 2122 | 3945 |
| 风格 | filled / outlined / round / sharp / two-tone | outlined / rounded / sharp |
| 填充态 | 每种风格一套 | 同一符号 `-fill` 后缀 |
| 可变字体 | 无（静态字体） | 有（`opsz,wght,FILL,GRAD` 四轴） |

本项目用**旧版 Material Icons 的 round 风格**，24px SVG，与 M3 新版推荐的 Symbols rounded 视觉接近但不完全等价。

### 8.2 尺寸

M3 图标标准尺寸 20 / 24 / 32 / 40 / 48，默认 24。项目 `Theme.icon = 24`，一致 ✅。

### 8.3 迁移对照（本项目 119 个里，有 8 个新版没有）

| 旧名 | 新版替代 |
|---|---|
| `clear` | `close` |
| `gpu` | `memory` / `developer_board` |
| `nights_stay` | `bedtime` |
| `system_update` | `update` |
| `wb_cloudy` | `cloud` |
| `keyboard_avoid_off` | `keyboard_hide` |
| `keyboard_avoid_on` | `keyboard_onscreen` |
| `keyboard_tv` | `keyboard_full` / `keyboard_alt` |

其余 111 个新旧同名，可直接换包。

### 8.4 本项目的双目录机制

`qml/icons/material/light/` 与 `dark/` 各存一套 SVG，**不是**明暗主题切换，而是两套不同填充色的原始素材：

- `src/ui/SystemTools.cpp:815`（`monochromeIcon`）/`:834`（`tintedIcon`）优先读 `light/<name>.svg`，不存在再读 `dark/<name>.svg`，都没有就回退 `light/extension.svg`；
- `MaterialIcon.qml` 通过 `systemTools.monochromeIcon(name, white)` 或 `tintedIcon(name, color)` 重新着色，`light` 属性只影响极少数回退路径的文字对比度。

**已知缺口**：`light/` 有 138 个，`dark/` 只有 118 个；`dark/` 没有独有条目，多出的 20 个全在 `light/`（`arrow_upward`、`build`、`search`、`keyboard*`、`logout` 等）。因为优先读 `light/`，功能上没暴露问题，但这是历史遗留的两套库存不一致。

另一个缺口：`SOURCES.json` 只登记了 114 个，`light/` 里还有 24 个没登记来源——`arrow_forward`、`build`、`close_fullscreen`、`description`、`developer_board`、`fullscreen`、`gpu`、`home`、`info`、`keyboard_avoid_off`、`keyboard_avoid_on`、`lock`、`logout`、`minimize`、`pause`、`search`、`skip_next`、`skip_previous`、`system_update`、`tag`、`view_list`。

### 8.5 两代 SVG 的坐标系不同（换包时必须处理）

| | 旧版 / 项目现用 | 新版 Symbols |
|---|---|---|
| 尺寸声明 | `width="24" height="24"` | `width="48" height="48"` |
| viewBox | `0 0 24 24` | `0 -960 960 960` |

新版把字形放在 960×960 的负坐标系里，旧版是 24×24 从零开始。直接替换会让 `Image.sourceSize` 的缩放基准变化，图标可能偏小、偏移或裁切。

项目当前走 `SystemTools::monochromeIcon()` 重新着色，只改 `fill`，不动 `viewBox`，所以**换新版必须同步改写 viewBox**，例如批处理成 `viewBox="0 0 960 960"` 并把 path 平移 +960，或统一缩放到 24×24。

---

## 9. 与 M3 的差距清单

按「值得改 / 不必改」分类。

**值得改**

1. ~~补 `Theme.shapeExtraSmall = 4`~~ —— 已有（`Theme.qml:70`）；
2. 动效时长收敛到 M3 分档（200 / 300 / 450），并在 `Theme` 里露出常量；
3. 排版加一张「M3 角色 → 项目 pt/px」映射表，消掉 21 与 22 的相邻档；
4. 图标库补齐两套不一致（`light/` 138 vs `dark/` 118），或统一改为单目录 + 运行时着色；
5. `SOURCES.json` 补登缺失的 24 个条目，否则图标来源不可追溯；
6. 若要迁新版 Symbols，先解决 §8.5 的坐标系差异，不要直接覆盖文件。

**不必改**

1. 不用阴影、走色阶分层——M3 允许，且更适合 Pi；
2. 触控目标 64 而非 56——1024×600 手指操作更稳；
3. 自定义海军蓝配色——M3 允许品牌色覆盖，只要 on-color 对比度达标（历史 UI 验收记录记载最低 6.081:1，远超 WCAG AA 4.5:1；该记录已移出当前文档树，需要追溯时从 git 历史取）；
4. 不引入 Web Components / Lit——Qt QML 已自建等价组件。

---

## 10. 可用的本地资源

```text
design-hub/material/
├── icons/legacy/{filled,outlined,round,sharp,two-tone}/*.svg    旧版 10610 个
├── icons/symbols/{outlined,rounded,sharp}/*.svg                 新版 23670 个
├── fonts/material-symbols-*.woff2                               三套可变字体
├── tokens/                                                      M3 官方 token（Sass）
├── docs/                                                        组件与主题文档
└── CATALOG-*.txt                                                符号名清单
```

项目仓库不引入这些全量资产（单套 42 MB，超过 CI 的 20 MB 单文件限制）。需要新图标时从本地拷贝单个 SVG 进 `qml/icons/material/`，并按 `SOURCES.json` 的格式登记来源与哈希。
