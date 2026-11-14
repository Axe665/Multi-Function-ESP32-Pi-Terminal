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
// 方案 §4.7：advice 通道只允许局域网（私网 / 链路本地 / 回环 / 局域网域名）。
// 与 isPublicAddress 正好互补，用于「端不直连公网」的反向判定。
bool isPrivateAddress(const QHostAddress &address);
bool isPrivateHost(const QString &host);

// 解析一次并把结果固定下来：代理把同一份地址列表同时用于公网判定与实际连接，
// 避免「校验时解析到公网、连接时重新解析到内网」的 DNS rebinding 窗口（审计缺陷 2）。
// IP 字面量直接返回自身；解析失败返回空列表。
QList<QHostAddress> resolveHost(const QString &host);
bool isPublicAddressList(const QList<QHostAddress> &addresses);
bool isPrivateAddressList(const QList<QHostAddress> &addresses);
}  // namespace PublicNetwork
