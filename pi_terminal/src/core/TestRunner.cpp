#include "core/TestRunner.h"

#include <QCoreApplication>
#include <algorithm>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>

namespace {

QString findTestsDir(const QString &root)
{
    const QString preferred = QDir(root).filePath(QStringLiteral("pi_terminal/tests"));
    if (QFileInfo(preferred).isDir()) return preferred;
    const QString direct = QDir(root).filePath(QStringLiteral("tests"));
    if (QFileInfo(direct).isDir()) return direct;
    return {};
}

// 可选配置文件：部署机想从开发者选项跑测试时，把构建目录/源码根写在这里。
// 缺省时退回「构建期烘焙的目录」（开发机上就是编译这套二进制的那棵树）。
QJsonObject testModeConfig()
{
    const QString path = qEnvironmentVariable("ORANGE_PI_TEST_CONFIG",
        QStringLiteral("/etc/orange-pi-terminal/test-mode.json"));
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

QString findBuildDir(const QString &appDir)
{
    const QJsonObject config = testModeConfig();
    const QStringList candidates = {
        qEnvironmentVariable("ORANGE_PI_TEST_BUILD"),
        qEnvironmentVariable("BUILD_DIR"),
        config.value(QStringLiteral("build_dir")).toString(),
#ifdef ORANGE_PI_TEST_BUILD_DIR
        QString::fromUtf8(ORANGE_PI_TEST_BUILD_DIR),
#endif
        appDir,
        QDir(appDir).filePath(QStringLiteral("..")),
    };
    for (const QString &candidate : candidates) {
        if (candidate.isEmpty()) continue;
        if (QFileInfo(QDir(candidate).filePath(QStringLiteral("CTestTestfile.cmake"))).isFile())
            return QDir(candidate).canonicalPath();
    }
    return {};
}

QString gitRootOf(const QString &dir)
{
    QDir current(dir);
    for (int i = 0; i < 6; ++i) {
        if (QFileInfo(current.filePath(QStringLiteral("pi_terminal/tests"))).isDir())
            return current.canonicalPath();
        if (!current.cdUp()) break;
    }
    return {};
}

int groupOrder(const QString &group)
{
    static const QStringList order = {
        QStringLiteral("Protocol"), QStringLiteral("Security"),
        QStringLiteral("Connection / Worker"), QStringLiteral("Network"),
        QStringLiteral("Media"), QStringLiteral("UI"),
        QStringLiteral("Runtime"), QStringLiteral("Python"), QStringLiteral("Node"),
    };
    const int index = order.indexOf(group);
    return index < 0 ? order.size() : index;
}

QString classify(const QString &name)
{
    if (name.startsWith(QLatin1String("pbr_")) || name == QLatin1String("pibridge_protocol"))
        return QStringLiteral("Protocol");
    static const QRegularExpression security(
        QStringLiteral("trust|auth|user|session_gate|card|permission|recovery|backup|uid|host_identity|sqlcipher|business_data_security"));
    if (security.match(name).hasMatch()) return QStringLiteral("Security");
    static const QRegularExpression worker(QStringLiteral("worker|module_|lane_gate|slot_router"));
    if (worker.match(name).hasMatch()) return QStringLiteral("Connection / Worker");
    if (name.contains(QLatin1String("network"))
        || name.startsWith(QLatin1String("net_policy")))
        return QStringLiteral("Network");
    static const QRegularExpression media(QStringLiteral("music|video|tv_|weather_math"));
    if (media.match(name).hasMatch()) return QStringLiteral("Media");
    static const QRegularExpression ui(
        QStringLiteral("ui_|arkpets|pet_|startup|text_|time_tools|weather_tools|login|pairing|plugin_scale"));
    if (ui.match(name).hasMatch()) return QStringLiteral("UI");
    return QStringLiteral("Runtime");
}

bool heavyCtest(const QString &name)
{
    return name == QLatin1String("ui_responsive_touch") || name == QLatin1String("ui_highdpi_touch");
}

} // namespace

TestRunner::TestRunner(QObject *parent) : QObject(parent) {}

TestRunner::~TestRunner()
{
    if (process_) {
        process_->disconnect(this);
        process_->kill();
        process_->waitForFinished(1000);
    }
}

QVariantList TestRunner::discover()
{
    entries_.clear();
    discoveryError_.clear();

    const QString appDir = QCoreApplication::applicationDirPath();
    QString sourceRoot = qEnvironmentVariable("ORANGE_PI_TEST_ROOT");
    if (sourceRoot.isEmpty() || findTestsDir(sourceRoot).isEmpty()) {
        const QJsonObject config = testModeConfig();
        const QStringList candidates = {
            qEnvironmentVariable("ORANGE_PI_TEST_ROOT"),
            config.value(QStringLiteral("source_root")).toString(),
#ifdef ORANGE_PI_TEST_SOURCE_DIR
            gitRootOf(QString::fromUtf8(ORANGE_PI_TEST_SOURCE_DIR)),
#endif
            QDir(appDir).filePath(QStringLiteral("..")),
            QDir(appDir).filePath(QStringLiteral("../..")),
            QDir::currentPath(),
        };
        sourceRoot.clear();
        for (const QString &candidate : candidates) {
            if (candidate.isEmpty()) continue;
            if (!findTestsDir(candidate).isEmpty()) {
                sourceRoot = QDir(candidate).canonicalPath();
                break;
            }
        }
    }
    const QString testsDir = sourceRoot.isEmpty() ? QString() : findTestsDir(sourceRoot);
    const QString buildDir = findBuildDir(appDir);

    // ---- ctest ----
    const QString ctest = QStandardPaths::findExecutable(QStringLiteral("ctest"));
    if (!testsDir.isEmpty() && !buildDir.isEmpty() && !ctest.isEmpty()) {
        QProcess probe;
        probe.start(ctest, {QStringLiteral("--test-dir"), buildDir, QStringLiteral("-N")});
        if (probe.waitForFinished(5000) && probe.exitCode() == 0) {
            const QString text = QString::fromLocal8Bit(probe.readAllStandardOutput());
            static const QRegularExpression line(
                QStringLiteral("^\\s*Test\\s+#\\d+:\\s+(\\S+)\\s*$"),
                QRegularExpression::MultilineOption);
            auto it = line.globalMatch(text);
            while (it.hasNext()) {
                const QString name = it.next().captured(1);
                if (name.isEmpty()) continue;
                Entry entry;
                entry.id = QStringLiteral("ctest:") + name;
                entry.group = classify(name);
                entry.label = name;
                entry.kind = QStringLiteral("ctest");
                entry.heavy = heavyCtest(name);
                entry.program = ctest;
                entry.args = {QStringLiteral("--test-dir"), buildDir,
                              QStringLiteral("-R"), QStringLiteral("^") + name + QStringLiteral("$"),
                              QStringLiteral("--output-on-failure")};
                entry.workDir = buildDir;
                entry.available = true;
                entries_.insert(entry.id, entry);
            }
        }
    }

    // ---- python / node：按目录扫描，新增脚本自动出现 ----
    // 原来这里是写死的脚本名清单：新加的测试脚本（例如 wifi_failover_test.py）
    // 不手动改代码就不会出现在测试模式里。改成扫目录后，只要脚本落在
    // tests/ 或 tools/tests/ 下，测试模式下一次打开就能看到。
    const QString python = QStandardPaths::findExecutable(QStringLiteral("python3"));
    const QString node = QStandardPaths::findExecutable(QStringLiteral("node"));
    const QString appBinary = QCoreApplication::applicationFilePath();

    // 需要固定参数才能单独跑的驱动脚本：给它们补上与 ctest 一致的默认参数，
    // 这样在面板里点一下就能跑，而不是弹出 argparse 的 usage。
    const auto defaultArgs = [&](const QString &script) -> QStringList {
        if (script == QLatin1String("run_ui_audit.py"))
            return {appBinary, QDir(buildDir).filePath(QStringLiteral("ui-audit-panel"))};
        if (script == QLatin1String("screenshot_regression.py"))
            return {appBinary, QDir(buildDir).filePath(QStringLiteral("screenshot-regression-panel"))};
        if (script == QLatin1String("run_integration.py"))
            return {buildDir};
        return {};
    };
    const auto isHeavyScript = [](const QString &script) {
        static const QStringList heavy = {
            QStringLiteral("run_ui_audit.py"), QStringLiteral("screenshot_regression.py"),
            QStringLiteral("run_integration.py"), QStringLiteral("run_media_browser_tests.py"),
        };
        return heavy.contains(script);
    };

    struct ScriptDir {
        QString path;
        QString kind;
    };
    // 仓库里有两处 tools/tests：pi_terminal/tools/tests（模块安装助手等）与
    // 仓库根 tools/tests（devkit 同步）。两处都扫，避免漏掉其中一处。
    const auto sibling = [&testsDir](const char *relative) {
        return testsDir.isEmpty() ? QString()
                                  : QDir::cleanPath(QDir(testsDir).filePath(QLatin1String(relative)));
    };
    const QList<ScriptDir> scriptDirs = {
        {testsDir, QStringLiteral("python")},
        {sourceRoot.isEmpty() ? QString() : QDir(sourceRoot).filePath(QStringLiteral("tools/tests")),
         QStringLiteral("python")},
        {sibling("../tools/tests"), QStringLiteral("python")},
        {sibling("../../tools/tests"), QStringLiteral("python")},
        {testsDir, QStringLiteral("node")},
    };

    for (const ScriptDir &dir : scriptDirs) {
        if (dir.path.isEmpty()) continue;
        QDir directory(dir.path);
        if (!directory.exists()) continue;
        const QStringList patterns = dir.kind == QLatin1String("python")
            ? QStringList{QStringLiteral("*.py")}
            : QStringList{QStringLiteral("*.cjs"), QStringLiteral("*.mjs")};
        const QFileInfoList files = directory.entryInfoList(patterns, QDir::Files, QDir::Name);
        for (const QFileInfo &file : files) {
            const QString script = file.fileName();
            Entry entry;
            entry.id = (dir.kind == QLatin1String("python") ? QStringLiteral("py:")
                                                            : QStringLiteral("node:")) + script;
            if (entries_.contains(entry.id)) continue;   // tests/ 与 tools/tests/ 同名时先到先得
            entry.group = dir.kind == QLatin1String("python") ? QStringLiteral("Python")
                                                             : QStringLiteral("Node");
            entry.label = script;
            entry.kind = dir.kind;
            entry.heavy = isHeavyScript(script);
            entry.workDir = dir.path;
            entry.program = dir.kind == QLatin1String("python") ? python : node;
            entry.args = defaultArgs(script);
            const bool interpreter = !entry.program.isEmpty();
            entry.available = interpreter;
            entry.reason = entry.available
                ? QString()
                : (dir.kind == QLatin1String("python") ? QStringLiteral("python3 not available")
                                                       : QStringLiteral("node not available"));
            entries_.insert(entry.id, entry);
        }
    }

    if (entries_.isEmpty() && discoveryError_.isEmpty()) {
        discoveryError_ = testsDir.isEmpty()
            ? QStringLiteral("tests directory not found (set ORANGE_PI_TEST_ROOT)")
            : QStringLiteral("no runnable tests found (need ctest build tree or python3/node)");
        emit discoveryErrorChanged();
    }

    QList<Entry> sorted = entries_.values();
    std::sort(sorted.begin(), sorted.end(), [](const Entry &a, const Entry &b) {
        const int ga = groupOrder(a.group), gb = groupOrder(b.group);
        if (ga != gb) return ga < gb;
        return a.label < b.label;
    });

    QVariantList list;
    for (const Entry &entry : sorted) {
        QVariantMap item;
        item.insert(QStringLiteral("id"), entry.id);
        item.insert(QStringLiteral("group"), entry.group);
        item.insert(QStringLiteral("label"), entry.label);
        item.insert(QStringLiteral("kind"), entry.kind);
        item.insert(QStringLiteral("heavy"), entry.heavy);
        item.insert(QStringLiteral("available"), entry.available);
        item.insert(QStringLiteral("reason"), entry.reason);
        // 参数一并返回，便于面板/排障看清"这一项到底会怎么跑"。
        item.insert(QStringLiteral("args"), entry.args);
        list.append(item);
    }
    return list;
}

bool TestRunner::run(const QString &id)
{
    if (process_) return false;
    const auto it = entries_.constFind(id);
    if (it == entries_.constEnd() || !it->available) return false;
    const Entry entry = it.value();

    currentId_ = id;
    timedOut_ = false;
    process_ = new QProcess(this);
    process_->setProgram(entry.program);
    process_->setArguments(entry.args);
    process_->setWorkingDirectory(entry.workDir);
    process_->setProcessChannelMode(QProcess::MergedChannels);

    connect(process_, &QProcess::readyReadStandardOutput, this, [this] {
        if (!process_) return;
        emit output(QString::fromLocal8Bit(process_->readAllStandardOutput()));
    });
    connect(process_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus) {
        finish(code == 0 && !timedOut_,
               timedOut_ ? QStringLiteral("TIMEOUT (600s)")
                         : QStringLiteral("exit %1").arg(code));
    });
    connect(process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (!process_) return;
        finish(false, QStringLiteral("process error %1").arg(int(error)));
    });

    emit runningChanged();
    emit started(id, entry.label);
    process_->start();
    QTimer::singleShot(600000, this, [this] {
        if (!process_) return;
        timedOut_ = true;
        process_->kill();
    });
    return true;
}

void TestRunner::cancel()
{
    if (!process_) return;
    process_->kill();
}

void TestRunner::finish(bool ok, const QString &summary)
{
    if (!process_) return;
    QProcess *process = process_;
    process_ = nullptr;
    process->disconnect(this);
    process->deleteLater();
    currentId_.clear();
    emit runningChanged();
    emit finished(ok, summary);
}
