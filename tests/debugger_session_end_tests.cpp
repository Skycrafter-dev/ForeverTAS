// How a Code panel debugging session ends: with the reference simulation
// (finished or failed) and with LLDB failing at its start. LLDB is a small
// script here (Linux, macOS), so its answers are the test's; with the real
// one found, a short race is also debugged to its end.
#if defined(_WIN32)
#include <cstdio>

int main() {
    std::printf("the stand-in for LLDB is a shell script\n");
    return 77;
}
#else
#include "app/app_settings.h"
#include "viewer/debugger_tools.h"
#include "viewer/race_viewer_controller.h"
#include "viewer/simulation_debugger_model.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>
#include <cstdlib>
#include <functional>

using forevertas::viewer::RaceViewerController;

static bool WaitFor(const std::function<bool()> &done, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > timeoutMs) return false;
        QEventLoop loop;
        QTimer::singleShot(5, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return true;
}

static int failures = 0;
static void Check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    std::fflush(stdout);
    if (!ok) ++failures;
}

static bool HasDebugRun(const RaceViewerController &viewer) {
    for (const QVariant &run : viewer.runOptions())
        if (run.toMap().value(QStringLiteral("id")).toString() == QStringLiteral("debug")) return true;
    return false;
}

// Answers as LLDB: the prompt, and to "run" the file $FAKE_LLDB_RUN.
static const char kFakeLldb[] = R"SH(#!/bin/sh
case "$*" in *--batch*) echo FOREVERTAS_DEBUGGER_READY; exit 0;; esac
stty -echo 2>/dev/null
[ -n "$FAKE_LLDB_BROKEN" ] && exit 3
printf '(lldb) '
while IFS= read -r line; do
    case "$line" in
        run) cat "$FAKE_LLDB_RUN";;
        quit) exit 0;;
    esac
    printf '(lldb) '
done
)SH";

static const char kState[] =
        "@FOREVERTAS_STATE {\"tick\":0,\"timeMs\":0,\"horizonMs\":100,\"position\":[1,2,3],"
        "\"rotation\":[1,0,0,0],\"linearSpeed\":[0,0,0],\"angularSpeed\":[0,0,0],\"force\":[0,0,0],"
        "\"torque\":[0,0,0],\"accelerate\":0,\"brake\":0,\"steering\":0,\"checkpointsCollected\":0,"
        "\"checkpointsTotal\":1,\"completedLaps\":0,\"totalLaps\":1,\"raceCompleted\":false,\"respawnCount\":0}\n";

int main(int argc, char **argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: forevertas-debugger-session-end-tests <Packs> <replay>\n");
        return 2;
    }
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("DebuggerSessionEnd"));
    forevertas::app::AppSettings::Instance().clear();
    const auto real = forevertas::viewer::DiscoverDebuggerTools({}, {});
    if (real.terminal.isEmpty()) {
        std::printf("no script(1) here\n");
        return 77;
    }
    QTemporaryDir folder;
    const QString lldb = folder.filePath(QStringLiteral("lldb"));
    const QString answer = folder.filePath(QStringLiteral("run"));
    {
        QFile script(lldb);
        if (!script.open(QIODevice::WriteOnly) || script.write(kFakeLldb) <= 0) return 1;
        script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    const auto answers = [&answer](const QByteArray &text) {
        QFile file(answer);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(text) != text.size()) std::abort();
    };
    qputenv("FAKE_LLDB_RUN", QFile::encodeName(answer));

    RaceViewerController viewer;
    auto &model = *viewer.simulationDebugger();
    viewer.setSimulationHorizonMs(2000);
    viewer.setPreviewInputScript(QStringLiteral("0.00 press up"));
    viewer.loadMap(QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]));
    if (!WaitFor([&] { return viewer.loaded() && !viewer.loading() && !model.preparing() &&
                              viewer.selectedRunId() == QStringLiteral("preview"); }, 40000)) {
        std::fprintf(stderr, "the map did not load\n");
        return 1;
    }
    model.configureTools(lldb, {});
    Check(WaitFor([&] { return !model.preparing(); }, 20000) && model.available(), "the stand-in passes for LLDB");
    int ended = 0;
    QObject::connect(&model, &forevertas::viewer::SimulationDebuggerModel::sessionFinished, &viewer, [&ended] { ++ended; });

    // The simulation reaches its end.
    answers(QByteArray("Process 4242 launched: 'worker' (x86_64)\n") + kState +
            "Process 4242 exited with status = 0 (0x00000000) \n");
    Check(viewer.startSimulationDebugger(), "a session starts");
    viewer.play();
    Check(WaitFor([&] { return ended > 0; }, 10000) && ended == 1 && !model.active() && !model.running() &&
                  !model.stepping() && !viewer.playing(),
          "the simulation's end ends the session");
    Check(model.statusText() == QStringLiteral("Reference simulation completed.") && model.editError().isEmpty(),
          "and says it completed");
    Check(HasDebugRun(viewer) && viewer.selectedRunId() == QStringLiteral("debug"), "its run stays to look at");
    Check(WaitFor([&] { return model.shutdownReady(); }, 5000), "LLDB ends");

    // It stops with an error of its own.
    answers(QByteArray("Process 4243 launched: 'worker' (x86_64)\nProcess 4243 exited with status = 134 (0x00000086) \n"));
    ended = 0;
    Check(viewer.startSimulationDebugger(), "started again");
    Check(WaitFor([&] { return ended > 0; }, 10000) && ended == 1 && !model.active() &&
                  model.statusText().contains(QStringLiteral("exit code 134")),
          "a simulation that fails says so");
    Check(!HasDebugRun(viewer) && viewer.selectedRunId() == QStringLiteral("preview") && viewer.durationMs() >= 1000,
          "without a tick of it, the inputs are shown again");
    WaitFor([&] { return model.shutdownReady(); }, 5000);

    // LLDB's own server crashes while it runs the simulation (as lldb-server
    // does on Windows under load): the debugger is named, not the simulation.
    answers(QByteArray("Process 4244 launched: 'worker' (x86_64)\n") + kState +
            "PLEASE submit a bug report to https://github.com/llvm/llvm-project/issues/ and include the crash "
            "backtrace.\nException Code: 0xC0000005\n"
            "Process 4244 exited with status = -1 (0xffffffff) lost connection\n");
    ended = 0;
    Check(viewer.startSimulationDebugger(), "started for the debugger's crash");
    viewer.play();
    Check(WaitFor([&] { return ended > 0; }, 10000) && ended == 1 && !model.active() && !model.running(),
          "LLDB crashing ends the session");
    Check(model.statusText().startsWith(QStringLiteral(
                  "The debugger (LLDB) stopped unexpectedly; the simulation was not at fault. Start debugging again.")) &&
                  !model.statusText().contains(QStringLiteral("reference simulation stopped with an error")),
          "and says the debugger stopped, not the simulation");
    WaitFor([&] { return model.shutdownReady(); }, 5000);
    // (a simulation's own error keeps its message: exit code 134 above)

    // LLDB itself fails at its start.
    qputenv("FAKE_LLDB_BROKEN", "1");
    ended = 0;
    Check(viewer.startSimulationDebugger(), "started a third time");
    Check(WaitFor([&] { return ended > 0; }, 10000) && !model.active() && !HasDebugRun(viewer) &&
                  viewer.selectedRunId() == QStringLiteral("preview") && viewer.durationMs() >= 1000,
          "LLDB failing at its start leaves the inputs shown");
    qunsetenv("FAKE_LLDB_BROKEN");
    WaitFor([&] { return model.shutdownReady(); }, 5000);

    // The real one: a race of ten ticks, played to its end.
    if (real.error.isEmpty()) {
        model.configureTools(real.lldb, {});
        if (WaitFor([&] { return !model.preparing(); }, 20000) && model.available()) {
            viewer.setSimulationHorizonMs(100);
            WaitFor([&] { return viewer.durationMs() == 100; }, 10000);
            ended = 0;
            Check(viewer.startSimulationDebugger(), "the real LLDB starts");
            const bool completed = WaitFor([&] {
                if (model.active() && !model.running() && model.canStepTick()) viewer.play();
                return ended > 0;
            }, 40000);
            std::printf("  %s, tick %lld\n", qPrintable(model.statusText()), static_cast<long long>(model.executionTick()));
            Check(completed && model.statusText() == QStringLiteral("Reference simulation completed.") &&
                          !viewer.playing() && viewer.timeMs() == 100,
                  "a race debugged to its end completes");
        } else {
            std::printf("  (the real LLDB cannot be used here: %s)\n", qPrintable(model.statusText()));
        }
    }
    std::printf("%s (%d failed)\n", failures ? "FAILED" : "ALL OK", failures);
    return failures ? 1 : 0;
}
#endif
