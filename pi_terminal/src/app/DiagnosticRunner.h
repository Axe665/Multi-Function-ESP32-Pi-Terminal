#pragma once

class QCommandLineParser;
class QObject;
class QQuickWindow;
class SystemTools;
class TestRunner;

namespace DiagnosticRunner {
void schedule(const QCommandLineParser &options, QObject *root, QQuickWindow *window,
              SystemTools &systemTools, TestRunner *testRunner = nullptr);
}
