#include "core/ModuleManager.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QtTest>

namespace {

QJsonObject baseManifest()
{
    return QJsonObject{
        {"id", "contract.test"},
        {"name", "contract test"},
        {"version", "0.1.0"},
        {"module_id", 80},
        {"package_id", "contract.test-0.1.0"},
        {"package_version", "0.1.0"},
        {"host_arch", QJsonArray{QSysInfo::currentCpuArchitecture()}},
        {"library", "libmissing.so"},
        {"qml_page", "qml/Page.qml"},
        {"abi_version", 1},
        {"platform_api", 2},
        {"network_api", "none"},
        {"file_api", "none"},
        {"min_host_api", 3},
        // 附录 A 的完整 manifest 要求这四个字段（§3.2 协议与载荷上限）。
        {"control_protocol", "pogo-control-v1"},
        {"data_protocol", "module-defined-v1"},
        {"max_payload", 65532},
        {"capabilities", QJsonArray{"sample.read"}},
        {"qt_major", 6},
        {"unload_contract", "synchronous-stop-v1"},
        {"data_schema", QJsonObject{{"version", 1},
            {"records", QJsonObject{{"event.test", QJsonObject{
                {"kind", "event"},
                {"fields", QJsonObject{{"x", QJsonObject{{"type", "int"}}}}}}}}}}},
    };
}

QString makePackage(QTemporaryDir &dir, const QJsonObject &manifest)
{
    QDir().mkpath(dir.filePath("qml"));
    QFile page(dir.filePath("qml/Page.qml"));
    if (page.open(QIODevice::WriteOnly)) page.write("import QtQuick\nItem{}\n");
    page.close();
    QFile library(dir.filePath("libmissing.so"));
    if (library.open(QIODevice::WriteOnly)) library.write("not a real library");
    library.close();
    QFile file(dir.filePath("manifest.json"));
    if (file.open(QIODevice::WriteOnly))
        file.write(QJsonDocument(manifest).toJson(QJsonDocument::Compact));
    file.close();
    return dir.path();
}

}  // namespace

class ModuleManifestTest final : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // 本测试只验证 manifest/schema 校验，不验证 worker 沙箱。
        // 走同进程 QLibrary 路径，避免依赖本机是否装了
        // orange-pi-worker@.service：没有单元时 ModuleWorkerClient 会去探测
        // systemctl，既慢又会在“加载失败”之外多报一个错误，导致断言不稳定。
        qputenv("ORANGE_PI_MODULE_INPROCESS", "1");
    }

    void cleanupTestCase() { qunsetenv("ORANGE_PI_MODULE_INPROCESS"); }

    void missingDataSchemaIsRejected()
    {
        QTemporaryDir dir;
        QJsonObject manifest = baseManifest();
        manifest.remove(QStringLiteral("data_schema"));
        ModuleManager manager;
        QSignalSpy errors(&manager, &ModuleManager::error);
        QVERIFY(!manager.load(QStringLiteral("s1"), 80, makePackage(dir, manifest), {}));
        QCOMPARE(errors.count(), 1);
        QVERIFY(errors.first().at(1).toString().contains(QStringLiteral("MANIFEST_SCHEMA_MISSING")));
    }

    void platformApiOneIsRejected()
    {
        QTemporaryDir dir;
        QJsonObject manifest = baseManifest();
        manifest.insert(QStringLiteral("platform_api"), 1);
        ModuleManager manager;
        QSignalSpy errors(&manager, &ModuleManager::error);
        QVERIFY(!manager.load(QStringLiteral("s2"), 80, makePackage(dir, manifest), {}));
        QCOMPARE(errors.count(), 1);
        QVERIFY(errors.first().at(1).toString().contains(QStringLiteral("platform")));
    }

    void malformedDataSchemaIsRejected()
    {
        QTemporaryDir dir;
        QJsonObject manifest = baseManifest();
        manifest.insert(QStringLiteral("data_schema"),
                        QJsonObject{{"version", 2}, {"records", QJsonObject{}}});
        ModuleManager manager;
        QSignalSpy errors(&manager, &ModuleManager::error);
        QVERIFY(!manager.load(QStringLiteral("s3"), 80, makePackage(dir, manifest), {}));
        QCOMPARE(errors.count(), 1);
        const QString message = errors.first().at(1).toString();
        QVERIFY2(message.contains(QStringLiteral("data_schema invalid")), qPrintable(message));
    }

    void validManifestReachesLibraryLoad()
    {
        QTemporaryDir dir;
        ModuleManager manager;
        QSignalSpy errors(&manager, &ModuleManager::error);
        QVERIFY(!manager.load(QStringLiteral("s4"), 80, makePackage(dir, baseManifest()), {}));
        QCOMPARE(errors.count(), 1);
        const QString message = errors.first().at(1).toString();
        QVERIFY2(!message.contains(QStringLiteral("MANIFEST_SCHEMA_MISSING")), qPrintable(message));
        QVERIFY2(!message.contains(QStringLiteral("platform")), qPrintable(message));
        QVERIFY2(!message.contains(QStringLiteral("data_schema")), qPrintable(message));
    }
};

QTEST_GUILESS_MAIN(ModuleManifestTest)
#include "module_manifest_test.moc"
