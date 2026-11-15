# 第三方清单与致谢依据

本文件是「开发者与感谢」页面（`pi_terminal/qml/CreditsPage.qml`）的数据依据，
同时记录再分发时必须补齐的许可证缺口。

最后核对：2026-11-15。证据列全部是仓库内相对路径；没有证据的一律写「未确认」，
不做推断。

---

## 一、平台与框架

| 名称 | 版本 | 许可证 | 用途 | 证据 |
|---|---|---|---|---|
| Qt 6 | 6.5.3（构建实测） | **未附文本**；Qt 6 为 LGPLv3 / GPLv3 / 商业三选一 | 全部 UI、网络、媒体、蓝牙 | `pi_terminal/CMakeLists.txt:42`、`pi_terminal/CMakePresets.json:22` |
| Qt WebEngine（含 Chromium） | 随 Qt 6.5.3 | LGPLv3（Qt 侧）+ Chromium 自带 BSD 等混合 | 内置浏览器 | `pi_terminal/CMakeLists.txt:465-466` |
| Qt QuickTemplates2 **私有 API** | 6.5.3 | 同 Qt，但私有 API 不承诺 ABI | `QQuickTheme` 字体注入 | `pi_terminal/CMakeLists.txt:51,735`、`src/main.cpp:26` |
| ESP-IDF | 5.5.4 | 未附文本 | 固件构建框架 | `module-devkit/docs/ESP-TOOLCHAIN.md:11` |
| FreeRTOS / lwIP / esp_wifi / esp_lcd / NimBLE / cJSON / mbedTLS(固件) | 随 IDF 5.5.4 | 未附文本 | 固件 RTOS、网络、BLE、JSON | `sdk/esp-firmware/esp/S3_Pi_Module/main/CMakeLists.txt:3`、`.../sdkconfig.defaults:7-9` |
| LVGL | 8.4.0 | MIT | 固件 LCD 界面 | `sdk/esp-firmware/esp/shared/lvgl/LICENCE.txt:1` |

实际链接的 Qt 模块（`ldd` 实测，共 24 个）：
Bluetooth, Core, DBus, Gui, Multimedia, Network, OpenGL, Positioning, PrintSupport,
Qml, QmlModels, Quick, QuickControls2, QuickTemplates2, QuickWidgets, SerialPort,
StateMachine, Svg, TextToSpeech, WebChannel, WebEngineCore, WebEngineQuick,
WebEngineWidgets, Widgets。

> QtQuick3D **没有被使用**，不要写进致谢页。

---

## 一·五、运行期外部命令与系统服务

这些不是链接进来的库，但属于分发与运行的真实依赖，致谢/依赖页应单列，
不宜混在「感谢开源项目」里。

| 命令 | 用途 | 证据 |
|---|---|---|
| `nft` | 内核出站白名单（按 cgroup 放行 34001–34007） | `pi_terminal/packaging/net-egress.sh:42`、`orpi-egress.service:14` |
| `python3` | 桌宠图集转换、模块包校验、安装 helper | `PetLibrary.cpp:94`、`PackageReceiver.cpp:61`、`ConnectionManager.cpp:792` |
| `espeak-ng` | 中文语音回退（`-v cmn-latn-pinyin`） | `SystemTools.cpp:379,1385` |
| `flite_zh` | 中文语音主引擎（随包自建） | `SystemTools.cpp:1165,1261,1376` |
| `ffprobe` / `ffmpeg` | 本地音乐元数据与封面提取 | `SystemTools.cpp:85,111` |
| **`ncm-cli`（@music163/ncm-cli）+ `mpv`** | 网易云搜索与播放 | `SystemTools.cpp:126,208`、`MusicPlayback.cpp:159,166,189` |
| `node` | 本地音乐 API 服务 | `MusicService.cpp:93` |
| `x-terminal-emulator` + `bash` | 跑 `ncm-cli configure/login` | `SystemTools.cpp:177,188` |
| `nmcli` | WiFi 扫描/连接/热点/掉线切换 | `SystemTools.cpp:880,882,1530,1559,1713,1768` |
| `systemctl` | 模块 worker、file-daemon、电源 | `ModuleWorkerClient.cpp:43,52,148`、`FileApiBroker.cpp:91` |
| `pkexec` | net-policy-helper、module_install_helper | `NetworkPolicyController.cpp:210,216` |
| `openssl` | 配对 CSR 生成 | `EdgePairing.cpp:259` |
| `avahi-browse` / `avahi-publish-service` | mDNS 服务发现与广播 | `EdgeDiscovery.cpp:126`、`DeviceAdvertiser.cpp:73` |
| `udisksctl` | U 盘挂载 | `RemovableStorage.cpp:129,146` |
| `pactl` | 音量与静音 | `SystemVolume.cpp:47,78` |
| `llama-cli`（随包） | 建议文案推理 | `AdviceTextWriter.cpp:132` |

随包自研子进程（不属于第三方，仅备查）：`network_proxy`、`hypervisord`/`mt-hypervisor`、
`orange-pi-file-daemon`、`kdf-worker`、`trend-mlp`。

系统服务（`pi_terminal/packaging/`）：`pi-module-terminal`、`orange-pi-net-proxy`、
`orange-pi-worker@`、`orange-pi-file-daemon`、`mt-hypervisor`（含 `.socket`）、
`hypervisord.user`、`orpi-egress`、`orpi-wifi-failover`（含 `.timer`）、`orpi-headless`，
外加一个 polkit 动作与一条 polkit 规则。

> `50-orpi-worker.rules` 名字像 udev 规则，实际是 polkit JS 规则；仓库里没有 udev 规则。

---

## 二、嵌入的库

| 名称 | 版本 | 许可证 | 用途 | 证据 |
|---|---|---|---|---|
| **Viper-Browser** | commit `c1738786` | **GPL-3.0-or-later** | 浏览器内核（请求过滤、书签、历史、下载） | `third_party/Viper-Browser/LICENSE:1-2`、`docs/viper-browser-port.md:4` |
| CMU Flite | 2.2 | BSD 风格（CMU） | 中文 TTS 音节引擎与英文前端 | `third_party/flite/COPYING:1-8`、`third_party/flite/PROJECT-NOTES.md:6` |
| llama.cpp（libllama/libggml） | 0.9.0 / 0.29.0 | 未附文本（上游 MIT） | 端侧 GGUF 推理子进程 | `pi-stage653/usr/libexec/orange-pi-terminal/llama/`、`docs/devdocs/128-*.md:10` |
| SQLite（amalgamation） | 3.50.4 | public domain | 供 Viper 内部使用 | `third_party/sqlite-amalgamation/sqlite3.h:4,149` |
| SQLCipher | 3.4.1 | public domain + BSD-3（Zetetic crypto） | 加密用户库、审计日志 | `third_party/deps/share/doc/libsqlcipher-dev/copyright:8,15` |
| OpenSSL（libcrypto） | 3.0.13 | 未附文本（上游 Apache-2.0） | AEAD、PBKDF2/HKDF、HMAC | `third_party/deps/include/openssl/opensslv.h:77` |
| mbedTLS | 2.28.8 | **Apache-2.0 或 GPL-2+**（双许可） | ECDSA P-256 主机身份、配对 CSR | `third_party/deps/share/doc/libmbedtls-dev/copyright:8` |
| GStreamer | 头文件 1.24.2（amd64）/ 1.22.0（arm64） | LGPL-2.0+，仓库无文本 | 自研播放内核（appsink 管线） | `third_party/gst/amd64/include/gstreamer-1.0/gst/gstversion.h:51`、`third_party/gst/arm64/plugins/MANIFEST.json` |
| GLib / GObject | 2.80.0 | 未附文本（上游 LGPL-2.1+） | GStreamer 底层 | `third_party/gst/amd64/include/glib-arch/glibconfig.h:116` |
| **GStreamer 插件 ugly + libav** | 1.22.0 / 1.24.1 | **GPL-2+**（a52dec、x264、FFmpeg 系） | 解码插件随包分发 | `third_party/gst/arm64/plugins/MANIFEST.json`、`third_party/gst/amd64/plugins/MANIFEST.json` |
| libvlc（VLC 3.x SDK） | 未确认（约束 3.0≤x<4.0） | 未附文本（上游 LGPL-2.1+） | 本地视频后端 | `third_party/vlc/CMakeLists.txt:21`、`ldd` 显示 `libvlc.so.5` |

> `third_party/vlc/` 里的 `VlcVideoItem` 是**本项目自己写的适配层**，不是第三方代码；
> 致谢应写被链接的 VLC，而不是这个目录。

---

## 三、数据、词典与模型

| 名称 | 版本 | 许可证 | 用途 | 证据 |
|---|---|---|---|---|
| Rime `rime-pinyin-simp` | — | Apache-2.0 | 拼音字表（源自 Android 拼音输入法） | `pi_terminal/assets/pinyin/SOURCES.md`、`AUTHORS` |
| PyPinyin | 0.55.0 | MIT | 词组表（47,111 条） | 同上 |
| jieba | — | MIT | 词频排序 | `pi_terminal/assets/pinyin/JIEBA-LICENSE` |
| mozillazg `pinyin-data` / `phrase-pinyin-data` | — | MIT | TTS 词库读音 | `pi_terminal/assets/tts/README.md` |
| ekho | — | GPL-2.0+ | **仅用于核对音节表，产物不含其代码或录音** | 同上 |
| `@neteaseapireborn/api` | 4.29.7 | 未确认（仓库内无 `node_modules`） | 在线音乐 API 本地服务 | `pi_terminal/music_api/package.json` |
| Gemma 3 270M（`advice-270m`） | q4_0 | **Gemma Terms of Use** | 端侧中文建议文案 | `pi-stage653/.../models/advice-270m/MODEL-CARD-pruned.md:8,13` |
| `shared_student` | 0.1.0 | 本项目自训（合成数据） | 21 维特征 → info/watch/alert | `models/manifest.json:6-30` |
| Ark-Models（阿米娅） | commit `8a3857c2` | **非商业**，鹰角网络版权 | 桌宠图集 | `pi_terminal/assets/arkpets/SOURCES.json`、`NOTICE.md` |

---

## 四、字体与图标

| 名称 | 版本 | 许可证 | 用途 | 证据 |
|---|---|---|---|---|
| Google Sans | — | **OFL 1.1**（含商标条款） | 终端主字体 | `pi_terminal/assets/fonts/SOURCES.json`、`OFL.txt`、`TRADEMARKS.md` |
| Roboto Regular | — | Apache-2.0 | 固件 LCD 数值字体 | `module-devkit/examples/smart-planter/firmware/components/ui_env/fonts/Roboto-LICENSE.txt` |
| Noto Sans CJK SC | 2.004 | OFL 1.1 | 固件 LCD 中文子集 | 同目录 `Noto-CJK-COPYRIGHT.txt` |
| Google Material Icons Round | — | Apache-2.0 | 205 个 UI 图标 | `pi_terminal/qml/icons/material/SOURCES.json`、`LICENSE` |

---

## 五、外部服务与数据源

| 服务 | 用途 | 证据 | 备注 |
|---|---|---|---|
| 百度（`https://baidu.com`） | 浏览器默认首页 | `third_party/Viper-Browser/src/core/settings/Settings.cpp:194,205` | 第三方检索服务 |
| 百度（HEAD） | 音乐连通性探测 | `SystemTools.cpp:151` | 纯连通性检查，无需致谢 |
| StartPage / Google / DuckDuckGo / SearX | 浏览器搜索引擎 | `third_party/Viper-Browser/src/app/assets/search_engines.json:2,6,10,14,20` | 各自商标与条款 |
| Open-Meteo（含 geocoding） | 天气（默认源） | `qml/WeatherMath.js:297,335` | **署名要求 CC BY 4.0，已落实于 `WeatherMath.js:842-847`** |
| MET Norway | 天气（默认源二） | `WeatherMath.js:322` | **CC BY 4.0 + NLOD，已落实** |
| OpenWeatherMap | 天气（可选，需 key） | `WeatherMath.js:314-317` | **CC BY-SA 4.0，已落实** |
| worldtimeapi.org / timeapi.io | 校时 | `qml/TimeSync.qml:45,46,236,296` | 冗余双源 |
| 网易云音乐（music.163.com） | 在线音乐，经 `ncm-cli` | `MusicService.cpp:90,101` | 第三方内容服务 |
| `@neteaseapireborn/api` 本地服务 | 音乐 API（`127.0.0.1:3000`） | `music_api/server.cjs:7` | **MIT，npm 上已 deprecated** |
| best-fan/iptv-sources | 网络电视源（74 条 m3u8） | `pi_terminal/assets/tv/china.json:2`、`SOURCE.md:26-30` | **第三方聚合、非官方授权、仅个人使用** |
| gitee / imgur | 台标图片 | `assets/tv/china.json:12,30,47` | 仅显示用途 |
| raw.githubusercontent.com / api.github.com | 桌宠模型下载 | `character_worker.py:25,48,159` | — |
| repo.maven.apache.org | Spine 转换器 JAR | `deb-packaging/dependencies.md:52` | 哈希锁定 |
| 边端私域（`ORANGE_PI_EDGE_URL`） | 配对兑换 `/api/v1/pair/redeem` | `TerminalApplication.cpp:596-607` | 自建服务 |
| L1-out（`ORANGE_PI_L1OUT_ENDPOINT`） | `/v1/model/trend`、`/v1/cert/renew` | `L1OutClient.cpp:212,265,352` | 自建服务 |
| MQTT 8883（TLS+mTLS） | 模块上行 | `HypervisorOutboxSender.cpp:99-117` | 自建 Broker |
| HyperVisor IPC | 本机推理 | `/run/mt-hypervisor/hypervisor.sock` | 本地 Unix socket |

> **运行期没有任何云端 AI 端点**。Qwen3.5-9B / Ollama 只出现在训练文档里
> （`docs/devdocs/117-*:248`），不要写进运行期依赖。
>
> 发现一处文档与代码不一致：`qml/Main.qml:3451` 的注释称默认首页已移除，
> 但 Viper 的设置迁移逻辑仍在写入 `baidu.com`（`Settings.cpp:194,205`）。

## 六、工具、参考与生成器

| 名称 | 许可证 | 用途 | 证据 |
|---|---|---|---|
| Anatomy | MIT © 2026 Ryan | 连接工作台 SVG 几何生成（commit `1482e846`） | `docs/showcase/README.md` |
| YesPlayMusic 0.4.11 | MIT | **仅算法/交互参考，不构建不部署** | `third_party/YesPlayMusic/LICENSE` |
| Spine Runtime 3.8.99.1 | 商业授权（Esoteric Software） | 离线导出桌宠图集，**运行时不加载** | `pi_terminal/assets/arkpets/SPINE-RUNTIMES-LICENSE.txt` |
| libGDX 1.12.1 | Apache-2.0 | 同上，离线导出工具 | `pi_terminal/assets/arkpets/SOURCES.json` |

---

## 七、非商业素材（必须在致谢页单独标注）

| 素材 | 限制 | 证据 |
|---|---|---|
| 语音音色（晓晓/云扬/云希） | 微软 Edge 神经网络语音，受微软服务条款约束 | `pi_terminal/assets/voices/NOTICE.md` |
| 语音音色（Kasumi/Arisa/Rimi 等 6 套） | GPT-SoVITS 克隆的第三方角色音色，角色版权不属于本仓库 | 同上 |
| 桌宠阿米娅 | 明日方舟素材，上游明确禁止商用 | `pi_terminal/assets/arkpets/NOTICE.md`、`ARK-MODELS-NOTICE.md` |
| 默认铃声 | 《うちゅうのふしぎ》节选，非商业测试素材 | `pi_terminal/assets/ringtones/NOTICE.md` |
| 网络电视源 | 第三方公开聚合流，非官方授权分发 | `pi_terminal/assets/tv/SOURCE.md` |

---

## 八、再分发缺口（定稿前必须处理）

1. **Viper-Browser GPL-3.0 与项目自称 MIT 冲突。**
   Viper 是静态库，被链进 `terminal_system` 与主程序（`pi_terminal/CMakeLists.txt:466,733`）。
   GPL-3.0 没有 linking exception，分发二进制即要求整个衍生作品以 GPL-3.0 授权并提供
   完整对应源码。而 `debian/copyright:6-8` 写的是 `Files: * → MIT`，
   `README.md:324` 又写「未提供统一 LICENSE」。三处口径必须统一。
   仓库已经在 `CMakeLists.txt:1405-1407` 把 Viper 全量源码装进交付包，说明实际走的是
   GPL 合规路径——缺的是把 `debian/copyright` 和 README 一起改过来。

2. **四类二进制随包但不带许可证文本。**
   - Qt 6.5.3 运行时（`debian/stage-deb.sh:49` 打进 `/opt/orange-pi-terminal/qt`，无 LGPLv3 文本）
   - `pi_terminal/third_party/llama-aarch64/`（24 MB，无 LICENSE）
   - `third_party/gst/`（519 个 `.so` / 51 MB，只有 `MANIFEST.json`，内含 GPL 的 `plugins-ugly` 与 `libav`）
   - `third_party/deps/`（OpenSSL / mbedTLS / SQLCipher，286 个文件，无 LICENSE）
   安装规则里 `install(...)` 只覆盖素材类 7 项，上述全部漏装。

3. **SQLCipher 的 BSD-3 条款要求在文档中复现版权声明与免责声明**
   （`third_party/deps/share/doc/libsqlcipher-dev/copyright:13-15`），当前安装树不满足。

4. **安装清单有两处漏项**（已在 `pi-stage653/` 产物里核实）：
   - `JIEBA-LICENSE` 只做了 qrc 嵌入（`CMakeLists.txt:712`），没进 `install`（`:1414`），
     导致 deb 的 `licenses/pinyin/` 缺 jieba 授权文件；
   - `assets/tts/README.md`（`zh_dict.bin` 的来源与 MIT 声明）没有安装（`:552` 只装 `.bin`），
     等于 `zh_dict.bin` 失去了来源说明。

5. **`ncm-cli` 没有版本锁定，也没有许可证文本。** 它是运行期真实依赖
   （`SystemTools.cpp:126,208`），但仓库既不随附也不约束版本，只要求用户自装。

6. **mbedTLS 是 Apache-2.0 或 GPL-2+ 双许可**，选哪个影响整包许可策略，需要明确。

7. **仓库根没有 LICENSE / COPYING。** 致谢页讲完「感谢谁」之后，别人一定会问
   「你们自己是什么许可」。

---

## 九、来源未确认（不能假设可自由再分发）

| 资源 | 问题 | 证据 |
|---|---|---|
| `pi_terminal/qml/assets/pastel/` 四个文件 | 仅在打包清单里写作「Pastel O1 品牌资源」，无 URL、无 SOURCES、无 LICENSE | `CMakeLists.txt:715-723` |
| `pi_terminal/qml/icons/browser-new-tab.svg` | `icons/NOTICE` 未覆盖，但被 `CMakeLists.txt:709` 打进 qrc | 同上 |
| `pi_terminal/assets/orange_pi_terminal.svg` | 无作者/许可声明 | 仓库内无来源 |
| `ncm-cli` | 见第八节第 5 条 | `SystemTools.cpp:126` |

另外 `models/` 是双轨的，致谢页要分开说：
`models/`（仓库根）只有元数据与 manifest，ONNX 走 GitHub Release `model-v1`；
`pi_terminal/models/` 下实际存在 84 MB / 249 MB 的 `.gguf` 与 19 MB 的 `.orpi` 包。
其中 `advice-*.gguf` 的模型卡自述「Gemma Terms，内部基线，未过法务，暂不对外交付」
（`pi_terminal/models/advice/MODEL-CARD-pruned.md:13`）——**这类模型不适合进致谢页**，
应先确认是否随交付物分发。

---

## 十、致谢页落地建议

现在的 `CreditsPage.qml` 只有「开发者 / 感谢」两个 tab、每行只有 `{name, badge, tag}`，
放不下 40+ 条带许可证与链接的条目。建议改成三段：

1. **开发者**（保留现状）
2. **开源项目**：按「平台 / 库 / 数据 / 素材 / 工具」分组，每行显示
   名称 + 许可证徽标 + 版本，点开显示来源链接与完整许可文本
3. **特别说明**：非商业素材与第三方服务条款，以及「本项目自身许可」声明

许可证一栏建议只写有证据的；查不到就写「见上游」，不要猜。
