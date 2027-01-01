#include "viewer/race_drawing_check.h"

#include "app/app_settings.h"
#include "diagnostics/diagnostics_log.h"
#include "viewer/render_module_library.h"
#include "viewer/viewer_shutdown.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QProcess>

#include <array>
#include <atomic>
#include <cstdlib>
#include <mutex>

namespace forevertas::viewer {
namespace {

QString Tr(const char *text) {
    return QCoreApplication::translate("RenderModuleView", text);
}

// A check's process: 0 drawn, 77 could not try, anything else (a crash; on
// Windows abort() exits with 3) failed.
constexpr int kDrawn = 0;
constexpr int kCouldNotTry = 77;
// (it did not start, or was still busy after a long time: the check tells
// nothing; a crash is what fails)
constexpr int kNotStarted = -2;
constexpr int kFailed = -1;

std::atomic<bool> gCancelled{false};
std::atomic<int> gRunning{0};

struct Running {
    Running() { ++gRunning; }
    ~Running() { --gRunning; }
};

struct State {
    std::mutex lock;
    bool read = false;
    RaceDrawing verdict = RaceDrawing::Unknown;
};

State &TheState() {
    static State state;
    return state;
}

// This computer's verdict in the settings: under its graphics card and
// driver and the module file (a new one is checked again).
QString VerdictKey() {
    const RenderModuleLibrary &library = LoadedRenderModule();
    const QFileInfo module(library.fileName);
    const QString identity = RenderModuleDriver() + QLatin1Char('\n') + library.label + QLatin1Char('\n') +
                             QString::number(module.size()) + QLatin1Char(':') +
                             QString::number(module.lastModified().toMSecsSinceEpoch());
    return QStringLiteral("render/raceDrawing/") +
           QString::fromLatin1(QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha1).toHex());
}

QString Name(RaceDrawing verdict) {
    switch (verdict) {
    case RaceDrawing::Works:
        return QStringLiteral("works");
    case RaceDrawing::WorksWithoutFloat64:
        return QStringLiteral("no-float64");
    case RaceDrawing::Fails:
        return QStringLiteral("fails");
    case RaceDrawing::Unknown:
        break;
    }
    return QString();
}

// The verdict, read once (with the lock held); applied to the module.
RaceDrawing ReadVerdict(State &state) {
    if (state.read) return state.verdict;
    state.read = true;
    if (!LoadedRenderModule().loaded || !RenderModuleVulkanReady()) return state.verdict;
    const QString saved = app::AppSettings::Instance().value(VerdictKey()).toString();
    for (const RaceDrawing verdict : {RaceDrawing::Works, RaceDrawing::WorksWithoutFloat64, RaceDrawing::Fails})
        if (saved == Name(verdict)) state.verdict = verdict;
    if (state.verdict == RaceDrawing::WorksWithoutFloat64) {
        if (LoadedRenderModule().allowFloat64 != nullptr) LoadedRenderModule().allowFloat64(0);
        else state.verdict = RaceDrawing::Unknown;   // (a module without the switch: checked again)
    }
    if (state.verdict != RaceDrawing::Unknown)
        diagnostics::Log("race drawing on %s: %s (checked before)", qUtf8Printable(RenderModuleDriver()),
                         qUtf8Printable(Name(state.verdict)));
    return state.verdict;
}

int RunCheck(const QString &packs, const QString &map, bool float64) {
    QStringList arguments{QString::fromLatin1(kRaceDrawingCheckArgument), packs, map};
    if (!float64) arguments << QStringLiteral("--no-float64");
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    QElapsedTimer clock;
    clock.start();
    if (gCancelled) return kNotStarted;
    const Running running;
    StartBoundProcess(process, QCoreApplication::applicationFilePath(), arguments);
    if (!process.waitForStarted(30000)) return kNotStarted;
    // (a slow computer's first map: its shaders, and its light bake, which the
    // window then reads from the module's cache)
    while (process.state() != QProcess::NotRunning && !process.waitForFinished(100)) {
        const bool cancelled = gCancelled;
        if (!cancelled && clock.elapsed() < 20 * 60 * 1000) continue;
        process.kill();
        process.waitForFinished(10000);
        diagnostics::Log("race drawing check: %s", cancelled ? "stopped, the app closes"
                                                             : "still busy after 20 minutes, stopped");
        return kNotStarted;
    }
    for (const QByteArray &line : process.readAll().split('\n'))
        if (!line.trimmed().isEmpty()) diagnostics::Log("race drawing check: %s", line.trimmed().constData());
    const int code = process.exitStatus() == QProcess::CrashExit ? kFailed : process.exitCode();
    diagnostics::Log("race drawing check%s: %s in %lld ms", float64 ? "" : " without 64-bit floats",
                     code == kDrawn ? "drawn" : code == kCouldNotTry ? "could not try" : "failed",
                     clock.elapsed());
    return code == kDrawn || code == kCouldNotTry ? code : kFailed;
}

}  // namespace

RaceDrawing KnownRaceDrawing() {
    State &state = TheState();
    // (while a check runs: not known yet)
    std::unique_lock<std::mutex> guard(state.lock, std::try_to_lock);
    return guard.owns_lock() ? ReadVerdict(state) : RaceDrawing::Unknown;
}

RaceDrawing CheckRaceDrawing(const QString &packsDirectory, const QString &mapPath) {
    State &state = TheState();
    std::lock_guard<std::mutex> guard(state.lock);
    if (ReadVerdict(state) != RaceDrawing::Unknown) return state.verdict;
    if (!LoadedRenderModule().loaded || !RenderModuleVulkanReady()) return RaceDrawing::Unknown;
    if (qEnvironmentVariableIsSet("FOREVERTAS_NO_RACE_DRAWING_CHECK")) return RaceDrawing::Unknown;
    diagnostics::Log("race drawing on %s: checking (%s)", qUtf8Printable(RenderModuleDriver()),
                     qUtf8Printable(mapPath));
    int code = RunCheck(packsDirectory, mapPath, true);
    RaceDrawing verdict = RaceDrawing::Works;
    if (code == kFailed) {
        code = LoadedRenderModule().allowFloat64 != nullptr ? RunCheck(packsDirectory, mapPath, false) : kFailed;
        verdict = code == kDrawn ? RaceDrawing::WorksWithoutFloat64 : RaceDrawing::Fails;
    }
    if (code == kCouldNotTry || code == kNotStarted) return RaceDrawing::Unknown;
    state.verdict = verdict;
    if (verdict == RaceDrawing::WorksWithoutFloat64) LoadedRenderModule().allowFloat64(0);
    app::AppSettings::Instance().setValue(VerdictKey(), Name(verdict));
    diagnostics::Log("race drawing on %s: %s", qUtf8Printable(RenderModuleDriver()), qUtf8Printable(Name(verdict)));
    return verdict;
}

QString RaceDrawingProblem() {
    return Tr("In-game can't draw races with this graphics driver: it crashes while preparing them. Update your "
              "graphics driver; until then, Simplified shows the race.");
}

void CancelRaceDrawingChecks() { gCancelled = true; }

bool RaceDrawingCheckRunning() { return gRunning > 0; }

int RunRaceDrawingCheck(const QStringList &arguments) {
    if (arguments.size() < 4) return 2;
    const QByteArray packs = arguments.at(2).toUtf8(), map = arguments.at(3).toUtf8();
    const bool float64 = !(arguments.size() >= 5 && arguments.at(4) == QLatin1String("--no-float64"));
    const RenderModuleLibrary &library = LoadedRenderModule();
    std::array<char, 1024> error{};
    if (!library.loaded || (!float64 && library.allowFloat64 == nullptr)) return kCouldNotTry;
    if (!float64) library.allowFloat64(0);
    // as the window's: the module's device, made as the app makes it at its start
    if (!StartRenderModuleVulkan()) {
        diagnostics::Log("race drawing check: no device: %s", qUtf8Printable(RenderModuleVulkanProblem()));
        return kCouldNotTry;
    }
    // FOREVERTAS_RACE_DRAWING_CHECK_CRASH (tests): crashes as a driver would ("float64": only with them)
    const QByteArray crash = qgetenv("FOREVERTAS_RACE_DRAWING_CHECK_CRASH");
    FtrmModule *module = library.create(packs.constData(), RenderModuleCacheDirectory().toUtf8().constData(),
                                        error.data(), static_cast<int>(error.size()));
    if (module == nullptr ||
        !library.prepare(module, map.constData(), 0, error.data(), static_cast<int>(error.size()))) {
        diagnostics::Log("race drawing check: the map could not be loaded: %s", error.data());
        return kCouldNotTry;
    }
    if (!crash.isEmpty() && (crash != "float64" || float64)) std::abort();
    // the In-game view's first frame (DrawFirstFrame)
    unsigned long long vkImage = 0;
    FtrmImage *image = library.imageCreate(320, 180, &vkImage, error.data(), static_cast<int>(error.size()));
    if (image == nullptr) return kCouldNotTry;
    FtrmFrame frame{};
    frame.showCar = 1;
    frame.gameCamera = 1;
    const int drawn = library.drawImage(module, image, &frame, error.data(), static_cast<int>(error.size()));
    diagnostics::Log("race drawing check: a frame %s%s", drawn == 1 ? "drawn" : "not drawn: ",
                     drawn == 1 ? "" : error.data());
    return drawn == 1 ? kDrawn : kCouldNotTry;
}

}  // namespace forevertas::viewer
