// 开发者选项 Test mode 的发现契约：Phase 1 新增的 ctest 必须出现，
// 且 net_policy_* / network_policy_* 归到 Network 组，不能只在命令行可见。
#include "core/TestRunner.h"

#include <QDir>
#include <QFileInfo>
#include <QVariantMap>
#include <QtTest>

class TestRunnerDiscoveryTest : public QObject {
    Q_OBJECT
private slots:
    void phase1TestsAreDiscovered()
    {
        qputenv("ORANGE_PI_TEST_ROOT", QByteArray(TEST_SOURCE_ROOT));
        qputenv("ORANGE_PI_TEST_BUILD", QByteArray(TEST_BUILD_DIR));
        TestRunner runner;
        const QVariantList entries = runner.discover();
        QVERIFY2(!entries.isEmpty(), "ctest discovery returned no entries");

        auto find = [&entries](const QString &id) -> QVariantMap {
            for (const QVariant &value : entries) {
                const QVariantMap entry = value.toMap();
                if (entry.value(QStringLiteral("id")).toString() == id) return entry;
            }
            return {};
        };
        for (const char *id : {"ctest:net_policy_contract",
                               "ctest:net_policy_helper_contract",
                               "ctest:network_policy_controller",
                               "ctest:network_policy_qml_page",
                               "ctest:pbr_command_aead"}) {
            const QVariantMap entry = find(QString::fromLatin1(id));
            QVERIFY2(!entry.isEmpty(), id);
            QVERIFY2(entry.value(QStringLiteral("available")).toBool(), id);
        }
        QCOMPARE(find(QStringLiteral("ctest:net_policy_contract"))
                     .value(QStringLiteral("group")).toString(),
                 QStringLiteral("Network"));
        QCOMPARE(find(QStringLiteral("ctest:network_policy_qml_page"))
                     .value(QStringLiteral("group")).toString(),
                 QStringLiteral("Network"));
    }

    // 测试脚本按目录自动同步：ctsest 里新增的用例、tests/ 下新增的脚本都要自己出现，
    // 不需要回来改 TestRunner 的硬编码清单。
    void scriptsAndTestsSyncAutomatically()
    {
        qputenv("ORANGE_PI_TEST_ROOT", QByteArray(TEST_SOURCE_ROOT));
        qputenv("ORANGE_PI_TEST_BUILD", QByteArray(TEST_BUILD_DIR));
        TestRunner runner;
        const QVariantList entries = runner.discover();
        QVERIFY2(!entries.isEmpty(), "discovery returned no entries");

        auto find = [&entries](const QString &id) -> QVariantMap {
            for (const QVariant &value : entries) {
                const QVariantMap entry = value.toMap();
                if (entry.value(QStringLiteral("id")).toString() == id) return entry;
            }
            return {};
        };

        // 新增的 ctest 用例（本轮补的双网切换）自动出现在列表里。
        const QVariantMap failover = find(QStringLiteral("ctest:wifi_failover"));
        QVERIFY2(!failover.isEmpty(), "ctest:wifi_failover");
        QVERIFY(failover.value(QStringLiteral("available")).toBool());

        // tests/ 下的脚本：新加的、老的都在，不再依赖硬编码清单。
        for (const char *id : {"py:wifi_failover_test.py", "py:contracts_test.py",
                               "py:schema_tool_test.py", "py:character_worker_test.py",
                               "py:pack_sprites_test.py", "py:shared_runtime_install.py",
                               // 两处 tools/tests 都要扫到：模块安装助手 + devkit 同步。
                               "py:test_module_install_helper.py",
                               "py:test_sync_module_devkit.py"}) {
            const QVariantMap entry = find(QString::fromLatin1(id));
            QVERIFY2(!entry.isEmpty(), id);
            QVERIFY2(entry.value(QStringLiteral("available")).toBool(), id);
            QCOMPARE(entry.value(QStringLiteral("group")).toString(), QStringLiteral("Python"));
        }

        // 需要参数才能单独跑的驱动脚本：必须带上与 ctest 一致的默认参数，
        // 否则在面板里点开会直接拿到 argparse 的 usage。
        const QVariantMap audit = find(QStringLiteral("py:run_ui_audit.py"));
        QVERIFY2(!audit.isEmpty(), "py:run_ui_audit.py");
        QCOMPARE(audit.value(QStringLiteral("args")).toStringList().size(), 2);
        const QVariantMap integration = find(QStringLiteral("py:run_integration.py"));
        QVERIFY2(!integration.isEmpty(), "py:run_integration.py");
        QCOMPARE(integration.value(QStringLiteral("args")).toStringList().size(), 1);

        // node 脚本同样按目录扫描。
        for (const char *id : {"node:music_queue_test.cjs", "node:time_math_test.cjs",
                               "node:weather_math_test.cjs"}) {
            const QVariantMap entry = find(QString::fromLatin1(id));
            QVERIFY2(!entry.isEmpty(), id);
            QVERIFY2(entry.value(QStringLiteral("available")).toBool(), id);
            QCOMPARE(entry.value(QStringLiteral("group")).toString(), QStringLiteral("Node"));
        }
    }

    // 没设环境变量时也要能定位：靠构建期烘焙的源码根/构建目录（部署版同理）。
    void discoveryWorksWithoutEnvironment()
    {
        qunsetenv("ORANGE_PI_TEST_ROOT");
        qunsetenv("ORANGE_PI_TEST_BUILD");
        TestRunner runner;
        const QVariantList entries = runner.discover();
        QVERIFY2(!entries.isEmpty(), qPrintable(runner.discoveryError()));
        bool hasCtest = false;
        for (const QVariant &value : entries)
            if (value.toMap().value(QStringLiteral("id")).toString().startsWith(
                    QStringLiteral("ctest:")))
                hasCtest = true;
        QVERIFY2(hasCtest, "compiled-in build dir did not yield ctest entries");
    }
};

QTEST_GUILESS_MAIN(TestRunnerDiscoveryTest)
#include "test_runner_discovery_test.moc"
