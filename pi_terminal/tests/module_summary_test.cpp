#include "core/DataSchema.h"
#include "core/ModuleSummaryModel.h"
#include "security/UserDatabase.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

using namespace security;

namespace {

QByteArray keyOf(char c) { return QByteArray(32, c); }

QJsonObject manifestFrom(const char *json)
{
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray(json));
    return document.object();
}

// 血压假模块的 manifest（与 pi_terminal/modules/blood_pressure 同形）：
// 一条 measurement 拆两个胶囊 —— 血压和脉搏。
const char *bloodPressureManifest()
{
    return R"json({
        "data_schema": {
            "version": 1,
            "records": {
                "measurement.blood_pressure": {
                    "kind": "measurement",
                    "retention_days": 365,
                    "stale_after": 300,
                    "summary": [
                        {"fields": ["systolic", "diastolic"],
                         "format": "{systolic}/{diastolic} mmHg"},
                        {"fields": ["pulse"], "format": "{pulse} 次/分"}
                    ],
                    "fields": {
                        "systolic": {"type": "int"},
                        "diastolic": {"type": "int"},
                        "pulse": {"type": "int"}
                    }
                }
            }
        }
    })json";
}

DataSchema::Record bloodPressureRecord()
{
    const DataSchema schema = DataSchema::parseManifest(manifestFrom(bloodPressureManifest()));
    const auto record = schema.record(QStringLiteral("measurement.blood_pressure"));
    Q_ASSERT(record.has_value());
    return *record;
}

}  // namespace

class ModuleSummaryTest final : public QObject
{
    Q_OBJECT

private slots:
    // ---------------------------------------------------------- schema 解析
    void parsesSummaryArray()
    {
        const DataSchema schema = DataSchema::parseManifest(manifestFrom(bloodPressureManifest()));
        QVERIFY2(schema.isValid(), qPrintable(schema.errorString()));
        const auto record = schema.record(QStringLiteral("measurement.blood_pressure"));
        QVERIFY(record.has_value());
        QCOMPARE(record->summaries.size(), 2);
        QCOMPARE(record->summaries.at(0).fields,
                 (QStringList{QStringLiteral("systolic"), QStringLiteral("diastolic")}));
        QCOMPARE(record->summaries.at(0).format, QStringLiteral("{systolic}/{diastolic} mmHg"));
        QCOMPARE(record->summaries.at(0).staleAfterSec, 300);
        QCOMPARE(record->summaries.at(1).fields, QStringList{QStringLiteral("pulse")});
    }

    void parsesSummaryObjectAsSingleBadge()
    {
        const QJsonObject manifest = manifestFrom(R"json({
            "data_schema": {
                "version": 1,
                "records": {
                    "sample.ir_fence": {
                        "kind": "sample",
                        "summary": {"fields": ["enabled"], "format": "护栏{enabled}"},
                        "fields": {"enabled": {"type": "bool"}}
                    }
                }
            }
        })json");
        const DataSchema schema = DataSchema::parseManifest(manifest);
        QVERIFY2(schema.isValid(), qPrintable(schema.errorString()));
        const auto record = schema.record(QStringLiteral("sample.ir_fence"));
        QVERIFY(record.has_value());
        QCOMPARE(record->summaries.size(), 1);
        // 没写 stale_after 时用十分钟的默认值。
        QCOMPARE(record->summaries.at(0).staleAfterSec, 600);
    }

    void rejectsUndeclaredSummaryField()
    {
        const QJsonObject manifest = manifestFrom(R"json({
            "data_schema": {
                "version": 1,
                "records": {
                    "measurement.blood_pressure": {
                        "kind": "measurement",
                        "summary": {"fields": ["systolic", "nope"]},
                        "fields": {"systolic": {"type": "int"}}
                    }
                }
            }
        })json");
        QString error;
        const DataSchema schema = DataSchema::parseManifest(manifest, &error);
        QVERIFY(!schema.isValid());
        QVERIFY2(error.contains(QStringLiteral("summary field not declared")), qPrintable(error));
    }

    void rejectsFormatPlaceholderOutsideFields()
    {
        const QJsonObject manifest = manifestFrom(R"json({
            "data_schema": {
                "version": 1,
                "records": {
                    "measurement.blood_pressure": {
                        "kind": "measurement",
                        "summary": {"fields": ["systolic"], "format": "{diastolic} mmHg"},
                        "fields": {
                            "systolic": {"type": "int"},
                            "diastolic": {"type": "int"}
                        }
                    }
                }
            }
        })json");
        QString error;
        const DataSchema schema = DataSchema::parseManifest(manifest, &error);
        QVERIFY(!schema.isValid());
        QVERIFY2(error.contains(QStringLiteral("references undeclared field")), qPrintable(error));
    }

    void rejectsTooManySummaries()
    {
        const QJsonObject manifest = manifestFrom(R"json({
            "data_schema": {
                "version": 1,
                "records": {
                    "measurement.blood_pressure": {
                        "kind": "measurement",
                        "summary": [{"fields": ["systolic"]}, {"fields": ["systolic"]},
                                    {"fields": ["systolic"]}, {"fields": ["systolic"]}],
                        "fields": {"systolic": {"type": "int"}}
                    }
                }
            }
        })json");
        QString error;
        const DataSchema schema = DataSchema::parseManifest(manifest, &error);
        QVERIFY(!schema.isValid());
        QVERIFY2(error.contains(QStringLiteral("1..3")), qPrintable(error));
    }

    void rejectsOutOfRangeStaleAfter()
    {
        const QJsonObject manifest = manifestFrom(R"json({
            "data_schema": {
                "version": 1,
                "records": {
                    "measurement.blood_pressure": {
                        "kind": "measurement",
                        "stale_after": 5,
                        "fields": {"systolic": {"type": "int"}}
                    }
                }
            }
        })json");
        QString error;
        const DataSchema schema = DataSchema::parseManifest(manifest, &error);
        QVERIFY(!schema.isValid());
        QVERIFY2(error.contains(QStringLiteral("stale_after")), qPrintable(error));
    }

    // ---------------------------------------------------------- 文案渲染
    void composesFormattedBadges()
    {
        const DataSchema::Record record = bloodPressureRecord();
        const QJsonObject payload{{QStringLiteral("systolic"), 128},
                                  {QStringLiteral("diastolic"), 82},
                                  {QStringLiteral("pulse"), 62}};
        QCOMPARE(moduleSummaryBadgeText(record, record.summaries.at(0), payload),
                 QStringLiteral("128/82 mmHg"));
        QCOMPARE(moduleSummaryBadgeText(record, record.summaries.at(1), payload),
                 QStringLiteral("62 次/分"));
    }

    void appendsUnitsWhenFormatMissing()
    {
        const QJsonObject manifest = manifestFrom(R"json({
            "data_schema": {
                "version": 1,
                "records": {
                    "sample.environment": {
                        "kind": "sample",
                        "summary": {"fields": ["temperature_c", "humidity_rh"]},
                        "fields": {
                            "temperature_c": {"type": "double", "unit": "°C"},
                            "humidity_rh": {"type": "int", "unit": "%"}
                        }
                    }
                }
            }
        })json");
        const DataSchema schema = DataSchema::parseManifest(manifest);
        QVERIFY2(schema.isValid(), qPrintable(schema.errorString()));
        const auto record = schema.record(QStringLiteral("sample.environment"));
        QVERIFY(record.has_value());
        const QJsonObject payload{{QStringLiteral("temperature_c"), 26.5},
                                  {QStringLiteral("humidity_rh"), 48}};
        QCOMPARE(moduleSummaryBadgeText(*record, record->summaries.at(0), payload),
                 QStringLiteral("26.5 °C · 48 %"));
    }

    void skipsBadgeWhenFieldMissing()
    {
        const DataSchema::Record record = bloodPressureRecord();
        // 只有收缩压：模板里的 {diastolic} 拼不出来，这个胶囊整条不显示，
        // 而不是显示「128/ mmHg」这种半截数据。
        const QJsonObject payload{{QStringLiteral("systolic"), 128}};
        QVERIFY(moduleSummaryBadgeText(record, record.summaries.at(0), payload).isEmpty());
    }

    void formatsBoolAsOnOff()
    {
        const QJsonObject manifest = manifestFrom(R"json({
            "data_schema": {
                "version": 1,
                "records": {
                    "sample.ir_fence": {
                        "kind": "sample",
                        "summary": {"fields": ["enabled"], "format": "护栏{enabled}"},
                        "fields": {"enabled": {"type": "bool"}}
                    }
                }
            }
        })json");
        const DataSchema schema = DataSchema::parseManifest(manifest);
        const auto record = schema.record(QStringLiteral("sample.ir_fence"));
        QVERIFY(record.has_value());
        QCOMPARE(moduleSummaryBadgeText(*record, record->summaries.at(0),
                                        QJsonObject{{QStringLiteral("enabled"), true}}),
                 QStringLiteral("护栏开"));
        QCOMPARE(moduleSummaryBadgeText(*record, record->summaries.at(0),
                                        QJsonObject{{QStringLiteral("enabled"), false}}),
                 QStringLiteral("护栏关"));
    }

    // ---------------------------------------------------------- 时间文案
    void formatsAbsoluteTime()
    {
        const qint64 now = QDateTime(QDate(2026, 12, 4), QTime(18, 0)).toMSecsSinceEpoch();
        const qint64 sameDay = QDateTime(QDate(2026, 12, 4), QTime(17, 42)).toMSecsSinceEpoch();
        const qint64 yesterday = QDateTime(QDate(2026, 12, 3), QTime(22, 10)).toMSecsSinceEpoch();
        const qint64 older = QDateTime(QDate(2026, 11, 30), QTime(8, 5)).toMSecsSinceEpoch();

        QCOMPARE(moduleSummaryTimeText(sameDay, now), QStringLiteral("17:42"));
        QVERIFY(moduleSummaryTimeText(yesterday, now).endsWith(QStringLiteral("22:10")));
        QCOMPARE(moduleSummaryTimeText(older, now), QStringLiteral("11-30 08:05"));
        QVERIFY(moduleSummaryTimeText(0, now).isEmpty());
    }

    // ---------------------------------------------------------- 最新记录
    void latestModuleRecordsKeepsNewestPerRecord()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.filePath(QStringLiteral("latest")));
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));

        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const auto append = [&](int moduleId, const QString &instance, const QString &record,
                                int systolic, qint64 stamp) {
            return db.appendModuleRecord(moduleId, instance, record, QStringLiteral("measurement"),
                                         1, 365, stamp, stamp, QStringLiteral("device.auto"),
                                         QJsonObject{{QStringLiteral("systolic"), systolic}},
                                         true);
        };
        QVERIFY(append(201, QStringLiteral("bp-1"), QStringLiteral("measurement.blood_pressure"),
                       121, now - 2000));
        QVERIFY(append(201, QStringLiteral("bp-1"), QStringLiteral("measurement.blood_pressure"),
                       128, now - 1000));
        // 同一模块的第二种记录也要各自保留最新一条。
        QVERIFY(append(201, QStringLiteral("bp-1"), QStringLiteral("event.blood_pressure_alert"),
                       0, now - 500));
        // 另一个实例不串档。
        QVERIFY(append(201, QStringLiteral("bp-2"), QStringLiteral("measurement.blood_pressure"),
                       135, now));

        const auto rows = db.latestModuleRecords();
        QCOMPARE(rows.size(), 3);
        for (const auto &row : rows) {
            if (row.instance == QStringLiteral("bp-1")
                && row.record == QStringLiteral("measurement.blood_pressure")) {
                QCOMPARE(row.payload.value(QStringLiteral("systolic")).toInt(), 128);
            }
            if (row.instance == QStringLiteral("bp-2")) {
                QCOMPARE(row.payload.value(QStringLiteral("systolic")).toInt(), 135);
            }
        }
    }
};

QTEST_MAIN(ModuleSummaryTest)
#include "module_summary_test.moc"
