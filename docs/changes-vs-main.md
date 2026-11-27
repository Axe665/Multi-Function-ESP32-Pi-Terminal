# 相对 main 主线的全量变更（2026-11-27 更新）

> 基线：`main` @ `66856f5`（2026-11-22，最后一次同步到上游的提交）
> 当前：`feat/xiaotian-next` @ `60dad81`（2026-11-26）
> 规模：**42 个提交、233 个文件、+22155 / −854**，跨 11-22 ~ 11-26。
> 其中 150 个新增、75 个修改、1 个删除、7 个重命名。
> 这份文档替代 11-07 的旧版（旧版基线是 `86152fc`，已不适用）。

---

## 一、先看用户能感知的变化

### 1. 设置体系（本轮重点，5 个提交）

- **设置主页从 11 类重排为 14 类**，按使用频率：网络与连接 / 显示与个性化 /
  声音与语音 / 时间与报时 / 天气 / 浏览器 / 语言 / 用户与权限 / 智能建议与模型 /
  无障碍 / 锁屏与安全 / 隐私与数据 / 开发者选项 / 关于本机。
- **天气设置收编进设置应用**：天气页右上角的齿轮与整页设置层已删除，
  数据源、OpenWeather Key、自定义 API、MET Norway、刷新与单位五个分组
  平铺在「设置 → 天气」里。
- **浏览器设置收编进设置应用**：浏览器工具菜单的「浏览器设置与扩展」Dialog
  （3 页签 14 项）已删除，改成「设置 → 浏览器」的三个分组
  （浏览器偏好 / 广告过滤 / Cookie）。
- **连接设置移除「安全状态」分类**：同一组件也嵌在「用户与权限 → 高级」，
  两处各有一份「刷新安全状态」按钮；现在只留用户与权限那一份。
- **四套分类卡参数统一**到主设置主页的规格（132 高 / 48 彩色圆底 / 25 白色图标），
  天气、连接设置、联网权限、用户与权限四处不再各用各的尺寸。

### 2. 交互一致性（2 个提交）

- **删除三处同屏重复的返回键**：音乐播放器侧栏的「‹ 上一级」、连接设置与天气设置
  详情页的内层返回。嵌套页改为**单按钮两级语义**（详情时「返回分类」，列表时「返回」），
  与致谢页的现成做法一致。
- **页面级返回键统一到标题栏左侧**：连接设置、天气设置、建议设置、开发者选项、
  测试模式五个页面原来把返回放在右侧，现在全部在左。

### 3. 浏览器与触摸（3 个提交）

- **网页视频可交给本地 VLC 播放**：抓网页 `<video>` 的 `currentSrc`，
  `VideoPlayer.playUrl(url,title,referer)` 直接喂网络地址；
  `VlcVideoItem` 新增 `httpReferer` / `userAgent` 透传 `:http-referrer` / `:http-user-agent`。
  `blob:`（MSE 分片）明确拒绝并说明原因。
- **触摸与手势**：`DirectionWheel` 回退到上游 MouseArea 实现（去掉互相抢抓取的
  PointerHandler）；`BrowserWheel` 到边界不再 `wheel.reset()`，修掉「卡死一个方向」；
  文件页 delegate 从 TapHandler 换成 MouseArea，并补一个只处理鼠标的 DragHandler。
- **软键盘**：只在 `pointerdown` 命中可编辑元素时弹；键盘按键加 `Qt.NoFocus`
  不抢网页焦点；失焦延迟 300 ms 收起、期间任何按键撤销。
- **历史栈**：Chromium 的 `history.length` 在百度系 SPA 上恒为 1，Qt 的 `canGoBack`
  也不可信，改为自维护 URL 栈（忽略 hash/协议/末尾斜杠、过滤 302 中转页、
  导航后 1800 ms 内不写入、续退上限 5 次）。
- **导航与布局**：明文 HTTP 统一升级 HTTPS；`target=_blank` 改为当前标签内打开，
  不再一次堆出 8 个 WebEngineView；浏览器页隐藏窗口标题栏、标签栏收进地址栏下拉。

### 4. 用户数据与换人（5 个提交）

- 便签 / 绘图 / 计算器 / 天气城市 / 音乐登录态改为**按用户隔离**
  （隔离键是用户 id，不是用户名）。
- **换人判定改用身份键**：访客不再继承上一位的便签与绘图。
- 便签与绘图**支持导出到 U 盘**；便签导出按钮挪进工具栏。
- 建议助手面板不再自动展开，默认折叠。

### 5. 网络与权限（3 个提交）

- **改联网权限不再要 root 密码**：polkit action 的 `allow_active` 设为 `yes`，
  免密只对 `net-policy-helper` 生效，root 只在安装时需要一次。
- **修运行期策略写不进去**导致「改了联网权限也不生效」。
- **避让本机 fake-IP 代理**：`198.18.0.0/15` 识别为 fake-IP 占位段并放行，
  开着 Clash 也能联网；需要严格判定时设 `ORANGE_PI_STRICT_PUBLIC_NETWORK=1`。

### 6. 设备绑定（4 个提交）

- 修设备绑定主路径失效；全局表从 JSON 换成 SQLite，支持管理员共同首绑。
- 补「我的设备」管理页，首绑告知并入信任弹窗。
- 「我的设备」页改成按需创建，消除隐藏时的布局抖动。

### 7. 啸天红外模块与插件包重构（10 个提交）

- 引入 `projects/xiaotian-pogo/`：红外护栏 pogo 固件 2.1 + Pi 侧面板 + USB/HTTPS 工具。
- **B 阶段**：啸天模块从「宿主特判页面 + Python worker」改为**标准插件包**
  （`manifest.json` + 插件 `.so` + `qml/`），跑在 `orange-pi-worker@.service` 沙箱里。
- **A 阶段**：设备通道从 Python worker 改成**进程内 TLS 客户端**
  （`QSslSocket` + 证书指纹钉扎），Pi 上不再需要 python3。
- **设备直连通用接入**：`DeviceDirectPolicy` 只看 `business_adapter` + `https_port`，
  不认 module_id；`attached→ready` 只对直连会话开放。
- 红外护栏页面重做：`QtQuick.Shapes` 光束主视觉 + 4 张指标卡 + 操作行 + 历史/建议双栏。
- **C 阶段**：SDK 补 `module_device_https` 组件（自签 ECDSA P-256 证书 + Bearer token +
  HTTPS `/v1/rpc`），用 ESP-IDF 5.5.4 / esp32s3 编译验证。
- 新增 `MODULES.md`（模块命名与身份的唯一权威）、`docs/DEVICE_PAGES.md`、
  `module-devkit/docs/DEVICE-DIRECT.md`。

### 8. 会话与解锁（4 个提交）

- **解锁遮罩不再卡死**：收尾所有异步认证的忙碌标记，再加两道保险，不依赖信号是否送达。

### 9. 测试与素材

- UI 审计新增文件页触摸滚动 + 鼠标拖动两条断言（造 60 个条目让内容真实溢出）。
- 加两个 1080p H.264 播放适配素材（`pi_terminal/tests/media/`）。
- 补两张真机页面截图（1024×600）。

---

## 二、按目录看改了哪些文件

| 目录 | 变更文件数 | 说明 |
|---|---:|---|
| `projects/xiaotian-pogo/` | 88 | 新增子项目：红外护栏固件、Pi 面板、工具链脚本 |
| `pi_terminal/src/` | 35 | 设备直连、进程内 TLS、绑定 SQLite、用户隔离、网络策略 |
| `module-devkit/examples/` | 34 | 新增 bed-sensor 示例、盆栽示例补全 |
| `pi_terminal/qml/` | 20 | 浏览器、天气、连接设置、用户权限、返回键与卡片统一 |
| `sdk/esp-firmware/` | 8 | `module_device_https` 组件、桥板诊断日志、devkit 同步 |
| `pi_terminal/modules/` | 8 | 啸天插件包（manifest + `.so` 源 + qml） |
| `pi_terminal/tests/` | 7 | UI 审计断言、设备绑定测试、1080p 素材 |
| `pi_terminal/packaging/` | 3 | polkit 策略、systemd 单元注释 |
| `third_party/vlc/` | 2 | `VlcVideoItem` 的 Referer/UA 透传 |
| `docs/` | 3 | 新增 `DEVICE_PAGES.md`，更新 `known-issues.md`、`networking.md` |
| `_learn/` | 3 | 啸天接入记录、锁屏卡死记录、真机截图 |
| `tools/` | 2 | `sync_module_devkit.py`、模块索引测试 |

**新增的顶层文件/目录**：`MODULES.md`、`docs/DEVICE_PAGES.md`、`module-devkit/`（新示例工程）、
`pi_terminal/modules/`、`projects/xiaotian-pogo/`、`_learn/`。

**删除**：`pi_terminal/pages/xiaotian/channel.json`（B 阶段删掉了旧的 `pages/` 目录约定，
模块页改由插件包提供）。

---

## 三、构建、运行与验收（当前状态）

```bash
cd pi_terminal
cmake --build build-x86 --parallel 8        # 本机 x86，增量 7~10 s
ctest --test-dir build-x86 --output-on-failure   # 106 注册 / 102 通过 / 4 失败
```

- 构建：0 错误、0 警告。
- ctest 4 条失败中，2 条是本轮引入的回归
  （`login_lock_user_pages` 删词条漏了调用方、`runtime_models_state_files`
  未登录不落盘未同步测试），2 条是 UI 审计的过期断言（`target=_blank` 行为已改）。
- UI 审计：61 cases / 2 errors / 0 skipped / touch=pass。
  两条 error 分别是 `target=_blank` 不再开新标签、键盘注入缺 `pointerdown`，均为探针过期。
- 空库启动：正确进开机向导；1024×600 下仍有 2 条既有 QML 告警
  （`AdviceWidgetsPanel.qml:613/647` 的布局环）。

---

## 四、还没有改的已知问题（给组员做文档时别当成功）

1. **桥板复位后 PBR1 序号永久拒帧**：序号只在 `open()` 复位，桥板重启但 USB 不重新枚举时，
   之后每一帧都被判为回退而丢弃，只打日志不自愈。
2. **充电态恒 `Unknown`**：`TerminalApplication.cpp` 硬写 `Power::ChargeState::Unknown`，
   QML 三元没有 Unknown 出口，界面永远显示「放电中」。
3. **设备注册表 JSON→SQLite 无迁移**：升级后旧归属失效，设备变 `FirstBind`，
   任意登录用户可重绑。
4. **账号 A→B 直切时模块数据被打成 `error`**：lane 只失效不重绑，要拔插才恢复。
5. **预装插件包缺失时「卡片就绪 + 空白页」**：`ConnectionManager` 找不到包仍置 `ready`。
6. **首次开机向导之外的语言入口**、`FileApi` 读范围 = 整个 home 减黑名单等既有问题仍在。

---

## 五、提交索引（按时间正序）

| 提交 | 主题 |
|---|---|
| `0673f0c` | 引入啸天红外 pogo 项目，修通桥板接入 |
| `530214f` | 修示例测试的 ABI 写死与开关名 |
| `095e292` | 啸天红外模块接入终端，数据面走模块自建 HTTPS |
| `6734c4e` | 设备直连模块通用接入，红外护栏页面与建议链路打通 |
| `7373fd2` | 直连边只对设备直连会话开放，修同步检查与建议超时 |
| `919ef61` | 补设备页接入约定与啸天红外接入记录 |
| `32bab23` | 补两张真机页面截图（1024×600） |
| `8c11c20` | 解锁遮罩不再卡死，收尾异步认证的忙碌标记 |
| `3bdea0d` | 记录锁屏「正在解锁」卡死的根因与验证 |
| `5926b0a` | 遮罩收尾再加两道保险 |
| `6281d80` | 补遮罩兜底的两道保险与实测数据 |
| `b84d646` | 设备通道改进程内 TLS 客户端，去掉 Python worker |
| `c4ea9c8` | 啸天模块改为标准插件包形态（B 阶段） |
| `8f00e95` | 模块动作栏补图标与中文 |
| `8134d85` | 补设备直连 HTTPS 数据面组件 `module_device_https`（C 阶段） |
| `685ab49` | 红外护栏页面重做 |
| `48e1c4c` | 同步 README 变更到 SDK 副本 |
| `f462063` | 设备直连模块改成插件包形态后的宿主侧说明 |
| `85e6024` | 补 A/B/C 重构记录与静默失败清单 |
| `85143ff` | 修复设备绑定主路径失效，全局表换 SQLite |
| `deb471e` | 补「我的设备」管理页，首绑告知并入信任弹窗 |
| `153bb35` | 修「我的设备」页的两个运行时缺陷，记录 WebEngine 退出崩溃 |
| `aac63ea` | 加两个 1080p H.264 播放适配素材 |
| `26cac36` | 「我的设备」页改成按需创建 |
| `80fc866` | 改联网权限不再要 root 密码 |
| `773c7e8` | 修运行期策略写不进去 |
| `7e8c710` | 避让本机 fake-IP 代理 |
| `e9e3116` | 便签/绘图/计算器/天气城市/音乐登录态按用户隔离 |
| `3684625` | 便签与绘图支持导出到 U 盘 |
| `3a37baf` | 便签导出按钮挪进工具栏，绘图导出换图标 |
| `60d18ab` | 建议助手面板不再自动展开 |
| `7ffc2d7` | 换人判定改用身份键 |
| `18c5a54` | 网页视频可交给本地 VLC 播放 |
| `f0442de` | 修浏览器触摸手势、键盘、历史栈与顶栏布局 |
| `a776197` | 加文件页触摸滚动与鼠标拖动审计断言 |
| `724622b` | 删除三处重复的返回键 |
| `0e693ed` | 页面级返回键统一到标题栏左侧 |
| `4065c2c` | 四套设置分类卡统一到 132/48/25 |
| `020f802` | 连接设置移除「安全状态」分类 |
| `31eb842` | 天气设置收编进主设置 |
| `e436aa0` | 浏览器设置收编进主设置 |
| `60dad81` | 设置主页重排为 14 类 |
