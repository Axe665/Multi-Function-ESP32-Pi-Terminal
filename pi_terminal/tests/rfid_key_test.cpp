// 桥板 UID 索引密钥下发的命令构造：
//   - 命令只含 64 位小写 hex 密钥，来源是宿主 uid_index.key；
//   - 构造过程不把密钥写进日志；
//   - 清除命令不带密钥字段。
#include "core/RfidKey.h"
#include "security/uid_index_key.h"

#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStringList>
#include <QtTest>

namespace {
QStringList g_capturedMessages;
void captureMessages(QtMsgType, const QMessageLogContext &, const QString &message)
{
    g_capturedMessages.append(message);
}
}  // namespace

class RfidKeyTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QVERIFY(ensureUidIndexKey());
    }

    void buildsDeliveryCommandFromKeyFile()
    {
        QByteArray key;
        QVERIFY(uidIndexKey(&key));
        QCOMPARE(key.size(), 32);
        QJsonObject command;
        QVERIFY(RfidKey::buildDeliveryCommand(&command));
        QCOMPARE(command.value(QStringLiteral("command")).toString(), QStringLiteral("rfid_key"));
        const QString hex = command.value(QStringLiteral("key")).toString();
        QCOMPARE(hex, QString::fromLatin1(key.toHex()));
        QVERIFY(QRegularExpression(QStringLiteral("^[0-9a-f]{64}$")).match(hex).hasMatch());
        key.fill('\0');
    }

    void commandDoesNotLeakKeyToLogs()
    {
        QByteArray key;
        QVERIFY(uidIndexKey(&key));
        const QString keyHex = QString::fromLatin1(key.toHex());
        key.fill('\0');

        g_capturedMessages.clear();
        QtMessageHandler previous = qInstallMessageHandler(captureMessages);
        QJsonObject command;
        const bool built = RfidKey::buildDeliveryCommand(&command);
        qInstallMessageHandler(previous);
        QVERIFY(built);
        QVERIFY2(g_capturedMessages.isEmpty(), "building the key command must not log");
        for (const QString &message : g_capturedMessages)
            QVERIFY2(!message.contains(keyHex), "key hex must never appear in a log message");
        // 命令对象里必须只有协议字段，不夹带额外诊断信息。
        QCOMPARE(command.keys().size(), 2);
        QVERIFY(!command.contains(QStringLiteral("rawUid")));
        QVERIFY(!command.contains(QStringLiteral("uid")));
    }

    void clearCommandCarriesNoKey()
    {
        const QJsonObject command = RfidKey::clearCommand();
        QCOMPARE(command.value(QStringLiteral("command")).toString(),
                 QStringLiteral("rfid_key_clear"));
        QVERIFY(!command.contains(QStringLiteral("key")));
        QCOMPARE(command.keys().size(), 1);
    }
};

QTEST_GUILESS_MAIN(RfidKeyTest)
#include "rfid_key_test.moc"
