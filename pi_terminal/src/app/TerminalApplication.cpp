#include "TerminalApplication.h"
#include "i18n/Translations.h"
#include <QTimer>
#include <QElapsedTimer>

#include <QCommandLineParser>
#include <QDateTime>
#include <QDir>
#include <QHostAddress>
#include <QTcpSocket>
#include <QCoreApplication>
#include <QFileInfo>
#include <QSaveFile>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxy>
// P2-11：三态驱动的数据源。QNetworkInformation 自 Qt 6.1 起在 QtNetwork 里，
// 但个别裁剪过的 Qt 构建会把它摘掉，所以按头文件存在与否条件编译。
#if defined(__has_include)
#  if __has_include(<QNetworkInformation>)
#    define TERMINAL_HAVE_NETWORK_INFORMATION 1
#    include <QNetworkInformation>
#  endif
#endif
#include <QProcess>
#include <QQmlContext>
#include <QQmlNetworkAccessManagerFactory>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTimer>
#include <QtConcurrent>

#include "core/DataSchema.h"
#include "core/DeviceDirectPolicy.h"
#include "core/ModuleAdviceApi.h"
#include "core/PrivacySettings.h"
#include "security/AuditLog.h"
#include "net/NetChannels.h"
#include "net/NetPolicy.h"
#include "net/NetworkPolicyController.h"
#include "security/SqlCipherStore.h"
#include "security/TrustStore.h"
#include "security/UserDatabase.h"
#include "security/uid_index_key.h"

namespace {
// 方案 §5.9/§4.5：GUI 由桌面直接启动，不经过 systemd user unit，
// 因此 EnvironmentFile 不生效。这里显式读取部署文件，进程环境优先。
void loadTerminalEnvFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return;
    for (const QByteArray &raw : file.readAll().split('\n')) {
        const QByteArray line = raw.trimmed();
        if (line.isEmpty() || line.startsWith('#')) continue;
        const int equals = line.indexOf('=');
        if (equals <= 0) continue;
        const QByteArray key = line.left(equals).trimmed();
        const QByteArray value = line.mid(equals + 1).trimmed();
        if (key.isEmpty()) continue;
        if (!qEnvironmentVariableIsSet(key.constData()))
            qputenv(key.constData(), value);
    }
}

// 新机器 / 新用户：注册表为空却留着上一次的鉴权与用户数据，
// 会让启动直接落到锁屏或半初始化状态（列表里有账户但库打不开）。
// 只清「肯定属于旧用户」的部分：登录锁定、UID 索引、各用户库、
// 语音包与音乐缓存；日志保留，方便排查。
//
// 缺陷（P2）：原地 removeRecursively() 在主线程删 users/ 与 WebEngine 缓存，
// SD 卡上可达秒级，整个 splash 期间 UI 冻结（§11.2 要求启动在预算内）。
// 现在拆成两步：主线程只做 rename（同文件系统 O(1)），递归删除进线程池。
//
// P2-12（缺陷）：**浏览器 profile 不在清理范围内**（原来的 viper-browser /
// QtWebEngine 两项已移除）。原因：
//   · 触发点在 `QTimer::singleShot(3000, ...)` 里，而它在 engine_.load(Main.qml)
//     之前就注册好了；Main.qml 是同步加载的，WebEngineProfile 一创建就
//     mkpath 了 <data>/viper-browser。于是启动约 3 秒后，**正在使用**的
//     浏览器 profile 目录被改名、紧接着被线程池递归删除——缓存写入失败、
//     cookie 丢失，WebEngine 侧报 "Failed to write cache"。
//   · 浏览器缓存不属于「旧用户的鉴权/用户数据」，清它既没有启动正确性上的必要，
//     代价（丢掉登录态与离线缓存）也最高。
//   缓存清理交给 Qt 自己的 QWebEngineProfile::clearHttpCache() / deleteAllCookies()
//   （QML 侧 profile 逻辑与设置页），它们知道当前 profile 用的是哪个目录，
//   不会和运行中的 WebEngine 抢文件。
QStringList retireStaleProfile() {
    const QString configDir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    const QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    const QStringList targets{
        configDir + QStringLiteral("/auth_locks.json"),
        configDir + QStringLiteral("/uid_index.key"),
        configDir + QStringLiteral("/users"),
        dataDir + QStringLiteral("/arkpets"),
        dataDir + QStringLiteral("/voice-packs"),
        dataDir + QStringLiteral("/music-api"),
        dataDir + QStringLiteral("/music-covers"),
        // 注意：不要在这里加 viper-browser / QtWebEngine（P2-12）。
    };
    const QString suffix = QStringLiteral(".stale-")
        + QString::number(QDateTime::currentMSecsSinceEpoch());
    QStringList retired;
    for (const QString &path : targets) {
        if (!QFileInfo::exists(path)) continue;
        // rename 走同一文件系统，不会复制数据；失败（跨设备/权限）就跳过，
        // 下次启动还有机会，绝不在启动路径上退回同步删除。
        const QString moved = path + suffix;
        const bool isUidIndexKey = path == configDir + QStringLiteral("/uid_index.key");
        if (QDir().rename(path, moved)) {
            retired << moved;
            if (isUidIndexKey) {
                // 卡片索引 = HMAC(uid_index.key, uid|域标签)，密钥一换旧索引全失配。
                // 只在真的把 uid_index.key 退役掉时打一次，不是每次启动都刷。
                qInfo().noquote()
                    << i18n::t(QStringLiteral("profile: uid_index.key 已随旧用户数据退役 → 之前绑定的卡片需要重新绑定（新密钥会在首次绑卡时生成，旧索引不可恢复）"));
            }
        } else {
            qWarning().noquote() << "profile: could not retire" << path;
        }
    }
    return retired;
}

void purgeRetiredProfile(const QStringList &retired) {
    if (retired.isEmpty()) return;
    // 删除的是已经改名的旧目录：onboarding 期间新建的用户库在原名路径上，
    // 不会被这里误删（这是"后台删"能安全并行的前提）。
    // QtConcurrent::run 的返回值标记了 nodiscard（QFuture）：这里是刻意
    // fire-and-forget，不等待也不取消，所以显式忽略，避免 -Wunused-result。
    Q_UNUSED(QtConcurrent::run([retired] {
        QStringList removed;
        for (const QString &path : retired) {
            const QFileInfo info(path);
            const bool ok = info.isDir() ? QDir(path).removeRecursively() : QFile::remove(path);
            if (ok) removed << path;
            else qWarning().noquote() << "profile: could not remove retired data" << path;
        }
        if (!removed.isEmpty())
            qInfo().noquote() << "profile: cleared stale data from a previous run:"
                              << removed.join(QLatin1String(", "));
    }));
}

} // namespace

namespace {

// P2-11：把 NetworkGate 的三态里「接口就绪 / 互联网可达」接到真实数据源。
//
// 原来 NetworkGate.cpp 的 setInterfaceReady / setInternetReachable 全项目没有
// 任何调用方：Q_PROPERTY 永远是初始值 false，QML 读到的状态是死的
//（§9.3 要求三态互不替代，实际连一态都没被驱动）。这里接
// QNetworkInformation（Qt 6.1+，Linux 上有 NetworkManager / systemd-resolved
// 后端时可用）：
//   · Reachability::Local / Site / Online → 接口已经承载网络；
//   · Reachability::Online               → 互联网真的可达；
//   · Unknown / Disconnected             → 两态都置 false（保守，不把「接口有 IP」
//     推导成「能上网」——这正是 §9.3 第 3 条要求避免的）。
//
// 为什么放在宿主而不是 NetworkGate：NetworkGate 单独成静态库 terminal_gate，
// 只链 Qt6::Core（见 CMakeLists.txt 的注释），引入 QtNetwork 会破坏这条边界。
//
// 第三态 moduleLinkReady（模块链路）不在这里伪造：它应由 BLE/Pogo 传输层的
// 实际连接状态驱动（ConnectionManager / TransportBase），与互联网可达性无关。
#ifdef TERMINAL_HAVE_NETWORK_INFORMATION
void initNetworkReachability(NetworkGate *gate)
{
    using Information = QNetworkInformation;
    if (!Information::loadDefaultBackend()) {
        qWarning("network-state: no QNetworkInformation backend available; "
                 "interface/internet state stays false (unknown)");
        return;
    }
    Information *information = Information::instance();
    if (!information) return;

    const auto apply = [gate, information] {
        const Information::Reachability reachability = information->reachability();
        gate->setInterfaceReady(reachability == Information::Reachability::Local
                                || reachability == Information::Reachability::Site
                                || reachability == Information::Reachability::Online);
        gate->setInternetReachable(reachability == Information::Reachability::Online);
    };
    QObject::connect(information, &Information::reachabilityChanged, gate,
                     [apply](Information::Reachability) { apply(); });
    apply();
    qInfo("network-state: driven by QNetworkInformation backend=%s reachability=%d",
          qPrintable(information->backendName()), int(information->reachability()));
}
#else
void initNetworkReachability(NetworkGate *gate)
{
    Q_UNUSED(gate)
    // 构建里的 Qt 没有 QNetworkInformation（Qt < 6.1 或裁剪构建）：
    // 三态保持 false，界面按「未知」显示。记录一次，避免部署后误判成 bug。
    qWarning("network-state: QNetworkInformation unavailable in this Qt build; "
             "interface/internet state stays false");
}
#endif

} // namespace

namespace {

// QML 里的 XMLHttpRequest 走 Qt Network；给它一个默认就带代理的 NAM，
// 这样天气、校时以及任何新写的 QML 请求都自动经过 qml 通道。
class ProxiedNamFactory final : public QQmlNetworkAccessManagerFactory {
public:
    QNetworkAccessManager *create(QObject *parent) override
    {
        auto *manager = new QNetworkAccessManager(parent);
        manager->setProxy(QNetworkProxy(QNetworkProxy::HttpProxy,
                                        QStringLiteral("127.0.0.1"), NetChannels::QmlPort));
        return manager;
    }
};

}  // namespace

// 策略文件：谁允许出网。只写"通道 → 布尔"，代理负责执行。
// 先写文件再拉进程——代理读不到文件时会全拒（fail-closed）。
// 设备页目录（share/orange-pi-terminal/pages/<目录>/）的发现。
//
// 约定（见 docs/DEVICE_PAGES.md）：一个目录就是一个可插拔的「设备页」，
// 里面有 page（QML）、channel.json（adapter 名称 + 通道参数 + 命令映射），
// 以及可选的设备侧 worker。宿主启动时扫一遍，之后模块只要在 attach 时
// 自报 business_adapter 就能被装配上——加模块不需要改宿主。
QString TerminalApplication::devicePageRoot() const
{
    // 安装布局：<prefix>/bin/orange_pi_terminal → <prefix>/share/orange-pi-terminal/pages。
    // 构建树里没有 share/ 是正常的（页面已改由插件包提供，见 CMakeLists 里
    // 「不再有独立的 pages/ 目录」），所以这里按候选顺序找第一个存在的目录，
    // 而不是把安装路径当成硬预期。
    const QString exeDir = QCoreApplication::applicationDirPath();
    const QString installed = QDir::cleanPath(
        exeDir + QStringLiteral("/../share/orange-pi-terminal/pages"));

    const QStringList candidates{
        // 安装布局：<prefix>/bin → <prefix>/share；构建树里 build-* 位于源码根
        // 下时，这一项同时就是 <源码根>/share/orange-pi-terminal/pages。
        installed,
        // 源码根再退一级：构建目录不在源码树里时，<源码根>/../share 是唯一能找到
        // 源码树 pages/ 的位置。
        QDir::cleanPath(exeDir + QStringLiteral("/../../share/orange-pi-terminal/pages")),
    };
    for (const QString &candidate : candidates) {
        if (QDir(candidate).exists()) return candidate;
    }
    // 都没找到：返回安装布局路径，由调用方打 qInfo（构建树里属正常）。
    return installed;
}

void TerminalApplication::scanDevicePages()
{
    devicePages_.clear();
    const QDir root(devicePageRoot());
    if (!root.exists()) {
        // 构建树里没有安装布局的 share/ 属正常情况，不是错误；部署后若仍缺，
        // 才说明打包漏了设备页，日志里的路径用于定位。
        qInfo().noquote() << i18n::t(QStringLiteral("device pages: 目录不存在（构建树里属正常，设备页现在由插件包提供），设备直连模块将没有界面:"))
                          << root.path();
        return;
    }
    const auto entries = root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString &name : entries) {
        const QString dir = root.filePath(name);
        QFile spec(dir + QStringLiteral("/channel.json"));
        if (!spec.open(QIODevice::ReadOnly)) continue;
        const QJsonObject json = QJsonDocument::fromJson(spec.readAll()).object();
        spec.close();
        if (json.value(QStringLiteral("schema")).toString() != QLatin1String("device-page-v1"))
            continue;
        DevicePage page;
        page.adapter = json.value(QStringLiteral("adapter")).toString();
        if (page.adapter.isEmpty()) continue;
        page.directory = dir;
        page.title = json.value(QStringLiteral("title")).toString(name);
        page.icon = json.value(QStringLiteral("icon")).toString(QStringLiteral("extension"));
        page.page = json.value(QStringLiteral("page")).toString(QStringLiteral("ModulePage.qml"));
        const QJsonObject channel = json.value(QStringLiteral("channel")).toObject();
        page.program = channel.value(QStringLiteral("program")).toString(QStringLiteral("python3"));
        page.script = channel.value(QStringLiteral("script")).toString();
        page.deviceFileName = channel.value(QStringLiteral("device_file")).toString();
        page.recordDir = channel.value(QStringLiteral("record_dir")).toString();
        page.schema = json.value(QStringLiteral("data_schema")).toObject();
        if (!QFile::exists(dir + QLatin1Char('/') + page.page)) {
            qWarning().noquote() << i18n::t(QStringLiteral("device page: 目录里没有页面文件，跳过:")) << dir << page.page;
            continue;
        }
        devicePages_.append(page);
        qInfo().noquote() << "device page:" << page.adapter << "->" << dir;
    }
}

// 按 instance 拿（或建）一个设备通道。通道是宿主持有的 QObject，生命周期
// 覆盖整个进程：设备掉线后通道自己按秒重试，不必跟着会话销毁重建。
//
// A 阶段改造：原来这里 QProcess 拉起 Python worker，现在直接用进程内的
// HttpDeviceClient（QSslSocket + 证书指纹钉扎）。配对文件只提供四要素：
// host / port / pin_sha256 / token。
QObject *TerminalApplication::deviceChannelFor(const QString &instance, const DevicePage &page)
{
    if (auto *existing = deviceChannels_.value(instance)) return existing;
    auto *channel = new IRController(false, &modulePageHost_);
    deviceChannels_.insert(instance, channel);

    if (page.deviceFileName.isEmpty()) {
        qWarning().noquote() << i18n::t(QStringLiteral("device channel: channel.json 没声明 device_file:")) << page.adapter;
        return channel;
    }
    // 配对文件在用户配置目录里（provision 后由宿主写入），不在安装目录。
    const QString device = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
        + QLatin1Char('/') + page.deviceFileName;
    QFile pairing(device);
    if (!pairing.open(QIODevice::ReadOnly)) {
        qInfo().noquote() << i18n::t(QStringLiteral("device channel: 还没有配对文件，模块保持离线:")) << device;
        return channel;
    }
    const QJsonObject json = QJsonDocument::fromJson(pairing.readAll()).object();
    pairing.close();
    const QString host = json.value(QStringLiteral("host")).toString();
    const quint16 port = quint16(json.value(QStringLiteral("port")).toInt(8443));
    const QString pin = json.value(QStringLiteral("pin_sha256")).toString();
    const QString token = json.value(QStringLiteral("token")).toString();
    if (host.isEmpty() || pin.isEmpty() || token.isEmpty()) {
        qWarning().noquote() << i18n::t(QStringLiteral("device channel: 配对文件不完整（host/pin_sha256/token）:")) << device;
        return channel;
    }
    channel->start(host, port, pin, token);
    qInfo().noquote() << "device channel started (in-process TLS):" << instance << host
                      << port << "pin=" << pin.left(8) + QStringLiteral("...");
    return channel;
}

void TerminalApplication::writeNetPolicy()
{
    if (proxyPolicyPath_.isEmpty()) {
        // 代理跑在独立 systemd 单元里（独立 UID），读不到本用户 0700 的
        // XDG_RUNTIME_DIR。所以策略放公共运行目录：目录由单元的 ExecStartPre
        // 以 root 建、属主是终端用户（UID 1000）0755，文件 0644 —— 宿主可写、
        // 代理可读。注意不能用单元的 RuntimeDirectory=：DynamicUser 下 systemd
        // 会在 ExecStartPre 之后把属主改回动态用户，宿主就写不进去了。
        // 目录不在时（开发环境没装单元）退回本用户运行目录。
        const QString shared = QStringLiteral("/run/orpi-net-proxy");
        if (QFileInfo(shared).isDir())
            proxyPolicyPath_ = shared + QStringLiteral("/policy.json");
        else {
            QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
            if (dir.isEmpty()) dir = QDir::tempPath();
            proxyPolicyPath_ = QDir(dir).filePath(QStringLiteral("orange-pi-net-policy.json"));
        }
    }
    const QJsonObject root = NetPolicy::build(networkGate_, &networkPolicy_.policy());
    const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Compact);

    // 先按“临时文件 + rename”的原子方式写；代理和本进程会同时看这个文件，
    // 半截 JSON 会让代理解析失败并 fail-closed 到全拒。
    QSaveFile file(proxyPolicyPath_);
    if (file.open(QIODevice::WriteOnly)) {
        file.write(payload);
        if (file.commit()) return;
        qWarning("net-proxy: policy commit failed %s: %s", qPrintable(proxyPolicyPath_),
                 qPrintable(file.errorString()));
    } else {
        qWarning("net-proxy: policy open failed %s: %s", qPrintable(proxyPolicyPath_),
                 qPrintable(file.errorString()));
    }

    // 回退：QSaveFile 在 DynamicUser 属主的文件上 open 就会失败
    // （"Existing file ... is not writable"）。文件属主是代理的
    // DynamicUser，宿主写不了；但运行时目录是 0777，删除只需要目录权限，
    // 所以先删再建。代理 watcher 会短暂读到 missing 并 fail-closed
    // （百毫秒级），随后读到新策略恢复。
    if (QFileInfo::exists(proxyPolicyPath_) && !QFileInfo(proxyPolicyPath_).isWritable()) {
        if (!QFile::remove(proxyPolicyPath_))
            qWarning("net-proxy: cannot remove unwritable policy %s", qPrintable(proxyPolicyPath_));
    }
    QFile direct(proxyPolicyPath_);
    if (!direct.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        qWarning("net-proxy: cannot write policy %s: %s", qPrintable(proxyPolicyPath_),
                 qPrintable(direct.errorString()));
        return;
    }
    if (direct.write(payload) != payload.size())
        qWarning("net-proxy: short write policy %s", qPrintable(proxyPolicyPath_));
    direct.close();
    qInfo("net-proxy: policy written directly %s (QSaveFile unavailable)",
          qPrintable(proxyPolicyPath_));
}

void TerminalApplication::startNetworkProxy()
{
    if (proxyProcess_.state() != QProcess::NotRunning) return;
    writeNetPolicy();

    // 已有代理解在跑（例如由 systemd 独立拉起、跑在另一个 cgroup 里）：
    // 不要再用 QProcess 起一个——端口会冲突，而且系统级规则要求代理与主进程
    // 属于不同 cgroup，主进程自己起的子进程做不到这一点。
    {
        QTcpSocket probe;
        probe.connectToHost(QHostAddress::LocalHost, NetChannels::BrowserPort);
        if (probe.waitForConnected(200)) {
            qInfo("net-proxy: already running on port %u, not spawning another", NetChannels::BrowserPort);
            probe.abort();
            return;
        }
        probe.abort();
    }

    // 与主程序同目录（安装后也是同一前缀）。
    const QString exe = QCoreApplication::applicationDirPath() + QStringLiteral("/network_proxy");
    if (!QFileInfo::exists(exe)) {
        // 代理不在 = 四条栈全指向一个没人监听的端口 = 全部失败。
        // 这正是 fail-closed 想要的结果，但要在日志里说清楚。
        qWarning("net-proxy: %s missing, every outbound request will fail", qPrintable(exe));
        return;
    }
    proxyProcess_.setProgram(exe);
    proxyProcess_.setArguments({ QStringLiteral("--policy"), proxyPolicyPath_ });
    proxyProcess_.setProcessChannelMode(QProcess::MergedChannels);
    QObject::connect(&proxyProcess_, &QProcess::readyRead, &proxyProcess_, [this] {
        const QByteArray out = proxyProcess_.readAll();
        if (!out.isEmpty()) qInfo("net-proxy: %s", out.trimmed().constData());
    });
    // 看护：崩了自动重拉（退避），期间没有代理 = 全部失败，不会偷偷直连。
    QObject::connect(&proxyProcess_, &QProcess::finished, &proxyProcess_,
                     [this](int code, QProcess::ExitStatus) {
        if (proxyStopping_) return;   // 正常退出，不是崩溃
        if (proxyRestarts_ >= 5) {
            qWarning("net-proxy: gave up after 5 restarts (last exit %d)", code);
            return;
        }
        const int delay = 500 * (++proxyRestarts_);
        qWarning("net-proxy: exited %d, restarting in %d ms", code, delay);
        QTimer::singleShot(delay, &proxyProcess_, [this] { startNetworkProxy(); });
    });
    // 退出时必须收掉子进程：QProcess 析构时若子进程仍在跑，Qt 只会打一行
    // "Destroyed while process is still running"，代理会变成孤儿继续监听端口。
    QObject::connect(qApp, &QCoreApplication::aboutToQuit, &proxyProcess_, [this] {
        proxyStopping_ = true;
        if (proxyProcess_.state() == QProcess::NotRunning) return;
        proxyProcess_.terminate();
        if (!proxyProcess_.waitForFinished(1500)) proxyProcess_.kill();
    });
    // 文档 §5.9/§11.2：启动路径不能为可选子进程同步等待。
    // 原实现 proxyProcess_.waitForStarted(3000) + kdfClient_.start() 里的
    // waitForStarted(3000) 是串行的，最坏在窗口出现前白等 6 s。这里改成
    // QProcess::started 信号驱动：起不来只是 fail-closed（出网全拒），
    // 不阻塞主流程；SingleShotConnection 保证重启时不会累积重复处理器。
    QObject::connect(&proxyProcess_, &QProcess::started, &proxyProcess_, [this] {
        qInfo("net-proxy: started (pid %lld)",
              static_cast<long long>(proxyProcess_.processId()));
    }, Qt::SingleShotConnection);
    QObject::connect(&proxyProcess_, &QProcess::errorOccurred, &proxyProcess_,
                     [this](QProcess::ProcessError error) {
        // 启动失败不会走 finished，所以重启看护不会因此空转。
        if (error == QProcess::FailedToStart)
            qWarning("net-proxy: did not start: %s",
                     qPrintable(proxyProcess_.errorString()));
    }, Qt::SingleShotConnection);
    proxyProcess_.start();
}

// ---- 设备绑定的 QML 桥（接口见 TerminalApplication.h） ----
//
// 这里刻意不缓存「绑定归属」：pending 列表每次都从 DeviceBindingManager 的
// 全局注册表重读；发现状态只保留最近一次扫描的 uid/地址/传输方式。
// 访客与未登录一律不读全局表——即使 pendingFor() 本身只读，也不调用。
DeviceBindingUi::DeviceBindingUi(QObject *parent) : QObject(parent) {}

void DeviceBindingUi::setManager(security::DeviceBindingManager *manager) {
    manager_ = manager;
    if (manager_) {
        connect(manager_, &security::DeviceBindingManager::pendingChanged,
                this, &DeviceBindingUi::refresh);
    }
    refresh();
}

void DeviceBindingUi::setUser(const QString &userId, bool guest) {
    // 切用户/登出时不把上一句操作结果带到下一个账户的界面上。
    if (userId_ != userId || guest_ != guest) setMessage(QString());
    guest_ = guest;
    userId_ = userId;
    refresh();
}

void DeviceBindingUi::refresh() {
    QVariantList next;
    if (manager_ && !guest_ && !userId_.isEmpty()) {
        const QList<security::DeviceBinding::PendingRequest> requests = manager_->pendingFor(userId_);
        for (const auto &request : requests) {
            const QString requester = request.requesterDisplayName.trimmed().isEmpty()
                ? i18n::t(QStringLiteral("其他用户")) : request.requesterDisplayName.trimmed();
            next.append(QVariantMap{
                {QStringLiteral("id"), request.id},
                {QStringLiteral("deviceUid"), request.deviceUid},
                {QStringLiteral("moduleId"), request.moduleId},
                {QStringLiteral("deviceLabel"), deviceLabel(request.deviceUid, request.moduleId)},
                {QStringLiteral("requesterDisplayName"), requester},
                {QStringLiteral("createdMs"), request.createdMs}});
        }
    }
    pending_ = next;
    emit pendingBindingRequestsChanged();

    // 「我的设备」页的数据源。只读当前用户库，访客/未登录一律空。
    QVariantList devices;
    if (manager_ && !guest_ && !userId_.isEmpty() && manager_->userDatabase()) {
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        for (const auto &row : manager_->userDatabase()->boundDevices()) {
            const QString label = row.label.trimmed();
            devices.append(QVariantMap{
                {QStringLiteral("deviceUid"), row.deviceUid},
                {QStringLiteral("moduleId"), row.moduleId},
                {QStringLiteral("moduleInstance"), row.moduleInstance},
                {QStringLiteral("label"), label},
                {QStringLiteral("displayName"),
                 label.isEmpty() ? deviceLabel(row.deviceUid, row.moduleId) : label},
                {QStringLiteral("boundAtMs"), row.boundAtMs},
                {QStringLiteral("lastSeenMs"), row.lastSeenMs},
                {QStringLiteral("autoConnect"), row.autoConnect},
                // 5 分钟内见过就算「最近在位」：桥板每 3 s 重播 attach，掉线能很快
                // 反映到 last_seen 上，不值得为此再加一条实时通道。
                {QStringLiteral("recent"),
                 row.lastSeenMs > 0 && nowMs - row.lastSeenMs < 5 * 60 * 1000},
            });
        }
    }
    boundDevices_ = devices;
    emit boundDevicesChanged();
}

void DeviceBindingUi::setMessage(const QString &message)
{
    if (lastActionMessage_ == message) return;
    lastActionMessage_ = message;
    emit lastActionMessageChanged();
}

void DeviceBindingUi::unbindDevice(const QString &deviceUid)
{
    if (!manager_ || guest_ || userId_.isEmpty() || deviceUid.isEmpty()) {
        setMessage(i18n::t(QStringLiteral("请先登录后再管理设备")));
        return;
    }
    QString error;
    if (!manager_->unbind(deviceUid, userId_, &error)) {
        lastActionError_ = error.isEmpty() ? QStringLiteral("UNBIND_FAILED") : error;
        emit lastActionErrorChanged();
        setMessage(i18n::t(QStringLiteral("解除绑定失败：%1")).arg(lastActionError_));
        return;
    }
    lastActionError_.clear();
    emit lastActionErrorChanged();
    setMessage(i18n::t(QStringLiteral("已解除绑定，该设备可以被重新绑定")));
    refresh();
}

void DeviceBindingUi::setDeviceAutoConnect(const QString &deviceUid, bool enabled)
{
    if (!manager_ || guest_ || userId_.isEmpty() || !manager_->userDatabase()
        || deviceUid.isEmpty()) {
        setMessage(i18n::t(QStringLiteral("请先登录后再管理设备")));
        return;
    }
    if (!manager_->userDatabase()->setBoundDeviceAutoConnect(deviceUid, enabled)) {
        setMessage(i18n::t(QStringLiteral("修改自动连接失败")));
        return;
    }
    setMessage(enabled ? i18n::t(QStringLiteral("已开启自动连接"))
                       : i18n::t(QStringLiteral("已关闭自动连接，插入后需手动连接")));
    refresh();
}

void DeviceBindingUi::renameDevice(const QString &deviceUid, const QString &label)
{
    if (!manager_ || guest_ || userId_.isEmpty() || !manager_->userDatabase()
        || deviceUid.isEmpty()) {
        setMessage(i18n::t(QStringLiteral("请先登录后再管理设备")));
        return;
    }
    if (label.size() > 40) {
        setMessage(i18n::t(QStringLiteral("名称最多 40 个字符")));
        return;
    }
    if (!manager_->userDatabase()->setBoundDeviceLabel(deviceUid, label.trimmed())) {
        setMessage(i18n::t(QStringLiteral("改名失败")));
        return;
    }
    setMessage(i18n::t(QStringLiteral("已更新设备名称")));
    refresh();
}

void DeviceBindingUi::approveBindingRequest(const QString &requestId) {
    if (!manager_ || guest_ || requestId.isEmpty()) return;
    QString error;
    // owner 校验在判定层：这里必须把当前登录身份传下去，不能只靠 UI 不显示按钮。
    if (!manager_->approve(requestId, userId_, &error)) {
        lastActionError_ = error.isEmpty() ? QStringLiteral("APPROVE_FAILED") : error;
        emit lastActionErrorChanged();
        return;
    }
    lastActionError_.clear();
    emit lastActionErrorChanged();
    refresh();
}

void DeviceBindingUi::rejectBindingRequest(const QString &requestId) {
    if (!manager_ || guest_ || requestId.isEmpty()) return;
    QString error;
    if (!manager_->reject(requestId, userId_, &error)) {
        lastActionError_ = error.isEmpty() ? QStringLiteral("REJECT_FAILED") : error;
        emit lastActionErrorChanged();
        return;
    }
    lastActionError_.clear();
    emit lastActionErrorChanged();
    refresh();
}

void DeviceBindingUi::insertDemoDevice()
{
    if (qEnvironmentVariableIntValue("ORANGE_PI_DESKTOP_DEBUG") != 1) return;
    if (!manager_ || guest_ || userId_.isEmpty() || !manager_->userDatabase()) {
        setMessage(i18n::t(QStringLiteral("请先登录后再插入演示设备")));
        return;
    }
    // 固定指纹 + 固定实例名：重复点就是同一条记录（bindFirst 幂等），
    // 不会把列表刷成两条。
    const QString demoUid = QStringLiteral("0123456789abcdef0123456789abcdef");
    QString error;
    if (!manager_->bindFirst(demoUid, 80, userId_, QStringLiteral("演示红外护栏"), false, &error,
                             QStringLiteral("demo-01"))) {
        lastActionError_ = error;
        emit lastActionErrorChanged();
        setMessage(i18n::t(QStringLiteral("插入演示设备失败：%1")).arg(error));
        return;
    }
    lastActionError_.clear();
    emit lastActionErrorChanged();
    setMessage(i18n::t(QStringLiteral("已插入演示设备（仅 --demo 模式）")));
    refresh();
}

void DeviceBindingUi::noteDeviceFound(const QString &deviceUid, int moduleId,
                                      const QString &address, const QString &transport) {
    if (deviceUid.isEmpty() || guest_) return;
    const QString label = deviceLabel(deviceUid, moduleId);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (int i = 0; i < presence_.size(); ++i) {
        QVariantMap row = presence_.at(i).toMap();
        if (row.value(QStringLiteral("deviceUid")).toString() != deviceUid) continue;
        row[QStringLiteral("moduleId")] = moduleId;
        row[QStringLiteral("label")] = label;
        row[QStringLiteral("address")] = address;
        row[QStringLiteral("transport")] = transport;
        row[QStringLiteral("foundAtMs")] = now;
        presence_[i] = row;
        emit boundDevicePresenceChanged();
        return;
    }
    // 上限 16：发现结果只用于提示，不承担任何持久职责，防止长时间运行累积。
    if (presence_.size() >= 16) presence_.removeFirst();
    presence_.append(QVariantMap{
        {QStringLiteral("deviceUid"), deviceUid},
        {QStringLiteral("moduleId"), moduleId},
        {QStringLiteral("label"), label},
        {QStringLiteral("address"), address},
        {QStringLiteral("transport"), transport},
        {QStringLiteral("foundAtMs"), now}});
    emit boundDevicePresenceChanged();
}

void DeviceBindingUi::clearPresence() {
    if (presence_.isEmpty()) return;
    presence_.clear();
    emit boundDevicePresenceChanged();
}

QString DeviceBindingUi::deviceLabel(const QString &deviceUid, int moduleId) const {
    // 设备名优先用当前用户库里的 label（用户可改）；首位用户审批时申请者
    // 的设备一定在本人库里，所以这里能显示用户改过的名字。
    if (manager_) {
        if (security::UserDatabase *database = manager_->userDatabase()) {
            security::UserDatabase::BoundDevice bound;
            if (database->boundDevice(deviceUid, &bound) && !bound.label.trimmed().isEmpty())
                return bound.label.trimmed();
        }
    }
    return moduleId > 0 ? i18n::t(QStringLiteral("模块 %1")).arg(moduleId) : i18n::t(QStringLiteral("模块"));
}

// ---------------------------------------------------------------------------
// 启动流水线：initialize() 只保留「解析命令行 + 早期返回 + 按顺序调用四段 + 返回」。
// 四段的语句顺序与原实现逐行一致（本次只搬动代码，不改写任何一行）。
// 为什么顺序不能乱：见 TerminalApplication.h 里 initialize* 的注释。
// ---------------------------------------------------------------------------
int TerminalApplication::initialize(const QCommandLineParser &options) {
    loadTerminalEnvFile(QStringLiteral("/etc/orange-pi-terminal/terminal.env"));
    // C++ 侧文案的语言：必须早于任何 setMessage/speak/log，否则英文模式下
    // 第一条提示会是中文。SystemTools 已构造（QSettings 就绪），这里同步一次；
    // 之后语言切换由 SystemTools::setUiLanguage 负责再同步。
    i18n::setEnglish(systemTools_.uiLanguage() == QStringLiteral("en"));
    // 调试：注册桥板身份公钥后退出（PBR secure 握手联调用）。
    // 直接走 TrustStore，不经过 requireAdmin——CLI 没有登录会话。
    if (options.isSet("pair-bridge")) {
        const QString spec = options.value(QStringLiteral("pair-bridge"));
        const int separator = spec.indexOf(QLatin1Char(':'));
        if (separator <= 0 || separator + 1 >= spec.size()) {
            qCritical().noquote() << "--pair-bridge expects <bridgeId>:<pubkey-hex>";
            return 2;
        }
        const QString bridgeId = spec.left(separator).trimmed();
        const QByteArray publicKey =
            QByteArray::fromHex(spec.mid(separator + 1).trimmed().toLatin1());
        TrustStore store;
        QString error;
        const bool ok = store.enrollIdentity(bridgeId, publicKey, &error);
        qInfo().noquote() << "pair-bridge" << (ok ? "ok" : "FAILED") << bridgeId
                          << (ok ? QString() : error);
        return ok ? 0 : 1;
    }
    if (options.isSet("paint-test")) {
        QObject::connect(&connection_, &ConnectionManager::trustRequired, &connection_,
            [this](const QString &instance, const QString &, const QStringList &) {
                connection_.trust(instance, false);
            });
    }
    QObject::connect(&connection_, &ConnectionManager::announcement,
                     &systemTools_, &SystemTools::speak);
    QObject::connect(&connection_, &ConnectionManager::announcement,
                     &systemTools_, &SystemTools::log);
    if (options.isSet("demo") || options.isSet("ui-test")) {
        // The desktop integration fixture uses loopback TCP, not a real AP.
        // Inject its virtual hotspot readiness instead of changing NetworkManager.
        QObject::connect(&connection_, &ConnectionManager::hotspotLeaseRequested,
                         &connection_, [this](const QString &instance) {
            QTimer::singleShot(0, &connection_, [this, instance] {
                connection_.hotspotLeaseReady(instance, true);
            });
        });
    } else {
        QObject::connect(&connection_, &ConnectionManager::hotspotLeaseRequested,
                         &systemTools_, &SystemTools::acquireHotspotLease);
    }
    QObject::connect(&systemTools_, &SystemTools::hotspotLeaseReady,
                     &connection_, &ConnectionManager::hotspotLeaseReady);
    if (!options.isSet("demo"))
        QObject::connect(&connection_, &ConnectionManager::hotspotLeaseReleased,
                         &systemTools_, &SystemTools::releaseHotspotLease);

    if (options.isSet("config") && !connection_.configure(options.value("config"))) {
        qCritical().noquote() << connection_.status();
        return 2;
    }

    // 四个阶段严格按下面的顺序执行，理由见头文件。
    // 两个 bool 阶段当前实现没有失败点（恒返回 true），保留返回值只是让
    // 「记录错误后中止启动」的通路在签名上可见，不改变现有行为。
    if (!initializeSecurityStack(options)) return 2;
    if (!initializeNetworkStack(options)) return 2;
    initializeUiAndPages(options);
    initializeAutomationHooks(options);
    return engine_.rootObjects().isEmpty() ? 1 : 0;
}

// 阶段 1/4：安全栈 —— 整机 UID 索引密钥、PBR 握手上下文、设备绑定注入、串口启动。
// 必须在 connection_.start() 之前把握手上下文与 deviceBinding_ 注入完：串口一打开
// 就可能立即 attach，晚一步的首次 attach 会走「未注入 manager」的旧路径，判定被
// 静默跳过（原注释见下方）。参数当前未使用，故在定义处省略参数名以免 -Wunused。
bool TerminalApplication::initializeSecurityStack(const QCommandLineParser &) {
    // 首次绑卡/刷卡前必须有整机 UID 索引密钥；缺失时 bindCard 会失败。
    if (!ensureUidIndexKey()) {
        // 只有在真的不可用时才打：已绑定卡片的索引是 HMAC(uid_index.key, …) 算出来的，
        // 密钥缺失/损坏 == 所有旧索引失配，必须修好文件后逐张重新绑定。
        qWarning().noquote()
            << i18n::t(QStringLiteral("uid index key unavailable: 无法创建/写入 uid_index.key（权限或磁盘问题）→ 已绑定的卡片会失配，修复后需要重新绑卡"));
    }
    const QString device = qEnvironmentVariable("ORANGE_PI_CONTROL_DEVICE");
    // PBR 握手宿主能力：Pi 身份 + TrustStore 候选 + 签名/验签。
    // 必须在 start() 之前注入；串口一打开就会自动发起握手。
    if (!device.isEmpty() && securityStatus_.ensureIdentity()) {
        PogoControlTransport::HandshakeContext handshake;
        handshake.candidates = [this](quint8 keyId) {
            QVector<QPair<QString, QByteArray>> out;
            for (const auto &candidate : securityService_.bridgeHandshakeCandidates(keyId))
                out.append(candidate);
            return out;
        };
        handshake.piPublicKey = [this] { return securityStatus_.identityPublicKey(); };
        handshake.piKeyId = [this] { return securityStatus_.identityKeyIdByte(); };
        handshake.verify = [](const QByteArray &pub, const QByteArray &hash,
                              const QByteArray &sig) {
            return SecurityStatus::verifyIdentity(pub, hash, sig);
        };
        handshake.sign = [this](const QByteArray &hash, QByteArray *signature) {
            return securityStatus_.signIdentity(hash, signature);
        };
        connection_.setPogoHandshakeContext(handshake);
    }
    // 设备绑定（_feat-device-binding/设计.md §4/§5）：业务层已完成，这里只做
    // 创建、注入与 QML 门面。必须在 connection_.start() 之前注入——串口一打开
    // 就可能立即 attach，晚一步的首次 attach 会走「未注入 manager」的旧路径，
    // 判定被静默跳过。
    deviceBinding_.setUserService(&userService_);
    connection_.setDeviceBinding(&deviceBinding_);
    deviceBindingUi_.setManager(&deviceBinding_);
    engine_.rootContext()->setContextProperty("deviceBindingUi", &deviceBindingUi_);
    // §4.5：发现结果只更新 UI 状态，并在同型号会话 data_lost 时触发一次公开的
    // 重试入口；扫描**不替代** attach 判定（控制面仍是唯一可信插入信号，
    // module_uid 只从 attach 事件取）。
    QObject::connect(&moduleDiscovery_, &ModuleDiscovery::found, &moduleDiscovery_,
                     [this](const QString &deviceUid, int moduleId, const QString &address,
                            const QString &transport) {
        deviceBindingUi_.noteDeviceFound(deviceUid, moduleId, address, transport);
        // 按指纹精确匹配会话（不再按 moduleId 猜，避免同型号多台时连错）。
        // 只对 error / data_lost 生效，已经在连或已连上的会话不动。
        connection_.reconnectBoundDevice(deviceUid);
    });

    if (!device.isEmpty())
        connection_.start(device);

    engine_.rootContext()->setContextProperty("connectionManager", &connection_);
    // 助手「已连接模块」行的小胶囊：按 manifest 的 summary 声明渲染最新落库记录。
    // 卡片变化会触发一次重算（插入/拔出/重连都要立刻反映到界面上）。
    moduleSummary_.setConnectionManager(&connection_);
    engine_.rootContext()->setContextProperty("moduleSummaryModel", &moduleSummary_);
    // 退出阶段 QML 还在销毁时面板定时器可能再调一次 refresh()，那时会话/连接
    // 已经拆了。aboutToQuit 早于成员析构，用它把模型置为只读关闭。
    QObject::connect(qApp, &QCoreApplication::aboutToQuit,
                     &moduleSummary_, [this] { moduleSummary_.shutdown(); });
    engine_.rootContext()->setContextProperty("securityStatus", &securityStatus_);
    // 安全服务门面：QML 只能通过它做信任/绑卡/授权/审计/导出。
    securityService_.setSessionManager(&session_);
    engine_.rootContext()->setContextProperty("securityService", &securityService_);
    return true;
}

// 阶段 2/4：网络栈 —— 网络门控/策略接线、QML 的 NAM 工厂、本地出站代理。
// settingChanged→writeNetPolicy 的连接必须先于 startNetworkProxy()：探测到 systemd
// 代理已存在时 startNetworkProxy() 提前 return，晚建的连接会让运行期开关不再重写策略。
bool TerminalApplication::initializeNetworkStack(const QCommandLineParser &) {
    // §9.3 联网权限：root 策略是唯一来源，应用默认全拒绝；不再继承 QSettings。
    // 策略变化：只改文件，代理自己热载。这个连接必须在 startNetworkProxy()
    // 之前建立——否则探测到 systemd 代理已存在时 startNetworkProxy() 提前
    // return，运行期改开关就再也不会重写策略（生产形态的实际 bug）。
    QObject::connect(&networkGate_, &NetworkGate::settingChanged, &networkGate_,
                     [this] { writeNetPolicy(); });
    // P2-11：接口就绪 / 互联网可达两态由 QNetworkInformation 驱动（见上面的
    // initNetworkReachability 说明）。放在权限页接线之前：QML 首次绑定这两个
    // 属性时就能读到真实状态，而不是先显示「未知」再跳变。
    initNetworkReachability(&networkGate_);
    networkPolicy_.setSessionManager(&session_);
    networkPolicy_.setGate(&networkGate_);
    connection_.setNetworkGate(&networkGate_);
    modulePageHost_.setNetworkGate(&networkGate_);
    QObject::connect(&networkPolicy_, &NetworkPolicyController::policyApplied,
                     &networkPolicy_, [this] { writeNetPolicy(); });

    // QML 的网络栈：必须在加载 QML 之前装好工厂，否则首帧页面拿到的还是默认 NAM。
    engine_.setNetworkAccessManagerFactory(new ProxiedNamFactory());

    // 六条网络栈接进本地代理：浏览器走 Chromium 参数（main.cpp 里设），
    // 音乐、QML、校时在这里设，电视在 GstVideoItem 的 pipeline 里设；
    // 更新下载是预留的 updates 通道。
    musicService_.setNetworkProxy(QNetworkProxy(QNetworkProxy::HttpProxy,
                                                QStringLiteral("127.0.0.1"), NetChannels::MusicPort));
    startNetworkProxy();
    return true;
}

// 阶段 3/4：UI 与页面 —— QML 上下文注册、页面发现、信号接线。
// 内容最多，按原实现的连续片段再切五个子阶段；子阶段顺序同样不可换（见头文件）。
void TerminalApplication::initializeUiAndPages(const QCommandLineParser &options) {
    initializeSessionServices();
    initializePagesAndContext();
    initializeEdgeAndHypervisor(options);
    initializeOnboardingAndDataWiring(options);
    initializeModuleHostAndAccountWiring();
}

// 子阶段 3.1：会话相关服务 —— 桥吊销接线、保留期定时器、浏览器按用户 profile、
// KDF 子进程拉起（只发起，不等就绪）。
void TerminalApplication::initializeSessionServices() {
    QObject::connect(&securityService_, &SecurityService::bridgeRevoked,
                     &connection_, [this](const QString &bridgeId) {
        connection_.abortBridge(bridgeId);
    });

    // 保留期：登录开库时清一次，之后每日定时；锁屏期间不跑。
    QObject::connect(&session_, &security::SessionManager::databaseChanged, &session_,
                     [this](security::UserDatabase *database) {
        if (database && session_.loggedIn() && !session_.locked())
            session_.applyRetention(systemTools_.retentionDays());
    });
    retentionTimer_.setInterval(24 * 60 * 60 * 1000);
    QObject::connect(&retentionTimer_, &QTimer::timeout, &retentionTimer_, [this] {
        if (session_.loggedIn() && !session_.locked())
            session_.applyRetention(systemTools_.retentionDays());
    });
    retentionTimer_.start();

    QObject::connect(&session_, &security::SessionManager::changed, &session_, [this] {
        const bool guest = session_.isGuest();
        browserController_.setGuestProfile(guest, guest ? session_.activeUserId() : QString());
        // 每个非访客用户一份独立的历史/书签库；访客走无痕 profile，不参与。
        browserController_.setSessionUser((session_.loggedIn() && !guest)
                                              ? session_.activeUserId()
                                              : QString());
    });

    // KDF 子进程：PBKDF2 600k 在 Pi 上约 6 s，放主线程会让整个界面卡住。
    // 子进程只做派生，PIN 走管道、不落盘；不可用时 SessionManager 自动退回同步路径。
    // 启动路径不再有任何同步等待：KdfClient::start() 只发起（旧实现的
    // waitForStarted(3000) 已删，见 src/security/KdfClient.cpp），就绪由 started
    // 信号决定。拉起动作仍排到事件循环之后，窗口先出来。
    // 注意：TerminalApplication 不是 QObject，不能作 singleShot 的 context
    // （编译期会报 no type named 'Object'）。用 session_ 作 context：它是 QObject，
    // 且生命周期覆盖整个应用。
    QTimer::singleShot(0, &session_, [this] {
        const QString worker = QCoreApplication::applicationDirPath()
            + QStringLiteral("/terminal_kdf_worker");
        // 总是交给 SessionManager：KdfClient 自己会判断是否就绪
        // （未 started 时 derive() 返回 false → 回退同步路径）。
        kdfClient_.start(worker);
        session_.setKdfClient(&kdfClient_);
        qInfo("kdf-worker: start requested (%s); ready is signalled asynchronously",
              qPrintable(worker));
    });
}

// 子阶段 3.2：设备直连页面发现、数据通道装配、网络门控注入到各服务、
// 批量 context property 注册、电量回调、授权变更审计接线。
void TerminalApplication::initializePagesAndContext() {
    // 设备直连模块（自带 HTTPS 业务服务端）的页面发现与通道装配。
    //
    // 标准模块插件跑在 PrivateNetwork=yes 的 worker 沙箱里没有网络，所以这类
    // 模块的数据由宿主进程拉起来自的 worker 去取，再经 QProcess 回灌给 QML。
    // 这里**不认具体模块**：页面目录 pages/<dir>/ 里的 channel.json 声明
    // 自己对应哪个 adapter、用哪个 worker、有哪些命令；宿主只负责配对与转接。
    scanDevicePages();
    connection_.directModuleProvider = [this](const QString &instance, int moduleId,
                                              const QJsonObject &moduleConfig) {
        ConnectionManager::DirectModuleParts parts;
        const QString adapter = DeviceDirectPolicy::adapter(moduleConfig);
        for (const auto &page : devicePages_) {
            if (page.adapter != adapter) continue;
            parts.title = page.title;
            parts.icon = page.icon;
            parts.pageUrl = QUrl::fromLocalFile(page.directory + QLatin1Char('/') + page.page)
                                .toString();
            parts.model = deviceChannelFor(instance, page);
            if (!page.schema.isEmpty()) directSchemas_.insert(instance, page.schema);
            return parts;
        }
        // 没有页面目录也能接进来：数据通道可用，只是没有界面。
        qInfo().noquote() << i18n::t(QStringLiteral("device-direct: 没有匹配的页面目录，adapter=")) << adapter
                          << "instance=" << instance << "moduleId=" << moduleId;
        return parts;
    };

    // 音乐服务与浏览器控制器自己不知道设置从哪来，宿主把门控指针交给它们。
    // 浏览器这一路由 Viper 的 RequestInterceptor 兜底：关闭后**所有**请求都被取消，
    // 包括开关关闭前就已经打开、还在跑 XHR 的页面。
    musicService_.setNetworkGate(&networkGate_);
    browserController_.setNetworkGate(&networkGate_);
    engine_.rootContext()->setContextProperty("networkGate", &networkGate_);
    engine_.rootContext()->setContextProperty("networkPolicy", &networkPolicy_);
    // §13 供电状态：默认 unknown；桥板 MAX17043 遥测到位后才填真实值。
    engine_.rootContext()->setContextProperty("powerStatus", &powerStatus_);
    QObject::connect(&connection_, &ConnectionManager::batteryReported, &powerStatus_,
                     [this](int percent, bool valid, const QString &source, double volts, double crate) {
        Power::Status next;
        if (valid && percent >= 0 && percent <= 100) {
            // 桥板只有电量计、没有 PG/VBUS：能确定的只有"电池在放电"，
            // 充电与外部供电保持 Unknown，不由读数反推。
            next.source = source.startsWith(QStringLiteral("battery"))
                ? Power::Source::Battery : Power::Source::External;
            next.charge = Power::ChargeState::Unknown;
            // 桥板报的是芯片原始 SOC：这块电池充满只到 87%，按 87=100%
            // 标定后再显示（见 Power::calibratePercent 的说明）。
            next.hasPercent = true;
            next.percent = Power::calibratePercent(percent);
            // 电压不参与标定：它本来就是真实读数，标定只针对 SOC 的 87% 满电偏移。
            if (volts > 0.0) {
                next.hasVoltage = true;
                next.voltage = volts;
            }
            // -999 是"固件没带 crate"的哨兵；真值才填，包含 0（静置）。
            if (crate > -900.0) {
                next.hasCrate = true;
                next.crate = crate;
            }
        }
        powerStatus_.update(next);
        // 设备通道的页面要显示整机电量（模块自己不报电量）。所有通道共用同一份
        // 桥板读数，避免每个模块各拉一条电池查询。
        const bool hasBattery = next.hasPercent && next.percent >= 0;
        for (IRController *channel : deviceChannels_)
            channel->setHostBattery(hasBattery ? next.percent : -1);
    });
    engine_.rootContext()->setContextProperty("systemTools", &systemTools_);
    engine_.rootContext()->setContextProperty("performanceMonitor", &performanceMonitor_);
    engine_.rootContext()->setContextProperty("timeSyncClient", &timeSyncClient_);
    engine_.rootContext()->setContextProperty("developerProbe", &developerProbe_);
    engine_.rootContext()->setContextProperty("testRunner", &testRunner_);
    engine_.rootContext()->setContextProperty("machineInfo", &machineInfo_);
    // 设备直连模块的页面与会话模型不经过 contextProperty 暴露：它们按 instance
    // 登记进 PageProvider，QML 用与标准模块页完全相同的一条路径打开
    // （card.page + pageProvider.model(instance)），宿主因此不必为某个模块
    // 在界面层留分支。
    engine_.rootContext()->setContextProperty("musicService", &musicService_);
    engine_.rootContext()->setContextProperty("viperBrowser", &browserController_);
    engine_.rootContext()->setContextProperty("desktopShell", &desktopShell_);
    engine_.rootContext()->setContextProperty("privacySettings", &privacySettings_);
    // 报告 §9.3：QML 自动刷新（天气等）用同一份预算，避免无上限重试/无上限拉取。
    engine_.rootContext()->setContextProperty("fetchBudget", &fetchBudget_);
    {
        // 方案 §8.3：授权变更写端审计（网络策略/模块权限/隐私开关）。
        const auto audit = [this](const QString &action, const QString &target) {
            security::UserDatabase *database = session_.database();
            if (!database || !database->isOpen()) return;
            if (security::AuditLog *log = database->audit())
                log->record(session_.activeUserId(), action, target,
                            security::AuditResult::Ok);
        };
        QObject::connect(&networkGate_, &NetworkGate::settingChanged, &engine_,
                         [audit] { audit(security::AuditAction::SetNetworkPolicy,
                                         QStringLiteral("network.feature")); });
        QObject::connect(&networkGate_, &NetworkGate::moduleNetworkChanged, &engine_,
                         [audit](const QString &instance) {
                             audit(security::AuditAction::SetModuleNetwork, instance);
                         });
        QObject::connect(&networkGate_, &NetworkGate::moduleFileChanged, &engine_,
                         [audit](const QString &instance) {
                             audit(security::AuditAction::SetModuleFile, instance);
                         });
        QObject::connect(&networkPolicy_, &NetworkPolicyController::policyApplied, &engine_,
                         [audit] { audit(security::AuditAction::SetNetworkPolicy,
                                         QStringLiteral("network.policy")); });
    }
}

// 子阶段 3.3：演示模式、边发现（mDNS/静态地址兜底）、边配对、HyperVisor 与出端配置。
void TerminalApplication::initializeEdgeAndHypervisor(const QCommandLineParser &options) {
    // 方案 §8.5：--demo 或环境变量进入演示模式；同意记录写入 config/demo/consent.json。
    demoMode_.setActive(options.isSet("demo") || qEnvironmentVariableIsSet("ORANGE_PI_DEMO_MODE"));
    engine_.rootContext()->setContextProperty("demoMode", &demoMode_);
    // 方案 §4.7：mDNS 发现只做发现；CA 指纹信任根由部署环境预置。
    edgeDiscovery_.setTrustedFingerprint(
        qEnvironmentVariable("ORANGE_PI_EDGE_CA_FINGERPRINT").trimmed());
    if (edgeDiscovery_.trustedFingerprint().isEmpty()) {
        // 部署没有写 terminal.env 时，退回静态地址文件里的 CA 指纹。
        QFile edgeFile(QStringLiteral("/etc/orange-pi-terminal/edge.json"));
        if (edgeFile.open(QIODevice::ReadOnly)) {
            const QJsonDocument doc = QJsonDocument::fromJson(edgeFile.readAll());
            const QJsonArray edges = doc.object().value(QStringLiteral("edges")).toArray();
            if (!edges.isEmpty()) {
                const QJsonObject edge = edges.first().toObject();
                QString ca = edge.value(QStringLiteral("ca")).toString();
                if (ca.isEmpty()) ca = edge.value(QStringLiteral("ca_fp")).toString();
                if (!ca.isEmpty()) edgeDiscovery_.setTrustedFingerprint(ca);
            }
        }
    }
    engine_.rootContext()->setContextProperty("edgeDiscovery", &edgeDiscovery_);
    // 方案 §0.1-10/§0.2-4：端↔边配对（端侧流程；码的校验由边侧 API 回填）。
    // 只在部署显式给了证书时才覆盖：环境变量没配时（正常情况，证书由配对签发
    // 并已从 QSettings 读回）传空串会把 EdgePairing::load() 读到的证书清掉，
    // 于是「已配对」但 mTLS 没有客户端证书，出端被边拒绝。
    {
        const QString envCert = qEnvironmentVariable("ORANGE_PI_L1OUT_CERT").trimmed();
        if (!envCert.isEmpty()) edgePairing_.setCertificateFile(envCert);
    }
    engine_.rootContext()->setContextProperty("edgePairing", &edgePairing_);
    // 方案 §0.1：RTC 回退。只读 RTC，不改变系统时钟；网络校时全失败时由 QML 用它兜底。
    engine_.rootContext()->setContextProperty("rtcClock", &rtcClock_);
    // 边侧配对 API：codeSubmitted 之后由宿主生成 CSR 并 POST 边的 /pair/redeem，
    // 拿到证书后 confirm()。演示环境（ORANGE_PI_PAIRING_DEMO=1）直接确认。
    // 真实兑换是异步的：redeemWithEdge 立即返回，结果经 completed 回传，
    // 等待期间 GUI 线程保持可交互（旧实现同步卡 16 s）。
    QObject::connect(&edgePairing_, &EdgePairing::codeSubmitted, &session_,
                     [this](const QString &address, const QString &code) {
        // 演示短路只在演示模式里生效：§5.9 信任由「CA 指纹 + 配对码 + mTLS」完成，
        // 单独一个环境变量就能跳过校验的话，任何本机进程都能完成配对。
        if (demoMode_.active() && qEnvironmentVariableIsSet("ORANGE_PI_PAIRING_DEMO")) {
            edgePairing_.confirm(true);
            return;
        }
        // §5.9/§8.4：配对必须走 TLS。原实现在没有 ORANGE_PI_EDGE_URL 时兜底
        // "http://"+address，把配对码、CSR 和 Bearer token 全发明文；同网段
        // 可嗅探并替换 CSR 换走边签发的客户端证书。这里改为 fail-closed。
        const QString configured = qEnvironmentVariable("ORANGE_PI_EDGE_URL").trimmed();
        if (configured.isEmpty()) {
            qWarning() << i18n::t(QStringLiteral("edge pairing: ORANGE_PI_EDGE_URL 未配置，拒绝明文配对"))
                       << address;
            edgePairing_.confirm(false);
            return;
        }
        const QString baseUrl = configured;
        if (!baseUrl.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
            qWarning() << i18n::t(QStringLiteral("edge pairing: 端点不是 https，拒绝配对")) << baseUrl;
            edgePairing_.confirm(false);
            return;
        }
        const QString token = qEnvironmentVariable("ORANGE_PI_EDGE_INGEST_TOKEN").trimmed();
        // 配对码不进日志：journald 可读，泄漏后 10 min 窗口内可重放。
        qInfo().noquote() << "edge pairing: redeem start" << baseUrl
                          << "code_len" << code.size();
        if (!edgePairing_.redeemWithEdge(baseUrl, token, code))
            qWarning() << "edge pairing: redeem already in progress";
    });
    QObject::connect(&edgePairing_, &EdgePairing::completed, &session_,
                     [this](bool ok, const QString &error) {
        qInfo().noquote() << "edge pairing: redeem result" << ok << (ok ? QString() : error);
        edgePairing_.confirm(ok);
        if (!ok) qWarning().noquote() << "edge pairing failed:" << error;
    });
    engine_.rootContext()->setContextProperty("desktopDebug", options.isSet("demo"));
    // 登录/锁屏：QML 只调这些方法，服务端再做会话与权限校验。
    engine_.rootContext()->setContextProperty("sessionManager", &session_);
    // HyperVisor：宿主自动拉起/连接；QML 只看建议与状态，不接触数据库。
    hypervisorClient_.setSessionManager(&session_);
    hypervisorClient_.setDatabase(session_.database());
    hypervisorClient_.setPrivacySettings(&privacySettings_);
    // 方案 §8.3/§8.5：演示环境显式开群体分析并写审计。
    // 必须在 setPrivacySettings 之后：auditRequested 的接收方在 setPrivacySettings 里建立。
    if (demoMode_.active()) {
        QString consentError;
        if (!demoMode_.ensureConsentRecords(&consentError))
            qWarning("demo consent: %s", qPrintable(consentError));
        privacySettings_.enableDemoGroupAnalytics(QStringLiteral("demo-init"));
    }
    hypervisorClient_.setNetworkGate(&networkGate_);
    {
        // 方案 §4.5：边/云模型 endpoint 与 mTLS 材料由部署环境提供；缺省不出端。
        baseL1Out_ = L1OutClient::Config{};
        QString endpoint = qEnvironmentVariable("ORANGE_PI_L1OUT_ENDPOINT").trimmed();
        // 方案 §5.9：静态地址兜底除 edge.json 外还有 cloud.json。端不直连云，
        // 这里只把它的 endpoint 当作「经边代理的模型地址」的兜底。
        if (endpoint.isEmpty()) {
            QFile cloudFile(QStringLiteral("/etc/orange-pi-terminal/cloud.json"));
            if (cloudFile.open(QIODevice::ReadOnly)) {
                const QJsonObject cloud = QJsonDocument::fromJson(cloudFile.readAll()).object();
                endpoint = cloud.value(QStringLiteral("endpoint")).toString().trimmed();
                if (endpoint.isEmpty())
                    endpoint = cloud.value(QStringLiteral("cloud_endpoint")).toString().trimmed();
            }
        }
        baseL1Out_.endpoint = QUrl(endpoint);
        baseL1Out_.caFile = qEnvironmentVariable("ORANGE_PI_L1OUT_CA").trimmed();
        baseL1Out_.certFile = qEnvironmentVariable("ORANGE_PI_L1OUT_CERT").trimmed();
        baseL1Out_.keyFile = qEnvironmentVariable("ORANGE_PI_L1OUT_KEY").trimmed();
        baseL1Out_.certificatePin = qEnvironmentVariable("ORANGE_PI_EDGE_CERT_PIN").trimmed();
        hypervisorClient_.setL1OutConfig(baseL1Out_);
    }
    // 方案 §0.1-10/§4.7：配对成功后，若部署未指定 endpoint，用配对的边作为出端地址；
    // CA/证书仍来自部署（边侧签发接口待定）。
    // §5.9：把配对结果接进出端链路。抽成可调用体，因为「本次启动前就配好」的
    // 情况不会触发 pairedChanged —— 旧实现只在信号里做回填，重启后端侧仍然用
    // 部署环境里的显式 endpoint/证书，配对等于没生效。
    const auto applyPairedEdge = [this]() {
        if (!edgePairing_.paired()) return;
        L1OutClient::Config config = baseL1Out_;
        if (config.endpoint.isEmpty()) {
            const QString endpoint = edgePairing_.pairedEndpoint();
            if (endpoint.isEmpty()) return;
            config.endpoint = QUrl(endpoint);
        }
        // 配对拿到的设备证书必须接进出端链路，否则「已配对」只是状态。
        const QString pairedCert = edgePairing_.certificateFile();
        if (!pairedCert.isEmpty() && QFileInfo::exists(pairedCert)) {
            config.certFile = pairedCert;
            // 私钥与证书同目录同名（.crt/.key），配对流程一起写入（0600）。
            QString keyPath = pairedCert;
            keyPath.replace(QStringLiteral(".crt"), QStringLiteral(".key"));
            if (QFileInfo::exists(keyPath)) config.keyFile = keyPath;
        }
        hypervisorClient_.setL1OutConfig(config);
        qInfo("paired edge applied: endpoint=%s cert=%s key=%s",
              qPrintable(config.endpoint.toString()), qPrintable(config.certFile),
              qPrintable(config.keyFile));
    };
    QObject::connect(&edgePairing_, &EdgePairing::pairedChanged, &edgePairing_,
                     [this, applyPairedEdge](bool paired) {
                         if (!paired) return;
                         applyPairedEdge();
                         // 新证书要立刻生效：让 daemon 重连 MQTT，否则它继续用旧连接，
                         // 边在等下一次 60 s 心跳期间只能显示「离线」。
                         hypervisorClient_.reconnectEdge();
                     });
    applyPairedEdge();
    engine_.rootContext()->setContextProperty("hypervisorClient", &hypervisorClient_);
    hypervisorClient_.start();
}

// 子阶段 3.4：首次开机向导、会话变化→业务数据归属接线、刷卡事件。
void TerminalApplication::initializeOnboardingAndDataWiring(const QCommandLineParser &options) {
    // 首次开机向导：只在“注册表里没有任何用户”时接管启动。
    // 调试豁免与门禁的 sessionGateBypassed 保持同一组 flag，
    // 否则 --ui-test / --no-login 会被向导挡住。
    const bool onboardingBypassed = options.isSet("skip-onboarding")
                                    || options.isSet("ui-test") || options.isSet("no-login");
    // 判定标准是「没有可用的管理员」，而不是「没有任何用户」：
    // 最后一名管理员被删掉后，哪怕还留着普通用户，也必须能重新初始化，
    // 否则这台终端永远没人能管理。
    const bool onboardingRequired = !onboardingBypassed && !userService_.hasAdminUser();
    // 只有「完全没有任何用户」时才清理旧数据；只剩普通用户时必须原样保留。
    // 缺陷（P2）：这段清理原来在启动路径上同步执行（主线程递归删 users/，
    // SD 卡上秒级）。依据 §11.2「启动不得卡在非关键路径」，
    // 推迟到 onboarding 界面出现、用户开始操作之后：
    //   · 主线程只做 rename（毫秒级）；
    //   · 递归删除交给 QtConcurrent；
    //   · rename 后原名路径已让位，向导随后新建的用户库不会被误删。
    // 另有 P2-12：清理清单里不再包含 viper-browser / QtWebEngine —— WebEngineProfile
    // 在 Main.qml 加载时就已 mkpath 这些目录，而这个定时器早于 load() 注册，
    // 3 秒后会把正在使用的 profile 目录改名再删掉（详见 retireStaleProfile 的说明）。
    if (onboardingRequired && !userService_.hasAnyUser() && !options.isSet("keep-stale-data")) {
        QTimer::singleShot(3000, &session_, [] {
            purgeRetiredProfile(retireStaleProfile());
        });
    }
    onboarding_.setStartupRequirement(onboardingRequired);
    if (onboardingBypassed && !userService_.hasAdminUser())
        qInfo().noquote() << "onboarding: bypassed by debug flag, no administrator";
    else if (onboardingRequired) {
        if (userService_.hasAnyUser())
            qInfo().noquote() << "onboarding: no administrator left, offering re-initialisation (regular users kept)";
        else
            qInfo().noquote() << "onboarding: no users, starting first-run setup";
    }
    engine_.rootContext()->setContextProperty("onboarding", &onboarding_);
    // §0.8.5：业务数据必须挂在当前登录用户上。会话变化时同步给连接管理器，
    // 否则 lane 门控拿不到用户，所有业务数据都会被拒。
    QObject::connect(&session_, &security::SessionManager::changed, &connection_, [this] {
        // 顺序有讲究：setActiveUserId() 会对已 attach 的会话重算归属并补落首次
        // 绑定，而补落要用当前用户的库。必须先注入库、再切身份 —— 反过来的话
        // bindFirst() 永远拿到 NOT_READY，首次绑定会被静默丢弃，设备表始终为空。
        const bool guest = session_.isGuest();
        const bool readable = session_.loggedIn() && !guest;
        connection_.setGuestSession(guest);
        // 设备绑定（§4/§6）：manager 的用户库只在「已登录且非访客」时注入，
        // 访客/未登录拿 nullptr，从根上禁止读任何人的绑定数据。
        deviceBinding_.setUserDatabase(readable ? session_.database() : nullptr);
        // QML 门面刷新审批列表（访客直接清空）。
        deviceBindingUi_.setUser(readable ? session_.activeUserId() : QString(), guest);
        if (!readable) deviceBindingUi_.clearPresence();
        // 用户数据作用域：便签/绘图/计算器历史/天气城市/音乐登录态都挂在
        // 当前账户下。访客与未登录一律置空（不持久化、不落盘），
        // 否则访客的改动会写进设备级位置，下一个人登录就看见了。
        const QString scopeUser = readable ? session_.activeUserId() : QString();
        systemTools_.setActiveUserId(scopeUser);
        musicService_.setActiveUserId(scopeUser);
        // 隐私三开关也是每用户状态：不跟着切会导致「一人关掉 L1-out，另一人仍是关的」。
        privacySettings_.setActiveUserId(scopeUser);
        // 演示同意记录要落 audit 表；离开用户库时必须置空，否则裸指针悬空。
        demoMode_.setAuditLog(readable && session_.database() ? session_.database()->audit()
                                                             : nullptr);
        connection_.setActiveUserId(session_.activeUserId());
        updateModuleDiscovery();
    });
    // 报告 §6.1：模块观测写进当前用户的加密库，模块侧不再写明文 JSON。
    connection_.observationSink = [this](const QString &, double value) {
        return session_.recordObservation(QStringLiteral("module"), value);
    };
    // T-08：刷卡事件接到安全服务，只解析出"该跳到哪个用户的 PIN 页"。
    // raw UID 不进 QML、不落盘；派生在 C++ 内部完成。
    QObject::connect(&connection_, &ConnectionManager::cardPresented,
                     &securityService_, [this](const QString &uidHex, int) {
        // 绑卡窗口内刷卡 = 绑定到当前用户（D8b），不参与"选用户"。
        if (securityService_.cardBindingWindowOpen()) {
            securityService_.bindCard(uidHex);
            securityService_.closeCardBindingWindow();
            return;
        }
        const QVariantMap result = securityService_.resolveCard(uidHex);
        if (result.value(QStringLiteral("matched")).toBool()) {
            const QString matchedUser = result.value(QStringLiteral("userId")).toString();
            emit securityService_.cardUserSelected(matchedUser);
        }
    });
    QObject::connect(&connection_, &ConnectionManager::bridgeAvailabilityChanged,
                     &securityService_, [this](bool available) {
        securityService_.setBridgeAvailable(available);
    });
    // start(device) 在上述 connect 之前执行，首次 connected 的可用性信号会丢；
    // 这里补一次当前状态，否则 resolveCard 永远 POSITION_UNKNOWN。
    securityService_.setBridgeAvailable(connection_.bridgeConnected());
}

// 子阶段 3.5：模块页宿主（动作出口 + 数据接口工厂 + userContext）、能力请求、
// 账号删除/清除我的数据、用户库切换。
void TerminalApplication::initializeModuleHostAndAccountWiring() {
    // 模块页的数据接口（§6.1）：每次加载页面按当前会话新建一个，
    // 作用域是 moduleId + instance + 当前登录用户。
    // 注意：factory 必须交给 ModulePageHost，由 load() 在注入 context 前调用；
    // 只赋值给 ConnectionManager 而无人调用，是 v16 发现的生产装配断链。
    // 模块页的「动作」出口（manifest.actions）：页面调 moduleAction.trigger("enable")，
    // 宿主转到 ConnectionManager::action → 插件 pi_module_action。模块页本身
    // 拿不到 connectionManager，这是它唯一的写入口。
    modulePageHost_.setActionSink([this](const QString &instance, const QString &action) {
        qInfo().noquote() << "module page action:" << instance << action;
        connection_.action(instance, action);
    });

    modulePageHost_.setDataApiFactory([this](const QString &instance) -> QObject * {
        if (!connection_.moduleDataApiFactory) return nullptr;
        // moduleId 从 module card 反查：QML 的 entry 不保证带 moduleId（v16 修复曾因此失效）。
        // 设备直连模块同样在 cards() 里（attach 时就建了会话），所以这条反查
        // 对两类模块都成立，宿主不必按模块名前缀另开一条路。
        int moduleId = 0;
        for (const QVariant &value : connection_.cards()) {
            const QVariantMap card = value.toMap();
            if (card.value(QStringLiteral("instance")).toString() == instance) {
                moduleId = card.value(QStringLiteral("moduleId")).toInt();
                break;
            }
        }
        if (moduleId <= 0) return nullptr;
        QObject *api = connection_.moduleDataApiFactory(moduleId, instance);
        // 模块页「提建议」→ 宿主按需本地推理（URL 方案 §4.3）。
        if (api)
            QObject::connect(api, SIGNAL(adviceRequested()), &hypervisorClient_, SLOT(requestLocalAdvice()), Qt::UniqueConnection);
        return api;
    });
    connection_.moduleDataApiFactory = [this](int moduleId, const QString &instance) -> QObject * {
        delete moduleDataApi_;
        // TerminalApplication 不是 QObject，父对象挂在 modulePageHost_ 上。
        moduleDataApi_ = new ModuleDataApi(moduleId, instance, &modulePageHost_);
        DataSchema schema = connection_.dataSchema(instance);
        // 设备直连模块没有插件包，ConnectionManager 里也没有它的 profile，
        // dataSchema() 返回 Missing。用页面目录声明的 data_schema 兜底，
        // 否则 appData 会以 schemaReady=false 拒绝一切写入，appAdvice 也绑不到
        // 模块上（建议链路整条断掉）。
        if (!schema.isValid()) {
            const QJsonObject declared = directSchemas_.value(instance);
            if (!declared.isEmpty()) schema = DataSchema::parseManifest(declared);
        }
        moduleDataApi_->setDataSchema(schema);
        // 方案 §4.2：写库成功后实时转发 record，L2 聚合才有持续输入。
        moduleDataApi_->setRecordSink([this](const QVariantMap &row) {
            hypervisorClient_.forwardRecord(row);
        });
        // 方案 §4.4：attachments 由 manifest 声明，宿主据此放开附件目录。
        modulePageHost_.setAttachments(schema.attachments());
        moduleDataApi_->setSessionManager(&session_);
        moduleDataApi_->setDatabase(session_.database());
        moduleDataApi_->setRetentionDays(systemTools_.retentionDays());
        moduleDataApi_->pruneRecords(systemTools_.retentionDays());
        modulePageHost_.setModuleDataApi(moduleDataApi_);
        if (!moduleAdviceApi_) {
            moduleAdviceApi_ = new ModuleAdviceApi(&hypervisorClient_, &modulePageHost_);
            modulePageHost_.setModuleAdviceApi(moduleAdviceApi_);
            const auto syncAdviceReady = [this] {
                if (!moduleAdviceApi_) return;
                // 方案 §4.5：未登录、锁屏、待改 PIN 时 appAdvice 一律不可用。
                moduleAdviceApi_->setSessionReady(session_.loggedIn() && !session_.locked()
                                                  && !session_.mustChangePin());
            };
            QObject::connect(&session_, &security::SessionManager::changed,
                             moduleAdviceApi_, syncAdviceReady);
            syncAdviceReady();
        }
        return moduleDataApi_;
    };

    // 方案 §0.7：模块页拿到的只读 userContext 必须跟着登录/锁屏/换号更新。
    // 之前只在 load() 时注入，updateUserContext() 无人调用，模块页永远是空上下文。
    {
        const auto syncUserContext = [this] {
            ModulePageHost::UserContext context;
            context.activeUserId = session_.activeUserId();
            context.locked = session_.locked();
            context.isAdmin = session_.isAdmin();
            modulePageHost_.updateUserContext(context);
        };
        QObject::connect(&session_, &security::SessionManager::changed,
                         &modulePageHost_, syncUserContext);
        syncUserContext();
    }

    // manifest 的 permissions 只记录为"请求"，授予仍须用户/管理员操作。
    connection_.requestedCapabilitiesSink = [this](int moduleId, const QStringList &capabilities) {
        securityService_.noteRequestedCapabilities(moduleId, capabilities);
    };
    // 账户删除：卡索引/权限矩阵不在加密库里，由宿主在同一事件循环内清理。
    // 方案 §8.3：账号删除前后要给 daemon 一次机会删掉该 subject 的聚合数据。
    // 这个信号在 removeRecord 之前发出，此时会话仍然有效，privacy.delete 才能
    // 通过 hello 身份校验。
    //
    // privacy.delete 已改成信号驱动（旧同步版本用栈上 QEventLoop + `[&]`，
    // 超时后回调写已析构栈帧）。删除失败只记日志、不阻塞账号删除：daemon 不可
    // 用是 §4.8 明确允许的降级路径，账号本身必须还能删掉。
    // TerminalApplication 不是 QObject（final 且无基类），不能拿 this 当 connect 的
    // context；这里用 sender 自己当 context，生命周期与成员一致。
    QObject::connect(&hypervisorClient_, &HypervisorClient::deleteAnalyticsFinished,
                     &hypervisorClient_, [](const QVariantMap &result) {
        if (!result.value(QStringLiteral("ok")).toBool()) {
            qWarning() << "account deletion: hypervisor analytics purge failed"
                       << result.value(QStringLiteral("error")).toString();
        }
    });
    QObject::connect(&session_, &security::SessionManager::accountDeletionRequested,
                     &hypervisorClient_, [this](const QString &) {
        hypervisorClient_.requestDeleteMyAnalytics();
    });
    // 「清除我的数据」：库内时序数据由 SecurityService 清，文件级数据（便签、
    // 绘图、页面设置、音乐登录态）在应用数据目录里，必须由宿主一起删掉，
    // 否则清完数据便签还在。
    QObject::connect(&securityService_, &SecurityService::ownDataPurged, &systemTools_,
                     [this] {
        const QString userId = session_.activeUserId();
        if (!userId.isEmpty()) systemTools_.removeUserDataRoot(userId);
        // QSettings 把值缓存在内存，删了 ini 文件它照样返回旧值。
        systemTools_.reloadUserScope();
    });

    QObject::connect(&session_, &security::SessionManager::userDeleted,
                     &securityService_, [this](const QString &userId) {
        securityService_.forgetUser(userId);
        // 删号必须同时释放设备归属。注册表若不清理，设备会永久挂在一个不存在
        // 的用户上：其他人的绑定请求永远无人审批，也接不掉 —— 只能靠手工删库。
        const int released = deviceBinding_.releaseOwnedDevices(userId);
        if (released > 0) {
            qInfo().noquote() << "device binding: released" << released
                              << "device(s) owned by deleted user";
        }
    });
    // 最后一名管理员被删掉后把首次开机向导重新拉起来，用户不用重启就能重建管理员。
    // 判定必须是「没有管理员」而不是「没有用户」：删掉管理员但还留着普通用户时，
    // 注册表非空，旧条件不会触发，界面会直接落到锁屏（实测）。
    QObject::connect(&session_, &security::SessionManager::userDeleted,
                     &onboarding_, [this](const QString &) {
        if (!userService_.hasAdminUser()) onboarding_.rearm();
    });
    // 当前用户加密库的指针必须跟着登录/退出/删号走：
    // SecurityService 的 bindCard/备份/审计都以 database_->isOpen() 为前提，
    // 只传一次 nullptr 会让这些入口永远 NOT_AUTHORIZED。
    QObject::connect(&session_, &security::SessionManager::databaseChanged,
                     &securityService_, [this](security::UserDatabase *database) {
        securityService_.setUserDatabase(database);
        // 胶囊读的是当前用户的库：切用户/退出必须立刻换库，旧读数不许留在界面上。
        moduleSummary_.setDatabase(database);
        if (moduleDataApi_) {
            moduleDataApi_->setDatabase(database);
            moduleDataApi_->pruneRecords(systemTools_.retentionDays());
        }
    });
    // 设备绑定：用户库指针与 SecurityService 同一时机注入。登录时 changed 与
    // databaseChanged 的先后不作保证，两个入口都同步一次，先到者把状态补齐。
    QObject::connect(&session_, &security::SessionManager::databaseChanged,
                     &deviceBindingUi_, [this](security::UserDatabase *database) {
        const bool readable = session_.loggedIn() && !session_.isGuest();
        deviceBinding_.setUserDatabase(readable ? database : nullptr);
        // 登录时 begin() 的 changed 比 openDatabase() 早，那一刻库还是空的，
        // 首次绑定只能推迟到这里补写 —— 这是「模块先插、用户后登录」的唯一
        // 落库时机。
        connection_.retryDeviceBindingWrites();
        deviceBindingUi_.refresh();
        updateModuleDiscovery();
    });
    securityService_.setUserDatabase(session_.database());
}

// 阶段 4/4：自动化与启动收尾 —— ORANGE_PI_AUTO_LOGIN、测试门禁旁路、最后一批
// context property、QML 加载。
// 必须最后执行：自动登录会触发 SessionManager::changed，而接收方在阶段 3 才接好；
// sessionGateBypassed / modulePageHost / efficientRendering 也都要在 engine_.load()
// 之前定稿，否则首帧 QML 读到的是旧状态。
void TerminalApplication::initializeAutomationHooks(const QCommandLineParser &options) {
    // 调试/演示：ORANGE_PI_AUTO_LOGIN=<pin> 用第一个用户自动登录（原见早期
    // 开发日志 09，该日志已移除）。PIN 只从环境读一次，不写日志、不落盘。
    const QString autoLoginPin = qEnvironmentVariable("ORANGE_PI_AUTO_LOGIN");
    if (!autoLoginPin.isEmpty() && session_.hasUsers()) {
        const QVariantList users = session_.users();
        if (!users.isEmpty()) {
            const QString userId =
                users.first().toMap().value(QStringLiteral("userId")).toString();
            // ORANGE_PI_LOGIN_ASYNC=1 走 KDF 子进程的异步路径（默认同步，
            // 保持历史行为便于对照）。异步时用 loginFinished 收尾。
            if (qEnvironmentVariable("ORANGE_PI_LOGIN_ASYNC") == QLatin1String("1")) {
                auto handled = std::make_shared<bool>(false);
                QObject::connect(&session_, &security::SessionManager::loginFinished, &session_,
                                 [this, handled](const QString &code) {
                    if (*handled) return;
                    *handled = true;
                    qInfo().noquote() << "auto-login(async):" << (code.isEmpty() ? "ok" : code);
                    connection_.setActiveUserId(session_.activeUserId());
                });
                // 等事件循环稳定后再发起：自动登录发生在初始化阶段，主线程正忙于
                // QML/WebEngine 初始化，此时发请求会把“回调延迟”算进登录耗时。
                // TerminalApplication 不是 QObject：定时器与连接上下文挂到 session_ 上。
                auto *asyncLoginDelay = new QTimer(&session_);
                asyncLoginDelay->setSingleShot(true);
                QObject::connect(asyncLoginDelay, &QTimer::timeout, &session_,
                                 [this, userId, autoLoginPin] {
                    const bool sent = session_.loginWithWorker(userId, autoLoginPin);
                    qInfo().noquote() << "auto-login(async):" << (sent ? "sent" : "fallback");
                });
                asyncLoginDelay->start(3000);
            } else {
                const QString code = session_.login(userId, autoLoginPin);
                qInfo().noquote() << "auto-login:" << (code.isEmpty() ? "ok" : code);
            }
        }
    }
    connection_.setActiveUserId(session_.activeUserId());
    // 自动化审计（--ui-test）以无用户配置启动，门控会拒绝业务数据；
    // 仅测试路径注入一个占位用户，让审计能走完既有业务断言。
    if (options.isSet("ui-test"))
        connection_.setActiveUserId(QStringLiteral("ui-test-user"));
    // 人工测试同样不能卡在门禁上：--no-login 跳过门禁，但不跑自动点按脚本。
    // 已经有真实会话（ORANGE_PI_AUTO_LOGIN）时不要覆盖它。
    else if (options.isSet("no-login") && session_.activeUserId().isEmpty())
        connection_.setActiveUserId(QStringLiteral("test-user"));
    // 自动化审计（--ui-test）以全新配置启动、从不登录；门禁若照常生效，
    // 审计脚本点不到桌面会被误判为产品回归。仅测试路径关闭门禁。
    engine_.rootContext()->setContextProperty(
        "sessionGateBypassed", options.isSet("ui-test") || options.isSet("no-login"));
    // §0.7：模块页用独立引擎，宿主对象不在它的 context 里。
    engine_.rootContext()->setContextProperty("modulePageHost", &modulePageHost_);
    // QML binds directly to the persisted setting; never freeze it at startup.
    engine_.rootContext()->setContextProperty("efficientRendering", systemTools().energySaving());
    // 截图/审计夹具（--preview-summary）：本机没有模块硬件可 attach，
    // 「已连接模块」会一直是空的。这里注入两张假卡片 + 真 manifest 解析出的
    // schema，记录仍写进当前登录用户的加密库并走 latestModuleRecords 查询，
    // 所以渲染链路（schema → SQL → 文案 → 过期判定）都是真的，只有卡片来源是模拟的。
    if (options.isSet("preview-summary")) {
        auto *seedTimer = new QTimer(&session_);
        seedTimer->setInterval(400);
        QObject::connect(seedTimer, &QTimer::timeout, &session_, [this, seedTimer] {
            security::UserDatabase *database = session_.database();
            if (!database || !database->isOpen())
                return;
            seedTimer->stop();
            seedTimer->deleteLater();
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            database->appendModuleRecord(
                201, QStringLiteral("bp-preview"),
                QStringLiteral("measurement.blood_pressure"), QStringLiteral("measurement"),
                1, 365, now - 2000, now - 2000, QStringLiteral("device.auto"),
                QJsonObject{{QStringLiteral("systolic"), 128},
                            {QStringLiteral("diastolic"), 82},
                            {QStringLiteral("pulse"), 64}},
                true);
            database->appendModuleRecord(
                81, QStringLiteral("fence-preview"),
                QStringLiteral("sample.ir_fence"), QStringLiteral("sample"),
                1, 365, now - 3 * 3600 * 1000, now - 3 * 3600 * 1000,
                QStringLiteral("device.auto"),
                QJsonObject{{QStringLiteral("enabled"), true},
                            {QStringLiteral("changes"), 7},
                            {QStringLiteral("battery_percent"), 87}},
                true);
            auto previewSchema = [](const char *json) {
                return DataSchema::parseManifest(
                    QJsonDocument::fromJson(QByteArray(json)).object());
            };
            moduleSummary_.setPreviewSchema(
                QStringLiteral("bp-preview"),
                previewSchema(R"json({"data_schema":{"version":1,"records":{
                    "measurement.blood_pressure":{"kind":"measurement","stale_after":300,
                     "summary":[{"fields":["systolic","diastolic"],"format":"{systolic}/{diastolic} mmHg"},
                                {"fields":["pulse"],"format":"{pulse} 次/分"}],
                     "fields":{"systolic":{"type":"int"},"diastolic":{"type":"int"},
                               "pulse":{"type":"int"}}}}}})json"));
            moduleSummary_.setPreviewSchema(
                QStringLiteral("fence-preview"),
                previewSchema(R"json({"data_schema":{"version":1,"records":{
                    "sample.ir_fence":{"kind":"sample","stale_after":900,
                     "summary":[{"fields":["enabled"],"format":"护栏{enabled}"},
                                {"fields":["changes"],"format":"{changes} 次变化"},
                                {"fields":["battery_percent"],"format":"电量 {battery_percent}%"}],
                     "fields":{"enabled":{"type":"bool"},"changes":{"type":"int"},
                               "battery_percent":{"type":"int","unit":"%"}}}}}})json"));
            // 第三张卡片只声明 summary、不写记录：用来核对「暂无数据」分支。
            moduleSummary_.setPreviewSchema(
                QStringLiteral("temp-preview"),
                previewSchema(R"json({"data_schema":{"version":1,"records":{
                    "sample.temperature":{"kind":"sample",
                     "summary":{"fields":["temperature_c"],"format":"{temperature_c} °C"},
                     "fields":{"temperature_c":{"type":"double","unit":"°C"}}}}}})json"));
            moduleSummary_.setPreviewCards(QVariantList{
                QVariantMap{{QStringLiteral("instance"), QStringLiteral("bp-preview")},
                            {QStringLiteral("moduleId"), 201},
                            {QStringLiteral("title"), QStringLiteral("血压假数据")},
                            {QStringLiteral("ready"), true}},
                QVariantMap{{QStringLiteral("instance"), QStringLiteral("fence-preview")},
                            {QStringLiteral("moduleId"), 81},
                            {QStringLiteral("title"), QStringLiteral("红外护栏")},
                            {QStringLiteral("ready"), true}},
                QVariantMap{{QStringLiteral("instance"), QStringLiteral("temp-preview")},
                            {QStringLiteral("moduleId"), 202},
                            {QStringLiteral("title"), QStringLiteral("温湿度")},
                            {QStringLiteral("ready"), true}}});
            moduleSummary_.refresh();
        });
        seedTimer->start();
    }

    {
        // P4：Main.qml 同步加载是冷启动的大头，单独计时便于回归对比。
        QElapsedTimer loadTimer;
        loadTimer.start();
        engine_.load(QUrl("qrc:/qt/qml/OrangePiTerminal/Main.qml"));
        qInfo().noquote() << "STARTUP_PHASE qml_load_ms" << loadTimer.elapsed();
    }
}

// §4.5：登录后按当前用户库里的绑定记录扫描周边模块。
// 只在「已登录 + 非访客 + 未锁屏 + 用户库已打开」时运行；登出/切用户/锁屏立即
// 停止，避免常驻扫描耗电。扫描结果只用于 UI 提示（「已发现已绑定设备」）与
// data_lost 时的重试尝试，绝不代替 attach 判定。
void TerminalApplication::updateModuleDiscovery() {
    // 设备绑定的「登录后自动连接」不再依赖 mDNS/BLE 扫描。
    //
    // 主形态是模块插在桥板上：模块的 mDNS 广播要等 LAN 数据面就绪才发，纯触点
    // 供电时根本不广播；BLE 广播名又不带 uid（module_data_ble_gatt 只设 name）。
    // 也就是说扫描对主要形态命中率是 0，却要每 10 秒起一次 BLE 扫描，白耗电。
    // 真正让已绑定设备连上的是桥板每 3 秒重播的 attach —— 那条链路一直在工作。
    //
    // 所以这里改成「登录后按设备表主动重连一次」：对每个 auto_connect 的已绑定
    // 设备，会话已存在但掉线就重连；没有会话的等桥板 attach（控制面仍是唯一
    // 可信的插入信号，module_uid 只从 attach 事件取）。
    if (moduleDiscovery_.running()) moduleDiscovery_.stop();
    discoveryUids_.clear();
    const bool shouldRun = session_.loggedIn() && !session_.isGuest() && !session_.locked()
                           && deviceBinding_.userDatabase() != nullptr;
    if (!shouldRun) return;
    const QVector<security::UserDatabase::BoundDevice> devices =
        deviceBinding_.userDatabase()->boundDevices();
    for (const auto &device : devices) {
        if (device.autoConnect && !device.deviceUid.isEmpty())
            connection_.reconnectBoundDevice(device.deviceUid);
    }
}
