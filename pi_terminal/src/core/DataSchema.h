#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <optional>

// manifest.data-schema.v1 parser/validator (P0 skeleton, used by P1 appData).
//
// This class only parses and validates the declaration; it does not write the
// user database yet. P1 will use it from ModuleDataApi/UserDatabase to enforce
// field-level writes. Keeping it dependency-free (QtCore only) lets the schema
// unit test run without QML/WebEngine.
class DataSchema final
{
public:
    enum class Status {
        Missing,  // manifest has no data_schema；v3 起 verifyManifest 已先拒载，此状态只用于解析层自检
        Ok,
        Invalid,
    };

    // 宿主实现的模块平台 API 版本。manifest 的 min_host_api 不得高于它，
    // 否则模块会按不存在的宿主能力运行（A-7：min_host_api 必须真正生效）。
    // ModuleManager::verifyManifest 应改为调用 hostApiSupported()，
    // 见 _audit-2026-11-17/fix/data-done.md 的「需 core-learn 配合」。
    static constexpr int kHostApiVersion = 3;
    static bool hostApiSupported(int minHostApi) {
        return minHostApi >= 1 && minHostApi <= kHostApiVersion;
    }

    // 保留字段名（A-3）：这些键由宿主占用为元数据，模块把它们声明成业务
    // 字段会被 append()/appendBatch() 静默剥离（valid/recorded_at/source/
    // invalid_reason 被 take 掉），造成数据丢失。解析阶段直接拒载。
    static const QStringList &reservedFieldNames();

    struct Field {
        QString name;
        QString type;   // int / double / bool / string / enum
        QString unit;
        bool required = false;
        bool hasMin = false;
        bool hasMax = false;
        double min = 0;
        double max = 0;
        QJsonArray enumValues;
    };

    struct Record {
        QString name;
        QString kind;   // sample / measurement / reading / event
        QString label;
        int retentionDays = 365;
        QHash<QString, Field> fields;
    };

    DataSchema() = default;

    // manifest is the whole manifest.json object; data_schema lives at top level.
    static DataSchema parseManifest(const QJsonObject &manifest, QString *error = nullptr);

    Status status() const { return status_; }
    bool isMissing() const { return status_ == Status::Missing; }
    bool isValid() const { return status_ == Status::Ok; }
    int version() const { return version_; }
    QString errorString() const { return error_; }
    QStringList recordNames() const;
    QStringList kvKeys() const { return kvKeys_; }
    // 方案 §4.4：模块在 data_schema 里声明 attachments 才允许读附件目录。
    bool attachments() const { return attachments_; }
    std::optional<Record> record(const QString &name) const;
    QJsonObject raw() const { return raw_; }

    // Returns an empty string when payload matches the declared record.
    // Error codes (prefix before ':' is stable):
    //   SCHEMA_UNAVAILABLE / SCHEMA_UNKNOWN_RECORD / SCHEMA_UNKNOWN_FIELD
    //   SCHEMA_REQUIRED_MISSING / SCHEMA_TYPE_MISMATCH / SCHEMA_OUT_OF_RANGE
    //   SCHEMA_RECORD_TOO_LARGE
    QString validateRecord(const QString &recordName, const QJsonObject &payload) const;

private:
    Status status_ = Status::Missing;
    QString error_;
    int version_ = 0;
    QHash<QString, Record> records_;
    QStringList kvKeys_;
    bool attachments_ = false;
    QJsonObject raw_;
};
