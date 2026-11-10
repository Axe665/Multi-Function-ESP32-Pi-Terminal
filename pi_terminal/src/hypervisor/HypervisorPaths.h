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

}  // namespace hypervisor
