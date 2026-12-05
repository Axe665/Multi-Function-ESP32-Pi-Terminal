#include "security/uid_index_key.h"

// 威胁模型：同 UID 的进程可读（0600 只隔离其他用户）。它必须在登录前可用
// （刷卡识别用户、锁屏页状态检查），所以不能用用户 PIN 派生的 KEK 封装；
// 宿主进程也读不到 root 0600 的 device-salt。可行的加固只有：
//   1) 生成即以 0600 创建，避免 umask 窗口；
//   2) 纳入备份/恢复（丢失会导致已绑定卡片全部失效，需要重新绑定）；
//   3) 不导出、不进日志。
//
// 备份约束：uid_index.key 是**密钥**不是可再生成的缓存。做整机备份时必须连同
// AppConfigLocation 一起备份并保持 0600；只备份用户库、漏掉这个文件，恢复后
// 所有已绑定卡片都会失配（索引是 HMAC(uid_index.key, uid|域标签) 算出来的，
// 无法从卡片反推），只能逐张重新绑定。

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>



namespace {

constexpr int kKeyBytes = 32;

QString keyPath() {
    // AppConfigLocation，不是 AppLocalDataLocation（后者是模块可读目录）。
    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
        + QStringLiteral("/uid_index.key");
}

bool readKey(const QString &path, QByteArray *out) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const QByteArray raw = file.read(kKeyBytes + 1);
    file.close();
    // 长度必须精确；截断或超长都视为损坏，不猜测修复。
    if (raw.size() != kKeyBytes) return false;
    *out = raw;
    return true;
}

bool writeKey(const QString &path, const QByteArray &key) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    // 失败关闭：setPermissions 失败就放弃，不落一个权限不明的密钥。
    if (!file.open(QIODevice::WriteOnly)) return false;
    // QSaveFile 是先写同目录临时文件、再 rename 覆盖：临时文件由 Qt 以 0600 创建，
    // setPermissions 在 commit 前把最终权限钉在临时文件的 inode 上，rename 不改权限。
    // 所以不存在「按 umask 创建、再 chmod 收紧」的那段可读窗口。
    if (!file.setPermissions(QFile::ReadOwner | QFile::WriteOwner)) return false;
    if (file.write(key) != key.size()) {
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) return false;
    return QFileInfo(path).size() == kKeyBytes;
}

bool newKey(QByteArray *out) {
    out->resize(kKeyBytes);
    for (int i = 0; i < kKeyBytes; ++i) {
        (*out)[i] = static_cast<char>(QRandomGenerator::system()->bounded(256));
    }
    return true;
}

}  // namespace

bool uidIndexKey(QByteArray *out32) {
    if (!out32) return false;
    // 缺失时失败关闭：调用方据此返回空，不得退回明文 UID 比较。
    return readKey(keyPath(), out32);
}

bool uidIndexKeyPresent() {
    // 只 stat、不读内容：存在且长度精确才算就绪。
    // 「文件在但 uidIndexKey() 失败」= 内容损坏或权限不足，由调用方按损坏处理。
    const QFileInfo info(keyPath());
    return info.exists() && info.isFile() && info.size() == kKeyBytes;
}

bool ensureUidIndexKey() {
    QByteArray existing;
    if (readKey(keyPath(), &existing)) {
        existing.fill('\0');
        return true;
    }
    // 缺失或损坏（长度不对）都重新生成：原行为保留，不在这里升级成「损坏即拒绝」——
    // 那会让一台密钥文件被截断的机器永远起不了绑卡流程，需要人工删文件才能恢复。
    QByteArray key;
    if (!newKey(&key)) return false;
    const bool ok = writeKey(keyPath(), key);
    key.fill('\0');
    return ok;
}

bool rotateUidIndexKey() {
    QByteArray key;
    if (!newKey(&key)) return false;
    const bool ok = writeKey(keyPath(), key);
    key.fill('\0');
    return ok;
}


