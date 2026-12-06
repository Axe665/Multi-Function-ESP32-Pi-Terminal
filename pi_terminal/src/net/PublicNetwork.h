#pragma once

#include <QHostAddress>
#include <QList>
#include <QString>

// 公网目的地判定：代理和模块网络 API 共用同一套边界。
// 拒绝 loopback、RFC1918、CGNAT、link-local、unique-local、multicast、
// broadcast、保留地址；域名必须解析成功且所有地址都是公网。
// IPv4-mapped IPv6（::ffff:0:0/96）按内嵌的 IPv4 判定；NAT64/6to4/Teredo 等
// 把 IPv4 藏在 IPv6 里的形式一律拒绝（方案 §4.7：非 advice 通道只允许公网）。
namespace PublicNetwork {
bool isPublicAddress(const QHostAddress &address);
bool isPublicHost(const QString &host);
// 「非公网」判定（私网 / 链路本地 / 回环 / 局域网域名），用于「端不直连公网」的
// 反向检查。注意：它包含回环——回环只说明「不是公网」，不能说明「是边/云」，
// advice 的准入必须用下面的 isLanAddress。
bool isPrivateAddress(const QHostAddress &address);
bool isPrivateHost(const QString &host);

// 方案 §4.7「代理策略：只允许局域网 HTTPS（边/云）」的精确边界。
// 只认 RFC1918（10/8、172.16/12、192.168/16）与 CGNAT（100.64/10），
// 因为 4G/5G 与双栈网络里的边/云通常就落在 CGNAT 或 IPv4-mapped 地址上。
// 刻意排除回环（127/8、::1、::ffff:127.x）与 localhost：端内本机 HTTPS 服务
// 不是边/云，若放行，34007 会变成访问本机任意 HTTPS 服务的跳板（审计缺陷 1）。
// 也不含链路本地/ULA：本期 advice 只面向「有地址的局域网边/云」，见 §4.7。
bool isLanAddress(const QHostAddress &address);
bool isLanAddressList(const QList<QHostAddress> &addresses);

// localhost 或解析结果里任一地址是回环。供策略层显式拒绝本机目标与写明确日志。
bool isLoopbackHost(const QString &host);

// 解析一次并把结果固定下来：代理把同一份地址列表同时用于公网判定与实际连接，
// 避免「校验时解析到公网、连接时重新解析到内网」的 DNS rebinding 窗口（审计缺陷 2）。
// IP 字面量直接返回自身；解析失败返回空列表。
QList<QHostAddress> resolveHost(const QString &host);
bool isPublicAddressList(const QList<QHostAddress> &addresses);
bool isPrivateAddressList(const QList<QHostAddress> &addresses);
}  // namespace PublicNetwork
