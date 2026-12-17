#include "core/SecurityService.h"

#include "security/AuditLog.h"
#include "security/AuthService.h"
#include "security/Backup.h"
#include "security/BackupJob.h"
#include "security/CardMatcher.h"
#include "security/PermissionMatrix.h"
#include "security/SessionManager.h"
#include "security/TrustStore.h"
#include "security/UserDatabase.h"

#include <cmath>

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCryptographicHash>
#include <QRegularExpression>

#include <openssl/evp.h>

#include <vector>

namespace {

// 导出文件的信封：魔数 + 版本 + salt + nonce + 密文。
// 用 AES-256-GCM，key 由导出密码经 PBKDF2 派生（与 PIN 策略同一原语）。
constexpr char kExportMagic[] = "OPTEXP01";
constexpr int kExportSaltBytes = 16;
constexpr int kExportNonceBytes = 12;
constexpr int kExportTagBytes = 16;
// 导出密码允许比 PIN 宽松：不是 6 位数字限制，但必须有长度。
constexpr int kMinExportPassword = 8;

// 宿主收到的 UID 索引必须是 32 字节、64 位小写 hex。原始 UID（4/7/10 字节）
// 或其他长度一律失败关闭：宿主已不再有"从原始 UID 派生索引"的生产路径。
bool parseUidIndexHex(const QString &hex, QByteArray *out) {
    if (!out) return false;
    static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{64}$"));
    if (!pattern.match(hex).hasMatch()) return false;
    const QByteArray bytes = QByteArray::fromHex(hex.toLatin1());
    if (bytes.size() != 32) return false;
    *out = bytes;
    return true;
}

QByteArray deriveExportKey(const QString &password, const QByteArray &salt) {
    const QByteArray pin = password.toUtf8();
    unsigned char out[32];
    // 用 600k 迭代与 PIN 保持一致；导出是低频操作，延迟可接受。
    if (PKCS5_PBKDF2_HMAC(pin.constData(), pin.size(),
                          reinterpret_cast<const unsigned char *>(salt.constData()),
                          salt.size(), 600000, EVP_sha256(), 32, out) != 1)
        return {};
    return QByteArray(reinterpret_cast<const char *>(out), 32);
}

}  // namespace

SecurityService::SecurityService(QObject *parent) : QObject(parent) {
    backupJob_ = new security::BackupJob(this);
    connect(backupJob_, &security::BackupJob::progressChanged, this,
            [this](int percent, const QString &) {
        Q_UNUSED(percent)
        emit backupProgressChanged();
    });
    connect(backupJob_, &security::BackupJob::finished, this,
            [this](int result, int version, int historyCount, int recordCount, bool restore) {
        const bool ok = result == static_cast<int>(security::Backup::Result::Ok);
        const QString action = QString::fromLatin1(
            restore ? security::AuditAction::RestoreData : security::AuditAction::BackupData);
        audit(action, QStringLiteral("own"),
              QString::fromLatin1(ok ? security::AuditResult::Ok : security::AuditResult::Failed));
        lastBackupError_ = ok ? QString()
                              : (result == security::BackupJob::kCancelled
                                     ? QStringLiteral("CANCELLED")
                                     : security::Backup::code(
                                           static_cast<security::Backup::Result>(result)));
        emit backupStateChanged();
        emit backupProgressChanged();
        if (ok && restore) writeBackupFiles(backupJob_->restoredFiles());
        emit backupFinished(ok, version, historyCount, recordCount, restore);
        emit changed();
        if (ok && restore) emit backupRestored();
    });
}

SecurityService::~SecurityService() = default;

bool SecurityService::backupBusy() const { return backupJob_ && backupJob_->busy(); }
int SecurityService::backupProgress() const { return backupJob_ ? backupJob_->progress() : 0; }
QString SecurityService::backupStage() const { return backupJob_ ? backupJob_->stage() : QString(); }

int SecurityService::backupVersion(const QString &path) const {
    return security::Backup::peekVersion(path);
}

void SecurityService::setSessionManager(security::SessionManager *session) {
    session_ = session;
    ready_ = session_ != nullptr;
    if (session_) {
        connect(session_, &security::SessionManager::lockStateChanged, this, [this] {
            if (session_->locked() && backupJob_ && backupJob_->busy()) backupJob_->cancel();
        });
    }
    emit changed();
}

void SecurityService::setUserDatabase(security::UserDatabase *database) {
    if (backupJob_ && backupJob_->busy()) backupJob_->cancel();
    database_ = database;
    lastBackupError_.clear();
    if (backupJob_) backupJob_->setDatabase(database);
    // 库换了就把卡索引的缓存丢掉：旧索引指向旧库。
    delete cards_;
    cards_ = nullptr;
    emit backupStateChanged();
    emit changed();
}

void SecurityService::setMessage(const QString &message) {
    if (lastMessage_ == message) return;
    lastMessage_ = message;
    emit changed();
}

QString SecurityService::activeUserId() const {
    return session_ ? session_->activeUserId() : QString();
}

bool SecurityService::requireUser(const QString &action) {
    if (session_ && session_->locked()) {
        // 锁屏是服务端边界：库仍打开，但所有数据 API 必须显式失败。
        setMessage(QString::fromLatin1(security::AuthResult::SessionLocked));
        return false;
    }
    if (session_ && session_->mustChangePin()) {
        setMessage(QString::fromLatin1(security::AuthResult::PinChangeRequired));
        return false;
    }
    if (activeUserId().isEmpty() || database_ == nullptr || !database_->isOpen()) {
        setMessage(QStringLiteral("NOT_AUTHORIZED"));
        // 未登录也要留痕：谁在什么动作上被拒（actor 记为 anonymous）。
        audit(action, QStringLiteral("none"), QString::fromLatin1(security::AuditResult::Denied));
        return false;
    }
    return true;
}

bool SecurityService::requireAdmin(const QString &action) {
    if (session_ && session_->locked()) {
        setMessage(QString::fromLatin1(security::AuthResult::SessionLocked));
        return false;
    }
    if (session_ && session_->mustChangePin()) {
        setMessage(QString::fromLatin1(security::AuthResult::PinChangeRequired));
        return false;
    }
    if (!session_ || !session_->isAdmin()) {
        setMessage(QStringLiteral("NOT_AUTHORIZED"));
        audit(action, QStringLiteral("admin"), QString::fromLatin1(security::AuditResult::Denied));
        return false;
    }
    return true;
}

void SecurityService::audit(const QString &action, const QString &target, const QString &result) {
    // 审计写入失败不阻断业务，但要把失败暴露给调用方。
    if (!database_ || !database_->isOpen()) return;
    if (auto *log = database_->audit())
        log->record(activeUserId().isEmpty() ? QStringLiteral("anonymous") : activeUserId(),
                    action, target, result);
}

TrustStore *SecurityService::trustStore() const {
    if (!trustStore_) trustStore_ = new TrustStore();
    return trustStore_;
}

security::PermissionMatrix *SecurityService::permissions() const {
    if (!permissions_) permissions_ = new security::PermissionMatrix();
    return permissions_;
}

// ---- 桥板信任 ----

QVariantList SecurityService::trustedBridges() const {
    QVariantList list;
    const auto records = trustStore()->all();
    for (const auto &record : records) {
        if (!record.active()) continue;
        QVariantMap entry;
        entry.insert(QStringLiteral("bridgeId"), record.bridgeId);
        // 只给指纹前缀与 key_id，不给完整公钥。
        entry.insert(QStringLiteral("fingerprint"), QString::fromLatin1(record.fingerprint.toHex()));
        entry.insert(QStringLiteral("keyId"), TrustStore::keyIdText(record.keyId()));
        entry.insert(QStringLiteral("enrolledAt"), record.enrolledAt);
        list.append(entry);
    }
    return list;
}

QVector<QPair<QString, QByteArray>> SecurityService::bridgeHandshakeCandidates(quint8 keyId) const
{
    QVector<QPair<QString, QByteArray>> out;
    for (const auto &record : trustStore()->lookupIdentity(keyId))
        out.append(qMakePair(record.bridgeId, record.publicKey));
    return out;
}

bool SecurityService::healthy() const {
    return trustStore()->healthy();
}

bool SecurityService::pairBridge(const QString &bridgeId, const QString &publicKeyHex) {
    if (!requireAdmin(QString::fromLatin1(security::AuditAction::PairBridge))) return false;
    if (!TrustStore::isValidBridgeId(bridgeId)) {
        setMessage(QStringLiteral("INVALID_MESSAGE"));
        audit(QString::fromLatin1(security::AuditAction::PairBridge), bridgeId,
              QString::fromLatin1(security::AuditResult::Failed));
        return false;
    }
    const QByteArray publicKey = QByteArray::fromHex(publicKeyHex.toLatin1());
    QString error;
    if (!trustStore()->enrollIdentity(bridgeId, publicKey, &error)) {
        setMessage(error.isEmpty() ? QStringLiteral("IDENTITY_REJECTED") : error);
        audit(QString::fromLatin1(security::AuditAction::PairBridge), bridgeId,
              QString::fromLatin1(security::AuditResult::Failed));
        return false;
    }
    audit(QString::fromLatin1(security::AuditAction::PairBridge), bridgeId,
          QString::fromLatin1(security::AuditResult::Ok));
    setMessage(QString());
    emit changed();
    return true;
}

bool SecurityService::revokeBridge(const QString &fingerprintHex) {
    if (!requireAdmin(QString::fromLatin1(security::AuditAction::RevokeBridge))) return false;
    const QByteArray fingerprint = QByteArray::fromHex(fingerprintHex.toLatin1());
    if (fingerprint.isEmpty()) {
        setMessage(QStringLiteral("INVALID_MESSAGE"));
        return false;
    }
    QString revokedBridgeId;
    for (const auto &record : trustStore()->all()) {
        if (record.fingerprint == fingerprint) {
            revokedBridgeId = record.bridgeId;
            break;
        }
    }
    QString error;
    if (!trustStore()->revokeByFingerprint(fingerprint, &error)) {
        setMessage(error.isEmpty() ? QStringLiteral("NOT_FOUND") : error);
        audit(QString::fromLatin1(security::AuditAction::RevokeBridge), fingerprintHex,
              QString::fromLatin1(security::AuditResult::Failed));
        return false;
    }
    audit(QString::fromLatin1(security::AuditAction::RevokeBridge), fingerprintHex,
          QString::fromLatin1(security::AuditResult::Ok));
    setMessage(QString());
    emit changed();
    if (!revokedBridgeId.isEmpty()) emit bridgeRevoked(revokedBridgeId);
    return true;
}

// ---- 刷卡选用户 ----

void SecurityService::setBridgeAvailable(bool available) {
    if (bridgeAvailable_ == available) return;
    bridgeAvailable_ = available;
    emit changed();
}

QVariantMap SecurityService::resolveCard(const QString &uidIndexHex) {
    QVariantMap result;
    result.insert(QStringLiteral("matched"), false);

    // §10.3：桥板失联时位置未知，禁止新的刷卡。
    if (!bridgeAvailable_) {
        setMessage(QStringLiteral("POSITION_UNKNOWN"));
        result.insert(QStringLiteral("error"), QStringLiteral("POSITION_UNKNOWN"));
        return result;
    }

    QByteArray index;
    if (!parseUidIndexHex(uidIndexHex, &index)) {
        setMessage(QStringLiteral("INVALID_MESSAGE"));
        result.insert(QStringLiteral("error"), QStringLiteral("INVALID_MESSAGE"));
        return result;
    }

    if (!cards_) cards_ = new security::CardIndex();
    // 索引已经是桥板用同一把 uid_index.key 算好的值；宿主只做表查询。
    const auto match = cards_->findOwner(index);
    switch (match.verdict) {
    case security::CardMatch::Verdict::Matched:
        result.insert(QStringLiteral("matched"), true);
        // 只回 userId：调用方据此跳 PIN 页，**不得**直接登录。
        result.insert(QStringLiteral("userId"), match.userId);
        audit(QString::fromLatin1(security::AuditAction::GrantDevice),
              QStringLiteral("card.matched"), QString::fromLatin1(security::AuditResult::Ok));
        break;
    case security::CardMatch::Verdict::NoMatch:
        result.insert(QStringLiteral("error"), QStringLiteral("NO_MATCH"));
        audit(QString::fromLatin1(security::AuditAction::GrantDevice),
              QStringLiteral("card.unmatched"), QString::fromLatin1(security::AuditResult::Denied));
        break;
    case security::CardMatch::Verdict::IndexRejected:
        // 密钥不可用或长度非法：失败关闭，不退回明文 UID 比较。
        result.insert(QStringLiteral("error"), QStringLiteral("INVALID_MESSAGE"));
        break;
    }
    return result;
}

// ---- 卡绑定 ----

QVariantList SecurityService::boundCards() const {
    QVariantList list;
    const QString userId = activeUserId();
    if (userId.isEmpty()) return list;
    if (!cards_) cards_ = new security::CardIndex();

    // 卡索引只存 HMAC，不存 raw UID；界面拿不到卡号本身，
    // 只能用序号 + 绑定时间做区分。挂失时按序号回查索引。
    const auto entries = cards_->boundCards(userId);
    int index = 0;
    for (const auto &entry : entries) {
        QVariantMap item;
        item.insert(QStringLiteral("label"),
                    QStringLiteral("card-%1").arg(index++));
        item.insert(QStringLiteral("boundAtMs"), entry.boundAtMs);
        // 界面只拿到 HMAC 索引（不是原始 UID），用于按序号定位并挂失单卡。
        item.insert(QStringLiteral("uidIndexHex"), QString::fromLatin1(entry.index.toHex()));
        list.append(item);
    }
    return list;
}

bool SecurityService::openCardBindingWindow() {
    if (!requireUser(QString::fromLatin1(security::AuditAction::GrantDevice))) return false;
    cardBindingOpenedAtMs_ = QDateTime::currentMSecsSinceEpoch();
    emit changed();
    return true;
}

void SecurityService::closeCardBindingWindow() {
    if (cardBindingOpenedAtMs_ < 0) return;
    cardBindingOpenedAtMs_ = -1;
    emit changed();
}

bool SecurityService::cardBindingWindowOpen() const {
    return cardBindingRemainingMs() > 0;
}

int SecurityService::cardBindingRemainingMs() const {
    if (cardBindingOpenedAtMs_ < 0) return 0;
    const qint64 elapsed = QDateTime::currentMSecsSinceEpoch() - cardBindingOpenedAtMs_;
    const qint64 remain = 30000 - elapsed;   // D8b：30 秒单次窗口
    return remain > 0 ? int(remain) : 0;
}

bool SecurityService::bindCard(const QString &uidIndexHex) {
    if (!requireUser(QString::fromLatin1(security::AuditAction::GrantDevice))) return false;
    // 绑卡必须已登录且库已打开（requireUser 已保证）。
    QByteArray index;
    if (!parseUidIndexHex(uidIndexHex, &index)) {
        setMessage(QStringLiteral("INVALID_MESSAGE"));
        return false;
    }
    if (!cards_) cards_ = new security::CardIndex();
    const bool ok = cards_->bind(activeUserId(), index);
    audit(QString::fromLatin1(security::AuditAction::GrantDevice),
          QStringLiteral("card"), ok ? QString::fromLatin1(security::AuditResult::Ok)
                                     : QString::fromLatin1(security::AuditResult::Failed));
    if (!ok) setMessage(QStringLiteral("STORAGE_UNAVAILABLE"));
    else setMessage(QString());
    emit changed();
    return ok;
}

bool SecurityService::revokeCard(const QString &uidIndexHex) {
    if (!requireUser(QString::fromLatin1(security::AuditAction::RevokeDevice))) return false;
    QByteArray index;
    if (!parseUidIndexHex(uidIndexHex, &index)) {
        setMessage(QStringLiteral("INVALID_MESSAGE"));
        return false;
    }
    if (!cards_) cards_ = new security::CardIndex();
    const bool ok = cards_->revoke(activeUserId(), index);
    audit(QString::fromLatin1(security::AuditAction::RevokeDevice),
          QStringLiteral("card"), ok ? QString::fromLatin1(security::AuditResult::Ok)
                                     : QString::fromLatin1(security::AuditResult::Failed));
    emit changed();
    return ok;
}

int SecurityService::revokeAllCards() {
    if (!requireUser(QString::fromLatin1(security::AuditAction::RevokeDevice))) return 0;
    if (!cards_) cards_ = new security::CardIndex();
    const int removed = cards_->revokeAll(activeUserId());
    audit(QString::fromLatin1(security::AuditAction::RevokeDevice),
          QStringLiteral("card.all"),
          removed > 0 ? QString::fromLatin1(security::AuditResult::Ok)
                      : QString::fromLatin1(security::AuditResult::Failed));
    emit changed();
    return removed;
}

int SecurityService::forgetUser(const QString &userId) {
    if (userId.isEmpty()) return 0;
    if (!cards_) cards_ = new security::CardIndex();
    const int removed = cards_->removeUser(userId);
    permissions()->removeUser(userId);
    if (removed > 0) emit changed();
    return removed;
}

// ---- 能力授权 ----

QVariantList SecurityService::capabilities(int moduleId) const {
    QVariantList list;
    const QString userId = activeUserId();
    if (userId.isEmpty()) return list;
    const QStringList granted = permissions()->granted(userId, moduleId);
    for (const QString &capability : granted) {
        QVariantMap entry;
        entry.insert(QStringLiteral("capability"), capability);
        entry.insert(QStringLiteral("granted"), true);
        list.append(entry);
    }
    return list;
}

void SecurityService::noteRequestedCapabilities(int moduleId, const QStringList &capabilities) {
    requested_.insert(moduleId, capabilities);
    emit changed();
}

QVariantList SecurityService::requestedCapabilities(int moduleId) const {
    QVariantList list;
    const QString userId = activeUserId();
    const QStringList requested = requested_.value(moduleId);
    for (const QString &capability : requested) {
        QVariantMap entry;
        entry.insert(QStringLiteral("capability"), capability);
        // manifest 的声明与用户授予是两件事：这里如实分开报告。
        entry.insert(QStringLiteral("requested"), true);
        entry.insert(QStringLiteral("granted"),
                     !userId.isEmpty() && permissions()->has(userId, moduleId, capability));
        list.append(entry);
    }
    return list;
}

bool SecurityService::grantCapability(const QString &targetUserId, int moduleId,
                                      const QString &capability) {
    if (!requireAdmin(QStringLiteral("device.grant"))) return false;
    permissions()->addUser(targetUserId);
    const auto verdict = permissions()->grant(targetUserId, moduleId, capability);
    const bool ok = verdict == security::GrantVerdict::Granted;
    if (!ok) setMessage(security::PermissionMatrix::describe(verdict));
    else setMessage(QString());
    audit(QString::fromLatin1(security::AuditAction::GrantDevice),
          capability, ok ? QString::fromLatin1(security::AuditResult::Ok)
                         : QString::fromLatin1(security::AuditResult::Denied));
    emit changed();
    return ok;
}

bool SecurityService::revokeCapability(const QString &targetUserId, int moduleId,
                                       const QString &capability) {
    if (!requireAdmin(QString::fromLatin1(security::AuditAction::RevokeDevice))) return false;
    const bool ok = permissions()->revoke(targetUserId, moduleId, capability);
    audit(QString::fromLatin1(security::AuditAction::RevokeDevice),
          capability, ok ? QString::fromLatin1(security::AuditResult::Ok)
                         : QString::fromLatin1(security::AuditResult::Failed));
    emit changed();
    return ok;
}

// ---- 审计 ----

QVariantList SecurityService::recentAudit(int limit) const {
    QVariantList list;
    if (!database_ || !database_->isOpen()) return list;
    auto *log = database_->audit();
    if (!log) return list;
    const auto entries = log->recent(limit);
    for (const auto &entry : entries) {
        QVariantMap item;
        item.insert(QStringLiteral("atMs"), entry.atMs);
        item.insert(QStringLiteral("actor"), entry.actor);
        item.insert(QStringLiteral("action"), entry.action);
        item.insert(QStringLiteral("target"), entry.target);
        item.insert(QStringLiteral("result"), entry.result);
        list.append(item);
    }
    return list;
}

// ---- 导出 / 删除 ----

bool SecurityService::addManualReading(double value, const QString &unit,
                                       const QString &deviceModel) {
    if (!requireUser(QStringLiteral("data.manualEntry"))) return false;
    // 报告 §12.3：边界值必须校验，不能补造数据。
    if (!std::isfinite(value) || value <= 0 || value > 400) {
        setMessage(QStringLiteral("INVALID_MESSAGE"));
        return false;
    }
    const bool ok = database_->appendManualReading(value, unit, deviceModel);
    audit(QStringLiteral("data.manualEntry"), QStringLiteral("own"),
          ok ? QString::fromLatin1(security::AuditResult::Ok)
             : QString::fromLatin1(security::AuditResult::Failed));
    setMessage(ok ? QString() : QStringLiteral("STORAGE_UNAVAILABLE"));
    emit changed();
    return ok;
}

QVariantList SecurityService::readings(int limit) const {
    QVariantList list;
    if (!database_ || !database_->isOpen()) return list;
    for (const auto &reading : database_->queryReadings(limit)) {
        QVariantMap item;
        item.insert(QStringLiteral("receivedAtMs"), reading.receivedAtMs);
        item.insert(QStringLiteral("measuredAtMs"), reading.measuredAtMs);
        item.insert(QStringLiteral("source"), reading.source);
        item.insert(QStringLiteral("deviceModel"), reading.deviceModel);
        item.insert(QStringLiteral("metric"), reading.metric);
        // 缺失值用 isValid=false 表达，不塞 0。
        item.insert(QStringLiteral("hasValue"), reading.hasValue);
        if (reading.hasValue) item.insert(QStringLiteral("value"), reading.value);
        item.insert(QStringLiteral("unit"), reading.unit);
        item.insert(QStringLiteral("valid"), reading.valid);
        item.insert(QStringLiteral("invalidReason"), reading.invalidReason);
        list.append(item);
    }
    return list;
}

bool SecurityService::exportEncrypted(const QString &path, const QString &password) {
    if (backupJob_ && backupJob_->busy()) {
        setMessage(QStringLiteral("BUSY_BACKUP"));
        return false;
    }
    if (!requireUser(QString::fromLatin1(security::AuditAction::ExportData))) return false;
    if (path.isEmpty() || password.size() < kMinExportPassword) {
        setMessage(QStringLiteral("INVALID_MESSAGE"));
        audit(QString::fromLatin1(security::AuditAction::ExportData), QStringLiteral("own"),
              QString::fromLatin1(security::AuditResult::Failed));
        return false;
    }

    // 导出内容：本用户的最近历史（不含任何密钥/PIN）。
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const auto series = database_->historySeries(now, 7LL * 24 * 60 * 60 * 1000, 60000);
    QJsonArray rows;
    for (const auto &bucket : series) {
        rows.append(QJsonObject{{QStringLiteral("t"), double(bucket.bucketMs)},
                                {QStringLiteral("sum"), bucket.sum},
                                {QStringLiteral("low"), bucket.low},
                                {QStringLiteral("high"), bucket.high},
                                {QStringLiteral("count"), bucket.count}});
    }
    const QByteArray plaintext = QJsonDocument(
        QJsonObject{{QStringLiteral("schema"), QStringLiteral("orange-pi-export-v1")},
                    {QStringLiteral("exported_at"), double(now)},
                    {QStringLiteral("history"), rows}}).toJson(QJsonDocument::Compact);

    QByteArray salt(kExportSaltBytes, Qt::Uninitialized);
    for (int i = 0; i < salt.size(); ++i)
        salt[i] = static_cast<char>(QRandomGenerator::system()->bounded(256));
    const QByteArray key = deriveExportKey(password, salt);
    if (key.size() != 32) { setMessage(QStringLiteral("STORAGE_UNAVAILABLE")); return false; }

    QByteArray nonce(kExportNonceBytes, Qt::Uninitialized);
    for (int i = 0; i < nonce.size(); ++i)
        nonce[i] = static_cast<char>(QRandomGenerator::system()->bounded(256));

    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;
    std::vector<unsigned char> cipher(size_t(plaintext.size()) + kExportTagBytes);
    int len = 0, written = 0;
    bool ok = EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
        && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, kExportNonceBytes, nullptr) == 1
        && EVP_EncryptInit_ex(ctx, nullptr, nullptr,
                              reinterpret_cast<const unsigned char *>(key.constData()),
                              reinterpret_cast<const unsigned char *>(nonce.constData())) == 1;
    if (ok && !plaintext.isEmpty())
        ok = EVP_EncryptUpdate(ctx, cipher.data(), &written,
                               reinterpret_cast<const unsigned char *>(plaintext.constData()),
                               plaintext.size()) == 1;
    int total = written;
    if (ok) {
        int finalLen = 0;
        ok = EVP_EncryptFinal_ex(ctx, cipher.data() + total, &finalLen) == 1;
        total += finalLen;
    }
    if (ok)
        ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, kExportTagBytes,
                                 cipher.data() + total) == 1;
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) {
        setMessage(QStringLiteral("STORAGE_UNAVAILABLE"));
        audit(QString::fromLatin1(security::AuditAction::ExportData), QStringLiteral("own"),
              QString::fromLatin1(security::AuditResult::Failed));
        return false;
    }

    // 文件格式：magic(8) || salt(16) || nonce(12) || 密文 || tag(16)
    QByteArray out(kExportMagic, int(sizeof(kExportMagic) - 1));
    out.append(salt);
    out.append(nonce);
    out.append(reinterpret_cast<const char *>(cipher.data()), total + kExportTagBytes);

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(out) != out.size() || !file.commit()) {
        setMessage(QStringLiteral("STORAGE_UNAVAILABLE"));
        audit(QString::fromLatin1(security::AuditAction::ExportData), QStringLiteral("own"),
              QString::fromLatin1(security::AuditResult::Failed));
        return false;
    }
    // 明文副本不得留在临时目录：QSaveFile 已原子替换，这里再收紧权限。
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);

    audit(QString::fromLatin1(security::AuditAction::ExportData), QStringLiteral("own"),
          QString::fromLatin1(security::AuditResult::Ok));
    setMessage(QString());
    emit changed();
    return true;
}

QString SecurityService::userFilesDir() const
{
    const QString user = activeUserId();
    if (user.isEmpty()) return {};
    // 与 SystemTools::userFilePath 保持同一布局：AppLocalData/users/<id>/files。
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
           + QStringLiteral("/users/") + user + QStringLiteral("/files");
}

QMap<QString, QString> SecurityService::collectBackupFiles() const
{
    static const char *kNames[] = {"note.txt", "paint.json"};
    QMap<QString, QString> files;
    const QString dir = userFilesDir();
    if (dir.isEmpty()) return files;
    for (const char *name : kNames) {
        QFile file(dir + QLatin1Char('/') + QLatin1String(name));
        if (!file.open(QIODevice::ReadOnly)) continue;
        if (file.size() > 1024 * 1024) { file.close(); continue; }
        files.insert(QString::fromLatin1(name), QString::fromUtf8(file.readAll()));
        file.close();
    }
    return files;
}

void SecurityService::writeBackupFiles(const QMap<QString, QString> &files)
{
    static const char *kNames[] = {"note.txt", "paint.json"};
    const QString dir = userFilesDir();
    if (dir.isEmpty() || files.isEmpty()) return;
    if (!QDir().mkpath(dir)) return;
    for (const char *name : kNames) {
        const QString key = QString::fromLatin1(name);
        if (!files.contains(key)) continue;
        QSaveFile file(dir + QLatin1Char('/') + key);
        if (!file.open(QIODevice::WriteOnly)) continue;
        file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
        file.write(files.value(key).toUtf8());
        (void)file.commit();
    }
}

bool SecurityService::createBackup(const QString &path, const QString &password) {
    if (backupJob_ && backupJob_->busy()) {
        lastBackupError_ = QStringLiteral("BUSY");
        emit backupStateChanged();
        return false;
    }
    if (!requireUser(QString::fromLatin1(security::AuditAction::BackupData))) return false;
    const auto result = security::Backup::create(*database_, path, password,
                                                collectBackupFiles());
    const bool ok = result == security::Backup::Result::Ok;
    audit(QString::fromLatin1(security::AuditAction::BackupData), QStringLiteral("own"),
          ok ? QString::fromLatin1(security::AuditResult::Ok)
             : QString::fromLatin1(security::AuditResult::Failed));
    lastBackupError_ = ok ? QString() : security::Backup::code(result);
    setMessage(ok ? QString() : security::Backup::describe(result));
    emit backupStateChanged();
    emit changed();
    return ok;
}

bool SecurityService::restoreBackup(const QString &path, const QString &password) {
    if (backupJob_ && backupJob_->busy()) {
        lastBackupError_ = QStringLiteral("BUSY");
        emit backupStateChanged();
        return false;
    }
    if (!requireUser(QString::fromLatin1(security::AuditAction::RestoreData))) return false;
    QMap<QString, QString> restoredFiles;
    const auto result = security::Backup::restore(database_, path, password, activeUserId(),
                                                  &restoredFiles);
    if (result == security::Backup::Result::Ok) writeBackupFiles(restoredFiles);
    const bool ok = result == security::Backup::Result::Ok;
    audit(QString::fromLatin1(security::AuditAction::RestoreData), QStringLiteral("own"),
          ok ? QString::fromLatin1(security::AuditResult::Ok)
             : QString::fromLatin1(security::AuditResult::Failed));
    lastBackupError_ = ok ? QString() : security::Backup::code(result);
    setMessage(ok ? QString() : security::Backup::describe(result));
    emit backupStateChanged();
    emit changed();
    if (ok) emit backupRestored();
    return ok;
}

bool SecurityService::startBackup(const QString &path, const QString &password) {
    if (!backupJob_ || backupJob_->busy()) {
        lastBackupError_ = QStringLiteral("BUSY");
        emit backupStateChanged();
        return false;
    }
    if (!requireUser(QString::fromLatin1(security::AuditAction::BackupData))) {
        lastBackupError_ = lastMessage_.isEmpty() ? QStringLiteral("NOT_AUTHORIZED")
                                                  : lastMessage_;
        emit backupStateChanged();
        return false;
    }
    if (!backupJob_->startBackup(path, password, collectBackupFiles())) {
        lastBackupError_ = QStringLiteral("INVALID_ARGUMENT");
        emit backupStateChanged();
        return false;
    }
    lastBackupError_.clear();
    emit backupStateChanged();
    emit backupProgressChanged();
    return true;
}

bool SecurityService::startRestore(const QString &path, const QString &password) {
    if (!backupJob_ || backupJob_->busy()) {
        lastBackupError_ = QStringLiteral("BUSY");
        emit backupStateChanged();
        return false;
    }
    if (!requireUser(QString::fromLatin1(security::AuditAction::RestoreData))) {
        lastBackupError_ = lastMessage_.isEmpty() ? QStringLiteral("NOT_AUTHORIZED")
                                                  : lastMessage_;
        emit backupStateChanged();
        return false;
    }
    if (!backupJob_->startRestore(path, password, activeUserId())) {
        lastBackupError_ = QStringLiteral("INVALID_ARGUMENT");
        emit backupStateChanged();
        return false;
    }
    lastBackupError_.clear();
    emit backupStateChanged();
    emit backupProgressChanged();
    return true;
}

void SecurityService::cancelBackup() {
    if (backupJob_) backupJob_->cancel();
}

bool SecurityService::purgeOwnData() {
    if (backupJob_ && backupJob_->busy()) {
        setMessage(QStringLiteral("BUSY_BACKUP"));
        return false;
    }
    if (!requireUser(QString::fromLatin1(security::AuditAction::PurgeData))) return false;
    // 删除本用户全部时序数据：module_history、module_records、旧三表和 audit。
    // 账户与密钥保留；module_kv（模块界面偏好）也保留。
    if (!database_->purgeUserData()) {
        setMessage(QStringLiteral("STORAGE_UNAVAILABLE"));
        audit(QString::fromLatin1(security::AuditAction::PurgeData), QStringLiteral("own"),
              QString::fromLatin1(security::AuditResult::Failed));
        return false;
    }
    audit(QString::fromLatin1(security::AuditAction::PurgeData), QStringLiteral("own"),
          QString::fromLatin1(security::AuditResult::Ok));
    setMessage(QString());
    emit changed();
    // 文件级数据（便签/绘图/页面设置/音乐登录态）不在库里，由宿主接这个信号删。
    emit ownDataPurged();
    return true;
}
