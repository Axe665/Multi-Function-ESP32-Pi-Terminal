#include "core/DataSchema.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QtTest>

namespace {

QJsonObject manifest(const char *json)
{
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray(json));
    Q_ASSERT(document.isObject());
    return document.object();
}

const char *validManifest()
{
    return R"json({
        "data_schema": {
            "version": 1,
            "records": {
                "measurement.blood_pressure": {
                    "kind": "measurement",
                    "retention_days": 30,
                    "fields": {
                        "systolic": {"type": "int", "min": 40, "max": 260, "required": true},
                        "diastolic": {"type": "int", "min": 20, "max": 200, "required": true},
                        "pulse": {"type": "int"},
                        "note": {"type": "string"},
                        "mode": {"type": "enum", "enum": ["rest", "exercise"]}
                    }
                }
            },
            "kv_keys": ["unit_preference"]
        }
    })json";
}

QJsonObject payload(const char *json)
{
    return QJsonDocument::fromJson(QByteArray(json)).object();
}

}  // namespace

class DataSchemaTest final : public QObject
{
    Q_OBJECT

private slots:
    void parsesValidSchema()
    {
        QString error;
        const DataSchema schema = DataSchema::parseManifest(manifest(validManifest()), &error);
        QVERIFY2(schema.isValid(), qPrintable(error));
        QCOMPARE(schema.version(), 1);
        QCOMPARE(schema.recordNames(), QStringList{QStringLiteral("measurement.blood_pressure")});
        QCOMPARE(schema.kvKeys(), QStringList{QStringLiteral("unit_preference")});

        const auto record = schema.record(QStringLiteral("measurement.blood_pressure"));
        QVERIFY(record.has_value());
        QCOMPARE(record->kind, QStringLiteral("measurement"));
        QCOMPARE(record->retentionDays, 30);
        QVERIFY(record->fields.value(QStringLiteral("systolic")).required);
    }

    void parsesAttachmentsDeclaration()
    {
        QJsonObject root = manifest(validManifest());
        QJsonObject schema = root.value(QStringLiteral("data_schema")).toObject();
        schema.insert(QStringLiteral("attachments"), true);
        root.insert(QStringLiteral("data_schema"), schema);
        QString error;
        const DataSchema parsed = DataSchema::parseManifest(root, &error);
        QVERIFY2(parsed.isValid(), qPrintable(error));
        QVERIFY(parsed.attachments());

        schema.insert(QStringLiteral("attachments"), QStringLiteral("yes"));
        root.insert(QStringLiteral("data_schema"), schema);
        const DataSchema bad = DataSchema::parseManifest(root, &error);
        QVERIFY(!bad.isValid());
        QVERIFY(!error.isEmpty());
    }

    void missingSchemaIsNotAnError()
    {
        const DataSchema schema = DataSchema::parseManifest(QJsonObject{});
        QVERIFY(schema.isMissing());
        QVERIFY(!schema.isValid());
        QCOMPARE(schema.status(), DataSchema::Status::Missing);
    }

    void validatesRecord()
    {
        const DataSchema schema = DataSchema::parseManifest(manifest(validManifest()));
        QVERIFY(schema.isValid());
        const QString record = QStringLiteral("measurement.blood_pressure");

        QCOMPARE(schema.validateRecord(record, payload(R"json({
            "systolic": 120, "diastolic": 80
        })json")), QString());

        QVERIFY(schema.validateRecord(record, payload(R"json({
            "systolic": 120, "diastolic": 80, "pulse": 70, "mode": "rest"
        })json")).isEmpty());
    }

    void rejectsUnknownRecordAndField()
    {
        const DataSchema schema = DataSchema::parseManifest(manifest(validManifest()));
        const QString record = QStringLiteral("measurement.blood_pressure");
        QCOMPARE(schema.validateRecord(QStringLiteral("measurement.other"), payload("{}")),
                 QStringLiteral("SCHEMA_UNKNOWN_RECORD"));

        const QString unknown = schema.validateRecord(record, payload(R"json({
            "systolic": 120, "diastolic": 80, "unknown": 1
        })json"));
        QVERIFY2(unknown.startsWith(QStringLiteral("SCHEMA_UNKNOWN_FIELD:")), qPrintable(unknown));
    }

    void rejectsMissingRequiredAndWrongTypeAndRange()
    {
        const DataSchema schema = DataSchema::parseManifest(manifest(validManifest()));
        const QString record = QStringLiteral("measurement.blood_pressure");

        const QString missing = schema.validateRecord(record, payload(R"json({"systolic": 120})json"));
        QVERIFY2(missing.startsWith(QStringLiteral("SCHEMA_REQUIRED_MISSING:")), qPrintable(missing));

        const QString type = schema.validateRecord(record, payload(R"json({
            "systolic": 120.5, "diastolic": 80
        })json"));
        QVERIFY2(type.startsWith(QStringLiteral("SCHEMA_TYPE_MISMATCH:")), qPrintable(type));

        const QString range = schema.validateRecord(record, payload(R"json({
            "systolic": 300, "diastolic": 80
        })json"));
        QVERIFY2(range.startsWith(QStringLiteral("SCHEMA_OUT_OF_RANGE:")), qPrintable(range));
    }

    void rejectsEnumValueOutsideSet()
    {
        const DataSchema schema = DataSchema::parseManifest(manifest(validManifest()));
        const QString record = QStringLiteral("measurement.blood_pressure");
        const QString invalid = schema.validateRecord(record, payload(R"json({
            "systolic": 120, "diastolic": 80, "mode": "sleep"
        })json"));
        QVERIFY2(invalid.startsWith(QStringLiteral("SCHEMA_TYPE_MISMATCH:")), qPrintable(invalid));
    }

    void rejectsOversizedRecord()
    {
        const DataSchema schema = DataSchema::parseManifest(manifest(validManifest()));
        QJsonObject object;
        object.insert(QStringLiteral("systolic"), 120);
        object.insert(QStringLiteral("diastolic"), 80);
        object.insert(QStringLiteral("note"), QString(9000, QLatin1Char('x')));
        QCOMPARE(schema.validateRecord(QStringLiteral("measurement.blood_pressure"), object),
                 QStringLiteral("SCHEMA_RECORD_TOO_LARGE"));
    }

    void rejectsInvalidSchemaDeclarations()
    {
        const auto parseError = [](const char *json) {
            QString error;
            const DataSchema schema = DataSchema::parseManifest(manifest(json), &error);
            return schema.status() == DataSchema::Status::Invalid && !error.isEmpty();
        };

        QVERIFY(parseError(R"json({"data_schema": {"version": 2, "records": {}}})json"));
        QVERIFY(parseError(R"json({"data_schema": {"version": 1, "records": {
            "sample.foo": {"kind": "measurement", "fields": {"x": {"type": "int"}}}
        }}})json"));
        QVERIFY(parseError(R"json({"data_schema": {"version": 1, "records": {
            "measurement.foo": {"kind": "measurement", "fields": {"x": {"type": "enum"}}}
        }}})json"));
        QVERIFY(parseError(R"json({"data_schema": {"version": 1, "records": {
            "measurement.foo": {"kind": "measurement", "fields": {
                "x": {"type": "int", "min": 10, "max": 1}
            }}
        }}})json"));
        QVERIFY(parseError(R"json({"data_schema": {"version": 1, "records": {
            "measurement.foo": {"kind": "measurement", "fields": {
                "x": {"type": "int", "unknown": true}
            }}
        }}})json"));
    }
};

QTEST_APPLESS_MAIN(DataSchemaTest)
#include "data_schema_test.moc"
