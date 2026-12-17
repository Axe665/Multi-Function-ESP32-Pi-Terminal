#pragma once

#include <QByteArray>
#include <QFile>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSettings>
#include <QString>

// BLE 会话密钥的宿主侧本机存储（docs/design/module-ble-transport.md §3.1）。
//
// - 按设备身份（deviceUid；缺失时用 module_instance）保存；
// - 写入本机 QSettings，键 ble/sessionKey/<id>，值只在内存与 QSettings 里，
//   绝不进日志/卡片/信号；
// - 文件权限尽量收紧到 0600（QSettings 的 ini 文件默认由 Qt 以 0600 创建，
//   写出后再显式设一次权限兜底）；
// - 只接受安全字符的 id，避免“/”把 QSettings 键变成任意组路径。
//
// 头文件实现（header-only）：不引入新的 .cpp 目标，方便现有测试直接包含，
// 不需要改 CMake。
class BleSessionKeyStore final {
public:
    static constexpr int kKeyBytes = 32;

    // 设备身份 → QSettings 键。非法/空 id 返回空串。
    static QString settingsKey(const QString &deviceUid, const QString &instance)
    {
        const QString id = identityOf(deviceUid, instance);
        if (id.isEmpty()) return {};
        return QStringLiteral("ble/sessionKey/") + id;
    }

    static QString identityOf(const QString &deviceUid, const QString &instance)
    {
        // deviceUid 优先；空时回退实例名。
        const QString id = !deviceUid.isEmpty() ? deviceUid : instance;
        static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9_-]{1,64}$"));
        return pattern.match(id).hasMatch() ? id : QString();
    }

    // 读取 32 字节会话密钥。无密钥/长度非法/键非法时返回空并置 *found=false。
    static QByteArray load(const QString &deviceUid, const QString &instance, bool *found = nullptr)
    {
        if (found) *found = false;
        const QString key = settingsKey(deviceUid, instance);
        if (key.isEmpty()) return {};
        QSettings settings;
        if (!settings.contains(key)) return {};
        const QString encoded = settings.value(key).toString();
        const QByteArray raw = QByteArray::fromBase64(encoded.toLatin1(),
                                                      QByteArray::AbortOnBase64DecodingErrors);
        if (raw.size() != kKeyBytes) {
            // 长度不对等价于没有可用密钥，不在这里删除（避免并发/误读时静默丢档）。
            return {};
        }
        if (found) *found = true;
        return raw;
    }

    // 保存 32 字节会话密钥。密钥不进日志/错误文本。
    static bool save(const QString &deviceUid, const QString &instance, const QByteArray &key,
                     QString *error = nullptr)
    {
        if (key.size() != kKeyBytes) {
            if (error) *error = QStringLiteral("BLE 会话密钥长度必须为 32 字节");
            return false;
        }
        const QString keyName = settingsKey(deviceUid, instance);
        if (keyName.isEmpty()) {
            if (error) *error = QStringLiteral("BLE 会话密钥存储身份非法");
            return false;
        }
        QSettings settings;
        settings.setValue(keyName, QString::fromLatin1(key.toBase64()));
        settings.sync();
        if (settings.status() != QSettings::NoError) {
            if (error) *error = QStringLiteral("BLE 会话密钥写入失败");
            return false;
        }
        // 尽量 0600：只允许属主读写。QSettings 正常已按 0600 建文件，这里显式兜底。
        const QString path = settings.fileName();
        if (!path.isEmpty() && QFile::exists(path))
            QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
        return true;
    }

    static bool remove(const QString &deviceUid, const QString &instance)
    {
        const QString key = settingsKey(deviceUid, instance);
        if (key.isEmpty()) return false;
        QSettings settings;
        const bool existed = settings.contains(key);
        settings.remove(key);
        settings.sync();
        return existed;
    }

    // 生成 32 字节随机会话密钥（宿主侧 ble_pair 下发用）。
    static QByteArray generateKey()
    {
        QByteArray key(kKeyBytes, Qt::Uninitialized);
        for (int i = 0; i < key.size(); ++i)
            key[i] = static_cast<char>(QRandomGenerator::system()->bounded(256));
        return key;
    }
};
