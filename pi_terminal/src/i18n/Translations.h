#pragma once

#include <QString>

// C++ 侧的界面文案翻译。
//
// 约定与 QML 的 qml/I18n.qml 完全一致：中文原文就是 key，英文值集中放在
// Translations.cpp 的静态词表里。不用 QTranslator/.ts —— 项目没有 lrelease
// 流程，QML 侧的词表也是手写的 QHash，两边保持同一套写法才好对照。
//
// 与 QML 的差异只有一处：QML 的 t() 在精确命中之后还会做「长度降序子串替换」，
// 用来兜住拼接出来的句子；C++ 侧调用点都是完整句子或整段前缀，所以这里只做
// 精确查表 + 回落，不做替换。
//
// 降级行为与 QML 一致：中文界面（默认）原样返回中文；英文界面查不到也原样
// 返回中文，宁可露出中文也不要显示空串或 key。
namespace i18n {

// 查表。非英文界面或查不到时原样返回 zh。
QString t(const QString &zh);

// 当前界面语言是否为英文。
bool english();

// 由宿主在启动/切换语言时同步。线程安全（TerminalApplication 初始化与
// SystemTools::setUiLanguage 都会调用）。
void setEnglish(bool on);

}  // namespace i18n
