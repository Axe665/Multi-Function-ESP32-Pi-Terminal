#include "hypervisor/HypervisorTextFilter.h"

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>

namespace hypervisor {

namespace {
// 词典按 path+mtime 缓存；部署替换词典后无需重启 daemon。
QStringList redactDictionary()
{
    static QHash<QString, QPair<qint64, QStringList>> cache;
    QString path = qEnvironmentVariable("ORPI_REDACT_DICT").trimmed();
    if (path.isEmpty())
        path = QStringLiteral("/usr/share/orange-pi-terminal/redact-dict.txt");
    const QFileInfo info(path);
    if (!info.isFile()) return {};
    const qint64 mtime = info.lastModified().toMSecsSinceEpoch();
    const auto cached = cache.constFind(path);
    if (cached != cache.constEnd() && cached->first == mtime) return cached->second;
    QStringList words;
    QFile file(path);
    if (file.open(QIODevice::ReadOnly)) {
        const QList<QByteArray> lines = file.readAll().split('\n');
        for (const QByteArray &line : lines) {
            const QString word = QString::fromUtf8(line).trimmed();
            if (word.isEmpty() || word.startsWith(QLatin1Char('#'))) continue;
            if (word.size() > 64) continue;
            words.append(word);
        }
    }
    cache.insert(path, qMakePair(mtime, words));
    return words;
}
}  // namespace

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
    // 词典二次过滤（姓名、地名等）；空词典时行为不变。
    for (const QString &word : redactDictionary()) {
        if (out.contains(word)) out.replace(word, QStringLiteral("[已脱敏]"));
    }
    return out;
}

}  // namespace hypervisor
