#include "hypervisor/HypervisorEngine.h"
#include "hypervisor/HypervisorPaths.h"
#include "hypervisor/HypervisorServer.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTextStream>
#include <QTimer>

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("mt-hypervisor"));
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
    QCommandLineOption requireSchemaOption(
        QStringLiteral("require-module-schema"),
        QStringLiteral("record 找不到模块 manifest 时拒绝（生产 fail-closed）"));
    QCommandLineOption requireSigOption(QStringLiteral("require-hello-sig"),
        QStringLiteral("拒绝未签名的 hello（方案 §4.1，系统级部署建议开启）"));
    QCommandLineOption edgeUrlOption(QStringLiteral("edge-endpoint"),
        QStringLiteral("边侧 ingest URL（HTTPS；缺省不出端，只留本地 outbox）"),
        QStringLiteral("url"));
    QCommandLineOption edgeCaOption(QStringLiteral("edge-ca"), QStringLiteral("边 CA PEM"),
                                    QStringLiteral("path"));
    QCommandLineOption edgeCertOption(QStringLiteral("edge-cert"),
                                      QStringLiteral("端客户端证书 PEM"), QStringLiteral("path"));
    QCommandLineOption edgeKeyOption(QStringLiteral("edge-key"),
                                     QStringLiteral("端客户端私钥 PEM"), QStringLiteral("path"));
    QCommandLineOption mqttHostOption(QStringLiteral("mqtt-host"),
                                      QStringLiteral("边 MQTT broker 主机（优先于 HTTPS）"),
                                      QStringLiteral("host"));
    QCommandLineOption mqttPortOption(QStringLiteral("mqtt-port"),
                                      QStringLiteral("MQTT 端口（默认 8883）"), QStringLiteral("port"),
                                      QStringLiteral("8883"));
    QCommandLineOption mqttTopicOption(QStringLiteral("mqtt-topic"),
                                       QStringLiteral("上报主题（默认 orpi/v1/<device-id>/telemetry）"),
                                       QStringLiteral("topic"));
    QCommandLineOption mqttCaOption(QStringLiteral("mqtt-ca"), QStringLiteral("MQTT CA PEM"),
                                    QStringLiteral("path"));
    QCommandLineOption mqttCertOption(QStringLiteral("mqtt-cert"),
                                      QStringLiteral("MQTT 客户端证书 PEM"), QStringLiteral("path"));
    QCommandLineOption mqttKeyOption(QStringLiteral("mqtt-key"),
                                     QStringLiteral("MQTT 客户端私钥 PEM"), QStringLiteral("path"));
    QCommandLineOption mqttAdviceTopicOption(
        QStringLiteral("mqtt-advice-topic"),
        QStringLiteral("边/云返回建议的订阅主题（契约由边侧给出；缺省不订阅）"),
        QStringLiteral("topic"));
    QCommandLineOption mqttCertPinOption(
        QStringLiteral("mqtt-cert-pin"),
        QStringLiteral("边证书 SHA256 固定（可带冒号；缺省只校 CA）"),
        QStringLiteral("hex"));
    QCommandLineOption auditOption(QStringLiteral("audit-log"),
        QStringLiteral("DB 只读直连审计 JSONL（默认状态目录/audit.jsonl）"),
        QStringLiteral("path"));
    QCommandLineOption modulesOption(QStringLiteral("modules-dir"),
        QStringLiteral("模块包目录（默认 /usr/lib/orange-pi-terminal/modules；用于 schema 复核）"),
        QStringLiteral("dir"), QStringLiteral("/usr/lib/orange-pi-terminal/modules"));
    parser.addOption(systemdOption);
    parser.addOption(noPeerOption);
    parser.addOption(socketOption);
    parser.addOption(rulesOption);
    parser.addOption(outboxOption);
    parser.addOption(stateOption);
    parser.addOption(deviceOption);
    parser.addOption(edgeOption);
    parser.addOption(requireSchemaOption);
    parser.addOption(requireSigOption);
    parser.addOption(auditOption);
    parser.addOption(edgeUrlOption);
    parser.addOption(edgeCaOption);
    parser.addOption(edgeCertOption);
    parser.addOption(edgeKeyOption);
    parser.addOption(mqttHostOption);
    parser.addOption(mqttPortOption);
    parser.addOption(mqttTopicOption);
    parser.addOption(mqttCaOption);
    parser.addOption(mqttCertOption);
    parser.addOption(mqttKeyOption);
    parser.addOption(mqttAdviceTopicOption);
    parser.addOption(mqttCertPinOption);
    parser.addOption(modulesOption);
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
        QTextStream(stderr) << "mt-hypervisor: rules load failed: " << rulesError << "\n";
        return 2;
    }

    // 方案 §4.8：审计路径必须在 configureIdentity/openAnalytics 之前设好，
    // 否则聚合库重建的审计写不出来（v19 修复）。
    {
        const QString stateDir = parser.isSet(stateOption)
            ? parser.value(stateOption)
            : hypervisor::DeviceIdentity::defaultStateDir();
        engine.setAuditLogPath(parser.isSet(auditOption) ? parser.value(auditOption)
                                                         : stateDir + QStringLiteral("/audit.jsonl"));
    }
    if (parser.isSet(stateOption)) {
        QString identityError;
        if (!engine.configureIdentity(parser.value(stateOption), &identityError))
            qWarning("mt-hypervisor: state dir unusable: %s", qPrintable(identityError));
    }
    if (parser.isSet(requireSigOption)) engine.setRequireHelloSignature(true);
    if (parser.isSet(requireSchemaOption)) engine.setRequireModuleSchema(true);
    engine.setModulesDir(parser.value(modulesOption));
    // 方案 §4.3：文案模型后端。可执行与模型目录都可被部署/联调覆盖；
    // 缺任意一个即 available()=false，建议文案自动回规则模板。
    engine.setAdviceTextBackend(
        qEnvironmentVariable("ORPI_ADVICE_TEXT_BIN",
                             QStringLiteral("/usr/libexec/orange-pi-terminal/advice-270m")),
        qEnvironmentVariable("ORPI_ADVICE_TEXT_DIR",
                             QStringLiteral("/usr/share/orange-pi-terminal/models/advice-270m")));
    // 方案 §4.6：生产单元用 EnvironmentFile 下发地址；CLI 参数优先，便于联调。
    const QString envMqttHost = qEnvironmentVariable("ORPI_HV_MQTT_HOST").trimmed();
    if (parser.isSet(mqttHostOption) || !envMqttHost.isEmpty()) {
        bool portOk = false;
        const QString portText = parser.isSet(mqttPortOption)
                                     ? parser.value(mqttPortOption)
                                     : qEnvironmentVariable("ORPI_HV_MQTT_PORT");
        const quint16 port = portText.toUShort(&portOk);
        // 方案附录 C：orpi/v1/{deviceId}/telemetry；未显式指定时按 device_id 生成。
        QString mqttTopic = parser.value(mqttTopicOption);
        if (mqttTopic.isEmpty()) {
            const QString device = parser.value(deviceOption).trimmed();
            mqttTopic = QStringLiteral("orpi/v1/%1/telemetry")
                            .arg(device.isEmpty() ? QStringLiteral("orpi-terminal") : device);
        }
        const QString host = parser.isSet(mqttHostOption)
                                 ? parser.value(mqttHostOption) : envMqttHost;
        const QString ca = parser.isSet(mqttCaOption)
                               ? parser.value(mqttCaOption)
                               : qEnvironmentVariable("ORPI_HV_MQTT_CA");
        const QString cert = parser.isSet(mqttCertOption)
                                 ? parser.value(mqttCertOption)
                                 : qEnvironmentVariable("ORPI_HV_MQTT_CERT");
        const QString key = parser.isSet(mqttKeyOption)
                                ? parser.value(mqttKeyOption)
                                : qEnvironmentVariable("ORPI_HV_MQTT_KEY");
        const QString adviceTopic = parser.isSet(mqttAdviceTopicOption)
                                        ? parser.value(mqttAdviceTopicOption)
                                        : qEnvironmentVariable("ORPI_HV_MQTT_ADVICE_TOPIC");
        const QString pin = parser.isSet(mqttCertPinOption)
                                ? parser.value(mqttCertPinOption)
                                : qEnvironmentVariable("ORPI_HV_MQTT_CERT_PIN");
        // 附录 C：advice 主题同样按 deviceId 生成，避免生产漏配导致收不到云端建议。
        QString effectiveAdviceTopic = adviceTopic;
        if (effectiveAdviceTopic.isEmpty()) {
            const QString device = parser.value(deviceOption).trimmed();
            effectiveAdviceTopic = QStringLiteral("orpi/v1/%1/advice")
                                       .arg(device.isEmpty() ? QStringLiteral("orpi-terminal") : device);
        }
        engine.setEdgeMqttConfig(host, portOk ? port : 8883, mqttTopic, ca, cert, key,
                                 effectiveAdviceTopic, pin);
    }
    QString envEndpoint = qEnvironmentVariable("ORPI_HV_EDGE_ENDPOINT").trimmed();
    if (envEndpoint.isEmpty() && !parser.isSet(edgeUrlOption)) {
        // 部署没写 hypervisor.env 时，退回静态地址文件里的边端点。
        QFile edgeFile(QStringLiteral("/etc/orange-pi-terminal/edge.json"));
        if (edgeFile.open(QIODevice::ReadOnly)) {
            const QJsonObject root = QJsonDocument::fromJson(edgeFile.readAll()).object();
            const QJsonArray edges = root.value(QStringLiteral("edges")).toArray();
            if (!edges.isEmpty()) {
                const QJsonObject edge = edges.first().toObject();
                envEndpoint = edge.value(QStringLiteral("endpoint")).toString();
                if (envEndpoint.isEmpty()) {
                    const QString address = edge.value(QStringLiteral("address")).toString();
                    if (!address.isEmpty()) {
                        envEndpoint = QStringLiteral("https://%1:%2")
                                          .arg(address)
                                          .arg(edge.value(QStringLiteral("port")).toInt(8443));
                    }
                }
            }
        }
    }
    if (parser.isSet(edgeUrlOption) || !envEndpoint.isEmpty()) {
        const QString url = parser.isSet(edgeUrlOption) ? parser.value(edgeUrlOption) : envEndpoint;
        const QString ca = parser.isSet(edgeCaOption)
                               ? parser.value(edgeCaOption)
                               : qEnvironmentVariable("ORPI_HV_EDGE_CA");
        const QString cert = parser.isSet(edgeCertOption)
                                 ? parser.value(edgeCertOption)
                                 : qEnvironmentVariable("ORPI_HV_EDGE_CERT");
        const QString key = parser.isSet(edgeKeyOption)
                                ? parser.value(edgeKeyOption)
                                : qEnvironmentVariable("ORPI_HV_EDGE_KEY");
        engine.setEdgeConfig(QUrl(url), ca, cert, key);
    }
    if (parser.isSet(outboxOption)) {
        QString deviceId = parser.value(deviceOption);
        QString edgeId = parser.value(edgeOption);
        // 多终端部署必须区分身份；CLI 优先，其次环境文件。
        if (!parser.isSet(deviceOption)) {
            const QString envDevice = qEnvironmentVariable("ORPI_HV_DEVICE_ID").trimmed();
            if (!envDevice.isEmpty()) deviceId = envDevice;
        }
        if (!parser.isSet(edgeOption)) {
            const QString envEdge = qEnvironmentVariable("ORPI_HV_EDGE_ID").trimmed();
            if (!envEdge.isEmpty()) edgeId = envEdge;
        }
        engine.setServerSideOutbox(parser.value(outboxOption), deviceId, edgeId);
    }
    // 方案 §4.8：网络恢复/定时重试 outbox（WiFi 切换后按时间序补传）。
    QTimer outboxTimer;
    QObject::connect(&outboxTimer, &QTimer::timeout, [&engine] {
        engine.tickOutbox(QDateTime::currentMSecsSinceEpoch());
    });
    outboxTimer.start(60000);

    hypervisor::HypervisorServer server(&engine);
    QString listenError;
    if (parser.isSet(systemdOption)) {
        const int fdCount = qEnvironmentVariableIntValue("LISTEN_FDS");
        if (fdCount != 1) {
            QTextStream(stderr) << "mt-hypervisor: LISTEN_FDS must be 1\n";
            return 3;
        }
        server.setPeerUidCheck(!parser.isSet(noPeerOption));
        if (!server.listenFd(3, &listenError)) {
            QTextStream(stderr) << "mt-hypervisor: systemd listen failed: " << listenError << "\n";
            return 3;
        }
    } else {
        const QString socketPath = parser.isSet(socketOption)
            ? parser.value(socketOption) : hypervisor::defaultSocketPath();
        if (!server.listen(socketPath, &listenError)) {
            QTextStream(stderr) << "mt-hypervisor: listen failed: " << listenError << "\n";
            return 3;
        }
    }
    QTextStream(stdout) << "mt-hypervisor: socket=" << server.path()
                        << " rules=" << engine.ruleCount() << "\n";
    QTextStream(stdout).flush();

    const int code = app.exec();
    return code;
}
