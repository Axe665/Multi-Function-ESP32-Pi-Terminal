#include "hypervisor/HypervisorTextFilter.h"

#include <QRegularExpression>

namespace hypervisor {

QString redactText(const QString &text)
{
    static const QRegularExpression kPatterns[] = {
        QRegularExpression(QStringLiteral("\\b1[3-9]\\d{9}\\b")),
        QRegularExpression(QStringLiteral("[A-Za-z0-9._%+\\-]+@[A-Za-z0-9.\\-]+\\.[A-Za-z]{2,}")),
        QRegularExpression(QStringLiteral("\\b\\d{17}[\\dXx]\\b")),
        QRegularExpression(QStringLiteral("https?://[^\\s]+")),
        QRegularExpression(QStringLiteral("\\b[A-Z0-9]{10,}\\b")),
    };
    QString out = text;
    for (const QRegularExpression &pattern : kPatterns)
        out.replace(pattern, QStringLiteral("[已脱敏]"));
    // 提示注入加固：去掉除换行/制表外的控制字符，建议文本只允许纯文本。
    static const QRegularExpression kControl(
        QStringLiteral("[\\x00-\\x08\\x0B\\x0C\\x0E-\\x1F\\x7F]"));
    out.remove(kControl);
    return out;
}

}  // namespace hypervisor
