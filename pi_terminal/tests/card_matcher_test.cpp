// D8b Z 侧：卡匹配、绑卡、挂失、30 秒单次窗口。
// 宿主只接收桥板算好的 32 字节 UID 索引；测试用独立 HMAC 替身生成索引，
// 验证匹配/绑定/撤销/重绑逻辑，不依赖生产原始 UID 路径。
#include "security/CardMatcher.h"
#include "security/UserDatabase.h"
#include "security/uid_index_key.h"

#include <QCryptographicHash>
#include <QDir>
#include <QMessageAuthenticationCode>
#include <QTemporaryDir>
#include <QtTest>

using namespace security;

namespace {

// 与 F-REVIEW-2 §5.3.2 DR-14 描述一致的派生，仅用于测试生成"桥板会报的索引"。
QByteArray testDerive(const QByteArray &rawUid) {
    if (rawUid.size() != 4 && rawUid.size() != 7 && rawUid.size() != 10) return {};
    QByteArray key;
    if (!uidIndexKey(&key) || key.size() != 32) return {};   // 密钥不可用 → 失败关闭
    QByteArray message = QByteArrayLiteral("p0-rfid-index-v1");
    message.append(static_cast<char>(rawUid.size()));
    message.append(rawUid);
    return QMessageAuthenticationCode::hash(message, key, QCryptographicHash::Sha256);
}

const QByteArray kRawA = QByteArray::fromHex("a1b2c3d4");
const QByteArray kRawB = QByteArray::fromHex("11223344556677");   // 7 字节

}  // namespace

class CardMatcherTest : public QObject {
    Q_OBJECT

private:
    QTemporaryDir dir_;
    QString root_() const { return dir_.filePath("users"); }
    QByteArray keyA_{QByteArray(32, 'a')};
    QByteArray keyB_{QByteArray(32, 'b')};

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        QStandardPaths::setTestModeEnabled(true);
        // 准备整机 UID 密钥（真实实现，不是桩）。
        QVERIFY(ensureUidIndexKey());
    }

    void init() {
        QDir(root_()).removeRecursively();
        QFile::remove(mapPath_());
    }

    QString mapPath_() const { return dir_.filePath("uid_map.json"); }

    void derivesOnlyForValidLengths() {
        QCOMPARE(testDerive(QByteArray::fromHex("aabbcc")).size(), 0);          // 3 字节非法
        QCOMPARE(testDerive(kRawA).size(), 32);                                 // 4 字节
        QCOMPARE(testDerive(kRawB).size(), 32);                                 // 7 字节
        QCOMPARE(testDerive(QByteArray(10, '\x01')).size(), 32);                // 10 字节
    }

    void missingKeyFailsClosed() {
        // 密钥不可用时派生必须返回空，整条路径失败关闭。
        QByteArray saved;
        QVERIFY(uidIndexKey(&saved));
        const QString path = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
            + QStringLiteral("/uid_index.key");
        QVERIFY(QFile::rename(path, path + ".bak"));
        QCOMPARE(testDerive(kRawA).size(), 0);
        QVERIFY(QFile::rename(path + ".bak", path));
    }

    void unmatchedCardReturnsNoMatch() {
        CardIndex matcher(mapPath_());
        // 映射表里没有这张卡的索引。
        const CardMatch match = matcher.findOwner(testDerive(kRawA));
        QCOMPARE(match.verdict, CardMatch::Verdict::NoMatch);
        QVERIFY(match.userId.isEmpty());
    }

    void boundCardMatchesItsOwner() {
        CardIndex matcher(mapPath_());
        QVERIFY(matcher.bind(QStringLiteral("userB"), testDerive(kRawA)));

        // 关键：未登录、没有任何 DB key 也能选出用户（R-02 死锁已解除）。
        const CardMatch match = matcher.findOwner(testDerive(kRawA));
        QCOMPARE(match.verdict, CardMatch::Verdict::Matched);
        QCOMPARE(match.userId, QStringLiteral("userB"));
    }

    void revokedCardNoLongerMatches() {
        CardIndex matcher(mapPath_());
        const QByteArray index = testDerive(kRawA);
        QVERIFY(matcher.bind(QStringLiteral("userA"), index));
        QVERIFY(matcher.revoke(QStringLiteral("userA"), index));

        const CardMatch match = matcher.findOwner(index);
        QCOMPARE(match.verdict, CardMatch::Verdict::NoMatch);
    }

    void invalidUidIndexIsRejected() {
        CardIndex matcher(mapPath_());
        // 旧 raw UID 长度（4/7/10 字节）不再是索引输入；只接受 32 字节索引。
        for (int length : {3, 4, 7, 10, 16, 31, 33}) {
            const QByteArray bad(length, '\x01');
            QCOMPARE(matcher.findOwner(bad).verdict, CardMatch::Verdict::IndexRejected);
            QVERIFY(!matcher.bind(QStringLiteral("userA"), bad));
            QVERIFY(!matcher.revoke(QStringLiteral("userA"), bad));
        }
    }

    void hexCaseDoesNotMatterBecauseIndexBytesAreUsed() {
        // 同一张卡以不同大小写 hex 文本输入，解成同一串原始字节后由桥板算出的
        // 索引相同；宿主只比较 32 字节索引本身。
        CardIndex matcher(mapPath_());
        const QByteArray upper = QByteArray::fromHex("A1B2C3D4");
        const QByteArray lower = QByteArray::fromHex("a1b2c3d4");
        QCOMPARE(testDerive(upper), testDerive(lower));
        QVERIFY(matcher.bind(QStringLiteral("userA"), testDerive(upper)));
        const CardMatch match = matcher.findOwner(testDerive(lower));
        QCOMPARE(match.verdict, CardMatch::Verdict::Matched);
        QCOMPARE(match.userId, QStringLiteral("userA"));
    }

    void cardBoundToOthersCannotBeRebound() {
        // 已绑他人的卡必须拒绝，不能靠一次 bind 抢走归属。
        CardIndex matcher(mapPath_());
        QVERIFY(matcher.bind(QStringLiteral("userA"), testDerive(kRawA)));
        QVERIFY(!matcher.bind(QStringLiteral("userB"), testDerive(kRawA)));
        QCOMPARE(matcher.findOwner(testDerive(kRawA)).userId, QStringLiteral("userA"));

        // 原用户挂失后才可以重新绑给他人。
        QVERIFY(matcher.revoke(QStringLiteral("userA"), testDerive(kRawA)));
        QVERIFY(matcher.bind(QStringLiteral("userB"), testDerive(kRawA)));
        QCOMPARE(matcher.findOwner(testDerive(kRawA)).userId, QStringLiteral("userB"));
    }

    void revokeAllClearsEveryCardOfUser() {
        CardIndex matcher(mapPath_());
        QVERIFY(matcher.bind(QStringLiteral("userA"), testDerive(kRawA)));
        QVERIFY(matcher.bind(QStringLiteral("userA"), testDerive(kRawB)));
        QCOMPARE(matcher.revokeAll(QStringLiteral("userA")), 2);
        QCOMPARE(matcher.findOwner(testDerive(kRawA)).verdict, CardMatch::Verdict::NoMatch);
        QCOMPARE(matcher.findOwner(testDerive(kRawB)).verdict, CardMatch::Verdict::NoMatch);
    }

    void removeUserDeletesAllEntries() {
        CardIndex matcher(mapPath_());
        QVERIFY(matcher.bind(QStringLiteral("userA"), testDerive(kRawA)));
        QVERIFY(matcher.bind(QStringLiteral("userB"), testDerive(kRawB)));

        QCOMPARE(matcher.removeUser(QStringLiteral("userA")), 1);
        QCOMPARE(matcher.findOwner(testDerive(kRawA)).verdict, CardMatch::Verdict::NoMatch);
        QVERIFY(matcher.boundCards(QStringLiteral("userA")).isEmpty());
        QCOMPARE(matcher.findOwner(testDerive(kRawB)).userId, QStringLiteral("userB"));
        // 再删一次不存在的用户不写文件、不报错。
        QCOMPARE(matcher.removeUser(QStringLiteral("userA")), 0);
    }

    void boundCardsExposeIndexNotRawUid() {
        CardIndex matcher(mapPath_());
        QVERIFY(matcher.bind(QStringLiteral("userA"), testDerive(kRawA)));
        const auto bound = matcher.boundCards(QStringLiteral("userA"));
        QCOMPARE(bound.size(), 1);
        QCOMPARE(bound.first().index.size(), 32);
        QCOMPARE(bound.first().index, testDerive(kRawA));
        QVERIFY(bound.first().index != kRawA);
    }

    void mapFileIsOwnerOnly() {
        CardIndex matcher(mapPath_());
        QVERIFY(matcher.bind(QStringLiteral("userA"), testDerive(kRawA)));
        const QFile::Permissions permissions = QFile(mapPath_()).permissions();
        QVERIFY(permissions.testFlag(QFile::ReadOwner));
        QVERIFY(permissions.testFlag(QFile::WriteOwner));
        QVERIFY(!permissions.testFlag(QFile::ReadGroup));
        QVERIFY(!permissions.testFlag(QFile::ReadOther));
    }

    void bindingWindowIsSingleUse() {
        CardBindingWindow window;
        const qint64 now = 1000000;
        QVERIFY(!window.isOpen(now));
        window.open(now);
        QVERIFY(window.isOpen(now + 1000));
        // 单次：消费一次后立即关闭。
        QVERIFY(window.consume(now + 1000));
        QVERIFY(!window.isOpen(now + 1001));
        QVERIFY(!window.consume(now + 1002));
    }

    void bindingWindowExpiresAfter30s() {
        CardBindingWindow window;
        const qint64 now = 2000000;
        window.open(now);
        QVERIFY(!window.isOpen(now + 30001));
        QVERIFY(!window.consume(now + 30001));
    }
};

QTEST_GUILESS_MAIN(CardMatcherTest)
#include "card_matcher_test.moc"

using namespace security;
