#pragma once

#include <QString>

namespace hypervisor {

// 方案 §8.2：建议文案生成后做正则 + 词典二次过滤。
// 正则拦截手机号、邮箱、身份证、URL、长设备序列号；
// 词典文件（ORPI_REDACT_DICT 或 /usr/share/orange-pi-terminal/redact-dict.txt，
// 一行一词，缺省空）补充姓名/地名等无法穷举的内容。
QString redactText(const QString &text);

}  // namespace hypervisor
