#ifndef FOREVERTAS_VIEWER_RACE_DRAWING_CHECK_H
#define FOREVERTAS_VIEWER_RACE_DRAWING_CHECK_H

#include <QString>
#include <QStringList>

namespace forevertas::viewer {

// Some graphics drivers crash while the render module prepares its first
// race picture (their shader compilers fail on its code), which would close
// the app. So the first race the module draws on a graphics card, driver and
// module is drawn in a process of its own (ForeverTAS --check-race-drawing
// PACKS MAP [--no-float64]). Drawn there: it draws here. Crashed: once more
// with no 64-bit floats in its shaders (the module then computes those values
// on the CPU, with the same pictures). Crashed again: the module draws no
// race on this computer (In-game, run previews and video export are off). The
// verdict is kept until the driver or the module changes.
inline constexpr char kRaceDrawingCheckArgument[] = "--check-race-drawing";

enum class RaceDrawing { Unknown, Works, WorksWithoutFloat64, Fails };

// After StartRenderModuleVulkan: what this computer is known to do, applied
// to the module (without 64-bit floats when that is what works).
RaceDrawing KnownRaceDrawing();

// Before the module draws a race: checks this computer when it is not known
// yet, with a map of the user's (blocks for seconds, or minutes with a first
// map's light bake: from a worker thread; one check at a time, the others
// wait for its verdict). Unknown when the check could not tell (the map
// would not load there either).
RaceDrawing CheckRaceDrawing(const QString &packsDirectory, const QString &mapPath);

// The app closes: a running check is ended (Unknown, nothing kept) and none
// starts any more.
void CancelRaceDrawingChecks();
bool RaceDrawingCheckRunning();

// Why the module draws no race here (RaceDrawing::Fails).
QString RaceDrawingProblem();

// The check's own process: draws a frame of the map with the module, as the
// In-game view's first one. 0 when drawn, 77 when the module could not try
// (the map did not load), anything else (a crash) when it failed. arguments:
// QCoreApplication::arguments() (Unicode on Windows too, unlike argv, where a
// path's accented letters are not the UTF-8 the module takes).
int RunRaceDrawingCheck(const QStringList &arguments);

}  // namespace forevertas::viewer

#endif
