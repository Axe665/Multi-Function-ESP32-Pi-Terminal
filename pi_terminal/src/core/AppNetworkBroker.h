#pragma once

#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QUrl>

#include <functional>

// 第三方应用网络 broker（宿主进程）。
//
// 边界：
// - 只发 HTTP(S)；
// - 目标必须是公网地址（DNS 解析后检查全部地址）；
// - 权限由宿主按 appId 判定，broker 不信任应用自报；
// - 响应缓冲上限 16 MiB，超时 30 s，最大 5 次安全重定向；
// - 每个 appId 独立 QNetworkAccessManager（cookie 不跨应用）。
class AppNetworkBroker : public QObject {
    Q_OBJECT
public:
    using Permission = std::function<bool(const QString &appId)>;
    using Completion = std::function<void(const QJsonObject &response)>;

    explicit AppNetworkBroker(Permission permission, QObject *parent = nullptr);

    // 同步检查权限/协议/公网；失败返回 false 并给出 why。
    bool permits(const QString &appId, const QUrl &url, QString *why = nullptr) const;
    // 仅检查应用级开关；用于 QML allowed 属性。
    bool appAllowed(const QString &appId) const;

    // 模块自有设备（局域网 HTTPS 服务）的地址白名单。
    //
    // 默认策略是「只放行公网」，因为 appId 来自第三方应用，放开私网等于给
    // 它一张内网地图。但「模块自己的数据面就在局域网里」是完全正当的目标：
    // 红外护栏、花盆这类模块的 HTTPS 服务跑在 192.168.x.x 上。这里按
    // (appId, host, port) 精确登记，只有宿主自己（装配模块时）能写入，
    // 模块无法自己扩白名单。
    //
    // 匹配是**精确三元组**，不做通配、不接受主机名（必须是已解析的 IP 字面量），
    // 避免 DNS 把白名单绕成任意内网访问。
    // pinSha256：设备自签证书的 SHA-256(DER)（hex）。必填——空指纹等于不校验，
    // 这里直接拒绝登记，与 HotspotLanTransport 保持同一条规则。
    void allowDeviceHost(const QString &appId, const QString &host, quint16 port,
                         const QString &pinSha256);
    void revokeDeviceHosts(const QString &appId);

    // 异步 HTTP(S) 请求。request:
    // {method, url, headers:{...}, bodyBase64, timeoutMs}
    // response: {ok,status,headers:{...},bodyBase64,error}
    void request(const QString &appId, const QJsonObject &request, Completion done);
    // C 模块的同步封装：内部用局部事件循环等待同一个 broker 请求。
    QJsonObject requestSync(const QString &appId, const QJsonObject &request);

private:
    QNetworkAccessManager *managerFor(const QString &appId, bool directToDevice = false);
    // 目标是否命中该 appId 的设备白名单（精确 host:port）。
    bool isAllowedDevice(const QString &appId, const QUrl &url) const;
    // 命中白名单时返回该设备钉扎的指纹（hex）；否则返回空。
    QString devicePin(const QString &appId, const QUrl &url) const;

    Permission permission_;
    QHash<QString, QNetworkAccessManager *> managers_;
    // 设备白名单命中的请求走直连，不经过本地代理：代理的存在意义是阻止应用
    // 访问私网，而这里的每一条目标都是宿主精确登记过的单台设备；代理的出口
    // 策略（orpi-egress）本来就只针对公网。
    QHash<QString, QNetworkAccessManager *> deviceManagers_;
    // appId -> {"host:port" -> pin_sha256}
    QHash<QString, QHash<QString, QString>> deviceHosts_;
};
