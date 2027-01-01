#include "viewer/debugger_tools.h"
#include "viewer/debugger_stream_decoder.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QThread>

#include <iostream>


bool CheckPipeText() {
    using forevertas::viewer::DebuggerStreamDecoder;
    const auto text = QStringLiteral("C:/Ren\u00e9/\u6771\u4eac/run \U0001F3CE (lldb) ");
    const QByteArray bytes = text.toUtf8();
    DebuggerStreamDecoder decoder;
    for (qsizetype split = 0; split <= bytes.size(); ++split) {
        decoder.reset(true);
        QString decoded = decoder.append(QByteArrayView(bytes).first(split));
        decoded += decoder.append(QByteArrayView(bytes).sliced(split));
        if (decoded != text) {
            std::cerr << "Pipe text changed at byte split " << split << "\n";
            return false;
        }
    }
    // A previous session may end in the middle of a character.
    decoder.append(QByteArray::fromHex("e69d"));
    decoder.reset(true);
    return decoder.append("(lldb) ") == QStringLiteral("(lldb) ");
}

// The values beside the code are those the plain rule gives (one expression per variable, tried on every line), and
// hundreds of variables on the whole engine take no time a pause would show (it was 9 to 12 s).
bool CheckInlineValues() {
    using namespace forevertas::viewer;
    std::vector<InlineVariable> variables{{"this", "0x1"}, {"", "x"}, {"[0]", "a"}, {"[1]", "b"}, {"body", "{...}"},
        {"speed", "1"}, {"speed", "2"}, {"speed", "3"}, {"speed", "4"}, {"tick", "7"}, {"_x", "8"}, {"a.b", "9"},
        {"std::base<int>", "10"}, {"x", "11"}, {"\u00e9", "12"}};
    QStringList lines{"", "this->body", "speed", "speeds + xspeed", "speed_ = _speed", "(speed)", "tick+body*x", "v[0] = [0]",
        "[1][0]", "a.b", "xa.b a.bc", "aXb", "std::base<int> t", "std::base<int>t", "_x x", "x_x", "tick, tick, x",
        "\u00e9speed", "\u00e9 x", "caf\u00e9", "x[1]", " [1] [1]", "a.a.b", "speed\ttick", "x"};
    const auto plain = [](const std::vector<InlineVariable> &from, const QString &line) {
        QStringList values;
        for (const InlineVariable &variable : from) {
            if (variable.name.isEmpty() || variable.name == "this" || values.size() == 3) continue;
            const QRegularExpression pattern(QStringLiteral("(^|[^A-Za-z0-9_])%1([^A-Za-z0-9_]|$)")
                                                     .arg(QRegularExpression::escape(variable.name)));
            if (pattern.match(line).hasMatch()) values.push_back(variable.name + " = " + variable.value);
        }
        return values.join("   ");
    };
    // every pair of pieces too, so that each name meets each neighbour
    const QStringList pieces{"speed", "x", "_x", "[0]", "[1]", "a.b", "tick", "body", " ", ".", "_", "7", "\u00e9", "std::base<int>"};
    for (const QString &first : pieces)
        for (const QString &second : pieces)
            for (const QString &third : pieces) lines.push_back(first + second + third);
    const QStringList values = InlineValuesByLine(variables, lines);
    if (values.size() != lines.size()) return false;
    for (qsizetype line = 0; line < lines.size(); ++line) {
        if (values[line] == plain(variables, lines[line])) continue;
        std::cerr << "values beside '" << lines[line].toStdString() << "': " << values[line].toStdString() << "\n";
        return false;
    }
    for (int i = 0; i < 500; ++i) variables.push_back({QStringLiteral("name%1").arg(i), "0"});
    QStringList many;
    for (int i = 0; i < 200000; ++i) many.push_back(QStringLiteral("    vehicle->car.Apply(name%1, body, other); // step").arg(i % 1000));
    QElapsedTimer timer;
    timer.start();
    const bool all = InlineValuesByLine(variables, many).size() == many.size();
    std::cout << "500 variables beside 200000 lines: " << timer.elapsed() << " ms\n";
    if (all && timer.elapsed() < 2000) return true;
    std::cerr << "the values beside the code take too long\n";
    return false;
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    if (qEnvironmentVariableIsSet("FOREVERTAS_TEST_PROBE_HELPER")) {
        if (qEnvironmentVariable("FOREVERTAS_TEST_PROBE_HELPER") == QLatin1String("hang")) QThread::msleep(10000);
        else std::cout << "FOREVERTAS_DEBUGGER_READY\n";
        return 0;
    }
    using namespace forevertas::viewer;
    if (!CheckPipeText()) return 1;
    if (app.arguments().contains(QStringLiteral("--pipe-text"))) return 0;
    QTemporaryDir root;
    const auto copy = [&](const QString &relative) {
        const auto path = root.filePath(relative);
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile::copy(QCoreApplication::applicationFilePath(), path);
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        return path;
    };
    const QString name = QStringLiteral("lldb-test.exe");
    const auto bundled = copy("app/debugger/" + name);
    const auto onPath = copy("path/" + name);
    const auto custom = copy("custom ' path/" + name);
    const auto application = root.filePath("app");
    const QStringList paths{root.filePath("path")};
    bool okay = ResolveDebuggerExecutable({}, name, application, paths) == bundled &&
                ResolveDebuggerExecutable(custom, name, application, paths) == custom &&
                ResolveDebuggerExecutable(root.filePath("missing"), name, application, paths).isEmpty();
    QFile::remove(bundled);
    okay = ResolveDebuggerExecutable({}, name, application, paths) == onPath && okay;
    const auto linuxArguments = DebuggerTerminalArguments(DebuggerTerminalPlatform::Linux, custom, {"--no-lldbinit"});
    const auto mac = DebuggerTerminalArguments(DebuggerTerminalPlatform::Mac, custom, {"--no-lldbinit"});
    const auto windows = DebuggerTerminalArguments(DebuggerTerminalPlatform::Windows, custom, {"--no-lldbinit"});
    okay = linuxArguments.size() == 3 && linuxArguments[0] == "-qefc" && linuxArguments[1].contains("'\\''") &&
            mac == QStringList{"-q", "/dev/null", custom, "--no-lldbinit"} &&
            windows == QStringList{"--no-lldbinit"} && okay;
    {
        // Windows: LLDB itself, no bridge; the echo of the sync line becomes the prompt, other echoes go.
        const DebuggerTools both{"lldb.exe", "script", {}};
        okay = DebuggerProgram(DebuggerTerminalPlatform::Windows, both) == "lldb.exe" &&
               DebuggerProgram(DebuggerTerminalPlatform::Linux, both) == "script" && okay;
        const auto session = DebuggerPipeSessionArguments();
        const auto hex = QRegularExpression("bytes.fromhex\\('([0-9a-f]+)'\\)").match(session.value(5));
        okay = session.mid(0, 5) == QStringList{"--no-lldbinit", "--no-use-colors", "--batch", "-Q", "-o"} &&
               hex.hasMatch() && QString::fromUtf8(QByteArray::fromHex(hex.captured(1).toLatin1())) == DebuggerPipeSessionScript() &&
               DebuggerPipeSessionScript().contains("SetAsync(False)") &&
               DebuggerPipeSessionScript().contains("target.input-path NUL") && okay;
        okay = DebuggerLaunchedProcessId("x\r\nProcess 6316 launched: 'w.exe' (x86_64)\r\n", std::nullopt) == 6316 &&
               DebuggerLaunchedProcessId("Process 7 launched\nProcess 8 launched\n", 3) == 8 &&
               DebuggerLaunchedProcessId("Process 7 stopped\n", 3) == 3 && okay;
    }
    {
        bool pending=false;int calls=0;
        auto status=DeliverEditInterrupt(true,pending,[&]{++calls;return false;});
        const bool deferred=status==EditInterrupt::AwaitNextStop && !pending && calls==1 &&
            DescribeEditInterrupt("Native edit queued.",status).contains("next debugger stop");
        okay=deferred && okay;
        status=DeliverEditInterrupt(true,pending,[&]{++calls;return true;});
        okay=(status==EditInterrupt::Delivered && pending && calls==2) && okay;
        (void)DeliverEditInterrupt(true,pending,[&]{++calls;return true;});
        okay=(calls==2) && okay;
        if(!deferred)std::cerr<<"a failed or missing-worker interrupt was displayed as delivered\n";
    }
    okay = CheckInlineValues() && okay;
    DebuggerTools tools{QCoreApplication::applicationFilePath(), QCoreApplication::applicationFilePath(), {}};
    qputenv("FOREVERTAS_TEST_PROBE_HELPER", "ready");
    okay = ProbeDebuggerTools(tools, custom).isEmpty() && okay;
    okay = !ProbeDebuggerTools(tools, root.filePath("missing")).isEmpty() && okay;
    qputenv("FOREVERTAS_TEST_PROBE_HELPER", "hang");
    QElapsedTimer timer;
    timer.start();
    okay = !ProbeDebuggerTools(tools, custom, 100).isEmpty() && timer.elapsed() < 2000 && okay;
    qunsetenv("FOREVERTAS_TEST_PROBE_HELPER");
    if (!okay) std::cerr << "debugger tool discovery, platform arguments, capability check or timeout failed\n";
    return okay ? 0 : 1;
}
