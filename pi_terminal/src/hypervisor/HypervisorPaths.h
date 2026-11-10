#pragma once

#include <QString>

namespace hypervisor {

// 默认 UDS 路径：优先 XDG_RUNTIME_DIR，过长或无目录时退到 /tmp。
// 方案 §4.1 的 mt-hypervisor 路径；旧 orpi-hypervisor 路径保留迁移期回退。
QString defaultSocketPath();
QString socketPathForUid(quint32 uid);
QString legacySocketPathForUid(quint32 uid);
QString userKeyForId(const QString &userId);
QString defaultRulesPath();

// 方案 §4.1：系统级 daemon 用共享 device-key，用户级 daemon 用自己的 state-dir。
// /run/user/<uid>/... 与 /tmp 下的路径属于用户级；空路径按系统级默认处理。
bool isSystemScopedSocket(const QString &path);

}  // namespace hypervisor
