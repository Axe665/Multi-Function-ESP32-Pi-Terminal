// C++ 侧中文文案 → 英文词表。
//
// key 一律是界面上的中文原文（与 qml/I18n.qml 同一套约定），value 是英文。
// 新增调用点：先在源码里写 i18n::t(QStringLiteral("中文原文"))，再把这一条补到这里；
// 如果 I18n.qml 里已有同一条，英文必须与 QML 完全一致（QML 会对自己拿到的
// C++ 字符串再调一次 I18n.t，两边措辞分叉会让同一个词在界面上有两种英文说法）。
//
// 这里只做精确查表：C++ 调用点都是完整句子/整段前缀，没有 QML 那种子串替换。
// 英文为空或缺失时 t() 回落中文，不返回空串。

#include "i18n/Translations.h"

#include <QHash>

#include <atomic>

namespace i18n {
namespace {

// 语言开关。TerminalApplication 启动时按 SystemTools 的 uiLanguage 同步，
// SystemTools::setUiLanguage() 切换语言时再同步一次；用原子量是因为日志/
// 播报链路可能从非 UI 线程进来。
std::atomic_bool &englishFlag()
{
    static std::atomic_bool flag{false};
    return flag;
}

// 中文原文 → 英文。首次调用时构建一次（函数内 static，C++11 起线程安全），
// 之后只读；中文界面根本走不到这里，不付任何代价。
const QHash<QString, QString> &dictionary()
{
    struct Entry { const char *zh; const char *en; };
    static const QHash<QString, QString> table = [] {
        // 按抽取来源分组，方便对照源码。
        static const Entry kEntries[] = {
            // ---- src/ui/MusicService.cpp ----
            {"已保存登录", "Saved sign-in"},
            {"本机音乐 API 启动超时，请检查安装", "The local music API timed out starting — check the installation"},
            {"本机音乐 API 已退出，请运行音乐依赖安装脚本", "The local music API exited — run the music dependency install script"},
            {"缺少音乐 API 或 Node.js，请运行 scripts/install-music-api.sh", "Music API or Node.js is missing — run scripts/install-music-api.sh"},
            {"请输入有效的 API 地址（http/https）", "Enter a valid API address (http/https)"},
            {"联网已关闭", "Network access is off"},
            {"API 请求失败", "API request failed"},
            {"API 返回格式错误", "Malformed API response"},
            {"请先扫码登录", "Scan the QR code to sign in"},
            {"曲目标识无效", "Invalid track ID"},
            {"音源 URL 格式无效（长度 %1，协议 %2）", "Invalid source URL (length %1, scheme %2)"},
            {"音源 URL 缺少主机名", "Source URL has no host"},
            {"只支持 HTTP/HTTPS 音源缓存", "Only HTTP/HTTPS sources can be cached"},
            {"不接受内嵌用户凭据的音源 URL", "Source URLs with embedded credentials are not accepted"},
            {"无法创建本地音频缓存目录", "Could not create the local audio cache directory"},
            {"本地音频缓存空间不足", "Not enough space for the local audio cache"},
            {"音源服务器返回 HTTP %1", "The source server returned HTTP %1"},
            {"音频缓存超过 512 MiB 上限或磁盘空间不足", "Audio cache exceeds the 512 MiB limit or the disk is full"},
            {"写入音频缓存失败：磁盘空间不足", "Could not write the audio cache: disk is full"},
            {"音源服务器没有返回音频数据", "The source server returned no audio data"},
            {"音源数据过短，缓存无效", "Source audio is too short to cache"},
            {"该歌曲暂无音源或播放权限", "This song has no source or playback permission"},
            {"该歌曲仅提供试听，请检查账号权限", "This song is preview-only — check your account permissions"},
            {"已登录", "Signed in"},
            {"二维码已过期，请重新登录", "The QR code expired — sign in again"},
            {"无法写入音频缓存：%1", "Could not write the audio cache: %1"},
            {"写入音频缓存失败：%1", "Failed to write the audio cache: %1"},
            {"提交音频缓存失败：%1", "Failed to commit the audio cache: %1"},
            // ---- src/ui/SystemTools.cpp ----
            {"内置电视频道表缺失: %1", "Built-in TV channel list missing: %1"},
            {"语音播报失败，请检查音频输出：%1", "Speech playback failed — check the audio output: %1"},
            {"无法启动中文语音引擎", "Cannot start Chinese speech engine"},
            {"蓝牙操作失败：%1", "Bluetooth operation failed: %1"},
            {"壁纸必须是本机图片文件", "Wallpaper must be a local image"},
            {"无法设置壁纸：图片无效或尺寸过大", "Invalid or oversized wallpaper image"},
            {"无法设置壁纸：%1", "Could not set the wallpaper: %1"},
            {"壁纸文件路径无效", "Invalid wallpaper path"},
            {"创建失败：路径无效或文件已存在：%1", "Could not create: invalid path or the file already exists: %1"},
            {"已创建文件：%1", "File created: %1"},
            {"创建文件失败：%1", "Could not create the file: %1"},
            {"保存失败：路径无效或文本超过 64 KiB", "Invalid path or text exceeds 64 KiB"},
            {"保存失败：%1", "Could not save: %1"},
            {"已保存：%1", "Saved: %1"},
            {"已创建目录：%1", "Directory created: %1"},
            {"创建目录失败：%1", "Could not create the directory: %1"},
            {"已重命名：%1", "Renamed: %1"},
            {"重命名失败：%1", "Could not rename: %1"},
            {"已删除：%1", "Deleted: %1"},
            {"删除失败（目录必须为空）：%1", "Could not delete (the directory must be empty): %1"},
            {"无法打开：文件路径无效", "Invalid file path"},
            {"已调用系统默认应用：%1", "Opened with the default application: %1"},
            {"系统默认应用打开失败：%1", "Could not open with the default application: %1"},
            {"中文语音引擎不可用：缺少 flite 音色或 espeak-ng", "Chinese speech engine unavailable: no flite voice or espeak-ng"},
            {"当前模块会话仍需要热点，暂不关闭", "Active modules still need the hotspot"},
            {"热点已开启", "Hotspot enabled"},
            {"热点已关闭", "Hotspot disabled"},
            {"热点操作超时，请检查NetworkManager", "Hotspot timed out; check NetworkManager"},
            {"热点操作未完成：%1", "Hotspot operation did not finish: %1"},
            {"NetworkManager返回失败", "NetworkManager failed"},
            {"无法确认实际状态", "Cannot confirm state"},
            {"热点进程无法启动：%1", "Could not start the hotspot process: %1"},
            {"拒绝未知电源操作", "Unknown power action rejected"},
            {"已向系统提交关机请求", "Shutdown requested"},
            {"已向系统提交重启请求", "Restart requested"},
            {"电源操作失败（sudo/systemctl权限不足或系统拒绝）：%1", "Power action failed (sudo/systemctl denied or the system refused): %1"},
            {"退出码 %1", "exit code %1"},
            {"无法启动sudo，未执行电源操作", "Cannot start sudo; power action not executed"},
            {"所选播报输出设备已断开，改回跟随系统", "The selected playback output disconnected; falling back to the system default"},
            {"语音音色不可用：%1", "Voice unavailable: %1"},
            {"语音播报已切换到 %1", "Speech playback switched to %1"},
            {"已开启语音播报测试模式", "Speech test mode on"},
            {"已关闭语音播报测试模式", "Speech test mode off"},
            {"你好，这是当前音色试听效果。", "Hello, this is a preview of the current voice."},
            {"播报输出跟随系统", "Playback output follows the system default"},
            {"播报输出已选择 %1", "Playback output set to %1"},
            {"语音输出切换到 %1", "Speech output switched to %1"},
            {"没有找到无线网卡", "No wireless adapter found"},
            {"断开失败", "Disconnect failed"},
            {"未检测到蓝牙适配器", "No Bluetooth adapter"},
            {"已请求开启蓝牙", "Bluetooth enable requested"},
            {"已请求关闭蓝牙", "Bluetooth disable requested"},
            // ---- src/ui/xiaotian/controller.cpp ----
            {"数据超时，状态未知", "Data timed out — state unknown"},
            {"演示数据 · 未连接真实设备", "Demo data · no real device connected"},
            {"等待设备数据", "Waiting for device data"},
            {"配对文件缺少有效的证书指纹", "The pairing file is missing a valid certificate fingerprint"},
            {"正在连接设备", "Connecting to the device"},
            {"证书指纹不匹配，已拒绝连接（请求未发出）", "Certificate fingerprint mismatch — connection refused (request not sent)"},
            {"设备响应超时", "The device did not respond in time"},
            {"设备不可达：检查模块是否在同一网络", "Device unreachable — check that the module is on the same network"},
            {"通道未启动", "Channel not started"},
            {"设备正忙，请稍后重试", "The device is busy — try again shortly"},
            {"等待设备确认…", "Waiting for the device to confirm…"},
            {"操作失败：", "Failed: "},
            {"设备返回失败", "The device reported failure"},
            {"设备错误：", "Device error: "},
            {"设备返回的 schema 不受支持", "The device returned an unsupported schema"},
            {"实时连接 · 触点拔开不影响无线监测", "Live connection · unplugging the contact points keeps wireless monitoring running"},
            {"正在读取设备状态，请稍后重试", "Reading device status — try again shortly"},
            {"请先通过终端完成身份认证", "Complete identity verification on the terminal first"},
            {"已停止记录", "Recording stopped"},
            // ---- src/ui/ViperBrowserController.cpp ----
            {"browser profile: 无法创建目录 %1", "browser profile: could not create directory %1"},
            {"browser profile: 拒绝非法的 guestId，保持当前 profile 不变", "browser profile: rejected invalid guestId; keeping the current profile"},
            {"quick-session: 文件过大(%1 字节 > %2)，按空会话处理", "quick-session: file too large (%1 bytes > %2), treating as empty session"},
            {"quick-session: 解析失败(%1)，按空会话处理", "quick-session: parse failed (%1), treating as empty session"},
            {"quick-session: 写入失败 %1", "quick-session: write failed: %1"},
            {"广告过滤已关闭，无法安装订阅", "Ad blocking is off — cannot install subscriptions"},
            {"订阅地址必须是 http/https", "The subscription address must be http/https"},
            {"订阅已存在", "The subscription already exists"},
            {"广告过滤已关闭，无需更新订阅", "Ad blocking is off — no subscriptions to update"},
            {"还没有任何订阅规则可更新", "There are no subscription rules to update yet"},
            {"订阅行号越界", "Subscription row out of range"},
            {"切换订阅状态失败", "Could not toggle the subscription"},
            {"删除订阅失败", "Could not remove the subscription"},
            // ---- src/ui/GstVideoItem.cpp ----
            {"GstVideoItem: 纹理创建失败 (%1x%2)", "GstVideoItem: texture creation failed (%1x%2)"},
            {"GstVideoItem: 着色器失败: %1", "GstVideoItem: shader failed: %1"},
            {"播放管线创建失败", "Could not create the playback pipeline"},
            {"播放管线无法启动", "The playback pipeline did not start"},
            {"播放错误", "Playback error"},
            {"连接超时", "Connection timed out"},
            // ---- src/ui/DesktopShell.cpp ----
            {"返回主界面", "Show main window"},
            {"退出终端", "Quit terminal"},
            {"Orange Pi 模块化终端", "Orange Pi modular terminal"},
            // ---- src/ui/PerformanceMonitor.cpp ----
            {"通用 Linux", "Generic Linux"},
            // ---- src/main.cpp ----
            {"platform: Wayland 桌面下 QQuickWidget 会偶发卡帧，改用 xcb（XWayland）", "platform: QQuickWidget stutters on Wayland desktops; switching to xcb (XWayland)"},
            {"chromium: 忽略配置里的 %1，触摸终端强制使用 --touch-events=enabled", "chromium: ignoring the configured %1 — touch terminals force --touch-events=enabled"},
            {"OK: 桌面窗口已呈现，关闭启动日志", "OK: desktop window is up; closing the startup log"},
            // ---- src/core/ConnectionManager.cpp ----
            {"检测到模块", "Module detected"},
            {"正在连接", "Connecting"},
            {"下载功能包", "Downloading package"},
            {"验证签名", "Verifying signature"},
            {"安装功能包", "Installing package"},
            {"等待权限确认", "Awaiting permission"},
            {"加载界面", "Loading UI"},
            {"已连接", "Connected"},
            {"无线已连接，触点已断开", "Wireless connected - Contact detached"},
            {"正在重连", "Reconnecting"},
            {"连接失败", "Connection failed"},
            {"正在断开", "Disconnecting"},
            {"正在卸载", "Unloading"},
            {"已断开", "Disconnected"},
            {"模块指纹格式错误：module_uid 必须是 32 位小写十六进制", "Invalid module fingerprint: module_uid must be 32 lowercase hex characters"},
            {"无法发送绑定请求：设备绑定未初始化", "Cannot send the binding request: device binding is not initialized"},
            {"访客模式无法保存设备绑定", "Guest mode cannot save device bindings"},
            {"请先登录后再发送绑定请求", "Sign in before sending a binding request"},
            {"无法发送绑定请求：%1", "Cannot send the binding request: %1"},
            {"已向设备所有者发送绑定请求，等待对方登录后确认", "Binding request sent to the device owner; waiting for them to sign in and confirm"},
            {"确认后，该模块会绑定到当前用户账户；可在「连接设置 → 我的设备」里随时解绑。", "Once confirmed, the module will be bound to the current account; you can unbind it anytime in Settings → My devices."},
            {"模块已绑定到当前用户", "Module bound to the current user"},
            {"模块「%1」已绑定到当前用户", "Module “%1” bound to the current user"},
            {"热更新失败：", "Hot update failed: "},
            {"模块加载失败：", "Module load failed: "},
            {"未知原因", "Unknown reason"},
            // ---- src/core/EdgePairing.cpp ----
            {"边地址为空", "The edge address is empty"},
            {"无法创建临时目录", "Could not create a temporary directory"},
            {"无法启动 openssl：%1", "Could not start openssl: %1"},
            {"生成 CSR 超时", "Timed out generating the CSR"},
            {"生成 CSR 失败：%1", "Could not generate the CSR: %1"},
            {"读取 CSR/私钥失败", "Could not read the CSR or private key"},
            {"CSR 为空", "The CSR is empty"},
            {"边响应超时", "The edge did not respond in time"},
            {"连不上边", "Cannot reach the edge"},
            {"边返回 %1", "The edge returned %1"},
            {"边没有返回证书", "The edge returned no certificate"},
            {"无法保存设备私钥", "Could not save the device private key"},
            {"无法保存设备证书", "Could not save the device certificate"},
            // ---- src/core/HypervisorClient.cpp ----
            {"未发现边或边端点未配置", "No edge found or the edge endpoint is not configured"},
            {"联网权限未开放「智能建议」通道", "Network permission has not opened the “Smart advice” channel"},
            {"个性化分析已关闭", "Personalized analysis is off"},
            {"云端不可用，本次由终端本地生成", "Cloud unavailable — generated locally on this terminal"},
            {"边在线且已开启自动云推理，夜间建议由边/云端生成；要改用端侧夜间推理，请先关闭「自动云推理」", "The edge is online with automatic cloud inference on, so night advice is generated by the edge or cloud; to use on-device night inference, turn off Automatic cloud inference first"},
            // ---- src/net/NetworkPolicyController.cpp ----
            {"保存已改为异步：请改用 saveAsync 并等待 saveFinished", "Saving is now asynchronous: use saveAsync and wait for saveFinished"},
            {"保存正在进行中", "A save is already in progress"},
            {"需要管理员会话", "Administrator session required"},
            {"管理员 PIN 验证失败", "Administrator PIN verification failed"},
            {"尝试次数过多，请稍后再试", "Too many attempts. Try again later."},
            {"正在验证，请稍候", "Verifying — please wait"},
            {"会话已变化，请重试", "The session changed — try again"},
            {"策略 helper 超时", "Policy helper timed out"},
            {"策略 helper 不存在或不可执行：%1（请先安装 net-policy-helper）", "Policy helper is missing or not executable: %1 (install net-policy-helper first)"},
            {"策略 helper 失败（退出码 %1）", "Policy helper failed (exit code %1)"},
            {"无法启动策略 helper（pkexec 缺失？）：%1", "Could not start the policy helper (pkexec missing?): %1"},
            // ---- src/net/NetworkPolicy.cpp ----
            {"浏览器", "Browser"},
            {"网络电视", "Internet TV"},
            {"天气", "Weather"},
            {"网络校时", "Network time"},
            {"音乐", "Music"},
            {"更新下载", "Update downloads"},
            {"建议 / 模型 API", "Advice / model API"},
            // ---- src/app/TerminalApplication.cpp ----
            {"其他用户", "another user"},
            {"请先登录后再管理设备", "Sign in to manage devices"},
            {"解除绑定失败：%1", "Unbind failed: %1"},
            {"已解除绑定，该设备可以被重新绑定", "Unbound. The device can be bound again."},
            {"修改自动连接失败", "Could not change auto-connect"},
            {"已开启自动连接", "Auto-connect on"},
            {"已关闭自动连接，插入后需手动连接", "Auto-connect off — you will connect it manually after plugging in"},
            {"名称最多 40 个字符", "Name is limited to 40 characters"},
            {"改名失败", "Could not rename the device"},
            {"已更新设备名称", "Device name updated"},
            {"请先登录后再插入演示设备", "Sign in before inserting the demo device"},
            {"插入演示设备失败：%1", "Could not insert the demo device: %1"},
            {"已插入演示设备（仅 --demo 模式）", "Demo device inserted (--demo mode only)"},
            {"模块 %1", "Module %1"},
            {"模块", "Module"},
            {"device pages: 目录不存在（构建树里属正常，设备页现在由插件包提供），设备直连模块将没有界面:", "device pages: directory not found (normal in a build tree; device pages now ship in plugin packages); device-direct modules will have no UI:"},
            {"device page: 目录里没有页面文件，跳过:", "device page: no page file in the directory, skipping:"},
            {"device channel: channel.json 没声明 device_file:", "device channel: channel.json declares no device_file:"},
            {"device channel: 还没有配对文件，模块保持离线:", "device channel: no pairing file yet; the module stays offline:"},
            {"device channel: 配对文件不完整（host/pin_sha256/token）:", "device channel: the pairing file is incomplete (host/pin_sha256/token):"},
            {"device-direct: 没有匹配的页面目录，adapter=", "device-direct: no matching page directory, adapter="},
            {"edge pairing: ORANGE_PI_EDGE_URL 未配置，拒绝明文配对", "edge pairing: ORANGE_PI_EDGE_URL is not set; refusing plaintext pairing"},
            {"edge pairing: 端点不是 https，拒绝配对", "edge pairing: the endpoint is not https; refusing to pair"},
            {"profile: uid_index.key 已随旧用户数据退役 → 之前绑定的卡片需要重新绑定（新密钥会在首次绑卡时生成，旧索引不可恢复）", "profile: uid_index.key retired with the old user data → previously bound cards must be bound again (a new key is generated on the first card bind; the old index cannot be recovered)"},
            {"uid index key unavailable: 无法创建/写入 uid_index.key（权限或磁盘问题）→ 已绑定的卡片会失配，修复后需要重新绑卡", "uid index key unavailable: could not create/write uid_index.key (permissions or disk) → bound cards will stop matching; bind them again after fixing it"},
            // ---- src/app/HeadlessMain.cpp ----
            {"headless: --user-rotate 只在测试构建可用", "headless: --user-rotate is only available in test builds"},
            {"模块配置已加载：%1", "Module config loaded: %1"},
            {"模块配置不可用（继续，模块链路可能无法加载）：%1", "Module config unusable (continuing; the module link may not load): %1"},
            {"无法创建初始管理员（PIN 需符合策略）", "Could not create the initial administrator (the PIN must meet the policy)"},
            {"已创建管理员 %1", "Administrator created: %1"},
            {"创建用户失败，停在 %1 个", "Could not create a user; stopping at %1"},
            {"没有可用用户", "No usable users"},
            {"用户数=%1，轮换间隔=%2 s，轮数=%3，根目录=%4", "users=%1, rotation interval=%2 s, rounds=%3, data root=%4"},
            {"控制桥已打开：%1", "Control bridge opened: %1"},
            {"控制桥打开失败（模块链路不可用）：%1", "Could not open the control bridge (module link unavailable): %1"},
            {"登录失败 user=%1 code=%2", "Login failed: user=%1 code=%2"},
            {"完成 %1 轮，退出", "Completed %1 round(s), exiting"},
            // ---- src/app/DiagnosticRunner.cpp ----
            {"正在测试系统语音播报，音乐和视频应根据设置自动降低音量，播报结束后恢复。", "Testing system speech. Music and video should lower their volume per settings and resume afterwards."},
            // ---- src/hypervisor/AdviceTextWriter.cpp ----
            {"「%1」和最近一周比差得有点多，最好尽快再测一次。", "“%1” is quite different from the past week — measure again as soon as you can."},
            {"「%1」比最近一周的平均值偏了一些，留意下，再测一次看看。", "“%1” is a bit off the past week's average — keep an eye on it and measure again."},
            {"「%1」这一小时一直在往一个方向走，建议再测一次。", "“%1” has been drifting one way for the past hour — measure again."},
            {"「%1」忽高忽低，安静坐一会儿重测会更准。", "“%1” keeps swinging — sit quietly for a moment and measure again for a more accurate reading."},
            {"「%1」很平稳，按平时的节奏留意就行。", "“%1” is steady — just keep an eye on it as usual."},
            // ---- src/transport/PogoControlTransport.cpp ----
            {"PBR1 frame: 接收序号被拒 seq=", "PBR1 frame: receive sequence rejected seq="},
            {"（对端可能已重启）", "(the peer may have restarted)"},
            {"PBR event: 已认证但 bridgeToPiKey_ 长度=", "PBR event: authenticated but bridgeToPiKey_ length="},
            {"（应为 32），丢弃加密帧", "(expected 32); dropping the encrypted frame"},
            {"PBR event: 明文", "PBR event: plaintext"},
            {"（旧固件不支持加密业务帧），按兼容路径处理", "(old firmware does not support encrypted payload frames); using the compatibility path"},
            {"PBR event: 解密成功 auth_seq=", "PBR event: decrypted auth_seq="},
            {"PBR event: auth_seq 被拒 verdict=", "PBR event: auth_seq rejected verdict="},
            {"PBR event: 解密后不是合法 JSON", "PBR event: decrypted payload is not valid JSON"},
            {"PBR event: bridge 事件缺少 uptime_ms（旧固件），跳过 TTL 判龄", "PBR event: bridge event has no uptime_ms (old firmware); skipping TTL ageing"},
            {"PBR event: 重复事件 event_id=", "PBR event: duplicate event event_id="},
            {"PBR event: 分派 event=", "PBR event: dispatch event="},
            // ---- src/core/ConnectionManager.h ----
            {"等待模块", "Waiting for modules"},
            // ---- src/core/HostEventDetector.h ----
            {"PBR event: p0-control-v1 校验拒绝", "PBR event: p0-control-v1 validation rejected"},
            {"PBR event: 按 instance 的序号窗口拒绝", "PBR event: rejected by the per-instance sequence window"},
            // ---- 2026-12 漏译补齐：调用点已存在、词表一直缺的 9 条 ----
            {"开", "On"},
            {"关", "Off"},
            {"是", "Yes"},
            {"否", "No"},
            {"昨天", "Yesterday"},
            {"已关闭脱敏趋势上报", "De-identified trend reporting is off"},
            {"边在线且已开启自动云推理，夜间建议由边/云端生成；", "Edge is online with automatic cloud inference on, so nightly advice comes from the edge/cloud; "},
            {"不能连接本机热点 %1：连上后模块与边链路都会断", "Cannot join the local hotspot %1: connecting would drop modules and the edge link"},
            {"这是本机自己广播的热点", "This is the hotspot broadcast by this device"},
        };
        QHash<QString, QString> words;
        words.reserve(int(sizeof(kEntries) / sizeof(kEntries[0])));
        for (const Entry &entry : kEntries) {
            const QString zh = QString::fromUtf8(entry.zh);
            const QString en = QString::fromUtf8(entry.en);
            // 空英文 = 漏翻译。宁可回落中文，也不让界面出现空串。
            if (!zh.isEmpty() && !en.isEmpty()) words.insert(zh, en);
        }
        return words;
    }();
    return table;
}

}  // namespace

QString t(const QString &zh)
{
    if (zh.isEmpty() || !englishFlag().load(std::memory_order_relaxed))
        return zh;
    const QHash<QString, QString> &words = dictionary();
    const auto it = words.constFind(zh);
    return it == words.constEnd() ? zh : it.value();
}

bool english()
{
    return englishFlag().load(std::memory_order_relaxed);
}

void setEnglish(bool on)
{
    englishFlag().store(on, std::memory_order_relaxed);
}

}  // namespace i18n
