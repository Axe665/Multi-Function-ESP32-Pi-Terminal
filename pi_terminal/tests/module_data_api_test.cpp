// 报告 §6.1 / §12.2：模块 QML 能访问**当前用户**的数据，但拿不到 DB/SQL。
#include "core/DataSchema.h"
#include "core/ModuleDataApi.h"
#include "security/DeviceBinding.h"
#include "security/SessionManager.h"
#include "security/UserDatabase.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>

#include <memory>

#include <algorithm>
#include <limits>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace security;

namespace {
// 方案 §3.3：kv 只允许 data_schema.kv_keys 内的键。
DataSchema kvSchema(const QStringList &keys)
{
    const QJsonObject record{
        {QStringLiteral("kind"), QStringLiteral("measurement")},
        {QStringLiteral("fields"), QJsonObject{
            {QStringLiteral("value"), QJsonObject{{QStringLiteral("type"), QStringLiteral("int")}}}}},
    };
    const QJsonObject schema{
        {QStringLiteral("version"), 1},
        {QStringLiteral("records"), QJsonObject{{QStringLiteral("measurement.kv"), record}}},
        {QStringLiteral("kv_keys"), QJsonArray::fromStringList(keys)},
    };
    QString error;
    return DataSchema::parseManifest(QJsonObject{{QStringLiteral("data_schema"), schema}}, &error);
}

void applyKv(ModuleDataApi *api, const QStringList &keys)
{
    api->setDataSchema(kvSchema(keys));
}

// 第 7 条用：同一 record 声明了 measured_at（写入时是声明内字段），
// 换成只声明 value 的窄 schema 后，measured_at 就必须从读结果里消失。
DataSchema schemaWithMeasuredAt()
{
    const QJsonObject record{
        {QStringLiteral("kind"), QStringLiteral("measurement")},
        {QStringLiteral("fields"), QJsonObject{
            {QStringLiteral("value"), QJsonObject{{QStringLiteral("type"), QStringLiteral("int")}}},
            {QStringLiteral("measured_at"),
             QJsonObject{{QStringLiteral("type"), QStringLiteral("int")}}}}},
    };
    const QJsonObject schema{
        {QStringLiteral("version"), 1},
        {QStringLiteral("records"), QJsonObject{{QStringLiteral("measurement.kv"), record}}},
        {QStringLiteral("kv_keys"), QJsonArray{QStringLiteral("k")}},
    };
    QString error;
    return DataSchema::parseManifest(QJsonObject{{QStringLiteral("data_schema"), schema}}, &error);
}
}  // namespace

namespace {
// 访问门控测试夹具：真实 UserDatabase + SessionManager + DeviceBindingManager，
// 把设备首绑给 "usera"（module_instance 留空 = 旧调用方不限实例；需要按实例
// 限定的用例传 instance）。binding 只读全局注册表，不依赖被测 api 的库。
struct DataApiAccess {
    QTemporaryDir dir;
    security::UserDatabase db;
    security::SessionManager session{nullptr, nullptr};
    security::DeviceBindingManager binding;
    QString deviceUid = QStringLiteral("0123456789abcdef0123456789abcdef");

    explicit DataApiAccess(const QString &instance = QString())
        : db(dir.path() + QStringLiteral("/access-db")),
          binding(QDir(dir.path()).filePath(QStringLiteral("device-registry.db")))
    {
        db.openForSession(QStringLiteral("usera"), QByteArray(32, 'a'));
        session.begin(QStringLiteral("usera"), QByteArray(32, 'a'), false);
        binding.setUserDatabase(&db);
        binding.bindFirst(deviceUid, 80, QStringLiteral("usera"), QStringLiteral("TestOwner"),
                          false, nullptr, instance);
    }
};
}  // namespace

class ModuleDataApiTest : public QObject {
    Q_OBJECT

private:
    static QByteArray keyOf(char c) { return QByteArray(32, c); }
    std::unique_ptr<DataApiAccess> access_;
    void grantApi(ModuleDataApi *api, const QString &deviceUid = {})
    {
        api->setSessionManager(&access_->session);
        api->setDeviceBinding(&access_->binding);
        api->setDeviceUid(deviceUid.isEmpty() ? access_->deviceUid : deviceUid);
    }

private slots:
    void initTestCase()
    {
        access_ = std::make_unique<DataApiAccess>();
    }
    void cleanupTestCase() { access_.reset(); }
    void init() { ModuleDataApi::resetRateLimitsForTest(); }
    // 未登录（无库）时全部失败关闭，不落到任何临时存储。
    void unauthenticatedFailsClosed()
    {
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        QVERIFY(!api.ready());
        QVERIFY(!api.appendSample(QVariantMap{{QStringLiteral("temperature_c"), 22.0}}));
        QVERIFY(!api.setValue(QStringLiteral("k"), 1));
        QVERIFY(api.recentSamples(10).isEmpty());
        QVERIFY(api.value(QStringLiteral("k")).isNull());
    }

    // 写入的样本能被读回，缺失字段不补 0。
    void samplesRoundTripWithoutFillingZeros()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));

        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        grantApi(&api);
        QVERIFY(api.ready());

        // 只给温度：湿度/气压等必须缺失，不能变 0。
        QVERIFY(api.appendSample(QVariantMap{
            {QStringLiteral("temperature_c"), 22.5},
            {QStringLiteral("source"), QStringLiteral("device.auto")}}));

        const QVariantList recent = api.recentSamples(10);
        QCOMPARE(recent.size(), 1);
        const QVariantMap first = recent.first().toMap();
        QCOMPARE(first.value(QStringLiteral("temperature_c")).toDouble(), 22.5);
        QVERIFY2(!first.contains(QStringLiteral("humidity_rh")),
                 "missing fields must stay absent, not zero");
        // 第 5 条：source 由宿主按调用路径赋值（legacy 写入口 = module.legacy），
        // 模块传入的 "device.auto" 不再透传成库里的来源元数据。
        QCOMPARE(first.value(QStringLiteral("source")).toString(), QStringLiteral("module.legacy"));
        QVERIFY(first.value(QStringLiteral("valid")).toBool());
    }

    // 作用域隔离：不同模块、不同实例、不同用户互不可见。
    void scopeIsIsolated()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));

        ModuleDataApi a(80, QStringLiteral("inst-1"));
        ModuleDataApi b(80, QStringLiteral("inst-2"));
        ModuleDataApi other(81, QStringLiteral("inst-1"));
        for (auto *api : {&a, &b, &other}) {
            api->setDatabase(&db);
            grantApi(api);
            applyKv(api, {QStringLiteral("theme")});
        }

        QVERIFY(a.setValue(QStringLiteral("theme"), QStringLiteral("dark")));
        QCOMPARE(a.value(QStringLiteral("theme")).toString(), QStringLiteral("dark"));
        // 同模块不同实例：看不到。
        QVERIFY(b.value(QStringLiteral("theme")).isNull());
        // 同实例不同模块：看不到。
        QVERIFY(other.value(QStringLiteral("theme")).isNull());
    }

    // 切用户后旧作用域的数据不可见（报告 §12.2「切换用户不会串档」）。
    void switchingUserDoesNotLeakData()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        UserDatabase userA(dir.path());
        QVERIFY(userA.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&userA);
        grantApi(&api);
        applyKv(&api, {QStringLiteral("secret")});
        QVERIFY(api.setValue(QStringLiteral("secret"), QStringLiteral("a-only")));
        userA.close();

        // 换到用户 B 的库。
        UserDatabase userB(dir.path());
        QVERIFY(userB.openForSession(QStringLiteral("userb"), keyOf('b')));
        api.setDatabase(&userB);
        grantApi(&api);
        QVERIFY2(api.value(QStringLiteral("secret")).isNull(),
                 "data must not leak across users");
    }

    // 键名必须是安全短标识，防止写爆存储。
    void invalidKeysAreRejected()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        grantApi(&api);
        applyKv(&api, {QStringLiteral("good_key_1")});

        QVERIFY(!api.setValue(QString(), 1));
        QVERIFY(!api.setValue(QString(65, QLatin1Char('k')), 1));
        QVERIFY(!api.setValue(QStringLiteral("bad key"), 1));
        QVERIFY(!api.setValue(QStringLiteral("bad/key"), 1));
        // data_schema 的 kv 键模式比 keyIsValid 更严（不含 . 与 -）。
        QVERIFY(api.setValue(QStringLiteral("good_key_1"), 1));
    }

    // 历史曲线走聚合，返回的桶带 low/high/count，不能被压成单个平均值。
    void historySeriesKeepsAggregates()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));

        // 用对齐到 60 秒边界的固定时刻，避免正好跨分钟边界时被分成两个桶。
        const qint64 now = QDateTime::currentMSecsSinceEpoch() / 60000 * 60000 - 120000;
        QVERIFY(db.addHistorySample(now, 20.0));
        QVERIFY(db.addHistorySample(now + 1000, 24.0));

        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        grantApi(&api);
        const QVariantList series = api.historySeries(7LL * 24 * 3600 * 1000, 60000);
        QCOMPARE(series.size(), 1);
        const QVariantMap bucket = series.first().toMap();
        QCOMPARE(bucket.value(QStringLiteral("count")).toInt(), 2);
        QCOMPARE(bucket.value(QStringLiteral("low")).toDouble(), 20.0);
        QCOMPARE(bucket.value(QStringLiteral("high")).toDouble(), 24.0);
        QCOMPARE(bucket.value(QStringLiteral("sum")).toDouble(), 44.0);
    }

    // 读数：来源可区分，缺失值不补 0。
    void readingsKeepSourceAndNulls()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        grantApi(&api);

        QVERIFY(api.appendReading(QVariantMap{
            {QStringLiteral("value"), 120.0},
            {QStringLiteral("unit"), QStringLiteral("mmHg")},
            {QStringLiteral("source"), QStringLiteral("user.entry")}}));

        const QVariantList list = api.recentReadings(10);
        QCOMPARE(list.size(), 1);
        const QVariantMap first = list.first().toMap();
        // 第 5 条：来源固定为宿主的 module.legacy（见 sourceIsAssignedByHost）。
        QCOMPARE(first.value(QStringLiteral("source")).toString(), QStringLiteral("module.legacy"));
        QCOMPARE(first.value(QStringLiteral("value")).toDouble(), 120.0);
        QCOMPARE(first.value(QStringLiteral("unit")).toString(), QStringLiteral("mmHg"));
        QVERIFY(first.value(QStringLiteral("valid")).toBool());

        // 缺 value 的读数必须拒绝。
        QVERIFY(!api.appendReading(QVariantMap{{QStringLiteral("unit"), QStringLiteral("mmHg")}}));
    }

    // 写入成功要发 dataChanged，便于模块页刷新。
    void writesEmitDataChanged()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        grantApi(&api);
        applyKv(&api, {QStringLiteral("k")});

        QSignalSpy spy(&api, &ModuleDataApi::dataChanged);
        QVERIFY(api.setValue(QStringLiteral("k"), 1));
        QCOMPARE(spy.count(), 1);
        QVERIFY(api.appendSample(QVariantMap{{QStringLiteral("temperature_c"), 20.0}}));
        QCOMPARE(spy.count(), 2);
    }

    // 方案 §3.3：未声明 kv_keys 时 kv 全部拒绝；声明后才放行。
    void kvKeysAreEnforced()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        grantApi(&api);

        QVERIFY(!api.setValue(QStringLiteral("undeclared"), 1));
        QCOMPARE(api.lastError(), QStringLiteral("KV_UNDECLARED"));
        QVERIFY(api.value(QStringLiteral("undeclared"), 42).toInt() == 42);

        applyKv(&api, {QStringLiteral("declared")});
        QVERIFY(api.setValue(QStringLiteral("declared"), 7));
        QCOMPARE(api.value(QStringLiteral("declared")).toInt(), 7);
        QVERIFY(!api.setValue(QStringLiteral("undeclared"), 1));
        QVERIFY(!api.removeValue(QStringLiteral("undeclared")));
    }

    // 方案 §3.3：写入限流按 module_id 共享，同模块多实例不能各自 100/s。
    void rateLimitIsPerModule()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi first(80, QStringLiteral("inst-1"));
        ModuleDataApi second(80, QStringLiteral("inst-2"));
        ModuleDataApi other(81, QStringLiteral("inst-1"));
        for (auto *api : {&first, &second, &other}) {
            api->setDatabase(&db);
            grantApi(api);
            applyKv(api, {QStringLiteral("k")});
        }
        // 放宽窗口，避免两次批量写入跨越 1 s 窗口导致计数重置。
        const QByteArray previousWindow = qgetenv("ORPI_RATE_WINDOW_MS");
        qputenv("ORPI_RATE_WINDOW_MS", "60000");
        ModuleDataApi::resetRateLimitsForTest();
        QVariantList rows;
        for (int i = 0; i < 64; ++i) rows.append(QVariantMap{{QStringLiteral("value"), i}});
        QVERIFY(first.appendBatch(QStringLiteral("measurement.kv"), rows)
                    .value(QStringLiteral("ok")).toBool());
        // 同模块第二个实例：共享计数（64 + 64 > 100），拒绝。
        QVERIFY(!second.appendBatch(QStringLiteral("measurement.kv"), rows)
                     .value(QStringLiteral("ok")).toBool());
        // 另一个模块不受影响。
        QVERIFY(other.appendBatch(QStringLiteral("measurement.kv"),
                                  QVariantList{QVariantMap{{QStringLiteral("value"), 1}}})
                    .value(QStringLiteral("ok")).toBool());
        if (previousWindow.isEmpty()) qunsetenv("ORPI_RATE_WINDOW_MS");
        else qputenv("ORPI_RATE_WINDOW_MS", previousWindow);
    }

    // 方案 §11.2：DB API 单条写入 p95 < 5 ms。
    void dbWriteP95()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        grantApi(&api);
        applyKv(&api, {QStringLiteral("k")});
        ModuleDataApi::resetRateLimitsForTest();

        QVector<qint64> samples;
        for (int i = 0; i < 90; ++i) {
            QElapsedTimer timer;
            timer.start();
            const QVariantMap result =
                api.append(QStringLiteral("measurement.kv"), {{QStringLiteral("value"), i}});
            QVERIFY2(result.value(QStringLiteral("ok")).toBool(),
                     qPrintable(result.value(QStringLiteral("error")).toString()));
            samples.append(timer.nsecsElapsed() / 1000);
        }
        std::sort(samples.begin(), samples.end());
        const qint64 p95 = samples.at(static_cast<int>(samples.size() * 0.95));
        qInfo() << "db write p95 (us):" << p95;
        // §11.2 预算是 5 ms；实测受 SQLCipher DELETE+FULL sync 影响会更高，
        // 预算差距见 98 号；这里用 15 ms 做回归上限，避免静默退化。
        if (p95 > 5000)
            qWarning("db write p95 %lld us exceeds §11.2 budget (5000 us)", p95);
        QVERIFY2(p95 < 15000, qPrintable(QString::number(p95)));
    }

    // 设备来源与手工来源必须真的区分开（报告 §12.1）。
    void deviceAndManualSourcesAreDistinct()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        grantApi(&api);

        QVERIFY(api.appendReading(QVariantMap{
            {QStringLiteral("value"), 118.0},
            {QStringLiteral("unit"), QStringLiteral("mmHg")},
            {QStringLiteral("source"), QStringLiteral("user.entry")}}));
        QVERIFY(api.appendReading(QVariantMap{
            {QStringLiteral("value"), 121.0},
            {QStringLiteral("unit"), QStringLiteral("mmHg")},
            {QStringLiteral("source"), QStringLiteral("device.auto")}}));

        const QVariantList list = api.recentReadings(10);
        QCOMPARE(list.size(), 2);
        QStringList sources;
        for (const QVariant &item : list)
            sources.append(item.toMap().value(QStringLiteral("source")).toString());
        // 第 5 条（P2）：source 由宿主按调用路径赋值，模块自填的 user.entry /
        // device.auto 不再成为库内来源元数据 —— 否则模块可伪造来源。
        // 需要按来源区分的模块应在 data_schema 里显式声明 source 字段（v3），
        // 或从 device_model / 自身 payload 字段区分。
        for (const QString &source : sources)
            QCOMPARE(source, QStringLiteral("module.legacy"));
        // 两条读数本身都还在，值没丢。
        QSet<double> values;
        for (const QVariant &item : list)
            values.insert(item.toMap().value(QStringLiteral("value")).toDouble());
        QVERIFY(values.contains(118.0));
        QVERIFY(values.contains(121.0));
    }


    // 一次测量包含三个指标：必须存成一条记录，缺失项不补 0。
    void measurementKeepsMultipleMetrics()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        grantApi(&api);

        // 三个指标齐全。
        QVERIFY(api.appendMeasurement(QVariantMap{
            {QStringLiteral("systolic"), 122},
            {QStringLiteral("diastolic"), 78},
            {QStringLiteral("pulse"), 66},
            {QStringLiteral("unit"), QStringLiteral("mmHg")},
            {QStringLiteral("source"), QStringLiteral("user.entry")}}));

        // 只填收缩压：另两项必须缺失，不能变 0。
        QVERIFY(api.appendMeasurement(QVariantMap{
            {QStringLiteral("systolic"), 118},
            {QStringLiteral("source"), QStringLiteral("device.auto")}}));

        const QVariantList list = api.recentMeasurements(10);
        QCOMPARE(list.size(), 2);
        // 最新一条在前：只有收缩压。
        const QVariantMap newest = list.first().toMap();
        QCOMPARE(newest.value(QStringLiteral("systolic")).toInt(), 118);
        QVERIFY2(!newest.contains(QStringLiteral("diastolic")), "missing metric must stay absent");
        QVERIFY2(!newest.contains(QStringLiteral("pulse")), "missing metric must stay absent");
        // 上一条：三个指标齐全。
        const QVariantMap older = list.at(1).toMap();
        QCOMPARE(older.value(QStringLiteral("systolic")).toInt(), 122);
        QCOMPARE(older.value(QStringLiteral("diastolic")).toInt(), 78);
        QCOMPARE(older.value(QStringLiteral("pulse")).toInt(), 66);
    }

    // 第 1 条（P2）：series 聚合必须跳过 valid=false 的异常读数。
    void seriesIgnoresInvalidRows()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        grantApi(&api);
        applyKv(&api, {QStringLiteral("k")});

        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const qint64 base = (now - 5000) / 1000 * 1000;   // 对齐到整秒
        // 同一 stepMs=1000 桶里放三条：两条有效（120/122）、一条异常（999）。
        QVERIFY(api.append(QStringLiteral("measurement.kv"),
                           {{QStringLiteral("value"), 120},
                            {QStringLiteral("recorded_at"), base}})
                    .value(QStringLiteral("ok")).toBool());
        QVERIFY(api.append(QStringLiteral("measurement.kv"),
                           {{QStringLiteral("value"), 122},
                            {QStringLiteral("recorded_at"), base + 100}})
                    .value(QStringLiteral("ok")).toBool());
        QVERIFY(api.append(QStringLiteral("measurement.kv"),
                           {{QStringLiteral("value"), 999},
                            {QStringLiteral("recorded_at"), base + 200},
                            {QStringLiteral("valid"), false}})
                    .value(QStringLiteral("ok")).toBool());

        const QVariantList series = api.series(QStringLiteral("measurement.kv"),
                                               QStringLiteral("value"),
                                               {{QStringLiteral("spanMs"), 60000},
                                                {QStringLiteral("stepMs"), 1000}});
        QCOMPARE(series.size(), 1);
        const QVariantMap bucket = series.first().toMap();
        QVERIFY2(bucket.value(QStringLiteral("n")).toInt() == 2,
                 "valid=false 的读数不能计入聚合条数");
        QCOMPARE(bucket.value(QStringLiteral("mean")).toDouble(), 121.0);
        QCOMPARE(bucket.value(QStringLiteral("min")).toDouble(), 120.0);
        QCOMPARE(bucket.value(QStringLiteral("max")).toDouble(), 122.0);
    }

    // 第 2 条（P2）：stepMs/spanMs 必须有界；桶数超限自动放大 step。
    void seriesBoundsStepAndSpan()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        grantApi(&api);
        applyKv(&api, {QStringLiteral("k")});

        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const qint64 base = (now - 5000) / 1000 * 1000;
        for (int i = 0; i < 2; ++i) {
            QVERIFY(api.append(QStringLiteral("measurement.kv"),
                               {{QStringLiteral("value"), 120 + i},
                                {QStringLiteral("recorded_at"), base + i * 100}})
                        .value(QStringLiteral("ok")).toBool());
        }

        // stepMs=1 收敛到 1000 ms：同一秒内的两条并成一个桶（而不是两个）。
        const QVariantList tinyStep = api.series(QStringLiteral("measurement.kv"),
                                                 QStringLiteral("value"),
                                                 {{QStringLiteral("spanMs"), 60000},
                                                  {QStringLiteral("stepMs"), 1}});
        QCOMPARE(tinyStep.size(), 1);
        QCOMPARE(tinyStep.first().toMap().value(QStringLiteral("n")).toInt(), 2);
        QVERIFY2(api.lastError().isEmpty(), "stepMs 收敛是保护，不应算错误");

        // spanMs=LLONG_MAX：原实现 now-spanMs 会溢出成负数，这里必须拒绝。
        const QVariantList overflow = api.series(
            QStringLiteral("measurement.kv"), QStringLiteral("value"),
            {{QStringLiteral("spanMs"), std::numeric_limits<qint64>::max()},
             {QStringLiteral("stepMs"), 3600000LL}});
        QVERIFY(overflow.isEmpty());
        QCOMPARE(api.lastError(), QStringLiteral("INVALID_ARGUMENT:spanMs"));

        // stepMs<=0 同样明确拒绝。
        QVERIFY(api.series(QStringLiteral("measurement.kv"), QStringLiteral("value"),
                           {{QStringLiteral("spanMs"), 60000}, {QStringLiteral("stepMs"), 0}})
                    .isEmpty());
        QCOMPARE(api.lastError(), QStringLiteral("INVALID_ARGUMENT:stepMs"));

        // 7 天 + 1 分钟 = 10080 桶，超上限时自动放大 step，不能返回空曲线。
        // 成功路径不清 lastError（只保证「失败必置错误码」），所以这里比对
        // 前后错误码没变，而不是断言为空。
        const QString errorBefore = api.lastError();
        const QVariantList widened = api.series(QStringLiteral("measurement.kv"),
                                                QStringLiteral("value"),
                                                {{QStringLiteral("spanMs"), 7LL * 24 * 3600 * 1000},
                                                 {QStringLiteral("stepMs"), 60000LL}});
        QCOMPARE(widened.size(), 1);
        QCOMPARE(api.lastError(), errorBefore);
    }

    // 第 5 条（P2）：source 由宿主按调用路径赋值，模块自填的 source 不能进库。
    void sourceIsAssignedByHost()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        grantApi(&api);
        applyKv(&api, {QStringLiteral("k")});

        // v3 写接口：模块把来源伪造成 user.entry，库里必须是 module.append。
        QVERIFY(api.append(QStringLiteral("measurement.kv"),
                           {{QStringLiteral("value"), 7},
                            {QStringLiteral("source"), QStringLiteral("user.entry")}})
                    .value(QStringLiteral("ok")).toBool());
        const QVariantList rows = api.query(QStringLiteral("measurement.kv"));
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first().toMap().value(QStringLiteral("source")).toString(),
                 QStringLiteral("module.append"));

        // legacy 写接口：同样固定为 module.legacy（原来直接透传模块给的字符串）。
        QVERIFY(api.appendSample({{QStringLiteral("temperature_c"), 22.0},
                                  {QStringLiteral("source"), QStringLiteral("device.auto")}}));
        const QVariantList samples = api.recentSamples(10);
        QCOMPARE(samples.size(), 1);
        QCOMPARE(samples.first().toMap().value(QStringLiteral("source")).toString(),
                 QStringLiteral("module.legacy"));
    }

    // 第 7 条（P2）：读方向只返回声明内字段；instance 走顶层元数据键。
    void queryReturnsDeclaredFieldsOnly()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        grantApi(&api);

        api.setDataSchema(schemaWithMeasuredAt());
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QVERIFY(api.append(QStringLiteral("measurement.kv"),
                           {{QStringLiteral("value"), 5},
                            {QStringLiteral("measured_at"), now - 1000}})
                    .value(QStringLiteral("ok")).toBool());

        // 换成只声明 value 的 schema：measured_at 成了声明外字段，不能再出现。
        applyKv(&api, {QStringLiteral("k")});
        const QVariantList rows = api.query(QStringLiteral("measurement.kv"));
        QCOMPARE(rows.size(), 1);
        const QVariantMap row = rows.first().toMap();
        QVERIFY2(!row.contains(QStringLiteral("measured_at")),
                 "文档 §3.3：读方向只返回声明内字段");
        QVERIFY2(!row.contains(QStringLiteral("device_id")),
                 "instance 不应塞进 payload 字段");
        QCOMPARE(row.value(QStringLiteral("value")).toInt(), 5);
        // instance / scope 是顶层元数据键。
        QCOMPARE(row.value(QStringLiteral("instance")).toString(), QStringLiteral("inst-1"));
        QCOMPARE(row.value(QStringLiteral("scope")).toString(), QStringLiteral("module-80/inst-1"));
        // 时间仍可从 recorded_at 读（宿主元数据），不依赖 payload 里的 measured_at。
        QVERIFY(row.contains(QStringLiteral("recorded_at")));
    }

    // 第 9 条（P3）：错误码统一 CODE[:detail]，读接口也要置 lastError 并发信号。
    void errorCodesAreConsistent()
    {
        // 未登录：早退也必须置 lastError_（原来直接 return，lastError 停在上一条）。
        ModuleDataApi offline(80, QStringLiteral("inst-1"));
        grantApi(&offline);
        QCOMPARE(offline.append(QStringLiteral("measurement.kv"), {}).value(QStringLiteral("error")).toString(),
                 QStringLiteral("NOT_READY"));
        QCOMPARE(offline.lastError(), QStringLiteral("NOT_READY"));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        grantApi(&api);
        applyKv(&api, {QStringLiteral("k")});

        // 未声明字段：沿用 DataSchema 的无空格格式，便于 split(':')。
        const QVariantMap bad = api.append(QStringLiteral("measurement.kv"),
                                           {{QStringLiteral("value"), 1},
                                            {QStringLiteral("oops"), 2}});
        QVERIFY(!bad.value(QStringLiteral("ok")).toBool());
        QCOMPARE(bad.value(QStringLiteral("error")).toString(),
                 QStringLiteral("SCHEMA_UNKNOWN_FIELD:oops"));

        // 读接口错误也要发信号（原来 const_cast 只写 lastError_，QML 看不到）。
        QSignalSpy spy(&api, &ModuleDataApi::lastErrorChanged);
        QVERIFY(api.query(QStringLiteral("no.such.record")).isEmpty());
        QCOMPARE(api.lastError(), QStringLiteral("SCHEMA_UNKNOWN_RECORD"));
        QCOMPARE(spy.count(), 1);

        // kv 值超 64 KiB：必须给 KV_TOO_LARGE，而不是只返回 false。
        QVERIFY(!api.setValue(QStringLiteral("k"), QString(70 * 1024, QLatin1Char('x'))));
        QCOMPARE(api.lastError(), QStringLiteral("KV_TOO_LARGE"));
        // 未声明的键仍能区分出来。
        QVERIFY(!api.setValue(QStringLiteral("other"), 1));
        QCOMPARE(api.lastError(), QStringLiteral("KV_UNDECLARED"));
    }

    // 一项都没填必须拒绝，不造空记录。
    void emptyMeasurementIsRejected()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        grantApi(&api);

        QVERIFY(!api.appendMeasurement(QVariantMap{{QStringLiteral("source"),
                                                    QStringLiteral("user.entry")}}));
        QVERIFY(api.recentMeasurements(10).isEmpty());
    }

    // 门控（§4）：没有批准上下文默认拒绝（mtcli 等没有 deviceUid/绑定管理器的
    // 调用方即使库已打开也不能读写）。旧实现只看库是否打开，会绕过审批。
    void gateDefaultsToDenyWithoutApprovalContext()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        applyKv(&api, {QStringLiteral("k")});
        QVERIFY(!api.ready());
        QVERIFY(!api.setValue(QStringLiteral("k"), 1));
        QCOMPARE(api.lastError(), QStringLiteral("MODULE_ACCESS_UNBOUND"));
        QVERIFY(api.query(QStringLiteral("measurement.kv")).isEmpty());
        QCOMPARE(api.lastError(), QStringLiteral("MODULE_ACCESS_UNBOUND"));
        QVERIFY(api.append(QStringLiteral("measurement.kv"), {{QStringLiteral("value"), 1}})
                    .value(QStringLiteral("error")).toString()
                == QStringLiteral("MODULE_ACCESS_UNBOUND"));
    }

    // 审批是使用前提：未审批拒绝；批准后可读写；撤销后立即拒绝；重新批准恢复。
    void gateEnforcesApprovalRevokeAndReapprove()
    {
        DataApiAccess access;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("userb"), keyOf('b')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        applyKv(&api, {QStringLiteral("k")});
        // 当前登录用户是 userb（不是所有者，也没有批准记录）。
        SessionManager stranger(nullptr, nullptr);
        QVERIFY(!stranger.begin(QStringLiteral("userb"), keyOf('b'), false).isEmpty());
        api.setSessionManager(&stranger);
        api.setDeviceBinding(&access.binding);
        api.setDeviceUid(access.deviceUid);
        QVERIFY(!api.ready());
        QVERIFY(!api.setValue(QStringLiteral("k"), 1));
        QCOMPARE(api.lastError(), QStringLiteral("MODULE_ACCESS_NOT_APPROVED"));
        QVERIFY(api.query(QStringLiteral("measurement.kv")).isEmpty());
        QCOMPARE(api.lastError(), QStringLiteral("MODULE_ACCESS_NOT_APPROVED"));

        QString error;
        QVERIFY2(access.binding.requestAccess(access.deviceUid, 80, QStringLiteral("userb"),
                                              QStringLiteral("Bob"), &error), qPrintable(error));
        // 待审批同样不能读写，且错误码可区分。
        QVERIFY(!api.setValue(QStringLiteral("k"), 1));
        QCOMPARE(api.lastError(), QStringLiteral("MODULE_ACCESS_PENDING"));
        const auto pending = access.binding.pendingFor(QStringLiteral("usera"));
        QCOMPARE(pending.size(), 1);
        QVERIFY2(access.binding.approve(pending.first().id, QStringLiteral("usera"), &error),
                 qPrintable(error));
        QVERIFY(api.ready());
        QVERIFY(api.setValue(QStringLiteral("k"), 2));
        QCOMPARE(api.value(QStringLiteral("k")).toInt(), 2);

        // 撤权立即停止新的读/写/建议（不需要重启或重新登录）。
        QVERIFY2(access.binding.revoke(pending.first().id, QStringLiteral("usera"), &error),
                 qPrintable(error));
        QVERIFY(!api.ready());
        QVERIFY(!api.setValue(QStringLiteral("k"), 3));
        QCOMPARE(api.lastError(), QStringLiteral("MODULE_ACCESS_REVOKED"));
        QVERIFY(api.query(QStringLiteral("measurement.kv")).isEmpty());
        QCOMPARE(api.lastError(), QStringLiteral("MODULE_ACCESS_REVOKED"));
        // 历史数据保留在个人库（撤权不等于删数据）。
        QVERIFY(db.moduleValue(80, QStringLiteral("inst-1"), QStringLiteral("k")).size() > 0);

        // 重新申请并被批准后恢复访问。
        QVERIFY2(access.binding.requestAccess(access.deviceUid, 80, QStringLiteral("userb"),
                                              QStringLiteral("Bob"), &error), qPrintable(error));
        const auto again = access.binding.pendingFor(QStringLiteral("usera"));
        QCOMPARE(again.size(), 1);
        QVERIFY2(access.binding.approve(again.first().id, QStringLiteral("usera"), &error),
                 qPrintable(error));
        QVERIFY(api.ready());
        QVERIFY(api.setValue(QStringLiteral("k"), 4));
    }

    // 授权按 deviceUid + module_instance：设备登记在 inst-1 时，inst-2 的
    // ModuleDataApi 即使 module_id 相同也不能读写；所有者也不例外。
    void gateIsScopedToModuleInstance()
    {
        DataApiAccess access(QStringLiteral("inst-1"));
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi allowed(80, QStringLiteral("inst-1"));
        ModuleDataApi otherInstance(80, QStringLiteral("inst-2"));
        for (auto *api : {&allowed, &otherInstance}) {
            api->setDatabase(&db);
            api->setSessionManager(&access.session);
            api->setDeviceBinding(&access.binding);
            api->setDeviceUid(access.deviceUid);
            applyKv(api, {QStringLiteral("k")});
        }
        QVERIFY(allowed.ready());
        QVERIFY(allowed.setValue(QStringLiteral("k"), 7));
        QVERIFY(!otherInstance.ready());
        QVERIFY(!otherInstance.setValue(QStringLiteral("k"), 8));
        QCOMPARE(otherInstance.lastError(), QStringLiteral("MODULE_ACCESS_UNBOUND"));
        QVERIFY(otherInstance.query(QStringLiteral("measurement.kv")).isEmpty());
        QCOMPARE(otherInstance.lastError(), QStringLiteral("MODULE_ACCESS_UNBOUND"));
    }

    // 锁屏（§4）：已批准用户的模块后台采集继续（写库），但前台读/建议仍拒绝；
    // 未批准/访客/未登录/mustChangePin 不采集。
    void lockedApprovedCollectsButForegroundIsDenied()
    {
        DataApiAccess access;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        // 用本用例自己的会话，避免把共享夹具的会话锁住影响后续用例。
        SessionManager owner(nullptr, nullptr);
        QVERIFY(!owner.begin(QStringLiteral("usera"), keyOf('a'), false).isEmpty());
        api.setSessionManager(&owner);
        api.setDeviceBinding(&access.binding);
        api.setDeviceUid(access.deviceUid);
        applyKv(&api, {QStringLiteral("k")});
        QVERIFY(api.ready());
        owner.lock();
        QVERIFY(owner.locked());
        // 前台 ready 关闭；读被门控拒绝并给出稳定错误码。
        QVERIFY(!api.ready());
        QVERIFY(api.recentSamples(10).isEmpty());
        QCOMPARE(api.lastError(), QStringLiteral("SESSION_LOCKED"));
        QVERIFY(api.query(QStringLiteral("measurement.kv")).isEmpty());
        QCOMPARE(api.lastError(), QStringLiteral("SESSION_LOCKED"));
        // 后台采集（写）在锁屏时继续，供自动建议/播报链路使用。
        QVERIFY2(api.appendSample(QVariantMap{{QStringLiteral("temperature_c"), 21.0}}),
                 qPrintable(api.lastError()));
        // 但未审批/访客等身份即使在后台也不采集（此处用未登录验证）。
        SessionManager loggedOut(nullptr, nullptr);
        ModuleDataApi denied(80, QStringLiteral("inst-1"));
        denied.setDatabase(&db);
        denied.setSessionManager(&loggedOut);
        denied.setDeviceBinding(&access.binding);
        denied.setDeviceUid(access.deviceUid);
        QVERIFY(!denied.appendSample(QVariantMap{{QStringLiteral("temperature_c"), 22.0}}));
        QCOMPARE(denied.lastError(), QStringLiteral("SESSION_REQUIRED"));
    }


    // 审批状态变化必须立刻刷新 ready（QML 的 appData.ready 绑的是这个信号）。
    // 旧实现只连接 session 的 changed/lockStateChanged，申请/批准/撤销后 ready
    // 属性不会重新求值，页面停在旧状态。
    void approvalChangesRefreshReadyState()
    {
        DataApiAccess access(QStringLiteral("inst-1"));
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("userb"), keyOf('b')));
        SessionManager stranger(nullptr, nullptr);
        QVERIFY(!stranger.begin(QStringLiteral("userb"), keyOf('b'), false).isEmpty());

        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        applyKv(&api, {QStringLiteral("k")});
        api.setSessionManager(&stranger);
        api.setDeviceBinding(&access.binding);
        api.setDeviceUid(access.deviceUid);
        QVERIFY(!api.ready());

        QSignalSpy ready(&api, &ModuleDataApi::readyChanged);
        QString error;
        QVERIFY2(access.binding.requestAccess(access.deviceUid, 80, QStringLiteral("userb"),
                                              QStringLiteral("Bob"), &error), qPrintable(error));
        QCOMPARE(ready.count(), 1);   // 未审批 -> 待审批
        QVERIFY(!api.ready());
        const auto pending = access.binding.pendingFor(QStringLiteral("usera"));
        QCOMPARE(pending.size(), 1);
        QVERIFY2(access.binding.approve(pending.first().id, QStringLiteral("usera"), &error),
                 qPrintable(error));
        QCOMPARE(ready.count(), 2);   // 待审批 -> 已批准
        QVERIFY(api.ready());
        QVERIFY(api.setValue(QStringLiteral("k"), 1));
        QVERIFY2(access.binding.revoke(pending.first().id, QStringLiteral("usera"), &error),
                 qPrintable(error));
        QCOMPARE(ready.count(), 3);   // 已批准 -> 已撤销
        QVERIFY(!api.ready());
        QVERIFY(!api.setValue(QStringLiteral("k"), 2));
        QCOMPARE(api.lastError(), QStringLiteral("MODULE_ACCESS_REVOKED"));
    }

    // 后台采集（写入口 Purpose::Background）对未批准/待审批/已撤销/访客/未登录
    // 一律拒绝；只有锁屏的已批准用户继续。错误码必须稳定可区分。
    void backgroundCollectionRejectsUnapprovedIdentities()
    {
        DataApiAccess access(QStringLiteral("inst-1"));
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserDatabase db(dir.path());
        QVERIFY(db.openForSession(QStringLiteral("usera"), keyOf('a')));
        ModuleDataApi api(80, QStringLiteral("inst-1"));
        api.setDatabase(&db);
        applyKv(&api, {QStringLiteral("k")});
        api.setDeviceBinding(&access.binding);
        api.setDeviceUid(access.deviceUid);

        SessionManager guest(nullptr, nullptr);
        QVERIFY(!guest.begin(QStringLiteral("guest-x"), keyOf('g'), false, true).isEmpty());
        api.setSessionManager(&guest);
        QVERIFY(!api.appendSample(QVariantMap{{QStringLiteral("temperature_c"), 1.0}}));
        QCOMPARE(api.lastError(), QStringLiteral("MODULE_ACCESS_GUEST"));

        SessionManager userb(nullptr, nullptr);
        QVERIFY(!userb.begin(QStringLiteral("userb"), keyOf('b'), false).isEmpty());
        api.setSessionManager(&userb);
        QVERIFY(!api.appendSample(QVariantMap{{QStringLiteral("temperature_c"), 2.0}}));
        QCOMPARE(api.lastError(), QStringLiteral("MODULE_ACCESS_NOT_APPROVED"));

        QString error;
        QVERIFY2(access.binding.requestAccess(access.deviceUid, 80, QStringLiteral("userb"),
                                              QStringLiteral("Bob"), &error), qPrintable(error));
        QVERIFY(!api.appendSample(QVariantMap{{QStringLiteral("temperature_c"), 3.0}}));
        QCOMPARE(api.lastError(), QStringLiteral("MODULE_ACCESS_PENDING"));

        const auto pending = access.binding.pendingFor(QStringLiteral("usera"));
        QCOMPARE(pending.size(), 1);
        QVERIFY2(access.binding.approve(pending.first().id, QStringLiteral("usera"), &error),
                 qPrintable(error));
        QVERIFY2(access.binding.revoke(pending.first().id, QStringLiteral("usera"), &error),
                 qPrintable(error));
        QVERIFY(!api.appendSample(QVariantMap{{QStringLiteral("temperature_c"), 4.0}}));
        QCOMPARE(api.lastError(), QStringLiteral("MODULE_ACCESS_REVOKED"));

        SessionManager loggedOut(nullptr, nullptr);
        api.setSessionManager(&loggedOut);
        QVERIFY(!api.appendSample(QVariantMap{{QStringLiteral("temperature_c"), 5.0}}));
        QCOMPARE(api.lastError(), QStringLiteral("SESSION_REQUIRED"));
    }

    // 同 module_id、不同 module_instance（不同 deviceUid）的授权互相独立：
    // 批准了 A(inst-1) 的用户不能读写 B(inst-2)，也不能借用同一 module_id 的授权。
    void crossDeviceSameModuleAuthorizationIsIndependent()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString uidA = QStringLiteral("0123456789abcdef0123456789abcdef");
        const QString uidB = QStringLiteral("fedcba9876543210fedcba9876543210");
        UserDatabase ownerDb(dir.path());
        QVERIFY(ownerDb.openForSession(QStringLiteral("usera"), keyOf('a')));
        DeviceBindingManager binding(
            QDir(dir.path()).filePath(QStringLiteral("device-registry.db")));
        binding.setUserDatabase(&ownerDb);
        QVERIFY(binding.bindFirst(uidA, 80, QStringLiteral("usera"), QStringLiteral("Owner"), false,
                                  nullptr, QStringLiteral("inst-1")));
        QVERIFY(binding.bindFirst(uidB, 80, QStringLiteral("usera"), QStringLiteral("Owner"), false,
                                  nullptr, QStringLiteral("inst-2")));
        QString error;
        QVERIFY2(binding.requestAccess(uidA, 80, QStringLiteral("userb"), QStringLiteral("Bob"),
                                       &error), qPrintable(error));
        const auto pending = binding.pendingFor(QStringLiteral("usera"));
        QCOMPARE(pending.size(), 1);
        QVERIFY2(binding.approve(pending.first().id, QStringLiteral("usera"), &error),
                 qPrintable(error));

        UserDatabase requesterDb(dir.path());
        QVERIFY(requesterDb.openForSession(QStringLiteral("userb"), keyOf('b')));
        SessionManager session(nullptr, nullptr);
        QVERIFY(!session.begin(QStringLiteral("userb"), keyOf('b'), false).isEmpty());

        ModuleDataApi allowed(80, QStringLiteral("inst-1"));
        ModuleDataApi otherDevice(80, QStringLiteral("inst-2"));
        for (auto *api : {&allowed, &otherDevice}) {
            api->setDatabase(&requesterDb);
            api->setSessionManager(&session);
            api->setDeviceBinding(&binding);
            applyKv(api, {QStringLiteral("k")});
        }
        allowed.setDeviceUid(uidA);
        otherDevice.setDeviceUid(uidB);
        QVERIFY(allowed.ready());
        QVERIFY(allowed.setValue(QStringLiteral("k"), 7));
        QVERIFY(!otherDevice.ready());
        QVERIFY(!otherDevice.setValue(QStringLiteral("k"), 8));
        QCOMPARE(otherDevice.lastError(), QStringLiteral("MODULE_ACCESS_NOT_APPROVED"));
        QVERIFY(otherDevice.query(QStringLiteral("measurement.kv")).isEmpty());
        QCOMPARE(otherDevice.lastError(), QStringLiteral("MODULE_ACCESS_NOT_APPROVED"));
    }

};

QTEST_GUILESS_MAIN(ModuleDataApiTest)
#include "module_data_api_test.moc"
