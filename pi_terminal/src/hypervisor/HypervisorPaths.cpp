#include "hypervisor/HypervisorPaths.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QtGlobal>
#include <unistd.h>

namespace hypervisor {

QString socketPathForUid(quint32 uid)
{
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
    const QString fallback = QStringLiteral("/tmp/mt-hypervisor-%1.sock").arg(uid);
    QString candidate;
    if (!runtime.isEmpty() && QFileInfo(runtime).isDir())
        candidate = runtime + QStringLiteral("/mt-hypervisor/hypervisor.sock");
    else
        candidate = fallback;
    // sockaddr_un 的 sun_path 通常只有 108 字节；路径过长时用固定短路径。
    if (candidate.toUtf8().size() >= 100) candidate = fallback;
    return candidate;
}

QString legacySocketPathForUid(quint32 uid)
{
    // 迁移期兼容：老单元监听 $XDG_RUNTIME_DIR/orpi-hypervisor.sock。
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
    const QString fallback = QStringLiteral("/tmp/orpi-hypervisor-%1.sock").arg(uid);
    QString candidate;
    if (!runtime.isEmpty() && QFileInfo(runtime).isDir())
        candidate = runtime + QStringLiteral("/orpi-hypervisor.sock");
    else
        candidate = fallback;
    if (candidate.toUtf8().size() >= 100) candidate = fallback;
    return candidate;
}

QString defaultSocketPath()
{
    return socketPathForUid(static_cast<quint32>(::getuid()));
}

QString userKeyForId(const QString &userId)
{
    // 注意：**不是**方案 §4.2 的假名。无盐 SHA-256(userId) 可被任何拿到
    // users.json 的人直接反算，且各设备结果相同。
    // 仅保留给「device-salt 缺失时的诊断/迁移工具」使用；正常会话绑定路径
    // 已改为 fail-closed（见 HypervisorEngine::handleHello），不再回退到这里。
    return QString::fromLatin1(
        QCryptographicHash::hash(userId.toUtf8(), QCryptographicHash::Sha256).toHex());
}

bool isSystemScopedSocket(const QString &path)
{
    if (path.isEmpty()) return true;
    if (path.startsWith(QStringLiteral("/run/user/"))) return false;
    // /tmp 等临时目录下的 socket 只有当前用户能建/连，按用户级处理。
    if (!path.startsWith(QStringLiteral("/run/"))) return false;
    return true;
}

QString defaultRulesPath()
{
#ifdef HYPERVISOR_DEFAULT_RULES
    return QString::fromUtf8(HYPERVISOR_DEFAULT_RULES);
#else
    return {};
#endif
}

}  // namespace hypervisor
