# 联网权限（默认拒绝 + 管理员 root 策略）

> 2026-12-04 审计后修订：见文末变更记录

> 实现：`pi_terminal/src/core/NetworkGate.{h,cpp}`（独立库 `terminal_gate`）、
> `pi_terminal/src/net/NetPolicy.cpp`（策略 JSON 的唯一构造点）、
> `pi_terminal/src/net/NetChannels.h`（端口/通道名单一来源）、
> `pi_terminal/src/ui/TimeSyncClient.{h,cpp}`（校时 C++ 传输层）、
> `pi_terminal/src/net/NetworkPolicy.{h,cpp}`（root 策略模型）、
> `pi_terminal/src/net/NetworkPolicyController.{h,cpp}`（QML 读取/保存）。
> 持久化：**root:root 0644** 的 `/etc/orange-pi-terminal/network-policy.json`，
> 由 Polkit/pkexec 调 `net-policy-helper` 写入；QSettings `net/*` 不再生效。

## 为什么单独成一个库

`NetworkGate` 原本在 `terminal_core` 里，但真正要用它的调用方分布在
`terminal_music`（音乐）、`terminal_ui`、`terminal_system`（浏览器）里，
而这些库**不链** `terminal_core`（反向链接会成环）。

所以把它抽成只依赖 `Qt6::Core` 的静态库 `terminal_gate`；实际消费者是 `terminal_core`、
`terminal_music`、`terminal_system`（`terminal_ui` 不直接链），
且 `terminal_gate` 自己不碰 QSettings —— 持久化放在 app 层，单元测试构造出来的
gate 不会读写真实配置。

## 语义

| 项 | 行为 |
| :--- | :--- |
| 总开关 | 运行期紧急总闸，默认开；它不授予任何应用权限 |
| 八个应用开关 | 浏览器 / 网络电视 / 天气（含其它 QML XHR）/ 网络校时 / 音乐 / 更新下载 / 模型建议（34007）/ 桌宠资源（34008）；**advice 默认放行，其余七个默认拒绝**（有意偏差，见下） |
| 应用授权 | 只有管理员能改；保存前重验管理员 PIN（1 次/秒、5 次锁定） |
| 目的地边界 | 应用开关打开后只允许公网；本机/私网/链路本地/组播一律拒绝 |
| 本地 Node 例外 | 只有 `music` 通道允许 `http://127.0.0.1:3000` |
| 总开关关闭 | 所有功能一律拒绝；**应用开关状态保留**，重新打开总开关即原样恢复 |
| 判定入口 | 调用方在发请求前问 `allow(purpose)`；代理再按通道 + 公网目的地执行第二道 |
| 在途请求 | 阻止新建；持续连接（在线播放/流）立即停；一次性请求允许跑完 |
| 本地功能 | 不受影响：本地音乐、本地视频、文件、模块的 BLE/LAN 链路都不经此门 |

`allow()` 的字符串入口支持带后缀的老写法（如 `music.api`），按前缀映射到对应功能；
未知用途按 `Other` 处理——总开关开着就放行，不会被误拦。

`NetworkGate` 里的 `*Allowed_` 成员只是**运行期快照**，不写盘。原 `setAdviceAllowedFromUi()`
这个本地覆盖入口已经删除（`NetworkGate.h:188` 的注释记着），QML 侧没有直写开关——联网权限页
（`qml/NetworkPermissionsPage.qml`）只编辑草稿，保存走 `NetworkPolicyController` → polkit
→ `net-policy-helper` 写 root 策略，再 `refresh()` 回灌 gate。想改开关必须落盘，绕不过去。

## 持久化与首次启动

| 文件 | 内容 |
| :--- | :--- |
| `/etc/orange-pi-terminal/network-policy.json` | `orpi-net-policy-v2`：八个应用 `enabled`，无 hosts |
| `/run/orpi-net-proxy/policy.json` | 宿主按当前 gate 生成的运行期代理策略（version 5） |

- 策略文件缺失/损坏 = **默认拒绝**，不会从旧 QSettings 继承；升级后管理员要重新授权。
- 策略是 root:root 0644：完整性由 root 保证，应用只需读；普通用户/访客不能写。
- 保存链路：QML → `NetworkPolicyController::save()` → 管理员 PIN → `pkexec`
  → `net-policy-helper`（校验 v2 schema）→ 原子写 → 重新加载 → 更新 gate/代理。
- **`pkexec` 这一步不再要 root 密码**：`packaging/com.orangepi.terminal.network-policy.policy.in`
  把 action 的 `allow_active` 设成 `yes`（`allow_any`/`allow_inactive` 仍是 `no`），
  和星火应用商店 `store.spark-app.ssinstall.policy` 用的是同一套办法——安装时把策略文件
  装进 `/usr/share/polkit-1/actions/`，之后 `pkexec` 只对
  `/opt/orange-pi-terminal/libexec/orange-pi-terminal/net-policy-helper` 免密。**root 只在安装那一次需要**。
  免密的能力上限被 helper 钉死：生产编译不接受 `--policy`（任意路径只存在于测试构建），
  入参 ≤64 KiB、必须是 JSON 对象、过 `NetworkPolicy::parse` 结构校验，只能写
  `/etc/orange-pi-terminal/network-policy.json` 这一个固定路径，不执行任何命令。
  管理员 PIN 重验仍然是保存的前置条件，免密只是去掉了系统级的二次认证。
- v1 策略可读：启用状态保留，旧 `hosts` 字段丢弃；新写入一律 v2。
- 旧六个 QSettings 键只作为升级前的历史数据，不再参与判定。

## 与本机代理（Clash/Mihomo 等）共存

- fake-IP 模式下系统 DNS 把所有域名解析到 `198.18.0.0/15`（RFC 2544 保留段）。
  这个段在公网没有真实服务，出现它只可能是本机代理在做占位，域名本身仍是公网域名，
  中转由那个代理完成。
- 因此 `PublicNetwork` 默认**放行**该段（`isProxyFakeIp`），不必关代理、也不必改
  redir-host。内网、回环、链路本地、CGNAT 仍然拒绝，边界没有整体放开。
- 需要严格判定时设 `ORANGE_PI_STRICT_PUBLIC_NETWORK=1`（出借/审计场景）。
- 代理自身的出站仍受 `orpi-egress` 的 nftables 规则约束；这条改动只影响
  「解析结果算不算公网」这一层判定。

## 各功能的接入点

| 功能 | 判定位置 | 关闭后的表现 |
| :--- | :--- | :--- |
| 天气 | `WeatherEngine.qml` 的 `refresh()` / `probe()` / `search()` | 不发请求；保留缓存并显示「联网已关闭」 |
| 校时 | `TimeSync.qml` 的 `doSync()` + `TimeSyncClient::fetch()` | C++ 传输层先查 `allow("timesync")`；不发请求；手动校时说明原因，自动校时只更新状态行 |
| 音乐 | `MusicService::request()` 与整曲缓存下载 | 不拉起本机 Node、不发请求，回调「联网已关闭」 |
| 浏览器 | Viper 的 `RequestInterceptor::interceptRequest()` 开头 | **所有**请求就地取消（含主文档），页面显示 `ERR_BLOCKED_BY_CLIENT` + 页内横幅 |
| 网络电视 | `tv` 代理通道（`GstVideoItem` 的 `souphttpsrc proxy=`） | CONNECT/请求被拒 → 拉流失败；没有应用层 `allow(Tv)` 调用，页内无专门提示 |
| 更新下载 | 预留 `updates` 34006 通道；当前没有更新器 | 一律拒绝；未来实现必须走代理 |

## 出站代理（C/S）

前面那些判定都在**应用层**——新代码忘了调用 `allow()` 就绕过去了。为了让"不能联网"有真正的
边界，另起一个本地出站代理进程，八条网络栈按通道接进来。

```
音乐 NAM ─────┐
QML XHR(天气) ─┼─→ HTTP 代理 127.0.0.1:34001–34008 ─→ 外网
校时 C++ QNAM ─┤        （代理按"哪个端口收到连接"判通道）
WebEngine ────┤
GStreamer ────┘
```

| 通道 | 端口 | 接法 |
| :--- | ---: | :--- |
| `browser` | 34001 | Chromium 参数 `--proxy-server=http://127.0.0.1:34001`（`QQuickWebEngineProfile` 没有 proxy API，只能在 `main.cpp` 里启动前设）+ `--disable-quic` |
| `music` | 34002 | `MusicService::setNetworkProxy()`，宿主注入；本机 Node 音乐 API 的每个请求再通过 `query.proxy` 让 API 自己的 axios 出站也走该通道（它在 app.slice 内直连会被出站规则拦掉） |
| `tv` | 34003 | `souphttpsrc` 的 `proxy=` 属性 |
| `qml` | 34004 | `QQmlEngine::setNetworkAccessManagerFactory()` 提供的 NAM 默认带代理；**只跟 Weather 开关** |
| `timesync` | 34005 | `TimeSyncClient` 的独立 QNAM；只跟校时开关，关天气不再连坐校时 |
| `updates` | 34006 | 预留；当前没有更新器 |
| `advice` | 34007 | 模型/建议 API（方案 §4.7）；**默认放行**——这是对 §4.7「默认关闭」的有意偏差，理由是「边存在即自动上报云推理」（`src/core/NetworkGate.h:181`、`src/net/NetworkPolicy.cpp:85-88`）。用户可在联网权限页把 advice 关掉并保存（写入 root 策略文件），关闭时模型层走本地路径 |
| `pet` | 34008 | 桌宠资源下载：`PetLibrary` 启动 `character_worker.py` 时注入 `HTTPS_PROXY` / `HTTP_PROXY=http://127.0.0.1:34008`（已有同名变量则不覆盖）；**默认关**，关着桌宠装不了角色 |

**策略**由宿主写 JSON（生产 `/run/orpi-net-proxy/policy.json`，开发回退到
`$XDG_RUNTIME_DIR/orange-pi-net-policy.json`），代理由 `QFileSystemWatcher` 热载。
先写策略、再拉起代理，读不到文件时代理**全拒**（缺键也按拒——宁可拒绝，不因拼写错误
静默放行）。策略 `version` 为 5（`NetChannels::PolicyVersion`），`channels` 含
browser/music/tv/qml/timesync/updates/advice/pet 八项；每项只有
`{"enabled":true}`，没有域名 allowlist。代理对每个目标做公网地址校验。
版本历史：v1 四通道、v2 加 timesync、v3 加 updates 并带 host allowlist、v4 去掉 allowlist、v5 加 pet。

**协议**是标准 HTTP 代理：CONNECT 隧道 + 明文 HTTP 的 absolute-URI 请求，不做 MITM。
非 CONNECT 请求会改写成 **origin-form**（只留 path+query），并清掉
`Proxy-Connection`、`Proxy-Authorization`、`Connection` 提名的头、
`TE/Trailer/Upgrade/Keep-Alive`，保留 Host 与 body。状态码：

| 状态 | 含义 |
| ---: | --- |
| 400 | 请求行/绝对 URI/头非法，或对非 CONNECT 用了 https |
| 403 | 通道被策略关闭，或目标不是公网地址 |
| 502 | 上游不可达或握手超时 |

客户端能看到“被策略拒”与“网络坏了”的差别：

- Qt Network → `ContentAccessDenied`
- WebEngine → `ERR_TUNNEL_CONNECTION_FAILED`
- GStreamer → 连接失败

**故障**：主程序看护代理进程，退避重启（最多 5 次）；期间八条栈都指向没人监听的端口
= 全部失败，不会偷偷直连（fail-closed）。

**运行期回写**：`NetworkGate::settingChanged → writeNetPolicy()` 在
`startNetworkProxy()` 之前连接。这样即使探测到 systemd 代理已存在、函数提前返回，
之后改开关仍会重写策略文件（旧实现把连接放在探测之后，生产形态下策略会冻结在启动瞬间）。

**公网边界**：应用开关打开后，代理仍拒绝回环、RFC1918 私网、链路本地、唯一本地、
组播、广播与保留地址；域名先解析并检查全部地址。唯一例外是 `music` 的
`http://127.0.0.1:3000`。浏览器/电视启用后也只做公网 HTTP(S)。

**advice 边界（方案 §4.7）**：`advice` 34007 只允许「局域网 HTTPS（边/云）」：
目标地址必须是 RFC1918（10/8、172.16/12、192.168/16）或 CGNAT（100.64/10），
`::ffff:a.b.c.d` 按内嵌 IPv4 判定；端口只放行 443/8443。回环（127/8、::1、
`localhost`）显式拒绝——它是端内本机服务，不是边/云，否则 34007 会成为访问本机
任意 HTTPS 服务的跳板。拒绝日志带具体原因：`advice-target-loopback`、
`advice-port-not-https`、`advice-target-not-lan`、`advice-target-unresolved`。

**已知偏差（端口白名单）**：非 `advice` 通道对公网只做地址校验、不限端口，
`CONNECT host:22/25/3306` 也会被放行。CONNECT 看不到 URL 路径，端口是唯一可用的
粗粒度约束；当前产品口径是功能优先、保持行为不变，端口白名单留待后续。这与本文
「只允许公网 HTTP(S)」的功能语义有偏差，属已知风险
（`ProxyServer::targetAllowed` 内已有同内容注释）。

**数据面背压（方案 §4.8）**：隧道两个方向都设 256 KiB 读缓冲，并在目标 socket
待写超过 128 KiB 高水位时暂停读源 socket，降到 32 KiB 低水位后恢复；单方向在途
数据超过 1 MiB 硬上限时关闭会话并记 `net-proxy: buffer hard limit` 日志，
避免被慢速对端拖到内存耗尽。

**可观测**：`net-proxy: allow #N channel=... target=host:port` 与
`net-proxy: deny #N channel=... why=... line=...`，各限流到 1/20 条。

### 第三方模块网络 API

- `AppNetworkBroker`：宿主进程内异步 HTTP(S) 请求，复用 `PublicNetwork` 公网判定；
  每 appId 独立 QNAM/cookie，16MiB 响应上限、30s、5 次安全重定向。
- `AppNetworkApi`：模块 QML 的 `appNetwork.request()` 显式入口；同时为模块页独立
  `QQmlEngine` 安装 NAM 工厂，XMLHttpRequest/网络 Image 也走同一权限判定。
- C 模块通过 `pi_host_services.network_request()` 使用同一 broker（worker IPC
  `appRequest`/`appResponse`，在模块数据/动作回调内同步返回）。
- 管理员在“设置 → 联网权限 → 第三方应用”按 manifest id 授权，和内置应用一起
  写入 root 策略的 `modules` 对象并需要管理员 PIN；运行期 `NetworkGate` 只保存
  实例判定，缺省拒绝。
- `file://`/`qrc:` 资源仍由 QML 直接加载；文件 API 细节见早期开发日志（已移除）。

### 边界

- 只能看到 `CONNECT` 的 host:port，**看不到 URL 路径**（HTTPS 加密，不做 MITM）；
- 不防同一登录用户下的恶意进程（同 UID）——系统级 nftables（`packaging/net-egress.sh`）
  负责 cgroup 白名单；worker 另有 `PrivateNetwork=yes` 沙箱；
- 如果 `orpi-egress` 未启用或尚未加载（例如用户尚未登录、app.slice 还不存在），代理本身
  可以被绕过（直连），只是应用内没有这样的代码路径；`verify_install.sh` 会检查表是否实际加载。

## 生产形态：代理作为系统级常驻单元（唯一代理）

`pi_terminal/packaging/orange-pi-net-proxy.service` 直接写 `/opt/orange-pi-terminal` 路径；
deb 把它装到 `/usr/lib/systemd/system/` 并启用，`deploy_pi.sh` 装同一份文件到
`/etc/systemd/system/` 并启用。**系统级 net-proxy 是唯一代理**：

```ini
DynamicUser=yes                                    # 独立 UID
# 不用 RuntimeDirectory=orpi-net-proxy：DynamicUser 会在 ExecStartPre 之后
# 把目录属主改回动态用户，宿主就写不了 policy.json。
ExecStartPre=+/opt/orange-pi-terminal/libexec/orange-pi-terminal/net-proxy-prepare.sh
ExecStart=/opt/orange-pi-terminal/bin/network_proxy --policy /run/orpi-net-proxy/policy.json
RestrictAddressFamilies=AF_INET AF_INET6 AF_UNIX
```

`net-proxy-prepare.sh` 按 `/etc/orange-pi-terminal/terminal-user` 解析实际终端用户（不写死
UID 1000），把 `/run/orpi-net-proxy` 建成属主该用户、权限 0755，策略文件 0644；目录不是
world-writable。策略文件缺失/为空时写合法空策略（version 5）。

**为什么策略放在 `/run/orpi-net-proxy/` 而不是 `$XDG_RUNTIME_DIR`**：后者是 0700，
独立 UID 的代理读不到。公共运行目录 + 0644 的文件是唯一不需要跨用户授权的做法。

**主进程不再自己拉代理**：启动时先探测 34001，已有代理解就跳过
（`net-proxy: already running on port 34001, not spawning another`），策略写同一份
`/run/orpi-net-proxy/policy.json`。否则两者会在同一个 cgroup 里，系统级规则会把代理也拦掉。

**开发机同样按系统级完整安装**：模块沙箱、nft 出站白名单、系统级 net-proxy 在开发机也启用，
旧的“开发机不启用 egress”口径已废弃；卸载时用 `apt remove/purge`（deb）或 deploy 的清理步骤，
必须把 nft 表、服务、组与 `/run` 目录清干净。开发机需要系统 Qt 6.5.3 或使用 deb 自带 Qt。

## 系统级兜底（nftables）

代理解决了"应用内没有直连路径"，但内核层面任何进程仍能自己开 socket。兜底规则把主进程的
出站限制成白名单：**只允许回环与局域网，其余全拒**。

**按 cgroup 匹配，不按 UID。** 主程序与用户自己的浏览器、终端、ssh 跑在同一个 UID 下，
按 UID 拦会把这些一起断掉。cgroup 只覆盖终端自己的进程树。

```
sudo /opt/orange-pi-terminal/libexec/orange-pi-terminal/net-egress.sh install <cgroup 相对路径>
sudo /opt/orange-pi-terminal/libexec/orange-pi-terminal/net-egress.sh status|remove
```

规则要点：

- 放行 `127.0.0.0/8` / `::1`：本地代理 34001–34008 与 systemd-resolved 的 stub 都在这；
- 放行 `192.168/16`、`10/8`、`172.16/12`、`169.254/16`、`fe80::/10`、`fc00::/7`：
  模块的 BLE/LAN 链路、USB 网卡、邻居发现；
- 其余 TCP 回 RST（界面立刻失败，不用等超时），其余协议直接 reject。

**代理必须跑在另一个 cgroup**：主进程只准连回环，而代理要出外网；两者同 cgroup 会被一起拦。
所以生产上代理是独立 systemd 单元，主进程启动时先探测端口——已有代理就不再自己拉一个
（`network_proxy: already running on port 34001, not spawning another`）。

### 验证（2026-10-30，PC）

在一个临时 scope 里加载规则后：

| 动作 | 结果 |
| :--- | :--- |
| `curl https://example.com`（IPv4） | `000`，被拒 |
| `curl -6 https://example.com`（IPv6） | `000`，被拒 |
| `curl -x http://127.0.0.1:34004 https://example.com` | `200` |

第一版规则只写了 `ip daddr`（IPv4），`curl` 直接走 IPv6 绕过去了——这正是"兜底必须覆盖
两种协议"的现场证明。规则现已同时覆盖 v4/v6，并改为白名单式（放行回环+局域网，其余 reject）。

### worker（模块）的现状

模块 worker 的默认拒绝**早就成立，而且比 nftables 更彻底**：
`orange-pi-worker@.service` 里有 `PrivateNetwork=yes` + `RestrictAddressFamilies=AF_UNIX`，
等于连 AF_INET socket 都不允许创建。

将来要按模块授权联网时，单元需要改成：
`PrivateNetwork=no` + `IPAddressDeny=any` + 按 manifest 授权注入 `IPAddressAllow=`，
并放开 `RestrictAddressFamilies` 到 `AF_UNIX AF_INET AF_INET6`。
这两项都是**按单元**的 systemd 属性，天然是"每个软件一个主体"，与将来"安装软件自定义权限"
是同一套机制。本轮不动它——没有需要联网的模块，提前放开只会扩大攻击面。

## 浏览器：逐请求拦截

浏览器是所有联网功能里唯一能"逐请求"拦的：Viper 的 profile 上挂了
`QWebEngineUrlRequestInterceptor`（adblock / DNT / 自定义 UA 都走它），而
`QWebEngineProfile` 只能挂一个 interceptor，Qt 又没有 getter 拿回已挂的那个，
所以只能改 vendored Viper —— 这是本仓库**唯一**一处 `third_party` 改动，共三处：

1. `RequestInterceptor.h` 加 `static void setNetworkBlocked(bool)`；
2. `.cpp` 里一个 `std::atomic_bool` + 在 `interceptRequest()` **最开头**判定
   （置位时 `info.block(true); return;`，全拦，含主文档）；
3. 限流日志 `network gate: blocked N request(s), latest <url>`，便于验收。

为什么用 atomic 而不是直接拿 `NetworkGate*`：interceptor 在 WebEngine 的 IO 线程
被调用，而 `NetworkGate` 是 QObject（`allow()` 还会 emit 信号）。宿主在主线程把
结论写进 atomic，IO 线程只读。

宿主侧 `ViperBrowserController::setNetworkGate()` 订阅 `NetworkGate::changed`，
用 **`permits()`** 而不是 `allow()` —— `allow()` 被拒时会 emit `changed`，
而这个槽就挂在 `changed` 上，会无限递归。`permits()` 是纯查询：不改 reason、不发信号。

**入口不拒绝**：点浏览器仍然能打开，只是所有请求被取消、页内显示横幅。
否则"请求被拦"这条路径根本走不到，用户只会看到"点了没反应"。

## 已知边界

- **网络电视只做通道级**：`tv` 通道关闭时 `souphttpsrc` 的 CONNECT/请求会失败，
  但 GStreamer 只能在拉流前判定，不能逐请求拦；页内也没有专门的“联网已关闭”提示。
- 开关只管**外网**。模块的 BLE/LAN、Pogo 串口不受影响（`NetworkGate` 注释第 1 条）。
- 三态（接口就绪 / 模块链路 / 互联网可达）互不推导，界面上分开显示。

### 开机加载与 cgroup 绑定

`net-egress.sh` 只负责装规则，不会自己开机执行。仓库附
`pi_terminal/packaging/orpi-egress.service`，脚本本身与包装脚本都在
`/opt/orange-pi-terminal/libexec/orange-pi-terminal/`：

- ExecStart 调 `orpi-egress-start.sh`：它从 `/etc/orange-pi-terminal/terminal-user` 取实际
  终端用户，生成 `user.slice/user-<uid>.slice/user@<uid>.service/app.slice`，等待该 cgroup
  出现后再调 `net-egress.sh install <cgroup>`；
- 不写死 `user-1000`，也兼容 Pi（Debian 12）与开发机（Ubuntu 24.04）不同的用户名/UID；
- `Restart=on-failure` 让开机时用户 manager 晚启动的情况自动重试；`ExecStop` 调
  `net-egress.sh remove` 删表；
- deb postinst 与 `deploy_pi.sh` 在两种架构上都启用它。

**绑 app.slice，不要绑具体 unit。** `nft` 的 `socket cgroupv2 ... "<path>"` 在加载时把
路径解析成 **cgroup 实例 ID**：`pi-module-terminal.service` 每次重启都会重建 cgroup，
旧规则绑在已消失的实例上，`nft list` 里路径会退化成数字，组内流量不再被拦——**静默失效**。
因此单元绑定实际用户的 `app.slice`（level 4）。

**引导策略改为 `net-proxy-prepare.sh`，不要用 drop-in 写 `printf %s`。** `%s` 是
systemd specifier（用户 shell），展开后策略文件会变成 9 字节的 `/bin/bash`，代理解析失败后
`allowed=[]`，通道全拒。旧的 `orange-pi-net-proxy.service.d/10-policy-bootstrap.conf`
已删除，`ExecStartPre` 调 `/opt/.../libexec/orange-pi-terminal/net-proxy-prepare.sh`
（带 `+` 前缀，以 root 绕过沙箱；脚本用 `printf '{"channels":{},"version":5}'` 写合法 JSON）。

### 有线故障切换默认关闭

`orpi-wifi-failover.service/timer` 只保留文件、**默认不 enable**。终端日常不适用 eth0，
eth0 只给 SSH 调试；把流量切到 eth0 不能作为正常联网方案。模块的 AP/网络转发语义不变：
模块网络不经过 Pi 转发上公网，也不通过打开 AP shared/NAT 解决 Pi 上网。

---

## 变更记录

- **2026-12-04**：修正 advice 通道口径。原文写「七个应用默认全部拒绝」「advice 默认关闭」，
  与代码不符：`NetworkGate.h:181` 的 `adviceAllowed_ = true`、`NetworkPolicy.cpp:86-87`
  首次生成策略时 advice 即为 `enabled=true`。改为「advice 默认放行，其余六个默认拒绝」。
  另按代码核实：`setAdviceAllowedFromUi` 是**运行期本地覆盖、不写盘、当前无 QML 调用点**，
  不是 QML 保存入口（保存走 `NetworkPolicyController` → polkit → root 策略文件）。
  其余六通道行为不变。

- **2026-12-06**：按代码把通道数改成 **8**（新增 `pet` 34008，`NetChannels.h` 的 `PolicyVersion`
  升到 5），同步改掉正文里的「五个/七个」「3400{1..5}」「version 4」等旧数字；
  `setAdviceAllowedFromUi()` 已从 `NetworkGate` 删除，正文改为「只有落盘这一条路」；
  代理引导从已删除的 `10-policy-bootstrap.conf` 改为主单元 `ExecStartPre`，
  顺带把其中的 `version` 从 4 改成 5。

- **2026-12-15**：统一 `/opt` 布局。system 级 net-proxy 唯一且常驻；`ExecStartPre`
  改调 `net-proxy-prepare.sh`，按 `terminal-user` 解析属主；`orpi-egress-start.sh` 按实际
  终端用户 UID 生成 cgroup、两种架构默认启用；旧“开发机不启用 egress”口径废弃；
  file-daemon 改为用户级单元；wifi-failover 默认禁用（eth0 只给 SSH）。
