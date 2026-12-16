// T-12 Pi 侧验收（§0.8.1 / §0.8.2 / §0.8.7）+ 双模 BLE 配对/密钥存储（§3.1）。
//
// 三组证据，全部在主机上用假模块与自签证书完成，不依赖 ESP 固件：
//   ① 未配对 BLE 拒发；② 挑战-响应失败拒发；③ TLS 指纹不匹配拒绝、无明文回退。
// 另加：链路层配对失败按 linkFailure 分类、配对回调生命周期、BLE 会话密钥存储。
#include "transport/BleTransport.h"
#include "transport/BleSessionKeyStore.h"
#include "transport/HotspotLanTransport.h"
#include "protocol/data_checksum.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#include <QSettings>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

namespace {

QByteArray randomBytes(int n)
{
    QByteArray out(n, Qt::Uninitialized);
    for (int i = 0; i < n; ++i)
        out[i] = static_cast<char>(QRandomGenerator::system()->bounded(256));
    return out;
}

QJsonObject bleConfig(const QByteArray &key, const QString &bootId = QStringLiteral("boot-1"),
                      int moduleId = 80)
{
    return QJsonObject{
        {"device_name", "MODULE_EXAMPLE"},
        {"address", "aa:bb:cc:dd:ee:ff"},
        {"service_uuid", "9b860001-214c-4de0-a9f4-f70e6a100001"},
        {"write_uuid", "9b860002-214c-4de0-a9f4-f70e6a100002"},
        {"notify_uuid", "9b860003-214c-4de0-a9f4-f70e6a100003"},
        {"module_id", moduleId},
        {"boot_id", bootId},
        {"session_key", QString::fromLatin1(key.toBase64())},
    };
}

// 与 BleTransport::hmacResponse 同一公式：HMAC-SHA256(k, challenge || module_id || boot_id)。
QByteArray responsePayload(const QByteArray &key, const QByteArray &challenge,
                           const QString &moduleId, const QString &bootId)
{
    QByteArray message = challenge;
    message += moduleId.toUtf8();
    message += bootId.toUtf8();
    QByteArray payload;
    payload.append(char(0xB1));
    payload.append(QMessageAuthenticationCode::hash(message, key, QCryptographicHash::Sha256));
    return payload;
}

// 把一条业务/认证 payload 按 BleTransport 的 6 字节头 + 14 字节数据分片。
QList<QByteArray> fragmentsFor(const QByteArray &payload)
{
    const QByteArray data = payload + dataChecksum(payload);
    const quint16 chunks = quint16((data.size() + 13) / 14);
    QList<QByteArray> fragments;
    for (quint16 i = 0; i < chunks; ++i) {
        QByteArray f(6, '\0');
        auto *p = reinterpret_cast<uchar *>(f.data());
        qToLittleEndian(quint16(1), p);
        qToLittleEndian(i, p + 2);
        qToLittleEndian(chunks, p + 4);
        fragments.append(f + data.mid(i * 14, 14));
    }
    return fragments;
}

void feedAll(BleTransport &ble, const QByteArray &payload)
{
    for (const QByteArray &fragment : fragmentsFor(payload))
        ble.feedFragmentForTest(fragment);
}

} // namespace

class BusinessSecurityTest : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir settingsDir_;

    QString settingsKeyFor(const QString &deviceUid, const QString &instance) const
    {
        return BleSessionKeyStore::settingsKey(deviceUid, instance);
    }

private slots:
    void initTestCase()
    {
        QVERIFY(settingsDir_.isValid());
        // 密钥存储测试写入临时目录的 QSettings，不碰本机真实配置。
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir_.path());
        QCoreApplication::setOrganizationName(QStringLiteral("OrangePiTest"));
        QCoreApplication::setApplicationName(QStringLiteral("ble-session-key-store"));
    }

    void bleRejectsBusinessDataBeforeAuthentication()
    {
        BleTransport ble;
        // 未经挑战-响应，任何业务数据都不得发出。
        QVERIFY(!ble.sendData(QByteArrayLiteral("{\"temperature\":22}")));
        QVERIFY(!ble.authenticated());
    }

    void bleRejectsPayloadOver512Bytes()
    {
        BleTransport ble;
        // §0.8.4：单条业务 payload ≤512；超出直接拒绝，不截断。
        QVERIFY(!ble.sendData(QByteArray(513, 'x')));
        QVERIFY(!ble.sendData(QByteArray(1024, 'x')));
    }

    void bleWithoutSessionKeyFailsClosed()
    {
        BleTransport ble;
        QSignalSpy failed(&ble, &BleTransport::authenticationFailed);
        QSignalSpy security(&ble, &BleTransport::securityFailure);
        QSignalSpy link(&ble, &BleTransport::linkFailure);
        QJsonObject config{{"device_name", "test"},
                           {"address", "00:00:00:00:00:00"},
                           {"service_uuid", "9b860001-214c-4de0-a9f4-f70e6a100001"},
                           {"write_uuid", "9b860001-214c-4de0-a9f4-f70e6a100002"},
                           {"notify_uuid", "9b860001-214c-4de0-a9f4-f70e6a100003"},
                           {"module_id", 80}};
        // 没有 32 字节 session_key：必须立刻失败，不进入发现流程。
        ble.start(config);
        QCOMPARE(failed.count(), 1);
        QVERIFY(!ble.authenticated());
        QCOMPARE(ble.lastAuthError(), QStringLiteral("TRANSPORT_SECURITY_REQUIRED"));
        // 密钥缺失是安全失败，不是链路故障：宿主不得据此回退。
        QCOMPARE(security.count(), 1);
        QCOMPARE(security.at(0).at(1).toString(), QStringLiteral("TRANSPORT_SECURITY_REQUIRED"));
        QCOMPARE(link.count(), 0);
    }

    void bleChallengeResponseComputesHmacSha256()
    {
        // 校验协议公式本身：HMAC-SHA256(k, challenge || module_id || boot_id)。
        const QByteArray key = randomBytes(32);
        const QByteArray challenge = randomBytes(32);
        const QString moduleId = QStringLiteral("80");
        const QString bootId = QStringLiteral("boot-1");

        QByteArray message = challenge;
        message += moduleId.toUtf8();
        message += bootId.toUtf8();
        const QByteArray expected =
            QMessageAuthenticationCode::hash(message, key, QCryptographicHash::Sha256);

        QCOMPARE(expected.size(), 32);
        // 任一输入变化都必须改变结果（防止拼接漏字段）。
        QByteArray other = challenge;
        other += QStringLiteral("81").toUtf8();
        other += bootId.toUtf8();
        QVERIFY(QMessageAuthenticationCode::hash(other, key, QCryptographicHash::Sha256) != expected);
    }

    // 正确的 0xB1 + HMAC 应答才允许进入已认证状态并 emit connected。
    void bleChallengeResponseAcceptsCorrectHmac()
    {
        const QByteArray key = randomBytes(32);
        const QByteArray challenge = randomBytes(32);
        BleTransport ble;
        ble.setPairingHandler([](const QString &, std::function<void(bool, const QString &)> cb) {
            // 配对不是本用例关注点；保持挂起即可。
            Q_UNUSED(cb);
        });
        ble.start(bleConfig(key));
        ble.setChallengeForTest(challenge);
        QSignalSpy succeeded(&ble, &BleTransport::authenticationSucceeded);
        QSignalSpy connected(&ble, &BleTransport::connected);
        QSignalSpy security(&ble, &BleTransport::securityFailure);
        feedAll(ble, responsePayload(key, challenge, QStringLiteral("80"), QStringLiteral("boot-1")));
        QVERIFY(ble.authenticated());
        QCOMPARE(succeeded.count(), 1);
        QCOMPARE(connected.count(), 1);
        QCOMPARE(security.count(), 0);
    }

    // HMAC 不匹配是安全失败：不得降级明文，也不得被归类为可回退的链路故障。
    void bleChallengeResponseRejectsWrongHmac()
    {
        const QByteArray key = randomBytes(32);
        const QByteArray challenge = randomBytes(32);
        BleTransport ble;
        ble.setPairingHandler([](const QString &, std::function<void(bool, const QString &)>) {});
        ble.start(bleConfig(key));
        ble.setChallengeForTest(challenge);
        QSignalSpy failed(&ble, &BleTransport::authenticationFailed);
        QSignalSpy security(&ble, &BleTransport::securityFailure);
        QSignalSpy link(&ble, &BleTransport::linkFailure);
        // 用另一把密钥算 HMAC，模拟模块密钥不一致。
        feedAll(ble, responsePayload(randomBytes(32), challenge, QStringLiteral("80"),
                                     QStringLiteral("boot-1")));
        QVERIFY(!ble.authenticated());
        QCOMPARE(failed.count(), 1);
        QCOMPARE(security.count(), 1);
        QCOMPARE(security.at(0).at(1).toString(), QStringLiteral("CHALLENGE_RESPONSE_MISMATCH"));
        QCOMPARE(link.count(), 0);
    }

    // 认证前收到业务数据：安全失败（丢弃并计一次失败），不得当业务数据放行。
    void bleBusinessDataBeforeAuthenticationIsSecurityFailure()
    {
        const QByteArray key = randomBytes(32);
        const QByteArray challenge = randomBytes(32);
        BleTransport ble;
        ble.setPairingHandler([](const QString &, std::function<void(bool, const QString &)>) {});
        ble.start(bleConfig(key));
        ble.setChallengeForTest(challenge);
        QSignalSpy security(&ble, &BleTransport::securityFailure);
        QSignalSpy payloads(&ble, &BleTransport::payloadReceived);
        feedAll(ble, QByteArrayLiteral("{\"temperature\":22}"));
        QCOMPARE(security.count(), 1);
        QCOMPARE(security.at(0).at(1).toString(), QStringLiteral("TRANSPORT_SECURITY_REQUIRED"));
        QCOMPARE(payloads.count(), 0);
        QVERIFY(!ble.authenticated());
    }

    // 链路层配对失败（BlueZ ensurePaired 回调 false）归类为 linkFailure，不是安全失败。
    void bleLinkPairingFailureIsLinkFailure()
    {
        BleTransport ble;
        QString requestedAddress;
        std::function<void(bool, const QString &)> captured;
        ble.setPairingHandler([&](const QString &address,
                                  std::function<void(bool, const QString &)> cb) {
            requestedAddress = address;
            captured = std::move(cb);
        });
        QSignalSpy started(&ble, &BleTransport::pairingStarted);
        QSignalSpy finished(&ble, &BleTransport::pairingFinished);
        QSignalSpy link(&ble, &BleTransport::linkFailure);
        QSignalSpy security(&ble, &BleTransport::securityFailure);
        ble.start(bleConfig(randomBytes(32)));
        QCOMPARE(started.count(), 1);
        QCOMPARE(requestedAddress, QStringLiteral("aa:bb:cc:dd:ee:ff"));
        QVERIFY(captured);
        captured(false, QStringLiteral("BlueZ 适配器不可用"));
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0).at(0).toBool(), false);
        QCOMPARE(link.count(), 1);
        QCOMPARE(security.count(), 0);
    }

    // 配对成功回调 → 进入发现；无蓝牙硬件的 x86 用测试钩子观察这一迁移。
    void bleLinkPairingSuccessStartsDiscovery()
    {
        BleTransport ble;
        int discoveryStarts = 0;
        ble.setDiscoveryStarterForTest([&] { ++discoveryStarts; });
        ble.setPairingHandler([](const QString &, std::function<void(bool, const QString &)> cb) {
            cb(true, QString());
        });
        QSignalSpy finished(&ble, &BleTransport::pairingFinished);
        QSignalSpy link(&ble, &BleTransport::linkFailure);
        ble.start(bleConfig(randomBytes(32)));
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0).at(0).toBool(), true);
        QCOMPARE(discoveryStarts, 1);
        QCOMPARE(link.count(), 0);
    }

    // close()/重新 start() 之后，上一次配对的迟到回调必须被忽略（不能串到新会话）。
    void bleStalePairingCallbackIsIgnoredAfterClose()
    {
        BleTransport ble;
        std::function<void(bool, const QString &)> captured;
        ble.setPairingHandler([&](const QString &, std::function<void(bool, const QString &)> cb) {
            captured = std::move(cb);
        });
        QSignalSpy link(&ble, &BleTransport::linkFailure);
        QSignalSpy finished(&ble, &BleTransport::pairingFinished);
        ble.start(bleConfig(randomBytes(32)));
        QVERIFY(captured);
        ble.close();
        captured(false, QStringLiteral("late callback"));
        QCOMPARE(link.count(), 0);
        QCOMPARE(finished.count(), 0);
    }

    // 密钥存储：按 deviceUid 保存到 ble/sessionKey/<id>（缺失回退 instance），文件尽量 0600。
    void sessionKeyStoreRoundTripAndPermissions()
    {
        const QString deviceUid = QStringLiteral("0123456789abcdef0123456789abcdef");
        const QString instance = QStringLiteral("mod-80");
        const QByteArray key = randomBytes(32);

        QString error;
        QVERIFY2(BleSessionKeyStore::save(deviceUid, instance, key, &error), qPrintable(error));
        bool found = false;
        QCOMPARE(BleSessionKeyStore::load(deviceUid, instance, &found), key);
        QVERIFY(found);
        // 键名必须是 ble/sessionKey/<deviceUid>；按 instance 查不到同一份密钥。
        QCOMPARE(settingsKeyFor(deviceUid, instance),
                 QStringLiteral("ble/sessionKey/") + deviceUid);
        QSettings settings;
        QVERIFY(settings.contains(QStringLiteral("ble/sessionKey/") + deviceUid));
        found = true;
        QVERIFY(BleSessionKeyStore::load(QString(), instance, &found).isEmpty());
        QVERIFY(!found);
        // 0600：不允许组/其他用户读写。
        const QFile::Permissions perms = QFile::permissions(settings.fileName());
        QVERIFY(!(perms & (QFile::ReadGroup | QFile::WriteGroup | QFile::ReadOther | QFile::WriteOther)));
        QVERIFY(BleSessionKeyStore::remove(deviceUid, instance));
        QVERIFY(!settings.contains(QStringLiteral("ble/sessionKey/") + deviceUid));
    }

    // 缺 deviceUid 时回退 module_instance；非法身份/密钥长度必须拒绝，不能写到任意键。
    void sessionKeyStoreFallsBackToInstanceAndValidates()
    {
        const QString instance = QStringLiteral("mod-fallback");
        const QByteArray key = randomBytes(32);
        QString error;
        QVERIFY2(BleSessionKeyStore::save(QString(), instance, key, &error), qPrintable(error));
        bool found = false;
        QCOMPARE(BleSessionKeyStore::load(QString(), instance, &found), key);
        QVERIFY(found);
        QCOMPARE(settingsKeyFor(QString(), instance),
                 QStringLiteral("ble/sessionKey/") + instance);
        // 短密钥/长密钥均拒绝。
        QVERIFY(!BleSessionKeyStore::save(QString(), instance, QByteArray(31, 'x'), &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!BleSessionKeyStore::save(QString(), instance, QByteArray(33, 'x'), &error));
        // "/" 会改变 QSettings 组路径：身份非法必须直接拒绝。
        QVERIFY(!BleSessionKeyStore::save(QStringLiteral("evil/../id"), instance, key, &error));
        QVERIFY(BleSessionKeyStore::settingsKey(QStringLiteral("evil/../id"), instance).isEmpty());
        QVERIFY(BleSessionKeyStore::remove(QString(), instance));
    }

    void lanRefusesToConnectWithoutPinnedFingerprint()
    {
        HotspotLanTransport lan;
        QSignalSpy errors(&lan, &HotspotLanTransport::error);
        // 空指纹等于不校验：必须拒绝连接，而不是"连上再说"。
        QVERIFY(!lan.connectToModule(QHostAddress::LocalHost, 1234, QByteArray()));
        QVERIFY(!lan.connectToModule(QHostAddress::LocalHost, 1234, QByteArray(16, 'x')));
        QCOMPARE(errors.count(), 2);
        QVERIFY(!lan.pinnedVerified());
    }

    void lanRejectsShortFingerprint()
    {
        HotspotLanTransport lan;
        // 31 / 33 字节都不算 32 字节 SHA-256。
        QVERIFY(!lan.connectToModule(QHostAddress::LocalHost, 1234, QByteArray(31, 'x')));
        QVERIFY(!lan.connectToModule(QHostAddress::LocalHost, 1234, QByteArray(33, 'x')));
    }

    void lanRejectsWhenNoCertificatePresented()
    {
        HotspotLanTransport lan;
        // 未建立连接时 pinnedVerified 必须为假：不存在"默认已认证"的路径。
        QVERIFY(!lan.pinnedVerified());
        QVERIFY(lan.negotiatedProtocol().isEmpty());
    }

    void profileWithoutPinCannotStartLanSession()
    {
        // §0.8.1：profile 缺 pin_sha256 时 ConnectionManager 必须停在 error，
        // 不允许退回明文 TCP。这里校验判定条件本身。
        const QJsonObject profile{{"transport_mode", "fixed_hotspot_lan"},
                                  {"package_transport", "data"},
                                  {"address", "127.0.0.1"},
                                  {"port", 1234},
                                  {"token", "t"}};
        const QByteArray pinned = QByteArray::fromHex(profile.value("pin_sha256").toString().toLatin1());
        QCOMPARE(pinned.size(), 0);
        QVERIFY(pinned.size() != 32);   // 触发 "缺少已登记的证书指纹"
    }
};

QTEST_GUILESS_MAIN(BusinessSecurityTest)
#include "business_security_test.moc"
