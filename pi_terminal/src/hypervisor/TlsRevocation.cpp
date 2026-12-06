#include "hypervisor/TlsRevocation.h"

#include <QFile>
#include <QSslCertificate>

namespace security {

namespace {
QString normalizeSerial(const QString &value)
{
    QString out = value.trimmed().toUpper();
    out.remove(QLatin1Char(':'));
    out.remove(QLatin1Char(' '));
    out.remove(QLatin1Char('-'));
    // 不同工具导出的序列号前导 0 数量不一致，比对前统一去掉。
    while (out.startsWith(QLatin1Char('0')) && out.size() > 1) out.remove(0, 1);
    return out;
}
}  // namespace

QString TlsRevocation::listPath()
{
    const QString override = qEnvironmentVariable("ORPI_TLS_REVOCATION_LIST");
    if (!override.isEmpty()) return override;
    return QStringLiteral("/etc/orange-pi-terminal/tls/revoked-serials");
}

QStringList TlsRevocation::revokedSerials()
{
    QStringList out;
    QFile file(listPath());
    if (!file.open(QIODevice::ReadOnly)) return out;
    const QStringList lines = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#'))) continue;
        const QString serial = normalizeSerial(trimmed);
        if (!serial.isEmpty()) out.append(serial);
    }
    return out;
}

bool TlsRevocation::isRevokedSerial(const QString &serial)
{
    const QString normalized = normalizeSerial(serial);
    if (normalized.isEmpty()) return false;
    return revokedSerials().contains(normalized);
}

bool TlsRevocation::isRevoked(const QSslCertificate &certificate)
{
    if (certificate.isNull()) return false;
    return isRevokedSerial(QString::fromLatin1(certificate.serialNumber()));
}

}  // namespace security
