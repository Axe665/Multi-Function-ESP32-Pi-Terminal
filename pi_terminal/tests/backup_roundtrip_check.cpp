// 备份/恢复演示：灌一批假数据 → 备份 → 新库恢复 → 逐项比对。
// 只用于手动验证，不注册进 ctest。
#include "security/Backup.h"
#include "security/UserDatabase.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QDebug>

using namespace security;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const QString &what)
{
    ++g_checks;
    if (!ok) ++g_failures;
    qInfo().noquote() << (ok ? "  [ok]  " : "  [FAIL]") << what;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    if (!dir.isValid()) { qCritical() << "临时目录创建失败"; return 2; }

    const QString backupPath = dir.filePath("backup.optbk");
    const QString password = QStringLiteral("demo-password-123");
    const QString user = QStringLiteral("userA");
    const QByteArray key = QByteArray(32, 'a');
    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    qInfo().noquote() << "== 1. 灌入假数据 ==";
    {
        UserDatabase db(dir.filePath("users"));
        check(db.openForSession(user, key), QStringLiteral("打开用户库 userA"));

        // 5 条历史采样，落在 5 个不同的分钟桶
        for (int i = 1; i <= 5; ++i) {
            const bool ok = db.addHistorySample(now - i * 60000LL, 20.0 + i * 0.5);
            check(ok, QStringLiteral("写入历史采样 #%1（值 %2）").arg(i).arg(20.0 + i * 0.5));
        }

        // 2 条模块记录
        const QJsonObject payload1{{QStringLiteral("kg"), 2.3}};
        const QJsonObject payload2{{QStringLiteral("kg"), 2.7}};
        check(db.appendModuleRecord(81, QStringLiteral("sim-module-a"), QStringLiteral("weight"),
                                    QStringLiteral("weight"), 1, 365, now - 180000, now - 170000,
                                    QStringLiteral("device.auto"), payload1, true),
              QStringLiteral("写入模块记录 #1（2.3 kg）"));
        check(db.appendModuleRecord(81, QStringLiteral("sim-module-a"), QStringLiteral("weight"),
                                    QStringLiteral("weight"), 1, 365, now - 120000, now - 110000,
                                    QStringLiteral("device.auto"), payload2, true),
              QStringLiteral("写入模块记录 #2（2.7 kg）"));

        // 2 条建议历史（v4 起纳入备份）
        UserDatabase::AdviceRow advice1;
        advice1.moduleId = 81; advice1.instance = QStringLiteral("sim-module-a");
        advice1.text = QStringLiteral("房间有点潮，建议通风"); advice1.risk = QStringLiteral("low");
        advice1.confidence = 0.72; advice1.createdAt = now - 300000;
        advice1.source = QStringLiteral("rule"); advice1.ruleId = QStringLiteral("humidity.high");
        advice1.metric = QStringLiteral("humidity");
        check(db.appendAdvice(advice1), QStringLiteral("写入建议 #1（湿度偏高）"));

        UserDatabase::AdviceRow advice2;
        advice2.moduleId = 81; advice2.instance = QStringLiteral("sim-module-a");
        advice2.text = QStringLiteral("该给花浇水了"); advice2.risk = QStringLiteral("medium");
        advice2.confidence = 0.81; advice2.createdAt = now - 120000;
        advice2.source = QStringLiteral("model"); advice2.ruleId = QStringLiteral("soil.dry");
        advice2.metric = QStringLiteral("soil");
        check(db.appendAdvice(advice2), QStringLiteral("写入建议 #2（土壤偏干）"));

        // 1 条绑定设备（v4 起纳入备份）
        UserDatabase::BoundDevice device;
        device.deviceUid = QStringLiteral("0123456789abcdef0123456789abcdef");
        device.moduleId = 81; device.moduleInstance = QStringLiteral("sim-module-a");
        device.label = QStringLiteral("客厅花盆"); device.autoConnect = true;
        device.boundAtMs = now - 600000; device.lastSeenMs = now - 60000;
        check(db.upsertBoundDevice(device), QStringLiteral("写入绑定设备（客厅花盆）"));

        qInfo().noquote() << "  灌入后：历史桶" << db.historyBucketCount()
                          << "个，模块记录" << db.allModuleRecords().size()
                          << "条，建议" << db.allAdvice().size()
                          << "条，绑定设备" << db.boundDevices().size() << "条";

        QMap<QString, QString> files;
        files.insert(QStringLiteral("note.txt"), QStringLiteral("便签内容：今天浇水了"));
        files.insert(QStringLiteral("paint.json"), QStringLiteral("[[{\"x\":1,\"y\":2}]]"));
        check(Backup::create(db, backupPath, password, files) == Backup::Result::Ok,
              QStringLiteral("生成备份文件（含便签与画图草稿）"));
        db.close();
    }

    qInfo().noquote() << "== 2. 检查备份文件本身 ==";
    {
        QFile file(backupPath);
        check(file.open(QIODevice::ReadOnly), QStringLiteral("备份文件可读"));
        const QByteArray raw = file.readAll();
        check(raw.startsWith(QByteArray(Backup::kFileMagic, Backup::kMagicLen)),
              QStringLiteral("文件头魔数是 OPTBK001"));
        check(!raw.contains("20.5") && !raw.contains("2.3"),
              QStringLiteral("备份里不含明文数值"));
        check(!raw.contains("SQLite format"), QStringLiteral("备份里不含明文 SQLite 头"));
        qInfo().noquote() << "  文件大小：" << raw.size() << "字节";
    }

    qInfo().noquote() << "== 3. 恢复进一个新库并比对 ==";
    {
        UserDatabase db(dir.filePath("restore"));
        check(db.openForSession(user, key), QStringLiteral("打开新的空用户库"));
        check(db.historyBucketCount() == 0, QStringLiteral("恢复前历史桶为空"));

        QMap<QString, QString> restoredFiles;
        const Backup::Result rc = Backup::restore(&db, backupPath, password, user, &restoredFiles);
        check(rc == Backup::Result::Ok,
              QStringLiteral("恢复返回 Ok（实际：%1）").arg(Backup::describe(rc)));

        check(db.historyBucketCount() == 5,
              QStringLiteral("历史桶数量恢复为 5（实际：%1）").arg(db.historyBucketCount()));

        const auto buckets = db.allHistoryBuckets();
        bool valuesOk = buckets.size() == 5;
        for (const auto &bucket : buckets) {
            const double avg = bucket.count > 0 ? bucket.sum / bucket.count : 0.0;
            if (avg < 20.0 || avg > 24.0) valuesOk = false;
        }
        check(valuesOk, QStringLiteral("历史数值落在灌入区间 20.0~24.5"));

        const auto records = db.allModuleRecords();
        check(records.size() == 2,
              QStringLiteral("模块记录恢复为 2 条（实际：%1）").arg(records.size()));
        bool payloadOk = records.size() == 2;
        double sum = 0;
        for (const auto &record : records) sum += record.payload.value(QStringLiteral("kg")).toDouble();
        if (qAbs(sum - 5.0) > 1e-9) payloadOk = false;
        check(payloadOk, QStringLiteral("两条记录的 kg 合计 5.0（实际：%1）").arg(sum));

        const auto advice = db.allAdvice();
        check(advice.size() == 2,
              QStringLiteral("建议历史恢复为 2 条（实际：%1）").arg(advice.size()));
        check(advice.size() == 2 && advice.at(0).text == QStringLiteral("房间有点潮，建议通风")
                  && advice.at(1).text == QStringLiteral("该给花浇水了"),
              QStringLiteral("建议文本与顺序一致"));

        const auto devices = db.boundDevices();
        check(devices.size() == 1,
              QStringLiteral("绑定设备恢复为 1 条（实际：%1）").arg(devices.size()));
        check(devices.size() == 1
                  && devices.at(0).deviceUid == QStringLiteral("0123456789abcdef0123456789abcdef")
                  && devices.at(0).label == QStringLiteral("客厅花盆"),
              QStringLiteral("绑定设备指纹与显示名一致"));

        check(restoredFiles.value(QStringLiteral("note.txt")) == QStringLiteral("便签内容：今天浇水了"),
              QStringLiteral("便签文件恢复一致"));
        check(restoredFiles.contains(QStringLiteral("paint.json")),
              QStringLiteral("画图草稿文件恢复存在"));
        db.close();
    }

    qInfo().noquote() << "== 4. 负例：错误密码 ==";
    {
        UserDatabase db(dir.filePath("wrong-password"));
        check(db.openForSession(user, key), QStringLiteral("打开用户库"));
        const Backup::Result rc = Backup::restore(
            &db, backupPath, QStringLiteral("wrong-password"), user);
        check(rc == Backup::Result::BadPassword,
              QStringLiteral("错误密码被拒（实际：%1）").arg(Backup::describe(rc)));
        check(db.historyBucketCount() == 0, QStringLiteral("错误密码不写入任何数据"));
        db.close();
    }

    qInfo().noquote() << "== 5. 负例：把 A 的备份恢复给 B ==";
    {
        UserDatabase db(dir.filePath("other-user"));
        check(db.openForSession(QStringLiteral("userB"), QByteArray(32, 'b')),
              QStringLiteral("打开用户库 userB"));
        const Backup::Result rc = Backup::restore(
            &db, backupPath, password, QStringLiteral("userB"));
        check(rc == Backup::Result::WrongUser,
              QStringLiteral("跨用户恢复被拒（实际：%1）").arg(Backup::describe(rc)));
        check(db.historyBucketCount() == 0, QStringLiteral("跨用户恢复不写入任何数据"));
        db.close();
    }

    qInfo().noquote() << "== 结果 ==";
    qInfo().noquote() << QStringLiteral("共 %1 项检查，失败 %2 项").arg(g_checks).arg(g_failures);
    if (g_failures == 0) qInfo().noquote() << "PASS：备份与恢复往返一致";
    else qInfo().noquote() << "FAIL：备份/恢复存在问题";
    return g_failures == 0 ? 0 : 1;
}
