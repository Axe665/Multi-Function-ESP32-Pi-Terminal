// 桥板级 RFID 事件进入宿主事件检测器时的过滤：
//   - rfid_card 只接受桥板算好的 uid_index；旧 uid/uid_len 一律拒绝；
//   - rfid_status 是遥测事件，不带原始 UID/索引，也不要求模块字段；
//   - 两者都不参与按 module_instance 的序号窗口。
#include "core/HostEventDetector.h"
#include "protocol/control_event.h"

#include <QJsonObject>
#include <QSignalSpy>
#include <QtTest>

namespace {
QJsonObject withBase(const QJsonObject &extra)
{
    QJsonObject event{
        {QStringLiteral("schema"), QStringLiteral("p0-control-v1")},
        {QStringLiteral("bridge_id"), QStringLiteral("bridge-1")},
        {QStringLiteral("key_id"), QStringLiteral("a1")},
        {QStringLiteral("boot_id"), QStringLiteral("0123456789abcdef0123456789abcdef")},
        {QStringLiteral("session_id"), QStringLiteral("fedcba9876543210fedcba9876543210")},
        {QStringLiteral("uptime_ms"), 1000},
        {QStringLiteral("event_id"), 5},
        {QStringLiteral("ttl_ms"), 3000},
    };
    for (auto it = extra.begin(); it != extra.end(); ++it) event.insert(it.key(), it.value());
    return event;
}

const QString kIndex = QStringLiteral(
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");

QJsonObject validStatus()
{
    return withBase({
        {QStringLiteral("event"), QStringLiteral("rfid_status")},
        {QStringLiteral("reader_id"), QStringLiteral("rc522-1")},
        {QStringLiteral("enabled"), true},
        {QStringLiteral("online"), true},
        {QStringLiteral("version"), 146},
        {QStringLiteral("reports"), 9},
        {QStringLiteral("read_errors"), 2},
        {QStringLiteral("tx_failures"), 0},
        {QStringLiteral("last_error"), 0},
        {QStringLiteral("key_ready"), true},
    });
}
}  // namespace

class RfidEventTest : public QObject {
    Q_OBJECT
private slots:
    void indexCardEventIsEmitted()
    {
        HostEventDetector detector;
        QSignalSpy spy(&detector, &HostEventDetector::detected);
        const QJsonObject event = withBase({
            {QStringLiteral("event"), QStringLiteral("rfid_card")},
            {QStringLiteral("reader_id"), QStringLiteral("rc522-1")},
            {QStringLiteral("uid_index"), kIndex},
        });
        QVERIFY(HostEventDetector::valid(event));
        detector.consume(event);
        QCOMPARE(spy.count(), 1);
        const QJsonObject emitted = spy.takeFirst().at(0).toJsonObject();
        QCOMPARE(emitted.value(QStringLiteral("event")).toString(), QStringLiteral("rfid_card"));
        QCOMPARE(emitted.value(QStringLiteral("uid_index")).toString(), kIndex);
        QVERIFY(!emitted.contains(QStringLiteral("uid")));
        QVERIFY(!emitted.contains(QStringLiteral("uid_len")));
    }

    void legacyRawCardEventIsNotEmitted()
    {
        HostEventDetector detector;
        QSignalSpy spy(&detector, &HostEventDetector::detected);
        const QJsonObject legacy = withBase({
            {QStringLiteral("event"), QStringLiteral("rfid_card")},
            {QStringLiteral("reader_id"), QStringLiteral("rc522-1")},
            {QStringLiteral("uid"), QStringLiteral("a1b2c3d4")},
            {QStringLiteral("uid_len"), 4},
        });
        QVERIFY(!HostEventDetector::valid(legacy));
        detector.consume(legacy);
        QCOMPARE(spy.count(), 0);

        // 即使同时带合法 uid_index，旧 raw 字段也必须拒收。
        const QJsonObject downgrade = withBase({
            {QStringLiteral("event"), QStringLiteral("rfid_card")},
            {QStringLiteral("reader_id"), QStringLiteral("rc522-1")},
            {QStringLiteral("uid_index"), kIndex},
            {QStringLiteral("uid"), QStringLiteral("a1b2c3d4")},
        });
        QVERIFY(!HostEventDetector::valid(downgrade));
        detector.consume(downgrade);
        QCOMPARE(spy.count(), 0);
    }

    void statusTelemetryIsEmittedWithoutModuleFields()
    {
        HostEventDetector detector;
        QSignalSpy spy(&detector, &HostEventDetector::detected);
        const QJsonObject event = validStatus();
        QVERIFY(HostEventDetector::valid(event));
        detector.consume(event);
        QCOMPARE(spy.count(), 1);
        const QJsonObject emitted = spy.takeFirst().at(0).toJsonObject();
        QCOMPARE(emitted.value(QStringLiteral("event")).toString(), QStringLiteral("rfid_status"));
        QVERIFY(!emitted.contains(QStringLiteral("uid")));
        QVERIFY(!emitted.contains(QStringLiteral("uid_index")));
    }

    void statusCarryingUidIsRejected()
    {
        HostEventDetector detector;
        QSignalSpy spy(&detector, &HostEventDetector::detected);
        for (const auto &raw : {QPair<QString, QJsonValue>{QStringLiteral("uid"), QStringLiteral("a1b2c3d4")},
                                QPair<QString, QJsonValue>{QStringLiteral("uid_len"), 4},
                                QPair<QString, QJsonValue>{QStringLiteral("uid_index"), kIndex}}) {
            QJsonObject event = validStatus();
            event.insert(raw.first, raw.second);
            QVERIFY2(!HostEventDetector::valid(event), qPrintable(raw.first));
            detector.consume(event);
            QCOMPARE(spy.count(), 0);
        }
    }

    // 状态事件不需要 module_id/module_instance；模块位置事件的 requirement 不能套到它身上。
    void statusDoesNotRequireModuleFields()
    {
        QJsonObject event = validStatus();
        QVERIFY(!event.contains(QStringLiteral("module_id")));
        QVERIFY(!event.contains(QStringLiteral("module_instance")));
        QVERIFY(HostEventDetector::valid(event));
    }
};

QTEST_GUILESS_MAIN(RfidEventTest)
#include "rfid_event_test.moc"
