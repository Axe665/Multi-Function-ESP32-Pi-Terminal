#include "hypervisor/HypervisorTextFilter.h"

#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>

namespace hypervisor {

namespace {
// 词典按 path 缓存，并用 mtime 失效；部署替换词典后无需重启 daemon。
// loaded 记录"上次读到的词典是否真的可用"—— 缺文件/读不了/读出来没有有效词条
// 都算不可用，由 dictionaryLoaded() 对外暴露，避免"过滤静默失效"。
struct DictionaryCache {
    QString path;
    qint64 mtime = 0;
    QStringList words;
    bool loaded = false;
};

DictionaryCache &dictionaryCache()
{
    static DictionaryCache cache;
    return cache;
}

// 同一路径只告警一次：redactText 会被每条建议调用，逐条 qWarning 会刷爆日志。
QSet<QString> &dictionaryWarnedPaths()
{
    static QSet<QString> paths;
    return paths;
}

void warnOnce(const QString &path, const char *message)
{
    if (dictionaryWarnedPaths().contains(path)) return;
    dictionaryWarnedPaths().insert(path);
    qWarning("redact dictionary %s: %s", qPrintable(path), message);
}

QStringList loadDictionary()
{
    QString path = qEnvironmentVariable("ORPI_REDACT_DICT").trimmed();
    if (path.isEmpty())
        path = QStringLiteral("/opt/orange-pi-terminal/share/orange-pi-terminal/redact-dict.txt");
    DictionaryCache &cache = dictionaryCache();
    const QFileInfo info(path);
    if (!info.isFile()) {
        cache = DictionaryCache{path, 0, {}, false};
        // 方案 §8.2：词典是"正则之外"的第二道过滤（姓名/地名无法穷举）。
        // 缺词典不等于可以静默放行，至少要让运维在日志里看见。
        warnOnce(path, "not found; name/place filtering unavailable (regex only, set ORPI_REDACT_DICT to override)");
        return {};
    }
    const qint64 mtime = info.lastModified().toMSecsSinceEpoch();
    if (cache.path == path && cache.mtime == mtime) return cache.words;
    QStringList words;
    bool readable = false;
    {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly)) {
            readable = true;
            const QList<QByteArray> lines = file.readAll().split('\n');
            for (const QByteArray &line : lines) {
                const QString word = QString::fromUtf8(line).trimmed();
                if (word.isEmpty() || word.startsWith(QLatin1Char('#'))) continue;
                if (word.size() > 64) continue;
                words.append(word);
            }
        }
    }
    if (!readable) {
        cache = DictionaryCache{path, mtime, {}, false};
        warnOnce(path, "unreadable; name/place filtering unavailable (regex only)");
        return {};
    }
    if (words.isEmpty()) {
        // 空词典是配置错误而不是"没有敏感词"：允许继续跑，但必须留痕。
        warnOnce(path, "no usable entries; name/place filtering is a no-op");
    }
    cache = DictionaryCache{path, mtime, words, !words.isEmpty()};
    return words;
}
}  // namespace

bool dictionaryLoaded()
{
    // 读一次缓存（首次会真的去读盘），返回"词典是否可用"。
    loadDictionary();
    return dictionaryCache().loaded;
}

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
    // 词典二次过滤（姓名、地名等）；词典不可用时行为不变（只靠正则）。
    for (const QString &word : loadDictionary()) {
        if (out.contains(word)) out.replace(word, QStringLiteral("[已脱敏]"));
    }
    return out;
}

}  // namespace hypervisor
