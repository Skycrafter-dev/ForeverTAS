#pragma once

#include <QString>
#include <QStringList>

namespace forevertas::viewer {

enum class DebuggerTerminalPlatform { Linux, Mac, Windows };
DebuggerTerminalPlatform NativeDebuggerTerminalPlatform();
struct DebuggerTools {
    QString lldb;
    QString terminal;
    QString error;
};

QString ResolveDebuggerExecutable(const QString &overridePath, const QString &name,
                                  const QString &applicationDirectory, const QStringList &searchPath);
// Where LLDB and the terminal bridge are (the paths set in Debugger tools first; the environment's
// FOREVERTAS_DEBUG_LLDB/TERMINAL before those). It looks on the disk: not on the window's thread.
DebuggerTools DiscoverDebuggerTools(const QString &lldbSetting, const QString &terminalSetting);
QStringList DebuggerTerminalArguments(DebuggerTerminalPlatform platform, const QString &lldb,
                                      const QStringList &arguments);
QString ProbeDebuggerTools(const DebuggerTools &tools, const QString &worker, int timeoutMs = 5000);

}
