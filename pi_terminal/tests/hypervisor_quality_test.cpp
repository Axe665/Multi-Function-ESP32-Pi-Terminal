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

    // D-06（§11.4）：`quality` IPC 是验收脚本与边侧对账的入口，字段名与类型属契约，
    // 改名/改类型（例如计数从 real 变 string）会让下游解析静默失败。
    // 这里逐字段锁存在性 + 类型 + 取值范围，不依赖具体计数（计数由上面几个用例覆盖）。
    void qualityIpcShapeIsStable()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        QVERIFY(bind(engine, session, QStringLiteral("u-shape")));
        engine.handle(request(QStringLiteral("record"), recordParams(83, kNow, validPayload())),
                      &session, kNow);

        const QJsonObject health =
            engine.handle(request(QStringLiteral("health"), {}), &session, kNow)
                .value(QStringLiteral("result")).toObject();
        const QJsonValue qualityValue = health.value(QStringLiteral("quality"));
        QVERIFY2(qualityValue.isObject(),
                 qPrintable(QJsonDocument(health).toJson(QJsonDocument::Compact)));
        const QJsonObject quality = qualityValue.toObject();

        // records：接受量 / 拒收总量 / 按错误码分类。
        const QJsonValue recordsValue = quality.value(QStringLiteral("records"));
        QVERIFY(recordsValue.isObject());
        const QJsonObject records = recordsValue.toObject();
        QVERIFY2(records.value(QStringLiteral("accepted")).isDouble(),
                 "quality.records.accepted 必须是数值");
        QVERIFY2(records.value(QStringLiteral("rejected_total")).isDouble(),
                 "quality.records.rejected_total 必须是数值");
        QVERIFY2(records.value(QStringLiteral("rejected")).isObject(),
                 "quality.records.rejected 必须是对象（错误码 → 计数）");
        const QJsonObject rejected = records.value(QStringLiteral("rejected")).toObject();
        for (auto it = rejected.begin(); it != rejected.end(); ++it) {
            QVERIFY2(it.value().isDouble(),
                     qPrintable(QStringLiteral("quality.records.rejected.%1 必须是数值")
                                    .arg(it.key())));
        }

        // §8.1：原始身份字段拦截计数；非 0 即隐私事故。
        QVERIFY2(quality.value(QStringLiteral("raw_field_blocked")).isDouble(),
                 "quality.raw_field_blocked 必须是数值");

        // subject：见过多少假名 / 64-bit 前缀碰撞次数。
        const QJsonValue subjectValue = quality.value(QStringLiteral("subject"));
        QVERIFY(subjectValue.isObject());
        const QJsonObject subject = subjectValue.toObject();
        QVERIFY2(subject.value(QStringLiteral("seen")).isDouble(),
                 "quality.subject.seen 必须是数值");
        QVERIFY2(subject.value(QStringLiteral("collisions")).isDouble(),
                 "quality.subject.collisions 必须是数值");
        QCOMPARE(subject.value(QStringLiteral("collisions")).toInt(), 0);

        // §11.4：k≥5 分布。空态用 decisions=0 区分「没数据」与「真的不达标」。
        const QJsonValue kValue = quality.value(QStringLiteral("k"));
        QVERIFY(kValue.isObject());
        const QJsonObject k = kValue.toObject();
        QVERIFY2(k.value(QStringLiteral("emitted_batches")).isDouble(),
                 "quality.k.emitted_batches 必须是数值");
        QVERIFY2(k.value(QStringLiteral("suppressed_buckets")).isDouble(),
                 "quality.k.suppressed_buckets 必须是数值");
        QVERIFY2(k.value(QStringLiteral("decisions")).isDouble(),
                 "quality.k.decisions 必须是数值");
        QCOMPARE(k.value(QStringLiteral("decisions")).toInt(), 0);
        QVERIFY2(k.value(QStringLiteral("gte5_ratio")).isDouble(),
                 "quality.k.gte5_ratio 必须是数值");
        const double ratio = k.value(QStringLiteral("gte5_ratio")).toDouble();
        QVERIFY2(ratio >= 0.0 && ratio <= 1.0,
                 qPrintable(QStringLiteral("gte5_ratio=%1 越界").arg(ratio)));
        const QJsonValue histogramValue = k.value(QStringLiteral("histogram"));
        QVERIFY2(histogramValue.isObject(),
                 "quality.k.histogram 必须是对象（k → 桶数）");
        const QJsonObject histogram = histogramValue.toObject();
        for (auto it = histogram.begin(); it != histogram.end(); ++it) {
            bool ok = false;
            it.key().toInt(&ok);
            QVERIFY2(ok, qPrintable(QStringLiteral("histogram 键必须是整数 k：%1").arg(it.key())));
            QVERIFY2(it.value().isDouble(), "histogram 桶数必须是数值");
        }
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
