#pragma once

#include <QByteArray>
#include <QSslCertificate>
#include <QString>

namespace hypervisor {

// 设备级假名身份（方案 §4.2 / §8.2）：
//   subject = HMAC-SHA256(device_salt, userId)[0:8]   → 16 hex（64-bit，方案 §0.2-15）
//   device_salt 每设备独立、0600、首次启动生成、不随导出、不烘焙进镜像。
//
// 目录优先级：显式 --state-dir > ORANGE_PI_HV_STATE_DIR > XDG state/orange-pi-terminal。
// 系统级部署由 systemd StateDirectory 给 /var/lib/orange-pi-terminal。
class DeviceIdentity {
public:
    // 读取或生成 32 字节 salt。失败时 valid()==false，error 给原因。
    bool loadOrCreate(const QString &stateDir, QString *error = nullptr);

    bool valid() const { return salt_.size() == 32; }
    QString saltPath() const { return saltPath_; }
    QString stateDir() const { return stateDir_; }

    // 16 hex（HMAC 前 8 字节 / 64-bit，方案 §4.2）。userId 为空返回空串。
    QString subjectFor(const QString &userId) const;
    // 供 hello 签名预留；不对外暴露 salt 本身。
    QByteArray deviceKey() const;
    // 方案 §4.2：analytics.db 的 SQLCipher 密钥（32 字节），由 device_salt 派生。
    QByteArray analyticsKey() const;
    // 方案 §4.1：hello 签名密钥要能被宿主读取；派生值写成 0640 的 device-key 文件。
    QString deviceKeyPath() const;
    bool writeDeviceKeyFile(QString *error = nullptr);
    static QByteArray readDeviceKeyFile(const QString &path, QString *error = nullptr);

    // 方案 §4.1：sig = HMAC-SHA256(device_key, "session|uid|exp")，小写 hex。
    static QString signHello(const QByteArray &deviceKey, const QString &session,
                             const QString &uid, qint64 exp);
    // 常量时间比较；deviceKey 为空或 sig 格式不对时返回 false。
    static bool verifyHello(const QByteArray &deviceKey, const QString &session,
                            const QString &uid, qint64 exp, const QString &sig);

    static QString defaultStateDir();
    // 方案 §8.4：证书固定。pin 为 SHA256 hex（可带冒号）；
    // 空 pin 一律返回 false，是否退回 CA 校验由调用方显式判定（不再静默放行）。
    static bool certificateMatchesPin(const QSslCertificate &cert, const QString &pin);

private:
    QByteArray salt_;
    QString saltPath_;
    QString stateDir_;
};

}  // namespace hypervisor
