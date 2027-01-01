#include "viewer/debugger_tools.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>

#include <algorithm>

namespace forevertas::viewer {

DebuggerTerminalPlatform NativeDebuggerTerminalPlatform() {
#if defined(Q_OS_WIN)
    return DebuggerTerminalPlatform::Windows;
#elif defined(Q_OS_MACOS)
    return DebuggerTerminalPlatform::Mac;
#else
    return DebuggerTerminalPlatform::Linux;
#endif
}

QString ResolveDebuggerExecutable(const QString &overridePath, const QString &name,
        const QString &applicationDirectory, const QStringList &searchPath) {
    const auto executable = [](const QString &path) {
        const QFileInfo file(path);
        return file.isFile() && file.isExecutable() ? file.absoluteFilePath() : QString{};
    };
    if (!overridePath.trimmed().isEmpty()) return executable(overridePath.trimmed());
    for (const auto &relative : {QStringLiteral("debugger/"), QString{}, QStringLiteral("bin/")}) {
        const auto found = executable(QDir(applicationDirectory).filePath(relative + name));
        if (!found.isEmpty()) return found;
    }
    return searchPath.isEmpty() ? QString{} : QStandardPaths::findExecutable(name, searchPath);
}

DebuggerTools DiscoverDebuggerTools(const QString &lldbSetting, const QString &terminalSetting) {
    DebuggerTools tools;
    const auto platform = NativeDebuggerTerminalPlatform();
    const auto path = qEnvironmentVariable("PATH").split(QDir::listSeparator(), Qt::SkipEmptyParts);
    const auto configured = [](const char *environment, const QString &setting) {
        return qEnvironmentVariableIsSet(environment) ? qEnvironmentVariable(environment) : setting;
    };
    const auto lldb = configured("FOREVERTAS_DEBUG_LLDB", lldbSetting);
    const auto terminal = configured("FOREVERTAS_DEBUG_TERMINAL", terminalSetting);
    tools.lldb = ResolveDebuggerExecutable(lldb, platform == DebuggerTerminalPlatform::Windows
            ? QStringLiteral("lldb.exe") : QStringLiteral("lldb"), QCoreApplication::applicationDirPath(), path);
    if (platform != DebuggerTerminalPlatform::Windows)
        tools.terminal = ResolveDebuggerExecutable(terminal, QStringLiteral("script"),
                                                   QCoreApplication::applicationDirPath(), path);
    if (tools.lldb.isEmpty()) {
        tools.error = QStringLiteral("LLDB executable not found or not executable. Select a valid LLDB path in Debugger tools, or install LLVM LLDB on PATH.");
        if (!lldb.isEmpty()) tools.error += QStringLiteral(" Configured path: ") + lldb;
    } else if (platform != DebuggerTerminalPlatform::Windows && tools.terminal.isEmpty()) {
        tools.error = QStringLiteral("Terminal bridge unavailable. Select the system script executable in Debugger tools or install it on PATH.");
        if (!terminal.isEmpty()) tools.error += QStringLiteral(" Configured path: ") + terminal;
    }
    return tools;
}

QString DebuggerProgram(DebuggerTerminalPlatform platform, const DebuggerTools &tools) {
    return platform == DebuggerTerminalPlatform::Windows ? tools.lldb : tools.terminal;
}

QStringList DebuggerTerminalArguments(DebuggerTerminalPlatform platform, const QString &lldb,
        const QStringList &arguments) {
    if (platform == DebuggerTerminalPlatform::Windows) return arguments;
    if (platform == DebuggerTerminalPlatform::Mac)
        return QStringList{QStringLiteral("-q"), QStringLiteral("/dev/null"), lldb} + arguments;
    const auto quote = [](QString value) {
        value.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
        return QLatin1Char('\'') + value + QLatin1Char('\'');
    };
    QString command = quote(lldb);
    for (const auto &argument : arguments) command += QLatin1Char(' ') + quote(argument);
    return {QStringLiteral("-qefc"), command, QStringLiteral("/dev/null")};
}

namespace {

bool IsWordLetter(QChar letter) {
    const char16_t c = letter.unicode();
    return (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z') || (c >= u'0' && c <= u'9') || c == u'_';
}

bool HasOnItsOwn(QStringView line, QStringView name) {
    for (qsizetype at = line.indexOf(name); at >= 0; at = line.indexOf(name, at + 1)) {
        const qsizetype end = at + name.size();
        if ((at == 0 || !IsWordLetter(line[at - 1])) && (end == line.size() || !IsWordLetter(line[end]))) return true;
    }
    return false;
}

} // namespace

// A pause has hundreds of variables and the engine a few hundred thousand lines: each line's words are looked up once,
// and only names that are not one word ("[0]") are searched for.
QStringList InlineValuesByLine(const std::vector<InlineVariable> &variables, const QStringList &lines) {
    constexpr std::size_t kShown = 3;
    // (the first three variables of a name are all that can show)
    QHash<QStringView, std::vector<std::size_t>> words, others;
    for (std::size_t index = 0; index < variables.size(); ++index) {
        const QString &name = variables[index].name;
        if (name.isEmpty() || name == QStringLiteral("this")) continue;
        auto &same = (std::all_of(name.cbegin(), name.cend(), IsWordLetter) ? words : others)[name];
        if (same.size() < kShown) same.push_back(index);
    }
    QStringList result;
    result.reserve(lines.size());
    std::vector<std::size_t> found;
    for (const QString &text : lines) {
        const QStringView line(text);
        found.clear();
        const auto add = [&found](const std::vector<std::size_t> &same) { found.insert(found.end(), same.begin(), same.end()); };
        for (qsizetype at = 0; at < line.size() && !words.isEmpty();) {
            if (!IsWordLetter(line[at])) {
                ++at;
                continue;
            }
            const qsizetype begin = at;
            while (at < line.size() && IsWordLetter(line[at])) ++at;
            if (const auto same = words.constFind(line.sliced(begin, at - begin)); same != words.cend()) add(*same);
        }
        for (auto same = others.cbegin(); same != others.cend(); ++same)
            if (HasOnItsOwn(line, same.key())) add(*same);
        std::sort(found.begin(), found.end());
        found.erase(std::unique(found.begin(), found.end()), found.end());
        QStringList values;
        for (std::size_t shown = 0; shown < std::min(found.size(), kShown); ++shown) {
            const InlineVariable &variable = variables[found[shown]];
            values.push_back(variable.name + QStringLiteral(" = ") + variable.value);
        }
        result.push_back(values.join(QStringLiteral("   ")));
    }
    return result;
}

QString ProbeDebuggerTools(const DebuggerTools &tools, const QString &worker, int timeoutMs) {
    if (!tools.error.isEmpty()) return tools.error;
    if (!QFileInfo(worker).isFile() || !QFileInfo(worker).isExecutable())
        return QStringLiteral("Reference debug worker is missing or not executable: %1. Reinstall the matching application package.").arg(worker);
    QProcess probe;
    probe.setProcessChannelMode(QProcess::MergedChannels);
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("TERM"), QStringLiteral("dumb"));
    probe.setProcessEnvironment(environment);
    const QStringList arguments{QStringLiteral("--no-lldbinit"), QStringLiteral("--no-use-colors"),
            QStringLiteral("--batch"), QStringLiteral("--one-line"),
            QStringLiteral("script import json; print('FOREVERTAS_' + 'DEBUGGER_READY')")};
    const auto platform = NativeDebuggerTerminalPlatform();
    probe.start(DebuggerProgram(platform, tools), DebuggerTerminalArguments(platform, tools.lldb, arguments));
    if (!probe.waitForFinished(timeoutMs)) {
        const auto error = probe.errorString();
        probe.kill();
        probe.waitForFinished(1000);
        return QStringLiteral("Debugger capability probe timed out or could not start: %1. Check the LLDB path (and terminal bridge on Linux/macOS) and runtime dependencies.").arg(error);
    }
    const QString output = QString::fromLocal8Bit(probe.readAll()).trimmed();
    if (probe.exitStatus() != QProcess::NormalExit || probe.exitCode() != 0 ||
        !output.contains(QStringLiteral("FOREVERTAS_DEBUGGER_READY")))
        return QStringLiteral("Debugger capability probe failed. LLDB must start with Python support. Check runtime dependencies.\n%1").arg(output.right(2000));
    return {};
}

QString DebuggerPipeSessionScript() {
    return QStringLiteral(R"PY(import lldb, os
def _current_context(debugger):
    # Commands run inside the outer "script" command, whose context has no target: give each one
    # what is selected now, as at the LLDB prompt.
    target = debugger.GetSelectedTarget()
    process = target.GetProcess() if target.IsValid() else lldb.SBProcess()
    thread = process.GetSelectedThread() if process.IsValid() else lldb.SBThread()
    frame = thread.GetSelectedFrame() if thread.IsValid() else lldb.SBFrame()
    for item in (frame, thread, process, target):
        if item.IsValid():
            return lldb.SBExecutionContext(item)
    return lldb.SBExecutionContext()

def _forevertas_lldb_session():
    debugger = lldb.debugger
    debugger.SetAsync(False)
    interpreter = debugger.GetCommandInterpreter()
    for setting in ('settings set auto-confirm true', 'settings set target.input-path NUL'):
        interpreter.HandleCommand(setting, lldb.SBCommandReturnObject())
    def write(text):
        data = text.encode('utf-8', 'replace')
        while data:
            data = data[os.write(1, data):]
    pending = b''
    write('(lldb) ')
    while True:
        while b'\n' not in pending:
            chunk = os.read(0, 65536)
            if not chunk:
                return
            pending += chunk
        line, pending = pending.split(b'\n', 1)
        command = line.decode('utf-8', 'replace').rstrip('\r')
        if command.strip() == 'quit':
            return
        result = lldb.SBCommandReturnObject()
        interpreter.HandleCommand(command, _current_context(debugger), result, True)
        write((result.GetOutput() or '') + (result.GetError() or '') + '(lldb) ')
_forevertas_lldb_session()
)PY");
}

QStringList DebuggerPipeSessionArguments() {
    // Hex: the script reaches Python whatever quoting the command line uses. -Q: LLDB does not echo it.
    return {QStringLiteral("--no-lldbinit"), QStringLiteral("--no-use-colors"), QStringLiteral("--batch"),
            QStringLiteral("-Q"), QStringLiteral("-o"),
            QStringLiteral("script exec(bytes.fromhex('%1').decode())")
                    .arg(QString::fromLatin1(DebuggerPipeSessionScript().toUtf8().toHex()))};
}

std::optional<qint64> DebuggerLaunchedProcessId(const QString &output, std::optional<qint64> previous) {
    static const QRegularExpression launched(QStringLiteral(R"(Process (\d+) launched)"));
    for (const auto &match : launched.globalMatch(output)) previous = match.captured(1).toLongLong();
    return previous;
}

}
