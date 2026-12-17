// mtcli 模块数据入口的访问门控 fail-closed 回归（§4）。
//
// 真实启动构建出的 mtcli：用临时配置根创建管理员，登录后执行
// `module readings` / `module inject`。mtcli 没有已批准的 deviceUid +
// module_instance 上下文，ModuleDataApi 必须拒绝读写并给出稳定错误码，
// CLI 要把拒绝明确报成鉴权失败，而不是静默打印 0 行或写入数据。
#include "security/UserService.h"

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QtTest>

namespace {

QString writePinFile(const QTemporaryDir &dir)
{
    const QString path = dir.filePath(QStringLiteral("pin.txt"));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) return {};
    file.write("246810\n");
    file.close();
    return path;
}

}  // namespace

class MtcliBindingGateTest : public QObject {
    Q_OBJECT

private:
    struct RunResult {
        int exitCode = -1;
        QByteArray out;
        QByteArray err;
    };

    RunResult runMtcli(const QString &dataRoot, const QStringList &args,
                       const QStringList &extraEnv = {})
    {
        QProcess process;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.remove(QStringLiteral("ORANGE_PI_USER_DB_ROOT"));
        env.insert(QStringLiteral("MTCLI_MODULES_DIR"), QStringLiteral(MTCLI_MODULES_DIR));
        env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        env.insert(QStringLiteral("LANG"), QStringLiteral("zh_CN.UTF-8"));
        // --data-root 只管注册表/用户库；QStandardPaths 下的会话提示、QSettings 等
        // 也要落在临时目录，避免测试登录写进真实用户配置。
        const QString xdgRoot = dataRoot + QStringLiteral("/xdg");
        for (const char *kind : {"config", "data", "cache"}) {
            const QString path = xdgRoot + QLatin1Char('/') + QLatin1String(kind);
            QDir().mkpath(path);
            env.insert(QStringLiteral("XDG_%1_HOME").arg(QString::fromLatin1(kind).toUpper()), path);
        }
        const QString runtimeDir = xdgRoot + QStringLiteral("/runtime");
        QDir().mkpath(runtimeDir);
        env.insert(QStringLiteral("XDG_RUNTIME_DIR"), runtimeDir);
        for (const QString &entry : extraEnv) {
            const int eq = entry.indexOf(QLatin1Char('='));
            if (eq > 0)
                env.insert(entry.left(eq), entry.mid(eq + 1));
        }
        process.setProcessEnvironment(env);
        process.start(QStringLiteral(MTCLI_BIN),
                      QStringList{QStringLiteral("--data-root"), dataRoot,
                                  QStringLiteral("--json")} + args);
        if (!process.waitForStarted(5000)) return {};
        if (!process.waitForFinished(30000)) {
            process.kill();
            process.waitForFinished(2000);
            return {process.exitCode(), process.readAllStandardOutput(),
                    process.readAllStandardError()};
        }
        return {process.exitCode(), process.readAllStandardOutput(),
                process.readAllStandardError()};
    }

private slots:
    void moduleDataWithoutApprovedContextFailsClosed()
    {
        const QString binary = QStringLiteral(MTCLI_BIN);
        QVERIFY2(QFile::exists(binary), qPrintable(binary));
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // mtcli --data-root <root> 对应 <root>/ModularTerminal/OrangePiTerminal。
        const QString configRoot = dir.filePath(QStringLiteral("cfg"));
        const QString configDir = configRoot + QStringLiteral("/ModularTerminal/OrangePiTerminal");
        QVERIFY(QDir().mkpath(configDir));
        security::UserService users(configDir + QStringLiteral("/users.json"));
        const QString userId =
            users.createInitialAdmin(QStringLiteral("Tester"), QStringLiteral("246810"));
        QVERIFY2(!userId.isEmpty(), "无法创建测试管理员（PIN 至少 6 位）");
        const QString pinFile = writePinFile(dir);
        QVERIFY(!pinFile.isEmpty());

        // 只给 mtcli 一个模块目录：仓库里 module_id=80 的示例/演示/真模块
        // manifest 不止一个，避免 findManifest 选中记录名不同的示例清单。
        const QString modulesDir = dir.filePath(QStringLiteral("modules"));
        QVERIFY(QDir().mkpath(modulesDir + QStringLiteral("/smart-planter")));
        const QString manifestSource =
            QString::fromUtf8(MTCLI_MODULES_DIR)
            + QStringLiteral("/smart-planter/manifest.json");
        QVERIFY2(QFile::copy(manifestSource,
                             modulesDir + QStringLiteral("/smart-planter/manifest.json")),
                 qPrintable(manifestSource));
        QStringList moduleEnv;
        moduleEnv << QStringLiteral("MTCLI_MODULES_DIR=") + modulesDir;
        QStringList injectEnv = moduleEnv;
        injectEnv << QStringLiteral("ORANGE_PI_ALLOW_SAMPLE_INJECT=1");

        // 读：必须明确拒绝并返回鉴权失败退出码 5。
        const RunResult readings =
            runMtcli(configRoot, {QStringLiteral("module"), QStringLiteral("readings"),
                                  QStringLiteral("80"), QStringLiteral("--record"),
                                  QStringLiteral("sample.environment"), QStringLiteral("--pin-file"),
                                  pinFile},
                     moduleEnv);
        QVERIFY2(readings.exitCode == 5,
                 qPrintable(QStringLiteral("exit=%1 stderr=%2")
                                .arg(readings.exitCode)
                                .arg(QString::fromUtf8(readings.err))));
        QVERIFY2(readings.err.contains("MODULE_ACCESS_UNBOUND"),
                 qPrintable(QString::fromUtf8(readings.err)));
        if (!readings.out.trimmed().isEmpty()) {
            // 即使 --json 也不能产生 module.readings 数据行。
            QVERIFY2(!readings.out.contains("module.readings"),
                     qPrintable(QString::fromUtf8(readings.out)));
        }

        // 写：开发者注入开关打开时，也必须被门控拒绝（返回 6，不写入）。
        const RunResult inject =
            runMtcli(configRoot, {QStringLiteral("module"), QStringLiteral("inject"),
                                  QStringLiteral("80"), QStringLiteral("--record"),
                                  QStringLiteral("sample.environment"), QStringLiteral("--count"),
                                  QStringLiteral("1"), QStringLiteral("--pin-file"), pinFile},
                     injectEnv);
        QVERIFY2(inject.exitCode == 6,
                 qPrintable(QStringLiteral("exit=%1 stderr=%2")
                                .arg(inject.exitCode)
                                .arg(QString::fromUtf8(inject.err))));
        // --json 时 module.inject 把 error 放进 stdout 结果对象里，不写 stderr。
        const QByteArray injectOutput = inject.out + inject.err;
        QVERIFY2(injectOutput.contains("MODULE_ACCESS_UNBOUND"),
                 qPrintable(QString::fromUtf8(injectOutput)));

        // 二次读仍是门控拒绝：上面注入没有偷偷写进任何人的库。
        const RunResult after =
            runMtcli(configRoot, {QStringLiteral("module"), QStringLiteral("readings"),
                                  QStringLiteral("80"), QStringLiteral("--record"),
                                  QStringLiteral("sample.environment"), QStringLiteral("--pin-file"),
                                  pinFile},
                     moduleEnv);
        QVERIFY2(after.exitCode == 5,
                 qPrintable(QStringLiteral("exit=%1 stderr=%2")
                                .arg(after.exitCode)
                                .arg(QString::fromUtf8(after.err))));
        QVERIFY(after.err.contains("MODULE_ACCESS_UNBOUND"));
    }
};

QTEST_GUILESS_MAIN(MtcliBindingGateTest)
#include "mtcli_binding_gate_test.moc"
