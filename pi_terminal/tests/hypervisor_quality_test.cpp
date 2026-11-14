// 方案 §11.4 数据质量指标的端内部分：拒收分类、原始字段拦截、subject 碰撞、
// k 值分布。批次到达率与补传完整率需要边侧对账，不在这里。
#include <QtTest>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include "hypervisor/HypervisorEngine.h"
#include "hypervisor/HypervisorIpc.h"

using namespace hypervisor;

namespace {
constexpr qint64 kNow = 1762693200000LL;

QJsonObject request(const QString &method, const QJsonObject &params)
{
    return ipc::request(ipc::newId(), method, params);
}

QJsonObject recordParams(int moduleId, qint64 ts, QJsonObject payload)
{
    return {{QStringLiteral("record"), QStringLiteral("measurement.blood_pressure")},
            {QStringLiteral("module_id"), moduleId},
            {QStringLiteral("instance"), QStringLiteral("bp-1")},
            {QStringLiteral("kind"), QStringLiteral("measurement")},
            {QStringLiteral("schema_version"), 1},
            {QStringLiteral("recorded_at"), static_cast<double>(ts)},
            {QStringLiteral("source"), QStringLiteral("device")},
            {QStringLiteral("payload"), payload}};
}

QJsonObject validPayload()
{
    return {{QStringLiteral("systolic"), 128},
            {QStringLiteral("diastolic"), 82},
            {QStringLiteral("pulse"), 71},
            {QStringLiteral("measured_at"), static_cast<double>(kNow)}};
}

bool bind(HypervisorEngine &engine, HypervisorEngine::Session &session, const QString &userId)
{
    const QJsonObject response =
        engine.handle(request(QStringLiteral("hello"),
                              {{QStringLiteral("user_id"), userId}}),
                      &session, kNow);
    return response.value(QStringLiteral("ok")).toBool();
}

QJsonObject errorOf(const QJsonObject &response)
{
    return response.value(QStringLiteral("error")).toObject();
}
}  // namespace

class HypervisorQualityTest : public QObject {
    Q_OBJECT
private slots:
    void acceptedRecordIsCounted()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        QVERIFY(bind(engine, session, QStringLiteral("u-accept")));

        const QJsonObject response =
            engine.handle(request(QStringLiteral("record"), recordParams(83, kNow, validPayload())),
                          &session, kNow);
        QVERIFY2(response.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(response).toJson(QJsonDocument::Compact)));

        const HypervisorEngine::QualityCounters &q = engine.qualityCounters();
        QCOMPARE(q.accepted, qint64(1));
        QVERIFY(q.rejected.isEmpty());
        QCOMPARE(q.rawFieldBlocked, qint64(0));
        QCOMPARE(q.subjectCollisions, qint64(0));
    }

    void rejectionIsCountedByCode()
    {
        // 走真实生产路径：包内 data_schema 存在时按 schema 二验并拒未知字段。
        QTemporaryDir modules;
        QVERIFY(modules.isValid());
        QVERIFY(QDir().mkpath(modules.filePath(QStringLiteral("83"))));
        const QByteArray manifest = R"json({
            "id": "com.orpi.bp", "module_id": 83, "platform_api": 3,
            "data_schema": {"version": 1, "records": {
                "measurement.blood_pressure": {"kind": "measurement", "retention_days": 365,
                    "fields": {
                        "systolic": {"type": "int", "min": 40, "max": 260, "required": true},
                        "diastolic": {"type": "int", "min": 20, "max": 200, "required": true},
                        "pulse": {"type": "int", "min": 20, "max": 250},
                        "measured_at": {"type": "int", "required": true}}}}}
        })json";
        QFile file(modules.filePath(QStringLiteral("83/manifest.json")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(manifest);
        file.close();

        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        engine.setModulesDir(modules.path());
        HypervisorEngine::Session session;
        QVERIFY(bind(engine, session, QStringLiteral("u-reject")));

        QJsonObject payload = validPayload();
        payload.insert(QStringLiteral("unknown_field"), 7);
        const QJsonObject response =
            engine.handle(request(QStringLiteral("record"), recordParams(83, kNow, payload)),
                          &session, kNow);
        QVERIFY(!response.value(QStringLiteral("ok")).toBool());
        QCOMPARE(errorOf(response).value(QStringLiteral("code")).toString(),
                 QStringLiteral("SCHEMA_UNKNOWN_FIELD"));
        QCOMPARE(engine.qualityCounters().rejected.value(QStringLiteral("SCHEMA_UNKNOWN_FIELD")),
                 qint64(1));
        QCOMPARE(engine.qualityCounters().accepted, qint64(0));
    }

    // 方案 §8.1：出端载荷里出现 userId/userName/subject 即事故，摄入口必须拒收。
    void rawIdentityFieldsAreBlocked_data()
    {
        QTest::addColumn<QString>("field");
        QTest::newRow("userId") << QStringLiteral("userId");
        QTest::newRow("user_name") << QStringLiteral("user_name");
        QTest::newRow("subject") << QStringLiteral("subject");
        QTest::newRow("email") << QStringLiteral("email");
    }

    void rawIdentityFieldsAreBlocked()
    {
        QFETCH(QString, field);
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        QVERIFY(bind(engine, session, QStringLiteral("u-raw")));

        QJsonObject payload = validPayload();
        payload.insert(field, QStringLiteral("leak"));
        const QJsonObject response =
            engine.handle(request(QStringLiteral("record"), recordParams(83, kNow, payload)),
                          &session, kNow);
        QVERIFY2(!response.value(QStringLiteral("ok")).toBool(),
                 "raw identity field must be rejected");
        QCOMPARE(errorOf(response).value(QStringLiteral("code")).toString(),
                 QStringLiteral("SCHEMA_RAW_IDENTITY_FIELD"));
        QCOMPARE(engine.qualityCounters().rawFieldBlocked, qint64(1));
        QCOMPARE(engine.qualityCounters().accepted, qint64(0));
    }

    // 同一 userId 重复 hello 不应被算成新 subject，更不能算碰撞。
    void repeatedHelloDoesNotDuplicateSubject()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(engine.configureIdentity(dir.path()));

        HypervisorEngine::Session first;
        QVERIFY(bind(engine, first, QStringLiteral("u-same")));
        HypervisorEngine::Session second;
        QVERIFY(bind(engine, second, QStringLiteral("u-same")));

        QCOMPARE(engine.qualityCounters().subjectsSeen, qint64(1));
        QCOMPARE(engine.qualityCounters().subjectCollisions, qint64(0));
    }

    void distinctUsersAreCountedSeparately()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(engine.configureIdentity(dir.path()));

        for (int i = 0; i < 3; ++i) {
            HypervisorEngine::Session session;
            QVERIFY(bind(engine, session, QStringLiteral("u-%1").arg(i)));
        }
        QCOMPARE(engine.qualityCounters().subjectsSeen, qint64(3));
        QCOMPARE(engine.qualityCounters().subjectCollisions, qint64(0));
    }

    void healthCarriesQualityBlock()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        QVERIFY(bind(engine, session, QStringLiteral("u-health")));
        engine.handle(request(QStringLiteral("record"), recordParams(83, kNow, validPayload())),
                      &session, kNow);

        const QJsonObject health =
            engine.handle(request(QStringLiteral("health"), {}), &session, kNow)
                .value(QStringLiteral("result")).toObject();
        QVERIFY2(health.contains(QStringLiteral("quality")),
                 qPrintable(QJsonDocument(health).toJson(QJsonDocument::Compact)));
        const QJsonObject quality = health.value(QStringLiteral("quality")).toObject();
        QCOMPARE(quality.value(QStringLiteral("records")).toObject()
                     .value(QStringLiteral("accepted")).toInt(), 1);
        QCOMPARE(quality.value(QStringLiteral("raw_field_blocked")).toInt(), 0);
        QVERIFY(quality.value(QStringLiteral("subject")).toObject()
                    .contains(QStringLiteral("collisions")));
        const QJsonObject k = quality.value(QStringLiteral("k")).toObject();
        QVERIFY(k.contains(QStringLiteral("gte5_ratio")));
        QVERIFY(k.contains(QStringLiteral("histogram")));
        // 方案 §11.4：没有决策时 ratio 记 0（不是 1.0），用 decisions 区分
        // 「没数据」与「真的不达标」——空态给满分会让缺数据看起来像全部达标。
        QCOMPARE(k.value(QStringLiteral("decisions")).toInt(), 0);
        QCOMPARE(k.value(QStringLiteral("gte5_ratio")).toDouble(), 0.0);
    }

    void resetClearsCounters()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        QVERIFY(bind(engine, session, QStringLiteral("u-reset")));
        engine.handle(request(QStringLiteral("record"), recordParams(83, kNow, validPayload())),
                      &session, kNow);
        QCOMPARE(engine.qualityCounters().accepted, qint64(1));

        engine.resetQualityCounters();
        QCOMPARE(engine.qualityCounters().accepted, qint64(0));
        QCOMPARE(engine.qualityCounters().subjectsSeen, qint64(0));
        QVERIFY(engine.qualityReport().value(QStringLiteral("records")).toObject()
                    .value(QStringLiteral("rejected")).toObject().isEmpty());
    }
};

QTEST_MAIN(HypervisorQualityTest)
#include "hypervisor_quality_test.moc"
