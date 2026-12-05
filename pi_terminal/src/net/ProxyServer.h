#pragma once

#include <QFileSystemWatcher>
#include <QHash>
#include <QHostAddress>
#include <QList>
#include <QObject>
#include <QString>

#include <functional>

class QTcpServer;
class QTcpSocket;

// 本地出站代理（C/S 里的 Server 侧）。
//
// 为什么需要它：主程序里有五条互不相通的网络栈（Qt Network / QML XHR /
// Chromium / GStreamer / 校时 C++ QNAM），没有一个公共的“请求出口”可以在应用层
// 拦住它们。HTTP 代理是这些栈唯一的共同语言，所以把“谁能出网”做成一个有明确
// 边界的服务端点：每条栈按功能指向不同端口，代理按“哪个端口收到连接”判定通道。
//
// 边界：
// - CONNECT 只看得到 host:port，看不到 URL 路径（HTTPS 加密，不做 MITM）；
// - 非 CONNECT 的明文 HTTP 会改写成 origin-form 再转发，代理能看到 path；
// - 不防同一登录用户下的恶意进程（同 UID）；系统级兜底是 nftables。
//
// 策略不在这里判定“该不该”——那是宿主 NetworkGate 的职责。这里只执行：
// 策略文件说该通道允许就放行，不允许就回 403。
class ProxyServer : public QObject {
    Q_OBJECT
public:
    struct Channel {
        QString name;
        quint16 port;
    };
    struct ChannelPolicy {
        bool enabled = false;
    };

    ProxyServer(const QList<Channel> &channels, QString policyPath,
                QObject *parent = nullptr, bool allowLoopbackForTests = false);
    // 析构时清空活动会话登记表。会话对象本身是 client socket 的子对象、
    // 随 QTcpServer（本对象的子对象）一起销毁，见 .cpp 里的说明。
    ~ProxyServer() override;

    // 绑定全部通道端口并开始监听；任何一个绑不上都算启动失败。
    // port=0 时由内核分配（测试用），实际端口用 portFor() 查询。
    bool start();

    // 立即重读策略文件（构造后与文件变化时都会调用）。
    // P1-6：读完还会复查所有在途会话——通道被关掉的连接立即断开，
    // 而不是等它下一次发请求头（隧道可以挂很久，一直判不到）。
    void reloadPolicy();

    // P1-6：活动会话登记。Session 是 .cpp 内的私有类型，头文件无法命名它，
    // 所以登记的是一个「按当前策略复查自己」的回调，语义等价于
    // QList<QPointer<Session>>。只供 .cpp 里的 Session 构造/析构调用。
    // 返回 0 表示登记失败（服务端已在关闭）。
    quint64 registerSessionRecheck(std::function<void()> recheck);
    void unregisterSessionRecheck(quint64 token);

    QStringList listeningPorts() const;
    quint16 portFor(const QString &channel) const;
    bool channelAllowed(const QString &channel) const;
    // resolved 是调用方解析好的地址列表：判定和实际连接必须用同一份结果，
    // 否则两次解析之间可被 DNS rebinding 换成私网地址（审计缺陷 2）。
    // why 非空时写入可读的拒绝原因（如 advice-target-loopback），
    // 供 net-proxy 的 deny 日志区分「通道关」「端口不符」「目标不是局域网」。
    bool targetAllowed(const QString &channel, const QString &host, quint16 port,
                       bool tunneling, const QList<QHostAddress> &resolved,
                       QString *why = nullptr) const;

    // F-08：本地代理的并发会话上限与空闲回收。
    //
    // 依据：浏览器一次页面加载会并发开几十条 CONNECT 隧道（实测同页 40–80 条），
    // 64 覆盖正常使用；超出通常意味着会话泄漏或异常客户端在借通道，按拒绝处理，
    // 避免一个卡住的页面把整机内存/端口吃满。
    static constexpr int kMaxSessions = 64;
    // CONNECT 隧道不做 keep-alive 复用，空闲连接只占内存与端口。视频/音乐在播放
    // 时持续有数据不会命中；暂停、切页留下的死隧道 5 min 回收，浏览器与 QNAM 会在
    // 下次请求时自动重连。
    static constexpr int kIdleTimeoutMs = 5 * 60 * 1000;

private:
    // 当前登记中的活动会话数（Session 构造时登记、析构时注销）。
    int sessionCount() const { return static_cast<int>(sessionRechecks_.size()); }
    // 一条连接的全部状态都在 cpp 里的 Session（收头/判通道/连上游/双向转发）。

    // 通知所有在途会话按当前策略复查自己的通道（P1-6）。
    void recheckSessions();

    QList<Channel> channels_;
    QHash<QString, QTcpServer *> servers_;
    QHash<QString, ChannelPolicy> policy_;
    QString policyPath_;
    QFileSystemWatcher watcher_;
    // 仅测试：允许本机 origin 验证 HTTP 改写/隧道。生产构造保持 false。
    bool allowLoopbackForTests_ = false;
    // token → 「复查该会话的通道是否仍然放行」。reloadPolicy() 与析构时统一触发。
    QHash<quint64, std::function<void()>> sessionRechecks_;
    quint64 nextSessionToken_ = 1;
};
