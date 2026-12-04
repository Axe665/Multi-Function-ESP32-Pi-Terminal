#pragma once

#include <QByteArray>
#include <QCryptographicHash>
#include <QSslCertificate>
#include <QString>
#include <QStringList>

// 设备证书钉扎的纯逻辑（从 HttpDeviceClient.cpp 的匿名命名空间原样搬出）。
//
// 搬家的唯一目的：让「指纹约定 / CN 约定 / 不匹配时怎么判」能被纯函数级测试
// 直接覆盖。**比较方式一个字节都不改**：
//   - 指纹 = SHA-256(证书 DER) 的 32 字节，空证书得到空 QByteArray；
//   - pinMatches = 「长度必须是 32」+「逐字节 ==」，改动前是
//     `actual.size() != 32 || actual != job_->pin`，这里是它的取反，
//     短路顺序也保持一致（先长度、后内容）；
//   - 不用 CRYPTO_memcmp / 常量时间比较：那是另一个独立决定，不在本次重构里做。
//
// 实现放在头文件里（全部 inline），是为了让 `http_device_client_test` 这个现有
// target 不改 CMakeLists 就能直接链接——纯逻辑零额外 TU。
namespace DevicePinPolicy {

// 钉扎指纹 = SHA-256(证书 DER)。空/无效证书返回空 QByteArray（长度 0，不可能是
// 合法 pin），沿用改造前 src/net/HttpDeviceClient.cpp 的匿名命名空间实现。
inline QByteArray fingerprintOf(const QSslCertificate &certificate)
{
    return certificate.isNull() ? QByteArray()
                                : QCryptographicHash::hash(certificate.toDer(),
                                                           QCryptographicHash::Sha256);
}

// 证书 CN：优先 subjectInfo(CommonName)，取首项并 trim；没有 CN 时为空串。
inline QString commonNameOf(const QSslCertificate &certificate)
{
    const QStringList names = certificate.subjectInfo(QSslCertificate::CommonName);
    return names.isEmpty() ? QString() : names.first().trimmed();
}

// 对端证书是否命中钉扎指纹。
// 空期望值（长度 0）永远不匹配——调用方仍应先做 PIN_REQUIRED 的长度门禁，
// 这里只负责握手后的比对。
inline bool pinMatches(const QSslCertificate &certificate, const QByteArray &expectedPin)
{
    const QByteArray actual = fingerprintOf(certificate);
    return actual.size() == 32 && actual == expectedPin;
}

// 对端证书 CN 是否等于期望值。
// 注意：空期望值的「不校验」语义属于调用方（改造前是
// `if (!expectedCn_.isEmpty() && commonNameOf(peer) != expectedCn_)`），
// 本函数只回答「相等吗」，所以空期望 + 无 CN 的证书会返回 true，
// 调用方必须自己用 isEmpty() 挡掉。
inline bool commonNameMatches(const QSslCertificate &certificate, const QString &expectedCommonName)
{
    return commonNameOf(certificate) == expectedCommonName;
}

}  // namespace DevicePinPolicy
