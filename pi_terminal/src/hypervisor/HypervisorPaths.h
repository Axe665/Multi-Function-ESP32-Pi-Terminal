#pragma once

#include <QString>

namespace hypervisor {

// 默认 UDS 路径：优先 XDG_RUNTIME_DIR，过长或无目录时退到 /tmp。
QString defaultSocketPath();
QString socketPathForUid(quint32 uid);
QString userKeyForId(const QString &userId);
QString defaultRulesPath();

}  // namespace hypervisor
