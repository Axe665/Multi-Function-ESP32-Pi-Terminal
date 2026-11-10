#include "hypervisor/HypervisorEngine.h"
#include "hypervisor/HypervisorPaths.h"
#include "hypervisor/HypervisorServer.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFileInfo>
#include <QTextStream>

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("hypervisord"));
    QCoreApplication::setApplicationVersion(QStringLiteral("0.1.0"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("HyperVisor skeleton (local Unix socket IPC)"));
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption systemdOption(QStringLiteral("systemd-socket"),
                                      QStringLiteral("Use the systemd-activated socket (fd 3)"));
    QCommandLineOption noPeerOption(QStringLiteral("no-peer-uid-check"),
                                     QStringLiteral("Disable peer UID check for DynamicUser systemd socket"));
    QCommandLineOption socketOption(QStringLiteral("socket"),
                                    QStringLiteral("Unix socket path (default: XDG_RUNTIME_DIR)"),
                                    QStringLiteral("path"));
    QCommandLineOption rulesOption(QStringLiteral("rules"),
                                   QStringLiteral("Rules JSON path (default: built-in)"),
                                   QStringLiteral("path"));
    QCommandLineOption outboxOption(QStringLiteral("outbox"),
                                    QStringLiteral("Server-side anonymous telemetry outbox JSONL"),
                                    QStringLiteral("path"));
    QCommandLineOption stateOption(QStringLiteral("state-dir"),
        QStringLiteral("device-salt 与状态目录（默认 ORANGE_PI_HV_STATE_DIR 或 XDG state）"),
        QStringLiteral("dir"));
    QCommandLineOption deviceOption(QStringLiteral("device-id"),
                                    QStringLiteral("Telemetry device_id"), QStringLiteral("id"),
                                    QStringLiteral("orpi-terminal"));
    QCommandLineOption edgeOption(QStringLiteral("edge-id"),
                                  QStringLiteral("Telemetry edge_id"), QStringLiteral("id"),
                                  QStringLiteral("local-edge"));
    QCommandLineOption requireSigOption(QStringLiteral("require-hello-sig"),
        QStringLiteral("拒绝未签名的 hello（方案 §4.1，系统级部署建议开启）"));
    parser.addOption(systemdOption);
    parser.addOption(noPeerOption);
    parser.addOption(socketOption);
    parser.addOption(rulesOption);
    parser.addOption(outboxOption);
    parser.addOption(stateOption);
    parser.addOption(deviceOption);
    parser.addOption(edgeOption);
    parser.addOption(requireSigOption);
    parser.process(app);

    hypervisor::HypervisorEngine engine;
    QString rulesError;
    const QString explicitRules = parser.value(rulesOption);
    bool loaded = false;
    if (!explicitRules.isEmpty()) {
        // 显式 --rules 失败必须报错，不能静默换成内置规则。
        loaded = engine.loadRulesFile(explicitRules, &rulesError);
    } else {
        const QString defaultPath = hypervisor::defaultRulesPath();
        if (!defaultPath.isEmpty() && QFileInfo::exists(defaultPath))
            loaded = engine.loadRulesFile(defaultPath, &rulesError);
        if (!loaded) loaded = engine.loadDefaultRules(&rulesError);
    }
    if (!loaded) {
        QTextStream(stderr) << "hypervisord: rules load failed: " << rulesError << "\n";
        return 2;
    }

    if (parser.isSet(stateOption)) {
        QString identityError;
        if (!engine.configureIdentity(parser.value(stateOption), &identityError))
            qWarning("hypervisord: state dir unusable: %s", qPrintable(identityError));
    }
    if (parser.isSet(requireSigOption)) engine.setRequireHelloSignature(true);
    if (parser.isSet(outboxOption))
        engine.setServerSideOutbox(parser.value(outboxOption), parser.value(deviceOption),
                                   parser.value(edgeOption));
    hypervisor::HypervisorServer server(&engine);
    QString listenError;
    if (parser.isSet(systemdOption)) {
        const int fdCount = qEnvironmentVariableIntValue("LISTEN_FDS");
        if (fdCount != 1) {
            QTextStream(stderr) << "hypervisord: LISTEN_FDS must be 1\n";
            return 3;
        }
        server.setPeerUidCheck(!parser.isSet(noPeerOption));
        if (!server.listenFd(3, &listenError)) {
            QTextStream(stderr) << "hypervisord: systemd listen failed: " << listenError << "\n";
            return 3;
        }
    } else {
        const QString socketPath = parser.isSet(socketOption)
            ? parser.value(socketOption) : hypervisor::defaultSocketPath();
        if (!server.listen(socketPath, &listenError)) {
            QTextStream(stderr) << "hypervisord: listen failed: " << listenError << "\n";
            return 3;
        }
    }
    QTextStream(stdout) << "hypervisord: socket=" << server.path()
                        << " rules=" << engine.ruleCount() << "\n";
    QTextStream(stdout).flush();

    const int code = app.exec();
    return code;
}
