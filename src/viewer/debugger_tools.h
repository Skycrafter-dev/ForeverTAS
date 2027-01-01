#pragma once

#include <QString>
#include <QStringList>

#include <optional>
#include <vector>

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
// The program that runs LLDB and its arguments: the terminal bridge on Linux and macOS (LLDB needs a terminal
// there for its prompt and Ctrl+C); on Windows LLDB itself, on pipes (DebuggerPipeSessionArguments). Windows needs no
// bridge: the terminal setting is not used there.
QString DebuggerProgram(DebuggerTerminalPlatform platform, const DebuggerTools &tools);
QStringList DebuggerTerminalArguments(DebuggerTerminalPlatform platform, const QString &lldb,
                                      const QStringList &arguments);

// Windows: LLDB on pipes, without a terminal bridge. LLDB's own prompt and echo cannot be used there (its console
// output on a pipe is buffered and out of order), so a small Python loop inside LLDB reads each command, runs it
// synchronously and writes its output followed by "(lldb) " at once: the session sees what it sees at a terminal.
// An interrupt breaks into the debugged process (DebugBreakProcess), as LLDB's own Ctrl+C does on Windows.
QString DebuggerPipeSessionScript();
enum class EditInterrupt { NotNeeded, Delivered, AwaitNextStop };
// No touching another process when the current session has no known worker.
template<class Interrupt> EditInterrupt DeliverEditInterrupt(bool required,bool &pending,Interrupt interrupt) {
    if(!required)return EditInterrupt::NotNeeded;
    if(!pending)pending=interrupt();
    return pending?EditInterrupt::Delivered:EditInterrupt::AwaitNextStop;
}
inline QString DescribeEditInterrupt(const QString &message,EditInterrupt result){
    return result==EditInterrupt::AwaitNextStop ? message+QStringLiteral(" Could not interrupt the running worker; waiting for the next debugger stop.") : message;
}
QStringList DebuggerPipeSessionArguments();
// The debugged process's id from LLDB's "Process <id> launched" line (the last one), else `previous`.
std::optional<qint64> DebuggerLaunchedProcessId(const QString &output, std::optional<qint64> previous);
// The values shown beside the code: for each line, "name = value" of the first three variables, in their order, whose
// name is in it as a word of its own (no letter, digit or _ right before or after). "this" is left out.
struct InlineVariable {
    QString name;
    QString value;
};
QStringList InlineValuesByLine(const std::vector<InlineVariable> &variables, const QStringList &lines);
QString ProbeDebuggerTools(const DebuggerTools &tools, const QString &worker, int timeoutMs = 5000);

}
