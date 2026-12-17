# README 展示资源

本目录的页面都只依赖仓库内静态文件。在仓库根目录执行：

```sh
python3 -m http.server 8000 --bind 127.0.0.1
```

打开 `http://127.0.0.1:8000/docs/showcase/connection.html`、
`http://127.0.0.1:8000/docs/showcase/transport-runtime.html` 或
`http://127.0.0.1:8000/docs/showcase/`。服务只监听本机，结束时按 Ctrl+C；
不要在包含私有配置的工作目录开启对外网监听的文件服务。

两幅等距图都是**概念机制示意**，不是实机状态、接线图、STL 几何或验收记录。
页面没有后台服务、遥测或设备控制；图中的数字来自当前设计文档和源码常量，
不包含伪造的实时读数。真实外壳封面与 STL 图由仓库模型渲染，和概念图分开标明。

## 连接状态工作台

`connection.html` 是纯前端源码语义演示，不连接设备，也不读写真实产品配置。
`docs/assets/connection-atelier.svg` 使用 Anatomy `kit/iso-kit.mjs` 生成 64 个实体部件：
终端屏幕与按键、控制桥板（含芯片、排针、RC522 扁平线圈、pogo 触点块）、插入导轨的模块、
控制线、pogo 接触线和逻辑无线弧，以及终端的备用插槽。屏幕文字、指示灯、触点与侧栏读取
同一个演示模型；插接运动采用时间步进的指数跟随，离屏/后台停止，减少动态效果时直接落位。
控制桥顶部的 RC522 线圈只是通向 NFC 读卡主题的造型提示，不是真实天线布局或 pinout；
匿名化的实际数据路径见 [桥板 RC522 UID 匿名化设计](../design/nfc-uid-anonymization.md)
与 [桥板 README](../../esp/bridge/S3_PiBridge_LinkIt_Host/README.md)。

状态边依据 `pi_terminal/src/core/SessionStateMachine.cpp`，ready、接收、信任、恢复及释放顺序依据
`ConnectionManager.cpp`，传输约束依据 `TransportPolicy.h`。没有虚构的测量、下载百分比或吞吐量；
自动接入在首次信任处暂停，需要用户明确操作。页面里的 BLE-only / 热点 LAN-only 二选一
只演示单模式会话语义，不演示跨模式自动回退；双模回退规则以
[模块 BLE / LAN 传输路线](../design/module-ble-transport.md) 为准。

## 通用传输运行时与数据面机制图

`transport-runtime.html` 用一台四轨转车台解释 `module_transport_runtime` 与数据面：
01–04 四条 siding 分别对应 `fixed_hotspot_lan`、`fixed_ble`、`dual_ble_first`、`dual_lan_first`；
转车台是各模块共享的通用运行时；载着 ≤512 B 箱子的小车是同一时刻唯一的业务会话；
左侧控制台有四个模式拉杆、`0x03` 配置帧纸带、0–3 切换计数盘与 32 齿密钥托；
信号机表示认证门。控制面与数据面分别建模，不靠一条虚假的“连接成功”动画表达。

`docs/assets/transport-runtime.svg` 使用 Anatomy `kit/iso-kit.mjs` 与 `kit/lathe.mjs` 生成
147 个实体部件，保留四阶实体阴影、倒角、车轮、导轨、控制母线、纸带打孔与刻字。
页面读取 SVG 内嵌的 `transfer-model` 元数据，按钮只平移本地转车台并切换说明；
不建立连接、不认证、不配对、不下载、不加载插件，也不读取设备状态。静态 SVG 默认停在
LAN-only；README 使用该静态图，交互页是源码入口。图中的 `0–3` 计数只标出单次
attach / 手动重试最多 3 次切换的上限，页面不模拟真实切换计数；“每次切换重新认证、
安全失败不回退”等规则见 [通用传输运行时](../design/generic-module-runtime.md) 与
[BLE / LAN 传输路线](../design/module-ble-transport.md)。图中 `32 B` 密钥是协议固定长度，`≤512 B` 载荷是上限；
`0x03` 纸带对应 1000 ms 周期、发送后 80 ms 间隔与 ≤768 B 配置帧；
`512 B` 不是签名包大小。NFC 的 UID 匿名化不在本图中，见上方连接说明与设计文档。

交互页采用当前仓库包版本 smart-planter 3.0.1 / xiaotian 2.1.3 作为说明对象；二者只完成离线
构建、签名/验签、主机测试与四模式固件编译。本图不构成 3.0.1 / 2.1.3 或桥板新固件的实机验收记录，
需要真机确认的路径（BLE-only、热点包、双模回退）与 NFC 实机验收仍待统一进行。

## Anatomy 来源与许可

两幅 SVG 的几何由 [Anatomy](https://github.com/wheresryan22/anatomy) iso-kit 在上游提交
`1482e8469b0a9e0d8cc18ea2740a01423d29ae80` 上生成（MIT，© 2026 Ryan）。完整 MIT 许可证保留在
两个 SVG 文件开头的 XML 注释中。静态 SVG 已包含显示所需的样式与几何，没有远程依赖、CDN
或字体文件；运行页面不需要安装 Anatomy，仓库也不包含 Anatomy 的源码或技能本体。

图中的文字使用系统无衬线/等宽字体栈，没有嵌入第三方字体；连接工作台的状态与面板文字、
机制图的轨道标签与说明文字由仓库文字系统直接写出。展示相关的第三方索引见
[第三方清单与致谢依据](../THIRD-PARTY-CREDITS.md)。

## 模型浏览页

打开 `http://127.0.0.1:8000/docs/showcase/`。`index.html` 使用浏览器原生 WebGL，无第三方 CDN、
包管理器或构建步骤。它直接解析 `hardware/enclosure/` 中的二进制 STL，按需绘制，不自动旋转；
通过鼠标/触屏拖动、方向键、缩放按钮与 Home 键操作。无 WebGL 时显示静态图片。模型尺寸为 STL
坐标包围盒，依项目约定按毫米解释，不能当作装配或制造验证。

GitHub README 不运行 JavaScript 或 WebGL，也不支持 iframe 嵌入此页面。因此 README 使用静态
SVG/PNG 展示；仓库 HTML 链接是源文件入口，不是已部署的线上站点。本次不配置 GitHub Pages、
不发布网站。

## 封面与模型图重建

```sh
# 需要 Python 3、NumPy、Pillow；在自己的虚拟环境准备依赖
python3 tools/generate_readme_art.py
```

输出：

- `docs/assets/terminal-hero.svg`：矢量排版与背景，内嵌真实 STL 的深度缓冲渲染图，脱离网络可显示。
- `docs/assets/enclosure-gallery.png`：四类模型的静态陈列图。

几何来源：

- 主机：`host-shell/stl/Shell_Lower.stl` 和 `Shell_Upper.stl`；封面仅将上壳上移 42 个坐标单位，以便观察。
- 圆台：`cone-case/stl/Cone_Case_Body.stl`。
- 底座：`pot-base/stl/Pot_Base_FINAL_内壁3mm_倒角优化.stl`。
- 支架：`stand/stl/Stand.stl`。

主机没有补画不存在的屏幕、面板或电路板；圆台没有补画盖件。色彩是展示材质，不代表打印材料或
零件真实颜色。图中三角面数量从 STL 读取，不是估计值。静态渲染器采用正交投影与深度缓冲，
仍不替代 CAD 工具的干涉、拓扑、配合或支撑检查。

本节的真实外壳图由项目 STL 自行渲染；连接工作台与传输运行时机制图另行使用 Anatomy 生成
SVG，来源与许可见上节。
