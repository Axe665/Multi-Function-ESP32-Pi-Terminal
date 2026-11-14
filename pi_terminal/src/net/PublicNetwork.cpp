#include "net/PublicNetwork.h"

#include <QHostInfo>

#include <cstring>

namespace {

// 方案 §4.7：非 advice 通道只允许公网目的地。
// 网段判定抽成「只认 IPv4」，因为 IPv4-mapped IPv6（::ffff:0:0/96）必须复用同一套
// 边界：Qt 6.5.3 里 QHostAddress("::ffff:192.168.1.1") 的 protocol() 仍是 IPv6，
// isLoopback/isSiteLocal/isUniqueLocalUnicast 全为 false，直接放行就是绕过。
bool isPublicIPv4(quint32 ip)
{
    return !((ip >> 24) == 0 || (ip >> 24) == 10 || (ip >> 24) == 127
             || (ip & 0xffc00000U) == 0x64400000U
             || (ip & 0xffff0000U) == 0xa9fe0000U
             || (ip & 0xfff00000U) == 0xac100000U
             || (ip & 0xffffff00U) == 0xc0000000U
             || (ip & 0xffffff00U) == 0xc0000200U
             || (ip & 0xffff0000U) == 0xc0a80000U
             || (ip & 0xfffe0000U) == 0xc6120000U
             || (ip & 0xffffff00U) == 0xc6336400U
             || (ip & 0xffffff00U) == 0xcb007100U
             || (ip & 0xf0000000U) == 0xe0000000U
             || (ip & 0xf0000000U) == 0xf0000000U);
}

bool isPrivateIPv4(quint32 ip)
{
    return (ip >> 24) == 10 || (ip >> 24) == 127
        || (ip & 0xfff00000U) == 0xac100000U      // 172.16/12
        || (ip & 0xffff0000U) == 0xc0a80000U      // 192.168/16
        || (ip & 0xffff0000U) == 0xa9fe0000U;     // link-local 169.254/16
}

bool isIPv4Mapped(const Q_IPV6ADDR &v6)
{
    static const quint8 prefix[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };
    return std::memcmp(v6.c, prefix, sizeof(prefix)) == 0;
}

quint32 mappedIPv4(const Q_IPV6ADDR &v6)
{
    return (quint32(v6[12]) << 24) | (quint32(v6[13]) << 16)
        | (quint32(v6[14]) << 8) | quint32(v6[15]);
}

// 把 IPv4 藏在 IPv6 里的形式：64:ff9b::/96 与 64:ff9b:1::/48（NAT64）、
// 2002::/16（6to4）、2001::/32（Teredo）、::/96（已废弃的 IPv4-compatible）。
// 这些地址的实际目的地由内嵌的 IPv4 决定，代理不做合成地址展开，也无法证明
// 展开后是公网，所以按 §4.7 一律拒绝，而不是当成普通 IPv6 放行。
bool hasEmbeddedIPv4(const Q_IPV6ADDR &v6)
{
    bool first12Zero = true;
    for (int i = 0; i < 12; ++i) {
        if (v6[i] != 0) {
            first12Zero = false;
            break;
        }
    }
    if (first12Zero) return true;  // ::/96；:: 与 ::1 已被 isNull/isLoopback 拦掉

    // 64:ff9b::/96
    if (v6[0] == 0x00 && v6[1] == 0x64 && v6[2] == 0xff && v6[3] == 0x9b) {
        bool restZero = true;
        for (int i = 4; i < 12; ++i) {
            if (v6[i] != 0) {
                restZero = false;
                break;
            }
        }
        if (restZero) return true;
    }
    // 64:ff9b:1::/48（NAT64 本地用途前缀）
    if (v6[0] == 0x00 && v6[1] == 0x64 && v6[2] == 0xff && v6[3] == 0x9b
        && v6[4] == 0x00 && v6[5] == 0x01)
        return true;
    // 2002::/16（6to4）
    if (v6[0] == 0x20 && v6[1] == 0x02) return true;
    // 2001::/32（Teredo）
    if (v6[0] == 0x20 && v6[1] == 0x01 && v6[2] == 0x00 && v6[3] == 0x00) return true;
    return false;
}

// 明确保留、不可路由的 IPv6 段：2001:db8::/32（文档）、100::/64（discard-only）、
// fec0::/10（已废弃的 site-local）。与 IPv4 的保留段判定对齐。
bool isReservedIPv6(const Q_IPV6ADDR &v6)
{
    if (v6[0] == 0x20 && v6[1] == 0x01 && v6[2] == 0x0d && v6[3] == 0xb8) return true;
    if (v6[0] == 0x01 && v6[1] == 0x00) {
        for (int i = 2; i < 8; ++i)
            if (v6[i] != 0) return false;
        return true;
    }
    if (v6[0] == 0xfe && (v6[1] & 0xc0) == 0xc0) return true;
    return false;
}

}  // namespace

namespace PublicNetwork {

bool isPublicAddress(const QHostAddress &address)
{
    if (address.isNull() || address.isLoopback() || address.isLinkLocal()
        || address.isSiteLocal() || address.isUniqueLocalUnicast()
        || address.isMulticast() || address.isBroadcast())
        return false;
    if (address.protocol() == QAbstractSocket::IPv4Protocol)
        return isPublicIPv4(address.toIPv4Address());
    if (address.protocol() == QAbstractSocket::IPv6Protocol) {
        const Q_IPV6ADDR v6 = address.toIPv6Address();
        if (isIPv4Mapped(v6)) return isPublicIPv4(mappedIPv4(v6));
        if (hasEmbeddedIPv4(v6) || isReservedIPv6(v6)) return false;
    }
    return true;
}

bool isPrivateAddress(const QHostAddress &address)
{
    if (address.isNull()) return false;
    // 不用 isSiteLocal：Qt6 对 IPv4 私有网段的行为与 Qt5 不同，直接按前缀判断更稳。
    if (address.protocol() == QAbstractSocket::IPv4Protocol)
        return isPrivateIPv4(address.toIPv4Address());
    // IPv4-mapped 同样复用 IPv4 判定，否则 advice 通道会把 ::ffff:192.168.1.1
    // 当成「不是私网」而拒绝，端→局域网边反而连不上。
    if (address.protocol() == QAbstractSocket::IPv6Protocol) {
        const Q_IPV6ADDR v6 = address.toIPv6Address();
        if (isIPv4Mapped(v6)) return isPrivateIPv4(mappedIPv4(v6));
    }
    return address.isLoopback() || address.isLinkLocal() || address.isUniqueLocalUnicast();
}

bool isPrivateHost(const QString &host)
{
    const QString normalized = host.trimmed().toLower();
    if (normalized.isEmpty()) return false;
    if (normalized == QLatin1String("localhost")) return true;
    return isPrivateAddressList(resolveHost(normalized));
}

bool isPublicHost(const QString &host)
{
    const QString normalized = host.trimmed().toLower();
    if (normalized.isEmpty() || normalized == QLatin1String("localhost"))
        return false;
    return isPublicAddressList(resolveHost(normalized));
}

QList<QHostAddress> resolveHost(const QString &host)
{
    const QString normalized = host.trimmed();
    if (normalized.isEmpty()) return {};
    QHostAddress literal;
    if (literal.setAddress(normalized)) return { literal };
    const QHostInfo info = QHostInfo::fromName(normalized);
    if (info.error() != QHostInfo::NoError) return {};
    return info.addresses();
}

bool isPublicAddressList(const QList<QHostAddress> &addresses)
{
    if (addresses.isEmpty()) return false;
    for (const QHostAddress &address : addresses)
        if (!isPublicAddress(address)) return false;
    return true;
}

bool isPrivateAddressList(const QList<QHostAddress> &addresses)
{
    if (addresses.isEmpty()) return false;
    for (const QHostAddress &address : addresses)
        if (!isPrivateAddress(address)) return false;
    return true;
}

}  // namespace PublicNetwork
