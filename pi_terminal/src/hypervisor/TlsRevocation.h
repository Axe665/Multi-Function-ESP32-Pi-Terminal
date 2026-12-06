#pragma once

#include <QString>
#include <QStringList>

class QSslCertificate;

namespace security {

// 方案 §11.1「证书吊销 1 min 内断开」/ §0.2「CRL 保留」。
//
// 端侧不解析 ASN.1 CRL：部署侧把 CRL 转成「吊销序列号清单」，每行一个十六进制
// 序列号（# 开头为注释）。默认路径 /etc/orange-pi-terminal/tls/revoked-serials，
// 可用环境变量 ORPI_TLS_REVOCATION_LIST 覆盖（测试/联调用）。
//
// 为什么不是 QSslConfiguration::setRevocationCheckEnabled：Qt 没有把 CRL 加进
// X509 store 的公开 API，自签 CA 场景下那个开关不会生效。序列号比对是端内
// 可自测、又不依赖 OpenSSL 内部结构的最小实现；边侧以后决定 CRL 下发格式时，
// 只需要把文件生成方式换掉，客户端代码不变。
class TlsRevocation {
public:
    static QString listPath();
    // 清单里的序列号（已规范化：大写、去分隔符、去前导 0）。
    static QStringList revokedSerials();
    static bool isRevokedSerial(const QString &serial);
    static bool isRevoked(const QSslCertificate &certificate);
};

}  // namespace security
