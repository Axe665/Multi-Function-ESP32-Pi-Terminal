#pragma once

#include <QHostAddress>
#include <QString>

// 公网目的地判定：代理和模块网络 API 共用同一套边界。
// 拒绝 loopback、RFC1918、CGNAT、link-local、unique-local、multicast、
// broadcast、保留地址；域名必须解析成功且所有地址都是公网。
namespace PublicNetwork {
bool isPublicAddress(const QHostAddress &address);
bool isPublicHost(const QString &host);
// 方案 §4.7：advice 通道只允许局域网（私网 / 链路本地 / 回环 / 局域网域名）。
// 与 isPublicAddress 正好互补，用于「端不直连公网」的反向判定。
bool isPrivateAddress(const QHostAddress &address);
bool isPrivateHost(const QString &host);
}  // namespace PublicNetwork
