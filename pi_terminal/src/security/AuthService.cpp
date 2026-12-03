#include "security/AuthService.h"

#include "security/KeyWrap.h"
#include "security/PinPolicy.h"
#include "security/UserService.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

namespace security {


namespace {

QString defaultLockPath() {
    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
        + QStringLiteral("/auth_locks.json");
}

qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }

}  // namespace

AuthService::AuthService(UserService &users, QString lockStatePath)
    : users_(users)
    , lockStatePath_(lockStatePath.isEmpty() ? defaultLockPath() : std::move(lockStatePath)) {}

AuthService::LockState AuthService::lockFor(const QString &userId) const {
    QFile file(lockStatePath_);
    if (!file.open(QIODevice::ReadOnly)) return {};
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    const QJsonObject entry = root.value("locks").toObject().value(userId).toObject();
    LockState state;
    state.failures = entry.value("failures").toInt();
    state.lockedUntilMs = static_cast<qint64>(entry.value("locked_until_ms").toDouble());
    state.recoveryFailures = entry.value("recovery_failures").toInt();
    state.recoveryLockedUntilMs =
        static_cast<qint64>(entry.value("recovery_locked_until_ms").toDouble());
    return state;
}

void AuthService::storeLock(const QString &userId, const LockState &state) {
    QJsonObject root;
    QFile file(lockStatePath_);
    if (file.open(QIODevice::ReadOnly)) root = QJsonDocument::fromJson(file.readAll()).object();
    file.close();

    QJsonObject locks = root.value("locks").toObject();
    if (state.failures == 0 && state.lockedUntilMs == 0
        && state.recoveryFailures == 0 && state.recoveryLockedUntilMs == 0)
        locks.remove(userId);
    else locks[userId] = QJsonObject{
        {"failures", state.failures},
        {"locked_until_ms", static_cast<double>(state.lockedUntilMs)},
        {"recovery_failures", state.recoveryFailures},
        {"recovery_locked_until_ms", static_cast<double>(state.recoveryLockedUntilMs)}};
    const QJsonDocument document(QJsonObject{{"schema", "p0-auth-locks-v1"}, {"locks", locks}});

    QDir().mkpath(QFileInfo(lockStatePath_).absolutePath());
    QSaveFile out(lockStatePath_);
    if (!out.open(QIODevice::WriteOnly)) return;
    if (!out.setPermissions(QFile::ReadOwner | QFile::WriteOwner)) return;
    if (out.write(document.toJson(QJsonDocument::Compact)) < 0) { out.cancelWriting(); return; }
    out.commit();
    QFile::setPermissions(lockStatePath_, QFile::ReadOwner | QFile::WriteOwner);
}

bool AuthService::clearLockState(const QString &userId) {
    if (userId.isEmpty()) return false;
    storeLock(userId, LockState{});
    return true;
}

bool AuthService::terminalRateLimited(qint64 now) const {
    // 语义是「距上次认证**结束**不足 1 秒」。只看开始时间的话，
    // PBKDF2 本身要 760ms，紧接着的第二次调用总会被判为超时后放行。
    return lastAttemptMs_ != 0 && now - lastAttemptMs_ < PinPolicy::kTerminalMinIntervalMs;
}

bool AuthService::beginVerify(const QString &userId, const QString &pin, KdfParams *params, Result *early) {
    const qint64 start = nowMs();
    if (terminalRateLimited(start)) {
        *early = {AuthResult::RateLimited, PinPolicy::kTerminalMinIntervalMs, {}, {}, false};
        return false;
    }
    UserRecord record;
    const bool found = users_.lookup(userId, &record);
    LockState state = found ? lockFor(userId) : LockState{};
    if (found && state.lockedUntilMs > start) {
        lastAttemptMs_ = qMax(start, nowMs());
        *early = {AuthResult::RateLimited, static_cast<int>(state.lockedUntilMs - start), {}, {}, false};
        return false;
    }
    // 账号不存在与 PIN 错误返回同一个 code，不泄漏存在性。
    if (!found || record.disabled || !PinPolicy::validPin(pin)) {
        if (found) {
            ++state.failures;
            if (state.failures >= PinPolicy::kMaxAccountFailures)
                state.lockedUntilMs = nowMs() + PinPolicy::kAccountLockMs;
            storeLock(userId, state);
        }
        lastAttemptMs_ = qMax(start, nowMs());
        *early = {AuthResult::AuthFailed, 0, {}, {}, false};
        return false;
    }
    params->salt = record.salt;
    params->iterations = PinPolicy::effectiveIterations(record.iterations);
    lastAttemptMs_ = qMax(start, nowMs());
    return true;
}

AuthService::Result AuthService::finishVerify(const QString &userId, const QByteArray &kek) {
    UserRecord record;
    if (!users_.lookup(userId, &record) || record.disabled || kek.size() != 32)
        return {AuthResult::AuthFailed, 0, {}, {}, false};

    LockState state = lockFor(userId);
    if (!PinPolicy::verifyMatches(record.verifier, kek)) {
        ++state.failures;
        if (state.failures >= PinPolicy::kMaxAccountFailures)
            state.lockedUntilMs = nowMs() + PinPolicy::kAccountLockMs;
        storeLock(userId, state);
        return {AuthResult::AuthFailed, 0, {}, {}, false};
    }
    const QByteArray dbKey = KeyWrap::open(kek, record.wrappedDbKey, record.dbKeyNonce);
    if (dbKey.isEmpty()) return {AuthResult::AuthFailed, 0, {}, {}, false};
    storeLock(userId, {});
    return {AuthResult::Ok, 0, dbKey, record.userId, record.admin};
}

AuthService::Result AuthService::verifyPin(const QString &userId, const QString &pin) {
    const qint64 start = nowMs();
    // 终端级限速：未知账号也走这里，所以不能用它判断账号是否存在。
    if (terminalRateLimited(start)) {
        return {AuthResult::RateLimited, PinPolicy::kTerminalMinIntervalMs, {}, {}, false};
    }

    const auto finish = [this, start]() {
        // 记录结束时间，而不是开始时间。
        lastAttemptMs_ = qMax(start, nowMs());
    };

    UserRecord record;
    const bool found = users_.lookup(userId, &record);
    LockState state = found ? lockFor(userId) : LockState{};
    if (found && state.lockedUntilMs > start) {
        finish();
        return {AuthResult::RateLimited, static_cast<int>(state.lockedUntilMs - start), {}, {}, false};
    }

    // 账号不存在与 PIN 错误返回同一个 code，不泄漏存在性。
    if (!found || record.disabled || !PinPolicy::validPin(pin)) {
        if (found) {
            ++state.failures;
            if (state.failures >= PinPolicy::kMaxAccountFailures)
                state.lockedUntilMs = nowMs() + PinPolicy::kAccountLockMs;
            storeLock(userId, state);
        }
        finish();
        return {AuthResult::AuthFailed, 0, {}, {}, false};
    }

    const QByteArray kek = PinPolicy::deriveKek(pin, record.salt, PinPolicy::effectiveIterations(record.iterations));
    if (!PinPolicy::verifyMatches(record.verifier, kek)) {
        ++state.failures;
        if (state.failures >= PinPolicy::kMaxAccountFailures)
            state.lockedUntilMs = nowMs() + PinPolicy::kAccountLockMs;
        storeLock(userId, state);
        finish();
        return {AuthResult::AuthFailed, 0, {}, {}, false};
    }

    const QByteArray dbKey = KeyWrap::open(kek, record.wrappedDbKey, record.dbKeyNonce);
    if (dbKey.isEmpty()) {
        finish();
        return {AuthResult::AuthFailed, 0, {}, {}, false};
    }

    storeLock(userId, {});   // 正确认证才清除该账号失败计数
    finish();
    return {AuthResult::Ok, 0, dbKey, record.userId, record.admin};
}

bool AuthService::beginAdminReauth(const QString &userId, const QString &pin,
                                   KdfParams *params, Result *early) {
    const qint64 start = nowMs();
    // 与登录共用终端 1 次/秒窗口：记录的是「这一次尝试结束」的时间。
    if (terminalRateLimited(start)) {
        *early = {AuthResult::RateLimited, PinPolicy::kTerminalMinIntervalMs, {}, {}, false};
        return false;
    }
    UserRecord record;
    const bool found = users_.lookup(userId, &record);
    if (!found || !record.admin || record.disabled) {
        lastAttemptMs_ = qMax(start, nowMs());
        *early = {AuthResult::NotAuthorized, 0, {}, {}, false};
        return false;
    }
    LockState state = lockFor(userId);
    if (state.lockedUntilMs > start) {
        lastAttemptMs_ = qMax(start, nowMs());
        *early = {AuthResult::RateLimited, static_cast<int>(state.lockedUntilMs - start),
                  {}, {}, false};
        return false;
    }
    if (!PinPolicy::validPin(pin)) {
        ++state.failures;
        if (state.failures >= PinPolicy::kMaxAccountFailures)
            state.lockedUntilMs = nowMs() + PinPolicy::kAccountLockMs;
        storeLock(userId, state);
        lastAttemptMs_ = qMax(start, nowMs());
        *early = {AuthResult::AuthFailed, 0, {}, {}, false};
        return false;
    }
    params->salt = record.salt;
    params->iterations = PinPolicy::effectiveIterations(record.iterations);
    return true;
}

AuthService::Result AuthService::finishAdminReauth(const QString &userId, const QByteArray &kek) {
    UserRecord record;
    if (!users_.lookup(userId, &record) || !record.admin || record.disabled) {
        lastAttemptMs_ = nowMs();
        return {AuthResult::NotAuthorized, 0, {}, {}, false};
    }
    LockState state = lockFor(userId);
    // 不单独检查 kek 长度：空/半截 KEK 会让 verifyMatches 失败并按失败计数，
    // 与同步版本的语义完全一致（提前 return 反而会少记一次失败）。
    if (!PinPolicy::verifyMatches(record.verifier, kek)) {
        ++state.failures;
        if (state.failures >= PinPolicy::kMaxAccountFailures)
            state.lockedUntilMs = nowMs() + PinPolicy::kAccountLockMs;
        storeLock(userId, state);
        lastAttemptMs_ = nowMs();
        return {AuthResult::AuthFailed, 0, {}, {}, false};
    }
    storeLock(userId, {});
    lastAttemptMs_ = nowMs();
    return {AuthResult::Ok, 0, {}, record.userId, true};
}

AuthService::Result AuthService::verifyAdminReauth(const QString &userId, const QString &pin) {
    // 同步签名保留给测试与不经过 KdfClient 的调用点；内部与异步路径共用同一套
    // 两段式实现，避免两条链路的锁定/计数语义漂移。
    KdfParams params;
    Result early;
    if (!beginAdminReauth(userId, pin, &params, &early)) return early;
    const QByteArray kek = PinPolicy::deriveKek(pin, params.salt, params.iterations);
    return finishAdminReauth(userId, kek);
}

// PIN 重验（改密、删号、策略授权）走与登录完全相同的限速与锁定路径。
//
// 原实现的这三个入口直接算 PBKDF2 比对：不读 lockState、不累加失败次数、
// 不过终端级限速。已登录者因此可以每秒一次地无限爆破 6 位 PIN（10^6 空间），
// 把「5 次失败锁 60 秒」完全绕开，进而改密或删号。
bool AuthService::beginPinRecheck(const QString &userId, const QString &pin, bool requireAdmin,
                                  KdfParams *params, Result *early) {
    const qint64 start = nowMs();
    // 这里**不占用**终端级 1 次/秒窗口：用户登录后往往紧接着就改密/删号，
    // 占窗口会把正常操作挡在外面。防爆破由两层保证：
    //   1) 账号级失败计数 —— 累加到 kMaxAccountFailures 即锁 kAccountLockMs；
    //   2) 已锁定期间一律拒绝。
    // 因此爆破速率仍被「5 次锁 60 秒」压制，而不是无限试。
    UserRecord record;
    const bool found = users_.lookup(userId, &record);
    if (!found || record.disabled || (requireAdmin && !record.admin)) {
        lastAttemptMs_ = qMax(start, nowMs());
        *early = {requireAdmin ? AuthResult::NotAuthorized : AuthResult::AuthFailed,
                  0, {}, {}, false};
        return false;
    }
    LockState state = lockFor(userId);
    if (state.lockedUntilMs > start) {
        lastAttemptMs_ = qMax(start, nowMs());
        *early = {AuthResult::RateLimited, static_cast<int>(state.lockedUntilMs - start),
                  {}, {}, false};
        return false;
    }
    if (!PinPolicy::validPin(pin)) {
        ++state.failures;
        if (state.failures >= PinPolicy::kMaxAccountFailures)
            state.lockedUntilMs = nowMs() + PinPolicy::kAccountLockMs;
        storeLock(userId, state);
        lastAttemptMs_ = qMax(start, nowMs());
        *early = {AuthResult::AuthFailed, 0, {}, {}, false};
        return false;
    }
    params->salt = record.salt;
    params->iterations = PinPolicy::effectiveIterations(record.iterations);
    return true;
}

AuthService::Result AuthService::finishPinRecheck(const QString &userId, bool requireAdmin,
                                                  const QByteArray &kek) {
    UserRecord record;
    if (!users_.lookup(userId, &record) || record.disabled
        || (requireAdmin && !record.admin)) {
        lastAttemptMs_ = nowMs();
        return {requireAdmin ? AuthResult::NotAuthorized : AuthResult::AuthFailed,
                0, {}, {}, false};
    }
    LockState state = lockFor(userId);
    if (!PinPolicy::verifyMatches(record.verifier, kek)) {
        ++state.failures;
        if (state.failures >= PinPolicy::kMaxAccountFailures)
            state.lockedUntilMs = nowMs() + PinPolicy::kAccountLockMs;
        storeLock(userId, state);
        lastAttemptMs_ = nowMs();
        return {AuthResult::AuthFailed, 0, {}, {}, false};
    }
    storeLock(userId, {});
    lastAttemptMs_ = nowMs();
    // 与旧实现一致：Ok 时 Result::dbKey 里放的是 KEK（改密路径据此继续解封装）。
    return {AuthResult::Ok, 0, kek, record.userId, record.admin};
}

AuthService::Result AuthService::verifyPinLocked(const QString &userId, const QString &pin,
                                                 bool requireAdmin) {
    // 同步签名保留给测试与不经过 KdfClient 的调用点；内部与异步路径共用同一套
    // 两段式实现，避免两条链路的锁定/计数语义漂移。
    KdfParams params;
    Result early;
    if (!beginPinRecheck(userId, pin, requireAdmin, &params, &early)) return early;
    const QByteArray kek = PinPolicy::deriveKek(pin, params.salt, params.iterations);
    return finishPinRecheck(userId, requireAdmin, kek);
}

bool AuthService::verifyAdminPin(const QString &userId, const QString &pin) {
    return verifyPinLocked(userId, pin, true).code == AuthResult::Ok;
}

bool AuthService::verifyOwnPin(const QString &userId, const QString &pin) {
    return verifyPinLocked(userId, pin, false).code == AuthResult::Ok;
}

bool AuthService::changePin(const QString &userId, const QString &oldPin, const QString &newPin) {
    UserRecord record;
    if (!users_.lookup(userId, &record) || record.disabled) return false;
    if (!PinPolicy::validPin(newPin)) return false;

    // 旧 PIN 校验走带锁定/限速的路径。
    const Result verified = verifyPinLocked(userId, oldPin, false);
    if (verified.code != AuthResult::Ok) return false;
    const QByteArray oldKek = verified.dbKey;
    if (oldKek.isEmpty()) return false;

    // 改 PIN 只重封装 DB key，不重加密整库（f-day1 §5）。
    const QByteArray dbKey = KeyWrap::open(oldKek, record.wrappedDbKey, record.dbKeyNonce);
    if (dbKey.isEmpty()) return false;

    UserRecord updated = record;
    updated.salt = PinPolicy::salt16();
    const QByteArray newKek = PinPolicy::deriveKek(
        newPin, updated.salt, PinPolicy::effectiveIterations(updated.iterations));
    if (newKek.isEmpty()) return false;
    updated.verifier = PinPolicy::verifyValue(newKek);
    updated.wrappedDbKey = KeyWrap::seal(newKek, dbKey, &updated.dbKeyNonce);
    if (updated.wrappedDbKey.isEmpty()) return false;

    // 失败时保留旧封装（文档要求"失败保留可用旧封装"）。
    return users_.replaceRecord(updated);
}

AuthService::Result AuthService::verifyRecoveryCode(const QString &userId,
                                                    const QString &recoveryCode) {
    const qint64 start = nowMs();
    if (terminalRateLimited(start))
        return {AuthResult::RateLimited, PinPolicy::kTerminalMinIntervalMs, {}, {}, false};

    const auto finish = [this, start]() { lastAttemptMs_ = qMax(start, nowMs()); };
    UserRecord record;
    const bool found = users_.lookup(userId, &record);
    LockState state = found ? lockFor(userId) : LockState{};
    if (found && state.recoveryLockedUntilMs > start) {
        finish();
        return {AuthResult::RateLimited,
                static_cast<int>(state.recoveryLockedUntilMs - start), {}, {}, false};
    }
    QByteArray dbKey;
    const bool ok = found && !record.disabled && !recoveryCode.isEmpty()
        && users_.openWithRecoveryCode(userId, recoveryCode, &dbKey)
        && dbKey.size() == 32;
    if (!ok) {
        if (found) {
            ++state.recoveryFailures;
            if (state.recoveryFailures >= PinPolicy::kMaxAccountFailures)
                state.recoveryLockedUntilMs = nowMs() + PinPolicy::kAccountLockMs;
            storeLock(userId, state);
        }
        finish();
        return {AuthResult::AuthFailed, 0, {}, {}, false};
    }
    // 成功恢复清掉两套计数与 PIN 锁定：用户接下来要设新 PIN。
    storeLock(userId, {});
    finish();
    return {AuthResult::Ok, 0, dbKey, record.userId, record.admin};
}

bool AuthService::resetPinWithDbKey(const QString &userId, const QByteArray &dbKey,
                                    const QString &newPin) {
    if (dbKey.size() != 32 || !PinPolicy::validPin(newPin)) return false;
    UserRecord record;
    if (!users_.lookup(userId, &record) || record.disabled) return false;
    UserRecord updated = record;
    updated.salt = PinPolicy::salt16();
    const QByteArray kek = PinPolicy::deriveKek(
        newPin, updated.salt, PinPolicy::effectiveIterations(updated.iterations));
    if (kek.isEmpty()) return false;
    updated.verifier = PinPolicy::verifyValue(kek);
    updated.wrappedDbKey = KeyWrap::seal(kek, dbKey, &updated.dbKeyNonce);
    if (updated.wrappedDbKey.isEmpty()) return false;
    if (!users_.replaceRecord(updated)) return false;
    storeLock(userId, {});
    return true;
}

}  // namespace security
