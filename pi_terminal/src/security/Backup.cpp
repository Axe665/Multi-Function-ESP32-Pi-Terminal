#include "security/Backup.h"

#include "security/UserDatabase.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QSaveFile>

#include <openssl/evp.h>

#include <cmath>
#include <vector>

namespace security {
namespace Backup {

namespace {

QByteArray randomBytes(int n) {
    QByteArray out(n, Qt::Uninitialized);
    for (int i = 0; i < n; ++i)
        out[i] = static_cast<char>(QRandomGenerator::system()->bounded(256));
    return out;
}

QByteArray deriveKey(const QString &password, const QByteArray &salt) {
    const QByteArray raw = password.toUtf8();
    unsigned char out[32];
    if (PKCS5_PBKDF2_HMAC(raw.constData(), raw.size(),
                          reinterpret_cast<const unsigned char *>(salt.constData()),
                          salt.size(), 600000, EVP_sha256(), 32, out) != 1)
        return {};
    return QByteArray(reinterpret_cast<const char *>(out), 32);
}

// 文件布局：magic(8) || version(2 le) || salt(16) || nonce(12) || ciphertext || tag(16)
// 明文部分是 JSON：schema / user_id / exported_at / history[] / records[]
QByteArray sealPayload(const QByteArray &plaintext, const QByteArray &key,
                       const QByteArray &nonce) {
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return {};
    std::vector<unsigned char> cipher(size_t(plaintext.size()) + kTagBytes);
    int written = 0;
    bool ok = EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
        && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, kNonceBytes, nullptr) == 1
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
        ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, kTagBytes, cipher.data() + total) == 1;
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) return {};
    return QByteArray(reinterpret_cast<const char *>(cipher.data()), total + kTagBytes);
}

QByteArray openPayload(const QByteArray &body, const QByteArray &key, const QByteArray &nonce) {
    if (body.size() < kTagBytes) return {};
    const int cipherLen = body.size() - kTagBytes;
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return {};
    std::vector<unsigned char> plain(size_t(cipherLen) + 1);
    int written = 0;
    bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
        && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, kNonceBytes, nullptr) == 1
        && EVP_DecryptInit_ex(ctx, nullptr, nullptr,
                              reinterpret_cast<const unsigned char *>(key.constData()),
                              reinterpret_cast<const unsigned char *>(nonce.constData())) == 1;
    if (ok && cipherLen > 0)
        ok = EVP_DecryptUpdate(ctx, plain.data(), &written,
                               reinterpret_cast<const unsigned char *>(body.constData()),
                               cipherLen) == 1;
    if (ok)
        ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, kTagBytes,
                                 const_cast<char *>(body.constData()) + cipherLen) == 1;
    int finalLen = 0;
    if (ok) ok = EVP_DecryptFinal_ex(ctx, plain.data() + written, &finalLen) == 1;
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) return {};
    return QByteArray(reinterpret_cast<const char *>(plain.data()), written + finalLen);
}

}  // namespace

QString schemaFor(int version) {
    if (version == 1) return QStringLiteral("orange-pi-backup-v1");
    if (version == 2) return QStringLiteral("orange-pi-backup-v2");
    if (version == 3) return QStringLiteral("orange-pi-backup-v3");
    if (version == 4) return QStringLiteral("orange-pi-backup-v4");
    if (version == 5) return QStringLiteral("orange-pi-backup-v5");
    return {};
}

QString describe(Result result) {
    switch (result) {
    case Result::Ok: return QStringLiteral("ok");
    case Result::BadPassword: return QStringLiteral("bad password or corrupted file");
    case Result::CorruptFile: return QStringLiteral("backup file corrupted");
    case Result::WrongUser: return QStringLiteral("backup belongs to another user");
    case Result::UnsupportedVersion: return QStringLiteral("backup version is newer than this terminal");
    case Result::StorageUnavailable: return QStringLiteral("storage unavailable");
    case Result::InvalidArgument: return QStringLiteral("invalid argument");
    }
    return QStringLiteral("unknown");
}

QString code(Result result) {
    switch (result) {
    case Result::Ok: return QStringLiteral("OK");
    case Result::BadPassword:
    case Result::CorruptFile: return QStringLiteral("BAD_PASSWORD_OR_CORRUPT");
    case Result::WrongUser: return QStringLiteral("WRONG_USER");
    case Result::UnsupportedVersion: return QStringLiteral("UNSUPPORTED_VERSION");
    case Result::StorageUnavailable: return QStringLiteral("STORAGE_UNAVAILABLE");
    case Result::InvalidArgument: return QStringLiteral("INVALID_ARGUMENT");
    }
    return QStringLiteral("UNKNOWN");
}

int peekVersion(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return 0;
    const QByteArray header = file.read(kMagicLen + 2);
    if (header.size() < kMagicLen + 2) return 0;
    if (header.left(kMagicLen) != QByteArray(kFileMagic, kMagicLen)) return 0;
    const int version = quint8(header.at(kMagicLen))
                        | (quint8(header.at(kMagicLen + 1)) << 8);
    return version > 0 ? version : 0;
}

QJsonObject historyToJson(const UserDatabase::HistoryBucket &bucket) {
    return QJsonObject{{QStringLiteral("t"), double(bucket.bucketMs)},
                       {QStringLiteral("sum"), bucket.sum},
                       {QStringLiteral("low"), bucket.low},
                       {QStringLiteral("high"), bucket.high},
                       {QStringLiteral("count"), bucket.count}};
}

QJsonObject recordToJson(const UserDatabase::ModuleRecord &record) {
    return QJsonObject{
        {QStringLiteral("module_id"), record.moduleId},
        {QStringLiteral("instance"), record.instance},
        {QStringLiteral("record"), record.record},
        {QStringLiteral("kind"), record.kind},
        {QStringLiteral("schema_version"), record.schemaVersion},
        {QStringLiteral("retention_days"), record.retentionDays},
        {QStringLiteral("recorded_at"), double(record.recordedAt)},
        {QStringLiteral("received_at"), double(record.receivedAt)},
        {QStringLiteral("source"), record.source},
        {QStringLiteral("payload"), record.payload},
        {QStringLiteral("valid"), record.valid}};
}

QJsonObject adviceToJson(const UserDatabase::AdviceRow &row) {
    return QJsonObject{
        {QStringLiteral("module_id"), row.moduleId},
        {QStringLiteral("instance"), row.instance},
        {QStringLiteral("text"), row.text},
        {QStringLiteral("risk"), row.risk},
        {QStringLiteral("confidence"), row.confidence},
        {QStringLiteral("created_at"), double(row.createdAt)},
        {QStringLiteral("source"), row.source},
        {QStringLiteral("rule_id"), row.ruleId},
        {QStringLiteral("metric"), row.metric}};
}

QJsonObject boundDeviceToJson(const UserDatabase::BoundDevice &device) {
    return QJsonObject{
        {QStringLiteral("device_uid"), device.deviceUid},
        {QStringLiteral("module_id"), device.moduleId},
        {QStringLiteral("module_instance"), device.moduleInstance},
        {QStringLiteral("label"), device.label},
        {QStringLiteral("first_bound_by"), device.firstBoundBy},
        {QStringLiteral("bound_at_ms"), double(device.boundAtMs)},
        {QStringLiteral("last_seen_ms"), double(device.lastSeenMs)},
        {QStringLiteral("auto_connect"), device.autoConnect}};
}

Result seal(const QJsonObject &body, const QString &path, const QString &password) {
    if (path.isEmpty() || password.size() < kMinPassword) return Result::InvalidArgument;
    const QByteArray plaintext = QJsonDocument(body).toJson(QJsonDocument::Compact);

    const QByteArray salt = randomBytes(kSaltBytes);
    const QByteArray key = deriveKey(password, salt);
    if (key.size() != 32) return Result::StorageUnavailable;
    const QByteArray nonce = randomBytes(kNonceBytes);
    const QByteArray sealed = sealPayload(plaintext, key, nonce);
    if (sealed.isEmpty()) return Result::StorageUnavailable;

    QByteArray file;
    file.append(kFileMagic, kMagicLen);
    file.append(char(kFormatVersion & 0xff));
    file.append(char((kFormatVersion >> 8) & 0xff));
    file.append(salt);
    file.append(nonce);
    file.append(sealed);

    // 失败不覆盖：QSaveFile 原子替换；取消时上层删除临时文件即可。
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) return Result::StorageUnavailable;
    if (out.write(file) != file.size()) {
        out.cancelWriting();
        return Result::StorageUnavailable;
    }
    if (!out.commit()) return Result::StorageUnavailable;
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    return Result::Ok;
}

Result open(const QString &path, const QString &password, int *version, QJsonObject *body) {
    if (!version || !body || path.isEmpty() || password.size() < kMinPassword)
        return Result::InvalidArgument;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return Result::StorageUnavailable;
    const QByteArray raw = file.readAll();
    file.close();

    const int headerLen = kMagicLen + 2 + kSaltBytes + kNonceBytes;
    if (raw.size() < headerLen + kTagBytes) return Result::CorruptFile;
    if (raw.left(kMagicLen) != QByteArray(kFileMagic, kMagicLen)) return Result::CorruptFile;

    const int fileVersion = quint8(raw.at(kMagicLen))
                            | (quint8(raw.at(kMagicLen + 1)) << 8);
    if (fileVersion < 1) return Result::CorruptFile;
    if (fileVersion > kFormatVersion) return Result::UnsupportedVersion;

    const QByteArray salt = raw.mid(kMagicLen + 2, kSaltBytes);
    const QByteArray nonce = raw.mid(kMagicLen + 2 + kSaltBytes, kNonceBytes);
    const QByteArray sealed = raw.mid(headerLen);

    const QByteArray key = deriveKey(password, salt);
    if (key.size() != 32) return Result::StorageUnavailable;
    const QByteArray plaintext = openPayload(sealed, key, nonce);
    // tag 校验失败与密码错误不可区分（GCM 的性质），统一报 BadPassword。
    if (plaintext.isEmpty()) return Result::BadPassword;

    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(plaintext, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return Result::CorruptFile;

    *version = fileVersion;
    *body = document.object();
    return Result::Ok;
}

Result parse(const QJsonObject &body, int version, Snapshot *snapshot) {
    if (!snapshot) return Result::InvalidArgument;
    if (version < 1) return Result::CorruptFile;
    if (version > kFormatVersion) return Result::UnsupportedVersion;
    if (body.value(QStringLiteral("schema")).toString() != schemaFor(version))
        return Result::CorruptFile;

    Snapshot parsed;
    parsed.version = version;
    parsed.userId = body.value(QStringLiteral("user_id")).toString();
    if (parsed.userId.isEmpty()) return Result::CorruptFile;

    const QJsonValue historyValue = body.value(QStringLiteral("history"));
    if (!historyValue.isArray()) return Result::CorruptFile;
    const QJsonArray rows = historyValue.toArray();
    parsed.history.reserve(rows.size());
    for (const QJsonValue &value : rows) {
        if (!value.isObject()) return Result::CorruptFile;
        const QJsonObject row = value.toObject();
        UserDatabase::HistoryBucket bucket;
        bucket.bucketMs = qint64(row.value(QStringLiteral("t")).toDouble());
        bucket.sum = row.value(QStringLiteral("sum")).toDouble();
        bucket.low = row.value(QStringLiteral("low")).toDouble();
        bucket.high = row.value(QStringLiteral("high")).toDouble();
        bucket.count = row.value(QStringLiteral("count")).toInt();
        if (bucket.bucketMs <= 0 || bucket.count <= 0
            || !std::isfinite(bucket.sum) || !std::isfinite(bucket.low)
            || !std::isfinite(bucket.high))
            return Result::CorruptFile;
        parsed.history.append(bucket);
    }

    if (version >= 2) {
        if (!body.value(QStringLiteral("records")).isArray()) return Result::CorruptFile;
        const QJsonArray records = body.value(QStringLiteral("records")).toArray();
        parsed.records.reserve(records.size());
        for (const QJsonValue &value : records) {
            if (!value.isObject()) return Result::CorruptFile;
            const QJsonObject row = value.toObject();
            UserDatabase::ModuleRecord record;
            record.moduleId = row.value(QStringLiteral("module_id")).toInt();
            record.instance = row.value(QStringLiteral("instance")).toString();
            record.record = row.value(QStringLiteral("record")).toString();
            record.kind = row.value(QStringLiteral("kind")).toString();
            record.schemaVersion = row.value(QStringLiteral("schema_version")).toInt(1);
            record.retentionDays = row.value(QStringLiteral("retention_days")).toInt(365);
            record.recordedAt = qint64(row.value(QStringLiteral("recorded_at")).toDouble());
            record.receivedAt = qint64(row.value(QStringLiteral("received_at")).toDouble());
            record.source = row.value(QStringLiteral("source")).toString();
            record.payload = row.value(QStringLiteral("payload")).toObject();
            record.valid = row.value(QStringLiteral("valid")).toBool(true);
            if (record.record.isEmpty() || record.kind.isEmpty() || record.payload.isEmpty())
                return Result::CorruptFile;
            parsed.records.append(record);
        }
    }

    if (version >= 4) {
        if (!body.value(QStringLiteral("advice")).isArray()) return Result::CorruptFile;
        const QJsonArray advice = body.value(QStringLiteral("advice")).toArray();
        parsed.advice.reserve(advice.size());
        for (const QJsonValue &value : advice) {
            if (!value.isObject()) return Result::CorruptFile;
            const QJsonObject row = value.toObject();
            UserDatabase::AdviceRow adviceRow;
            adviceRow.moduleId = row.value(QStringLiteral("module_id")).toInt();
            adviceRow.instance = row.value(QStringLiteral("instance")).toString();
            adviceRow.text = row.value(QStringLiteral("text")).toString();
            adviceRow.risk = row.value(QStringLiteral("risk")).toString();
            adviceRow.confidence = row.value(QStringLiteral("confidence")).toDouble();
            adviceRow.createdAt = qint64(row.value(QStringLiteral("created_at")).toDouble());
            adviceRow.source = row.value(QStringLiteral("source")).toString();
            adviceRow.ruleId = row.value(QStringLiteral("rule_id")).toString();
            adviceRow.metric = row.value(QStringLiteral("metric")).toString();
            if (adviceRow.text.isEmpty() || adviceRow.risk.isEmpty())
                return Result::CorruptFile;
            parsed.advice.append(adviceRow);
        }

        if (!body.value(QStringLiteral("bound_devices")).isArray()) return Result::CorruptFile;
        const QJsonArray devices = body.value(QStringLiteral("bound_devices")).toArray();
        parsed.boundDevices.reserve(devices.size());
        for (const QJsonValue &value : devices) {
            if (!value.isObject()) return Result::CorruptFile;
            const QJsonObject row = value.toObject();
            UserDatabase::BoundDevice device;
            device.deviceUid = row.value(QStringLiteral("device_uid")).toString();
            device.moduleId = row.value(QStringLiteral("module_id")).toInt();
            device.moduleInstance = row.value(QStringLiteral("module_instance")).toString();
            device.label = row.value(QStringLiteral("label")).toString();
            device.firstBoundBy = row.value(QStringLiteral("first_bound_by")).toString();
            device.boundAtMs = qint64(row.value(QStringLiteral("bound_at_ms")).toDouble());
            device.lastSeenMs = qint64(row.value(QStringLiteral("last_seen_ms")).toDouble());
            device.autoConnect = row.value(QStringLiteral("auto_connect")).toBool(true);
            if (device.deviceUid.isEmpty()) return Result::CorruptFile;
            parsed.boundDevices.append(device);
        }
    }

    if (version >= 5) {
        const QJsonValue filesValue = body.value(QStringLiteral("files"));
        if (!filesValue.isObject()) return Result::CorruptFile;
        const QJsonObject files = filesValue.toObject();
        for (auto it = files.constBegin(); it != files.constEnd(); ++it) {
            if (!it.value().isString() || it.key().isEmpty()) return Result::CorruptFile;
            parsed.files.insert(it.key(), it.value().toString());
        }
    }

    *snapshot = parsed;
    return Result::Ok;
}

Result apply(UserDatabase *database, const Snapshot &snapshot) {
    if (!database || !database->isOpen()) return Result::StorageUnavailable;
    if (!database->beginRestoreTransaction()) return Result::StorageUnavailable;

    // v3 是完整快照：history 和 records 都先清空。
    // v2 只替换 records；v1 两者都只合并/保留。
    if (snapshot.version >= 3) {
        if (!database->clearHistoryInTransaction()) {
            database->rollbackRestoreTransaction();
            return Result::StorageUnavailable;
        }
    }
    if (snapshot.version >= 2) {
        if (!database->clearModuleRecordsInTransaction()) {
            database->rollbackRestoreTransaction();
            return Result::StorageUnavailable;
        }
    }
    if (snapshot.version >= 4) {
        if (!database->clearAdviceInTransaction()
            || !database->clearBoundDevicesInTransaction()) {
            database->rollbackRestoreTransaction();
            return Result::StorageUnavailable;
        }
    }
    for (const auto &bucket : snapshot.history) {
        if (!database->restoreHistoryBucket(bucket)) {
            database->rollbackRestoreTransaction();
            return Result::StorageUnavailable;
        }
    }
    if (snapshot.version >= 2) {
        for (const auto &record : snapshot.records) {
            if (!database->restoreModuleRecord(record)) {
                database->rollbackRestoreTransaction();
                return Result::StorageUnavailable;
            }
        }
    }
    if (snapshot.version >= 4) {
        for (const auto &row : snapshot.advice) {
            if (!database->restoreAdvice(row)) {
                database->rollbackRestoreTransaction();
                return Result::StorageUnavailable;
            }
        }
        for (const auto &device : snapshot.boundDevices) {
            if (!database->restoreBoundDevice(device)) {
                database->rollbackRestoreTransaction();
                return Result::StorageUnavailable;
            }
        }
    }
    if (!database->commitRestoreTransaction()) {
        database->rollbackRestoreTransaction();
        return Result::StorageUnavailable;
    }
    return Result::Ok;
}

Result create(const UserDatabase &database, const QString &path, const QString &password,
              const QMap<QString, QString> &files) {
    if (!database.isOpen()) return Result::StorageUnavailable;
    if (path.isEmpty() || password.size() < kMinPassword) return Result::InvalidArgument;

    QJsonArray history;
    for (const auto &bucket : database.allHistoryBuckets())
        history.append(historyToJson(bucket));

    QJsonArray records;
    for (const auto &record : database.allModuleRecords())
        records.append(recordToJson(record));

    QJsonArray advice;
    for (const auto &row : database.allAdvice())
        advice.append(adviceToJson(row));

    QJsonArray boundDevices;
    for (const auto &device : database.boundDevices())
        boundDevices.append(boundDeviceToJson(device));

    QJsonObject fileObject;
    for (auto it = files.constBegin(); it != files.constEnd(); ++it)
        fileObject.insert(it.key(), it.value());

    const QJsonObject body{
        {QStringLiteral("schema"), schemaFor(kFormatVersion)},
        {QStringLiteral("user_id"), database.openUserId()},
        {QStringLiteral("exported_at"), double(QDateTime::currentMSecsSinceEpoch())},
        {QStringLiteral("history"), history},
        {QStringLiteral("records"), records},
        {QStringLiteral("advice"), advice},
        {QStringLiteral("bound_devices"), boundDevices},
        {QStringLiteral("files"), fileObject}};
    return seal(body, path, password);
}

Result restore(UserDatabase *database, const QString &path, const QString &password,
               const QString &expectedUserId, QMap<QString, QString> *filesOut) {
    if (!database || !database->isOpen()) return Result::StorageUnavailable;
    if (path.isEmpty() || password.size() < kMinPassword) return Result::InvalidArgument;
    if (expectedUserId.isEmpty()) return Result::InvalidArgument;

    int version = 0;
    QJsonObject body;
    const Result opened = open(path, password, &version, &body);
    if (opened != Result::Ok) return opened;

    Snapshot snapshot;
    const Result parsed = parse(body, version, &snapshot);
    if (parsed != Result::Ok) return parsed;

    // 归属校验：不一致即拒绝，不做"尽力恢复"——那会把别人的数据写进你的库。
    if (snapshot.userId != expectedUserId) return Result::WrongUser;
    const Result applied = apply(database, snapshot);
    if (applied == Result::Ok && filesOut) *filesOut = snapshot.files;
    return applied;
}

}  // namespace Backup
}  // namespace security
