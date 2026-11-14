#include "hypervisor/DeviceAdvertiser.h"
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

#include <atomic>
#include <csignal>

namespace {
// SIGTERM/SIGINT 只能置位：真正的清理在事件循环里做。
std::atomic<bool> g_terminate{false};
void onTerminateSignal(int) { g_terminate.store(true); }
}  // namespace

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
    QCommandLineOption allowUnsignedOption(QStringLiteral("allow-unsigned-hello"),
        QStringLiteral("允许未签名的 hello（调试用；方案 §4.1 要求 hello 带 sig，"
                       "默认强制校验）"));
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
    // 方案 v2.3(1) §5.2：status 是 end→edge retained；cmd/ack 是 edge→end。
    QCommandLineOption mqttStatusTopicOption(
        QStringLiteral("mqtt-status-topic"),
        QStringLiteral("状态主题（端→边，retained；默认 orpi/v1/<device-id>/status）"),
        QStringLiteral("topic"));
    QCommandLineOption mqttCmdTopicOption(
        QStringLiteral("mqtt-cmd-topic"),
        QStringLiteral("命令主题（边→端；默认 orpi/v1/<device-id>/cmd）"),
        QStringLiteral("topic"));
    QCommandLineOption mqttAckTopicOption(
        QStringLiteral("mqtt-ack-topic"),
        QStringLiteral("批次回执主题（边→端；默认 orpi/v1/<device-id>/ack）"),
        QStringLiteral("topic"));
    QCommandLineOption auditOption(QStringLiteral("audit-log"),
        QStringLiteral("DB 只读直连审计 JSONL（默认状态目录/audit.jsonl）"),
        QStringLiteral("path"));
    QCommandLineOption noMdnsOption(
        QStringLiteral("no-mdns"),
        QStringLiteral("不广播 _orpi-device._tcp（方案 §5.9；调试/多实例时用）"));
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
    parser.addOption(allowUnsignedOption);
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
    parser.addOption(mqttStatusTopicOption);
    parser.addOption(mqttCmdTopicOption);
    parser.addOption(mqttAckTopicOption);
    parser.addOption(noMdnsOption);
    parser.addOption(modulesOption);
    parser.process(app);

    // 身份解析：CLI 优先，其次环境变量（hypervisor.env），最后默认。
    // 主题、mDNS、outbox 必须用同一个 device_id，否则边看到的设备会对不上。
    // 注意：--device-id / --edge-id 带**默认值**，parser.value() 永远非空。
    // 必须用 isSet() 区分「命令行显式给了」和「拿的是默认值」，否则环境文件里的
    // ORPI_HV_DEVICE_ID 永远不生效（systemd EnvironmentFile 就是靠这个下发的）。
    QString deviceId = parser.isSet(deviceOption)
        ? parser.value(deviceOption).trimmed()
        : qEnvironmentVariable("ORPI_HV_DEVICE_ID").trimmed();
    if (deviceId.isEmpty()) deviceId = QStringLiteral("orpi-terminal");
    QString edgeId = parser.isSet(edgeOption)
        ? parser.value(edgeOption).trimmed()
        : qEnvironmentVariable("ORPI_HV_EDGE_ID").trimmed();
    if (edgeId.isEmpty()) edgeId = QStringLiteral("local-edge");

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
    if (parser.isSet(allowUnsignedOption)) engine.setRequireHelloSignature(false);
    if (parser.isSet(requireSchemaOption)) engine.setRequireModuleSchema(true);
    engine.setModulesDir(parser.value(modulesOption));
    // 方案 §4.3：文案模型后端。可执行与模型目录都可被部署/联调覆盖；
    // 缺任意一个即 available()=false，建议文案自动回规则模板。
    engine.setAdviceTextBackend(
        qEnvironmentVariable("ORPI_ADVICE_TEXT_BIN",
                             QStringLiteral("/usr/libexec/orange-pi-terminal/advice-270m")),
        qEnvironmentVariable("ORPI_ADVICE_TEXT_DIR",
                             QStringLiteral("/usr/share/orange-pi-terminal/models/advice-270m")));
    // 方案 §4.3 增强路径：trend-mlp 子进程。缺产物或 onnxruntime 时后端返回
    // ok=false，引擎自动回退 shared student / 规则，不影响主链路。
    engine.setTrendModelBackend(
        qEnvironmentVariable("ORPI_TREND_MODEL_BIN",
                             QStringLiteral("/usr/libexec/orange-pi-terminal/trend-mlp")),
        qEnvironmentVariable("ORPI_TREND_MODEL_PATH",
                             QStringLiteral("/usr/share/orange-pi-terminal/models/trend-mlp.onnx")));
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
        if (mqttTopic.isEmpty())
            mqttTopic = QStringLiteral("orpi/v1/%1/telemetry").arg(deviceId);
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
        const QString deviceKey = deviceId;
        const auto topicOrDefault = [&](const QCommandLineOption &option, const char *envName,
                                        const char *suffix) {
            const QString value = parser.isSet(option)
                ? parser.value(option)
                : qEnvironmentVariable(envName);
            return value.isEmpty()
                ? QStringLiteral("orpi/v1/%1/%2").arg(deviceKey, QString::fromLatin1(suffix))
                : value;
        };
        // 附录 C：advice / status / cmd / ack 都按 deviceId 生成，避免生产漏配。
        const QString effectiveAdviceTopic = topicOrDefault(mqttAdviceTopicOption,
                                                            "ORPI_HV_MQTT_ADVICE_TOPIC", "advice");
        const QString effectiveStatusTopic = topicOrDefault(mqttStatusTopicOption,
                                                            "ORPI_HV_MQTT_STATUS_TOPIC", "status");
        const QString effectiveCmdTopic = topicOrDefault(mqttCmdTopicOption,
                                                         "ORPI_HV_MQTT_CMD_TOPIC", "cmd");
        const QString effectiveAckTopic = topicOrDefault(mqttAckTopicOption,
                                                         "ORPI_HV_MQTT_ACK_TOPIC", "ack");
        engine.setEdgeMqttConfig(host, portOk ? port : 8883, mqttTopic, ca, cert, key,
                                 effectiveAdviceTopic, pin, effectiveStatusTopic,
                                 effectiveCmdTopic, effectiveAckTopic);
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
        // §8.4 证书固定：HTTPS 兜底出端复用 MQTT 的 pin 参数（两者指向同一个
        // 边证书），避免再多一个几乎没人配置的开关。不传 pin 时 send() 只能
        // 退回 CA 校验。
        const QString edgePin = parser.isSet(mqttCertPinOption)
                                    ? parser.value(mqttCertPinOption)
                                    : qEnvironmentVariable("ORPI_HV_MQTT_CERT_PIN");
        engine.setEdgeConfig(QUrl(url), ca, cert, key, edgePin);
    }
    // status 主题要用 device_id；没有 --outbox 时也要先设好身份。
    engine.setDeviceIdentity(deviceId, edgeId);

    if (parser.isSet(outboxOption))
        engine.setServerSideOutbox(parser.value(outboxOption), deviceId, edgeId);
    // 方案 §4.8：网络恢复/定时重试 outbox（WiFi 切换后按时间序补传）。
    QTimer outboxTimer;
    QObject::connect(&outboxTimer, &QTimer::timeout, [&engine] {
        engine.tickOutbox(QDateTime::currentMSecsSinceEpoch());
    });
    // 测试/联调可把 tick 调短（生产默认 60 s，对应 5 min 批次节奏）。
    const int tickMs = qEnvironmentVariableIntValue("ORPI_HV_TICK_MS");
    outboxTimer.start(tickMs > 0 ? qMax(200, tickMs) : 60000);
    // 夜间自动推理：默认开启（23:00–07:00），可用环境变量在部署侧覆盖；
    // 宿主登录后仍可用 advice.night 改写（写 QSettings 并下发）。
    {
        const bool enabledByEnv = qEnvironmentVariableIntValue("ORPI_NIGHT_ADVICE") != 0
                                  || !qEnvironmentVariableIsSet("ORPI_NIGHT_ADVICE");
        const QString startEnv = qEnvironmentVariable("ORPI_NIGHT_START_MIN");
        const QString endEnv = qEnvironmentVariable("ORPI_NIGHT_END_MIN");
        engine.setNightAdvice(enabledByEnv,
                              startEnv.isEmpty() ? 23 * 60 : startEnv.toInt(),
                              endEnv.isEmpty() ? 7 * 60 : endEnv.toInt());
    }
    // 夜间自动推理：每分钟检查静默时段；开关与时段由宿主经 advice.night 下发。
    QTimer nightTimer;
    QObject::connect(&nightTimer, &QTimer::timeout, [&engine] {
        engine.tickNightAdvice(QDateTime::currentMSecsSinceEpoch());
    });
    // 联调可把夜间检查调短（ORPI_HV_NIGHT_TICK_MS），生产默认 60 s。
    const int nightTickMs = qEnvironmentVariableIntValue("ORPI_HV_NIGHT_TICK_MS");
    nightTimer.start(nightTickMs > 0 ? qMax(100, nightTickMs) : 60000);

    // 启动后立即 tick 一次：否则 status/cmd 要等第一个 60 s 周期才连上，
    // 界面上的「边：未连接」会白挂一分钟。
    QTimer::singleShot(500, &app, [&engine] {
        engine.tickOutbox(QDateTime::currentMSecsSinceEpoch());
    });

    // 方案 v2.3(1) §5.9：端广播 `_orpi-device._tcp`，边据此发现待接入设备。
    // 只做发现，信任仍走 CA 指纹 + 配对码 + mTLS；边→端的 MQTT 端口即广播的 port。
    hypervisor::DeviceAdvertiser advertiser;
    {
        hypervisor::DeviceAdvertiser::Config mdns;
        mdns.deviceId = deviceId;
        mdns.model = hypervisor::DeviceAdvertiser::detectModel();
        mdns.firmware = QCoreApplication::applicationVersion();
        mdns.port = parser.isSet(mqttPortOption) ? parser.value(mqttPortOption).toUShort()
                                                 : quint16(8883);
        mdns.enabled = !parser.isSet(noMdnsOption);
        const QStringList args = advertiser.start(mdns);
        if (args.isEmpty())
            qWarning("mt-hypervisor: mDNS advertising off: %s",
                     qPrintable(advertiser.lastError()));
        else
            qInfo("mt-hypervisor: advertising %s as %s", qPrintable(advertiser.serviceType()),
                  qPrintable(mdns.deviceId));
        engine.setAdvertiser(&advertiser);
    }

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

    // systemd stop 发 SIGTERM：不接的话进程被直接杀，avahi 子进程会留在后台，
    // 重启后同一个 device_id 出现两个广播。
    // std::signal 返回 SIG_ERR 说明装不上；生产上只可能是极端环境，记一行即可。
    if (std::signal(SIGTERM, onTerminateSignal) == SIG_ERR
        || std::signal(SIGINT, onTerminateSignal) == SIG_ERR) {
        qWarning("mt-hypervisor: cannot install termination handler");
    }
    QTimer terminateTimer;
    QObject::connect(&terminateTimer, &QTimer::timeout, [&] {
        if (!g_terminate.load()) return;
        terminateTimer.stop();
        qInfo("mt-hypervisor: stopping (signal)");
        advertiser.stop();
        engine.shutdownEdge();
        QCoreApplication::quit();
    });
    terminateTimer.start(200);

    const int code = app.exec();
    return code;
}
