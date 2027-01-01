// The race drawing check (viewer/race_drawing_check.h) with the render module
// and a graphics card: race-drawing-check-tests PACKS MAP EXPECTED, EXPECTED
// works, no-float64 or fails as FOREVERTAS_RACE_DRAWING_CHECK_CRASH makes
// the check's process crash (unset, "float64", "1"). This program is the
// check's process too, as the app is. 77: no module or no Vulkan here.

#include "app/app_settings.h"
#include "viewer/race_drawing_check.h"
#include "viewer/render_module_library.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QGuiApplication>
#include <QStandardPaths>

#include <cstdlib>
#include <iostream>

namespace {

const char *Name(forevertas::viewer::RaceDrawing verdict) {
    using forevertas::viewer::RaceDrawing;
    switch (verdict) {
    case RaceDrawing::Works:
        return "works";
    case RaceDrawing::WorksWithoutFloat64:
        return "no-float64";
    case RaceDrawing::Fails:
        return "fails";
    case RaceDrawing::Unknown:
        break;
    }
    return "unknown";
}

}  // namespace

int main(int argc, char **argv) {
    // A replay-only fixture may not contain the installed art. No default
    // path: this is an optional real-device test, not a headless physics test.
    // Detect that missing prerequisite before Qt tries to open a display.
    QString packs;
    if (argc == 4 && QByteArray(argv[1]) != forevertas::viewer::kRaceDrawingCheckArgument) {
        packs = QString::fromLocal8Bit(argv[1]);
        if (packs.isEmpty()) packs = qEnvironmentVariable("FOREVERTAS_TEST_RENDER_PACK_DIRECTORY");
        if (packs.isEmpty()) {
            std::cout << "SKIP: set FOREVERTAS_TEST_RENDER_PACK_DIRECTORY to the installed Packs next to GameData\n";
            return 77;
        }
        const QFileInfo supplied(packs);
        if (!supplied.isDir() || !QFileInfo(supplied.dir().filePath(QStringLiteral("GameData"))).isDir()) {
            std::cout << "SKIP: render fixture lacks the installed Packs directory or its sibling GameData: "
                      << qPrintable(packs) << '\n';
            return 77;
        }
    }

    using namespace forevertas::viewer;
#if defined(Q_OS_LINUX)
    // An unattended runner may have neither display server. Qt's xcb
    // startup would abort before we can report the real module/device
    // verdict. Preserve an explicitly chosen platform and every hardware
    // assertion; the offscreen plugin can perform the normal availability
    // check (including returning 77 if no presentable device is available).
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM") &&
        qEnvironmentVariableIsEmpty("DISPLAY") && qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
#endif
    QGuiApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("RaceDrawingCheck"));
    QStandardPaths::setTestModeEnabled(true);
    // (as the app's: no teardown, which the driver may crash in)
    if (argc >= 4 && QByteArray(argv[1]) == kRaceDrawingCheckArgument) std::_Exit(RunRaceDrawingCheck(QCoreApplication::arguments()));
    if (argc != 4) {
        std::cerr << "usage: forevertas-race-drawing-check-tests PACKS MAP works|no-float64|fails\n";
        return 2;
    }
    forevertas::app::AppSettings::Instance().clear();
    if (!LoadedRenderModule().loaded || !StartRenderModuleVulkan()) {
        std::cout << "no render module or no Vulkan here\n";
        return 77;
    }
    int failures = 0;
    const auto check = [&failures](bool ok, const std::string &what) {
        std::cout << (ok ? "ok   " : "FAIL ") << what << '\n';
        if (!ok) ++failures;
    };
    check(KnownRaceDrawing() == RaceDrawing::Unknown, "a new driver is not known");
    QElapsedTimer clock;
    clock.start();
    const RaceDrawing verdict = CheckRaceDrawing(packs, QString::fromLocal8Bit(argv[2]));
    check(std::string(Name(verdict)) == argv[3],
          std::string("checked: ") + Name(verdict) + " in " + std::to_string(clock.elapsed()) + " ms");
    check(KnownRaceDrawing() == verdict, "the verdict is known after it");
    clock.restart();
    check(CheckRaceDrawing(packs, QString::fromLocal8Bit(argv[2])) == verdict &&
                  clock.elapsed() < 1000,
          "checked again: the kept verdict, at once");
    check(forevertas::app::AppSettings::Instance().keys(QStringLiteral("render/raceDrawing/")).size() == 1,
          "the verdict is kept in the settings");
    check(verdict != RaceDrawing::Fails || !RaceDrawingProblem().isEmpty(), "a failing driver is explained");
    forevertas::app::AppSettings::Instance().clear();
    return failures == 0 ? 0 : 1;
}
