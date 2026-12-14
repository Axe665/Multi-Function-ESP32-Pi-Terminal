// mtcli demo —— 无 GUI server 下的假模块数据源。
//
// 不接 PTY 假桥、不跑 mock_module：直接按 manifest 的 data_schema 往当前用户
// 加密库写记录，并转发给 mt-hypervisor。节奏对齐真机（30 s/record），可用
// --pace fast 降到 1 s/record。5 个用户每 30 s 轮换，让 k=5 的 5 分钟窗口成立。

#include "demo.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QDirIterator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QTextStream>
#include <QTimer>
#include <QEventLoop>
#include <QVariantMap>

#include "core/DataSchema.h"
#include "core/HypervisorClient.h"
#include "core/ModuleDataApi.h"
#include "core/PrivacySettings.h"
#include "security/AuthService.h"
#include "security/SessionManager.h"
#include "security/UserService.h"

namespace mtcli {
namespace {

QTextStream err(stderr);

struct DemoModule {
    int moduleId = 0;
    QString instance;
    DataSchema schema;
    ModuleDataApi *api = nullptr;
};

QString runtimeDir()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    return dir.isEmpty() ? QStringLiteral("/tmp") : dir;
}

QString statePath()
{
    return runtimeDir() + QStringLiteral("/mtcli-demo/state.json");
}

bool realModulePresent()
{
    const QString dev = qEnvironmentVariable("ORANGE_PI_CONTROL_DEVICE");
    if (!dev.isEmpty() && QFileInfo::exists(dev))
        return true;
    return QFileInfo::exists(QStringLiteral("/dev/ttyACM0"))
        || QFileInfo::exists(QStringLiteral("/dev/ttyACM1"));
}

QList<QString> manifestRoots()
{
    QList<QString> roots;
    const QByteArray env = qgetenv("MTCLI_MODULES_DIR");
    if (!env.isEmpty())
        roots.append(QString::fromUtf8(env));
#ifdef MTCLI_MODULES_DIR
    roots.append(QString::fromUtf8(MTCLI_MODULES_DIR));
#endif
    roots.append(QStringLiteral("/usr/lib/orange-pi-terminal/modules"));
    roots.append(QDir::currentPath() + QStringLiteral("/modules"));
    return roots;
}

// 目标模块：花盆 80、血压 83、围界 81、相机 131、计数器 130。
const int kTargetModules[] = {80, 83, 81, 131, 130};

QList<DemoModule> loadModules(QString *error)
{
    QList<DemoModule> modules;
    for (const QString &root : manifestRoots()) {
        QDir dir(root);
        if (!dir.exists())
            continue;
        QDirIterator it(root, {QStringLiteral("manifest.json")}, QDir::Files,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString path = it.next();
            QFile f(path);
            if (!f.open(QIODevice::ReadOnly))
                continue;
            const QJsonObject manifest = QJsonDocument::fromJson(f.readAll()).object();
            int moduleId = manifest.value(QStringLiteral("module_id")).toInt();
            if (moduleId == 0)
                moduleId = manifest.value(QStringLiteral("id")).toInt();
            bool wanted = false;
            for (int id : kTargetModules)
                if (id == moduleId)
                    wanted = true;
            if (!wanted)
                continue;
            bool dup = false;
            for (const DemoModule &m : modules)
                if (m.moduleId == moduleId)
                    dup = true;
            if (dup)
                continue;
            QString schemaError;
            DataSchema schema = DataSchema::parseManifest(manifest, &schemaError);
            if (schema.status() != DataSchema::Status::Ok) {
                if (error)
                    *error = QStringLiteral("module %1: %2").arg(moduleId).arg(schemaError);
                continue;
            }
            DemoModule m;
            m.moduleId = moduleId;
            m.instance = manifest.value(QStringLiteral("name")).toString();
            if (m.instance.isEmpty())
                m.instance = QStringLiteral("demo-%1").arg(moduleId);
            m.schema = schema;
            modules.append(m);
        }
    }
    return modules;
}

// 按字段名/类型造一个稳定的假值。时间戳由 append() 的元数据补。
QVariant fakeValue(const DataSchema::Field &field, int seq)
{
    const QString name = field.name.toLower();
    if (field.type == QStringLiteral("bool"))
        return (seq % 2) == 0;
    if (name.startsWith(QStringLiteral("temperature")))
        return 24.0 + 0.8 * (seq % 10);
    if (name.startsWith(QStringLiteral("humidity")))
        return 60.0 - 1.5 * (seq % 8);
    if (name.startsWith(QStringLiteral("pressure")))
        return 1013.0 + 0.2 * (seq % 8);
    if (name.startsWith(QStringLiteral("light")) || name.startsWith(QStringLiteral("lux")))
        return 300.0 + 10.0 * (seq % 12);
    if (name.startsWith(QStringLiteral("systolic")))
        return 128 + 2 * (seq % 10);
    if (name.startsWith(QStringLiteral("diastolic")))
        return 82 + (seq % 6);
    if (name.startsWith(QStringLiteral("pulse")))
        return 72 + (seq % 8);
    if (name.startsWith(QStringLiteral("battery")))
        return 88;
    if (name.startsWith(QStringLiteral("changes")) || name.startsWith(QStringLiteral("count")))
        return 1 + (seq % 5);
    if (name.contains(QStringLiteral("blocked")) || name.contains(QStringLiteral("armed"))
        || name.contains(QStringLiteral("online")) || name.contains(QStringLiteral("enabled")))
        return (seq % 3) == 0;
    if (field.type == QStringLiteral("enum") && !field.enumValues.isEmpty())
        return field.enumValues.first().toString();
    if (field.type == QStringLiteral("int"))
        return 1 + (seq % 20);
    if (field.type == QStringLiteral("double"))
        return 1.0 + (seq % 10) * 0.5;
    return QStringLiteral("demo");
}

void writeState(const QJsonObject &state)
{
    QDir().mkpath(QFileInfo(statePath()).absolutePath());
    QFile f(statePath());
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(QJsonDocument(state).toJson(QJsonDocument::Compact));
}

}  // namespace

int demoStatus()
{
    QFile f(statePath());
    if (!f.open(QIODevice::ReadOnly)) {
        err << QStringLiteral("demo 未运行（没有 ") << statePath() << QStringLiteral("）\n");
        return 6;
    }
    QTextStream out(stdout);
    out << QString::fromUtf8(f.readAll()) << '\n';
    return 0;
}

int demoServe(const DemoOptions &options)
{
    if (realModulePresent() && !options.force) {
        err << QStringLiteral("检测到真实模块/桥板，demo 退让（--force 可强制）\n");
        return 0;
    }
    const bool fast = options.pace == QStringLiteral("fast");
    const int tickMs = fast ? 1000 : 30000;

    const QString root = qEnvironmentVariable("MTCLI_DEMO_ROOT");
    const QString dataRoot = root.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
        : root;
    QDir().mkpath(dataRoot);
    qputenv("ORANGE_PI_USER_DB_ROOT", (dataRoot + QStringLiteral("/users")).toUtf8());

    security::UserService users(dataRoot + QStringLiteral("/users.json"));
    security::AuthService auth(users);
    security::SessionManager session(&users, &auth);

    QString adminId;
    for (const security::UserService::PublicUser &user : users.listUsers())
        if (user.admin && !user.disabled)
            adminId = user.userId;
    if (adminId.isEmpty())
        adminId = users.createInitialAdmin(QStringLiteral("Demo Admin"), options.pin);
    if (adminId.isEmpty()) {
        err << QStringLiteral("无法创建演示管理员（PIN 需至少 6 位）\n");
        return 2;
    }
    QList<security::UserService::PublicUser> roster = users.listUsers();
    while (roster.size() < options.users) {
        const QString created = users.createUser(
            adminId, QStringLiteral("demo-%1").arg(roster.size() + 1, 2, 10, QLatin1Char('0')),
            options.pin);
        if (created.isEmpty())
            break;
        roster = users.listUsers();
    }
    if (roster.isEmpty()) {
        err << QStringLiteral("没有可用用户\n");
        return 2;
    }

    QString loadError;
    QList<DemoModule> modules = loadModules(&loadError);
    if (modules.isEmpty()) {
        err << QStringLiteral("找不到模块 manifest：") << loadError << '\n';
        return 6;
    }

    PrivacySettings privacy;
    privacy.setGroupAnalyticsEnabledForSession(true);
    HypervisorClient hypervisor;
    hypervisor.setPrivacySettings(&privacy);
    hypervisor.setSessionManager(&session);
    hypervisor.start();

    for (DemoModule &m : modules) {
        m.api = new ModuleDataApi(m.moduleId, m.instance, QCoreApplication::instance());
        m.api->setDataSchema(m.schema);
        m.api->setRecordSink([&hypervisor](const QVariantMap &row) {
            hypervisor.forwardRecord(row);
        });
    }

    int userIndex = 0;
    int seq = 0;
    QJsonObject state;
    auto tick = [&] {
        if (session.loggedIn())
            session.logout();
        const security::UserService::PublicUser &user = roster.at(userIndex % roster.size());
        const QString loginError = session.login(user.userId, options.pin);
        ++userIndex;
        if (!loginError.isEmpty()) {
            err << QStringLiteral("登录失败 ") << user.userId << loginError << '\n';
            return;
        }
        hypervisor.setDatabase(session.database());

        int ok = 0, fail = 0;
        for (DemoModule &m : modules) {
            m.api->setDatabase(session.database());
            m.api->setSessionManager(&session);
            for (const QString &recordName : m.schema.recordNames()) {
                const std::optional<DataSchema::Record> record = m.schema.record(recordName);
                if (!record)
                    continue;
                QVariantMap fields;
                for (auto it = record->fields.begin(); it != record->fields.end(); ++it)
                    fields.insert(it.key(), fakeValue(it.value(), seq));
                fields.insert(QStringLiteral("recorded_at"),
                              static_cast<qint64>(QDateTime::currentMSecsSinceEpoch()));
                ++seq;
                const QVariantMap result = m.api->append(recordName, fields);
                if (result.value(QStringLiteral("ok")).toBool())
                    ++ok;
                else
                    ++fail;
            }
        }
        state = QJsonObject{
            {QStringLiteral("pace"), options.pace},
            {QStringLiteral("user"), user.userId},
            {QStringLiteral("users"), roster.size()},
            {QStringLiteral("modules"), modules.size()},
            {QStringLiteral("written"), ok},
            {QStringLiteral("failed"), fail},
            {QStringLiteral("seq"), seq},
            {QStringLiteral("last_write_ms"),
             static_cast<double>(QDateTime::currentMSecsSinceEpoch())},
        };
        writeState(state);
        QTextStream(stdout) << QStringLiteral("demo: user=%1 ok=%2 fail=%3 modules=%4\n")
                                   .arg(user.userId).arg(ok).arg(fail).arg(modules.size());
    };

    if (!fast)
        tick();  // real 节奏：立即写第一轮，之后每 30 s 一次
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, QCoreApplication::instance(), tick);
    timer.start(tickMs);
    if (fast)
        tick();

    QEventLoop loop;
    QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit,
                     &loop, &QEventLoop::quit);
    loop.exec();
    return 0;
}

}  // namespace mtcli
