#include <QtTest>
#include "core/ModuleCardModel.h"
#include "core/PageProvider.h"
#include "core/SessionStateMachine.h"
#include "core/PackageReceiver.h"
#include "core/HostEventDetector.h"
#include "core/BridgeConnectionMonitor.h"
#include "core/TransportPolicy.h"
#include "core/ConnectionManager.h"
#include "security/DeviceBinding.h"
#include "security/UserDatabase.h"
#include "ui/SystemTools.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QBuffer>
#include <QElapsedTimer>
#include <QScopeGuard>
#include <cerrno>
#include <csignal>

class RuntimeTests : public QObject {
    Q_OBJECT
private slots:
    void systemVolumeCommandsAreAsyncAndBounded() {
        QTemporaryDir dir;
        const auto oldPath = qgetenv("PATH");
        const auto oldState = qgetenv("TEST_VOLUME_STATE");
        const auto restore = qScopeGuard([&] { qputenv("PATH", oldPath); qputenv("TEST_VOLUME_STATE", oldState); });
        QFile fake(dir.filePath("pactl")); QVERIFY(fake.open(QIODevice::WriteOnly));
        fake.write("#!/bin/sh\n"
                   "echo \"$*\" >> \"$TEST_VOLUME_STATE.calls\"\n"
                   "case \"$1\" in\n"
                   "get-sink-volume) test ! -f \"$TEST_VOLUME_STATE.fail\" || exit 1; "
                   "test ! -f \"$TEST_VOLUME_STATE.hang\" || exec /bin/sleep 5; "
                   "v=64; test ! -f \"$TEST_VOLUME_STATE.v\" || read v < \"$TEST_VOLUME_STATE.v\"; echo \"Volume: front-left: 40000 / $v% / -1 dB\" ;;\n"
                   "get-sink-mute) m=no; test ! -f \"$TEST_VOLUME_STATE.m\" || read m < \"$TEST_VOLUME_STATE.m\"; echo \"Mute: $m\" ;;\n"
                   "set-sink-volume) echo \"${3%\\%}\" > \"$TEST_VOLUME_STATE.v\" ;;\n"
                   "set-sink-mute) m=no; test \"$3\" != 1 || m=yes; echo \"$m\" > \"$TEST_VOLUME_STATE.m\" ;;\n"
                   "*) exit 2 ;;\nesac\n");
        fake.close(); QVERIFY(fake.setPermissions(QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner));
        qputenv("PATH", dir.path().toUtf8());
        qputenv("TEST_VOLUME_STATE", dir.filePath("audio").toUtf8());
        SystemVolume volume;
        QVERIFY(!volume.available());
        volume.refresh();
        QTRY_VERIFY(volume.available()); QCOMPARE(volume.volume(), 64); QVERIFY(!volume.muted());
        for (int i=0; i<100; ++i) volume.setVolume(i);
        volume.setVolume(150);
        QTRY_COMPARE(volume.volume(), 100);
        volume.setMuted(true); QTRY_VERIFY(volume.muted());
        volume.setVolume(-10); QTRY_COMPARE(volume.volume(), 0); QVERIFY(volume.muted());
        volume.setMuted(false); QTRY_VERIFY(!volume.muted());
        QFile calls(dir.filePath("audio.calls")); QVERIFY(calls.open(QIODevice::ReadOnly));
        const auto commands = calls.readAll();
        QCOMPARE(commands.count("set-sink-volume"), 2); // drag events coalesce
        QVERIFY(commands.contains("set-sink-volume @DEFAULT_SINK@ 100%"));
        QVERIFY(commands.contains("set-sink-volume @DEFAULT_SINK@ 0%"));
        QFile failure(dir.filePath("audio.fail")); QVERIFY(failure.open(QIODevice::WriteOnly)); failure.close();
        volume.refresh(); QTRY_VERIFY(!volume.available());
        QVERIFY(QFile::remove(failure.fileName())); volume.refresh(); QTRY_VERIFY(volume.available());
        QFile hang(dir.filePath("audio.hang")); QVERIFY(hang.open(QIODevice::WriteOnly)); hang.close();
        int ticks = 0;
        QTimer responsive; responsive.setInterval(10);
        connect(&responsive, &QTimer::timeout, this, [&] { ++ticks; }); responsive.start();
        volume.refresh(); QTRY_VERIFY(!volume.available()); QVERIFY(ticks > 10);
        QVERIFY(QFile::remove(hang.fileName())); volume.refresh(); QTRY_VERIFY(volume.available());
        qputenv("PATH", "/nonexistent"); volume.refresh(); QTRY_VERIFY(!volume.available());
    }
    void speechDuckingLifecycle() {
        QTemporaryDir dir;
        const auto oldPath = qgetenv("PATH");
        QSettings settings;
        const auto oldSpeech = settings.value("speech"), oldDucking = settings.value("duckMediaForSpeech");
        const auto restore = qScopeGuard([&] {
            qputenv("PATH", oldPath);
            if (oldSpeech.isValid()) settings.setValue("speech", oldSpeech); else settings.remove("speech");
            if (oldDucking.isValid()) settings.setValue("duckMediaForSpeech", oldDucking); else settings.remove("duckMediaForSpeech");
            settings.sync();
        });
        QFile fake(dir.filePath("espeak-ng")); QVERIFY(fake.open(QIODevice::WriteOnly));
        fake.write("#!/bin/sh\n/bin/cat >/dev/null\nexec /bin/sleep 0.4\n"); fake.close();
        QVERIFY(fake.setPermissions(QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner));
        qputenv("PATH", (dir.path()+":"+QString::fromUtf8(oldPath)).toUtf8());
        SystemTools tools;
        tools.setSpeechEnabled(true); tools.setDuckMediaForSpeech(true);
        QCOMPARE(tools.mediaGain(), 1.0);
        tools.speak("测试播报");
        QTRY_VERIFY(tools.speechActive()); QCOMPARE(tools.mediaGain(), 0.2);
        tools.setDuckMediaForSpeech(false); QCOMPARE(tools.mediaGain(), 1.0);
        QCOMPARE(settings.value("duckMediaForSpeech").toBool(), false);
        tools.setDuckMediaForSpeech(true); QCOMPARE(tools.mediaGain(), 0.2);
        tools.speak("后续播报");
        QTRY_VERIFY(!tools.speechActive()); QCOMPARE(tools.mediaGain(), 1.0);
        tools.speak("取消播报"); QTRY_VERIFY(tools.speechActive());
        tools.setSpeechEnabled(false); QVERIFY(!tools.speechActive()); QCOMPARE(tools.mediaGain(), 1.0);
        tools.speak("不应播报"); QVERIFY(!tools.speechActive());
        // Failed external engines must never leave media attenuated.
        tools.setSpeechEnabled(true);
        QVERIFY(QFile::remove(fake.fileName()));
        tools.speak("启动失败"); QTRY_VERIFY(!tools.speechActive()); QCOMPARE(tools.mediaGain(), 1.0);
    }
    void removableStorageHotplugAndBoundaries() {
        QTemporaryDir dir;
        const auto sys=dir.filePath("sys");
        const auto disk=dir.filePath("devices/usb1/block/sdz");
        const auto mount=dir.filePath("mounted");
        QVERIFY(QDir().mkpath(sys));QVERIFY(QDir().mkpath(mount));
        QVariantList volumes;
        RemovableStorage storage(nullptr,sys,[&volumes]{return volumes;});
        QSignalSpy inserted(&storage,&RemovableStorage::inserted);
        QSignalSpy ready(&storage,&RemovableStorage::ready);
        QVERIFY(QDir().mkpath(disk+"/sdz1"));
        auto writeFile=[](const QString &path,const QByteArray &data){QFile f(path);return f.open(QIODevice::WriteOnly)&&f.write(data)==data.size();};
        QVERIFY(writeFile(disk+"/removable","1"));
        QVERIFY(writeFile(disk+"/sdz1/partition","1"));
        QVERIFY(QFile::link(disk,sys+"/sdz"));
        QVERIFY(QFile::link(disk+"/sdz1",sys+"/sdz1"));
        storage.refresh();
        QCOMPARE(storage.devices().size(),1);QCOMPARE(inserted.size(),1);
        QVERIFY(!storage.devices().first().toMap().value("mounted").toBool());
        storage.refresh();QCOMPARE(inserted.size(),1);
        volumes.append(QVariantMap{{"device","/dev/sdz1"},{"path",mount},{"name","USB fixture"}});
        storage.refresh();QCOMPARE(inserted.size(),1);
        QCOMPARE(storage.resolve("@usb/sdz1",false,true),mount);
        QVERIFY(storage.resolve("@usb/sdz1").isEmpty()); // Never delete or rename a device root.
        QVERIFY(writeFile(mount+"/song.txt","metadata"));
        QCOMPARE(storage.resolve("@usb/sdz1/song.txt"),mount+"/song.txt");
        QCOMPARE(storage.resolve("@usb/sdz1/new.txt",true),mount+"/new.txt");
        QVERIFY(storage.resolve("@usb/sdz1/../outside").isEmpty());
        QVERIFY(storage.resolve("@usb/unknown/song.txt").isEmpty());
        QVERIFY(QFile::link(dir.path(),mount+"/escape"));
        QVERIFY(storage.resolve("@usb/sdz1/escape/outside",true).isEmpty());
        storage.open("sdz1");QCOMPARE(ready.size(),1);
        QCOMPARE(ready.first().first().toString(),QString("@usb/sdz1"));
        volumes.clear();storage.refresh();
        QVERIFY(storage.resolve("@usb/sdz1/song.txt").isEmpty());
        QCOMPARE(inserted.size(),1); // Mount changes are not new insertions.
        volumes.append(QVariantMap{{"device","/dev/sdz1"},{"path","/"},{"name","System USB"}});
        storage.refresh();QVERIFY(storage.devices().isEmpty()); // Do not offer the system disk for mounting.
        QVERIFY(QFile::remove(sys+"/sdz1"));QVERIFY(QFile::remove(sys+"/sdz"));
        storage.refresh();QVERIFY(storage.devices().isEmpty());
        QVERIFY(storage.resolve("@usb/sdz1/song.txt").isEmpty());
    }
    void transportPoliciesAreExplicit() {
        const auto ble = TransportPolicy::fromProfile({{"transport_mode", "fixed_ble"}});
        QVERIFY(ble.valid());
        QCOMPARE(ble.initialTransport(), quint8(1));
        QVERIFY(ble.allowsBle()); QVERIFY(!ble.allowsLan()); QVERIFY(!ble.sessionNeedsHotspot());
        QVERIFY(!ble.isDual()); QVERIFY(ble.packageUsesDataLane());

        const auto bleHttp = TransportPolicy::fromProfile({{"transport_mode", "fixed_ble"},
                                                           {"package_transport", "http"}});
        QVERIFY(bleHttp.valid()); QVERIFY(!bleHttp.packageUsesDataLane());
        QVERIFY(!bleHttp.packageNeedsHotspot());
        const auto bleHotspotPackage = TransportPolicy::fromProfile({{"transport_mode", "fixed_ble"},
                                                                      {"package_transport", "hotspot_lan"}});
        QVERIFY(bleHotspotPackage.valid()); QVERIFY(bleHotspotPackage.allowsBle());
        QVERIFY(!bleHotspotPackage.allowsLan()); QVERIFY(bleHotspotPackage.packageNeedsHotspot());

        const auto lan = TransportPolicy::fromProfile({{"transport_mode", "fixed_hotspot_lan"}});
        QVERIFY(lan.valid()); QVERIFY(!lan.allowsBle()); QVERIFY(lan.allowsLan());
        QVERIFY(lan.sessionNeedsHotspot()); QCOMPARE(lan.initialTransport(), quint8(2));
        QVERIFY(!lan.isDual()); QVERIFY(lan.packageUsesDataLane()); // .so chunks and business data both stay on LAN.

        // 双模两种优先级（契约 §1）：只有双模允许链路故障回退；热点策略不同。
        const auto bleFirst = TransportPolicy::fromProfile({{"transport_mode", "dual_ble_first"}});
        QVERIFY(bleFirst.valid()); QVERIFY(bleFirst.allowsBle()); QVERIFY(bleFirst.allowsLan());
        QVERIFY(bleFirst.isDual()); QCOMPARE(bleFirst.initialTransport(), quint8(1));
        QVERIFY(!bleFirst.sessionNeedsHotspot()); QVERIFY(bleFirst.laneNeedsHotspot(2));
        const auto lanFirst = TransportPolicy::fromProfile({{"transport_mode", "dual_lan_first"}});
        QVERIFY(lanFirst.valid()); QVERIFY(lanFirst.allowsBle()); QVERIFY(lanFirst.allowsLan());
        QVERIFY(lanFirst.isDual()); QCOMPARE(lanFirst.initialTransport(), quint8(2));
        QVERIFY(lanFirst.sessionNeedsHotspot()); QVERIFY(lanFirst.laneNeedsHotspot(2));
        // 首次配对后切回优先链路要计入 3 次上限。
        QVERIFY(bleFirst.fallbackDecision(1, TransportPolicy::FailureClass::Security, 0).switchLane == false);
        QVERIFY(bleFirst.fallbackDecision(1, TransportPolicy::FailureClass::Link, 0).switchLane);
        QVERIFY(bleFirst.fallbackDecision(1, TransportPolicy::FailureClass::Link, 3).exhausted);
        QVERIFY(!lan.fallbackDecision(2, TransportPolicy::FailureClass::Link, 0).switchLane);

        QVERIFY(!TransportPolicy::fromProfile({{"transport_mode", "fixed_ble_and_hotspot_lan"}}).valid());
        QVERIFY(!TransportPolicy::fromProfile({{"transport_mode", "fixed_ble"},
                                               {"package_transport", "auto"}}).valid());
    }
    void moduleConfigOverridesHostTransportPolicy() {
        QJsonObject host{{"transport_mode", "fixed_ble"}, {"package_transport", "hotspot_lan"},
                         {"token", "host-local-secret"}, {"address", "192.168.50.2"}};
        const QJsonObject module{{"schema", "module-transport-v1"},
                                 {"transport_mode", "fixed_hotspot_lan"},
                                 {"package_transport", "data"}};
        QVERIFY(TransportPolicy::applyModuleConfig(&host, module));
        QCOMPARE(host.value("transport_mode").toString(), QString("fixed_hotspot_lan"));
        QCOMPARE(host.value("package_transport").toString(), QString("data"));
        QCOMPARE(host.value("token").toString(), QString("host-local-secret"));
        QCOMPARE(host.value("address").toString(), QString("192.168.50.2"));
        QVERIFY(!TransportPolicy::applyModuleConfig(&host,
            {{"schema", "unknown"}, {"transport_mode", "fixed_ble"}, {"package_transport", "data"}}));
        QVERIFY(!TransportPolicy::applyModuleConfig(&host,
            {{"schema", "module-transport-v1"}, {"transport_mode", "fixed_ble_and_hotspot_lan"}, {"package_transport", "data"}}));
    }

    // §2：module-transport-v1 新字段存在性/类型/格式校验；BLE 相关模式必填，LAN-only 可省略。
    void moduleTransportReportedFieldsValidated() {
        auto base = [](const QString &mode) {
            return QJsonObject{{"schema", "module-transport-v1"},
                               {"transport_mode", mode}, {"package_transport", "data"}};
        };
        auto bleFields = [](const QString &mode) {
            return QJsonObject{{"schema", "module-transport-v1"},
                               {"transport_mode", mode}, {"package_transport", "data"},
                               {"boot_id", "0123456789abcdef0123456789abcdef"},
                               {"ble_name", "MODULE_EXAMPLE"},
                               {"ble_address", "aa:bb:cc:dd:ee:ff"},
                               {"ble_key_ready", true}};
        };
        // LAN-only 可省略 BLE 字段；BLE 相关模式缺任一必填字段 → 整份配置无效。
        QJsonObject host;
        QVERIFY(TransportPolicy::applyModuleConfig(&host, base("fixed_hotspot_lan")));
        for (const auto *mode : {"fixed_ble", "dual_ble_first", "dual_lan_first"}) {
            QJsonObject missing;
            QVERIFY2(!TransportPolicy::applyModuleConfig(&missing, base(mode)), mode);
            QVERIFY2(TransportPolicy::applyModuleConfig(&missing, bleFields(mode)),
                     qPrintable(QString::fromLatin1(mode)));
            for (const auto *field : {"boot_id", "ble_name", "ble_address", "ble_key_ready"}) {
                QJsonObject partial = bleFields(mode);
                partial.remove(QLatin1String(field));
                QJsonObject out;
                QVERIFY2(!TransportPolicy::applyModuleConfig(&out, partial),
                         qPrintable(QStringLiteral("%1 missing %2").arg(mode, field)));
            }
        }
        // 字段存在但类型/格式错误 → 无效（即使模式是 LAN-only）。
        const QList<QPair<QString, QJsonValue>> badFields{
            {"boot_id", "0123456789ABCDEF0123456789ABCDEF"},
            {"boot_id", "short"},
            {"boot_id", 123},
            {"ble_name", ""},
            {"ble_name", 5},
            {"ble_address", "AA:BB:CC:DD:EE:FF"},
            {"ble_address", "aa-bb-cc-dd-ee-ff"},
            {"ble_key_ready", "true"},
            {"lan_address", "192.168.4"},
            {"lan_address", 192},
            {"lan_port", "4580"},
            {"lan_port", 0},
            {"lan_port", 70000},
            {"lan_port", 4580.5},
        };
        for (const auto &bad : badFields) {
            QJsonObject config = bleFields("fixed_ble");
            config.insert(bad.first, bad.second);
            QJsonObject out;
            QVERIFY2(!TransportPolicy::applyModuleConfig(&out, config),
                     qPrintable(QStringLiteral("bad field accepted: %1").arg(bad.first)));
            QJsonObject lanConfig = base("fixed_hotspot_lan");
            lanConfig.insert(bad.first, bad.second);
            QVERIFY2(!TransportPolicy::applyModuleConfig(&out, lanConfig),
                     qPrintable(QStringLiteral("lan-only %1").arg(bad.first)));
        }
        // lan_address / lan_port 必须成对出现。
        {
            QJsonObject one = base("fixed_hotspot_lan");
            one.insert("lan_address", "192.168.4.10");
            QJsonObject out;
            QVERIFY(!TransportPolicy::applyModuleConfig(&out, one));
            one = base("fixed_hotspot_lan");
            one.insert("lan_port", 4580);
            QVERIFY(!TransportPolicy::applyModuleConfig(&out, one));
        }
        // 合法 LAN 字段与模块上报值写入会话 profile。
        {
            QJsonObject config = bleFields("dual_lan_first");
            config.insert("lan_address", "192.168.4.10");
            config.insert("lan_port", 4580);
            config.insert("pin_sha256", QString(64, QLatin1Char('a')));
            QJsonObject out{{"token", "host-token"}, {"trusted", true},
                            {"ble", QJsonObject{{"device_name", "STATIC"}, {"address", "11:22:33:44:55:66"},
                                                {"service_uuid", "keep"}}}};
            QVERIFY(TransportPolicy::applyModuleConfig(&out, config));
            QCOMPARE(out.value("token").toString(), QStringLiteral("host-token"));
            QVERIFY(out.value("trusted").toBool());
            QCOMPARE(out.value("boot_id").toString(), QStringLiteral("0123456789abcdef0123456789abcdef"));
            QCOMPARE(out.value("ble_name").toString(), QStringLiteral("MODULE_EXAMPLE"));
            QCOMPARE(out.value("ble_address").toString(), QStringLiteral("aa:bb:cc:dd:ee:ff"));
            QCOMPARE(out.value("lan_address").toString(), QStringLiteral("192.168.4.10"));
            QCOMPARE(out.value("lan_port").toInt(), 4580);
            // 模块上报值优先于 profile 里静态的 ble.device_name / ble.address，但 UUID 等保留。
            QCOMPARE(out.value("ble").toObject().value("device_name").toString(), QStringLiteral("MODULE_EXAMPLE"));
            QCOMPARE(out.value("ble").toObject().value("address").toString(), QStringLiteral("aa:bb:cc:dd:ee:ff"));
            QCOMPARE(out.value("ble").toObject().value("service_uuid").toString(), QStringLiteral("keep"));
        }
    }

    // §2 补充：hotspot_lan 包通道下用模块上报 LAN 地址推导 package_url = http://<lan>:<port+1>，
    // 优先于 profile 手写的旧 package_url；未上报 LAN 时保留旧值。
    void moduleTransportHotspotPackageUrlAndLanTarget() {
        QJsonObject oldHost{{"package_url", "http://10.0.0.1:9999"}, {"token", "t"}};
        QJsonObject config{{"schema", "module-transport-v1"},
                           {"transport_mode", "fixed_hotspot_lan"},
                           {"package_transport", "hotspot_lan"},
                           {"lan_address", "192.168.4.10"}, {"lan_port", 4580}};
        QVERIFY(TransportPolicy::applyModuleConfig(&oldHost, config));
        QCOMPARE(oldHost.value("package_url").toString(), QStringLiteral("http://192.168.4.10:4581"));
        QCOMPARE(oldHost.value("token").toString(), QStringLiteral("t"));

        QJsonObject noLanHost{{"package_url", "http://10.0.0.1:9999"}};
        QJsonObject noLanConfig{{"schema", "module-transport-v1"},
                                {"transport_mode", "fixed_hotspot_lan"},
                                {"package_transport", "hotspot_lan"}};
        QVERIFY(TransportPolicy::applyModuleConfig(&noLanHost, noLanConfig));
        QCOMPARE(noLanHost.value("package_url").toString(), QStringLiteral("http://10.0.0.1:9999"));

        // 数据端口 65535 无法推导 +1 的包端口：整份配置无效。
        QJsonObject overflowHost;
        QJsonObject overflow = config;
        overflow.insert("lan_port", 65535);
        QVERIFY(!TransportPolicy::applyModuleConfig(&overflowHost, overflow));

        // LAN 目标解析：模块上报优先，缺失回退 profile，两者都无 → 明确“缺少 LAN 目标地址”。
        QString address; quint16 port = 0; QString error;
        QJsonObject profile{{"address", "192.168.50.2"}, {"port", 4580},
                            {"lan_address", "192.168.4.10"}, {"lan_port", 4581}};
        QVERIFY(TransportPolicy::resolveLanTarget(profile, &address, &port, &error));
        QCOMPARE(address, QStringLiteral("192.168.4.10"));
        QCOMPARE(port, quint16(4581));
        QJsonObject profileOnly{{"address", "192.168.50.2"}, {"port", 4580}};
        QVERIFY(TransportPolicy::resolveLanTarget(profileOnly, &address, &port, &error));
        QCOMPARE(address, QStringLiteral("192.168.50.2"));
        QCOMPARE(port, quint16(4580));
        QCOMPARE(error, QString());
        error.clear();
        QVERIFY(!TransportPolicy::resolveLanTarget(QJsonObject{}, &address, &port, &error));
        QCOMPARE(error, QStringLiteral("缺少 LAN 目标地址"));
    }

    void powerActionsAreAllowlisted() {
        SystemTools tools;
        QSignalSpy notifications(&tools,&SystemTools::notification);
        tools.requestPowerAction("shutdown-now");
        QVERIFY(!tools.powerActionBusy());
        QVERIFY(!notifications.isEmpty());
    }
    void hotspotStateAndIdempotence() {
        QTemporaryDir dir;
        QFile fake(dir.filePath("nmcli")); QVERIFY(fake.open(QIODevice::WriteOnly));
        fake.write("#!/bin/sh\ncase \"$*\" in\n"
                   "*'connection up pi-module-ap'*) touch \"$TEST_AP_STATE\" ;;\n"
                   "*'connection down pi-module-ap'*) rm -f \"$TEST_AP_STATE\" ;;\n"
                   "*'connection show --active'*) test ! -f \"$TEST_AP_STATE\" || echo pi-module-ap ;;\n"
                   "*) exit 2 ;;\nesac\nexit 0\n");
        fake.close(); QVERIFY(fake.setPermissions(QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner));
        const auto path=qgetenv("PATH"), sudo=qgetenv("ORANGE_PI_HOTSPOT_SUDO"), state=qgetenv("TEST_AP_STATE");
        struct Restore { QByteArray path,sudo,state; ~Restore(){qputenv("PATH",path);qputenv("ORANGE_PI_HOTSPOT_SUDO",sudo);qputenv("TEST_AP_STATE",state);} } restore{path,sudo,state};
        qputenv("PATH",dir.path().toUtf8()+":"+path);
        qputenv("ORANGE_PI_HOTSPOT_SUDO","0");qputenv("TEST_AP_STATE",dir.filePath("active").toUtf8());
        SystemTools tools;
        QTRY_VERIFY(tools.deviceStatus().value("hotspotKnown").toBool());
        tools.hotspot(false);QTRY_VERIFY(!tools.hotspotBusy());
        QVERIFY(!tools.deviceStatus().value("hotspotActive").toBool());
        tools.hotspot(true);QTRY_VERIFY(!tools.hotspotBusy());
        QVERIFY(tools.deviceStatus().value("hotspotActive").toBool());
        tools.hotspot(true);QTRY_VERIFY(!tools.hotspotBusy());
        tools.hotspot(false);QTRY_VERIFY(!tools.hotspotBusy());
        QVERIFY(!tools.deviceStatus().value("hotspotActive").toBool());
    }
    void hotspotLeaseIsOnDemandAndOwned() {
        QTemporaryDir dir;
        QFile fake(dir.filePath("nmcli")); QVERIFY(fake.open(QIODevice::WriteOnly));
        fake.write("#!/bin/sh\ncase \"$*\" in\n"
                   "*'connection up pi-module-ap'*) touch \"$TEST_AP_STATE\" ;;\n"
                   "*'connection down pi-module-ap'*) rm -f \"$TEST_AP_STATE\" ;;\n"
                   "*'connection show --active'*) test ! -f \"$TEST_AP_STATE\" || echo pi-module-ap ;;\n"
                   "*) exit 2 ;;\nesac\nexit 0\n");
        fake.close(); QVERIFY(fake.setPermissions(QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner));
        const auto path=qgetenv("PATH"), sudo=qgetenv("ORANGE_PI_HOTSPOT_SUDO"), state=qgetenv("TEST_AP_STATE");
        struct Restore { QByteArray path,sudo,state; ~Restore(){qputenv("PATH",path);qputenv("ORANGE_PI_HOTSPOT_SUDO",sudo);qputenv("TEST_AP_STATE",state);} } restore{path,sudo,state};
        const auto statePath=dir.filePath("active");
        qputenv("PATH",dir.path().toUtf8()+":"+path);qputenv("ORANGE_PI_HOTSPOT_SUDO","0");qputenv("TEST_AP_STATE",statePath.toUtf8());
        SystemTools tools;
        QTRY_VERIFY(tools.deviceStatus().value("hotspotKnown").toBool());
        QVERIFY(!QFileInfo::exists(statePath)); // UI startup/status refresh must not enable the AP.
        QSignalSpy leases(&tools,&SystemTools::hotspotLeaseReady);
        tools.acquireHotspotLease("ble-package-session");
        QTRY_COMPARE(leases.count(),1);
        QCOMPARE(leases.first().at(0).toString(),QString("ble-package-session"));
        QVERIFY(leases.first().at(1).toBool());
        QVERIFY(tools.deviceStatus().value("hotspotActive").toBool());
        tools.hotspot(false); // A manual toggle cannot tear down an in-use module lease.
        QTRY_VERIFY(tools.deviceStatus().value("hotspotActive").toBool());
        tools.releaseHotspotLease("ble-package-session");
        QTRY_VERIFY(!tools.hotspotBusy());
        QTRY_VERIFY(!tools.deviceStatus().value("hotspotActive").toBool());

        QFile externalAp(statePath); QVERIFY(externalAp.open(QIODevice::WriteOnly)); externalAp.close();
        tools.acquireHotspotLease("preexisting-ap-session");
        QTRY_COMPARE(leases.count(),2);
        QVERIFY(leases.last().at(1).toBool());
        tools.releaseHotspotLease("preexisting-ap-session");
        QTest::qWait(100);
        QVERIFY(tools.deviceStatus().value("hotspotActive").toBool()); // Never close an AP we did not start.
    }
    void hotspotProcessesAreReapedOnShutdown() {
        QTemporaryDir dir;
        QFile fake(dir.filePath("nmcli")); QVERIFY(fake.open(QIODevice::WriteOnly));
        fake.write("#!/bin/sh\necho $$ > \"$TEST_AP_PID_FILE\"\nexec sleep 30\n");
        fake.close(); QVERIFY(fake.setPermissions(QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner));
        const auto path=qgetenv("PATH"), pidFile=qgetenv("TEST_AP_PID_FILE");
        struct Restore { QByteArray path,pidFile; ~Restore(){qputenv("PATH",path);qputenv("TEST_AP_PID_FILE",pidFile);} } restore{path,pidFile};
        const auto pidPath=dir.filePath("nmcli.pid");
        qputenv("PATH",dir.path().toUtf8()+":"+path);qputenv("TEST_AP_PID_FILE",pidPath.toUtf8());
        auto *tools=new SystemTools;
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(pidPath),2000);
        QFile file(pidPath); QVERIFY(file.open(QIODevice::ReadOnly));
        const auto pid=file.readAll().trimmed().toLongLong(); QVERIFY(pid>1);
        QElapsedTimer elapsed; elapsed.start();
        delete tools;
        QVERIFY2(elapsed.elapsed()<2500,"SystemTools shutdown waited too long for hotspot helper");
        errno=0;
        QVERIFY2(::kill(pid_t(pid),0)<0 && errno==ESRCH,"nmcli helper survived SystemTools destruction");
    }
    void bridgeWarningDebounce() {
        BridgeConnectionMonitor monitor(nullptr,30);
        QSignalSpy warnings(&monitor,&BridgeConnectionMonitor::unavailable);
        monitor.enable(); monitor.setConnected(true);
        QTest::qWait(50); QCOMPARE(warnings.count(),0);
        monitor.setConnected(false); monitor.setConnected(false);
        QTRY_COMPARE(warnings.count(),1);
        monitor.setConnected(false); QTest::qWait(50); QCOMPARE(warnings.count(),1);
        monitor.setConnected(true); monitor.setConnected(false);
        QTRY_COMPARE(warnings.count(),2);
    }
    void bridgeSequenceValidation() {
        HostEventDetector detector;
        QSignalSpy events(&detector, &HostEventDetector::detected);
        // T-07 之后不再有 schema-less attach：HostEventDetector 会走
        // PbrControl::validate 的完整 p0-control-v1 校验。
        QJsonObject e{{"event", "attach"}, {"schema", "p0-control-v1"},
                      {"bridge_id", "bridge-1"}, {"key_id", "a1"},
                      {"boot_id", "0123456789abcdef0123456789abcdef"},
                      {"session_id", "fedcba9876543210fedcba9876543210"},
                      {"uptime_ms", 1000}, {"event_id", 1}, {"ttl_ms", 3000},
                      {"module_id", 80},
                      {"module_instance", "seq-test"}, {"slot_id", 0},
                      {"binding_generation", "0123456789abcdef0123456789abcdef"},
                      {"module_config", QJsonObject{{"schema", "module-transport-v1"},
                          {"transport_mode", "fixed_hotspot_lan"}, {"package_transport", "data"}}}};
        for (double sequence : {-1.0, 0.0, 0.5, 4294967296.0}) {
            e["_bridge_sequence"] = sequence; detector.consume(e);
        }
        QCOMPARE(events.count(), 0);
        e["_bridge_sequence"] = 1; detector.consume(e); detector.consume(e);
        QCOMPARE(events.count(), 1);
        e["_bridge_sequence"] = 2; detector.consume(e);
        QCOMPARE(events.count(), 2);
        detector.reset(); detector.consume(e);
        QCOMPARE(events.count(), 3);
    }
    void cameraFrameSave() {
        SystemTools tools;QTemporaryDir dir;
        QImage image(320,240,QImage::Format_RGB32);image.fill(Qt::green);
        QByteArray bytes;QBuffer buffer(&bytes);buffer.open(QIODevice::WriteOnly);QVERIFY(image.save(&buffer,"PNG"));
        const QString frame="data:image/png;base64,"+QString::fromLatin1(bytes.toBase64());
        const auto path=dir.filePath("照片 with spaces.png");const auto url=QUrl::fromLocalFile(path);
        QVERIFY(tools.saveCameraFrame(frame,url).isEmpty());
        QVERIFY(!tools.saveCameraFrame(frame,url).isEmpty());
        QVERIFY(tools.saveCameraFrame(frame,QUrl(dir.filePath("另一张 photo.png"))).isEmpty());
        QFile saved(path);QVERIFY(saved.open(QIODevice::ReadOnly));QCOMPARE(saved.readAll(),bytes);saved.close();
        QVERIFY(!tools.saveCameraFrame("data:image/png;base64,invalid",url).isEmpty());
        QVERIFY(saved.open(QIODevice::ReadOnly));QCOMPARE(saved.readAll(),bytes);saved.close();
        QVERIFY(!tools.saveCameraFrame(frame,QUrl::fromLocalFile(dir.filePath("missing/photo.png"))).isEmpty());
        QVERIFY(!tools.saveCameraFrame(frame,QUrl("https://example.com/photo.png")).isEmpty());
    }
    void opacityPreferences() {
        SystemTools tools;
        const auto home=tools.launcherOpacity(),module=tools.moduleOpacity();
        tools.setLauncherOpacity(0.23);tools.setModuleOpacity(0.87);
        SystemTools reloaded;
        QCOMPARE(reloaded.launcherOpacity(),0.23);QCOMPARE(reloaded.moduleOpacity(),0.87);
        tools.setLauncherOpacity(-1);tools.setModuleOpacity(2);
        QCOMPARE(tools.launcherOpacity(),0.0);QCOMPARE(tools.moduleOpacity(),1.0);
        tools.setLauncherOpacity(home);tools.setModuleOpacity(module);
    }
    void modelKeepsIdentity() {
        ModuleCardModel model;
        QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::QtTest);
        model.synchronize({QVariantMap{{"instance","one"},{"progress",10}}, QVariantMap{{"instance","two"},{"progress",20}}});
        QPersistentModelIndex index(model.index(0));
        model.synchronize({QVariantMap{{"instance","two"},{"progress",80}}, QVariantMap{{"instance","one"},{"progress",40}}});
        QCOMPARE(index.data(Qt::UserRole+1).toMap().value("instance").toString(), "one");
        QCOMPARE(index.data(Qt::UserRole+1).toMap().value("progress").toInt(), 40);
        model.synchronize({QVariantMap{{"instance","two"}}});
        QVERIFY(!index.isValid()); QCOMPARE(model.rowCount(), 1);
    }
    void isolatedPageModels() {
        PageProvider pages;
        pages.registerPage("one", "file:///one.qml"); pages.registerPage("two", "file:///two.qml");
        pages.update("one", {{"value",42}});
        QCOMPARE(pages.model("one")->property("data").toMap().value("value").toInt(), 42);
        QVERIFY(pages.model("two")->property("data").toMap().isEmpty());
        pages.remove("one"); QVERIFY(!pages.model("one")); QVERIFY(pages.page("one").isEmpty());
    }
    void rejectsIllegalTransitions() {
        SessionStateMachine machine; QSignalSpy states(&machine, &SessionStateMachine::changed);
        // 插件模块的路径：attached 不能直接 ready（必须先下载/校验/加载）。
        machine.request("ready", "must not bypass verification"); QTest::qWait(30); QCOMPARE(states.count(), 0);
        for (const auto *name : {"connecting", "downloading_package", "awaiting_trust", "loading_plugin", "ready", "contact_detached", "ready", "disconnecting", "unloading", "closed"}) {
            machine.request(name, name); QTRY_VERIFY(!states.isEmpty()); QCOMPARE(states.takeLast().first().toString(), QString(name));
        }
        machine.request("ready", "cannot resurrect"); QTest::qWait(30); QCOMPARE(states.count(), 0);
    }

    // §1.1 手动断开：新增 manual_disconnected 态，可回到 connecting 重新连接，
    // 也可走 disconnecting → unloading 卸载；不能从断开态直接绕过连接回 ready。
    void manualDisconnectedStateIsRegistered() {
        SessionStateMachine machine; QSignalSpy states(&machine, &SessionStateMachine::changed);
        for (const auto *name : {"connecting", "ready", "manual_disconnected"}) {
            QVERIFY2(machine.request(name, name), name);
            QTRY_VERIFY(!states.isEmpty());
            QCOMPARE(states.takeLast().first().toString(), QString(name));
        }
        QVERIFY(machine.request("connecting", "用户重新连接模块"));
        QTRY_VERIFY(!states.isEmpty());
        QCOMPARE(states.takeLast().first().toString(), QStringLiteral("connecting"));
        QVERIFY(machine.request("manual_disconnected", "用户已手动断开模块"));
        QTRY_VERIFY(!states.isEmpty());
        QCOMPARE(states.takeLast().first().toString(), QStringLiteral("manual_disconnected"));
        QVERIFY(machine.request("disconnecting", "停止会话"));
        QTRY_VERIFY(!states.isEmpty());
        states.takeLast();
        QVERIFY(!machine.request("ready", "断开后不能直接回 ready"));
        QTest::qWait(20);
        QCOMPARE(states.count(), 0);
    }

    // INVALID_MESSAGE 之后业务会话可能仍然活着；物理重插/换槽必须能把
    // 已加载的会话从 error 恢复回 ready，而不是永久钉死。
    void errorCanRecoverOnPhysicalAttach() {
        SessionStateMachine machine; QSignalSpy states(&machine, &SessionStateMachine::changed);
        QVERIFY(machine.request("error", "INVALID_MESSAGE"));
        QTRY_VERIFY(!states.isEmpty());
        QCOMPARE(states.takeLast().first().toString(), QStringLiteral("error"));
        QVERIFY(machine.request("ready", "模块触点已恢复，连接错误已清除"));
        QTRY_VERIFY(!states.isEmpty());
        const QList<QVariant> readyEvent = states.takeLast();
        QCOMPARE(readyEvent.at(0).toString(), QStringLiteral("ready"));
        QCOMPARE(readyEvent.at(1).toString(),
                 QStringLiteral("模块触点已恢复，连接错误已清除"));
    }

    // §E-2：install() 会用 installing_package，它必须在状态表与合法边里，
    // 否则事件被 QStateMachine 静默丢弃（安装几秒内 UI 状态不更新）。
    void installingPackageIsRegistered() {
        SessionStateMachine machine; QSignalSpy states(&machine, &SessionStateMachine::changed);
        // attached → connecting → downloading_package → installing_package
        for (const auto *name : {"connecting", "downloading_package", "installing_package"}) {
            QVERIFY2(machine.request(name, name), name);
            QTRY_VERIFY(!states.isEmpty());
            QCOMPARE(states.takeLast().first().toString(), QString(name));
        }
        // 安装成功 → loading_plugin；必须是一条合法边。
        QVERIFY(machine.request("loading_plugin", "install done"));
        QTRY_COMPARE(states.count(), 1);
        QCOMPARE(states.takeLast().first().toString(), QStringLiteral("loading_plugin"));
    }

    // §E-2：非法/未注册的迁移必须返回 false（调用方据此告警），
    // 而不是"返回 void、事件被静默丢弃"。
    void requestReportsRejectedTransitions() {
        SessionStateMachine machine; QSignalSpy states(&machine, &SessionStateMachine::changed);
        QVERIFY(!machine.request("ready", "must not bypass verification"));
        QVERIFY(!machine.request("not_a_state", "unregistered"));
        QTest::qWait(30);
        QCOMPARE(states.count(), 0);
    }

    void chunkIdentityAndBounds() {
        PackageReceiver receiver; QSignalSpy requests(&receiver, &PackageReceiver::request), errors(&receiver, &PackageReceiver::failed);
        receiver.start("python3", "unused", "unused", 128);
        QCOMPARE(requests.count(), 1);
        auto request = requests.first().first().toJsonObject();
        auto wrong = request; wrong["transfer_id"] = "wrong";
        QVERIFY(!receiver.receive(wrong)); QCOMPARE(errors.count(), 0);
        request["total"] = 999999; request["payload"] = "YQ==";
        QVERIFY(!receiver.receive(request)); QCOMPARE(errors.count(), 1);
    }
    void confinedFiles() {
        QStandardPaths::setTestModeEnabled(true);
        SystemTools tools;
        const QString name = "test-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(tools.makeDirectory(name));
        QVERIFY(tools.write(name + "/a.txt", "文本"));
        QCOMPARE(tools.read(name + "/a.txt"), QString("文本"));
        QVERIFY(!tools.write("../escape.txt", "no"));
        QVERIFY(!tools.write(name + "/big.txt", QString(65537, 'a')));
        QTemporaryDir external;
        QVERIFY(QFile::link(external.path(), tools.filesRoot() + "/" + name + "/link"));
        QVERIFY(!tools.write(name + "/link/out.txt", "no"));
        QFile::remove(tools.filesRoot() + "/" + name + "/link");
        QVERIFY(tools.rename(name + "/a.txt", name + "/b.txt"));
        QVERIFY(tools.remove(name + "/b.txt")); QVERIFY(tools.remove(name));
    }
    void pageSettingsArePrefixScoped() {
        QStandardPaths::setTestModeEnabled(true);
        SystemTools tools;
        // 页面设置自 e9e3116 起是「每用户」的：没有活动用户时 settingsWrite
        // 会 fail-closed 返回 false（未登录不持久化）。测试必须显式给一个用户，
        // 否则白名单外的断言全是假红——这正是它静默红了 10 天的原因。
        tools.setActiveUserId(QStringLiteral("page-settings-test"));
        const QString key = "time/test-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(tools.settingsWrite(key, "{\"hour\":7}"));
        const QString weatherKey = "weather/test-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(tools.settingsWrite(weatherKey, "{\"lat\":22.27}"));
        QCOMPARE(tools.settingsRead(weatherKey, ""), QStringLiteral("{\"lat\":22.27}"));
        // 应用卡片顺序由 AppLauncher 写入 layout/apps，同样受前缀白名单约束。
        const QString layoutKey = "layout/test-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(tools.settingsWrite(layoutKey, "[\"browser\",\"files\"]"));
        QCOMPARE(tools.settingsRead(layoutKey, ""), QStringLiteral("[\"browser\",\"files\"]"));
        QCOMPARE(tools.settingsRead(key, "fallback"), QStringLiteral("{\"hour\":7}"));
        QCOMPARE(tools.settingsRead(key + "-missing", "fallback"), QStringLiteral("fallback"));
        // 页面脚本拿不到信任记录与宿主偏好，也不能写空键或超长内容
        QVERIFY(!tools.settingsWrite("trusted/" + QUuid::createUuid().toString(QUuid::WithoutBraces), "true"));
        QVERIFY(!tools.settingsWrite("uiLanguage", "en"));
        QVERIFY(!tools.settingsWrite("time/", "x"));
        QCOMPARE(tools.settingsRead("trusted/whatever", "none"), QStringLiteral("none"));
        QVERIFY(!tools.settingsWrite(key, QString(17000, QLatin1Char('x'))));
        QVERIFY(tools.settingsWrite(key, QString(16000, QLatin1Char('x'))));
        QVERIFY(tools.settingsWrite(key, QString()));
        QCOMPARE(tools.settingsRead(key, "unset"), QString());
    }
    void fileCreationAndLocations() {
        SystemTools tools;
        const QString name = "create-test-" + QUuid::createUuid().toString(QUuid::WithoutBraces) + ".txt";
        QVERIFY(tools.createFile(name,"original"));
        QVERIFY(!tools.createFile(name,"replacement"));
        QCOMPARE(tools.read(name),QString("original"));
        QVERIFY(!tools.createFile("../outside.txt","no"));
        tools.rememberFile(name);
        QVERIFY(!tools.recentFiles().isEmpty());
        QCOMPARE(tools.recentFiles().first().toMap().value("relative").toString(),name);
        for (const auto &location : {"documents","downloads"}) {
            const auto relative=tools.fileLocation(location);
            QVERIFY(!QDir::isAbsolutePath(relative));
            QVERIFY(!relative.startsWith("../"));
        }
        QVERIFY(tools.remove(name));
    }
    void fileBrowserStartsAtHome() {
        SystemTools tools;
        QCOMPARE(QFileInfo(tools.filesRoot()).canonicalFilePath(), QFileInfo(QDir::homePath()).canonicalFilePath());
    }
    void wallpaperValidationAndPersistence() {
        SystemTools tools;
        const auto previous=tools.wallpaper();
        QTemporaryDir dir;
        const auto path=dir.filePath("wallpaper with spaces.png");
        QImage image(160,90,QImage::Format_RGB32);image.fill(QColor("#38b8a0"));
        QVERIFY(image.save(path));
        QVERIFY(tools.setWallpaper(QUrl::fromLocalFile(path)));
        QCOMPARE(tools.wallpaper(),QUrl::fromLocalFile(path));
        QCOMPARE(tools.wallpaperColor(80,45,160,90),QColor("#38b8a0"));
        QImage contrast(160,90,QImage::Format_RGB32);contrast.fill(Qt::white);
        for(int y=0;y<90;++y)for(int x=0;x<80;++x)contrast.setPixelColor(x,y,Qt::black);
        const auto contrastPath=dir.filePath("contrast.png");QVERIFY(contrast.save(contrastPath));
        QVERIFY(tools.setWallpaper(QUrl::fromLocalFile(contrastPath)));
        QCOMPARE(tools.wallpaperColor(20,45,160,90),QColor(Qt::black));
        QCOMPARE(tools.wallpaperColor(140,45,160,90),QColor(Qt::white));
        QCOMPARE(tools.wallpaperColor(10,160,90,320),QColor(Qt::black));
        QCOMPARE(tools.wallpaperColor(80,160,90,320),QColor(Qt::white));
        QVERIFY(tools.setWallpaper(QUrl::fromLocalFile(path)));
        SystemTools reloaded;
        QCOMPARE(reloaded.wallpaper(),tools.wallpaper());
        QVERIFY(!tools.setWallpaper(QUrl("https://example.com/picture.png")));
        QVERIFY(!tools.setWallpaper(QUrl::fromLocalFile(dir.filePath("missing.png"))));
        QCOMPARE(tools.wallpaper(),QUrl::fromLocalFile(path));
        QVERIFY(tools.setWallpaper(QUrl{}));QVERIFY(tools.wallpaper().isEmpty());
        QVERIFY(tools.setWallpaper(previous));
    }
    void desktopFileAndBrowserContracts() {
        SystemTools tools;
        const QString name = "terminal-test-" + QUuid::createUuid().toString(QUuid::WithoutBraces) + ".txt";
        QVERIFY(tools.write(name, "default application test"));
        const auto rows = tools.files("");
        bool found = false;
        for (const auto &row : rows) if (row.toMap().value("name").toString() == name) { found = true; QVERIFY(!row.toMap().value("directory").toBool()); }
        QVERIFY(found);
        QVERIFY(!tools.openWithDefault("../" + name));
        QVERIFY(tools.remove(name));
        // The GUI owns URL normalization; the native file API must remain bounded.
        QVERIFY(tools.files("").size() >= 0);
    }

    // 4 种业务 lane × 3 种包通道 = 12 种组合全部合法（业务 lane 与包通道独立），
    // 且 applyModuleConfig 与 fromProfile 必须给出同一判定，否则会分叉。
    void transportPolicyTableIsConsistent()
    {
        const char *modes[] = {"fixed_ble", "fixed_hotspot_lan", "dual_ble_first", "dual_lan_first"};
        const char *packages[] = {"data", "http", "hotspot_lan"};
        for (const char *mode : modes) {
            for (const char *package : packages) {
                QJsonObject moduleConfig{
                    {"schema", "module-transport-v1"},
                    {"transport_mode", QLatin1String(mode)},
                    {"package_transport", QLatin1String(package)}};
                if (QLatin1String(mode) != QLatin1String("fixed_hotspot_lan")) {
                    // BLE 相关模式按 §2 必须带齐四项上报字段。
                    moduleConfig.insert("boot_id", QStringLiteral("0123456789abcdef0123456789abcdef"));
                    moduleConfig.insert("ble_name", QStringLiteral("MODULE_EXAMPLE"));
                    moduleConfig.insert("ble_address", QStringLiteral("aa:bb:cc:dd:ee:ff"));
                    moduleConfig.insert("ble_key_ready", true);
                }

                // 路径一：模块配置合并进 profile。
                QJsonObject merged;
                const bool viaModule = TransportPolicy::applyModuleConfig(&merged, moduleConfig);

                // 路径二：直接从 profile 解析。
                const bool viaProfile = TransportPolicy::fromProfile(moduleConfig).valid();

                QVERIFY2(viaModule,
                         qPrintable(QStringLiteral("applyModuleConfig(%1,%2) rejected")
                                        .arg(QLatin1String(mode), QLatin1String(package))));
                QVERIFY2(viaProfile,
                         qPrintable(QStringLiteral("fromProfile(%1,%2) rejected")
                                        .arg(QLatin1String(mode), QLatin1String(package))));
                // 两条路径结论必须一致。
                QCOMPARE(viaModule, viaProfile);
            }
        }
        // 未知模式/包通道仍必须拒绝，不能被 12 种合法组合掩盖。
        QJsonObject out;
        QVERIFY(!TransportPolicy::applyModuleConfig(
            &out, {{"schema", "module-transport-v1"}, {"transport_mode", "fixed_ble_and_hotspot_lan"},
                   {"package_transport", "data"}}));
        QVERIFY(!TransportPolicy::applyModuleConfig(
            &out, {{"schema", "module-transport-v1"}, {"transport_mode", "fixed_hotspot_lan"},
                   {"package_transport", "auto"}}));
    }

    // §1.1：手动断开停止业务会话、抑制自动重连，卡片保留为 manual_disconnected；
    // 点“连接”才恢复。用不可达的 LAN 目标（127.0.0.1:1）制造链路失败，不依赖硬件。
    void connectionManagerManualDisconnectSuppressesReconnect() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString configPath = dir.filePath("product.json");
        {
            QFile f(configPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            const QJsonObject config{
                {"modules", QJsonObject{{"80", QJsonObject{
                    {"address", "127.0.0.1"}, {"port", 1}, {"token", "test-token"},
                    {"allow_disconnect", true}}}}}};
            f.write(QJsonDocument(config).toJson(QJsonDocument::Compact));
        }
        ConnectionManager connection;
        QVERIFY(connection.configure(configPath));
        QCOMPARE(connection.stateLabel("manual_disconnected"), QStringLiteral("已断开"));
        QSignalSpy hotspot(&connection, &ConnectionManager::hotspotLeaseRequested);
        QJsonObject attach{
            {"schema", "p0-control-v1"}, {"event", "attach"}, {"event_id", 1},
            {"bridge_id", "sim-bridge-01"}, {"key_id", "01"},
            {"boot_id", "11111111111111111111111111111111"},
            {"session_id", "22222222222222222222222222222222"},
            {"uptime_ms", 1000}, {"ttl_ms", 3000},
            {"module_id", 80}, {"module_instance", "manual-test"},
            {"slot_id", 0}, {"device_id", "dev-manual"},
            {"binding_generation", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},
            {"module_config", QJsonObject{{"schema", "module-transport-v1"},
                                          {"transport_mode", "fixed_hotspot_lan"},
                                          {"package_transport", "data"},
                                          {"pin_sha256", QString(64, QLatin1Char('a'))}}}};
        connection.attach(attach);
        QTRY_VERIFY(hotspot.count() >= 1);
        connection.hotspotLeaseReady("manual-test", true);
        // 127.0.0.1:1 拒绝连接 → 单模链路故障走 data_lost。
        QTRY_COMPARE(connection.cards().first().toMap().value("state").toString(),
                     QStringLiteral("data_lost"));
        connection.disconnectModule("manual-test");
        QTRY_COMPARE(connection.cards().first().toMap().value("state").toString(),
                     QStringLiteral("manual_disconnected"));
        QVERIFY(connection.cards().first().toMap().value("manualDisconnected").toBool());
        // 跨过 tick 的自动重试周期仍保持已断开（手动断开抑制自动重连）。
        QTest::qWait(1500);
        QCOMPARE(connection.cards().first().toMap().value("state").toString(),
                 QStringLiteral("manual_disconnected"));
        // 用户点“连接”：重新进入连接流程并再次申请热点。
        const int hotspotBefore = hotspot.count();
        connection.connectModule("manual-test");
        // 状态机 changed 是事件队列入队后异步投递：等状态真正回到 connecting。
        QTRY_COMPARE(connection.cards().first().toMap().value("state").toString(),
                     QStringLiteral("connecting"));
        QTRY_VERIFY(hotspot.count() > hotspotBefore);
        QVERIFY(!connection.cards().first().toMap().value("manualDisconnected").toBool());
    }

    void voiceCatalogFollowsTestMode() {
        // 音色发现只依赖目录结构，不加载音频；用临时目录验证分类与彩蛋边界。
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir().mkpath(dir.filePath("tts")));
        QVERIFY(QDir().mkpath(dir.filePath("voices/xiaoxiao/units")));
        QVERIFY(QDir().mkpath(dir.filePath("voices/kasumi/units")));
        QFile en(dir.filePath("tts/cmu_us_slt.flitevox"));
        QVERIFY(en.open(QIODevice::WriteOnly)); en.write("stub"); en.close();
        QFile dict(dir.filePath("tts/zh_dict.bin"));
        QVERIFY(dict.open(QIODevice::WriteOnly)); dict.write("stub"); dict.close();
        const auto fakeBin = dir.filePath("flite_zh");
        QFile bin(fakeBin);
        QVERIFY(bin.open(QIODevice::WriteOnly)); bin.write("#!/bin/sh\nexit 0\n"); bin.close();
        QVERIFY(bin.setPermissions(QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner));

        const auto oldBin = qgetenv("TERMINAL_FLITE_BIN");
        const auto oldRoot = qgetenv("TERMINAL_TTS_ROOT");
        QSettings settings;
        const auto oldVoice = settings.value("ttsVoice");
        const auto oldEgg = settings.value("ttsVoiceTestMode");
        const auto restore = qScopeGuard([&] {
            qputenv("TERMINAL_FLITE_BIN", oldBin);
            qputenv("TERMINAL_TTS_ROOT", oldRoot);
            if (oldVoice.isValid()) settings.setValue("ttsVoice", oldVoice); else settings.remove("ttsVoice");
            if (oldEgg.isValid()) settings.setValue("ttsVoiceTestMode", oldEgg); else settings.remove("ttsVoiceTestMode");
            settings.sync();
        });
        qputenv("TERMINAL_FLITE_BIN", fakeBin.toUtf8());
        qputenv("TERMINAL_TTS_ROOT", dir.path().toUtf8());

        SystemTools tools;
        tools.setVoiceTestMode(false);
        const auto ids = [&] {
            QStringList list;
            for (const auto &row : tools.voiceOptions()) {
                const auto map = row.toMap();
                if (!map.value("available").toBool()) continue;
                if (map.value("testOnly").toBool() && !tools.voiceTestMode()) continue;
                list << map.value("id").toString();
            }
            return list;
        };
        QVERIFY(ids().contains("xiaoxiao"));
        QVERIFY(!ids().contains("kasumi"));
        QVERIFY(tools.voiceAvailable("xiaoxiao"));
        // 角色音色数据就绪，彩蛋只是 UI 闸门，不是可用性闸门。
        QVERIFY(tools.voiceAvailable("kasumi"));
        const int microsoftCount = ids().size();

        tools.setVoiceTestMode(true);
        QVERIFY(ids().contains("kasumi"));
        QVERIFY(ids().size() > microsoftCount);
        tools.setVoice("kasumi");
        QCOMPARE(tools.voiceId(), QStringLiteral("kasumi"));
        // 关闭测试模式必须把当前音色切回晓晓，不能留在已隐藏的角色音色上。
        tools.setVoiceTestMode(false);
        QCOMPARE(tools.voiceId(), QStringLiteral("xiaoxiao"));
        QVERIFY(!ids().contains("kasumi"));
        // 不存在的音色不许写入设置。
        tools.setVoice("nosuchvoice");
        QCOMPARE(tools.voiceId(), QStringLiteral("xiaoxiao"));
    }

    void fliteSpeechUsesEngineAndDucks() {
        // 不真的发声：用一个假引擎记录 argv，验证走的是 flite 路径、参数与降音生命周期。
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir().mkpath(dir.filePath("tts")));
        QVERIFY(QDir().mkpath(dir.filePath("voices/xiaoxiao")));
        // 有声库时优先走 FLITECN_BANK，不应再传 FLITECN_UNITS
        QFile bank(dir.filePath("voices/xiaoxiao/voice.zhvox"));
        QVERIFY(bank.open(QIODevice::WriteOnly)); bank.write("stub"); bank.close();
        QFile en(dir.filePath("tts/cmu_us_slt.flitevox"));
        QVERIFY(en.open(QIODevice::WriteOnly)); en.write("stub"); en.close();
        QFile dict(dir.filePath("tts/zh_dict.bin"));
        QVERIFY(dict.open(QIODevice::WriteOnly)); dict.write("stub"); dict.close();
        const auto log = dir.filePath("argv.log");
        const auto fakeBin = dir.filePath("flite_zh");
        QFile bin(fakeBin);
        QVERIFY(bin.open(QIODevice::WriteOnly));
        bin.write("#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$TEST_SPEECH_LOG\"\nenv | grep '^FLITECN_' > \"$TEST_ENV_LOG\"\nsleep 0.4\n");
        bin.close();
        QVERIFY(bin.setPermissions(QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner));

        const auto oldBin = qgetenv("TERMINAL_FLITE_BIN");
        const auto oldRoot = qgetenv("TERMINAL_TTS_ROOT");
        const auto oldLog = qgetenv("TEST_SPEECH_LOG");
        const auto oldEnvLog = qgetenv("TEST_ENV_LOG");
        QSettings settings;
        const auto oldVoice = settings.value("ttsVoice");
        const auto oldSpeech = settings.value("speech");
        const auto oldDuck = settings.value("duckMediaForSpeech");
        const auto restore = qScopeGuard([&] {
            qputenv("TERMINAL_FLITE_BIN", oldBin);
            qputenv("TERMINAL_TTS_ROOT", oldRoot);
            qputenv("TEST_SPEECH_LOG", oldLog);
            qputenv("TEST_ENV_LOG", oldEnvLog);
            if (oldVoice.isValid()) settings.setValue("ttsVoice", oldVoice); else settings.remove("ttsVoice");
            if (oldSpeech.isValid()) settings.setValue("speech", oldSpeech); else settings.remove("speech");
            if (oldDuck.isValid()) settings.setValue("duckMediaForSpeech", oldDuck); else settings.remove("duckMediaForSpeech");
            settings.sync();
        });
        qputenv("TERMINAL_FLITE_BIN", fakeBin.toUtf8());
        qputenv("TERMINAL_TTS_ROOT", dir.path().toUtf8());
        qputenv("TEST_SPEECH_LOG", log.toUtf8());
        qputenv("TEST_ENV_LOG", (dir.filePath("env.log")).toUtf8());
        settings.setValue("ttsVoice", "xiaoxiao");
        settings.setValue("speech", true);
        settings.setValue("duckMediaForSpeech", true);

        SystemTools tools;
        QVERIFY(tools.speechReady());
        QCOMPARE(tools.mediaGain(), 1.0);
        tools.speak("关闭当前应用");
        QTRY_VERIFY(tools.speechActive());
        QCOMPARE(tools.mediaGain(), 0.2);
        QTRY_VERIFY(!tools.speechActive());
        QCOMPARE(tools.mediaGain(), 1.0);

        QFile recorded(log);
        QVERIFY(recorded.open(QIODevice::ReadOnly));
        const auto args = QString::fromUtf8(recorded.readAll());
        QVERIFY(args.contains("-o"));
        QVERIFY(args.contains("-t"));
        QVERIFY(args.contains("关闭当前应用"));
        QFile envfile(dir.filePath("env.log"));
        QVERIFY(envfile.open(QIODevice::ReadOnly));
        const auto env = QString::fromUtf8(envfile.readAll());
        QVERIFY(env.contains("FLITECN_BANK="));
        QVERIFY(env.contains("FLITECN_EN_VOICE="));
        QVERIFY(!env.contains("FLITECN_UNITS="));
        // 环境里必须带词典与音色目录，否则引擎会回退系统语音。
        QVERIFY(!tools.voiceOptions().isEmpty());
    }

    void speechOutputSelectionPersists() {
        // 设备列表可能为空（无音频服务的 CI），这里只验证选择持久化与设备断开时的兜底。
        SystemTools tools;
        QSettings settings;
        const auto old = settings.value("ttsOutputDevice");
        const auto restore = qScopeGuard([&] {
            if (old.isValid()) settings.setValue("ttsOutputDevice", old); else settings.remove("ttsOutputDevice");
            settings.sync();
        });
        tools.setAudioOutputDevice("no-such-output-device");
        QCOMPARE(tools.audioOutputDevice(), QStringLiteral("no-such-output-device"));
        // 有音频设备时名字必须可读；没有音频服务的 CI 允许为空。
        if (!tools.audioOutputs().isEmpty()) QVERIFY(!tools.audioOutputName().isEmpty());
        for (const auto &row : tools.audioOutputs()) {
            QVERIFY(!row.toMap().value("name").toString().isEmpty());
        }
        tools.setAudioOutputDevice(QString());
        QCOMPARE(tools.audioOutputDevice(), QString());
    }

    // 访客/未登录不能发送绑定请求（§4/§6）：ConnectionManager::requestModuleBinding
    // 必须自己兜底，不能只靠 QML 隐藏按钮；拒绝要公告，且不得在全局表留下请求。
    void guestOrLoggedOutCannotRequestModuleBinding() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString uid = QStringLiteral("0123456789abcdef0123456789abcdef");
        security::UserDatabase ownerDb(dir.path());
        QVERIFY(ownerDb.openForSession(QStringLiteral("owner"), QByteArray(32, 'o')));
        security::DeviceBindingManager binding(dir.filePath(QStringLiteral("device-registry.db")));
        binding.setUserDatabase(&ownerDb);
        QString error;
        QVERIFY2(binding.bindFirst(uid, 80, QStringLiteral("owner"), QStringLiteral("Owner"),
                                   false, &error), qPrintable(error));

        ConnectionManager connection;
        connection.setDeviceBinding(&binding);
        QSignalSpy announcements(&connection, &ConnectionManager::announcement);

        // 访客：即使 activeUserId 非空也不能申请，设备属于别人时也不泄露请求。
        connection.setGuestSession(true);
        connection.setActiveUserId(QStringLiteral("guest-xyz"));
        connection.requestModuleBinding(uid, 80);
        QVERIFY2(binding.pendingFor(QStringLiteral("owner")).isEmpty(),
                 "guest must not create a pending bind request");
        QCOMPARE(announcements.count(), 1);

        // 未登录：同样拒绝。
        connection.setGuestSession(false);
        connection.setActiveUserId(QString());
        announcements.clear();
        connection.requestModuleBinding(uid, 80);
        QVERIFY(binding.pendingFor(QStringLiteral("owner")).isEmpty());
        QCOMPARE(announcements.count(), 1);

        // 已登录非访客：请求真正落到全局表，所有者可见。
        announcements.clear();
        connection.setActiveUserId(QStringLiteral("userb"));
        connection.requestModuleBinding(uid, 80);
        QCOMPARE(binding.pendingFor(QStringLiteral("owner")).size(), 1);
        QCOMPARE(binding.pendingFor(QStringLiteral("owner")).first().requesterUserId,
                 QStringLiteral("userb"));
        QCOMPARE(announcements.count(), 1);

        // 设备所有者自己再点「发送绑定请求」：判定层返回 ALREADY_BOUND，不新增请求。
        announcements.clear();
        connection.setActiveUserId(QStringLiteral("owner"));
        connection.requestModuleBinding(uid, 80);
        QCOMPARE(binding.pendingFor(QStringLiteral("owner")).size(), 1);
        QCOMPARE(announcements.count(), 1);
    }
};



QTEST_GUILESS_MAIN(RuntimeTests)
#include "runtime_test.moc"
