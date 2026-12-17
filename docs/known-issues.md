# 已知问题与修复记录（2026-11-07，2026-12-04 / 2026-12-15 / 2026-12-17 增补）

> 2026-12-04 审计后修订：编号 12 改为 8（1–8 连续），并补齐本次审计确认的未修项（9–15）。

按“现象 → 根因 → 修法 → 验证”记录踩过的坑。1–8 条有实机日志；9 条起是 2026-12-04
审计登记项，**写明「已修/修复中/未修」的当前状态**，不要把「修复中」读成「已修」。

## 1. 登录后界面冻结数秒

- **现象**：输入 PIN 后界面卡住，日志 `kdf-worker: unavailable, login will block on the main thread`。
- **根因**：只编译了主程序，`terminal_kdf_worker` 缺失；PBKDF2 600k 回退到主线程同步执行。
- **修法**：编全部目标（或 deb，deb 会带 worker）；`SessionManager` 保留异步路径与回退。
- **验证**：`kdf-worker: ready` + `auth: async login completed in 6753 ms`（同步 8616 ms）。

## 2. 交叉产物在 Pi 上 `GLIBC_2.38 not found`

- **现象**：`/opt/.../libterminal_ui.so.1: /lib/aarch64-linux-gnu/libm.so.6: version 'GLIBC_2.38' not found`。
- **根因**：链接器在宿主 `aarch64-linux-gnu` 交叉包里找到了 glibc 2.39 的 libm，而不是 sysroot（Debian 12 / 2.36）里的。
- **修法**：`pi_terminal/cmake/toolchain-aarch64.cmake` 给 EXE/SHARED/MODULE 链接追加
  `-L$ORPI_SYSROOT/usr/lib/aarch64-linux-gnu -L$ORPI_SYSROOT/lib/aarch64-linux-gnu`。
- **验证**：`readelf --version-info libterminal_ui.so.1.0` 最高只到 `GLIBC_2.34`，Pi 上正常启动。

## 3. worker 沙箱起不来（deb /opt 布局）

- **现象**：`status=203/EXEC`，或应用静默降级为普通 QProcess（无隔离）。
- **根因**：旧 unit 固化 `ExecStart=/usr/libexec/orange-pi-terminal/module_worker`，而 deb
  把 worker 装在 `/opt/orange-pi-terminal/libexec/`；README 旧方案还临时加过
  `/usr/libexec` 兼容链接，造成 `/opt` 与 `/usr` 两套混装。polkit 规则旧版也写死了用户名。
- **修法（2026-12-15）**：统一 `/opt`；unit 改为
  `ExecStart=/opt/orange-pi-terminal/libexec/orange-pi-terminal/module_worker`、
  `ReadOnlyPaths=/opt/orange-pi-terminal/lib/orange-pi-terminal/modules`，删除 `/usr/libexec`
  兼容链接；polkit 规则只按 unit 名与动作限制，放行 `subject.local && subject.active`，
  不匹配固定用户名；`verify_install.sh` 检查真实 `ExecStart`、`ReadOnlyPaths` 与沙箱属性。
- **验证**：`verify_install.sh` 的 `orange-pi-worker@.service` 属性检查；实机另可用
  `systemctl start orange-pi-worker@proof` 观察 uid、netns 与 `AF_INET` 拒绝。

## 4. 系统代理与应用自带代理冲突（已修，2026-12-15 口径）

- **旧现象**：`/opt/.../network_proxy` 由 system unit 启动时，所有通道返回 `403 channel-off`。
- **旧根因**：两条路径用**不同的策略文件**：system unit 用 `/run/orpi-net-proxy/policy.json`
  （开机空策略），应用自拉用 `/tmp/runtime-<user>/orange-pi-net-policy.json`（实时写入）。
  应用检测到端口已占用后不再写 system 那份策略，于是 system 代理一直“全关”。
- **现修法**：**系统级 net-proxy 保留常驻并作为唯一代理**。应用统一写
  `/run/orpi-net-proxy/policy.json`（目录属主是实际终端用户，由 `net-proxy-prepare.sh`
  在 `ExecStartPre` 以 root 创建，不用 RuntimeDirectory=）；应用启动探测 34001 已有代理
  就不再自己拉第二个。deb postinst 与 `deploy_pi.sh` 都启用它，不再有
  “deb 安装后不要 enable net-proxy”的建议。
- **验证**：`systemctl is-active orange-pi-net-proxy`；`verify_install.sh` 检查
  `/run/orpi-net-proxy` 的属主/权限（不是 world-writable）与运行时策略；旧文档的
  `systemctl disable --now orange-pi-net-proxy` 已废弃。

## 5. 天气/时钟在 fake-IP 网络下 403

- **现象**：`deny ... why=target-not-public line=CONNECT api.met.no:443`。
- **根因**：代理软件 fake-IP 把域名解析到 `198.18.0.0/15`（RFC 2544 保留段），
  出站策略只允许公网 IP，遂拒绝。
- **修法（已实现避让）**：不再要求关代理或改 redir-host。`PublicNetwork` 把
  `198.18.0.0/15` 识别为 fake-IP 占位段（`isProxyFakeIp`）并放行 —— 该段在公网上
  没有真实服务，系统 DNS 返回它只可能是本地 fake-IP 代理造成的，域名本身仍是公网域名。
  真正的内网/回环/链路本地仍然拒绝，边界没有整体放开。
  需要严格判定的场景（出借、审计）设 `ORANGE_PI_STRICT_PUBLIC_NETWORK=1`，会把这一段
  重新当作非公网。原计划的 `ORANGE_PI_TRUSTED_FAKE_IP=1` 语义相反（"信任"需显式开启），
  这里改成正向的"严格"开关：默认可用，收紧要显式声明。
- **验证**：`public_network_test` 覆盖默认放行、mapped 地址、严格模式与内网仍拒；
  开着 Clash（`getent hosts www.baidu.com` → `198.18.0.19`）时 qml/timesync 通道
  不再 `deny ... target-not-public`。

## 6. 测试超时误判（Pi 3B）

- **现象**：`auth_service_test`/`session_gate_test`/桌宠用例在 CTest 里 Timeout。
- **根因**：超时按 x86 调的（30–300 s），A53 上 KDF 与 QML 场景慢数倍。
- **修法**：`TERMINAL_TEST_TIMEOUT_SCALE`（aarch64 默认 ×4）。
- **验证**：放宽后用 900 s 直跑，四项全部通过（10/10、14/14、31/31、20/20）。

## 7. 音乐解码失败（目标机环境）

- **现象**：`music_http_seek_clock` 失败，`no element playbin`。
- **根因**：目标机缺 GStreamer 运行期插件。
- **修法**：`third_party/gst/<arch>/plugins/`（已预置 arm64 255 个 / amd64 264 个），
  运行时设 `GST_PLUGIN_PATH`/`LD_LIBRARY_PATH`。

## 8. 关窗后进程 SIGSEGV（QtWebEngine + Mesa/AMD）

- **现象**：正常关闭窗口后进程以 SIGSEGV 退出（`dumped core`），功能期间无异常、数据不丢。
- **根因**：崩溃线程是 `Chrome_InProcGp`（QtWebEngine 的 in-process GPU 线程），栈全在
  `libQt6WebEngineCore.so.6` → `libgallium` → `libGLX_mesa` 里，主线程也在 WebEngine 的
  teardown 路径。是 Chromium GPU 线程与 radeonsi 退出顺序的问题，与业务代码无关：
  `--demo` 与不带 `--demo` 的两次崩溃栈一致（`coredumpctl info <pid>` 可对拍）。
- **修法**：启动时给 WebEngine 关掉 GPU 进程——
  `QTWEBENGINE_CHROMIUM_FLAGS="--disable-gpu"`。只影响浏览器内页渲染（退回软件合成），
  不影响 Qt Quick 自己的 GL 渲染，也不影响模块/绑定功能。
- **验证**：加参数后同样的关闭动作退出码为 0（`completed, exit code 0`），无新 core dump。
- **备注**：开发机上 `QT_QPA_PLATFORM` 会自动从 wayland 切到 xcb（XWayland），
  这条与崩溃无关，日志里那句「改用 xcb」是预期行为。

---

## 9. UI 审计软键盘断言失败（**已修**，2026-12-05）

- **原现象**：`ctest -R "ui_responsive_touch|ui_highdpi_touch"` 判 **FAILED**。
  早期版本报 `UI_AUDIT: Focusing a page input did not raise the on-screen keyboard`；
  后期版本报 `UI_AUDIT: Typed character did not reach the page input: KBVALUE:`。
- **根因**（后期版本，`KBVALUE:` 为空）：审计里排在前面的是「页内链接触摸」用例，它会把网页
  fixture 标签**导航到** `https://touch-link.example/`（故意不可达，DNS/连接要好几秒才失败）。
  紧随其后的软键盘探针跑在同一个标签上：注入 `#kbprobe` 时旧文档还在，等字符投递过去时
  已经被迟到的失败导航换掉，于是「字符没进输入框」。这是**审计时序问题**，不是键盘坏了。
- **修复**：`Main.qml` 抽出 `auditBrowserTouchFixtureHtml()` 并新增
  `auditReloadBrowserTouchFixture()`（把 fixture 重新灌回当前标签，不新开标签，
  标签数断言不受影响）；`GuiAudit.cpp` 在键盘探针前调用它，并等 `url` 回到
  `data:text/html` 且 `loading=false` 才继续。
- **现状**（2026-12-05 本机实测）：两个用例 **Passed**；`ui-audit/` 与 `ui-audit-hidpi/`
  的 `layout-report.json` 均为 **64 个布局用例、0 error、0 skip**，截图 **45 / 48 张**。
  这两个用例现在可以当绿基线。
- **注意**：`touch=pass` 这类历史字段已不再输出；判断绿不绿以 CTest 退出码和
  `layout-report.json` 的 `errors` 为准。
- **验证**：
  ```bash
  cd pi_terminal/build-x86
  ctest -R "ui_responsive_touch|ui_highdpi_touch" --output-on-failure
  python3 -c "import json;d=json.load(open('ui-audit/layout-report.json'));print(len(d['cases']),len(d['errors']))"
  ```

## 10. `runtime_models_state_files` 失败（**未修**）

- **现象**：同一次 `ctest` 的 `LastTestsFailed.log` 里有 `runtime_models_state_files`
  （第 83 项），与 UI 审计并列。
- **根因**：未核实。本次审计只读 `build-x86/Testing/Temporary/LastTest.log`，没有复跑
  该用例，也没有读它的日志段。
- **状态**：**未修**；不要根据测试名猜结论。
- **验证**：
  ```bash
  cd pi_terminal/build-x86 && ctest -R runtime_models_state_files --output-on-failure
  ```

## 11. `trend-mlp.onnx` 未交付（**未交付**）

- **现象**：仓库里没有 `trend-mlp.onnx`（`find . -name trend-mlp.onnx` 无结果）；
  Python `onnxruntime` 未安装（2026-12-04 `python3 -c "import onnxruntime"` 失败）。
- **代码现状**：`CMakeLists.txt:1596` 以 `OPTIONAL` 安装该文件；`TrendModelClient.h:11-18`
  说明后端缺产物/运行时会返回 `onnxruntime_missing` 并降级；判断实际由
  `SharedStudentModel` + 规则承担。
- **状态**：**未交付**。v2.3 §11.2 的「trend-mlp p95 <50 ms」没有实测对象。
- **验证**：`ls resources/models/trend-mlp.onnx`；`python3 -c "import onnxruntime"`。

## 12. 文案模型体积超 v2.3 预算（**未修**）

- **现象**：实物 `advice-270m-pruned-q4_0.gguf` 84,844,992 字节（80.9 MiB，fast）、
  `advice-270m-q4_0.gguf` 249,578,176 字节（238.0 MiB，full）。
- **预算**：v2.3 附录 G 写「Q4_0 约 150 MB；词表裁剪后 60–90 MB」。`full` 超约 90 MB。
- **现状**：代码默认 `fast`（`AdviceTextWriter.h:124`、`HypervisorClient.cpp:56-59`），
  `full` 仍可切换。体积偏差本身没有消除，只是默认值避开。
- **状态**：**未修**（要改量化或再裁剪词表，不是文档能解决）。
- **验证**：`stat -c "%n %s" resources/models/advice/*.gguf`。

## 13. 真机文案生成延迟超 §11.2（**未修，未复测**）

- **现象**：Pi 3B 上 UI 全速渲染时单次推理 **25–45 s**，停 UI 后 17 s
  （早期开发日志，已移除）。
- **预算**：v2.3 §11.2 p95 ≤15 s。
- **口径警告**：这是单次记录，不是 p95 采样；审计时点（2026-12-04）没有复测。
  不要写成「p95 15–45 s」——没有 p95 数据。
- **状态**：**未修，未复测**。

## 14. 迁移数据归属、旧表只读等 P2 项（**修复中**）

- **现象**：2026-12-04 审计把「迁移后的数据归属」与「旧表只读」列为 P2。
- **状态**：**修复中**，由另一个施工员处理；本文只登记待核，不写「已修」。
- **验证**：以修复后的提交为准；在此之前，`docs/architecture/README.md` 的缺口一节
  与本文都保持「修复中」，不承诺结果。

## 15. CI 尚未区分 UI 审计与常规用例（**未修**）

- **现象**：`.github/workflows/build-test.yml` 的注释与 `ctest` 命令不在一个粒度上：命令只
  `-E "signed_package_integration"`，实际仍会跑 `ui_responsive_touch` / `ui_highdpi_touch`
  （2026-12-05 起为绿基线）与 hypervisor 的 perf/soak 长跑用例。
- **影响**：CI 的「UI 审计失败」与「业务单测失败」混在一个 job 里，定位时要先看日志。
- **状态**：**未修**；2026-12-06 只把注释改成与当前命令、当前测试状态一致的事实描述
  （UI 两条已改为绿基线表述），**没有改 CI 策略**。
- **验证**：`grep -n -A6 '构建' .github/workflows/build-test.yml`。

## 16. WiFi→有线故障切换默认禁用（2026-12-15）

- **现象**：旧部署默认启用 `orpi-wifi-failover.service/timer`，WiFi 劣化时把上网切到 eth0。
- **根因/口径**：终端日常不使用 eth0，eth0 只给 SSH 调试；把 eth0 当作正常联网路径与产品
  语义冲突。模块网络也不得经 Pi 转发上公网，不能靠打开 AP 的 shared/NAT 来解决 Pi 上网。
- **修法**：deb 仍随包安装 `orpi-wifi-failover.{service,timer}` 与脚本，但 **默认不 enable**；
  postinst 明确 `disable` timer；`deploy_pi.sh` 也不再启用并会停用旧 timer；文档改为仅运维
  显式启用才运行。AP/网络转发语义本次未改。
- **验证**：`systemctl is-enabled orpi-wifi-failover.timer` 应为 disabled/static（取决于是否
  曾被手工 enable）；`verify_install.sh` 不把它当作必须 active 的服务。

## 17. Pi 3B 卡顿先看欠压降频（2026-12-15）

- **现象**：界面整体卡顿，性能 HUD 显示 GPU 250 MHz、CPU 600 MHz。
- **环境**：Raspberry Pi 3 Model B Rev 1.2；`/boot/firmware/config.txt` 已开 `dtoverlay=vc4-kms-v3d`。
  2026-12-17 复核：当前该文件不含此前记录的 `arm_freq=1200` / `core_freq=400` / `gpu_freq=300`，
  只有 `arm_boost=1` 等项；此前“已开”的表述不准确。CPU 掉到 600 MHz 是欠压触发，不是这几项配置造成的。
- **现场检查**：`vcgencmd get_throttled` 返回 `0x50005`（当前欠压 + 当前降频；同时有历史欠压/降频位），
  `vcgencmd measure_clock arm` 只有 `600 MHz`，`dmesg` 有 `Undervoltage detected!`；温度约 51 °C，
  不是过热降频。
- **渲染状态**：`RENDER_PROBE ok GL_RENDERER VC4 V3D 2.1 GL_VERSION OpenGL ES 2.0 Mesa …`，
  日志有 `render: QSG_RENDER_LOOP=threaded`；进程环境没有 `QT_QUICK_BACKEND=software`。
  因此 Qt Quick 本身已走硬件 OpenGL ES 2.0，不是软件回退。WebEngine 的 `--disable-gpu`
  只关 Chromium/浏览器的 GPU 进程，不影响 Qt Quick。
- **处理**：换 5 V 2.5 A 以上的电源和足够粗的供电线，避免 USB 集线器/主机口供电；确认
  `vcgencmd get_throttled` 回到 `0x0` 后再评估性能。不要通过改代码把 Qt Quick 切回 software 来「修」卡顿。
- **验证**：`vcgencmd get_throttled`、`vcgencmd measure_clock arm`、`grep RENDER_PROBE`。
- **2026-12-17 复测**：手动重启后 `vcgencmd get_throttled` 仍为 `0x50005`、`dmesg` 有
  `Undervoltage detected!`、`vcgencmd measure_clock arm` 只有 600 MHz；期间还出现
  `Bluetooth: hci0: Opcode 0x2005/0x200b failed: -110`、`Frame reassembly failed`，
  宿主多次重启/卡死。先换足额电源与线再继续真机 BLE/建议崩溃复测。
- **2026-12-17 换充电器后复测**：更换充电器后仍出现 `throttled=0x50005`、
  `dmesg` 多次 `Undervoltage detected!`、CPU 在 600 MHz 与 1.2 GHz 间摆动；带载供电仍不足，
  需继续换 5V 2.5A 以上电源与短线直插（不要经 Hub/延长线）。
- **2026-12-17 BLE 关联**：欠压期间 `hci0` 出现命令超时与 `Frame reassembly failed`；
  隔离实验、宿主/模块软件放大因素见第 25 条。


## 18. 手动生成模块建议收尾时宿主 SIGSEGV（2026-12-17 真机观察，未修）

- **现象**：树莓派 1024×600，啸天 2.1.3 BLE-only 会话 ready；打开模块建议页并点「生成建议」后，日志依次出现
  `advice page: request module= 81 record= sample.ir_fence window= 3600000`、`advice items= 1`、
  `advice: persisted 1 row(s) to user database (source=rule)`、`advice history: loaded 117 row(s)`；
  随后 systemd 记录 `Main process exited, code=killed, status=11/SEGV`，NRestarts 变为 1，界面回到登录页。
  当时没有 core 文件，也未抓到调用栈。
- **已排除**：同一界面上注入测试样本成功（`module data inject: record=sample.ir_fence inserted=12`）；
  **打开**建议入口本身不发起请求（日志只有 `advice history: loaded ...`），与已修的建议入口自动请求无关。
- **待办**：在目标机上取 core 或用 gdb 复现，确认调用栈后再修；在此之前不要把 3.0.1/2.1.3 视为通过真机验收。
- **2026-12-17 复测（新宿主构建，3 次）**：啸天 2.1.3 BLE-only 上手动生成建议 3 次，均未再出现 SIGSEGV；
  其中一次完整等到本地模型结束（约 3 分钟后页面恢复“本次未生成新建议”，历史多 1 条），
  另两次生成期间 BLE 断开/重连失败。该崩溃目前为**偶发、未能复现**，仍无 core；保留为未修项。
- **状态**：**未修（偶发，未复现）**。

## 19. 建议页“生成中”在规则建议落库后仍停留（2026-12-17 观测，待复现）

- **现象**：花盆 3.0.1 LAN-only，点「提建议」后约 35–95 秒截图仍显示按钮「生成中...」与正文
  「正在根据最近 5 分钟环境数据生成建议...」，但日志已出现 `advice items= 1`、
  `advice: persisted 1 row(s) ... (source=rule)` 与 `advice history: loaded ...`，历史列表也新增了条目。
- **说明**：页面副标题写“端侧规则 + 本地模型”，规则结果已返回时本地模型可能仍在运行；
  现有日志无法区分“模型未完成”与“UI 状态未复位”。需在生成链路补齐完成/失败状态日志后复现确认。
- **2026-12-17 复测**：新构建上手动生成的建议在约 2.5–3 分钟后“生成中”自动结束，并显示
  “本次未生成新建议；下方是已记录的 33 条历史建议”，说明不是永久卡死，而是端侧模型耗时较长，
  且界面没有进度或超时提示。转为体验优化项（未做）。
- **状态**：**待查（非卡死，体验待改）**。

## 20. 宿主蓝牙配对缓存清除后与旧绑定模块重配对失败（2026-12-17 调试观察，未修）

- **现象**：为排查 BLE 服务发现失败，在宿主上清除了啸天的 BlueZ 配对缓存（设备记录），
  而模块 NVS 的 `nimble_bond` 仍保留旧绑定；之后宿主自动重配对反复失败
  （`配对认证失败`、`操作正在进行中`、`蓝牙服务没有响应`）。
- **影响**：重装系统或清除 BlueZ 设备缓存、但模块未复位绑定时，BLE-only 可能无法恢复连接。
  需要给模块提供清除 bond 的入口，或设计宿主/模块的重新配对流程。
  本次未能确认失败的唯一根因（同期还有 HCI `Frame reassembly failed` 与适配器对象重建）。
- **2026-12-17 复测**：清空模块 `nimble_bond` 后重新配对成功，重启宿主也能重新连上；但在多次
  BLE 断开、建议生成、登录切换后仍会复发，现象为 `BLE service not found`、
  `Cannot read descriptor ... Not connected`、`BLE security failure: business data before authentication`，
  宿主停在“正在连接/连接失败”；`esptool.py run` 复位模块（不擦 NVS）通常可恢复。
  同期伴有欠压与 HCI `Frame reassembly failed`，是否纯由供电引起尚未确认；应用层对
  “认证前收到业务数据”的 fail-closed 行为（`BleTransport::receive`）也可能需要与固件发送时序一起复核。
- **状态**：**部分修复**——固件 BLE 断链作废数据会话的修复见第 22 条；BlueZ/HCI 链路层偶发失败仍未修（根因调查见第 25 条）。

## 21. 创建用户后的恢复码弹窗塌成细条（2026-12-17，已修，真机已验证）

- **现象**：Pi 1024×600 上管理员在「设置 → 用户 → 其他用户」创建用户后，恢复码 Popup 只剩屏幕顶部
  约 20px 高的圆角横条，modal 仍然拦截整页点击；用户看不到恢复码，也无法继续操作。
  等待与 Esc 均无效。
- **根因**：Popup 的 `height` 绑定 `recoveryContent.height`，而 `contentItem` 是 `Loader`，
  激活/加载前 `implicitHeight` 为 0；同时 Loader 内 `Flickable` 没有宽高绑定，内容宽度为 0。
  `UserSecurityPage.qml` 与 `DataUserSection.qml` 两处同样写法。
- **修法**：弹窗高度改为由屏幕可用高度决定（`min(560*scale, 屏幕高 - gap*8)`），
  内容 Loader 填满 available 高度，Flickable 绑定 Loader 宽高后在内部滚动；
  `pairing_ui_test` 增加 `height > 200` 断言。
- **验证**：x86 回归通过（见提交 `2ff16ae` 及后续合并测试）。**2026-12-17 真机回归**：部署修复后
  在 1024×600 上创建新用户，恢复码弹窗完整显示 6 组恢复码、导出按钮与“我已抄写”；
  二次确认倒计时结束后点“确认已保存”，弹窗关闭、页面恢复可操作。**通过**。
- **状态**：**已修，真机已验证**。


## 22. BLE 重连卡在“正在连接”：认证前抢发周期业务数据（2026-12-17，已修）

- **现象**：啸天 2.1.3 BLE-only 在宿主重连后偶发卡在“正在连接/正在重连”，宿主日志：
  `BLE security failure: business data before authentication code= TRANSPORT_SECURITY_REQUIRED`；
  复位模块（`esptool.py run`，不擦 NVS）后恢复。
- **根因**：啸天主循环每秒用 `module_data_service_publish` 发一条业务状态；BLE GATT 断开时
  只复位了分片重组器并重新广播，数据服务的 `s_ready`/`s_ble_active` 没有清零，所以下一次
  BLE 重连后，这条周期业务状态会在宿主挑战-响应完成前发出去；宿主 `BleTransport::receive`
  按 fail-closed 判定为安全失败并作废 lane，表现为一直“正在连接”。
- **修法**：`module_data_ble_gatt` 增加断链回调（通过 BLE 接收任务延迟执行，避免阻塞 NimBLE
  host context）；`module_data_service` 在断链且当前会话在 BLE lane 上时清 `s_ready`、
  `s_ble_active`、收发序号与断连挂起状态，周期数据在宿主重新认证并 `session_open` 前发送失败、
  被忽略。同步到 devkit SDK，并在 `docs/design/module-ble-transport.md` §3 补充协议约束。
- **验证**：重编并烧录啸天 BLE-only 固件；停掉花盆、重启树莓派后啸天就绪，随后连续两次重启
  宿主（不碰模块串口、不复位模块），日志均出现 `Session handshake selected: xiaotian ... ble`
  与 `ready`，未再出现 `business data before authentication`。宿主全量 ctest 125/125、
  覆盖率口径 120/120 不变。需要 BLE 链路先能建立才有效；`BLE service not found`、
  `Cannot read descriptor ... Not connected` 等 BlueZ/HCI 层失败仍会在供电不稳时出现。
- **状态**：**已修**（真机有限验证；供电/HCI 层问题见第 17、20 条）。


## 23. 模块页动作发给了上一个打开过的模块（2026-12-17，已修）

- **现象**：先打开过花盆页，再打开护栏页；在护栏页点页面内「启用监测」，宿主日志是
  `module page action: pogo-device-test enable`，护栏状态不变（一直“监测停用”）。
  花盆 / 护栏两页的 `enable` / `disable` / `sync` 都走同一个 `moduleAction` 入口，因此
  “点什么检测都不开始”；顶部动作栏的点击仍按 `host.activeSession` 发送。
- **根因**：`ModulePageHost` 的 `moduleAction` 对象（`ModulePageActions`）只在第一次
  `load()` 时创建并固定 `networkInstance_`；之后切换模块页时 `setNetworkInstance()` /
  `load()` 没有更新它的实例，动作继续发给第一个打开过的模块。
- **修法**：`ModulePageActions` 增加 `setInstance()` / `setSink()`；每次 `load()` 注入前
  按当前 `networkInstance_` 与 `actionSink_` 更新。新增回归
  `module_page_host_test::pageActionsFollowCurrentInstance`（先 inst-a 后 inst-b，
  验证动作分别到达各自实例）。
- **验证**：`module_page_host_test` 20/20（含新用例）；全量 x86 结果见对应提交说明。
  真机侧点击验证受欠压导致的 BLE 断链影响，待链路稳定后补测顶部与页内按钮。
- **状态**：**已修，真机 UI 复测待补**。


## 24. BLE 掉线后长时间停在“正在连接/正在重连”：模块 BLE 服务自愈（2026-12-17，已实现；自愈计数真机已验证，完整重连待补）

- **现象**：啸天 2.1.3 BLE-only 在掉线后，宿主进入“正在连接/正在重连”循环，日志可能是
  `BLE link failure: BLE connection failed: Unknown Error`、`BLE service operation failed`、
  `BLE device discovery timeout`；有时复位模块（`esptool.py run`）或重启宿主后恢复。
- **已修 / 未修边界**：
  - 第 22 条（已修）：模块断链后作废 BLE 数据会话，避免重连认证前抢发周期业务数据。
  - 本条（自愈）：模块 GATT 断链后 2 秒内宿主未重连，就主动重启 NimBLE GATT 服务，并按
    2s→4s→…→60s 退避重试，直到重新收到连接事件；只影响 BLE 服务，不影响 LAN 会话与自动监测。
  - 宿主侧仍按既有节奏重试；树莓派欠压导致的 HCI 失败、蓝牙适配器上电初始化失败
    （`hci0` 地址 `00:00:00:00:00:00` 且 `DOWN`）不是模块能自愈的，仍需要稳定供电/重启。
- **验证**：模块 BLE-only 固件重新编译并烧录；宿主 ctest 125/125、覆盖率口径 120/120 不受影响。
  **真机自愈回归待补**：写此条时树莓派上电后蓝牙适配器未初始化，模块侧重启无法在没有可用
  BLE 控制器时验证。待适配器恢复后，断开 BLE 应观察到模块串口/日志
  `BLE GATT service restart`，宿主无需重启即可重新配对连接。
- **真机自愈计数验证**：在无宿主 BLE 连接时读取模块串口状态，约 30 秒后 `ble_restarts`
  从 0 变为 1，同时 `enabled:true`、`mode:monitoring`、`revision:1` 保持不变，说明空载看门狗
  已执行且不影响自动监测。
- **2026-12-17 隔离实验**：停宿主后 100 s / 140 s 的串口监控中，`ble_restarts` 分别 1→3、3→9
  （日志 `BLE GATT service restart`），boot_id 不变、无 MCU 复位；说明 GATT 自愈重启和计数在
  真机有效。适配器经 `modprobe hci_uart` 恢复后，宿主启动能自动选回 BLE 并进入会话门控
  （BlueZ `Connected: yes`）；因未登录在 `SESSION_REQUIRED` 处停住，未到达 `ready`。
  另一次停宿主后观察到模块 boot_id 变化（新 boot 45 s、计数 0→1），此后两次复现未再出现，
  MCU 复位原因未确认，见第 25 条。
- **状态**：**已实现；自愈重启与计数真机已验证，宿主自动重连到 BLE 连接/会话门控已验证；
  登录后 `ready` 与完整 UI 复测待补**（供电/适配器问题见第 17、25 条）。

## 25. Pi 侧 BLE 超时/停机：触发条件与宿主关系（2026-12-17 调查；供电为主因，宿主为放大器）

- **现场**：Pi 3 Model B（BCM43430A1，UART 蓝牙）；宿主用户服务；啸天 BLE-only。典型现象是
  宿主停在“正在连接/正在重连”、`hci0` 偶发 `DOWN`/地址 `00:00`，通常要重载 `hci_uart` 才恢复。
- **已证实的触发条件**：
  1. **启动期（宿主启动前约 14 s）已经失败**：`Undervoltage detected!`，随后
     `hci0: command 0x0c14 tx timeout`、`BCM: Reading local name failed (-110)`；之后宿主长时间报
     “未检测到蓝牙适配器”。`bluetoothd` 未崩溃，无 OOM/过热/SD I/O；蓝牙走 PL011、控制台走
     mini UART，排除控制台抢占。
  2. **运行期故障在 HCI/UART 层**：`Frame reassembly failed (-84/-90)`、
     `Received unexpected HCI Event 0x00`、`command 0x200c tx timeout`、
     `Unable to disable scanning: -110`、`Opcode 0x0c03 failed: -110`。这是内核 HCI UART
     收帧/命令层错误，早于 ATT/L2CAP；重启 `bluetooth` 与 `hciconfig hci0 up` 常无效，
     `modprobe -r hci_uart && modprobe hci_uart` 可恢复（重新加载 Broadcom patch，`UP RUNNING`）。
  3. **供电共现**：`vcgencmd get_throttled=0x50005`、CPU 600 MHz 与上述错误反复同现；温度
     51–52 °C，不是热节流。启动期首次 HCI 超时前先出现欠压。
- **控制实验（同一 Pi、同一模块/桥板/连接）**：
  - 停宿主 5 min：欠压仍新增 2 次，HCI 类错误 **0 新增**，`hci0` 保持 `UP RUNNING`。
  - 恢复宿主（停在登录页，桥板周期 attach 触发自动连接）：3 min 内欠压 +9、HCI 类错误 +9；
    期间出现 `Frame reassembly failed`、`Received unexpected HCI Event 0x00`，
    以及 `0x200c tx timeout` / `Unable to disable scanning: -110`。
  - 无宿主：BlueZ LE 扫描 20 s、`bluetoothctl` 直连模块并保持 3 min、4 核满载 45 s（保持连接）
    均无新增 HCI 错误；直连得到 `Paired: yes`、`ServicesResolved: yes`；期间 `throttled=0x50000`、
    CPU 1.2 GHz。
  - 再次启动宿主：12 s 内 `throttled` 从 `0x50000` 变回 `0x50005`，CPU 降到 600 MHz；
    运行 3 min 后 HCI 类错误 +77，`Frame reassembly failed` 成簇出现。
- **与宿主的关系**：**宿主不是初始根因**——首个 HCI 超时早于宿主启动约 14 s，停宿主后无新增
  HCI 错误；第一段运行中重载 `hci_uart` 后宿主无需重启即恢复并到达 `ready`。**但宿主 UI/渲染负载
  是强触发因素**（停宿主 `0x50000`/1.2 GHz，启动宿主约 12 s 内回到 `0x50005`/600 MHz），
  失败后的重连实现又会放大故障：固定 3 s 重试、无 in-flight 保护、每次重试重新扫描并新建
  `QLowEnergyController`；30 s “重连超时”删会话，而桥板周期 attach 又立刻重建会话
  （`pi_terminal/src/core/ConnectionManager.cpp`、`pi_terminal/src/transport/BleTransport.cpp`）。
  扫描关闭命令超时后扫描状态卡住；此后再 `hciconfig up` 会触发 `0x0c03` 复位超时。
- **模块自愈的角色**：停宿主后 100 s / 140 s 监控中 `ble_restarts` 分别 1→3、3→9，boot_id 不变、
  无 MCU 复位，GATT 自愈有效。但恢复任务在断链 2 s 后重启整个 GATT（2→4→…→60 s），与宿主
  3 s 重试相位反复重合；且“无锁检查 `s_connection` → stop”存在竞态，可能终止刚建立的连接
  （`esp/shared/module_data_service/module_data_ble_gatt.c`）。这会在 `hci0` 正常时也造成
  `Unknown Error`、`NotConnected`，不能全部归因于 Pi 控制器。
- **未验证 / 未修**：
  - 一次实验观察到模块 boot_id 变化（新 boot 45 s、计数 0→1），两次复现未再出现；需在串口
    抓 `rst:`/panic 并测供电，才能判断是电源瞬断还是固件复位。
  - 日志中“未检测到蓝牙适配器”前出现 Qt `Missing CAP_NET_ADMIN ... found address` 警告，
    主机 BlueZ 模型是否漏同步未验证（需同时抓 `bluetoothctl show`、`busctl tree org.bluez`）。
  - Wi-Fi/BT 共存、UART 信号完整性/波特率未验证。
  - 宿主重试退避/in-flight/旧 controller 等 Unconnected、模块恢复任务竞态与“检查后 stop”
    修复均**未实施**（本次只做调查与文档）。
- **建议**：先换 5 V 2.5 A 以上电源并短线直插，确认 `vcgencmd get_throttled=0x0` 后再复测 BLE；
  故障时同抓 `btmon`、`vcgencmd get_throttled`、`bluetoothctl show`、`busctl tree org.bluez`。
  软件侧优先做宿主指数退避与 in-flight 保护、模块自愈与宿主重试错开并去掉无锁 stop 竞态；
  不要用软件重试掩盖欠压。
- **状态**：**调查完成；根因待换电源后闭环；软件放大器与竞态未修**。
