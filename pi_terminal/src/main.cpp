#include <QApplication>
#include <QByteArray>
#include <QCommandLineParser>
#include <QIcon>
#include <QFontDatabase>
#include <QFont>
#include <QQuickStyle>
#include <QPainter>
#include <QPixmap>
#include <QSplashScreen>
#include <QCoreApplication>
#include <csignal>
#include <QTimer>
#include <QWindow>
#include <QQuickWindow>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QScreen>
#include <QSysInfo>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QStringList>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QtWebEngineQuick/qtwebenginequickglobal.h>
#ifdef TERMINAL_HAVE_QUICKTHEME_PRIVATE
#include <QtQuickTemplates2/private/qquicktheme_p.h>
#endif

#include "app/TerminalOptions.h"
#include "net/NetChannels.h"
#include "app/AdminInitializer.h"
#include "app/TerminalRuntime.h"
#include "ui/TerminalUi.h"
#include "SchemeRegistry.h"
#include "i18n/Translations.h"
#include <QSettings>

// PGO：instrumented 构建里由 gcov 运行时提供；普通构建里是空弱符号。
extern "C" void __gcov_dump(void) __attribute__((weak));

namespace {

// QTWEBENGINE_CHROMIUM_FLAGS 由 Qt WebEngine 按「空白分隔、支持引号」的规则
// 解析成 Chromium 命令行参数（QProcess::splitCommand 语义）。这里用同一套
// 规则读写：只有自己 split/join 才谈得上「删掉某个参数」或「覆盖某个参数」；
// 直接字符串拼接一旦遇到带空格的 --user-agent 就会被拆成多个参数。
QStringList splitChromiumFlags(const QByteArray &raw)
{
    return QProcess::splitCommand(QString::fromLocal8Bit(raw));
}

QByteArray joinChromiumFlags(const QStringList &flags)
{
    QStringList rendered;
    rendered.reserve(flags.size());
    for (const QString &flag : flags) {
        // 含空白的参数（目前只有 --user-agent）必须重新加引号，
        // 否则下一次解析时会被拆坏。
        if (flag.contains(QLatin1Char(' ')) || flag.contains(QLatin1Char('\t')))
            rendered.append(QLatin1Char('"') + flag + QLatin1Char('"'));
        else
            rendered.append(flag);
    }
    return rendered.join(QLatin1Char(' ')).toLocal8Bit();
}

// 删掉某个开关的所有写法（"--name=value" 与裸 "--name"），返回被删掉的原始
// 写法。用于强制覆盖：环境里预先写好的 --proxy-server / --proxy-bypass-list
// 一律作废，安全参数只认本进程下面追加的那一份。
//
// 返回被删项是为了打日志。覆盖本身是对的，但「配置文件里写了却不生效、且
// 没有任何提示」是运维最难排查的一类问题——删掉什么必须让日志说得清楚。
QStringList eraseChromiumFlag(QStringList *flags, const QString &name)
{
    QStringList erased;
    const QString prefix = name + QLatin1Char('=');
    for (int index = flags->size() - 1; index >= 0; --index) {
        const QString &flag = flags->at(index);
        if (flag != name && !flag.startsWith(prefix)) continue;
        erased.prepend(flag);
        flags->removeAt(index);
    }
    return erased;
}

// 补参数：环境里已经写了同名开关就不重复追加（最后一次解析以先出现的为准，
// 重复值只会让日志和排查变脏）。
void appendChromiumFlagIfMissing(QStringList *flags, const QString &value)
{
    const int equals = value.indexOf(QLatin1Char('='));
    const QString name = equals > 0 ? value.left(equals) : value;
    const QString prefix = name + QLatin1Char('=');
    for (const QString &flag : *flags)
        if (flag == name || flag.startsWith(prefix)) return;
    flags->append(value);
}

// P2-5：Chromium 参数有两个来源，必须在进程里合并。
//
// 背景（systemd 语义，systemd 255 实测）：unit 文件里无法表达「默认值 +
// 用户扩展」——
//   · EnvironmentFile= 的优先级高于 Environment=（systemd.exec：「Settings
//     from these files override settings made with Environment=」），写在
//     Environment= 的默认值会被 terminal.env 整体覆盖；
//   · Environment= 的值**不做变量展开**（systemd.exec 的示例明确写
//     `"VAR3=$word 5 6"` 得到字面 `$word 5 6`；实测
//     `Environment="FOO=${BAR:-baz}"` 传下去是字面量），所以
//     `Environment="QTWEBENGINE_CHROMIUM_FLAGS=--disable-gpu ${QTWEBENGINE_CHROMIUM_FLAGS}"`
//     拼不出来，只会把 `${...}` 当成一个参数传给 Chromium。
//
// 于是把合并放进进程：terminal.env 是部署侧与用户唯一可改的入口
//（见 docs/DEPLOY.md 与 TerminalApplication::loadTerminalEnvFile 的同类处理），
// 这里按同一套简单规则读一次，与从 unit/桌面环境继承的值合并；同名参数以
// 文件为准。这样 systemd 启动与桌面直接启动（不经 systemd）行为一致，
// 也不再依赖 systemd 版本的覆盖语义。
QByteArray deploymentEnvValue(const QString &path, const QByteArray &key)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    const QByteArray prefix = key + '=';
    for (const QByteArray &raw : file.readAll().split('\n')) {
        const QByteArray line = raw.trimmed();
        if (line.isEmpty() || line.startsWith('#')) continue;
        if (!line.startsWith(prefix)) continue;
        QByteArray value = line.mid(prefix.size()).trimmed();
        // 按 systemd EnvironmentFile 的引号规则还原：整行值被引号包裹时，
        // 外层引号是定界符、不是值的一部分，双引号内的 \" 与 \\ 还要解转义。
        // 这一点对 Chromium 参数是必需的：带空格的 UA 必须写成
        //   QTWEBENGINE_CHROMIUM_FLAGS="--user-agent=\"Mozilla/5.0 (X11; ...)\""
        // systemd 交给进程的是带**内层**引号的字符串，再由 WebEngine 按
        // splitCommand 语义解析。若只去掉外层引号而不解转义，splitCommand
        // 会把 UA 按空格拆成多个参数。
        if (value.size() >= 2 && value.startsWith('"') && value.endsWith('"')) {
            value = value.mid(1, value.size() - 2);
            value.replace("\\\"", "\"").replace("\\\\", "\\");
        } else if (value.size() >= 2 && value.startsWith('\'') && value.endsWith('\'')) {
            value = value.mid(1, value.size() - 2);
        }
        return value;
    }
    return {};
}

// 同名参数（"--name" 或 "--name=value"）以 fromDeployment 为准：
// 部署文件是人工编辑的唯一入口，进程环境里的同项可能只是 unit 里的默认值。
QStringList mergeChromiumFlags(const QStringList &fromEnvironment,
                               const QStringList &fromDeployment)
{
    QStringList merged = fromEnvironment;
    for (const QString &flag : fromDeployment) {
        const int equals = flag.indexOf(QLatin1Char('='));
        const QString name = equals > 0 ? flag.left(equals) : flag;
        const QString prefix = name + QLatin1Char('=');
        for (int index = merged.size() - 1; index >= 0; --index) {
            const QString &existing = merged.at(index);
            if (existing == name || existing.startsWith(prefix)) merged.removeAt(index);
        }
        merged.append(flag);
    }
    return merged;
}

// 启动期原生 splash：logo + 下方旋转弧（Win11 开机那种观感）。
// 这是 QML 引擎起来之前唯一能显示的窗口，所以用 QSplashScreen + QPainter 画，
// 不依赖 QML/Controls；logo 走 qrc 里的 256 PNG（SVG 还要 svg 插件，PNG 更稳）。
// 刻意不显示阶段文字：进度本来就不可知，只让转圈表示"在忙"。
class BootSplash : public QSplashScreen
{
public:
    explicit BootSplash(const QSize &size) : size_(size)
    {
        logo_ = QPixmap(QStringLiteral(":/icons/pi-terminal-icon-256.png"));
        setPixmap(render());
        ticker_.setInterval(33);
        QObject::connect(&ticker_, &QTimer::timeout, this, [this] {
            angle_ = (angle_ + 12) % 360;
            setPixmap(render());
        });
        ticker_.start();
    }

    // 兼容旧调用点：main() 仍会 note() 一行真实信息，这里保留接口但不再上屏，
    // 否则又会变成"控制台日志"，与新的开机观感冲突。
    void note(const QString &text) { Q_UNUSED(text) }

private:
    QPixmap render() const
    {
        QPixmap pm(size_);
        pm.fill(QColor(8, 18, 31));
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing);
        p.setRenderHint(QPainter::SmoothPixmapTransform);

        // logo：取屏幕短边 26%，夹在 96~200 之间。
        const int shortSide = qMin(size_.width(), size_.height());
        const int logo = qBound(96, int(shortSide * 0.26), 200);
        const int ringRadius = qBound(18, logo / 7, 34);
        // logo 与转圈的间距：原来只有 logo/6（约 16~33dp），挤在一起。
        // 改成短边 10%，并且让「logo + 间距 + 环」整体在屏幕垂直居中，
        // 上下留白对称（两个元素的中心落在屏幕中线上）。
        const int gapBetween = qMax(28, int(shortSide * 0.10));
        const int total = logo + gapBetween + ringRadius * 2;
        const int logoX = (size_.width() - logo) / 2;
        const int logoY = qMax(8, (size_.height() - total) / 2);
        if (!logo_.isNull())
            p.drawPixmap(QRect(logoX, logoY, logo, logo), logo_);

        // 转圈：淡色底环 + 90° 高亮弧，顺时针匀速。
        const int thickness = qMax(3, ringRadius / 4);
        const int cx = size_.width() / 2;
        const int cy = logoY + logo + gapBetween + ringRadius;
        const QRectF box(cx - ringRadius, cy - ringRadius, ringRadius * 2, ringRadius * 2);

        QPen track(QColor(133, 222, 255, 46));
        track.setWidthF(thickness);
        track.setCapStyle(Qt::RoundCap);
        p.setPen(track);
        p.drawArc(box, 0, 360 * 16);

        QPen arc(QColor(133, 222, 255));
        arc.setWidthF(thickness);
        arc.setCapStyle(Qt::RoundCap);
        p.setPen(arc);
        // drawArc 单位是 1/16 度、逆时针为正；取负角让弧顺时针跑。
        p.drawArc(box, -angle_ * 16, -90 * 16);

        p.end();
        return pm;
    }

    QSize size_;
    QPixmap logo_;
    QTimer ticker_;
    int angle_ = 0;
};


// QGuiApplication::setFont() 只影响普通 Text；Material 控件从 QQuickTheme
// 的各 Scope 取字体，默认是 Roboto。这里先让 Controls 插件创建主题实例，
// 再逐个 Scope 只替换 family，保留每个控件原本的 px/pt 字号。
//
// QQuickTheme 是私有接口：官方 Qt 安装器自带私有头，Debian/Ubuntu 把它拆到
// qt6-declarative-private-dev（Qt 6.4.2 系统包默认不带）。没有私有头时退回
// 仅 setFont() 的 System scope，构建不再因缺头失败。
void applyControlFontFamily(const QFont &applicationFont)
{
#ifdef TERMINAL_HAVE_QUICKTHEME_PRIVATE
    // 独立热身引擎：初始化 Controls 主题；销毁后 QQuickTheme 的全局实例
    // 仍会保留字体设置，后续 TerminalRuntime 的引擎直接复用。
    QQmlEngine warmEngine;
    QQmlComponent warmup(&warmEngine);
    warmup.setData("import QtQuick\nimport QtQuick.Controls\nItem {}",
                   QUrl(QStringLiteral("qrc:/font-theme-warmup.qml")));
    QObject *warm = warmup.create();
    if (!warm) {
        qWarning().noquote() << "font-theme: warmup failed:" << warmup.errorString();
        return;
    }

    QQuickTheme *theme = QQuickTheme::instance();
    if (!theme) {
        delete warm;
        qWarning("font-theme: QQuickTheme unavailable; controls keep style font");
        return;
    }

    QFont base[QQuickTheme::Tumbler + 1];
    for (int scope = QQuickTheme::System; scope <= QQuickTheme::Tumbler; ++scope)
        base[scope] = QQuickTheme::font(static_cast<QQuickTheme::Scope>(scope));
    base[QQuickTheme::System] = applicationFont;

    for (int scope = QQuickTheme::System; scope <= QQuickTheme::Tumbler; ++scope) {
        QFont font = base[scope];
        font.setFamily(applicationFont.family());
        theme->setFont(static_cast<QQuickTheme::Scope>(scope), font);
    }
    delete warm;
#else
    Q_UNUSED(applicationFont);
    qInfo().noquote() << "font-theme: QQuickTheme private API unavailable;"
                         " controls keep style default font";
#endif
}

}  // namespace

// 启动分段计时（P4）：冷启动只能看到一条 STARTUP_READY，卡在哪一段无法定位。
// 只打时间戳，不做任何业务改动；发版时可整体删除。
static QElapsedTimer gBootClock;

int main(int argc, char **argv) {
    gBootClock.start();
    // 平台兜底：QQuickWidget 在 Wayland 下会偶发卡帧。
    // Viper 的浏览器界面用 QQuickWidget 渲染到 FBO、再由 QWidget 合成，
    // Wayland 的 frame 回调一旦丢失，主线程就长时间停在 poll 等合成器——
    // 表现为解锁这类带动画的场景「卡死」（实测：卡住时主线程 S 态、
    // wchan=poll_schedule_timeout、CPU 0~2%，不是死锁也不是死循环）。
    // XWayland 下相同操作不卡。所以：系统同时提供 Wayland 与 X 时优先 xcb；
    // 纯 Wayland（没有 DISPLAY）保持原样，避免强制切过去直接起不来。
    // 想留在 Wayland 的设 ORANGE_PI_TERMINAL_ALLOW_WAYLAND=1。
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")
        && !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")
        && !qEnvironmentVariableIsEmpty("DISPLAY")
        && !qEnvironmentVariableIsSet("ORANGE_PI_TERMINAL_ALLOW_WAYLAND")) {
        qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("xcb"));
        qInfo().noquote() << i18n::t(QStringLiteral("platform: Wayland 桌面下 QQuickWidget 会偶发卡帧，改用 xcb（XWayland）"));
    }

    // P2-4 的判定要早于 Chromium 参数（software 后端下要补 --disable-gpu），
    // 所以放在最前面。本次启动的图形后端只由这一个环境变量决定。
    const QString quickBackend =
        QString::fromLocal8Bit(qgetenv("QT_QUICK_BACKEND")).trimmed().toLower();
    const bool softwareRendering = quickBackend == QLatin1String("software");

    // P2-5：进程环境（systemd unit / 桌面会话）与部署文件 terminal.env 合并，
    // 详见 mergeChromiumFlags 的说明。同名参数以 terminal.env 为准。
    QStringList chromiumFlags = mergeChromiumFlags(
        splitChromiumFlags(qgetenv("QTWEBENGINE_CHROMIUM_FLAGS")),
        splitChromiumFlags(deploymentEnvValue(
            QStringLiteral("/etc/orange-pi-terminal/terminal.env"),
            QByteArrayLiteral("QTWEBENGINE_CHROMIUM_FLAGS"))));

    // 触屏：桌面站点默认按鼠标/滚轮渲染，触摸事件必须显式打开。
    // 这条现在是唯一的触摸滚动兜底：QML 側已删掉 DragHandler 里的
    // window.scrollBy() 注入，改由 Chromium 原生触摸滚动接管
    //（见 qml/BrowserWheel.qml / BrowserScroll.js），缺了它触摸滚动会完全失效。
    //
    // 强制覆盖而不是「没写才补」：设备是 1024×600 触摸屏，通常没有鼠标，
    // 触摸滚动失效等于浏览器不可用。terminal.env 是外部可改文件，里面任何
    // 一行 --touch-events=disabled（多半是从桌面机器调参时抄过来的）都会让
    // 整机的触摸滚动静默失效，而 QML 侧已经不再有 scrollBy 兜底。鼠标滚轮
    // 不受该开关影响（它只决定 Chromium 是否上报触摸事件与
    // 'ontouchstart' 的真假），所以在触屏机上把它钉死成 enabled 不会牺牲桌面
    // 调试能力；真要关掉得改代码，并且日志里会写明覆盖了什么。
    const QStringList overriddenTouchEvents =
        eraseChromiumFlag(&chromiumFlags, QStringLiteral("--touch-events"));
    if (!overriddenTouchEvents.isEmpty())
        qWarning().noquote() << i18n::t(QStringLiteral("chromium: 忽略配置里的 %1，触摸终端强制使用 --touch-events=enabled"))
                                    .arg(overriddenTouchEvents.join(QLatin1Char(' ')));
    chromiumFlags.append(QStringLiteral("--touch-events=enabled"));

    // 捏合缩放：只有打开这个开关，Chromium 才把双指手势识别成 pinch-zoom，
    // 否则双指仍是滚动。别指望页面侧：touch-action 的默认值 auto 本来就允许
    // pan + pinch，Main.qml 往 html/body 上写的 "pan-x pan-y pinch-zoom" 只是
    // 兜底（touch-action 不继承，只对命中的那个元素及其祖先链生效），拿掉它
    // 也不影响捏合；真正决定捏合能否发生的是下面这两行。
    //
    // 不要顺手加 --enable-touch-drag-drop：那是给"触摸拖动 HTML5 draggable
    // 元素"用的，和滚动/捏合无关，打开后长按照片会先起一个拖拽影子，
    // 反而干扰文字选择与上下文菜单。
    //
    // --disable-pinch 必须先删掉：terminal.env 是外部可改文件，从桌面机器抄来
    // 的调参行里带一条 --disable-pinch，就会让触屏机的双指缩放静默失效，
    // 和上面 --touch-events 的处理同理。这里是触摸终端，钉死成 enabled。
    eraseChromiumFlag(&chromiumFlags, QStringLiteral("--disable-pinch"));
    appendChromiumFlagIfMissing(&chromiumFlags, QStringLiteral("--enable-pinch"));

    // 浏览器是独立网络栈（Chromium），只能在进程启动前用参数把它指向本地代理。
    // 端口来自 NetChannels，避免与 TerminalApplication/代理端漂移；代理关闭该
    // 通道时会回 403，Chromium 表现为 ERR_TUNNEL_CONNECTION_FAILED。
    //
    // P0-1（安全，一行）：Chromium 在 --proxy-server 之外还有一条**隐式 bypass
    // 规则**——localhost / 127.0.0.0/8 / ::1 一律直连，不经过代理
    //（net/proxy_resolution/proxy_bypass_rules.cc 里 AddRuleFromString 对
    // "<local>" 与回环地址的内置处理）。也就是说只设 --proxy-server 时，
    // 网页里的 fetch("http://127.0.0.1:22") 会绕过代理直接打到本机任意端口，
    // 代理那边的 channel/target 校验完全失效。`<-loopback>` 是 Chromium 专门
    // 用来撤销这条隐式规则的写法（docs：chromium.googlesource.com 的
    // proxy_config / net/docs/proxy.md），加上它之后回环流量也必须走代理，
    // 由代理按 targetAllowed() 拒绝非公网目标。
    //
    // 同时这三个参数必须**强制覆盖**而不是「环境变量没写才补」：
    // QTWEBENGINE_CHROMIUM_FLAGS 来自 terminal.env 或进程环境，任何能在环境里
    // 写一个 --proxy-server=（或 --proxy-bypass-list=*）的东西，都能把这道边界
    // 整个关掉。所以先删同名参数，再追加本进程的唯一一份。
    //
    // --disable-quic：QUIC 走 UDP，不经过 HTTP 代理，必须关掉。
    eraseChromiumFlag(&chromiumFlags, QStringLiteral("--proxy-server"));
    eraseChromiumFlag(&chromiumFlags, QStringLiteral("--proxy-bypass-list"));
    eraseChromiumFlag(&chromiumFlags, QStringLiteral("--disable-quic"));
    chromiumFlags.append(QStringLiteral("--proxy-server=http://127.0.0.1:%1")
                             .arg(NetChannels::BrowserPort));
    chromiumFlags.append(QStringLiteral("--proxy-bypass-list=<-loopback>"));
    chromiumFlags.append(QStringLiteral("--disable-quic"));

    // P2-3：WebRTC 的 ICE 候选默认可以走 UDP 直连，完全绕开 HTTP 代理
    //（Chromium 的代理只接管 URLRequest，RTC 是独立 socket 栈）。
    // disable_non_proxied_udp 要求所有 WebRTC 流量经代理，没有代理就不建连；
    // 否则网页可以通过 RTCPeerConnection 把内网访问/外连绕过去。
    appendChromiumFlagIfMissing(
        &chromiumFlags,
        QStringLiteral("--force-webrtc-ip-handling-policy=disable_non_proxied_udp"));

    // P0-2：嵌入式必备的三个 flag。
    // --disable-dev-shm-usage：小内存板卡/容器里 /dev/shm 往往只有 64 MB，
    //   Chromium 的共享内存分配失败会让渲染进程直接崩（白屏、SIGBUS），
    //   改成落到 /tmp。
    // --renderer-process-limit=2：Pi 3B/4B 只有 1~4 GB 内存，单个渲染进程
    //   50~150 MB；不设上限时多开标签页很快就会 OOM。
    // --js-flags=--max-old-space-size=256：V8 默认堆上限按 64 位桌面机器给，
    //   单个页面能吃掉几百 MB，压到 256 MB。
    appendChromiumFlagIfMissing(&chromiumFlags, QStringLiteral("--disable-dev-shm-usage"));
    appendChromiumFlagIfMissing(&chromiumFlags, QStringLiteral("--renderer-process-limit=2"));
    appendChromiumFlagIfMissing(&chromiumFlags,
                                QStringLiteral("--js-flags=--max-old-space-size=256"));

    // P2-5：unit 文件里不再写 --disable-gpu —— 写在 Environment= 会被
    // terminal.env 覆盖，写在 EnvironmentFile 又会反向吞掉用户设置，两边都
    // 无法表达「默认值」。改由这里按图形后端补齐：软件渲染的板子（Pi 3B）
    // 没有可用的 GL/EGL 上下文，Chromium 的 GPU 进程只会启动失败并反复重启，
    // 直接关掉；有 GPU 的板子/开发机不设 QT_QUICK_BACKEND，保持硬件渲染。
    // 无显示后端（offscreen / minimal）同样没有可用的 GLX 上下文：Chromium 的
    // GPU 线程只初始化到半成品，退出清理时在 libGLX_mesa -> libgallium 里解引用
    // 空映射地址（实测 SEGV_MAPERR，5/5 稳定复现）。与软件渲染同理直接关掉 GPU
    // 进程；截图与渲染结果与不关时逐字节一致，不是靠黑屏通过。
    // 注意：这里用环境变量判断而不是 QGuiApplication::platformName()，因为
    // QtWebEngineQuick::initialize() 在 QApplication 构造之前就跑了。
    const QString qpaPlatform = qEnvironmentVariable("QT_QPA_PLATFORM").toLower();
    const bool headlessPlatform = qpaPlatform == QLatin1String("offscreen")
                                  || qpaPlatform == QLatin1String("minimal");
    if (softwareRendering || headlessPlatform)
        appendChromiumFlagIfMissing(&chromiumFlags, QStringLiteral("--disable-gpu"));

    // P3（指纹）：QtWebEngine 默认 UA 形如
    //   Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko)
    //   QtWebEngine/6.5.3 Chrome/... Safari/537.36
    // 站点据此可精确识别「Qt 嵌入式终端」并做差异化处理。这里换成一个常见的
    // 桌面 Chrome on Linux UA（去掉 QtWebEngine 段，平台与 Chrome 版本保持真实）。
    // 不冲突的依据：third_party/Viper-Browser 在嵌入模式（VIPER_TERMINAL_EMBEDDED）
    // 把 BrowserSetting::CustomUserAgent 强制为 false，WebSettings 随即
    // setHttpUserAgent(QString()) 清掉 profile 级覆盖；而 Chromium 的
    // content::GetUserAgent() 在命令行带 --user-agent 时优先返回它。若将来打开
    // 自定义 UA，profile 的 httpUserAgent 会重新压过本参数（后者语义更强）。
    appendChromiumFlagIfMissing(
        &chromiumFlags,
        QStringLiteral("--user-agent=Mozilla/5.0 (X11; Linux x86_64) "
                       "AppleWebKit/537.36 (KHTML, like Gecko) "
                       "Chrome/120.0.0.0 Safari/537.36"));

    if (!chromiumFlags.isEmpty())
        qputenv("QTWEBENGINE_CHROMIUM_FLAGS", joinChromiumFlags(chromiumFlags));

    // P2-4：scenegraph 后端改到 QApplication 之后决定（GL 探测需要
    // QGuiApplication），见下面的 render-probe。unit 不再固定
    // QT_QUICK_BACKEND=software；环境里已显式设置时仍然以它为准。
    QQuickStyle::setStyle("Material");
    SchemeRegistry::registerSchemes();
    QtWebEngineQuick::initialize();
    qInfo().noquote() << "STARTUP_PHASE webengine_init_ms" << gBootClock.elapsed();

    QApplication application(argc, argv);
    // PGO：正常退出时把 .gcda 落盘（非 instrumented 构建里符号为 weak/null）。
    QObject::connect(&application, &QCoreApplication::aboutToQuit, [] {
        if (__gcov_dump) __gcov_dump();
    });
    std::signal(SIGTERM, [](int) { QCoreApplication::quit(); });
    std::signal(SIGINT, [](int) { QCoreApplication::quit(); });

    // P2-4：默认走 GPU。只有环境里没有显式设置 QT_QUICK_BACKEND 时才探测一次
    // GL 上下文；创建失败才回退软件光栅（Pi 3B 缺 GL 驱动时不至于黑屏）。
    // 探测必须晚于 QApplication（QOpenGLContext 需要 QGuiApplication），且只跑
    // 一次：create() 失败立即返回，不重试，避免了无 X11 环境里卡住。
    bool glProbeOk = false;
    if (!headlessPlatform && qEnvironmentVariableIsEmpty("QT_QUICK_BACKEND")) {
        QOpenGLContext probe;
        glProbeOk = probe.create();
        if (glProbeOk) {
            // 只为读 GL_RENDERER/GL_VERSION；offscreen surface 建不出来不影响结论。
            QOffscreenSurface probeSurface;
            probeSurface.setFormat(probe.format());
            probeSurface.create();
            if (probeSurface.isValid() && probe.makeCurrent(&probeSurface)) {
                auto *gl = probe.functions();
                const char *renderer =
                    reinterpret_cast<const char *>(gl->glGetString(GL_RENDERER));
                const char *version =
                    reinterpret_cast<const char *>(gl->glGetString(GL_VERSION));
                qInfo().noquote() << "RENDER_PROBE ok GL_RENDERER"
                                  << (renderer ? renderer : "unknown")
                                  << "GL_VERSION" << (version ? version : "unknown");
                probe.doneCurrent();
            } else {
                qInfo().noquote() << "RENDER_PROBE ok (no offscreen surface, did not query GL strings)";
            }
        } else {
            // 静默回退：只改后端，不弹窗、不退出。
            qputenv("QT_QUICK_BACKEND", QByteArrayLiteral("software"));
            qInfo().noquote() << "RENDER_PROBE failed, falling back to QT_QUICK_BACKEND=software";
        }
    } else if (!headlessPlatform) {
        qInfo().noquote() << "RENDER_PROBE skipped: QT_QUICK_BACKEND already set to"
                          << qEnvironmentVariable("QT_QUICK_BACKEND");
    }

    // scenegraph 后端：探测失败时上面已把 QT_QUICK_BACKEND 置为 software。
    // headless 与显式 software 都保持默认软件后端；其余情况仍钉 OpenGL（与改动
    // 前对显式 opengl / 有 GPU 机器的行为一致）。
    const QString effectiveBackend =
        QString::fromLocal8Bit(qgetenv("QT_QUICK_BACKEND")).trimmed().toLower();
    if (headlessPlatform) {
        qInfo().noquote() << "render: headless platform" << qpaPlatform
                          << ", keeping the default scenegraph backend";
    } else if (effectiveBackend != QLatin1String("software")) {
        QQuickWindow::setGraphicsApi(QSGRendererInterface::OpenGL);
        // 渲染线程与 GUI 线程分开：Pi 3B 上 GUI 线程忙（点击、绑定求值）时动画
        // 不会整帧卡住。只在 OpenGL 后端下有效；想回单线程用 QSG_RENDER_LOOP=basic。
        if (qEnvironmentVariableIsEmpty("QSG_RENDER_LOOP")) {
            qputenv("QSG_RENDER_LOOP", QByteArrayLiteral("threaded"));
            qInfo().noquote() << "render: QSG_RENDER_LOOP=threaded";
        }
    } else {
        qInfo().noquote() << "render: software scenegraph backend "
                             "(setGraphicsApi(OpenGL) skipped)";
    }

    application.setApplicationVersion(QStringLiteral(ORANGE_PI_VERSION));
    initializeTerminalUi();
    qInfo().noquote() << "STARTUP_PHASE ui_types_ms" << gBootClock.elapsed();
    const int googleSansId=QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/GoogleSans.ttf"));
    if(googleSansId>=0) {
        const auto families=QFontDatabase::applicationFontFamilies(googleSansId);
        if(!families.isEmpty()) {
            QFont appFont(families.first());
            appFont.setPointSize(18);
            application.setFont(appFont);
            applyControlFontFamily(appFont);
            qInfo().noquote() << "UI_FONT_FAMILY:" << families.first();
        }
    } else qWarning() << "Google Sans resource unavailable; using system fallback font";
    // 任务栏/dock 图标与启动画面用同一套多尺寸 PNG：SVG 图标依赖 svg 插件，
    // 缺插件时 QIcon 为空，dock 会退到图标主题的占位图。
    QIcon appIcon;
    for (int size : {16, 24, 32, 48, 64, 96, 128, 256, 512}) {
        const QString path = QStringLiteral(":/icons/pi-terminal-icon-%1.png").arg(size);
        if (QFile::exists(path))
            appIcon.addFile(path, QSize(size, size));
    }
    if (appIcon.isNull())
        appIcon = QIcon(QStringLiteral(":/icons/pi-terminal-icon-256.png"));
    application.setWindowIcon(appIcon);
    // 让桌面把窗口关联到 .desktop（Wayland/GNOME 按应用 id 取图标）。
    QGuiApplication::setDesktopFileName(QStringLiteral("orange-pi-terminal"));
    application.setOrganizationName("ModularTerminal");
    application.setApplicationName("OrangePiTerminal");
    // 语言要早于界面与日志生效：这里先按设置读一次；TerminalApplication 里
    // SystemTools 就绪后还会用 uiLanguage() 再同步一次（以它为准）。
    i18n::setEnglish(QSettings().value("uiLanguage", QStringLiteral("zh")).toString() == "en");

    QCommandLineParser options;
    TerminalOptions::configure(options);
    options.process(application);
    // 缺陷修复：--quit-after 只由 TerminalRuntime 注册一次（那里在 QML 引擎
    // 初始化之后、事件循环之前）。这里原来也注册了一个 singleShot，会在
    // TerminalApplication 初始化之前就可能 fire；两个定时器语义重复且时序
    // 不可控，删掉这一处，保留 TerminalRuntime 里带截图逻辑的那一个。

    // 首次管理员初始化在起 UI 之前完成：无用户时可运行，之后永久拒绝。
    const int initResult = AdminInitializer::run(options);
    if (initResult >= 0) return initResult;

    // 启动黑屏期：QML 引擎加载 + SystemTools/WebEngine 初始化要几十秒，
    // 先用纯 C++ splash 占位；QML 窗口可见后自动关闭。
    QSize splashSize(1024, 600);
    if (QScreen *screen = QGuiApplication::primaryScreen())
        splashSize = screen->geometry().size();
    BootSplash splash(splashSize);
    splash.show();
    application.processEvents();

    // QML 窗口一可见就撤掉 splash（轮询，避免依赖 QML 侧信号）。
    // 缺陷修复：关闭 splash 后必须把 watcher 一并停掉；原来即使 splash 已经
    // 关掉，200 ms 一次的 topLevelWindows() 遍历仍跑到进程结束（splash 的
    // QWindow 也已销毁，纯属空转）。
    QTimer splashWatcher;
    QObject::connect(&splashWatcher, &QTimer::timeout, &splash, [&splash, &splashWatcher] {
        for (QWindow *w : QGuiApplication::topLevelWindows()) {
            if (w == splash.windowHandle()) continue;
            if (w->isVisible() && w->isExposed()) {
                splash.note(i18n::t(QStringLiteral("OK: 桌面窗口已呈现，关闭启动日志")));
                splash.close();
                splashWatcher.stop();
                break;
            }
        }
    });
    splashWatcher.start(200);

    // 主窗口由 TerminalRuntime 创建，main 里拿不到指针，所以事件循环转起来后
    // 轮询顶层窗口补挂一次 sceneGraphError。只记日志：Qt 不支持运行中切换
    // scenegraph 后端，热切换只会让状态更糟。
    // shortcut: 窗口在 exec 之前（showFullScreen 内）初始化 scenegraph 失败时
    // 挂不上；要覆盖那种时序得改 TerminalRuntime。
    QTimer sceneGraphWatcher;
    QObject::connect(&sceneGraphWatcher, &QTimer::timeout, &sceneGraphWatcher, [&sceneGraphWatcher] {
        for (QWindow *w : QGuiApplication::topLevelWindows()) {
            if (auto *quickWindow = qobject_cast<QQuickWindow *>(w)) {
                QObject::connect(quickWindow, &QQuickWindow::sceneGraphError, quickWindow,
                                 [](QQuickWindow::SceneGraphError error, const QString &message) {
                                     qWarning().noquote() << "SCENE_GRAPH_ERROR" << int(error)
                                                          << message;
                                 });
                sceneGraphWatcher.stop();
                return;
            }
        }
    });
    sceneGraphWatcher.start(50);

    qInfo().noquote() << "STARTUP_PHASE pre_runtime_ms" << gBootClock.elapsed();
    TerminalRuntime runtime(application, options);
    return runtime.run();
}
