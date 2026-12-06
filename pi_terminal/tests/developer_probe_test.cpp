// 开发者探针（src/core/DeveloperProbe.*）的返回值语义回归。
//
// 覆盖 runtimeJson() / moduleCache() / exportText() 三个不依赖 GUI 的方法。
// copyText() **不测**：它走 QGuiApplication::clipboard()，本文件是
// QTEST_GUILESS_MAIN（只有 QCoreApplication），没有 platform integration，
// 调用它属于「在无剪贴板环境里赌实现不炸」，不是可重复的断言。
//
// 文件落点隔离：exportText() 用 QStandardPaths::DocumentsLocation。
// 这里把 HOME/XDG 指到 QTemporaryDir 并写 user-dirs.dirs，让 DocumentsLocation
// 落在临时目录；initTestCase 里验证落点，不在临时目录就整体 QSKIP——
// 绝不让测试往真实家目录写快照。
#include "core/DeveloperProbe.h"

#include <QtTest>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

class DeveloperProbeTest final : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir *root_ = nullptr;
    QString documents_;

    static QByteArray envPath(const QString &path)
    {
        return QFile::encodeName(path);
    }

private slots:
    void initTestCase()
    {
        root_ = new QTemporaryDir;
        QVERIFY2(root_ != nullptr && root_->isValid(), "无法创建隔离目录");

        qputenv("HOME", envPath(root_->path()));
        qputenv("XDG_CONFIG_HOME", envPath(root_->path() + QStringLiteral("/config")));
        qputenv("XDG_DATA_HOME", envPath(root_->path() + QStringLiteral("/data")));
        qputenv("XDG_CACHE_HOME", envPath(root_->path() + QStringLiteral("/cache")));

        const QString configDir = root_->path() + QStringLiteral("/config");
        QVERIFY(QDir().mkpath(configDir));
        QFile userDirs(QDir(configDir).filePath(QStringLiteral("user-dirs.dirs")));
        QVERIFY2(userDirs.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text),
                 qPrintable(userDirs.errorString()));
        const QString documentsDir = root_->path() + QStringLiteral("/Documents");
        userDirs.write(QStringLiteral("XDG_DOCUMENTS_DIR=\"%1\"\n").arg(documentsDir).toUtf8());
        userDirs.close();

        // 不启用 QStandardPaths::setTestModeEnabled：它把路径固定到 ~/.qttest，
        // 反而不跟 HOME/XDG 走，隔离性更差。
        documents_ = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        qInfo().noquote() << "developer probe: DocumentsLocation =" << documents_;
        if (!documents_.startsWith(root_->path())) {
            QSKIP(qPrintable(QStringLiteral("DocumentsLocation 未落在临时目录（%1），"
                                            "跳过后面的 exportText 以免写真实家目录")
                                 .arg(documents_)));
        }
    }

    void cleanupTestCase()
    {
        delete root_;
        root_ = nullptr;
    }

    void cleanup()
    {
        // initTestCase 里 QSKIP 时 documents_ 可能为空/在真实家目录，绝不能去删它。
        if (root_ == nullptr || documents_.isEmpty() || !documents_.startsWith(root_->path()))
            return;
        // 同一个时间戳文件名会被后续用例覆盖，先清干净。
        QDir dir(documents_);
        const QStringList stale =
            dir.entryList({QStringLiteral("developer-snapshot-*.txt")}, QDir::Files);
        for (const QString &name : stale)
            QFile::remove(dir.filePath(name));
    }

    // runtimeJson()：合法 JSON，字段来自 QCoreApplication / QSysInfo，pid 与进程一致。
    void runtimeJsonDescribesHostAndBuild()
    {
        QCoreApplication::setApplicationName(QStringLiteral("developer-probe-test"));
        QCoreApplication::setApplicationVersion(QStringLiteral("9.9.9-test"));
        QCoreApplication::setOrganizationName(QStringLiteral("orpi-tests"));

        DeveloperProbe probe;
        const QByteArray raw = probe.runtimeJson().toUtf8();
        QJsonParseError error{};
        const QJsonDocument document = QJsonDocument::fromJson(raw, &error);
        QVERIFY2(error.error == QJsonParseError::NoError,
                 qPrintable(QStringLiteral("runtimeJson 不是合法 JSON：%1").arg(error.errorString())));
        QVERIFY2(document.isObject(), "runtimeJson 顶层不是对象");
        const QJsonObject json = document.object();

        QCOMPARE(json.value(QStringLiteral("appName")).toString(),
                 QStringLiteral("developer-probe-test"));
        QCOMPARE(json.value(QStringLiteral("appVersion")).toString(),
                 QStringLiteral("9.9.9-test"));
        QCOMPARE(json.value(QStringLiteral("organization")).toString(),
                 QStringLiteral("orpi-tests"));
        QCOMPARE(json.value(QStringLiteral("pid")).toString(),
                 QString::number(QCoreApplication::applicationPid()));
        // 编译期与运行期 Qt 版本：两者都存在，且编译期版本必须等于测试二进制
        // 实际使用的 QT_VERSION_STR（不一致说明构建用了另一套头文件）。
        QCOMPARE(json.value(QStringLiteral("qtCompiled")).toString(),
                 QString::fromLatin1(QT_VERSION_STR));
        QVERIFY2(!json.value(QStringLiteral("qtRuntime")).toString().isEmpty(),
                 "qtRuntime 为空");
        QVERIFY2(!json.value(QStringLiteral("kernelType")).toString().isEmpty(),
                 "kernelType 为空");
        QVERIFY2(!json.value(QStringLiteral("cpuArchitecture")).toString().isEmpty(),
                 "cpuArchitecture 为空");
        for (const QString &key : {QStringLiteral("platform"), QStringLiteral("locale"),
                                   QStringLiteral("prettyProductName")}) {
            QVERIFY2(json.contains(key),
                     qPrintable(QStringLiteral("runtimeJson 缺少字段 %1").arg(key)));
        }
    }

    // moduleCache()：不存在的根返回空；目录/文件条目带 name/kind/size/modified/path。
    void moduleCacheListsDirectoriesAndFiles()
    {
        DeveloperProbe probe;
        QVERIFY2(probe.moduleCache(QStringLiteral("/nonexistent/orpi-module-cache")).isEmpty(),
                 "不存在的目录应返回空列表");

        QTemporaryDir cache;
        QVERIFY(cache.isValid());
        QVERIFY(QDir(cache.path()).mkpath(QStringLiteral("content-addressed")));
        QFile blob(QDir(cache.path()).filePath(QStringLiteral("entry.bin")));
        QVERIFY(blob.open(QIODevice::WriteOnly));
        blob.write("abc");
        blob.close();

        const QVariantList entries = probe.moduleCache(cache.path());
        QCOMPARE(entries.size(), 2);

        bool sawDirectory = false;
        bool sawFile = false;
        for (const QVariant &value : entries) {
            const QVariantMap item = value.toMap();
            const QString name = item.value(QStringLiteral("name")).toString();
            if (name == QLatin1String("content-addressed")) {
                sawDirectory = true;
                QCOMPARE(item.value(QStringLiteral("kind")).toString(), QStringLiteral("dir"));
                QVERIFY2(item.value(QStringLiteral("path")).toString().endsWith(name),
                         qPrintable(item.value(QStringLiteral("path")).toString()));
            } else if (name == QLatin1String("entry.bin")) {
                sawFile = true;
                QCOMPARE(item.value(QStringLiteral("kind")).toString(), QStringLiteral("file"));
                QCOMPARE(item.value(QStringLiteral("size")).toLongLong(), qint64(3));
                QCOMPARE(item.value(QStringLiteral("path")).toString(),
                         QFileInfo(QDir(cache.path()).filePath(name)).absoluteFilePath());
            }
            QVERIFY2(!item.value(QStringLiteral("modified")).toString().isEmpty(),
                     qPrintable(QStringLiteral("条目 %1 缺少 modified").arg(name)));
        }
        QVERIFY2(sawDirectory, "目录条目缺失");
        QVERIFY2(sawFile, "文件条目缺失");
    }

    // exportText() 成功：返回 DocumentsLocation 下的绝对路径，内容按 UTF-8 原样落盘。
    void exportTextWritesSnapshotAndReturnsPath()
    {
        DeveloperProbe probe;
        const QString content = QStringLiteral("开发者快照\nline 2\n");
        const QString path = probe.exportText(content);

        QVERIFY2(!path.startsWith(QStringLiteral("ERROR: ")),
                 qPrintable(QStringLiteral("exportText 失败：%1").arg(path)));
        QVERIFY2(QFileInfo(path).isAbsolute(),
                 qPrintable(QStringLiteral("导出路径不是绝对路径：%1").arg(path)));
        QVERIFY2(path.startsWith(documents_),
                 qPrintable(QStringLiteral("导出路径不在 DocumentsLocation 下：%1").arg(path)));
        QVERIFY2(QFile::exists(path), qPrintable(QStringLiteral("导出文件不存在：%1").arg(path)));

        static const QRegularExpression kName(
            QStringLiteral("developer-snapshot-\\d{8}-\\d{6}\\.txt$"));
        QVERIFY2(kName.match(path).hasMatch(),
                 qPrintable(QStringLiteral("导出文件名格式不符：%1").arg(path)));

        QFile file(path);
        QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(file.errorString()));
        QCOMPARE(file.readAll(), content.toUtf8());
    }

    // 空文本：仍然成功，产出 0 字节文件（不是错误，也不是空路径）。
    void exportTextHandlesEmptyContent()
    {
        DeveloperProbe probe;
        const QString path = probe.exportText(QString());
        QVERIFY2(!path.startsWith(QStringLiteral("ERROR: ")), qPrintable(path));
        QVERIFY(QFile::exists(path));
        QCOMPARE(QFileInfo(path).size(), qint64(0));
    }

    // 超长文本：不能截断（导出用于把现场完整带回分析）。
    void exportTextHandlesLargeContent()
    {
        DeveloperProbe probe;
        const QString content(1024 * 1024, QLatin1Char('x'));
        const QString path = probe.exportText(content);
        QVERIFY2(!path.startsWith(QStringLiteral("ERROR: ")), qPrintable(path));

        QFile file(path);
        QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(file.errorString()));
        const QByteArray written = file.readAll();
        QCOMPARE(written.size(), content.toUtf8().size());
        QCOMPARE(written, content.toUtf8());
    }

    // 失败路径：DocumentsLocation 不可写时返回 "ERROR: <原因>"，不是空串/抛异常。
    // root 会忽略目录写权限，此时无法构造失败，跳过而不是假绿。
    void exportTextReportsErrorWhenDirectoryIsNotWritable()
    {
#ifdef Q_OS_UNIX
        if (::geteuid() == 0)
            QSKIP("以 root 运行时目录写权限不生效，无法构造失败路径");
#endif
        DeveloperProbe probe;
        QVERIFY(QDir().mkpath(documents_));
        const QFileDevice::Permissions original = QFile::permissions(documents_);
        QVERIFY2(QFile::setPermissions(documents_, QFileDevice::ReadOwner | QFileDevice::ExeOwner),
                 "无法把 Documents 目录改成只读");

        const QString result = probe.exportText(QStringLiteral("x"));
        QFile::setPermissions(documents_, original);

        QVERIFY2(result.startsWith(QStringLiteral("ERROR: ")),
                 qPrintable(QStringLiteral("不可写目录应返回 ERROR:，实际：%1").arg(result)));
        QVERIFY2(QDir(documents_)
                     .entryList({QStringLiteral("developer-snapshot-*.txt")}, QDir::Files)
                     .isEmpty(),
                 "只读目录不应产生快照文件");
    }
};

QTEST_GUILESS_MAIN(DeveloperProbeTest)
#include "developer_probe_test.moc"
