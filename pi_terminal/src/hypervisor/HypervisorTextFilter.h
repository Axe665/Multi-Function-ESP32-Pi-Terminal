#pragma once

#include <QString>

namespace hypervisor {

// 方案 §8.2：建议文案生成后做正则 + 词典二次过滤。
// 正则拦截手机号、邮箱、身份证、URL、长设备序列号；
// 词典文件（ORPI_REDACT_DICT 或 /opt/orange-pi-terminal/share/orange-pi-terminal/redact-dict.txt，
// 一行一词）补充姓名/地名等无法穷举的内容。
QString redactText(const QString &text);

// 词典是否真的可用（文件存在、可读、至少有一条有效词条）。
// 缺词典时 redactText 只做正则过滤 —— 那是降级状态，必须能被调用方/health
// 看到，而不是"过滤静默失效"。首次调用会读盘并缓存（按 mtime 失效）。
bool dictionaryLoaded();

}  // namespace hypervisor
