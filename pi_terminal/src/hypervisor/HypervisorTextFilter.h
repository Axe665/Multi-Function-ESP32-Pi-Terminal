#pragma once

#include <QString>

namespace hypervisor {

// 方案 §8.2：建议文案生成后做正则 + 词典二次过滤。
// 词典保持为空（姓名/地名无法穷举），先用高置信模式拦截：
// 手机号、邮箱、身份证、URL、长设备序列号。
QString redactText(const QString &text);

}  // namespace hypervisor
