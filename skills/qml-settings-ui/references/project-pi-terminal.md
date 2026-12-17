# 项目适配：Multi-Function-ESP32-Pi-Terminal

设置界面的唯一规范来源是
[docs/design/settings-design-system.md](../../../docs/design/settings-design-system.md)。
改之前先读该文档和 `pi_terminal/qml/` 下实际组件；本文件只摘要最容易违反的规则，
不复制完整规范，也不记录版本、日期、审计或测试数量。界面回归背景见
[docs/pi-ui-regression.md](../../../docs/pi-ui-regression.md)。

文档入口：[项目文档总索引](../../../docs/README.md) · [设置界面设计系统](../../../docs/design/settings-design-system.md) ·
[蓝牙连接设置页](../../../docs/design/bluetooth-settings.md) · [通用传输运行时](../../../docs/design/generic-module-runtime.md) ·
[桥板 RC522 UID 匿名化](../../../docs/design/nfc-uid-anonymization.md) · [模块 SDK](../../../module-devkit/README.md)。

## 关键组件

- 页面与导航：`SettingsPage`、`SettingsPane`；页面只暴露内容，滚动和分段按钮由
  `SettingsPage` 负责。页面必须提供 `segments`、`currentIndex`、`segmentActivated`。
- 行与分组：`SettingsSection`、`SettingsRow`、`SettingsRowAction`、`SettingsHint`。
- 选择与输入：`SettingsPopupSelect`、`CarButton`、`CarField`、`IconButton`。
- 图标：`MaterialIcon`，设置图标使用 `s_` 前缀；`SettingsGroup` 和 `GlassSurface`
  与设置页布局/背景的关系按当前源码核对。

## 必须遵守的硬规则

1. 设置界面只用设计系统的四档字阶（最低 17px）；`fontCaption`/`fontLabel` 不用于设置页，
   行标题/状态/说明不要手写 `fontPixelSize`。
2. 有开关的行不再显示状态文字；状态是数据而不是句子，需要时写进 `value`。
3. 选项超过 3 个必须用 `SettingsPopupSelect`，不超过 3 个用平铺胶囊按钮。
4. 表单主提交（创建、配对、绑定、保存读数等）保留文字；其余动作使用图标。
5. 确定/取消使用约定图标（`s_check`/`s_close`）；禁用就变灰，不写“暂不可用，因为……”。
6. 图标统一着色、危险动作不染红；破坏性操作靠行内二次确认和标题的 danger 语义保护。
7. 同一列表每行都必须有图标；无法表达语义就留白，但不允许一半有图标一半空白。
8. 行内动作一律用 `SettingsRowAction`，不用禁用态不变灰的 `IconButton`。
9. 页内不出现 `Flickable`、返回键或大标题；行高/内边距/圆角由组件提供，不外部覆盖。
10. 分类与分段顺序在 `SettingsPage.defaultCategories`、`Main.settingsCategoryKeys` 和
    审计入口必须同序同长；改动导航数组时三处一起核对。
11. **搬 UI 不等于搬行为**：页面信号必须由宿主实例真实接线；不能把 `open`、`currentIndex`
    等绑定属性重新赋值打断绑定，应发信号让宿主改状态。
12. 图标新增要明暗两份同名资源，并登记进 `MaterialIcon.qml` 的 `available` 数组；
    缺失会渲染成拼图占位。文件头、来源与许可按设计系统登记，不擅自改写 glyph。
13. 界面文案使用 `I18n.t()`（C++ 侧对应 `i18n::t()`），补齐整句词条；不要用 `qsTr()`。
    用户内容、文件名、网页和模块原文不翻译；开发者分类按规范使用英文。

## 常见实现细节

- `SettingsRow` 右侧控件槽只按可见子项计算宽度；不要把二次确认包进不可见的 `Row`
  而导致行尾控件偏移。二次确认平铺子项并用 `visible` 切换。
- 下拉浮层的位置在 `aboutToShow` 时现算，不能写成一次性绑定的 `mapToItem`；隐式宽度要
  计入左右边距和箭头。点选即生效，不额外加确认步骤。
- `CarField` 用 `keyboardRequested`，不要监听 `activeFocusChanged`；输入框放在行下方，
  不塞进行尾槽。`CarButton` 只用于选项或表单提交。
- 设置项是否是即时生效、是否写持久化、是否要重启，按现有键和宿主行为处理；
  移动/删除前搜索持久化键、翻译词条和宿主引用。

## 模块页、建议入口与隐私

- 模块页 QML 位于**已签名包**内，不在主程序资源里。打开建议入口只展示已有建议、加载历史；
  只有用户显式点击“提建议/生成建议”才发起 `appAdvice` 请求；忙碌态在请求真正发出后才置位。
  不要改回打开即请求。模板与 smart-planter / xiaotian 当前都遵循这一行为。
- 当前模块包 smart-planter **3.0.1**、xiaotian **2.1.3** 就是为该建议入口修复而重签的版本，
  仅完成离线构建、签名/验签、主机测试与四模式固件编译，**未完成真机验收**。改模块 QML 后要在
  [模块 SDK](../../../module-devkit/README.md) 的签名包流程里重新 `package-sign` 并 `verify`，
  升级包版本；只改源码不重签，宿主会因同 `package_id` + `package_version` 跳过安装。模块页的
  数据、建议与宿主能力接口见 SDK README 的 v3 清单；固件传输规则见
  [通用传输运行时](../../../docs/design/generic-module-runtime.md)。
- 蓝牙设置页使用独立 BlueZ 后端，模块地址在页面和 C++ 动作层双重过滤；模块 BLE 配对/连接仍在
  「设备与模块」页，不在旧“配对”区。页面只展示 BlueZ 声明的 profile，不管理音频 codec、RFCOMM/SPP
  或 BLE GATT 数据。详见 [蓝牙连接设置页](../../../docs/design/bluetooth-settings.md)。
- NFC 安全状态页只展示桥板上报的 `rfidStatus` 快照与 32 字节索引的 64 位小写 hex（`uidIndexHex`
  伪名），不显示、不读取、不记录原始 UID；不要新增 `rawUidHex` / `uid_len` 引用。状态页的
  读写入口与字段以 [桥板 RC522 UID 匿名化](../../../docs/design/nfc-uid-anonymization.md) 为准。
- 没有 Pi 实机时，模块 QML 可以做离屏构建/QML 测试和宿主编译，但不能代替目标分辨率与真实触摸回归；
  宿主未接线时界面可能日志全绿但不生效，交互、返回、重开与持久化仍需现场确认。

## 验证入口

构建和测试命令以当前 `pi_terminal/` 说明为准；`<build-dir>` 指当前实际的构建目录（先 `ls` 或看 `build_scripts/`，不要照抄某个人的目录）。常见流程：

```sh
cd pi_terminal && source scripts/env.sh
cmake --build <build-dir> --parallel 8
cd <build-dir>
ctest -L interface --output-on-failure
ctest -R "ui_responsive_touch|ui_highdpi_touch" --output-on-failure
```

改完 QML 必须跑上述界面回归并保持结果不回归；日志不得出现 `ReferenceError`、`TypeError`、
`Cannot assign` 或新的布局/字体单位警告。再在目标实际分辨率（如 1024×600 及缩放设置）下
截图核对，并真实点击一次设置项、返回、重开和持久化后的状态。宿主未接线时界面可能“日志全绿”
但不生效，因此交互与持久化验证不可省略。
