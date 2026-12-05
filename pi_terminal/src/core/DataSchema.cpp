#include "core/DataSchema.h"

#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

#include <cmath>

namespace {

constexpr int kMaxRecordJsonBytes = 8192;
constexpr int kDefaultRetentionDays = 365;

const QRegularExpression &recordPattern()
{
    static const QRegularExpression pattern(QStringLiteral("^[a-z][a-z0-9_]*\\.[a-z][a-z0-9_]*$"));
    return pattern;
}

const QRegularExpression &fieldPattern()
{
    static const QRegularExpression pattern(QStringLiteral("^[a-z][a-z0-9_]*$"));
    return pattern;
}

// kv 键与记录字段名不是同一套命名：模块常写 "ui.theme"、"last-device-model"
// 这类键。原来 kv_keys 复用了 fieldPattern()，这类键根本声明不出来，而写入侧
// ModuleDataApi::keyIsValid 允许 '.'/'-'/大写 —— 两套口径不一致，结果
// KV_INVALID_KEY 永远不可达。这里与写入侧保持逐字一致，改动必须两处同步，
// module_records_test 的 kvRejectsUndeclaredAndOversized 会同时覆盖两侧。
bool kvKeyIsValid(const QString &key)
{
    if (key.isEmpty() || key.size() > 64)
        return false;
    for (const QChar c : key) {
        // 只允许 ASCII：key 会进 SQLite 与 manifest，非 ASCII 会带来
        // 编码/显示两套口径（字段名与记录名同样只接受 ASCII）。
        const ushort u = c.unicode();
        const bool asciiAlnum = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z')
                                || (u >= '0' && u <= '9');
        if (!asciiAlnum && c != QLatin1Char('_') && c != QLatin1Char('-')
            && c != QLatin1Char('.'))
            return false;
    }
    return true;
}

bool isKind(const QString &kind)
{
    return kind == QLatin1String("sample") || kind == QLatin1String("measurement")
        || kind == QLatin1String("reading") || kind == QLatin1String("event");
}

bool isFieldType(const QString &type)
{
    return type == QLatin1String("int") || type == QLatin1String("double")
        || type == QLatin1String("bool") || type == QLatin1String("string")
        || type == QLatin1String("enum");
}

bool integerValue(const QJsonValue &value, double *out = nullptr)
{
    if (!value.isDouble()) return false;
    const double number = value.toDouble();
    if (!std::isfinite(number) || std::floor(number) != number
        || number < -9000000000000000.0 || number > 9000000000000000.0) {
        return false;
    }
    if (out) *out = number;
    return true;
}

bool enumValueMatchesType(const QString &type, const QJsonValue &value)
{
    if (type == QLatin1String("int")) return integerValue(value);
    if (type == QLatin1String("double")) return value.isDouble();
    if (type == QLatin1String("bool")) return value.isBool();
    if (type == QLatin1String("string")) return value.isString();
    return value.isString() || value.isDouble() || value.isBool();
}

}  // namespace

const QStringList &DataSchema::reservedFieldNames()
{
    // A-3：与 ModuleDataApi::append()/appendBatch() 的元数据剥离逻辑保持一致。
    // 改这份表就要同步改 ModuleDataApi 与 module-devkit（validate_data_schema）。
    static const QStringList names{
        QStringLiteral("valid"),          // 行有效性，宿主元数据
        QStringLiteral("recorded_at"),    // 测量时间，宿主元数据（毫秒）
        QStringLiteral("source"),         // 数据来源，宿主按调用路径赋值
        QStringLiteral("invalid_reason"), // valid=false 的原因，宿主元数据
    };
    return names;
}

DataSchema DataSchema::parseManifest(const QJsonObject &manifest, QString *error)
{
    DataSchema schema;
    schema.status_ = Status::Missing;

    const QJsonValue declaration = manifest.value(QStringLiteral("data_schema"));
    if (declaration.isUndefined()) {
        schema.error_ = QStringLiteral("data_schema missing");
        if (error) *error = schema.error_;
        return schema;
    }
    if (!declaration.isObject()) {
        schema.status_ = Status::Invalid;
        schema.error_ = QStringLiteral("data_schema must be an object");
        if (error) *error = schema.error_;
        return schema;
    }

    const QJsonObject object = declaration.toObject();
    schema.raw_ = object;
    schema.status_ = Status::Invalid;

    for (auto it = object.begin(); it != object.end(); ++it) {
        if (it.key() != QLatin1String("version") && it.key() != QLatin1String("records")
            && it.key() != QLatin1String("kv_keys") && it.key() != QLatin1String("attachments")) {
            schema.error_ = QStringLiteral("unknown data_schema key: %1").arg(it.key());
            if (error) *error = schema.error_;
            return schema;
        }
    }

    double version = 0;
    if (!integerValue(object.value(QStringLiteral("version")), &version))
        version = -1;
    if (version != 1) {
        // 独立错误码：宿主只支持 1，高于/低于都拒载并提示升级宿主（A-16：
        // 用户可见错误带中文指引，错误码前缀保持稳定供测试/日志匹配）。
        schema.error_ = QStringLiteral("UNSUPPORTED_VERSION: data_schema.version %1 "
                                       "not supported (host supports 1)；"
                                       "宿主仅支持 data_schema.version=1，请升级宿主机或把包内版本降为 1")
                            .arg(version < 0 ? QStringLiteral("invalid")
                                             : QString::number(static_cast<int>(version)));
        if (error) *error = schema.error_;
        return schema;
    }
    schema.version_ = 1;
    const QJsonValue attachments = object.value(QStringLiteral("attachments"));
    if (!attachments.isUndefined()) {
        if (!attachments.isBool()) {
            schema.error_ = QStringLiteral("data_schema.attachments must be bool");
            if (error) *error = schema.error_;
            return schema;
        }
        schema.attachments_ = attachments.toBool();
    }

    const QJsonValue recordsValue = object.value(QStringLiteral("records"));
    if (!recordsValue.isObject() || recordsValue.toObject().isEmpty()) {
        schema.error_ = QStringLiteral("data_schema.records must be a non-empty object");
        if (error) *error = schema.error_;
        return schema;
    }

    const QJsonObject records = recordsValue.toObject();
    // 契约 data-schema.v1.json 的 maxProperties=128。
    if (records.size() > 128) {
        schema.error_ = QStringLiteral("data_schema.records exceeds 128 entries");
        if (error) *error = schema.error_;
        return schema;
    }
    for (auto recordIt = records.begin(); recordIt != records.end(); ++recordIt) {
        const QString recordName = recordIt.key();
        if (!recordPattern().match(recordName).hasMatch()) {
            schema.error_ = QStringLiteral("invalid record name: %1").arg(recordName);
            if (error) *error = schema.error_;
            return schema;
        }
        if (!recordIt.value().isObject()) {
            schema.error_ = QStringLiteral("record %1 must be an object").arg(recordName);
            if (error) *error = schema.error_;
            return schema;
        }
        const QJsonObject recordObject = recordIt.value().toObject();
        for (auto it = recordObject.begin(); it != recordObject.end(); ++it) {
            if (it.key() != QLatin1String("kind") && it.key() != QLatin1String("label")
                && it.key() != QLatin1String("retention_days") && it.key() != QLatin1String("fields")
                && it.key() != QLatin1String("summary")
                && it.key() != QLatin1String("stale_after")) {
                schema.error_ = QStringLiteral("%1: unknown record key: %2").arg(recordName, it.key());
                if (error) *error = schema.error_;
                return schema;
            }
        }

        const QString kind = recordObject.value(QStringLiteral("kind")).toString();
        if (!isKind(kind)) {
            schema.error_ = QStringLiteral("%1: invalid kind").arg(recordName);
            if (error) *error = schema.error_;
            return schema;
        }
        if (recordName.section(QLatin1Char('.'), 0, 0) != kind) {
            schema.error_ = QStringLiteral("%1: kind must match record prefix").arg(recordName);
            if (error) *error = schema.error_;
            return schema;
        }

        Record record;
        record.name = recordName;
        record.kind = kind;
        record.label = recordObject.value(QStringLiteral("label")).toString();
        if (recordObject.contains(QStringLiteral("label"))) {
            const QJsonValue label = recordObject.value(QStringLiteral("label"));
            if (!label.isString() || label.toString().isEmpty() || label.toString().size() > 64) {
                schema.error_ = QStringLiteral("%1: invalid label").arg(recordName);
                if (error) *error = schema.error_;
                return schema;
            }
        }

        record.retentionDays = kDefaultRetentionDays;
        if (recordObject.contains(QStringLiteral("retention_days"))) {
            double retention = 0;
            if (!integerValue(recordObject.value(QStringLiteral("retention_days")), &retention)
                || retention < 1 || retention > 3650) {
                schema.error_ = QStringLiteral("%1: retention_days must be 1..3650").arg(recordName);
                if (error) *error = schema.error_;
                return schema;
            }
            record.retentionDays = int(retention);
        }

        const QJsonValue fieldsValue = recordObject.value(QStringLiteral("fields"));
        if (!fieldsValue.isObject() || fieldsValue.toObject().isEmpty()) {
            schema.error_ = QStringLiteral("%1: fields must be a non-empty object").arg(recordName);
            if (error) *error = schema.error_;
            return schema;
        }
        const QJsonObject fields = fieldsValue.toObject();
        if (fields.size() > 64) {
            schema.error_ = QStringLiteral("%1: too many fields").arg(recordName);
            if (error) *error = schema.error_;
            return schema;
        }

        for (auto fieldIt = fields.begin(); fieldIt != fields.end(); ++fieldIt) {
            const QString fieldName = fieldIt.key();
            if (fieldName.size() > 64) {
                schema.error_ = QStringLiteral("%1: field name too long: %2").arg(recordName, fieldName);
                if (error) *error = schema.error_;
                return schema;
            }
            if (!fieldPattern().match(fieldName).hasMatch()) {
                schema.error_ = QStringLiteral("%1: invalid field name: %2").arg(recordName, fieldName);
                if (error) *error = schema.error_;
                return schema;
            }
            // A-3：保留名 fail-closed。append()/appendBatch() 会先把这些键
            // 当元数据剥离，声明成业务字段只会静默丢数据，不如解析期就拒载。
            if (reservedFieldNames().contains(fieldName)) {
                schema.error_ = QStringLiteral("SCHEMA_RESERVED_FIELD: %1.%2（valid/recorded_at/"
                                               "source/invalid_reason 由宿主占用，不能声明为业务字段）")
                                    .arg(recordName, fieldName);
                if (error) *error = schema.error_;
                return schema;
            }
            if (!fieldIt.value().isObject()) {
                schema.error_ = QStringLiteral("%1.%2: field must be an object").arg(recordName, fieldName);
                if (error) *error = schema.error_;
                return schema;
            }
            const QJsonObject fieldObject = fieldIt.value().toObject();
            for (auto it = fieldObject.begin(); it != fieldObject.end(); ++it) {
                const QString key = it.key();
                if (key != QLatin1String("type") && key != QLatin1String("unit")
                    && key != QLatin1String("min") && key != QLatin1String("max")
                    && key != QLatin1String("required") && key != QLatin1String("enum")
                    && key != QLatin1String("label") && key != QLatin1String("description")) {
                    schema.error_ = QStringLiteral("%1.%2: unknown field key: %3")
                                        .arg(recordName, fieldName, key);
                    if (error) *error = schema.error_;
                    return schema;
                }
            }

            Field field;
            field.name = fieldName;
            field.type = fieldObject.value(QStringLiteral("type")).toString();
            if (!isFieldType(field.type)) {
                schema.error_ = QStringLiteral("%1.%2: invalid type").arg(recordName, fieldName);
                if (error) *error = schema.error_;
                return schema;
            }
            if (fieldObject.contains(QStringLiteral("required"))) {
                const QJsonValue required = fieldObject.value(QStringLiteral("required"));
                if (!required.isBool()) {
                    schema.error_ = QStringLiteral("%1.%2: required must be bool").arg(recordName, fieldName);
                    if (error) *error = schema.error_;
                    return schema;
                }
                field.required = required.toBool();
            }
            if (fieldObject.contains(QStringLiteral("unit"))) {
                const QJsonValue unit = fieldObject.value(QStringLiteral("unit"));
                if (!unit.isString() || unit.toString().isEmpty() || unit.toString().size() > 32) {
                    schema.error_ = QStringLiteral("%1.%2: invalid unit").arg(recordName, fieldName);
                    if (error) *error = schema.error_;
                    return schema;
                }
                field.unit = unit.toString();
            }
            if (fieldObject.contains(QStringLiteral("min"))) {
                const QJsonValue min = fieldObject.value(QStringLiteral("min"));
                if (!min.isDouble()) {
                    schema.error_ = QStringLiteral("%1.%2: min must be numeric").arg(recordName, fieldName);
                    if (error) *error = schema.error_;
                    return schema;
                }
                field.hasMin = true;
                field.min = min.toDouble();
            }
            if (fieldObject.contains(QStringLiteral("max"))) {
                const QJsonValue max = fieldObject.value(QStringLiteral("max"));
                if (!max.isDouble()) {
                    schema.error_ = QStringLiteral("%1.%2: max must be numeric").arg(recordName, fieldName);
                    if (error) *error = schema.error_;
                    return schema;
                }
                field.hasMax = true;
                field.max = max.toDouble();
            }
            if (field.hasMin && field.hasMax && field.min > field.max) {
                schema.error_ = QStringLiteral("%1.%2: min > max").arg(recordName, fieldName);
                if (error) *error = schema.error_;
                return schema;
            }
            if ((field.type == QLatin1String("bool") || field.type == QLatin1String("string")
                 || field.type == QLatin1String("enum"))
                && (field.hasMin || field.hasMax)) {
                schema.error_ = QStringLiteral("%1.%2: min/max only apply to int/double")
                                    .arg(recordName, fieldName);
                if (error) *error = schema.error_;
                return schema;
            }

            if (fieldObject.contains(QStringLiteral("enum"))) {
                const QJsonValue enumValue = fieldObject.value(QStringLiteral("enum"));
                if (!enumValue.isArray() || enumValue.toArray().isEmpty()
                    || enumValue.toArray().size() > 64) {
                    schema.error_ = QStringLiteral("%1.%2: enum must be a non-empty array")
                                        .arg(recordName, fieldName);
                    if (error) *error = schema.error_;
                    return schema;
                }
                field.enumValues = enumValue.toArray();
                QSet<QString> seen;
                for (const QJsonValue &value : field.enumValues) {
                    if (!enumValueMatchesType(field.type, value)) {
                        schema.error_ = QStringLiteral("%1.%2: enum value type mismatch")
                                            .arg(recordName, fieldName);
                        if (error) *error = schema.error_;
                        return schema;
                    }
                    QJsonArray single;
                    single.append(value);
                    const QString key = QString::fromUtf8(
                        QJsonDocument(single).toJson(QJsonDocument::Compact));
                    if (seen.contains(key)) {
                        schema.error_ = QStringLiteral("%1.%2: duplicate enum value")
                                            .arg(recordName, fieldName);
                        if (error) *error = schema.error_;
                        return schema;
                    }
                    seen.insert(key);
                }
            } else if (field.type == QLatin1String("enum")) {
                schema.error_ = QStringLiteral("%1.%2: type=enum requires enum")
                                    .arg(recordName, fieldName);
                if (error) *error = schema.error_;
                return schema;
            }

            record.fields.insert(fieldName, field);
        }

        // ---- 摘要徽标（宿主「已连接模块」行里的小胶囊）----
        // 一个 record 可声明 1..3 个胶囊：血压拆成「128/82 mmHg」和「62 次/分」，
        // 红外拆成「护栏开 · 无线」和「剩余 87%」。宿主只按声明取字段拼文案，
        // 模块不需要写 JS，也不需要知道界面长什么样。
        int staleAfterSec = 600;
        if (recordObject.contains(QStringLiteral("stale_after"))) {
            double stale = 0;
            if (!integerValue(recordObject.value(QStringLiteral("stale_after")), &stale)
                || stale < 30 || stale > 86400) {
                schema.error_ = QStringLiteral("%1: stale_after must be 30..86400").arg(recordName);
                if (error) *error = schema.error_;
                return schema;
            }
            staleAfterSec = int(stale);
        }
        if (recordObject.contains(QStringLiteral("summary"))) {
            const QJsonValue summaryValue = recordObject.value(QStringLiteral("summary"));
            QJsonArray entries;
            if (summaryValue.isObject()) {
                // 单对象 = 一个胶囊，最常见的写法。
                entries.append(summaryValue);
            } else if (summaryValue.isArray()) {
                entries = summaryValue.toArray();
            } else {
                schema.error_ = QStringLiteral("%1: summary must be an object or array")
                                    .arg(recordName);
                if (error) *error = schema.error_;
                return schema;
            }
            if (entries.isEmpty() || entries.size() > 3) {
                schema.error_ = QStringLiteral("%1: summary needs 1..3 entries").arg(recordName);
                if (error) *error = schema.error_;
                return schema;
            }
            static const QRegularExpression placeholder(
                QStringLiteral("\\{([a-z][a-z0-9_]*)\\}"));
            for (const QJsonValue &entryValue : entries) {
                if (!entryValue.isObject()) {
                    schema.error_ = QStringLiteral("%1: summary entry must be an object")
                                        .arg(recordName);
                    if (error) *error = schema.error_;
                    return schema;
                }
                const QJsonObject entryObject = entryValue.toObject();
                for (auto it = entryObject.begin(); it != entryObject.end(); ++it) {
                    if (it.key() != QLatin1String("fields")
                        && it.key() != QLatin1String("format")
                        && it.key() != QLatin1String("stale_after")) {
                        schema.error_ = QStringLiteral("%1: unknown summary key: %2")
                                            .arg(recordName, it.key());
                        if (error) *error = schema.error_;
                        return schema;
                    }
                }
                const QJsonValue fieldsValue = entryObject.value(QStringLiteral("fields"));
                if (!fieldsValue.isArray() || fieldsValue.toArray().isEmpty()
                    || fieldsValue.toArray().size() > 8) {
                    schema.error_ = QStringLiteral("%1: summary.fields must be 1..8 entries")
                                        .arg(recordName);
                    if (error) *error = schema.error_;
                    return schema;
                }
                Summary summary;
                summary.staleAfterSec = staleAfterSec;
                for (const QJsonValue &fieldValue : fieldsValue.toArray()) {
                    if (!fieldValue.isString()) {
                        schema.error_ = QStringLiteral("%1: summary.fields must be strings")
                                            .arg(recordName);
                        if (error) *error = schema.error_;
                        return schema;
                    }
                    const QString fieldName = fieldValue.toString();
                    if (!record.fields.contains(fieldName)) {
                        schema.error_ = QStringLiteral("%1: summary field not declared: %2")
                                            .arg(recordName, fieldName);
                        if (error) *error = schema.error_;
                        return schema;
                    }
                    if (summary.fields.contains(fieldName)) {
                        schema.error_ = QStringLiteral("%1: duplicate summary field: %2")
                                            .arg(recordName, fieldName);
                        if (error) *error = schema.error_;
                        return schema;
                    }
                    summary.fields.append(fieldName);
                }
                if (entryObject.contains(QStringLiteral("format"))) {
                    const QJsonValue format = entryObject.value(QStringLiteral("format"));
                    if (!format.isString() || format.toString().isEmpty()
                        || format.toString().size() > 120) {
                        schema.error_ = QStringLiteral("%1: summary.format must be 1..120 chars")
                                            .arg(recordName);
                        if (error) *error = schema.error_;
                        return schema;
                    }
                    summary.format = format.toString();
                    // 占位符必须是本胶囊声明过的字段。拼错就装不上，也好过界面上
                    // 直接显示 "{systlic}" 让用户猜。
                    auto matches = placeholder.globalMatch(summary.format);
                    while (matches.hasNext()) {
                        const auto match = matches.next();
                        if (!summary.fields.contains(match.captured(1))) {
                            schema.error_ = QStringLiteral("%1: summary.format references "
                                                           "undeclared field: %2")
                                                .arg(recordName, match.captured(1));
                            if (error) *error = schema.error_;
                            return schema;
                        }
                    }
                }
                if (entryObject.contains(QStringLiteral("stale_after"))) {
                    double stale = 0;
                    if (!integerValue(entryObject.value(QStringLiteral("stale_after")), &stale)
                        || stale < 30 || stale > 86400) {
                        schema.error_ = QStringLiteral("%1: summary.stale_after must be 30..86400")
                                            .arg(recordName);
                        if (error) *error = schema.error_;
                        return schema;
                    }
                    summary.staleAfterSec = int(stale);
                }
                record.summaries.append(summary);
            }
        }

        schema.records_.insert(recordName, record);
    }

    if (object.contains(QStringLiteral("kv_keys"))) {
        const QJsonValue keysValue = object.value(QStringLiteral("kv_keys"));
        if (!keysValue.isArray() || keysValue.toArray().size() > 64) {
            schema.error_ = QStringLiteral("kv_keys must be an array of at most 64 keys");
            if (error) *error = schema.error_;
            return schema;
        }
        QSet<QString> seen;
        for (const QJsonValue &value : keysValue.toArray()) {
            // kv 键与记录字段名不是同一套命名：模块常写 "ui.theme"、"last-device-model"
            // 这类键。原来复用字段名正则（^[a-z][a-z0-9_]*$），这类键根本声明不出来，
            // 而写入侧 ModuleDataApi::keyIsValid 允许 '.'/'-'/大写 —— 两套口径不一致，
            // 结果 KV_INVALID_KEY 永远不可达。这里改成与写入侧完全一致的规则。
            if (!value.isString() || !kvKeyIsValid(value.toString())) {
                schema.error_ = QStringLiteral("invalid kv_keys entry");
                if (error) *error = schema.error_;
                return schema;
            }
            if (seen.contains(value.toString())) {
                schema.error_ = QStringLiteral("duplicate kv_keys entry: %1").arg(value.toString());
                if (error) *error = schema.error_;
                return schema;
            }
            seen.insert(value.toString());
            schema.kvKeys_.append(value.toString());
        }
    }

    schema.status_ = Status::Ok;
    schema.error_.clear();
    if (error) error->clear();
    return schema;
}

QStringList DataSchema::recordNames() const
{
    QStringList names = records_.keys();
    names.sort();
    return names;
}

std::optional<DataSchema::Record> DataSchema::record(const QString &name) const
{
    const auto it = records_.constFind(name);
    if (it == records_.constEnd()) return std::nullopt;
    return it.value();
}

QString DataSchema::validateRecord(const QString &recordName, const QJsonObject &payload) const
{
    if (status_ != Status::Ok) return QStringLiteral("SCHEMA_UNAVAILABLE");
    const auto recordIt = records_.constFind(recordName);
    if (recordIt == records_.constEnd()) return QStringLiteral("SCHEMA_UNKNOWN_RECORD");

    if (QJsonDocument(payload).toJson(QJsonDocument::Compact).size() > kMaxRecordJsonBytes)
        return QStringLiteral("SCHEMA_RECORD_TOO_LARGE");

    for (auto it = payload.begin(); it != payload.end(); ++it) {
        if (!recordIt->fields.contains(it.key()))
            return QStringLiteral("SCHEMA_UNKNOWN_FIELD:") + it.key();
    }

    for (auto fieldIt = recordIt->fields.constBegin(); fieldIt != recordIt->fields.constEnd(); ++fieldIt) {
        const Field &field = fieldIt.value();
        const bool present = payload.contains(field.name) && !payload.value(field.name).isNull();
        if (!present) {
            if (field.required) return QStringLiteral("SCHEMA_REQUIRED_MISSING:") + field.name;
            continue;
        }
        const QJsonValue value = payload.value(field.name);
        if (field.type == QLatin1String("int")) {
            if (!integerValue(value)) return QStringLiteral("SCHEMA_TYPE_MISMATCH:") + field.name;
        } else if (field.type == QLatin1String("double")) {
            if (!value.isDouble()) return QStringLiteral("SCHEMA_TYPE_MISMATCH:") + field.name;
        } else if (field.type == QLatin1String("bool")) {
            if (!value.isBool()) return QStringLiteral("SCHEMA_TYPE_MISMATCH:") + field.name;
        } else if (field.type == QLatin1String("string")) {
            if (!value.isString()) return QStringLiteral("SCHEMA_TYPE_MISMATCH:") + field.name;
        } else if (field.type == QLatin1String("enum")) {
            bool matched = false;
            for (const QJsonValue &allowed : field.enumValues) {
                if (allowed == value) { matched = true; break; }
            }
            if (!matched) return QStringLiteral("SCHEMA_TYPE_MISMATCH:") + field.name;
        } else {
            return QStringLiteral("SCHEMA_TYPE_MISMATCH:") + field.name;
        }

        if ((field.hasMin || field.hasMax) && value.isDouble()) {
            const double number = value.toDouble();
            if ((field.hasMin && number < field.min) || (field.hasMax && number > field.max))
                return QStringLiteral("SCHEMA_OUT_OF_RANGE:") + field.name;
        }
    }

    return {};
}
