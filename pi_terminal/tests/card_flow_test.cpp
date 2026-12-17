// T-08 / 报告 §5.1：刷卡只选用户、必须 PIN 登录、UID 不落盘、桥板失联时拒绝。
//
// 新隐私边界：宿主只接收桥板算好的 32 字节 UID 索引（64 位小写 hex），
// 不再接收/派生原始 UID。本测试用独立 HMAC 替身生成"桥板会报的索引"，
// 验证绑卡、匹配、旧 raw 输入拒绝与索引不落盘。
#include "core/SecurityService.h"
#include "security/CardMatcher.h"
#include "security/SessionManager.h"
#include "security/UserDatabase.h"
#include "security/uid_index_key.h"

#include <QCryptographicHash>
#include <QFile>
#include <QMessageAuthenticationCode>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

namespace {
// 独立于生产 deriveUidIndex 的测试替身：用当前 uid_index.key 算出桥板会
// 上报的索引。它就是 f-day1 §3 的 HMAC-SHA256 原式。
QByteArray testBridgeIndex(const QByteArray &rawUid)
{
    if (rawUid.size() != 4 && rawUid.size() != 7 && rawUid.size() != 10) return {};
    QByteArray key;
    if (!uidIndexKey(&key) || key.size() != 32) return {};
    QByteArray message = QByteArrayLiteral("p0-rfid-index-v1");
    message.append(static_cast<char>(rawUid.size()));
    message.append(rawUid);
    return QMessageAuthenticationCode::hash(message, key, QCryptographicHash::Sha256);
}

QString indexHexOf(const QByteArray &rawUid) { return QString::fromLatin1(testBridgeIndex(rawUid).toHex()); }

QString unknownIndexHex() { return QString::fromLatin1(QByteArray(32, '\x5a').toHex()); }
}

class CardFlowTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        // 整机 UID 密钥：真实实现，不是桩。
        QVERIFY(ensureUidIndexKey());
    }

    // 未配对/无归属的卡：不匹配任何用户，也不抛错。
    void unknownCardMatchesNobody()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        qputenv("ORANGE_PI_WORKER_SOCKET", dir.filePath("ipc.sock").toUtf8());

        SecurityService service;
        service.setBridgeAvailable(true);
        const QVariantMap result = service.resolveCard(unknownIndexHex());
        QVERIFY(!result.value(QStringLiteral("matched")).toBool());
        QCOMPARE(result.value(QStringLiteral("error")).toString(), QStringLiteral("NO_MATCH"));
    }

    // 旧 raw UID 输入必须失败关闭：宿主不再有原始 UID 路径。
    void rawUidInputIsRejected()
    {
        SecurityService service;
        service.setBridgeAvailable(true);
        // 旧固件的 4 字节 UID hex（8 位）不是 32 字节索引。
        const QVariantMap raw = service.resolveCard(QStringLiteral("a1b2c3d4"));
        QVERIFY(!raw.value(QStringLiteral("matched")).toBool());
        QCOMPARE(raw.value(QStringLiteral("error")).toString(), QStringLiteral("INVALID_MESSAGE"));
    }

    // 非法索引长度 / 非 hex / 大小写不合规都失败关闭，不能退回明文比较。
    void invalidUidIndexIsRejected()
    {
        SecurityService service;
        service.setBridgeAvailable(true);
        const QString lower = unknownIndexHex();
        for (const QString &bad : {QStringLiteral("aabbcc"), lower.left(62),
                                   lower + QStringLiteral("00"), lower.toUpper(),
                                   QStringLiteral("zz") + lower.mid(2)}) {
            const QVariantMap result = service.resolveCard(bad);
            QVERIFY2(!result.value("matched").toBool(), qPrintable(bad));
            QCOMPARE(result.value("error").toString(), QStringLiteral("INVALID_MESSAGE"));
        }
    }

    // §10.3：桥板失联时位置未知，禁止新的刷卡。
    void bridgeUnavailableBlocksCardReads()
    {
        SecurityService service;
        service.setBridgeAvailable(false);
        const QVariantMap result = service.resolveCard(unknownIndexHex());
        QVERIFY(!result.value(QStringLiteral("matched")).toBool());
        QCOMPARE(result.value(QStringLiteral("error")).toString(),
                 QStringLiteral("POSITION_UNKNOWN"));
    }

    // §5.1：刷卡只回 userId，绝不回传 PIN 或直接建立会话。
    void matchedCardOnlySelectsUser()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // 用独立映射表把一张卡绑到某个用户。索引由测试替身按桥板算法算出。
        const QString mapPath = dir.filePath("uid_map.json");
        security::CardIndex cards(mapPath);
        const QByteArray raw = QByteArray::fromHex("a1b2c3d4");
        const QByteArray index = testBridgeIndex(raw);
        const QString indexHex = indexHexOf(raw);
        QVERIFY(cards.bind(QStringLiteral("user-42"), index));

        QVariantMap result;
        {
            // SecurityService 用自己的 CardIndex，因此这里直接把默认路径也绑一份。
            security::CardIndex defaults;
            QVERIFY(defaults.bind(QStringLiteral("user-42"), index));
            SecurityService service;
            service.setBridgeAvailable(true);
            result = service.resolveCard(indexHex);
            QVERIFY(result.value(QStringLiteral("matched")).toBool());
            QCOMPARE(result.value(QStringLiteral("userId")).toString(), QStringLiteral("user-42"));
            // 不得回传任何密钥材料或原始 UID。
            QVERIFY(!result.contains(QStringLiteral("pin")));
            QVERIFY(!result.contains(QStringLiteral("dbKey")));
            QVERIFY(!result.contains(QStringLiteral("token")));
            QVERIFY(!result.contains(QStringLiteral("uid")));
            QVERIFY(!result.contains(QStringLiteral("uidHex")));
        }
        // 清理默认映射表，避免影响其它用例。
        QFile::remove(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
                      + QStringLiteral("/uid_map.json"));
    }

    // 已绑卡继续可用：数据库存的是同一个 32 字节索引；桥板用同一把密钥
    // 算出的索引能命中既有条目。
    void existingBoundCardStillMatchesBridgeIndex()
    {
        const QByteArray raw = QByteArray::fromHex("11223344556677");   // 7 字节
        const QByteArray index = testBridgeIndex(raw);
        QCOMPARE(index.size(), 32);
        const QString indexHex = indexHexOf(raw);
        security::CardIndex defaults;
        QVERIFY(defaults.bind(QStringLiteral("user-existing"), index));
        QCOMPARE(defaults.findOwner(index).verdict, security::CardMatch::Verdict::Matched);
        QCOMPARE(defaults.findOwner(index).userId, QStringLiteral("user-existing"));

        SecurityService service;
        service.setBridgeAvailable(true);
        const QVariantMap result = service.resolveCard(indexHex);
        QVERIFY(result.value(QStringLiteral("matched")).toBool());
        QCOMPARE(result.value(QStringLiteral("userId")).toString(),
                 QStringLiteral("user-existing"));
        QFile::remove(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
                      + QStringLiteral("/uid_map.json"));
    }

    // raw UID 不得落盘：整机映射表里只能有 HMAC 索引。
    void rawUidIsNotPersisted()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString mapPath = dir.filePath("uid_map.json");
        security::CardIndex cards(mapPath);
        // 7 字节 UID，是合法长度之一。
        const QByteArray raw = QByteArray::fromHex("11223344556677");
        const QByteArray index = testBridgeIndex(raw);
        QVERIFY(cards.bind(QStringLiteral("user-x"), index));

        QFile file(mapPath);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray content = file.readAll();
        file.close();
        QVERIFY2(!content.contains(raw.toHex()), "raw UID must never be stored");
        QVERIFY2(!content.contains(raw.toHex().toUpper()), "raw UID must never be stored");
        // 存的确实是 32 字节索引的 base64。
        QVERIFY2(content.contains(index.toBase64()), "bound entry must store the HMAC index");
    }

    // 绑定/撤销/换绑全流程在纯索引接口下仍然正常。
    void bindRevokeRebindViaIndex()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        security::CardIndex cards(dir.filePath("uid_map.json"));
        const QByteArray index = testBridgeIndex(QByteArray::fromHex("a1b2c3d4"));
        QVERIFY(cards.bind(QStringLiteral("user-a"), index));
        QCOMPARE(cards.findOwner(index).userId, QStringLiteral("user-a"));
        QVERIFY(cards.revoke(QStringLiteral("user-a"), index));
        QCOMPARE(cards.findOwner(index).verdict, security::CardMatch::Verdict::NoMatch);
        // 挂失后可以重新绑定给另一用户。
        QVERIFY(cards.bind(QStringLiteral("user-b"), index));
        QCOMPARE(cards.findOwner(index).userId, QStringLiteral("user-b"));
        const auto bound = cards.boundCards(QStringLiteral("user-b"));
        QCOMPARE(bound.size(), 1);
        QCOMPARE(bound.first().index, index);
    }

    // QML 不携带旧 raw UID 字段名，也不得再依赖原始 UID。
    void qmlCarriesNoRawUidFields()
    {
        QFile file(QStringLiteral(TERMINAL_QML_DIR "/DeviceModuleSettingsPage.qml"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QString text = QString::fromUtf8(file.readAll());
        QVERIFY2(!text.contains(QStringLiteral("rawUidHex")), "QML must not reference raw UID fields");
        QVERIFY2(!text.contains(QStringLiteral("uid_len")), "QML must not reference uid_len");
    }
};

QTEST_GUILESS_MAIN(CardFlowTest)
#include "card_flow_test.moc"
