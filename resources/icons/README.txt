Pi Terminal 应用图标
====================

pi-terminal-icon.svg          矢量源（512 视图框，可直接改坐标或换色）
pi-terminal-icon-1024.png     1024×1024 主图
pi-terminal-icon.ico          Windows 图标，含 16/24/32/48/64/128/256
png/                          16 24 32 48 64 96 128 256 512 单尺寸 PNG

颜色
  底色  #85deff
  记号  #102238
  只有这两个色号；SVG 里模块节点的挖空用的是底色，换底色时两处要一起改。

构成
  左上  > 加块状光标（提示符），高 112/512
  右下  边云同款的 M（17×14.5 单元、描边 2.4），三个节点分别挖空成三角、圆、方
  四边留白 72/512，圆角 128/512

用法
  Linux  ：.desktop 里写 Icon=/绝对路径/png/pi-terminal-icon-256.png
  Windows：右键 exe 或快捷方式 → 属性 → 更改图标 → pi-terminal-icon.ico
  macOS  ：先用 sips 或预览把 1024 PNG 转 .icns，再替换 App 包里的 icon
  网页   ：<link rel="icon" href="png/pi-terminal-icon-64.png">

备注
  48px 以下三个节点的形状会糊成点，只剩 M 的轮廓；这是这版设计的已知限制。
