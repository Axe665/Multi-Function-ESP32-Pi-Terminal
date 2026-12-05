#include "hypervisor/HypervisorIdentity.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>

#include <grp.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/hmac.h>

namespace hypervisor {

namespace {

constexpr int kSaltBytes = 32;

QByteArray hmacSha256(const QByteArray &key, const QByteArray &data)
{
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    if (!HMAC(EVP_sha256(), key.constData(), key.size(),
              reinterpret_cast<const unsigned char *>(data.constData()),
              static_cast<size_t>(data.size()), out, &length)) {
        return {};
    }
    return QByteArray(reinterpret_cast<const char *>(out), static_cast<int>(length));
}

// 方案 §8.4「证书固定」：pin/token 一类安全值必须常量时间比较，
// 不能让按字节提前返回把匹配前缀通过响应时间泄露出去。
// 长度不同直接返回 false —— 长度本身是公开的（pin 固定 64 hex）。
bool constantTimeEquals(const QByteArray &left, const QByteArray &right)
{
    if (left.size() != right.size()) return false;
    unsigned char diff = 0;
    for (int i = 0; i < left.size(); ++i) {
        diff = static_cast<unsigned char>(diff
            | static_cast<unsigned char>(left.at(i) ^ right.at(i)));
    }
    return diff == 0;
}

}  // namespace

bool DeviceIdentity::certificateMatchesPin(const QSslCertificate &cert, const QString &pin)
{
    QString normalized = pin.trimmed().toLower();
    normalized.remove(QLatin1Char(':'));
    normalized.remove(QLatin1Char(' '));
    // 方案 §8.4：未配置 pin 不再无条件放行。原实现返回 true，等于把「证书固定」
    // 降级成「什么都不校」；现在由调用方显式决定「pin 空但已配置 CA 才可退回
    // CA 校验」，两者都缺则拒绝（见 MqttClient::connectToBroker）。
    if (normalized.isEmpty()) return false;
    if (cert.isNull()) return false;
    const QByteArray digest = cert.digest(QCryptographicHash::Sha256).toHex();
    return constantTimeEquals(digest, normalized.toLatin1());
}

QString DeviceIdentity::defaultStateDir()
{
    const QString override = qEnvironmentVariable("ORANGE_PI_HV_STATE_DIR").trimmed();
    if (!override.isEmpty()) return override;
    // systemd 的 StateDirectory= 会注入 STATE_DIRECTORY（已是完整路径）。守护进程以
    // root 运行且单元里有 ProtectHome=yes，HOME 为空，按 XDG 推导会落到
    // "/.local/state"（实测日志：cannot create state dir: //.local/state/...）。
    const QString systemdState = qEnvironmentVariable("STATE_DIRECTORY").trimmed();
    if (!systemdState.isEmpty())
        return systemdState.split(QLatin1Char(':'), Qt::SkipEmptyParts).first();
    // Qt 6.5 没有 GenericStateLocation；直接按 XDG 规范取 XDG_STATE_HOME。
    QString state = qEnvironmentVariable("XDG_STATE_HOME").trimmed();
    if (state.isEmpty()) state = QDir::homePath() + QStringLiteral("/.local/state");
    return state + QStringLiteral("/orange-pi-terminal");
}

bool DeviceIdentity::loadOrCreate(const QString &stateDir, QString *error)
{
    salt_.clear();
    saltPath_.clear();
    stateDir_ = stateDir.isEmpty() ? defaultStateDir() : stateDir;
    if (error) error->clear();

    if (!QDir().mkpath(stateDir_)) {
        if (error) *error = QStringLiteral("cannot create state dir: %1").arg(stateDir_);
        return false;
    }
    const QString path = stateDir_ + QStringLiteral("/device-salt");
    saltPath_ = path;

    QFile file(path);
    if (file.exists()) {
        if (!file.open(QIODevice::ReadOnly)) {
            if (error) *error = QStringLiteral("cannot read device-salt");
            return false;
        }
        const QByteArray raw = file.readAll();
        file.close();
        if (raw.size() != kSaltBytes) {
            if (error) *error = QStringLiteral("device-salt has wrong size");
            return false;
        }
        salt_ = raw;
        return true;
    }

    QByteArray fresh(kSaltBytes, Qt::Uninitialized);
    for (int i = 0; i < kSaltBytes; ++i)
        fresh[i] = static_cast<char>(QRandomGenerator::system()->bounded(256));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = QStringLiteral("cannot create device-salt");
        return false;
    }
    file.write(fresh);
    file.close();
    // 0600：salt 不是用户秘密，但泄露会削弱假名不可逆性。
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    salt_ = fresh;
    return true;
}

QString DeviceIdentity::subjectFor(const QString &userId) const
{
    if (!valid() || userId.isEmpty()) return {};
    // 方案 §4.2/§8.2：HMAC-SHA256(device_salt, userId)[0:8]，8 字节 → 16 hex（64-bit）。
    const QByteArray digest = hmacSha256(salt_, userId.toUtf8());
    if (digest.size() < 8) return {};
    return QString::fromLatin1(digest.left(8).toHex());
}

QByteArray DeviceIdentity::deviceKey() const
{
    if (!valid()) return {};
    return hmacSha256(salt_, QByteArrayLiteral("orpi-hv-device-key-v1"));
}

QByteArray DeviceIdentity::analyticsKey() const
{
    if (!valid()) return {};
    return hmacSha256(salt_, QByteArrayLiteral("orpi-hv-analytics-key-v1"));
}

QString DeviceIdentity::deviceKeyPath() const
{
    return stateDir_.isEmpty() ? QString() : stateDir_ + QStringLiteral("/device-key");
}

bool DeviceIdentity::writeDeviceKeyFile(QString *error)
{
    if (!valid()) {
        if (error) *error = QStringLiteral("device-salt unavailable");
        return false;
    }
    const QString path = deviceKeyPath();
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = QStringLiteral("cannot write device-key");
        return false;
    }
    file.write(deviceKey().toHex());
    file.close();
    // 0640：宿主（普通用户）要读它来签 hello，必须能被 mt-hypervisor 组读取；
    // 与 packaging/install-hypervisord-system.sh:28 的 root:mt-hypervisor 0640 一致。
    // 方案 §0.1-15 的「密钥不落盘」指用户库密钥；device-key 是 HV 派生身份，
    // 例外口径见 docs/devdocs/125。
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                    | QFileDevice::ReadGroup);
    // 系统级：交给 mt-hypervisor 组读取（旧 orpi-hypervisor 组兼容）。
    if (::getuid() == 0) {
        const struct group *entry = ::getgrnam("mt-hypervisor");
        if (!entry) entry = ::getgrnam("orpi-hypervisor");
        if (entry)
            ::chown(path.toUtf8().constData(), 0, entry->gr_gid);
    }
    return true;
}

QByteArray DeviceIdentity::readDeviceKeyFile(const QString &path, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("cannot read device-key");
        return {};
    }
    const QByteArray hex = file.readAll().trimmed();
    if (hex.size() != 64) {
        if (error) *error = QStringLiteral("device-key has wrong size");
        return {};
    }
    const QByteArray key = QByteArray::fromHex(hex);
    if (key.size() != 32) {
        if (error) *error = QStringLiteral("device-key is not 32 bytes");
        return {};
    }
    return key;
}

QString DeviceIdentity::signHello(const QByteArray &deviceKey, const QString &session,
                                  const QString &uid, qint64 exp)
{
    if (deviceKey.isEmpty() || session.isEmpty() || uid.isEmpty() || exp <= 0) return {};
    const QByteArray message =
        session.toUtf8() + '|' + uid.toUtf8() + '|' + QByteArray::number(exp);
    const QByteArray digest = hmacSha256(deviceKey, message);
    if (digest.size() != 32) return {};
    return QString::fromLatin1(digest.toHex());
}

bool DeviceIdentity::verifyHello(const QByteArray &deviceKey, const QString &session,
                                 const QString &uid, qint64 exp, const QString &sig)
{
    if (sig.size() != 64) return false;
    const QString expected = signHello(deviceKey, session, uid, exp);
    if (expected.isEmpty() || expected.size() != sig.size()) return false;
    // 方案 §8.4：常量时间比较，避免按字节提前返回泄露前缀。
    return constantTimeEquals(expected.toLatin1(), sig.toLower().toLatin1());
}

}  // namespace hypervisor
