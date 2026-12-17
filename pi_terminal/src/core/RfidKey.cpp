#include "core/RfidKey.h"

#include "security/uid_index_key.h"

#include <QByteArray>
#include <QString>

namespace RfidKey {

bool buildDeliveryCommand(QJsonObject *command)
{
    if (!command) return false;
    QByteArray key;
    if (!uidIndexKey(&key) || key.size() != 32) {
        key.fill('\0');
        return false;
    }
    const QString keyHex = QString::fromLatin1(key.toHex());
    key.fill('\0');
    if (keyHex.size() != 64) return false;
    // 只构造命令对象；不写日志、不落盘。桥板只接受已认证 PBR 会话里的这条命令。
    *command = QJsonObject{
        {QStringLiteral("command"), QStringLiteral("rfid_key")},
        {QStringLiteral("key"), keyHex},
    };
    return true;
}

QJsonObject clearCommand()
{
    return QJsonObject{{QStringLiteral("command"), QStringLiteral("rfid_key_clear")}};
}

}  // namespace RfidKey
