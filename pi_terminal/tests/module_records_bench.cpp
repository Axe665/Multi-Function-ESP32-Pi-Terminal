// Host-only microbenchmark for module_records (P1). Not a CTest: Pi 3B numbers
// must be collected separately; this prints a reproducible host baseline.
#include "core/DataSchema.h"
#include "core/ModuleDataApi.h"
#include "security/UserDatabase.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTextStream>

using namespace security;

namespace {

QJsonObject manifest()
{
    const QByteArray json = R"json({
        "data_schema": {"version": 1, "records": {
            "measurement.blood_pressure": {"kind": "measurement", "retention_days": 365,
                "fields": {
                    "systolic": {"type": "int", "required": true},
                    "diastolic": {"type": "int", "required": true},
                    "measured_at": {"type": "int"}}}}}
    })json";
    return QJsonDocument::fromJson(json).object();
}

}  // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTextStream out(stdout);
    QTemporaryDir dir;
    if (!dir.isValid()) return 2;

    UserDatabase db(dir.path());
    if (!db.openForSession(QStringLiteral("benchuser"), QByteArray(32, 'b'))) return 3;

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    constexpr int kCount = 1000;
    QElapsedTimer timer;
    timer.start();
    for (int i = 0; i < kCount; ++i) {
        const QJsonObject payload{
            {QStringLiteral("systolic"), 120 + (i % 10)},
            {QStringLiteral("diastolic"), 80},
            {QStringLiteral("measured_at"), double(now - (kCount - i) * 1000)}};
        if (!db.appendModuleRecord(83, QStringLiteral("bench-1"),
                                   QStringLiteral("measurement.blood_pressure"),
                                   QStringLiteral("measurement"), 1, 365,
                                   now - (kCount - i) * 1000, now,
                                   QStringLiteral("device.auto"), payload, true)) {
            return 4;
        }
    }
    const qreal insertMs = timer.nsecsElapsed() / 1e6;

    ModuleDataApi api(83, QStringLiteral("bench-1"));
    api.setDatabase(&db);
    api.setDataSchema(DataSchema::parseManifest(manifest()));

    timer.restart();
    const QVariantList rows = api.query(QStringLiteral("measurement.blood_pressure"),
                                        {{QStringLiteral("limit"), 1000}});
    const qreal queryMs = timer.nsecsElapsed() / 1e6;

    timer.restart();
    const QVariantList buckets = api.series(QStringLiteral("measurement.blood_pressure"),
                                            QStringLiteral("systolic"),
                                            {{QStringLiteral("spanMs"), 6LL * 3600 * 1000},
                                             {QStringLiteral("stepMs"), 3600LL * 1000}});
    const qreal seriesMs = timer.nsecsElapsed() / 1e6;

    out << QStringLiteral("{\"rows\":%1,\"query_rows\":%2,\"series_buckets\":%3,"
                          "\"insert_ms\":%4,\"query_ms\":%5,\"series_ms\":%6}\n")
               .arg(kCount).arg(rows.size()).arg(buckets.size())
               .arg(insertMs, 0, 'f', 2).arg(queryMs, 0, 'f', 2).arg(seriesMs, 0, 'f', 2);
    return 0;
}
