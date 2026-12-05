# PR：模块数据面打通 + UI 重构 + 工具链/契约补全 + 仓库整理（2026-12-06）

这个 PR 是本分支相对 `origin/main`（`4aa50a0`）的全部改动（约 440 个提交、1000+ 个文件，具体数字以 GitHub 页面为准）。
已经把 `origin/main` 合进来过一次（`#73`/`#74`），所以可以直接 fast-forward 式合并，没有冲突。

仓库整理按你的规范做（目录布局、文档索引、devdocs 续编、`type(scope): 中文描述` 的提交信息）。
如果你希望按主题 squash 成一个提交，告诉我，我把中间那 426 条演进提交压成「模块数据面 / UI / 打包 / 文档」四条；末端是 5 个整理提交 + 1 个上游合并 + 2 个文档/测试收尾。
下面先说**用户能看到什么**，再说**工程上改了什么**，最后说**哪些没验证**。

## 1. 用户能感知的变化

**模块真的能用了。** 以前插上模块，界面上只是「已连接」四个字；现在助手页那一行会显示 `24.3 ℃ · 60 %RH · 300 lux` 这样的实时摘要。

**建议不再是空话。** 以前点「提建议」经常只回一句「暂无建议」，因为规则引擎的 5 分钟窗口里根本没有数据。根因有两层：模块上报的数据宿主没落库，页面也不写库，所以窗口永远是空的。现在模块页开着就会每 30 秒自己记一帧，建议链路才有输入。

**点「提建议」不会再断连。** 以前点一下，模块连接会掉线再自动重连。查下来是宿主在给边上发数据时会临时装配 mTLS 客户端证书，和模块那条 TLS 连接在同一个 OpenSSL 运行时上互相踩，模块侧下一次读就抛 `expecting an rsa key`。改成装配一次、缓存复用之后不再复现（同一现象此前 3/3 稳定出现）。

**设置页的图标不再变成拼图。** 有几处 `iconName` 写了图标库里的名字，但对应 SVG 文件不存在，渲染层会统一退化成「拼图」占位——「文案模型」的星标和「互联网」的地球都是这个原因，一直没人认出来。

**音乐服务能起来了。** `server.cjs` 里 `require('@neteaseapireborn/api/server')` 少写了 `.js`，而这个包的 `package.json` 没有 `exports` 子路径，新版 Node 会直接 `Cannot find module`。表现是音乐页转十秒钟然后报错。

## 2. 模块开发侧

- **模块下行通道修好了**：`send_data` 以前被实现成「发一条上行 sample」，模块页发出的命令会污染自己的数据。现在走真正的下行 `reportDownlink`。
- **每台设备自己的 TLS 身份**：以前所有 S3 模块共用仓库里预置的那把 module 80 私钥，拆一台等于拿到全体身份。现在首次启动在 NVS 生成 P-256 自签证书、CN 用十进制 module_id，指纹经 `module_config.pin_sha256` 上报做首次信任登记。盆栽、小天、参考实现三处都改了。
- **工具链清理**：`module-devkit/README.md` 里「LAN 数据面还是裸 TCP」的说法是错的（早就是 TLS 1.2+ 服务端）；`send_data` 被写成上行通道（方向反了）；「宿主九个回调全部实现」也不对——worker 模式下 `send_control` 直接返回 -1、`publish_action` 是空实现。这些都会把人带到错的做法上，已按代码实际行为重写。
- **模板能跑通了**：模板生成的工程以前有三个坑——页面只读一个永远为空的表（没有落库）、固件缺 `main/idf_component.yml`（mdns 组件解析不到，构建直接失败）、分区表只有 1 MB（加完 TLS 和 mdns 是 1.15 MB，装不下）。三处都修了，并用 `init` 生成实例后完整编译验证过。
- **数据胶囊 `summary`**：manifest 的 record 里不写这个字段不会报错，但助手页那一行只会显示状态词。模板和示例都补上了。

## 3. 契约

新增 `contracts/`（上游没有）。`orpi.telemetry.v1` 补了 `label` / `unit` / `table` / `package_id` / `decimals` 五个可选字段和 `privacy.suppressed`——边侧早就在消费它们，端这边不声明的话，端一想上报就会被自己的契约拒掉。`data_schema` 的 `kv_keys` 放宽成 `^[A-Za-z0-9_.-]{1,64}$`，与宿主 `kvKeyIsValid()` 对齐（代码是有意放宽的，契约比它严会导致合法的 manifest 被 CI 拦下）。

**没有动 `k` 的 `minimum: 5`。** 端和边都支持把它降到 1 做单机联调，但那是调试档，不是产品口径，`contracts/README.md` 里写清了四个后果（两端必须同降、边库已落库的行不可逆、云侧不过滤、k=1 等于没有匿名性）。

## 4. 仓库整理（按你的规范）

| 动作 | 内容 |
|---|---|
| 目录归位 | 删掉 `sdk/`（你在 #73 删过），`sdk/esp-firmware/esp/` 提升为根 `esp/`，`sdk/esp-firmware/archive/` 移到根 `archive/`；固件子目录再按你 `#73` 的布局重排成 `esp/bridge/<桥板>/` + `esp/modules/<模块名>/`（原来是 `esp/S3_PiBridge_LinkIt_Host/`、`esp/S3_Pi_Module/`），构建脚本、同步工具与清单跟着改 |
| 删构建残留 | `debian/` 下 6 个 debhelper 中间态（内容是 **amd64** 残留，而项目只出 arm64；`.gitignore` 本来就声明要忽略）、`.git-commit`（零引用） |
| 删过期文档 | `deb-packaging/` 整个目录（`debian/` 的一份**已不同步**的旧副本 + 两个旧脚本，还在教人 `cp -r deb-packaging/debian .`；其中有用的依赖清单已并入 `docs/deb-packaging.md`）；`docs/REPO-HYGIENE.md`、`docs/UPLOAD.md`（内部上传备忘，前提随 `sdk/` 删除失效） |
| 删零引用 QML | `AboutInfoRow` / `AppSection` / `MusicModeButton`（QML、C++、测试、脚本全零引用）。`BrowserJoystick` 曾一并删掉，但 `third_party/vlc/tests/qml/tst_joystick.qml` 靠源码目录 import 引用它，`media_browser_joystick_interface` 因此变红，已恢复 |
| 删死工具 | `tools/sync_sdk_devkit.py`（目标 `sdk/esp-firmware/module-devkit/` 随 `#73` 消失，跑起来全是 `missing SDK copy`）及其在 `CMakeLists.txt` 里的 `sdk_devkit_sync_check` 注册 |
| 移出内部资料 | `_learn/`（2 篇会话笔记 + 3 张真机截图，含测试 PIN、设备 MAC、用户 ID）改为不入库并写进 `.gitignore`；两个测试视频改成中性文件名，并在 `stage-deb.sh` 里加 `*.mp4` 清除兜底 |
| 修错误引用 | `docs/handover.md` 的 `sdk/install.sh`（改成 `tools/fetch_artifacts.sh`）与「`build_deb.sh` 出 arm64 包」（实际是双脚本）；CI 注释「UI 测试当前 FAILED」；`networking.md` 的七通道/`version 4`/`3400{1..5}`；`build-from-scratch.md` 的 `dist/sdk` 与 `build-qt653`；`MODULES.md` 的 v2 口径与 xiaotian 定位 |
| 恢复/删除归档 | 恢复 `archive/README.md`（本分支上一轮误删）；`pi_terminal/qml/BrowserJoystick.qml` 同样恢复（`third_party/vlc/tests/qml/tst_joystick.qml` 靠源码目录 import 引用它，删了会让 `media_browser_joystick_interface` 变红）。`docs/archive/端边云-v2.2/` 按你的要求删掉——端边云只留 `docs/architecture/` 里的 v2.3 那套 |
| 测试素材 | `pi_terminal/tests/media/` 两个 1080p 回归片改成中性文件名（`test-video-1080p-h264-clip-0{1,2}.mp4`），README 里不再写作品名；`stage-deb.sh` 加 `find -name '*.mp4' -delete` 兜底，deb 里不会出现这 18 MB 视频 |

`docs/devdocs/` 从 53 续编到 136。历史日志被后续提交推翻的结论**不改正文**，只在文末补一行
`> 已被 <commit/文档> 取代`（`docs/devdocs/README.md` 的约定），本轮补了 21 处（同一文件里多件事的合并成一行）。

有一处例外要说明：本 PR 里早先的 `d891fee` 删过 9 篇「端侧差距清单」（编号 64/70/89/116/123/125/126/128/129），
原因是那些文件的结论已被代码证伪、留着会让后续审计反复照着旧清单「发现」已经做完的事。
删除记录与理由写在 `docs/devdocs/README.md` 的「已删除的端侧差距清单」一节。

### 4.1 文档一致性（统一按代码改，不按记忆改）

一次全仓文档审计（228 篇自有文档，逐条回代码求证）修掉了一批会把人带偏的说法：

| 文档 | 原来的说法 | 现在 |
|---|---|---|
| `docs/networking.md` | 七个通道、`version 4`、`3400{1..5}`、`setAdviceAllowedFromUi()` 可本地覆盖、代理引导靠 `10-policy-bootstrap.conf` | 八通道 34001–34008（含 `pet`）、`version 5`、补 `pet` 整行；该覆盖入口已删除，只有落盘一条路；引导改述主单元 `ExecStartPre` |
| `docs/DEPLOY.md` | 数据目录 `~/.local/share/orange-pi-terminal`；自检项叫「策略 drop-in」 | `~/.local/share/ModularTerminal/OrangePiTerminal`；自检项叫「net-proxy 引导逻辑」 |
| `docs/handover.md` | `./sdk/install.sh`；`build_deb.sh` 出 arm64 包 | `./tools/fetch_artifacts.sh`；双入口（本机 / `build_deb_arm64.sh`） |
| `docs/build-from-scratch.md` | `toolchain/.../sysroot`、`toolchain/.../qt653-arm64`、产物 `build/` | `toolchain/.../dist/sdk/{pi-sysroot,qt653-arm64}`、产物 `build-qt653/` / `build-aarch64/` |
| `MODULES.md` | 「pi_terminal 源码还在 v2，最新终端在另一台机器」；xiaotian 仍按「独立产品」写；ESP 侧路径与索引测试的注释停留在旧布局 | 宿主已是 v3（`PI_MODULE_API_VERSION 3u`）；xiaotian 已迁标准插件 `xiaotian.ir_fence`；ESP 侧写 `esp/modules/<模块名>/`（与目录实际一致） |
| `module-devkit/docs/MAINTENANCE.md` | 教人跑 `tools/sync_sdk_devkit.py`（目标目录已不存在） | 只保留 `sync_module_devkit.py`，写清源→目标与 `different SDK copy` 的处理办法 |
| `docs/native-runtime-modules.md` | mbedtls「不是现有依赖，别 vendored」 | 已内置在 `third_party/deps`，`CMakeLists.txt:158` 默认就指向它 |
| `models/README.md` | 「hypervisord 尚未加载 ONNX，建议仍由规则生成」 | 已加载 `shared_student_int8.orpi` + `head_generic.orpi`，失败才按规则降级 |
| `third_party/README.md` | `deps/<arch>/` | `deps/{include,lib/x86_64-linux-gnu}` |
| `skills/pi-settings-ui/SKILL.md` | 字号「不小于 14px」、`ctest -L interface` 13/13 | 四档字阶最小 17px（对齐 design v1.3）、9/9 |
| `docs/design/*` | 两个 UI 用例「当前 FAILED」、`shapeExtraSmall` 缺失、图标 119/102 | 2026-12-05 起为绿基线（64 cases / 0 error）、`Theme.qml:70` 已有 `shapeExtraSmall`、实际 138/118 |
| `docs/project-code-map.md` | 头部写「ESP 固件不在本仓库」 | 用 `tools/generate_project_code_map.py` 重出（生成器加 vendored 子树汇总，否则 3600 行） |

`docs/devdocs/` 里 21 篇「当时说未做、后来做完了」的日志，按目录约定只在文末补一行
`> 已被 <commit/文档> 取代`，正文不动。

## 5. deb 打包

**改成了两个入口**，因为两个架构的 Qt 来源完全不同：

```sh
sudo ./build_scripts/build_deb.sh          # 本机架构（x86_64），Qt 取 /opt/Qt/6.5.3/gcc_64
sudo ./build_scripts/build_deb_arm64.sh    # 交叉 arm64，Qt 取 toolchain/qt-6.5.3-aarch64/
```

**两个包都把 Qt 打进 `/opt/orange-pi-terminal/qt`**，原因是 Debian 12 源里只有 Qt 6.4，而本项目基线是 6.5.3；让安装时再去拉 Qt 在离线/内网环境里必然失败。`debian/rules` 里本来就按 `DEB_HOST_ARCH` 分了交叉/本机两条路，这次把 `stage-deb.sh` 的 Qt 来源也按架构分支了。

修掉的具体阻塞：

- `stage-deb.sh` 引用的 `orange-pi-net-proxy.service.d/10-policy-bootstrap.conf` **全仓不存在**，`set -e` 下会当场退出，导致后面 polkit 规则、policy、图标、lintian overrides 全装不进去。
- Qt 解包只认分卷 `.part00`，手里只有单文件时会去联网重下 13 个分卷、还读不到本地文件。现在两种形态都认。
- `Depends` 补了 `pkexec`（Debian 12 已从 polkitd 拆出，缺它两条提权链路 100% 失败）、`libvlc5` / `vlc-plugin-base` / `libgstreamer1.0-0` / `libgstreamer-plugins-base1.0-0` / `libmbedx509-1`（缺了 `libterminal_ui.so` 直接加载失败，程序起不来）、整套 xcb 与 WebEngine 依赖、`fonts-noto-cjk`（中文界面）、`ffmpeg` / `espeak-ng` / `avahi-utils` / `udisks2` / `network-manager`。
- `postinst` 以前只做 `systemctl --global enable`。现在会建 `/usr/lib/orange-pi-terminal/modules`（宿主和 worker 都写死这个路径，缺了模块装不进、worker 因 `ReadOnlyPaths` 指向不存在路径直接启动失败）、`/var/lib/orange-pi-terminal/{users,exports}`、`/etc/orange-pi-terminal`，并把 `net-egress.sh` 装到 `orpi-egress.service` 要求的 `/usr/local/sbin/orpi-net-egress.sh`。`net-proxy` 与 `orpi-egress` **故意不 enable**（空策略会拒光所有出站流量），`file-daemon` 会 enable。

提权按「装的时候输一次密码，之后免密」：`polkit` 策略里 `allow_active=yes`，`pkexec` 只对固定的 helper 绝对路径放行，这条是原本就对的，问题只在 `pkexec` 这个包没被声明。

## 6. 验证状态

| 项 | 状态 |
|---|---|
| x86_64 编译 | ✅ 全量目标构建通过，`STARTUP_READY` |
| 程序运行 | ✅ 界面、登录、音乐扫码流程都正常 |
| 全量测试（真机） | ✅ **117/117 全部通过**（2026-12-06 本机实跑，含 `ui_responsive_touch` 88 s、`ui_highdpi_touch` 92 s 两条 UI 审计） |
| CI 排除项 | 新加的 `build-test.yml` 在无头容器里排除 7 条：`signed_package_integration`、3 条 `media_vlc_*`（要真实显示/音频输出）、`runtime_models_state_files`（要真实声卡）、2 条 `ui_*_touch`（llvmpipe 软件渲染下滚动断言等不到）。**这些排除只写在 CI 里，本机与 Pi 真机照常全量跑**；依赖包（`libvlc-dev`/`vlc-plugin-base`/`libpulse-dev`/`libasound2-dev`/`speech-dispatcher`）一个没删 |
| 模板业务逻辑测试 | ✅ `ctest` 100% 通过 |
| 模板固件编译 | ✅ `idf.py build` 通过（1.15 MB / 0x177000 分区） |
| 契约校验 | ✅ `check_contracts.py --check` 通过 |
| 依赖自检 | ✅ `build_scripts/check_deps.sh` 九项全 `[ok]`（本轮补了 JDK 17 / ffmpeg / Xvfb / pkexec / avahi / 中文字体） |
| devkit 导出一致性 | ✅ `module_devkit_sync_check`（476 files verified；本轮把示例固件与 `package_tool.py` 收敛到正式源码） |
| 两条旧断言 | ✅ 已按当前实现更新：`hypervisor_skeleton` 的规则数 8 → **12**（`8e9ba9a` 补了环境 3 条 + 红外 1 条，断言停在趋势那轮）；`schema_tool_contract` 现在先按模板注释把 `sampleRecord` 占位符换成字面量再验 `--strict`，并新增一条用例固定「未替换的占位符在非 strict 只告警、strict 必须失败」 |
| deb 实际出包 | ⚠️ **未验证**——开发机是 Arch 系，没有 `dpkg-buildpackage` / `debhelper`。脚本只做了语法检查（`bash -n` / `sh -n`），需要在 Debian 12 上跑一次 |
| arm64 实机 | ⚠️ **未验证**——树莓派和模块已断开 |
| S3 参考实现身份改造 | ⚠️ 只编过，没烧到实机（README 里标注了） |

## 7. 需要你拍板的两件事

1. **`contracts/` 要不要留在端仓**。你在 `docs/architecture/v2.3-实现差异.md` 里把「端仓没有 contracts/」列为未做项，所以我按补齐的思路加进来了。如果更希望放到边仓或独立仓，我搬。
2. **`docs/agent-handover.md` 要不要并进 `handover.md`**。本轮已按现状重写 `agent-handover.md`（去掉本机绝对路径、旧 HEAD、`sdk/` 目录、已删页面名），两份现在是「仓库地图 vs 换机操作步骤」的分工，没有再重复。若你仍想合成一份，我再合。
