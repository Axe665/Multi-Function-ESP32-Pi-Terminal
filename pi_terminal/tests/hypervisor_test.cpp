#include <QtTest>
#include <QCryptographicHash>
#include <QJsonArray>
#include <algorithm>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSslCertificate>
#include <QTemporaryDir>

#include "hypervisor/FeatureStore.h"
#include "hypervisor/HypervisorEngine.h"
#include "hypervisor/HypervisorIdentity.h"
#include "hypervisor/HypervisorIpc.h"
#include "hypervisor/HypervisorPaths.h"
#include "hypervisor/DeviceAdvertiser.h"
#include "hypervisor/HypervisorAnalyticsStore.h"
#include "hypervisor/HypervisorOutboxSender.h"
#include "hypervisor/HypervisorOutboxSender.h"
#include "hypervisor/HypervisorTextFilter.h"
#include "hypervisor/HypervisorReadStore.h"
#include "hypervisor/RuleEngine.h"
#include "hypervisor/ServerSideAggregator.h"

// 方案 §4.1 / §4.7：宿主侧的两个回归点（只依赖 Qt Core 的两段代码）。
//   - HypervisorRequestTable：请求超时后迟到响应必须被丢弃（reportNow 的 UAF 根因）；
//   - NetworkGate + NetworkPolicy：advice 通道门控与 root 策略文件的往返。
#include "core/HypervisorRequestTable.h"
#include "core/NetworkGate.h"
#include "net/NetworkPolicy.h"

#include <sqlite3.h>

using namespace hypervisor;

namespace {
constexpr qint64 kNow = 1762693200000LL;

QJsonObject payload(int systolic, int diastolic, int pulse, int extra = 0)
{
    QJsonObject object{{QStringLiteral("systolic"), systolic},
                       {QStringLiteral("diastolic"), diastolic},
                       {QStringLiteral("pulse"), pulse},
                       {QStringLiteral("unit"), QStringLiteral("mmHg")}};
    if (extra) object.insert(QStringLiteral("extra"), extra);
    return object;
}

QJsonObject request(const QString &method, const QJsonObject &params, const QString &id = {})
{
    return ipc::request(id.isEmpty() ? ipc::newId() : id, method, params);
}

// 32 hex 假名（真实运行时是 HMAC-SHA256 前 16 字节）。
QString fakeSubject(int index)
{
    return QStringLiteral("%1").arg(index, 2, 16, QLatin1Char('0')).repeated(16);
}

// §4.2 DB 只读直连：建一个最小的 SQLCipher 用户库（schema 与 UserDatabase 一致）。
bool createUserDatabase(const QString &path, const QByteArray &key, int rows, qint64 nowMs,
                        const QString &instance = QStringLiteral("bp-1"))
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    sqlite3 *db = nullptr;
    if (sqlite3_open(QFile::encodeName(path).constData(), &db) != SQLITE_OK) return false;
    sqlite3_key(db, key.constData(), key.size());
    static const char kSchema[] =
        "CREATE TABLE IF NOT EXISTS module_records("
        " id INTEGER PRIMARY KEY AUTOINCREMENT, module_id INTEGER NOT NULL,"
        " instance TEXT NOT NULL, record TEXT NOT NULL, kind TEXT NOT NULL,"
        " schema_version INTEGER NOT NULL, retention_days INTEGER NOT NULL DEFAULT 365,"
        " recorded_at INTEGER NOT NULL, received_at INTEGER NOT NULL,"
        " source TEXT NOT NULL DEFAULT 'unknown', payload TEXT NOT NULL,"
        " valid INTEGER NOT NULL DEFAULT 1)";
    bool ok = sqlite3_exec(db, kSchema, nullptr, nullptr, nullptr) == SQLITE_OK;
    static const char kInsert[] =
        "INSERT INTO module_records(module_id, instance, record, kind, schema_version,"
        " retention_days, recorded_at, received_at, source, payload, valid)"
        " VALUES(83,?,'measurement.blood_pressure','sample',1,365,?,?,'device',?,1)";
    const QByteArray body = R"({"systolic":150,"diastolic":95,"pulse":105})";
    const QByteArray instanceUtf8 = instance.toUtf8();
    for (int i = 0; ok && i < rows; ++i) {
        sqlite3_stmt *stmt = nullptr;
        if (sqlite3_prepare_v2(db, kInsert, -1, &stmt, nullptr) != SQLITE_OK) { ok = false; break; }
        const qint64 ts = nowMs - i * 60000;
        sqlite3_bind_text(stmt, 1, instanceUtf8.constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 2, ts);
        sqlite3_bind_int64(stmt, 3, ts);
        sqlite3_bind_text(stmt, 4, body.constData(), body.size(), SQLITE_TRANSIENT);
        ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
    }
    sqlite3_close(db);
    return ok;
}

QJsonObject recordParams(int moduleId, qint64 ts, const QJsonObject &body = payload(150, 95, 105))
{
    return {{QStringLiteral("record"), QStringLiteral("measurement.blood_pressure")},
            {QStringLiteral("module_id"), moduleId},
            {QStringLiteral("module_instance"), QStringLiteral("bp-1")},
            {QStringLiteral("ts_ms"), static_cast<double>(ts)},
            {QStringLiteral("source"), QStringLiteral("device")},
            {QStringLiteral("payload"), body}};
}
}  // namespace

class HypervisorTest : public QObject {
    Q_OBJECT
private:
    QTemporaryDir *stateDir_ = nullptr;

private slots:
    void initTestCase()
    {
        stateDir_ = new QTemporaryDir;
        QVERIFY(stateDir_->isValid());
        // 隔离 device-salt，避免污染真实 XDG state。
        qputenv("ORANGE_PI_HV_STATE_DIR", stateDir_->path().toUtf8());
    }

    void cleanupTestCase()
    {
        qunsetenv("ORANGE_PI_HV_STATE_DIR");
        delete stateDir_;
        stateDir_ = nullptr;
    }

    // 方案 §4.2：subject = HMAC-SHA256(device_salt, userId)[0:16]，32 hex 且稳定。
    void deviceIdentityPseudonymizes()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        DeviceIdentity first;
        QString error;
        QVERIFY2(first.loadOrCreate(dir.path(), &error), qPrintable(error));
        QVERIFY(first.valid());
        const QString a = first.subjectFor(QStringLiteral("user-a"));
        const QString b = first.subjectFor(QStringLiteral("user-b"));
        QCOMPARE(a.size(), 16);
        QCOMPARE(b.size(), 16);
        QVERIFY(a != b);
        QCOMPARE(first.saltPath(), dir.filePath(QStringLiteral("device-salt")));
        QVERIFY(QFile::exists(first.saltPath()));

        DeviceIdentity again;
        QVERIFY(again.loadOrCreate(dir.path(), &error));
        QCOMPARE(again.subjectFor(QStringLiteral("user-a")), a);

        DeviceIdentity other;
        QTemporaryDir dir2;
        QVERIFY(other.loadOrCreate(dir2.path(), &error));
        QVERIFY(other.subjectFor(QStringLiteral("user-a")) != a);
    }

    // health 暴露 identity 状态与新增方法能力。
    void healthReportsIdentityAndCapabilities()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        const QJsonObject health = engine.handle(request(QStringLiteral("health"), {}), nullptr, kNow);
        QVERIFY(health.value(QStringLiteral("ok")).toBool());
        const QJsonObject identity = health.value(QStringLiteral("result")).toObject()
                                         .value(QStringLiteral("identity")).toObject();
        QVERIFY(identity.value(QStringLiteral("ready")).toBool());
        QCOMPARE(identity.value(QStringLiteral("kind")).toString(), QStringLiteral("hmac16"));

        HypervisorEngine::Session session;
        const QJsonObject hello = engine.handle(
            request(QStringLiteral("hello"), {{QStringLiteral("user_id"), QStringLiteral("u1")}}),
            &session, kNow);
        const QJsonArray capabilities = hello.value(QStringLiteral("result")).toObject()
                                            .value(QStringLiteral("capabilities")).toArray();
        QVERIFY(capabilities.contains(QStringLiteral("advice.req")));
        QVERIFY(capabilities.contains(QStringLiteral("report.now")));
    }

    // advice.req 是 advise 的别名（方案 §4.1 的方法名）。
    void adviceReqAliasMatchesAdvise()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        QVERIFY(engine.handle(request(QStringLiteral("hello"),
                                      {{QStringLiteral("user_id"), QStringLiteral("u1")}}),
                              &session, kNow).value(QStringLiteral("ok")).toBool());
        const QJsonObject recorded = engine.handle(request(QStringLiteral("record"), recordParams(83, kNow)),
                                                   &session, kNow);
        QVERIFY2(recorded.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(recorded).toJson(QJsonDocument::Compact)));
        const QJsonObject alias = engine.handle(
            request(QStringLiteral("advice.req"), {{QStringLiteral("module_id"), 83}}), &session, kNow);
        const QJsonObject plain = engine.handle(
            request(QStringLiteral("advise"), {{QStringLiteral("module_id"), 83}}), &session, kNow);
        // record 命中会消耗冷却，advise 不消耗；两次都应返回 NO_ADVICE，且别名与原名一致。
        QCOMPARE(alias.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toString(),
                 plain.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toString());
        QCOMPARE(alias.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toString(),
                 QStringLiteral("NO_ADVICE"));
    }

    // report.now 立即 flush 一次 outbox（方案 §4.1）。
    void reportNowFlushesOutbox()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        HypervisorEngine::Session sessions[5];
        for (int i = 0; i < 5; ++i) {
            sessions[i].bound = true;
            sessions[i].userKey = fakeSubject(i);
            const QJsonObject recorded = engine.handle(request(QStringLiteral("record"), recordParams(83, kNow)),
                                                       &sessions[i], kNow);
            QVERIFY2(recorded.value(QStringLiteral("ok")).toBool(),
                     qPrintable(QJsonDocument(recorded).toJson(QJsonDocument::Compact)));
        }
        // outbox 在数据就绪后才启用：避免 record 的自动 flush 提前写出。
        engine.setServerSideOutbox(dir.filePath(QStringLiteral("outbox.jsonl")),
                                    QStringLiteral("dev-1"), QStringLiteral("edge-1"));
        // 方案 §0.2：群体分析默认关，必须经 privacy.set 显式开启才会写 L2 聚合。
        const QJsonObject privacy = engine.handle(
            request(QStringLiteral("privacy.set"),
                    QJsonObject{{QStringLiteral("group_analytics"), true}}),
            &sessions[0], kNow);
        QVERIFY2(privacy.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(privacy).toJson(QJsonDocument::Compact)));
        const QJsonObject response = engine.handle(
            request(QStringLiteral("report.now"), {}), &sessions[0], kNow);
        QVERIFY2(response.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(response).toJson(QJsonDocument::Compact)));
        const QJsonObject health = engine.handle(request(QStringLiteral("health"), {}), nullptr, kNow);
        QVERIFY2(response.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("written")).toInt() == 3,
                 qPrintable(QStringLiteral("response=%1 health=%2")
                                .arg(QString::fromUtf8(QJsonDocument(response).toJson(QJsonDocument::Compact)),
                                     QString::fromUtf8(QJsonDocument(health).toJson(QJsonDocument::Compact)))));
    }

    // 方案 §0.2/§8.3：群体分析默认关；关闭时不产生、不发送 L2 聚合。
    void groupAnalyticsDefaultsOffAndBlocksOutbox()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        HypervisorEngine::Session sessions[5];
        for (int i = 0; i < 5; ++i) {
            sessions[i].bound = true;
            sessions[i].userKey = fakeSubject(i);
            const QJsonObject recorded = engine.handle(request(QStringLiteral("record"), recordParams(83, kNow)),
                                                       &sessions[i], kNow);
            QVERIFY2(recorded.value(QStringLiteral("ok")).toBool(),
                     qPrintable(QJsonDocument(recorded).toJson(QJsonDocument::Compact)));
        }
        // 默认值：health 明确报 false，且未开启前 report.now 不写任何聚合。
        const QJsonObject before = engine.handle(request(QStringLiteral("health"), {}), nullptr, kNow);
        QCOMPARE(before.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("group_analytics")).toBool(), false);
        const QString outbox = dir.filePath(QStringLiteral("outbox.jsonl"));
        engine.setServerSideOutbox(outbox, QStringLiteral("dev-1"), QStringLiteral("edge-1"));
        const QJsonObject reported = engine.handle(
            request(QStringLiteral("report.now"), {}), &sessions[0], kNow);
        QVERIFY2(reported.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(reported).toJson(QJsonDocument::Compact)));
        QCOMPARE(reported.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("written")).toInt(), 0);
        QVERIFY(!QFile::exists(outbox));

        // 显式开启后同一批数据写出 3 条匿名聚合。
        const QJsonObject enabled = engine.handle(
            request(QStringLiteral("privacy.set"),
                    QJsonObject{{QStringLiteral("group_analytics"), true}}),
            &sessions[0], kNow);
        QVERIFY2(enabled.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(enabled).toJson(QJsonDocument::Compact)));
        QCOMPARE(enabled.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("group_analytics")).toBool(), true);
        const QJsonObject again = engine.handle(
            request(QStringLiteral("report.now"), {}), &sessions[0], kNow);
        QCOMPARE(again.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("written")).toInt(), 3);

        // 再关掉：health 立刻反映，后续 report 不再新增。
        const QJsonObject disabled = engine.handle(
            request(QStringLiteral("privacy.set"),
                    QJsonObject{{QStringLiteral("group_analytics"), false}}),
            &sessions[0], kNow);
        QVERIFY(disabled.value(QStringLiteral("ok")).toBool());
        QCOMPARE(engine.handle(request(QStringLiteral("health"), {}), nullptr, kNow)
                     .value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("group_analytics")).toBool(), false);
        const QJsonObject afterOff = engine.handle(
            request(QStringLiteral("report.now"), {}), &sessions[0], kNow);
        QCOMPARE(afterOff.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("written")).toInt(), 0);
    }

    // 方案 §4.1：系统级 socket → 共享 device-key；用户级 socket → 本地 key。
    void socketScopeSelectsIdentitySource()
    {
        QVERIFY(isSystemScopedSocket(QStringLiteral("/run/mt-hypervisor/hypervisor.sock")));
        QVERIFY(isSystemScopedSocket(QStringLiteral("/run/hypervisord.sock")));
        QVERIFY(isSystemScopedSocket(QString()));
        QVERIFY(!isSystemScopedSocket(QStringLiteral("/run/user/1000/mt-hypervisor/hypervisor.sock")));
        QVERIFY(!isSystemScopedSocket(QStringLiteral("/tmp/hv-user.sock")));
    }

    void privacySetRequiresSessionAndValidatesArgument()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        const QJsonObject noSession = engine.handle(
            request(QStringLiteral("privacy.set"),
                    QJsonObject{{QStringLiteral("group_analytics"), true}}),
            nullptr, kNow);
        QCOMPARE(noSession.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(noSession.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("NO_SESSION"));
        HypervisorEngine::Session session;
        session.bound = true;
        session.userKey = fakeSubject(0);
        const QJsonObject bad = engine.handle(
            request(QStringLiteral("privacy.set"),
                    QJsonObject{{QStringLiteral("group_analytics"), QStringLiteral("yes")}}),
            &session, kNow);
        QCOMPARE(bad.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(bad.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("INVALID_ARGUMENT"));
        QVERIFY(!engine.groupAnalyticsEnabled());
    }

    // 方案 §4.2：daemon 按模块包内 schema 复核 record（防篡改宿主）。
    void schemaRecheckRejectsTamperedRecord()
    {
        QTemporaryDir modules;
        QVERIFY(modules.isValid());
        QVERIFY(QDir().mkpath(modules.filePath(QStringLiteral("83"))));
        const QByteArray manifest = R"({
            "id":"com.orpi.bp","module_id":83,"platform_api":2,
            "data_schema":{
              "version":1,
              "records":{
                "measurement.blood_pressure":{
                  "kind":"measurement",
                  "fields":{
                    "systolic":{"type":"int","min":40,"max":260,"required":true},
                    "diastolic":{"type":"int","min":20,"max":200,"required":true},
                    "pulse":{"type":"int","min":20,"max":250},
                    "unit":{"type":"string"}
                  }
                }
              }
            }})";
        QFile file(modules.filePath(QStringLiteral("83/manifest.json")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(manifest);
        file.close();

        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        engine.setModulesDir(modules.path());
        HypervisorEngine::Session session;
        session.bound = true;
        session.userKey = fakeSubject(0);

        const auto record = [&](const QJsonObject &payload, const QString &recordName = {}) {
            QJsonObject params = recordParams(83, kNow, payload);
            if (!recordName.isEmpty()) params.insert(QStringLiteral("record"), recordName);
            return engine.handle(request(QStringLiteral("record"), params), &session, kNow);
        };
        const auto codeOf = [](const QJsonObject &response) {
            return response.value(QStringLiteral("error")).toObject()
                           .value(QStringLiteral("code")).toString();
        };

        QVERIFY2(record(payload(150, 95, 105)).value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(record(payload(150, 95, 105))).toJson(QJsonDocument::Compact)));
        QJsonObject evil = payload(150, 95, 105);
        evil.insert(QStringLiteral("injected"), 1);
        QCOMPARE(codeOf(record(evil)), QStringLiteral("SCHEMA_UNKNOWN_FIELD"));
        QCOMPARE(codeOf(record(QJsonObject{{QStringLiteral("pulse"), 80}})),
                 QStringLiteral("SCHEMA_REQUIRED_MISSING"));
        QCOMPARE(codeOf(record(payload(400, 95, 105))), QStringLiteral("SCHEMA_OUT_OF_RANGE"));
        QCOMPARE(codeOf(record(payload(150, 95, 105), QStringLiteral("measurement.unknown"))),
                 QStringLiteral("SCHEMA_UNKNOWN_RECORD"));
        // 没有 manifest 的模块回退通用校验，不因缺包而拒收。
        QVERIFY(engine.handle(request(QStringLiteral("record"), recordParams(84, kNow)),
                              &session, kNow).value(QStringLiteral("ok")).toBool());
    }

    // 方案 §8.4：证书固定；空 pin 不再无条件放行（是否退回 CA 校验由调用方
    // 显式判定），非空 pin 必须匹配证书 SHA256。
    void certificatePinMatches()
    {
        const QSslCertificate empty;
        QVERIFY(!DeviceIdentity::certificateMatchesPin(empty, QString()));
        QVERIFY(!DeviceIdentity::certificateMatchesPin(empty, QStringLiteral("00")));
    }

    // 方案 §4.6：同一 subject×metric×1h 只贡献一次。
    void oneHourContributionIsDeduplicated()
    {
        FeatureStore store;
        RecordInput input;
        input.record = QStringLiteral("measurement.blood_pressure");
        input.moduleId = 83;
        input.moduleInstance = QStringLiteral("bp-1");
        input.payload = payload(150, 95, 105);
        for (int user = 0; user < 5; ++user) {
            for (int i = 2; i >= 0; --i) {
                input.tsMs = kNow - i * 60000;
                QVERIFY(store.ingest(fakeSubject(user), input, kNow).accepted);
            }
        }
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ServerSideAggregator aggregator;
        aggregator.setOutbox(dir.filePath(QStringLiteral("outbox.jsonl")),
                             QStringLiteral("dev-1"), QStringLiteral("edge-1"));
        aggregator.setJsonlEnabled(true);
        QCOMPARE(aggregator.flush(store, kNow, true), 3);
        // 同一小时再次 flush：所有 subject 已贡献过，不应重复写出。
        QCOMPARE(aggregator.flush(store, kNow, true), 0);
    }

    // 方案 §4.2：近 7 天同时段基线。实时通道仍 24h，历史点走 backfill。
    void backfillFeedsSevenDayBaseline()
    {
        FeatureStore store;
        RecordInput input;
        input.record = QStringLiteral("measurement.blood_pressure");
        input.moduleId = 83;
        input.moduleInstance = QStringLiteral("bp-1");
        input.payload = payload(150, 95, 105);

        // 7 天前、同一日时段的三个基线点：90/100/110。
        const double baseline[] = {90.0, 100.0, 110.0};
        for (int i = 0; i < 3; ++i) {
            input.tsMs = kNow - 7LL * 24 * 60 * 60 * 1000 + 10LL * 60 * 1000 + i * 60000;
            QJsonObject body = payload(150, 95, 105);
            body.insert(QStringLiteral("systolic"), baseline[i]);
            input.payload = body;
            QVERIFY2(store.ingest(QStringLiteral("u1"), input, kNow, true).accepted,
                     "backfill 应接受 7 天内的历史点");
        }
        // 实时通道拒绝同一个历史点。
        const FeatureStore::IngestResult rejected = store.ingest(QStringLiteral("u1"), input, kNow, false);
        QVERIFY(!rejected.accepted);

        // 当前 5 min 三个点：150。
        input.payload = payload(150, 95, 105);
        for (int i = 2; i >= 0; --i) {
            input.tsMs = kNow - i * 60000;
            QVERIFY(store.ingest(QStringLiteral("u1"), input, kNow).accepted);
        }
        const FeatureSnapshot snapshot = store.snapshotForModule(QStringLiteral("u1"), 83, kNow);
        const MetricFeature *systolic = nullptr;
        for (const MetricFeature &metric : snapshot.metrics)
            if (metric.metric.endsWith(QStringLiteral("systolic"))) systolic = &metric;
        QVERIFY(systolic);
        const WindowFeature five = systolic->windows.value(QStringLiteral("5m"));
        QCOMPARE(five.n, 3);
        QCOMPARE(five.mean, 150.0);
        // 基线 mean=100、std≈8.16，z=(150-100)/std 应明显大于 1。
        QVERIFY2(five.z > 1.0, qPrintable(QStringLiteral("z=%1").arg(five.z)));
    }

    // Engine 层：record 带 backfill=true 才允许历史点。
    void engineAcceptsBackfillFlag()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        QVERIFY(engine.handle(request(QStringLiteral("hello"),
                                      {{QStringLiteral("user_id"), QStringLiteral("u1")}}),
                              &session, kNow).value(QStringLiteral("ok")).toBool());
        QJsonObject params = recordParams(83, kNow - 3LL * 24 * 60 * 60 * 1000);
        QVERIFY(!engine.handle(request(QStringLiteral("record"), params), &session, kNow)
                     .value(QStringLiteral("ok")).toBool());
        params.insert(QStringLiteral("backfill"), true);
        QVERIFY(engine.handle(request(QStringLiteral("record"), params), &session, kNow)
                    .value(QStringLiteral("ok")).toBool());
    }

    void featuresCarryStdAndWindowBounds()
    {
        FeatureStore store;
        RecordInput input;
        input.record = QStringLiteral("measurement.blood_pressure");
        input.moduleId = 83;
        input.moduleInstance = QStringLiteral("bp-1");
        input.payload = payload(150, 95, 105);
        for (int i = 2; i >= 0; --i) {
            input.tsMs = kNow - i * 60000;
            QVERIFY(store.ingest(QStringLiteral("u1"), input, kNow).accepted);
        }
        const FeatureSnapshot snapshot = store.snapshotForModule(QStringLiteral("u1"), 83, kNow);
        QCOMPARE(snapshot.metrics.size(), 3);
        const WindowFeature five = snapshot.metrics.first().windows.value(QStringLiteral("5m"));
        QCOMPARE(five.windowMs, 5LL * 60 * 1000);
        QCOMPARE(five.windowStartMs, kNow - 5LL * 60 * 1000);
        QCOMPARE(five.std, 0.0);   // 三条同值
        // 无 7 天基线数据时 z 保持 0，不伪造异常。
        QCOMPARE(five.z, 0.0);
    }

    void ipcFrameRoundTrip()
    {
        const QJsonObject message = request(QStringLiteral("hello"), {});
        const QByteArray frame = ipc::encode(message);
        QVERIFY(!frame.isEmpty());
        const QJsonObject decoded = ipc::decode(frame);
        QCOMPARE(decoded.value(QStringLiteral("method")).toString(), QStringLiteral("hello"));
        QVERIFY(decoded.value(QStringLiteral("id")).toString().size() == 36);
        QVERIFY(ipc::validId(decoded.value(QStringLiteral("id")).toString()));
    }

    void ipcRejectsBadFrames()
    {
        QString error;
        QVERIFY(ipc::decode(QByteArray("bad"), &error).isEmpty());
        QVERIFY(!error.isEmpty());
        QByteArray frame = ipc::encode(request(QStringLiteral("health"), {}));
        frame[0] = 0;
        frame[1] = 0;
        QVERIFY(ipc::decode(frame).isEmpty());
    }

    // 方案 §4.1：单帧 >64 KiB 时分片，收齐后还原；小消息仍是单帧。
    void ipcFragmentsReassembleLargeMessage()
    {
        QJsonObject message = request(QStringLiteral("record"), {});
        message.insert(QStringLiteral("blob"), QString(80 * 1024, QLatin1Char('x')));
        QString error;
        const QVector<QByteArray> frames = ipc::encodeFragments(message, &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QVERIFY(frames.size() >= 2);
        ipc::FragmentAssembler assembler;
        QJsonObject reassembled;
        for (const QByteArray &frame : frames) {
            QVERIFY(frame.size() <= ipc::kMaxFrameBytes + 4);
            const QJsonObject decoded = ipc::decode(frame, &error);
            QVERIFY2(!decoded.isEmpty(), qPrintable(error));
            bool done = false;
            reassembled = assembler.feed(decoded, &done, &error);
            if (!done) QVERIFY(reassembled.isEmpty());
        }
        QVERIFY2(!reassembled.isEmpty(), qPrintable(error));
        QCOMPARE(reassembled.value(QStringLiteral("blob")).toString().size(), 80 * 1024);
        QCOMPARE(reassembled.value(QStringLiteral("id")).toString(),
                 message.value(QStringLiteral("id")).toString());
        QCOMPARE(assembler.pendingCount(), 0);

        const QVector<QByteArray> single =
            ipc::encodeFragments(request(QStringLiteral("health"), {}), &error);
        QCOMPARE(single.size(), 1);
        QVERIFY(error.isEmpty());
    }

    // 方案 §4.1：record 带 instance/kind/schema_version/recorded_at，并回 ack。
    void recordCarriesKindSchemaVersionAndAck()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        QVERIFY(engine.handle(request(QStringLiteral("hello"),
                                      {{QStringLiteral("user_id"), QStringLiteral("u-fields")}}),
                              &session, kNow).value(QStringLiteral("ok")).toBool());
        QJsonObject params = recordParams(83, kNow);
        params.remove(QStringLiteral("module_instance"));
        params.remove(QStringLiteral("ts_ms"));
        params.insert(QStringLiteral("instance"), QStringLiteral("bp-2"));
        params.insert(QStringLiteral("kind"), QStringLiteral("event"));
        params.insert(QStringLiteral("schema_version"), 2);
        params.insert(QStringLiteral("recorded_at"), static_cast<double>(kNow));
        const QJsonObject response = engine.handle(request(QStringLiteral("record"), params), &session, kNow);
        QVERIFY2(response.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(response).toJson(QJsonDocument::Compact)));
        const QJsonObject result = response.value(QStringLiteral("result")).toObject();
        QCOMPARE(result.value(QStringLiteral("kind")).toString(), QStringLiteral("event"));
        QCOMPARE(result.value(QStringLiteral("schema_version")).toString(), QStringLiteral("2"));
        QCOMPARE(result.value(QStringLiteral("ack")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("OK"));

        QJsonObject bad = params;
        bad.insert(QStringLiteral("kind"), QStringLiteral("raw"));
        QCOMPARE(engine.handle(request(QStringLiteral("record"), bad), &session, kNow)
                     .value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("INVALID_ARGUMENT"));
        bad = params;
        bad.insert(QStringLiteral("schema_version"), QStringLiteral("v1"));
        QCOMPARE(engine.handle(request(QStringLiteral("record"), bad), &session, kNow)
                     .value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("INVALID_ARGUMENT"));
    }

    // 方案 §4.5：L1-out 只出 mean/slope/z/n/window，不出 subject/min/max/原始值。
    void featuresExportOnlyL1Out()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        QVERIFY(engine.handle(request(QStringLiteral("hello"),
                                      {{QStringLiteral("user_id"), QStringLiteral("u-l1out")}}),
                              &session, kNow).value(QStringLiteral("ok")).toBool());
        for (int i = 0; i < 3; ++i) {
            QVERIFY(engine.handle(request(QStringLiteral("record"), recordParams(83, kNow - i * 60000)),
                                  &session, kNow).value(QStringLiteral("ok")).toBool());
        }
        QJsonObject params{{QStringLiteral("module_id"), 83},
                           {QStringLiteral("window_ms"), 300000}};
        const QJsonObject response = engine.handle(request(QStringLiteral("features.req"), params),
                                                   &session, kNow);
        QVERIFY2(response.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(response).toJson(QJsonDocument::Compact)));
        const QJsonObject result = response.value(QStringLiteral("result")).toObject();
        QCOMPARE(result.value(QStringLiteral("data_class")).toString(), QStringLiteral("L1-out"));
        const QJsonArray metrics = result.value(QStringLiteral("metrics")).toArray();
        QVERIFY(!metrics.isEmpty());
        for (const QJsonValue &value : metrics) {
            const QJsonObject metric = value.toObject();
            QVERIFY(metric.contains(QStringLiteral("metric")));
            QVERIFY(metric.contains(QStringLiteral("n")));
            QVERIFY(metric.contains(QStringLiteral("mean")));
            QVERIFY(metric.contains(QStringLiteral("slope")));
            QVERIFY(metric.contains(QStringLiteral("z")));
            QVERIFY(metric.contains(QStringLiteral("window_ms")));
            // 出端字段白名单：这几个键出现即视为事故。
            QVERIFY(!metric.contains(QStringLiteral("min")));
            QVERIFY(!metric.contains(QStringLiteral("max")));
            QVERIFY(!metric.contains(QStringLiteral("subject")));
            QVERIFY(!metric.contains(QStringLiteral("user_id")));
        }

        params.insert(QStringLiteral("window_ms"), 12345);
        QCOMPARE(engine.handle(request(QStringLiteral("features.req"), params), &session, kNow)
                     .value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("INVALID_ARGUMENT"));
        params.insert(QStringLiteral("window_ms"), 300000);
        params.insert(QStringLiteral("module_id"), 84);
        QCOMPARE(engine.handle(request(QStringLiteral("features.req"), params), &session, kNow)
                     .value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("NO_DATA"));
    }

    // 方案 §4.2 第 1 条：daemon 侧按包内 schema 再验一次 payload。
    void recordPayloadIsRevalidated()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        QVERIFY(engine.handle(request(QStringLiteral("hello"),
                                      {{QStringLiteral("user_id"), QStringLiteral("u-payload")}}),
                              &session, kNow).value(QStringLiteral("ok")).toBool());
        const auto code = [&engine, &session](const QJsonObject &params, qint64 now) {
            return engine.handle(request(QStringLiteral("record"), params), &session, now)
                .value(QStringLiteral("error")).toObject()
                .value(QStringLiteral("code")).toString();
        };

        QJsonObject nested = recordParams(83, kNow + 1000);
        nested.insert(QStringLiteral("payload"),
                      QJsonObject{{QStringLiteral("systolic"), 150},
                                  {QStringLiteral("diastolic"), 95},
                                  {QStringLiteral("nested"), QJsonObject{{QStringLiteral("x"), 1}}}});
        QCOMPARE(code(nested, kNow + 1000), QStringLiteral("INVALID_ARGUMENT"));

        QJsonObject missing = recordParams(83, kNow + 2000);
        missing.insert(QStringLiteral("payload"),
                       QJsonObject{{QStringLiteral("systolic"), 150}});
        QCOMPARE(code(missing, kNow + 2000), QStringLiteral("INVALID_ARGUMENT"));

        QJsonObject outOfRange = recordParams(83, kNow + 3000);
        outOfRange.insert(QStringLiteral("payload"),
                          QJsonObject{{QStringLiteral("systolic"), 900},
                                      {QStringLiteral("diastolic"), 95}});
        QCOMPARE(code(outOfRange, kNow + 3000), QStringLiteral("INVALID_ARGUMENT"));

        QJsonObject longText = recordParams(83, kNow + 4000);
        longText.insert(QStringLiteral("payload"),
                        QJsonObject{{QStringLiteral("systolic"), 150},
                                    {QStringLiteral("diastolic"), 95},
                                    {QStringLiteral("note"), QString(600, QLatin1Char('x'))}});
        QCOMPARE(code(longText, kNow + 4000), QStringLiteral("INVALID_ARGUMENT"));

        // 合法载荷继续通过。
        QVERIFY(engine.handle(request(QStringLiteral("record"), recordParams(83, kNow + 5000)),
                              &session, kNow + 5000)
                    .value(QStringLiteral("ok")).toBool());
    }

    void healthReportsOutboxBacklog()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        // 独立 analytics 库：共享库可能残留其他用例的 outbox 行。
        QTemporaryDir analyticsDir;
        engine.setAnalyticsPath(analyticsDir.filePath(QStringLiteral("analytics.db")));
        const QJsonObject health = engine.handle(request(QStringLiteral("health"), {}), nullptr, kNow);
        const QJsonObject result = health.value(QStringLiteral("result")).toObject();
        QCOMPARE(result.value(QStringLiteral("outbox_memory")).toInt(), 0);
        QCOMPARE(result.value(QStringLiteral("outbox_dropped")).toInt(), 0);
        QCOMPARE(result.value(QStringLiteral("outbox_pending")).toInt(), 0);
        // 方案 §8.4：health 暴露磁盘水位。
        const QJsonObject storage = result.value(QStringLiteral("storage")).toObject();
        QVERIFY(storage.contains(QStringLiteral("available_bytes")));
        QVERIFY(storage.contains(QStringLiteral("minimum_bytes")));
        QVERIFY(storage.contains(QStringLiteral("low")));
    }

    void healthReportsMonotonicClock()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        const QJsonObject health = engine.handle(request(QStringLiteral("health"), {}), nullptr, kNow);
        const QJsonObject clock = health.value(QStringLiteral("result")).toObject()
                                      .value(QStringLiteral("clock")).toObject();
        QCOMPARE(clock.value(QStringLiteral("source")).toString(), QStringLiteral("steady_clock"));
        QCOMPARE(clock.value(QStringLiteral("jumps")).toInt(), 0);
        QVERIFY(engine.currentTimeMs() > 0);
    }

    // 方案 §4.1：advice.req 的 request_id / record / window_ms 都要生效。
    void adviceReqAppliesRecordAndWindow()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        QVERIFY(engine.handle(request(QStringLiteral("hello"),
                                      {{QStringLiteral("user_id"), QStringLiteral("u-advice")}}),
                              &session, kNow).value(QStringLiteral("ok")).toBool());
        for (int i = 0; i < 3; ++i) {
            const QJsonObject recorded = engine.handle(
                request(QStringLiteral("record"), recordParams(83, kNow - i * 60000)), &session, kNow);
            QVERIFY(recorded.value(QStringLiteral("ok")).toBool());
        }
        const QString requestId = ipc::newId();
        QJsonObject params{{QStringLiteral("module_id"), 83},
                           {QStringLiteral("record"), QStringLiteral("measurement.blood_pressure")},
                           {QStringLiteral("window_ms"), 300000},
                           {QStringLiteral("request_id"), requestId}};
        const QJsonObject hit = engine.handle(request(QStringLiteral("advice.req"), params), &session, kNow);
        QVERIFY2(hit.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(hit).toJson(QJsonDocument::Compact)));
        const QJsonObject result = hit.value(QStringLiteral("result")).toObject();
        QCOMPARE(result.value(QStringLiteral("request_id")).toString(), requestId);
        QCOMPARE(result.value(QStringLiteral("ack")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("OK"));
        QVERIFY(!result.value(QStringLiteral("advice")).toObject()
                     .value(QStringLiteral("items")).toArray().isEmpty());

        params.insert(QStringLiteral("record"), QStringLiteral("measurement.other"));
        QCOMPARE(engine.handle(request(QStringLiteral("advice.req"), params), &session, kNow)
                     .value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("NO_ADVICE"));
        params.insert(QStringLiteral("record"), QStringLiteral("measurement.blood_pressure"));
        params.insert(QStringLiteral("window_ms"), 3600000);
        QCOMPARE(engine.handle(request(QStringLiteral("advice.req"), params), &session, kNow)
                     .value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("NO_ADVICE"));
        // 方案 §4.5：7 天窗口是合法请求；非 5m/1h/24h 的窗口按「参考窗口」处理，
        // 不再拒绝（规则只定义三档，不对窗口做收窄）。
        params.insert(QStringLiteral("window_ms"), 604800000);
        QVERIFY2(engine.handle(request(QStringLiteral("advice.req"), params), &session, kNow)
                     .value(QStringLiteral("ok")).toBool(),
                 "7-day window must be accepted");
        params.insert(QStringLiteral("window_ms"), 8LL * 24 * 60 * 60 * 1000);
        QCOMPARE(engine.handle(request(QStringLiteral("advice.req"), params), &session, kNow)
                     .value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("INVALID_ARGUMENT"));
        params.insert(QStringLiteral("window_ms"), 300000);
        params.insert(QStringLiteral("request_id"), QStringLiteral("not-a-uuid"));
        QCOMPARE(engine.handle(request(QStringLiteral("advice.req"), params), &session, kNow)
                     .value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("INVALID_ARGUMENT"));
    }

    // 方案 §4.1：report.now 只接受 manual/timer/retry/shutdown。
    void reportNowValidatesReason()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        QVERIFY(engine.handle(request(QStringLiteral("hello"),
                                      {{QStringLiteral("user_id"), QStringLiteral("u-report")}}),
                              &session, kNow).value(QStringLiteral("ok")).toBool());
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        engine.setServerSideOutbox(dir.filePath(QStringLiteral("outbox.jsonl")));
        QCOMPARE(engine.handle(request(QStringLiteral("report.now"),
                                       {{QStringLiteral("reason"), QStringLiteral("bogus")}}),
                               &session, kNow)
                     .value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("INVALID_ARGUMENT"));
        const QJsonObject ok = engine.handle(request(QStringLiteral("report.now"),
                                                     {{QStringLiteral("reason"), QStringLiteral("manual")}}),
                                             &session, kNow);
        QVERIFY(ok.value(QStringLiteral("ok")).toBool());
        QCOMPARE(ok.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("reason")).toString(), QStringLiteral("manual"));
        QCOMPARE(ok.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("ack")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("OK"));
    }

    // 方案 §4.2：只读直连只接受带密钥的加密库，明文库/错密钥打不开。
    void readOnlyDbOpensEncryptedUserDatabase()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("u1/data.db"));
        const QByteArray key(32, 'k');
        QVERIFY(createUserDatabase(path, key, 3, kNow));

        ReadOnlyDb db;
        QString error;
        QVERIFY2(db.open(path, key, &error), qPrintable(error));
        QVERIFY(db.isOpen());
        const ReadOnlyDb::QueryResult rows = db.recordsSince(kNow - 3600000, kNow + 60000, 10);
        QVERIFY2(rows.ok, qPrintable(rows.error));
        QCOMPARE(rows.records.size(), 3);
        QCOMPARE(rows.records.first().moduleId, 83);
        QCOMPARE(rows.records.first().record, QStringLiteral("measurement.blood_pressure"));
        QCOMPARE(rows.records.first().kind, QStringLiteral("sample"));
        QCOMPARE(rows.records.first().payload.value(QStringLiteral("systolic")).toInt(), 150);
        db.close();
        QVERIFY(!db.isOpen());

        ReadOnlyDb wrong;
        const QByteArray badKey(32, 'x');
        QVERIFY(!wrong.open(path, badKey, &error));
        QVERIFY(!error.isEmpty());

        // 明文 SQLite 库：SQLCipher 用密钥读会报 not a database。
        const QString plainPath = dir.filePath(QStringLiteral("plain/data.db"));
        QDir().mkpath(QFileInfo(plainPath).absolutePath());
        sqlite3 *plain = nullptr;
        QCOMPARE(sqlite3_open(QFile::encodeName(plainPath).constData(), &plain), SQLITE_OK);
        sqlite3_exec(plain, "CREATE TABLE t(x)", nullptr, nullptr, nullptr);
        sqlite3_close(plain);
        ReadOnlyDb plainDb;
        QVERIFY(!plainDb.open(plainPath, key, &error));
    }

    // 方案 §4.2：db.grant 归属校验、7 天补读、审计、到期销毁。
    void dbGrantBackfillsAndExpires()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString userId = QStringLiteral("db-user");
        const QString path = dir.filePath(userId) + QStringLiteral("/data.db");
        const QByteArray key(32, 'K');
        QVERIFY(createUserDatabase(path, key, 3, kNow));
        const QString keyB64 = QString::fromLatin1(key.toBase64());

        // db.grant 只接受固定用户数据根下的 <root>/<uid>/data.db（方案 §4.4），
        // 进程内用例把根指到临时目录。
        qputenv("ORANGE_PI_HV_DB_ROOT", dir.path().toUtf8());
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        QTemporaryDir auditDir;
        engine.setAuditLogPath(auditDir.filePath(QStringLiteral("audit.jsonl")));
        HypervisorEngine::Session session;
        const QJsonObject hello = engine.handle(request(QStringLiteral("hello"),
            {{QStringLiteral("uid"), userId},
             {QStringLiteral("protocol_versions"), QJsonArray{1}}}), &session, kNow);
        QVERIFY2(hello.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(hello).toJson(QJsonDocument::Compact)));

        // 库归属必须与 hello 绑定用户一致。
        const QJsonObject foreign = engine.handle(request(QStringLiteral("db.grant"),
            {{QStringLiteral("db_path"), dir.filePath(QStringLiteral("other/data.db"))},
             {QStringLiteral("key_b64"), keyB64},
             {QStringLiteral("ttl_ms"), 300000}}), &session, kNow);
        QCOMPARE(foreign.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("NOT_AUTHORIZED"));

        QJsonObject params{{QStringLiteral("db_path"), path},
                           {QStringLiteral("key_b64"), keyB64},
                           {QStringLiteral("ttl_ms"), 1000}};
        QCOMPARE(engine.handle(request(QStringLiteral("db.grant"), params), &session, kNow)
                     .value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("INVALID_ARGUMENT"));

        params.insert(QStringLiteral("ttl_ms"), 300000);
        const QJsonObject granted = engine.handle(request(QStringLiteral("db.grant"), params),
                                                  &session, kNow);
        QVERIFY2(granted.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(granted).toJson(QJsonDocument::Compact)));
        QCOMPARE(granted.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("backfilled")).toInt(), 3);

        const QJsonObject health = engine.handle(request(QStringLiteral("health"), {}), nullptr, kNow);
        QVERIFY(health.value(QStringLiteral("result")).toObject()
                    .value(QStringLiteral("read_db")).toObject()
                    .value(QStringLiteral("granted")).toBool());

        // 补读进特征库后 advice.req 能命中。
        const QJsonObject advice = engine.handle(request(QStringLiteral("advice.req"),
            {{QStringLiteral("module_id"), 83},
             {QStringLiteral("record"), QStringLiteral("measurement.blood_pressure")},
             {QStringLiteral("window_ms"), 300000}}), &session, kNow);
        QVERIFY2(advice.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(advice).toJson(QJsonDocument::Compact)));

        QFile audit(auditDir.filePath(QStringLiteral("audit.jsonl")));
        QVERIFY(audit.open(QIODevice::ReadOnly));
        const QByteArray content = audit.readAll();
        QVERIFY(content.contains("\"db.grant\""));
        QVERIFY(!content.contains(userId.toUtf8()));

        // 到期后 health 报未授权，连接已销毁。
        const QJsonObject expired = engine.handle(request(QStringLiteral("health"), {}), nullptr,
                                                  kNow + 301000);
        QVERIFY(!expired.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("read_db")).toObject()
                     .value(QStringLiteral("granted")).toBool());
    }

    // 方案 §4.6：云不可达时本地低精度建议随 telemetry 入队（低精度用 confidence 表达）。
    void telemetryCarriesLowConfidenceAdvice()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session sessions[5];
        for (int i = 0; i < 5; ++i) {
            sessions[i].bound = true;
            sessions[i].userKey = fakeSubject(i);
            for (int j = 0; j < 3; ++j) {
                const QJsonObject recorded = engine.handle(
                    request(QStringLiteral("record"),
                            recordParams(83, kNow - (2 - j) * 60000, payload(150 + j * 2, 95, 105))),
                    &sessions[i], kNow);
                QVERIFY2(recorded.value(QStringLiteral("ok")).toBool(),
                         qPrintable(QJsonDocument(recorded).toJson(QJsonDocument::Compact)));
            }
        }
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString outbox = dir.filePath(QStringLiteral("outbox.jsonl"));
        // JSONL 默认关（生产不再写明文旁路），测试显式打开。
        qputenv("ORPI_HV_OUTBOX_JSONL", "1");
        engine.setServerSideOutbox(outbox);
        // 方案 §0.2：L2 聚合默认关，测试里显式开启。
        const QJsonObject privacy = engine.handle(
            request(QStringLiteral("privacy.set"),
                    QJsonObject{{QStringLiteral("group_analytics"), true}}),
            &sessions[0], kNow);
        QVERIFY2(privacy.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(privacy).toJson(QJsonDocument::Compact)));
        const QJsonObject reported = engine.handle(
            request(QStringLiteral("report.now"), {{QStringLiteral("reason"), QStringLiteral("manual")}}),
            &sessions[0], kNow);
        QVERIFY(reported.value(QStringLiteral("ok")).toBool());

        QFile file(outbox);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QList<QByteArray> lines = file.readAll().split('\n');
        QJsonObject batch;
        for (auto it = lines.crbegin(); it != lines.crend(); ++it) {
            if (it->trimmed().isEmpty()) continue;
            batch = QJsonDocument::fromJson(*it).object();
            break;
        }
        QVERIFY(!batch.isEmpty());
        qunsetenv("ORPI_HV_OUTBOX_JSONL");
        const QJsonArray advice = batch.value(QStringLiteral("advice")).toArray();
        QVERIFY2(!advice.isEmpty(),
                 qPrintable(QJsonDocument(batch).toJson(QJsonDocument::Compact)));
        const QJsonObject item = advice.first().toObject();
        QCOMPARE(item.value(QStringLiteral("source")).toString(), QStringLiteral("local"));
        QVERIFY(item.value(QStringLiteral("confidence")).toDouble() <= 0.4);
        QVERIFY(!item.value(QStringLiteral("text")).toString().isEmpty());
        // 边仓 orpi.telemetry.v1 的 adviceItem 是 extra=forbid：只能有这四个键。
        QCOMPARE(QJsonDocument(item).toJson(QJsonDocument::Compact).count(':'), 4);
    }

    // 记录里的 measured_at 不是指标：不能变成 measurement.*.measured_at。
    void timestampFieldsDoNotBecomeMetrics()
    {
        FeatureStore store;
        RecordInput input;
        input.record = QStringLiteral("measurement.blood_pressure");
        input.moduleId = 83;
        input.moduleInstance = QStringLiteral("bp-1");
        input.tsMs = kNow;
        input.payload = {{QStringLiteral("systolic"), 124},
                         {QStringLiteral("diastolic"), 80},
                         {QStringLiteral("pulse"), 74},
                         {QStringLiteral("measured_at"), static_cast<double>(kNow)}};
        const FeatureStore::IngestResult result = store.ingest(fakeSubject(0), input, kNow, false);
        QVERIFY2(result.accepted, qPrintable(result.error));
        QCOMPARE(result.metrics.size(), 3);
        QVERIFY2(!result.metrics.join(',').contains(QStringLiteral("measured_at")),
                 qPrintable(result.metrics.join(',')));
    }

    // 方案 §4.2：analytics.db 三表 + 保留期（L1 90 天 / L2 30 天）。
    void analyticsStorePrunesExpiredRows()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray key(32, 'A');
        AnalyticsStore store;
        QString error;
        QVERIFY2(store.open(dir.filePath(QStringLiteral("analytics.db")), key, &error),
                 qPrintable(error));
        QVERIFY(store.isOpen());

        WindowFeature feature;
        feature.n = 3;
        feature.mean = 150.0;
        feature.min = 140.0;
        feature.max = 160.0;
        feature.std = 8.0;
        feature.slope = 0.5;
        feature.z = 1.2;
        const qint64 day = 24LL * 60 * 60 * 1000;
        QVERIFY(store.upsertAggregate(QStringLiteral("measurement.blood_pressure.systolic"),
                                      kNow - 100 * day, fakeSubject(1), 83, feature, kNow));
        QVERIFY(store.upsertAggregate(QStringLiteral("measurement.blood_pressure.systolic"),
                                      kNow, fakeSubject(1), 83, feature, kNow));
        AdviceItem item;
        item.text = QStringLiteral("watch");
        item.risk = QStringLiteral("watch");
        item.confidence = 0.6;
        // L3 建议默认保留 365 天：400 天前删、40 天前留。
        QVERIFY(store.insertAdvice(fakeSubject(1), 83, item, QStringLiteral("rule"), kNow - 400 * day));
        QVERIFY(store.insertAdvice(fakeSubject(1), 83, item, QStringLiteral("rule"), kNow - 40 * day));
        QVERIFY(store.insertAdvice(fakeSubject(1), 83, item, QStringLiteral("rule"), kNow));
        // L2 批次：已发送 30 天保留、断网未发送 7 天。
        QVERIFY(store.enqueueOutbox(QStringLiteral("telemetry"),
                                    QJsonObject{{QStringLiteral("k"), 5}}, kNow));
        const qint64 oldSentId = store.pendingOutbox(kNow, 10).first().id;
        QVERIFY(store.markOutboxSent(oldSentId, kNow - 40 * day));
        QVERIFY(store.enqueueOutbox(QStringLiteral("telemetry"),
                                    QJsonObject{{QStringLiteral("k"), 5}}, kNow));
        const qint64 recentSentId = store.pendingOutbox(kNow, 10).first().id;
        QVERIFY(store.markOutboxSent(recentSentId, kNow - 10 * day));
        QVERIFY(store.enqueueOutbox(QStringLiteral("telemetry"),
                                    QJsonObject{{QStringLiteral("k"), 5}}, kNow - 8 * day));
        QCOMPARE(store.count(QStringLiteral("outbox")), 3);

        QCOMPARE(store.prune(kNow), 4);  // agg + advice + 已发送 40 天 + 未发送 8 天
        QCOMPARE(store.count(QStringLiteral("agg")), 1);
        QCOMPARE(store.count(QStringLiteral("advice")), 2);
        // 10 天前发送（30 天内）与 8 天前未发送（7 天外）都会被处理：
        // 前者保留；后者按断网队列 7 天丢弃。
        QCOMPARE(store.count(QStringLiteral("outbox")), 1);
        // 显式传旧口径（30 天 advice、7 天已发送 outbox）时仍按参数执行。
        QCOMPARE(store.prune(kNow, 90, 30, 7), 2);
        QCOMPARE(store.count(QStringLiteral("advice")), 1);
        QCOMPARE(store.count(QStringLiteral("outbox")), 0);
    }

    // 方案 §4.8：聚合库损坏时重建空库，坏文件留备份。
    void corruptAnalyticsIsRebuilt()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile bad(dir.filePath(QStringLiteral("analytics.db")));
        QVERIFY(bad.open(QIODevice::WriteOnly));
        bad.write("this is not a database");
        bad.close();
        const QByteArray previous = qgetenv("ORANGE_PI_HV_STATE_DIR");
        qputenv("ORANGE_PI_HV_STATE_DIR", dir.path().toUtf8());
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        qputenv("ORANGE_PI_HV_STATE_DIR", previous);
        QVERIFY(engine.loadDefaultRules());
        const QJsonObject health = engine.handle(request(QStringLiteral("health"), {}), nullptr, kNow);
        const QJsonObject analytics = health.value(QStringLiteral("result")).toObject()
                                          .value(QStringLiteral("analytics")).toObject();
        QVERIFY2(analytics.value(QStringLiteral("ready")).toBool(),
                 qPrintable(QJsonDocument(health).toJson(QJsonDocument::Compact)));
        QVERIFY(analytics.value(QStringLiteral("recovered")).toBool());
        QVERIFY(analytics.value(QStringLiteral("recoveries")).toInt() >= 1);
        QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("analytics.db"))));
        const QStringList backups = QDir(dir.path()).entryList(
            {QStringLiteral("analytics.db.corrupt-*")}, QDir::Files);
        QVERIFY(!backups.isEmpty());
    }

    // 方案 §8.2：建议文案二次脱敏。
    void redactTextRemovesSensitivePatterns()
    {
        const QString text = QStringLiteral("联系 13800138000，邮箱 a@b.com，序列号 ABC123DEF456");
        const QString redacted = redactText(text);
        QVERIFY(!redacted.contains(QStringLiteral("13800138000")));
        QVERIFY(!redacted.contains(QStringLiteral("a@b.com")));
        QVERIFY(!redacted.contains(QStringLiteral("ABC123DEF456")));
        QVERIFY(redacted.contains(QStringLiteral("[已脱敏]")));
        // 正常中文建议不受影响。
        const QString plain = QStringLiteral("收缩压偏高，请静坐后复测；本建议不构成诊断。");
        QCOMPARE(redactText(plain), plain);
        // 提示注入加固：控制字符被移除，换行保留。
        QCOMPARE(redactText(QStringLiteral("正常\x01文本\n下一行")),
                 QStringLiteral("正常文本\n下一行"));

        // 词典二次过滤（方案 §8.2）：姓名/地名等正则覆盖不到的内容。
        QTemporaryDir dictDir;
        QVERIFY(dictDir.isValid());
        const QString dictPath = dictDir.filePath(QStringLiteral("redact-dict.txt"));
        QFile dict(dictPath);
        QVERIFY(dict.open(QIODevice::WriteOnly));
        dict.write("# 测试词典\n张三\n某某市\n");
        dict.close();
        const QByteArray previous = qgetenv("ORPI_REDACT_DICT");
        qputenv("ORPI_REDACT_DICT", dictPath.toUtf8());
        const QString withNames = QStringLiteral("张三在某某市复测血压");
        const QString filtered = redactText(withNames);
        QVERIFY(!filtered.contains(QStringLiteral("张三")));
        QVERIFY(!filtered.contains(QStringLiteral("某某市")));
        QVERIFY(filtered.contains(QStringLiteral("[已脱敏]")));
        if (previous.isEmpty()) qunsetenv("ORPI_REDACT_DICT");
        else qputenv("ORPI_REDACT_DICT", previous);
    }

    // 方案 §8.3：按 subject 删除贡献，剩余 <k 的桶整桶丢弃。
    void deleteSubjectDropsSmallBuckets()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray key(32, 'D');
        AnalyticsStore store;
        QString error;
        QVERIFY2(store.open(dir.filePath(QStringLiteral("analytics.db")), key, &error),
                 qPrintable(error));
        WindowFeature feature;
        feature.n = 3;
        feature.mean = 120.0;
        for (int i = 0; i < 5; ++i)
            QVERIFY(store.upsertAggregate(QStringLiteral("m"), kNow, fakeSubject(i), 83,
                                          feature, kNow));
        QCOMPARE(store.count(QStringLiteral("agg")), 5);
        // 删 1 行 + 剩余 4 行整桶丢弃 = 5
        QCOMPARE(store.deleteSubject(fakeSubject(0)), 5);
        QCOMPARE(store.count(QStringLiteral("agg")), 0);

        for (int i = 0; i < 6; ++i)
            QVERIFY(store.upsertAggregate(QStringLiteral("m"), kNow + 1000, fakeSubject(i), 83,
                                          feature, kNow));
        QCOMPARE(store.deleteSubject(fakeSubject(0)), 1);
        QCOMPARE(store.count(QStringLiteral("agg")), 5);
    }

    // 方案 §4.6：outbox 队列按 sent_at/next_at 重试，失败退避。
    void outboxQueueRetriesAndMarksSent()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray key(32, 'O');
        AnalyticsStore store;
        QString error;
        QVERIFY2(store.open(dir.filePath(QStringLiteral("analytics.db")), key, &error),
                 qPrintable(error));
        QVERIFY(store.enqueueOutbox(QStringLiteral("telemetry"),
                                    QJsonObject{{QStringLiteral("schema"),
                                                 QStringLiteral("orpi.telemetry.v1")}}, kNow));
        QVERIFY(store.enqueueOutbox(QStringLiteral("telemetry"),
                                    QJsonObject{{QStringLiteral("schema"),
                                                 QStringLiteral("orpi.telemetry.v1")}}, kNow));
        QCOMPARE(store.pendingOutboxCount(kNow), 2);
        const QVector<AnalyticsStore::OutboxRow> rows = store.pendingOutbox(kNow, 10);
        QCOMPARE(rows.size(), 2);
        QVERIFY(store.markOutboxSent(rows[0].id, kNow));
        QCOMPARE(store.pendingOutboxCount(kNow), 1);
        QVERIFY(store.markOutboxFailed(rows[1].id, 1, kNow + 120000));
        QCOMPARE(store.pendingOutboxCount(kNow), 0);
        QCOMPARE(store.pendingOutboxCount(kNow + 130000), 1);

        OutboxSender sender;
        QVERIFY(!sender.configured());
        QCOMPARE(sender.flush(store, kNow), 0);
    }

    // 方案 §4.2：k≥5 的桶逐 subject 落 agg；k<5 不写。
    void analyticsKeepsKAnonymousBuckets()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        // 独立 analytics 库，避免吃到其他用例写入的建议。
        QTemporaryDir analyticsDir;
        engine.setAnalyticsPath(analyticsDir.filePath(QStringLiteral("analytics.db")));
        QVERIFY(engine.analyticsPath().endsWith(QStringLiteral("analytics.db")));
        QTemporaryDir outbox;
        engine.setServerSideOutbox(outbox.filePath(QStringLiteral("outbox.jsonl")));
        HypervisorEngine::Session sessions[5];
        for (int i = 0; i < 5; ++i) {
            sessions[i].bound = true;
            sessions[i].userKey = fakeSubject(i);
        }
        // 方案 §0.2：群体分析默认关；本用例验证 k≥5 落 agg，需显式开启。
        const QJsonObject privacy = engine.handle(
            request(QStringLiteral("privacy.set"),
                    QJsonObject{{QStringLiteral("group_analytics"), true}}),
            &sessions[0], kNow);
        QVERIFY2(privacy.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(privacy).toJson(QJsonDocument::Compact)));
        for (int i = 0; i < 5; ++i) {
            for (int j = 0; j < 3; ++j) {
                const QJsonObject recorded = engine.handle(
                    request(QStringLiteral("record"), recordParams(83, kNow - j * 60000)),
                    &sessions[i], kNow);
                QVERIFY2(recorded.value(QStringLiteral("ok")).toBool(),
                         qPrintable(QJsonDocument(recorded).toJson(QJsonDocument::Compact)));
            }
        }
        const QJsonObject reported = engine.handle(
            request(QStringLiteral("report.now"), {{QStringLiteral("reason"), QStringLiteral("manual")}}),
            &sessions[0], kNow);
        QVERIFY(reported.value(QStringLiteral("ok")).toBool());

        const QJsonObject health = engine.handle(request(QStringLiteral("health"), {}), nullptr, kNow);
        const QJsonObject analytics = health.value(QStringLiteral("result")).toObject()
                                          .value(QStringLiteral("analytics")).toObject();
        QVERIFY(analytics.value(QStringLiteral("ready")).toBool());
        // 3 个指标 × 5 个 subject = 15 行
        QVERIFY2(analytics.value(QStringLiteral("agg")).toInt() >= 15,
                 qPrintable(QJsonDocument(analytics).toJson(QJsonDocument::Compact)));
        // 每个 subject 第 3 条记录才凑满 5m 窗口，命中 3 条规则。
        // v2.3：建议历史迁用户库后设备库 advice 表停写，这里必须是 0；
        // 建议内容由宿主写进当前用户的用户库（见 user_database_test 的建议用例）。
        QCOMPARE(analytics.value(QStringLiteral("advice")).toInt(), 0);
        QVERIFY(analytics.value(QStringLiteral("outbox")).toInt() >= 1);
    }

    // 方案 v2.3(1) §5.2：batch_id = SHA256(deviceId + from + to) 前 16 hex，由边算；
    // 端按同一算法把自己的批次对回去（accepted=false 时用它重投）。
    void batchIdMatchesEdgeRule()
    {
        const QJsonObject batch{{QStringLiteral("schema"), QStringLiteral("orpi.telemetry.v1")},
                                {QStringLiteral("device_id"), QStringLiteral("dev-1")},
                                {QStringLiteral("window"),
                                 QJsonObject{{QStringLiteral("from"), 1762693200000.0},
                                             {QStringLiteral("to"), 1762696800000.0}}}};
        const QByteArray payload = QJsonDocument(batch).toJson(QJsonDocument::Compact);
        const QByteArray seed = QByteArray("dev-1") + QByteArray("1762693200000")
                                + QByteArray("1762696800000");
        const QString expected = QString::fromUtf8(
            QCryptographicHash::hash(seed, QCryptographicHash::Sha256).toHex().left(16));
        QCOMPARE(OutboxSender::batchIdFor(QStringLiteral("dev-1"), payload), expected);
        // 换个设备或窗口，batch_id 必须变（否则边的幂等去重会串批次）。
        QVERIFY(OutboxSender::batchIdFor(QStringLiteral("dev-2"), payload) != expected);
    }

    // 方案 §5.2 / 附录 C：status 只放设备级信息，且带齐必需字段。
    void statusPayloadIsDeviceLevel()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        const QByteArray payload = engine.statusPayload();
        const QJsonObject status = QJsonDocument::fromJson(payload).object();
        QCOMPARE(status.value(QStringLiteral("schema")).toString(),
                 QStringLiteral("orpi.status.v1"));
        QCOMPARE(status.value(QStringLiteral("online")).toBool(), true);
        QVERIFY(status.contains(QStringLiteral("modules")));
        QVERIFY(status.value(QStringLiteral("queue_depth")).isDouble());
        QVERIFY(status.value(QStringLiteral("ts_ms")).toDouble() > 0);
        // retained 广播不能带用户维度：userId / subject / min / max 都不许出现。
        // 查键而不是查原文：device_id 里的 "orpi-terminal" 本身就含 "min"。
        for (const char *key : {"userId", "user_id", "subject", "min", "max"}) {
            QVERIFY2(!status.contains(QString::fromLatin1(key)), key);
        }
    }

    // 方案 §5.2：边下发的 cmd 只执行白名单；set_cadence 端点内限幅。
    void edgeCommandsAreWhitelistedAndBounded()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        const auto flushInterval = [&engine] {
            const QJsonObject health = engine.handle(
                request(QStringLiteral("health"), {}), nullptr, kNow);
            return health.value(QStringLiteral("result")).toObject()
                .value(QStringLiteral("analytics")).toObject()
                .value(QStringLiteral("flush_interval_s")).toInt();
        };
        QCOMPARE(flushInterval(), 300);
        // 边仓 orpi.cmd.v1 的字段是 seconds。
        engine.handleEdgeCommand({{QStringLiteral("cmd"), QStringLiteral("set_cadence")},
                                  {QStringLiteral("seconds"), 30}});
        QCOMPARE(flushInterval(), 300);   // 低于 5 min：限幅回最小值
        engine.handleEdgeCommand({{QStringLiteral("cmd"), QStringLiteral("set_cadence")},
                                  {QStringLiteral("seconds"), 900}});
        QCOMPARE(flushInterval(), 900);
        // 早期端侧草稿的 interval_s 仍兼容。
        engine.handleEdgeCommand({{QStringLiteral("cmd"), QStringLiteral("set_cadence")},
                                  {QStringLiteral("interval_s"), 1200}});
        QCOMPARE(flushInterval(), 1200);
        engine.handleEdgeCommand({{QStringLiteral("cmd"), QStringLiteral("set_cadence")},
                                  {QStringLiteral("seconds"), 99999}});
        QCOMPARE(flushInterval(), 3600);  // 超过 1 h：压到上限
        // report_now / ping / 未知命令都不应崩，也不应改节奏。
        engine.handleEdgeCommand({{QStringLiteral("cmd"), QStringLiteral("report_now")}});
        engine.handleEdgeCommand({{QStringLiteral("cmd"), QStringLiteral("ping")}});
        engine.handleEdgeCommand({{QStringLiteral("cmd"), QStringLiteral("delete_everything")}});
        QCOMPARE(flushInterval(), 3600);
    }

    // 方案 §5.9：端广播 _orpi-device._tcp，TXT 只放发现字段。
    void mdnsAdvertiseArguments()
    {
        DeviceAdvertiser::Config config;
        config.deviceId = QStringLiteral("orpi-03");
        config.model = QStringLiteral("Raspberry Pi 3 Model B");
        config.firmware = QStringLiteral("0.1.0");
        config.port = 8883;
        const QStringList args = DeviceAdvertiser::arguments(config);
        QVERIFY(args.contains(QStringLiteral("_orpi-device._tcp")));
        QVERIFY(args.contains(QStringLiteral("8883")));
        QVERIFY(args.contains(QStringLiteral("v=1")));
        QVERIFY(args.contains(QStringLiteral("id=orpi-03")));
        QVERIFY(args.contains(QStringLiteral("model=Raspberry Pi 3 Model B")));
        QVERIFY(args.contains(QStringLiteral("fw=0.1.0")));
        QVERIFY(args.contains(QStringLiteral("port=8883")));
        // 带逗号的 device_id 会被净化，避免把 avahi 参数串坏。
        config.deviceId = QStringLiteral("dev,1");
        QVERIFY(DeviceAdvertiser::arguments(config).contains(QStringLiteral("id=dev-1")));
        QVERIFY(!DeviceAdvertiser::detectModel().isEmpty());
    }

    // v2.3：建议历史迁用户库后，设备库 advice 表停写；advice.history 只回显
    // 设备侧暂存（夜间未登录产生，宿主登录后取走）。这里验证停写与鉴权边界。
    void adviceHistoryOnlyServesStaging()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        QTemporaryDir stateDir;
        QVERIFY(stateDir.isValid());
        // configureIdentity 会顺带加载模型层：指到空目录，避免依赖机器上有没有装模型。
        qputenv("ORPI_HV_MODELS_DIR", QByteArray());
        QString identityError;
        QVERIFY2(engine.configureIdentity(stateDir.path(), &identityError),
                 qPrintable(identityError));
        engine.setAnalyticsPath(stateDir.filePath(QStringLiteral("analytics.db")));
        engine.setAuditLogPath(stateDir.filePath(QStringLiteral("audit.jsonl")));

        const auto bind = [&engine](const QString &user, HypervisorEngine::Session *session) {
            const QJsonObject hello = engine.handle(
                request(QStringLiteral("hello"),
                        {{QStringLiteral("user_id"), user},
                         {QStringLiteral("protocol_versions"), QJsonArray{1}}}), session, kNow);
            return hello.value(QStringLiteral("ok")).toBool();
        };

        HypervisorEngine::Session alice;
        QVERIFY(bind(QStringLiteral("alice"), &alice));
        // 3 条高读数凑满 5 min 窗口并命中规则。
        for (int i = 0; i < 3; ++i) {
            const QJsonObject recorded = engine.handle(
                request(QStringLiteral("record"), recordParams(83, kNow - i * 60000)), &alice, kNow);
            QVERIFY2(recorded.value(QStringLiteral("ok")).toBool(),
                     qPrintable(QJsonDocument(recorded).toJson(QJsonDocument::Compact)));
        }

        // 设备库不再积累建议：历史接口返回空，权威内容在用户库（宿主负责）。
        const QJsonObject aliceHistory = engine.handle(
            request(QStringLiteral("advice.history"), {{QStringLiteral("limit"), 50}}), &alice, kNow);
        QVERIFY2(aliceHistory.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(aliceHistory).toJson(QJsonDocument::Compact)));
        QCOMPARE(aliceHistory.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("items")).toArray().size(), 0);

        // 另一个 subject 同样为空，不串数据。
        HypervisorEngine::Session bob;
        QVERIFY(bind(QStringLiteral("bob"), &bob));
        const QJsonObject bobHistory = engine.handle(
            request(QStringLiteral("advice.history"), QJsonObject{}), &bob, kNow);
        QVERIFY(bobHistory.value(QStringLiteral("ok")).toBool());
        QCOMPARE(bobHistory.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("items")).toArray().size(), 0);

        // limit 越界仍被夹到合法范围（0 → 1，超上限 → 200）。
        const QJsonObject clamped = engine.handle(
            request(QStringLiteral("advice.history"), {{QStringLiteral("limit"), 0}}), &alice, kNow);
        QCOMPARE(clamped.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("limit")).toInt(), 1);

        // 暂存通道：未绑定的会话拒绝，不泄露任何内容。
        HypervisorEngine::Session anonymous;
        const QJsonObject deniedStaging = engine.handle(
            request(QStringLiteral("advice.staging"), QJsonObject{}), &anonymous, kNow);
        QVERIFY(!deniedStaging.value(QStringLiteral("ok")).toBool());

        // 绑定会话可以读暂存（此刻为空，因为还没跑过夜间推理）。
        const QJsonObject staging = engine.handle(
            request(QStringLiteral("advice.staging"), QJsonObject{}), &alice, kNow);
        QVERIFY2(staging.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(staging).toJson(QJsonDocument::Compact)));
        QCOMPARE(staging.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("items")).toArray().size(), 0);

        // 没有绑定的会话：拒绝，且不泄露任何历史。
        const QJsonObject denied = engine.handle(
            request(QStringLiteral("advice.history"), QJsonObject{}), &anonymous, kNow);
        QVERIFY(!denied.value(QStringLiteral("ok")).toBool());
        QCOMPARE(denied.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("NO_SESSION"));
    }

    void helloBindsSession()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        const QJsonObject response = engine.handle(request(QStringLiteral("hello"),
            {{QStringLiteral("user_id"), QStringLiteral("user-1")},
             {QStringLiteral("protocol_versions"), QJsonArray{1}},
             {QStringLiteral("locale"), QStringLiteral("en-US")}}), &session, kNow);
        QVERIFY(response.value(QStringLiteral("ok")).toBool());
        QVERIFY(session.bound);
        QVERIFY(!session.userKey.isEmpty());
        QVERIFY(!session.userKey.contains(QStringLiteral("user-1")));
        const QJsonObject helloResult = response.value(QStringLiteral("result")).toObject();
        QCOMPARE(helloResult.value(QStringLiteral("protocol")).toInt(), 1);
        QCOMPARE(helloResult.value(QStringLiteral("server")).toString(),
                 QStringLiteral("mt-hypervisor"));
        const QJsonArray capabilities = helloResult.value(QStringLiteral("capabilities")).toArray();
        for (const char *capability : {"record", "advice.req", "advice.history", "features.req",
                                       "db.grant", "privacy.set", "privacy.delete", "health"}) {
            QVERIFY2(capabilities.contains(QLatin1String(capability)), capability);
        }
        // 方案 §4.1：持连接方可以在 exp 到期前重发 hello 续期（v18 修）。
        // 旧实现返回 already bound，导致宿主 20 h 重握手失败、24 h 后全链路 NO_SESSION。
        const QJsonObject again = engine.handle(request(QStringLiteral("hello"),
            {{QStringLiteral("user_id"), QStringLiteral("user-2")}}), &session, kNow);
        QVERIFY2(again.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(again).toJson(QJsonDocument::Compact)));
    }

    // 方案 §4.1：宿主要能读到同一份 device-key 才能签 hello。
    void deviceKeyFileRoundTrips()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        DeviceIdentity identity;
        QString error;
        QVERIFY2(identity.loadOrCreate(dir.path(), &error), qPrintable(error));
        QVERIFY2(identity.writeDeviceKeyFile(&error), qPrintable(error));
        const QByteArray loaded = DeviceIdentity::readDeviceKeyFile(identity.deviceKeyPath(), &error);
        QVERIFY2(!loaded.isEmpty(), qPrintable(error));
        QCOMPARE(loaded, identity.deviceKey());
        // 文件权限：同组可读，其他用户不可读（0640）。
        const QFile::Permissions permissions = QFile::permissions(identity.deviceKeyPath());
        QVERIFY(permissions.testFlag(QFile::ReadOwner));
        QVERIFY(permissions.testFlag(QFile::ReadGroup));
        QVERIFY(!permissions.testFlag(QFile::ReadOther));

        const QString session = QStringLiteral("session-12345678");
        const qint64 exp = kNow + 60000;
        const QString sig = DeviceIdentity::signHello(loaded, session, QStringLiteral("u1"), exp);
        QVERIFY(DeviceIdentity::verifyHello(identity.deviceKey(), session, QStringLiteral("u1"), exp, sig));
        QVERIFY(!DeviceIdentity::verifyHello(loaded, session, QStringLiteral("u2"), exp, sig));
    }

    // 方案 §4.1：hello {session, uid, exp, sig}，sig=HMAC(device_key, session|uid|exp)。
    void helloSignatureIsVerified()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        DeviceIdentity identity;
        QVERIFY(identity.loadOrCreate(stateDir_->path()));
        const QString uid = QStringLiteral("signed-user");
        const QString sessionId = ipc::newId();
        const qint64 exp = kNow + 60LL * 1000;
        const QString sig = DeviceIdentity::signHello(identity.deviceKey(), sessionId, uid, exp);
        QVERIFY(!sig.isEmpty());

        QJsonObject params{{QStringLiteral("uid"), uid},
                           {QStringLiteral("session"), sessionId},
                           {QStringLiteral("exp"), static_cast<double>(exp)},
                           {QStringLiteral("sig"), sig}};
        HypervisorEngine::Session session;
        const QJsonObject accepted = engine.handle(request(QStringLiteral("hello"), params), &session, kNow);
        QVERIFY2(accepted.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(accepted).toJson(QJsonDocument::Compact)));
        QVERIFY(session.signedHello);
        QCOMPARE(session.sessionId, sessionId);
        QCOMPARE(accepted.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("signed")).toBool(), true);

        // 篡改签名
        HypervisorEngine::Session tamperedSession;
        QJsonObject tampered = params;
        tampered.insert(QStringLiteral("sig"), QString(64, QLatin1Char('a')));
        const QJsonObject rejected = engine.handle(request(QStringLiteral("hello"), tampered),
                                                   &tamperedSession, kNow);
        QCOMPARE(rejected.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("NOT_AUTHORIZED"));

        // 过期
        HypervisorEngine::Session expiredSession;
        const qint64 oldExp = kNow - 120LL * 1000;
        QJsonObject expired = params;
        expired.insert(QStringLiteral("exp"), static_cast<double>(oldExp));
        expired.insert(QStringLiteral("sig"), DeviceIdentity::signHello(identity.deviceKey(), sessionId,
                                                                       uid, oldExp));
        const QJsonObject expiredResponse = engine.handle(request(QStringLiteral("hello"), expired),
                                                          &expiredSession, kNow);
        QCOMPARE(expiredResponse.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("NOT_AUTHORIZED"));

        // 强制签名模式下，无签名 hello 必须拒绝。
        HypervisorEngine strictEngine;
        strictEngine.setRequireHelloSignature(true);
        QVERIFY(strictEngine.loadDefaultRules());
        HypervisorEngine::Session unsignedSession;
        const QJsonObject unsignedResponse = strictEngine.handle(
            request(QStringLiteral("hello"), {{QStringLiteral("uid"), QStringLiteral("u1")}}),
            &unsignedSession, kNow);
        QCOMPARE(unsignedResponse.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("NOT_AUTHORIZED"));
    }

    void healthReportsHelloSignatureMode()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        const QJsonObject optional = engine.handle(request(QStringLiteral("health"), {}), nullptr, kNow);
        QCOMPARE(optional.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("hello_signature")).toString(), QStringLiteral("optional"));
        engine.setRequireHelloSignature(true);
        const QJsonObject required = engine.handle(request(QStringLiteral("health"), {}), nullptr, kNow);
        QCOMPARE(required.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("hello_signature")).toString(), QStringLiteral("required"));
    }

    void recordRequiresHello()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        const QJsonObject response = engine.handle(request(QStringLiteral("record"),
            recordParams(83, kNow)), &session, kNow);
        QVERIFY(!response.value(QStringLiteral("ok")).toBool());
        QCOMPARE(response.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("NO_SESSION"));
    }

    void recordAndAdvice()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        QVERIFY(engine.handle(request(QStringLiteral("hello"),
            {{QStringLiteral("user_id"), QStringLiteral("u")}}), &session, kNow)
                    .value(QStringLiteral("ok")).toBool());
        QJsonObject third;
        for (int i = 3; i >= 1; --i) {
            third = engine.handle(request(QStringLiteral("record"),
                recordParams(83, kNow - (i - 1) * 60000)), &session, kNow);
            QVERIFY2(third.value(QStringLiteral("ok")).toBool(),
                     qPrintable(third.value(QStringLiteral("error")).toObject()
                                    .value(QStringLiteral("message")).toString()));
            if (i > 1) QVERIFY(!third.value(QStringLiteral("result")).toObject()
                                   .contains(QStringLiteral("advice")));
        }
        const QJsonObject result = third.value(QStringLiteral("result")).toObject();
        QVERIFY(result.value(QStringLiteral("accepted")).toBool());
        QCOMPARE(result.value(QStringLiteral("metrics")).toArray().size(), 3);
        QVERIFY(result.contains(QStringLiteral("advice")));
        const QJsonObject advice = result.value(QStringLiteral("advice")).toObject();
        QCOMPARE(advice.value(QStringLiteral("schema")).toString(), QStringLiteral("orpi.advice.v1"));
        QCOMPARE(advice.value(QStringLiteral("module_id")).toInt(), 83);
        QCOMPARE(advice.value(QStringLiteral("source")).toString(), QStringLiteral("local"));
        QCOMPARE(advice.value(QStringLiteral("origin")).toString(), QStringLiteral("rule"));
        QVERIFY(advice.value(QStringLiteral("items")).toArray().size() >= 1);

        // advise 不消费 cooldown，仍能拿到当前命中。
        const QJsonObject advise = engine.handle(request(QStringLiteral("advise"),
            {{QStringLiteral("module_id"), 83}}), &session, kNow);
        QVERIFY(advise.value(QStringLiteral("ok")).toBool());
        QCOMPARE(advise.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
    }

    void usersAreIsolated()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session first;
        HypervisorEngine::Session second;
        engine.handle(request(QStringLiteral("hello"), {{QStringLiteral("user_id"), QStringLiteral("a")}}),
                      &first, kNow);
        engine.handle(request(QStringLiteral("hello"), {{QStringLiteral("user_id"), QStringLiteral("b")}}),
                      &second, kNow);
        for (int i = 2; i >= 0; --i)
            engine.handle(request(QStringLiteral("record"), recordParams(83, kNow - i * 60000)),
                          &first, kNow);
        const QJsonObject other = engine.handle(request(QStringLiteral("advise"),
            {{QStringLiteral("module_id"), 83}}), &second, kNow);
        QVERIFY(!other.value(QStringLiteral("ok")).toBool());
        QCOMPARE(other.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("NO_ADVICE"));
        const QJsonObject own = engine.handle(request(QStringLiteral("advise"),
            {{QStringLiteral("module_id"), 83}}), &first, kNow);
        QVERIFY(own.value(QStringLiteral("ok")).toBool());
    }

    void cooldownSuppressesRepeatRecord()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        engine.handle(request(QStringLiteral("hello"),
            {{QStringLiteral("user_id"), QStringLiteral("u")}}), &session, kNow);
        for (int i = 3; i >= 1; --i)
            engine.handle(request(QStringLiteral("record"), recordParams(83, kNow - (i - 1) * 60000)),
                          &session, kNow);
        const QJsonObject next = engine.handle(request(QStringLiteral("record"),
            recordParams(83, kNow + 1000)), &session, kNow + 1000);
        QVERIFY(next.value(QStringLiteral("ok")).toBool());
        QVERIFY(!next.value(QStringLiteral("result")).toObject().contains(QStringLiteral("advice")));
    }

    void adviseWithoutHitIsNoAdvice()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        engine.handle(request(QStringLiteral("hello"), {{QStringLiteral("user_id"), QStringLiteral("u")}}),
                      &session, kNow);
        const QJsonObject response = engine.handle(request(QStringLiteral("advise"),
            {{QStringLiteral("module_id"), 83}}), &session, kNow);
        QVERIFY(!response.value(QStringLiteral("ok")).toBool());
        QCOMPARE(response.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("NO_ADVICE"));
    }

    void recordValidationAndDedup()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);  // 进程内直调，无 socket 层签名
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        engine.handle(request(QStringLiteral("hello"), {{QStringLiteral("user_id"), QStringLiteral("u")}}),
                      &session, kNow);
        const QJsonObject first = engine.handle(request(QStringLiteral("record"),
            recordParams(83, kNow)), &session, kNow);
        QVERIFY(first.value(QStringLiteral("ok")).toBool());
        const QJsonObject duplicate = engine.handle(request(QStringLiteral("record"),
            recordParams(83, kNow)), &session, kNow);
        QVERIFY(duplicate.value(QStringLiteral("ok")).toBool());
        QCOMPARE(duplicate.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("inserted")).toInt(), 0);
        QCOMPARE(duplicate.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("duplicates")).toInt(), 3);

        const QJsonObject old = engine.handle(request(QStringLiteral("record"),
            recordParams(83, kNow - 25LL * 60 * 60 * 1000)), &session, kNow);
        QVERIFY(!old.value(QStringLiteral("ok")).toBool());
        QCOMPARE(old.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(), QStringLiteral("INVALID_ARGUMENT"));
        const QJsonObject badPayload = engine.handle(request(QStringLiteral("record"),
            recordParams(83, kNow, {{QStringLiteral("unit"), QStringLiteral("mmHg")}})), &session, kNow);
        QVERIFY(!badPayload.value(QStringLiteral("ok")).toBool());
    }

    void featuresAndFlattening()
    {
        FeatureStore store;
        RecordInput input;
        input.record = QStringLiteral("measurement.blood_pressure");
        input.moduleId = 83;
        input.moduleInstance = QStringLiteral("bp-1");
        input.payload = payload(140, 90, 100);
        for (int i = 2; i >= 0; --i) {
            input.tsMs = kNow - i * 60000;
            input.payload.insert(QStringLiteral("systolic"), 140 + (2 - i) * 5);
            QVERIFY(store.ingest(QStringLiteral("key"), input, kNow).accepted);
        }
        const FeatureSnapshot snapshot = store.snapshotForModule(QStringLiteral("key"), 83, kNow);
        QCOMPARE(snapshot.metrics.size(), 3);
        const auto metric = std::find_if(snapshot.metrics.cbegin(), snapshot.metrics.cend(),
            [](const MetricFeature &m) { return m.metric.endsWith(QStringLiteral("systolic")); });
        QVERIFY(metric != snapshot.metrics.cend());
        const WindowFeature five = metric->windows.value(QStringLiteral("5m"));
        QCOMPARE(five.n, 3);
        QCOMPARE(five.last, 150.0);
        QCOMPARE(five.mean, 145.0);
        QVERIFY(five.slope > 0.0);
        QVERIFY(five.max > five.min);
        QVERIFY(metric->windows.value(QStringLiteral("24h")).n >= 3);
    }

    void rulesFileLoads()
    {
        RuleEngine rules;
        QString error;
        QVERIFY2(rules.loadFile(QString::fromUtf8(HYPERVISOR_RULES_FILE), &error),
                 qPrintable(error));
        // 默认规则文件当前 13 条（血压 6 + 趋势 2 + 环境 3 + 红外 1 + 护栏 1）；
        // 旧断言停在 8 条，已与实际规则文件同步。
        QCOMPARE(rules.ruleCount(), 13);
        QVERIFY(!rules.disclaimer().isEmpty());
    }

    void featuresAcrossWindowsUseBuckets()
    {
        FeatureStore store;
        RecordInput input;
        input.record = QStringLiteral("measurement.blood_pressure");
        input.moduleId = 83;
        input.moduleInstance = QStringLiteral("bp-1");
        input.payload = payload(130, 80, 90);
        const qint64 offsets[] = {30LL * 60 * 1000, 2LL * 60 * 1000, 60 * 1000, 0};
        for (qint64 offset : offsets) {
            input.tsMs = kNow - offset;
            QVERIFY(store.ingest(QStringLiteral("key"), input, kNow).accepted);
        }
        const FeatureSnapshot snapshot = store.snapshotForModule(QStringLiteral("key"), 83, kNow);
        const auto metric = std::find_if(snapshot.metrics.cbegin(), snapshot.metrics.cend(),
            [](const MetricFeature &m) { return m.metric.endsWith(QStringLiteral("systolic")); });
        QVERIFY(metric != snapshot.metrics.cend());
        QCOMPARE(metric->windows.value(QStringLiteral("5m")).n, 3);
        QCOMPARE(metric->windows.value(QStringLiteral("1h")).n, 4);
        QCOMPARE(metric->windows.value(QStringLiteral("24h")).n, 4);
    }

    void outboxStripsInternalSubjects()
    {
        // _subjects 端内写在 aggregates[] 里（删除权用），出端前必须剔除：
        // 根字段与每个 aggregate 里的都不能残留，否则边仓 extra=forbid 整批拒收。
        QJsonObject batch;
        batch.insert(QStringLiteral("schema"), QStringLiteral("orpi.telemetry.v1"));
        batch.insert(QStringLiteral("_subjects"),
                     QJsonArray{QStringLiteral("0123456789abcdef")});
        batch.insert(QStringLiteral("aggregates"), QJsonArray{
            QJsonObject{
                {QStringLiteral("metric"), QStringLiteral("m")},
                {QStringLiteral("_subjects"),
                 QJsonArray{QStringLiteral("0123456789abcdef")}},
            },
        });
        const QJsonObject stripped = OutboxSender::stripInternalFields(batch);
        QVERIFY(!stripped.contains(QStringLiteral("_subjects")));
        for (const QJsonValue &value : stripped.value(QStringLiteral("aggregates")).toArray())
            QVERIFY(!value.toObject().contains(QStringLiteral("_subjects")));
        // 其余字段保留（脱敏后的聚合值不能被误删）。
        QCOMPARE(stripped.value(QStringLiteral("aggregates")).toArray().size(), 1);
    }

    void serverSideAggregationIsAnonymous()
    {
        FeatureStore store;
        RecordInput input;
        input.record = QStringLiteral("measurement.blood_pressure");
        input.moduleId = 83;
        input.moduleInstance = QStringLiteral("bp-1");
        input.payload = payload(150, 95, 105);
        for (int user = 0; user < 5; ++user) {
            for (int i = 2; i >= 0; --i) {
                input.tsMs = kNow - i * 60000;
                QVERIFY(store.ingest(fakeSubject(user), input, kNow).accepted);
            }
        }
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString outbox = dir.filePath(QStringLiteral("outbox.jsonl"));
        ServerSideAggregator aggregator;
        aggregator.setOutbox(outbox, QStringLiteral("dev-1"), QStringLiteral("edge-1"));
        aggregator.setJsonlEnabled(true);  // JSONL 默认关，测试显式打开
        QCOMPARE(aggregator.flush(store, kNow, true), 3);
        QFile file(outbox);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonObject batch = QJsonDocument::fromJson(file.readLine()).object();
        QCOMPARE(batch.value(QStringLiteral("schema")).toString(), QStringLiteral("orpi.telemetry.v1"));
        QCOMPARE(batch.value(QStringLiteral("privacy")).toObject().value(QStringLiteral("k")).toInt(), 5);
        QCOMPARE(batch.value(QStringLiteral("aggregates")).toArray().size(), 3);
        for (const QJsonValue &value : batch.value(QStringLiteral("aggregates")).toArray()) {
            const QJsonObject aggregate = value.toObject();
            QCOMPARE(aggregate.value(QStringLiteral("n_subjects")).toInt(), 5);
            QVERIFY(!aggregate.contains(QStringLiteral("user_id")));
            // 方案 §4.6 的示例载荷不带 subject 前缀；边仓模型 extra=forbid，
            // 多发一个 subjects 字段整批都会被拒。
            QVERIFY(!aggregate.contains(QStringLiteral("subjects")));
            // 仍不允许出现完整假名（32 hex）：aggregate 里任何字符串都不该命中。
            const QByteArray encoded = QJsonDocument(aggregate).toJson(QJsonDocument::Compact);
            QVERIFY2(!QRegularExpression(QStringLiteral("[0-9a-f]{32}")).match(
                         QString::fromUtf8(encoded)).hasMatch(),
                     qPrintable(QString::fromUtf8(encoded)));
        }
    }

    // v16：删除权必须同时清内存特征，否则下一个窗口会重新聚合出端。
    void featureStoreErasesSubject()
    {
        FeatureStore store;
        RecordInput input;
        input.record = QStringLiteral("measurement.blood_pressure");
        input.moduleId = 83;
        input.moduleInstance = QStringLiteral("bp-1");
        input.payload = payload(150, 95, 105);
        input.tsMs = kNow;
        QVERIFY(store.ingest(QStringLiteral("subject-a"), input, kNow).accepted);
        QVERIFY(store.seriesCount() > 0);
        store.erase(QStringLiteral("subject-a"));
        QCOMPARE(store.seriesCount(), 0);
    }

    // 方案 §0.1-20：端→边 5 min 批次；同一 1h 桶里新到的 subject 必须能再出一批。
    void serverSideEmitsNewSubjectsAfterFirstBatch()
    {
        FeatureStore store;
        RecordInput input;
        input.record = QStringLiteral("measurement.blood_pressure");
        input.moduleId = 83;
        input.moduleInstance = QStringLiteral("bp-1");
        input.payload = payload(150, 95, 105);
        const auto ingest = [&](int user, qint64 now) {
            for (int i = 2; i >= 0; --i) {
                input.tsMs = now - i * 60000;
                QVERIFY(store.ingest(fakeSubject(user), input, now).accepted);
            }
        };
        for (int user = 0; user < 5; ++user) ingest(user, kNow);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ServerSideAggregator aggregator;
        aggregator.setOutbox(dir.filePath(QStringLiteral("outbox.jsonl")),
                             QStringLiteral("dev-1"), QStringLiteral("edge-1"));
        aggregator.setJsonlEnabled(true);
        QCOMPARE(aggregator.flush(store, kNow, true), 3);
        // 同一小时桶再进 5 个新 subject；5 min 后必须再出一批，而不是等下一个整点。
        for (int user = 5; user < 10; ++user) ingest(user, kNow + 5 * 60 * 1000);
        QCOMPARE(aggregator.flush(store, kNow + 5 * 60 * 1000, false), 3);
        QFile file(dir.filePath(QStringLiteral("outbox.jsonl")));
        QVERIFY(file.open(QIODevice::ReadOnly));
        int batches = 0;
        for (const QByteArray &line : file.readAll().split('\n')) {
            if (!line.trimmed().isEmpty()) ++batches;
        }
        QCOMPARE(batches, 2);
    }

    // 方案 §4.6/§11.4：一次 flush 只能产生一条 telemetry，不能双写 outbox 表。
    void serverSideQueuesOutboxOncePerFlush()
    {
        FeatureStore store;
        RecordInput input;
        input.record = QStringLiteral("measurement.blood_pressure");
        input.moduleId = 83;
        input.moduleInstance = QStringLiteral("bp-1");
        input.payload = payload(150, 95, 105);
        for (int user = 0; user < 5; ++user) {
            for (int i = 2; i >= 0; --i) {
                input.tsMs = kNow - i * 60000;
                QVERIFY(store.ingest(fakeSubject(user), input, kNow).accepted);
            }
        }
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray key("0123456789abcdef0123456789abcdef");
        AnalyticsStore analytics;
        QString error;
        QVERIFY2(analytics.open(dir.filePath(QStringLiteral("analytics.db")), key, &error),
                 qPrintable(error));
        ServerSideAggregator aggregator;
        aggregator.setAnalytics(&analytics);
        aggregator.setOutbox(dir.filePath(QStringLiteral("outbox.jsonl")),
                             QStringLiteral("dev-1"), QStringLiteral("edge-1"));
        int calls = 0;
        aggregator.setOutboxQueue([&](const QJsonObject &batch, qint64 now) {
            ++calls;
            return analytics.enqueueOutbox(QStringLiteral("telemetry"), batch, now);
        });
        QVERIFY(aggregator.flush(store, kNow, true) > 0);
        QCOMPARE(calls, 1);
        QCOMPARE(analytics.count(QStringLiteral("outbox")), 1);
    }

    // 方案 §4.3「异常检测 = 稳健 z + 连续 N 窗口（默认 N=2）」。
    // 这里锁的是一条曾经失效的链路：`evaluate()` 开头的 streak 清理只保留
    // 「本轮命中过」的 key，而异常检测的 key（<moduleId>|<metric>|anomaly.z）
    // 从来不在那个集合里 —— 每轮开始先被清空、当轮再 +1，计数永远停在 1，
    // 告警永不触发。修复后必须做到：单窗口不告警、同窗口不重复计数、
    // 连续第二个窗口告警。
    void anomalyNeedsTwoConsecutiveWindows()
    {
        RuleEngine rules;
        QVERIFY(rules.loadJson(RuleEngine::defaultRulesJson()));

        const qint64 windowMs = 5LL * 60 * 1000;
        const auto snapshotAt = [&]() {
            FeatureSnapshot snapshot;
            snapshot.userKey = QStringLiteral("key");
            snapshot.generatedAtMs = kNow;
            MetricFeature metric;
            metric.metric = QStringLiteral("blood_pressure.systolic");
            metric.moduleId = 83;
            metric.moduleInstance = QStringLiteral("bp-1");
            WindowFeature window;
            window.n = 6;                 // ≥3 才进入异常判定
            window.robustZ = 6.0;         // 明显超阈值 3σ
            window.windowStartMs = kNow - windowMs;
            metric.windows.insert(QStringLiteral("5m"), window);
            snapshot.metrics.append(metric);
            return snapshot;
        };

        // 第一个窗口：计数 1，不告警。
        const QVector<AdviceItem> first = rules.evaluate(snapshotAt(), 83, kNow);
        QVERIFY2(first.isEmpty(), "单窗口不得产生异常建议");

        // 同一个窗口内重复评估：不重复计数，仍不告警。
        QVERIFY2(rules.evaluate(snapshotAt(), 83, kNow + 1000).isEmpty(),
                 "同一窗口内重复评估不得累加连续计数");

        // 进入第二个窗口：连续 2 个窗口超阈值，必须告警。
        const QVector<AdviceItem> second = rules.evaluate(snapshotAt(), 83, kNow + windowMs);
        QVERIFY2(!second.isEmpty(), "连续两个窗口超阈值必须产出异常建议");
        QVERIFY2(second.first().ruleId == QStringLiteral("anomaly.z"),
                 qPrintable(second.first().ruleId));
        QCOMPARE(second.first().risk, QStringLiteral("alert"));

        // 偏离回落：计数清零，第三个窗口不再告警（避免历史抖动永久累计）。
        FeatureSnapshot normal = snapshotAt();
        normal.metrics[0].windows[QStringLiteral("5m")].robustZ = 0.5;
        QVERIFY2(rules.evaluate(normal, 83, kNow + 2 * windowMs).isEmpty(),
                 "偏离回落后不得继续告警");
    }

    void rulesNoHitAndDefaultCount()
    {
        RuleEngine rules;
        QVERIFY(rules.loadJson(RuleEngine::defaultRulesJson()));
        // 13 条：血压 6（systolic/diastolic/pulse 各 watch+alert）+ 趋势 2
        // + 环境 3（温度高/湿度低/光照低）+ 红外 1（changes）+ 护栏 1 小时 1。
        // 旧断言停在 12 条（环境/红外/护栏新增时未同步），与实际默认规则对齐。
        QCOMPARE(rules.ruleCount(), 13);
        FeatureSnapshot empty;
        empty.userKey = QStringLiteral("k");
        empty.generatedAtMs = kNow;
        QVERIFY(rules.evaluate(empty, 83, kNow).isEmpty());
    }

    // 方案 §4.1：请求超时后，迟到的响应必须整帧丢弃。
    // 旧实现（HypervisorClient::reportNow / deleteMyAnalytics）在栈上建
    // QEventLoop，用 `[&]` 捕获本地变量把回调存进 pending_；5 s 超时后函数返回、
    // 栈帧销毁，迟到响应仍会执行该回调 → 写已析构的栈内存（UAF）。
    // 这里直接对这一段逻辑做回归：短超时注入，断言迟到响应不触发任何回调。
    void lateResponseAfterTimeoutIsIgnored()
    {
        HypervisorRequestTable table;
        bool callbackRan = false;
        QJsonObject written;
        const QString timeoutId = QStringLiteral("req-timeout");
        table.insert(timeoutId, [&](const QJsonObject &response) {
            callbackRan = true;
            written = response;
        }, 30);
        QCOMPARE(table.size(), 1);
        // 短超时注入：不必真等 5 s。
        QTest::qWait(80);
        // 迟到响应到达：take 必须拒绝（并把该 id 记成「迟到」）。
        HypervisorRequestTable::Callback stolen;
        QVERIFY(!table.take(timeoutId, &stolen));
        QVERIFY2(!callbackRan, "迟到的响应不得执行回调（栈帧早已销毁）");
        QVERIFY(written.isEmpty());
        QCOMPARE(table.size(), 0);
        // onReadyRead 的等价动作：先 consumeLate() 吃掉，迟到帧不会被当成
        // daemon 的主动推送帧（night advice / advice push）继续处理。
        QVERIFY(table.consumeLate(timeoutId));
        QVERIFY(!table.consumeLate(timeoutId));   // 只吃一次

        // 清扫路径：过期请求的回调交给调用方以 TIMEOUT 收尾，随后从表里消失。
        int swept = 0;
        table.insert(QStringLiteral("req-sweep"), [&](const QJsonObject &) { ++swept; }, 1);
        QTest::qWait(10);
        const QVector<HypervisorRequestTable::Callback> expired = table.takeExpired();
        QCOMPARE(static_cast<int>(expired.size()), 1);
        for (const auto &callback : expired)
            callback(ipc::failure(QString(), QStringLiteral("TIMEOUT"),
                                  QStringLiteral("request timed out")));
        QCOMPARE(swept, 1);
        QCOMPARE(table.size(), 0);

        // 未过期的正常路径不受影响：能取出回调并执行一次。
        bool fresh = false;
        table.insert(QStringLiteral("req-fresh"), [&](const QJsonObject &) { fresh = true; }, 1000);
        HypervisorRequestTable::Callback got;
        QVERIFY(table.take(QStringLiteral("req-fresh"), &got));
        QVERIFY(static_cast<bool>(got));
        got(ipc::success(QStringLiteral("req-fresh"), {}));
        QVERIFY(fresh);
        QVERIFY(!table.consumeLate(QStringLiteral("req-fresh")));
    }

    // 方案 §4.7：advice 通道的门控值来自 root 策略文件
    // （/etc/orange-pi-terminal/network-policy.json）：NetworkPolicyController
    // 读盘后 applyToGate() → setFeatureEnabledFromUi() 灌进来，NetworkGate 的
    // 成员只是运行期快照。本用例钉住三件事：
    //   1) 默认放行（相对 v2.3「默认关闭」的有意偏差，与 initialPolicy() 一致）；
    //   2) 文件里关掉 advice → 读盘 → gate 跟随；
    //   3) 直写内存态（setAdviceAllowed）不写盘，下一次策略刷新会打回文件值。
    void adviceChannelGateFollowsPolicy()
    {
        NetworkGate gate;
        QVERIFY2(gate.adviceAllowed(), "advice 通道默认放行（产品偏差，见 NetworkGate.h）");
        QVERIFY(gate.permits(NetworkGate::Purpose::Advice));
        // 其余通道仍是默认拒绝，偏差只对 advice 生效。
        QVERIFY(!gate.browserAllowed());
        QVERIFY(!gate.permits(NetworkGate::Purpose::Browser));

        // 首次运行（策略文件还不存在）：只有 advice 被放行。
        const NetworkPolicy::Policy initial = NetworkPolicy::initialPolicy();
        const auto applyPolicy = [&gate](const NetworkPolicy::Policy &policy) {
            for (const NetworkPolicy::AppPolicy &app : policy.apps)
                gate.setFeatureEnabledFromUi(NetworkPolicy::purposeForApp(app.id), app.enabled);
        };
        applyPolicy(initial);
        QVERIFY(gate.adviceAllowed());

        // 管理员在联网权限页关掉 advice → root helper 写盘 → 重新读盘 → 灌回 gate。
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("network-policy.json"));
        NetworkPolicy::Policy denied = initial;
        for (NetworkPolicy::AppPolicy &app : denied.apps) {
            if (app.id == QLatin1String("advice")) app.enabled = false;
        }
        QString error;
        QVERIFY2(NetworkPolicy::writeFile(path, NetworkPolicy::toJson(denied), &error),
                 qPrintable(error));
        const NetworkPolicy::Policy loaded = NetworkPolicy::loadFile(path, &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        applyPolicy(loaded);
        QVERIFY2(!gate.adviceAllowed(), "策略文件里的 false 必须覆盖默认放行");
        QVERIFY(!gate.permits(NetworkGate::Purpose::Advice));
        QVERIFY(!gate.allow(QStringLiteral("advice")));   // 运行期判定同样拒绝

        // 直写内存态不写盘：策略刷新会打回。QML 侧已没有直写入口
        // （setAdviceAllowedFromUi 已删），真相源只有策略文件。
        gate.setAdviceAllowed(true);
        QVERIFY(gate.adviceAllowed());
        applyPolicy(loaded);
        QVERIFY2(!gate.adviceAllowed(), "刷新后门控跟随策略文件，而不是上一次本地覆盖");

        // snapshot()/restore() 往返：Host 持久化用的是这一对。
        NetworkGate restored;
        const QVariantMap snapshot = gate.snapshot();
        QVERIFY(snapshot.contains(QStringLiteral("advice")));
        restored.restore(snapshot);
        QCOMPARE(restored.adviceAllowed(), gate.adviceAllowed());
    }
    // 访问门控（§4）在 Hypervisor 侧的后端强制：record/自动建议按
    // userKey+userId+module_id+module_instance 判定，撤销后立即停止自动建议。
    void accessPolicyScopesRecordAndAutomaticAdvice()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);
        QVERIFY(engine.loadDefaultRules());
        bool allowFirst = true;
        bool allowSecond = true;
        engine.setAccessPolicy([&](const QString &, const QString &userId, int moduleId,
                                   const QString &instance) -> QString {
            if (userId != QLatin1String("policy-user"))
                return QStringLiteral("SESSION_REQUIRED");
            if (moduleId != 83) return QStringLiteral("MODULE_ACCESS_NOT_APPROVED");
            if (instance == QLatin1String("bp-1"))
                return allowFirst ? QString() : QStringLiteral("MODULE_ACCESS_REVOKED");
            if (instance == QLatin1String("bp-2"))
                return allowSecond ? QString() : QStringLiteral("MODULE_ACCESS_REVOKED");
            return QStringLiteral("MODULE_ACCESS_UNBOUND");
        });
        HypervisorEngine::Session session;
        QVERIFY(engine.handle(request(QStringLiteral("hello"),
            {{QStringLiteral("user_id"), QStringLiteral("policy-user")}}), &session, kNow)
                    .value(QStringLiteral("ok")).toBool());

        // 两个实例都先被批准：各自产生建议（同一 module_id 不同实例互不混）。
        auto paramsFor = [](const QString &instance, qint64 ts) {
            QJsonObject params = recordParams(83, ts);
            params.insert(QStringLiteral("module_instance"), instance);
            return params;
        };
        for (int i = 2; i >= 0; --i) {
            const QJsonObject recorded = engine.handle(
                request(QStringLiteral("record"), paramsFor(QStringLiteral("bp-1"), kNow - i * 60000)),
                &session, kNow);
            QVERIFY2(recorded.value(QStringLiteral("ok")).toBool(),
                     qPrintable(QJsonDocument(recorded).toJson(QJsonDocument::Compact)));
        }
        for (int i = 2; i >= 0; --i) {
            const QJsonObject recorded = engine.handle(
                request(QStringLiteral("record"), paramsFor(QStringLiteral("bp-2"), kNow - i * 60000)),
                &session, kNow);
            QVERIFY2(recorded.value(QStringLiteral("ok")).toBool(),
                     qPrintable(QJsonDocument(recorded).toJson(QJsonDocument::Compact)));
        }

        // 撤销 bp-2：新的 record 被后端拒绝（不能靠 QML 隐藏）。
        allowSecond = false;
        const QJsonObject blocked = engine.handle(
            request(QStringLiteral("record"), paramsFor(QStringLiteral("bp-2"), kNow)),
            &session, kNow);
        QVERIFY(!blocked.value(QStringLiteral("ok")).toBool());
        QCOMPARE(blocked.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(),
                 QStringLiteral("MODULE_ACCESS_REVOKED"));
        // 自动建议只使用仍被批准的 bp-1 特征：bp-2 历史不能带进建议。
        const QJsonObject advice = engine.handle(request(QStringLiteral("advise"),
            {{QStringLiteral("module_id"), 83}}), &session, kNow);
        QVERIFY2(advice.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(advice).toJson(QJsonDocument::Compact)));

        // 撤销 bp-1：已存入的特征仍在库里，但自动建议立刻停止并返回稳定错误码。
        allowFirst = false;
        const QJsonObject denied = engine.handle(request(QStringLiteral("advise"),
            {{QStringLiteral("module_id"), 83}}), &session, kNow);
        QVERIFY(!denied.value(QStringLiteral("ok")).toBool());
        QCOMPARE(denied.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(),
                 QStringLiteral("MODULE_ACCESS_REVOKED"));
        // 重新批准后恢复建议。
        allowFirst = true;
        QVERIFY(engine.handle(request(QStringLiteral("advise"),
            {{QStringLiteral("module_id"), 83}}), &session, kNow)
                    .value(QStringLiteral("ok")).toBool());
    }

    // db.grant 按设备实例限制：SQL 的 instance 过滤 + 回填记录的访问策略双重
    // 生效，未批准/已撤销实例的记录不能被灌进特征库。
    void dbGrantRespectsInstanceScopeAndAccessPolicy()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString userId = QStringLiteral("grant-user");
        const QString path = dir.filePath(userId) + QStringLiteral("/data.db");
        const QByteArray key(32, 'G');
        QVERIFY(createUserDatabase(path, key, 3, kNow, QStringLiteral("bp-1")));
        QVERIFY(createUserDatabase(path, key, 2, kNow, QStringLiteral("bp-2")));
        const QString keyB64 = QString::fromLatin1(key.toBase64());
        const QByteArray previousRoot = qgetenv("ORANGE_PI_HV_DB_ROOT");
        qputenv("ORANGE_PI_HV_DB_ROOT", dir.path().toUtf8());

        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        const QJsonObject hello = engine.handle(request(QStringLiteral("hello"),
            {{QStringLiteral("uid"), userId},
             {QStringLiteral("protocol_versions"), QJsonArray{1}}}), &session, kNow);
        QVERIFY2(hello.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(hello).toJson(QJsonDocument::Compact)));

        auto grant = [&](const QJsonObject &extra) {
            QJsonObject params{{QStringLiteral("db_path"), path},
                               {QStringLiteral("key_b64"), keyB64},
                               {QStringLiteral("ttl_ms"), 300000}};
            for (auto it = extra.begin(); it != extra.end(); ++it)
                params.insert(it.key(), it.value());
            return engine.handle(request(QStringLiteral("db.grant"), params), &session, kNow);
        };

        // 只按 module_id + instance 授权：grant 指定 bp-2 时只回填 bp-2 的 2 行。
        const QJsonObject onlySecond = grant({{QStringLiteral("module_id"), 83},
                                              {QStringLiteral("instance"), QStringLiteral("bp-2")}});
        QVERIFY2(onlySecond.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(onlySecond).toJson(QJsonDocument::Compact)));
        QCOMPARE(onlySecond.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("backfilled")).toInt(), 2);

        // 策略只批准 bp-1：不带 instance 的 grant 仍要逐条过滤，bp-2 记录被跳过。
        engine.setAccessPolicy([](const QString &, const QString &userId, int moduleId,
                                  const QString &instance) -> QString {
            Q_UNUSED(userId);
            if (moduleId != 83) return QStringLiteral("MODULE_ACCESS_NOT_APPROVED");
            return instance == QLatin1String("bp-1") ? QString()
                                                     : QStringLiteral("MODULE_ACCESS_NOT_APPROVED");
        });
        const QJsonObject filtered = grant({{QStringLiteral("module_id"), 83}});
        QVERIFY2(filtered.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(filtered).toJson(QJsonDocument::Compact)));
        // 5 行里只有 bp-1 的 3 行通过访问策略。
        QCOMPARE(filtered.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("backfilled")).toInt(), 3);

        if (previousRoot.isEmpty()) qunsetenv("ORANGE_PI_HV_DB_ROOT");
        else qputenv("ORANGE_PI_HV_DB_ROOT", previousRoot);
    }

    // 主机推送授权表（access.set）：HypervisorClient 在 hello 后/授权变化时把
    // 已批准范围发给 daemon，daemon 据此强制 record/自动建议/db.grant；空表=全拒。
    void accessSetFromHostEnforcesGrantsAndInstanceScope()
    {
        HypervisorEngine engine;
        engine.setRequireHelloSignature(false);
        QVERIFY(engine.loadDefaultRules());
        HypervisorEngine::Session session;
        QVERIFY(engine.handle(request(QStringLiteral("hello"),
            {{QStringLiteral("uid"), QStringLiteral("grant-user")},
             {QStringLiteral("protocol_versions"), QJsonArray{1}}}), &session, kNow)
                    .value(QStringLiteral("ok")).toBool());

        // 未推送授权表前保持兼容（不额外拒绝）。
        QVERIFY(engine.handle(request(QStringLiteral("record"),
                                      recordParams(83, kNow, payload(150, 95, 105))),
                              &session, kNow).value(QStringLiteral("ok")).toBool());

        QJsonArray grants{
            QJsonObject{{QStringLiteral("user_id"), QStringLiteral("grant-user")},
                        {QStringLiteral("module_id"), 83},
                        {QStringLiteral("instance"), QStringLiteral("bp-1")}},
        };
        const QJsonObject set = engine.handle(request(QStringLiteral("access.set"),
            {{QStringLiteral("grants"), grants}}), &session, kNow);
        QVERIFY2(set.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(set).toJson(QJsonDocument::Compact)));
        QCOMPARE(set.value(QStringLiteral("result")).toObject()
                     .value(QStringLiteral("grants")).toInt(), 1);

        // 已批准实例 bp-1 可写；未批准实例 bp-2（同一 module_id）拒绝。
        auto paramsFor = [](const QString &instance, qint64 ts) {
            QJsonObject params = recordParams(83, ts);
            params.insert(QStringLiteral("module_instance"), instance);
            return params;
        };
        for (int i = 0; i < 3; ++i) {
            QVERIFY(engine.handle(request(QStringLiteral("record"),
                                          paramsFor(QStringLiteral("bp-1"), kNow - i * 60000)),
                                  &session, kNow).value(QStringLiteral("ok")).toBool());
        }
        const QJsonObject blocked = engine.handle(
            request(QStringLiteral("record"), paramsFor(QStringLiteral("bp-2"), kNow)),
            &session, kNow);
        QVERIFY(!blocked.value(QStringLiteral("ok")).toBool());
        QCOMPARE(blocked.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(),
                 QStringLiteral("MODULE_ACCESS_NOT_APPROVED"));

        // 仅保留 bp-2 授权时，bp-1 的历史特征不能继续产出自动建议。
        const QJsonArray secondOnly{
            QJsonObject{{QStringLiteral("user_id"), QStringLiteral("grant-user")},
                        {QStringLiteral("module_id"), 83},
                        {QStringLiteral("instance"), QStringLiteral("bp-2")}},
        };
        QVERIFY(engine.handle(request(QStringLiteral("access.set"),
            {{QStringLiteral("grants"), secondOnly}}), &session, kNow)
                    .value(QStringLiteral("ok")).toBool());
        const QJsonObject adviceDenied = engine.handle(
            request(QStringLiteral("advise"), {{QStringLiteral("module_id"), 83}}),
            &session, kNow);
        QVERIFY(!adviceDenied.value(QStringLiteral("ok")).toBool());
        QCOMPARE(adviceDenied.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(),
                 QStringLiteral("MODULE_ACCESS_NOT_APPROVED"));

        // 推送空表（例如该用户所有授权被撤销）：已批准实例也立即拒绝。
        const QJsonObject cleared = engine.handle(request(QStringLiteral("access.set"),
            {{QStringLiteral("grants"), QJsonArray{}}}), &session, kNow);
        QVERIFY(cleared.value(QStringLiteral("ok")).toBool());
        const QJsonObject revoked = engine.handle(
            request(QStringLiteral("record"), paramsFor(QStringLiteral("bp-1"), kNow)),
            &session, kNow);
        QVERIFY(!revoked.value(QStringLiteral("ok")).toBool());
        QCOMPARE(revoked.value(QStringLiteral("error")).toObject()
                     .value(QStringLiteral("code")).toString(),
                 QStringLiteral("MODULE_ACCESS_NOT_APPROVED"));
    }

};

QTEST_MAIN(HypervisorTest)
#include "hypervisor_test.moc"
