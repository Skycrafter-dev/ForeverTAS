#include "searches/release_search_features.h"
#include "app/map_triggers.h"
#include "app/history_model.h"
#include "share/share_code.h"
#include "test_part.h"
#include "app/app_settings.h"
#include "app/cuboid_target_model.h"
#include "app/compact_number_format.h"
#include "app/compute_modules.h"
#include "app/custom_volume_target_model.h"
#include "app/pose_target_model.h"
#include "app/packs_directory_finder.h"
#include "app/search_configuration_model.h"
#include "app/app_preferences.h"
#include "app/search_controller.h"
#include "app/script_bank.h"
#include "mutations/replay_input_script.h"
#include "app/search_worker.h"
#include "app/replay_verdict.h"
#include "app/search_diagnostic.h"
#include "app/search_session_store.h"
#include "evaluators/time_evaluator.h"
#include "evaluators/pose_target_evaluator.h"
#include "evaluators/scripted_target_evaluator.h"
#include "mutations/random_steering_mutator.h"
#include "replay_file_io.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <forevervalidator/validation.h>
#include <forevervalidator/native.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <mutex>
#include <QRegularExpression>
#include <QSettings>
#include <QLocale>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QVariantMap>

#include "numeric_locale_guard.h"

#include <clocale>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>

namespace {

forevertas::app::AppPreferences &Prefs() {
    return forevertas::app::AppPreferences::Instance();
}

// The tab the controllers of a test are: its setup and TAS, as saved (a
// controller made again on them is the tab reopened).
forevertas::app::SetupStore &Setup() {
    static forevertas::app::SetupStore store;
    return store;
}

// The triggers of the map those tabs are on (MapTriggers): the boxes', shapes'
// and poses' lists.
forevertas::app::SetupStore &MapStore() {
    static forevertas::app::SetupStore store;
    return store;
}

std::unique_ptr<forevertas::app::Tas> &TestTasHolder() {
    static std::unique_ptr<forevertas::app::Tas> tas =
            std::make_unique<forevertas::app::Tas>(forevertas::app::Tas::NewId());
    return tas;
}

forevertas::app::Tas &TestTas() {
    return *TestTasHolder();
}

// The app's settings and the tab emptied (a first start).
void ClearSettings() {
    forevertas::app::AppSettings::Instance().clear();
    Prefs().reload();
    Setup().replace({});
    MapStore().replace({});
    TestTasHolder() = std::make_unique<forevertas::app::Tas>(forevertas::app::Tas::NewId());
}

}  // namespace

namespace {

using forevertas::app::SearchController;
using forevertas::app::CuboidTargetModel;
using forevertas::app::CustomVolumeTargetModel;
using forevertas::app::PoseTargetModel;
using forevertas::app::FormatCompactNumber;

bool Check(bool condition, const char *message) {
    if (!condition) std::cerr << message << '\n';
    return condition;
}

bool TestSearchDiagnostics() {
    const std::pair<const char *, const char *> cases[] = {
        {"opening pack directory failed: permission denied", "assets"},
        {"decoding replay failed: unknown chunk 0x03043000", "input"},
        {"Unsupported target on this backend", "capability"},
        {"Invalid simulation horizon", "configuration"},
        {"Could not save /results/cycle.json: permission denied", "storage"},
        {"restore failed: sandbox state is incompatible: backend", "state-compatibility"},
        {"mystery error 123 /private/unsupported replay.Gbx", "internal"},
        // Real messages as the app receives them, wrapped in step prefixes.
        {"no iteration satisfied the selected evaluation target", "no-result"},
        {"Search aborted; could not save the retained best: Could not save /r/a.json: disk full", "storage"},
        {"GPU/optimized CPU parity error: winner finish time disagrees", "gpu-parity"},
        {"Applying baseline inputs to CUDA...\nremote worker: this worker's Resource.pak is another version of the game's", "remote-game"},
        {"Running search...\nremote worker: this computer builds another map from this replay", "remote-map"},
        {"No inputs to remove in the enabled passes' time windows. Widen a window or choose another input type.", "nothing-to-change"},
        {"The enabled passes cannot change any inputs. Enable an input type and set its maximum count above zero.", "nothing-to-change"},
        {"the graphics card is unusable until ForeverTAS starts again", "gpu-restart"},
        {"executing GPU search batch failed: GPU search batch failed: the GPU's batch result is invalid (status 3735928559): its driver probably reset it", "gpu-reset"},
        {"the graphics card is unusable until ForeverTAS starts again (the driver reset the card; executing GPU search batch failed)", "gpu-reset"},
        {"executing GPU search batch failed: CUDA search batch failed: synchronizing CUDA search batch failed: cudaErrorLaunchTimeout (the launch timed out and was terminated)", "gpu-time-limit"},
        {"creating resident GPU search session failed: CUDA resident search allocation rejected by memory headroom or allocator limits; reduce input density or use Optimized CPU", "gpu-memory"},
        {"GPU search rejected before probe: insufficient memory headroom; reduce GPU memory use or choose Optimized CPU", "gpu-memory"},
        {"creating resident GPU search session failed: CUDA search host allocation failed", "memory"},
        {"std::bad_alloc", "memory"},
        {"executing GPU search batch failed: CUDA search batch failed: CUDA search batch status: unsupported_physics_transition", "gpu-physics"},
        {"executing GPU search batch failed: CUDA search batch failed: CUDA search batch status: capacity_exceeded", "gpu-capacity"},
        {"loading scenario into cached sandbox failed: CUDA simulation scope is unsupported", "gpu-map"},
        {"loading scenario into cached sandbox failed: sandbox simulation could not start", "gpu-unavailable"},
        {"creating resident GPU search session failed: CUDA search prerequisites are not ready", "gpu-unavailable"},
        {"CUDA is installed but could not be loaded. Search on the CPU meanwhile. (Message: out of memory)", "gpu-module"},
        {"executing GPU search batch failed: CUDA search batch failed: launching CUDA simulation kernel failed: cudaErrorIllegalAddress (an illegal memory access was encountered)", "gpu-error"},
        {"CUDA does not support evaluator: custom-volume-entry", "capability"},
        {"creating resident GPU search session failed: Search input pipeline exceeds the 1048576-event limit; reduce input density, insertion counts or deformation radius/count", "limits"},
        {"Line 7: input script exceeds the 1048576-command limit; reduce input density.", "limits"},
        {"Line 12: input time 1:00:00.000 cannot be represented on the simulation timeline.", "script"},
        {"evaluation plan [100, 90000] ms does not fit the Simulation horizon of 30000 ms", "time-window"},
        {"creating resident GPU search session failed: CUDA modifier window does not intersect the mutable suffix", "time-window"},
        {"opening Packs directory for session: installed pack directory could not be resolved safely", "assets"},
        {"loading scenario into cached sandbox failed: sandbox assets could not be prepared", "assets"},
        {"loading replay failed: sandbox scenario route is unsupported", "unsupported-map"},
        {"loading scenario failed: sandbox map could not be loaded", "map"},
        {"loading scenario failed: sandbox map could not be loaded; TMUnlimiter content not simulated: "
         "custom-blocks, scripts", "tmunlimiter"},
        {"reading replay for session: could not open replay file", "input"},
        {"loading replay for session: sandbox scenario could not be decoded", "input"},
        {"loading replay failed: sandbox replay has no recorded inputs", "no-inputs"},
        {"unknown evaluation target: removed-target", "configuration"},
        {"tree search has nothing to change: no pass changes the base inputs inside the search window",
         "nothing-to-change"},
        {"every pass starts after the base run finishes (at 21363 ms)", "after-finish"}};
    for (const auto &[raw, category] : cases) {
        const auto diagnostic = forevertas::app::SearchDiagnostic("Loading scene", raw);
        const auto formatted = forevertas::app::FormatSearchDiagnostic(diagnostic);
        if (!Check(diagnostic.value("category") == category &&
                   diagnostic.value("stage") == "Loading scene" &&
                   diagnostic.value("details") == raw &&
                   !diagnostic.value("reason").toString().isEmpty() &&
                   !diagnostic.value("guidance").toString().isEmpty() &&
                   diagnostic.value("text") == formatted &&
                   formatted.startsWith(diagnostic.value("reason").toString()) &&
                   formatted.endsWith(QString::fromUtf8(raw)),
                   "search diagnostic lost context, exact details, or relevant guidance")) {
            std::cerr << raw << " -> " << diagnostic.value("category").toString().toStdString() << '\n';
            return false;
        }
    }
    // a graphics card's backend that is not installed: a search on it says so, as Preferences does
    const auto &modules = forevertas::app::ComputeModules::Instance();
    for (const auto backend : {forevertas::PhysicsBackend::Cuda, forevertas::PhysicsBackend::Hip}) {
        if (modules.Has(backend)) continue;
        const QString name = backend == forevertas::PhysicsBackend::Cuda ? QStringLiteral("CUDA") : QStringLiteral("HIP");
        forevertas::SearchRequest request("packs", "run.Replay.Gbx");
        request.backend = backend;
        QString message;
        try {
            modules.RunSearch(request, nullptr);
        } catch (const std::exception &error) {
            message = QString::fromUtf8(error.what());
        }
        const auto card = forevertas::app::SearchDiagnostic("Preparing search...", message);
        if (!Check(message.startsWith(name + QStringLiteral(" is not installed. ForeverTAS installs it when it finds an ")) &&
                           message == modules.UnavailableText(backend) && card.value("category") == "gpu-module" &&
                           card.value("reason") == name + QStringLiteral(" is not installed.") &&
                           card.value("guidance").toString().endsWith(QStringLiteral("Meanwhile, search on the CPU.")),
                   "a search on a backend that is not installed does not say so")) {
            std::cerr << message.toStdString() << '\n';
            return false;
        }
    }
    // passes after the base's finish: says when it finishes, in the race's seconds
    if (!Check(forevertas::app::SearchDiagnostic("Preparing search...",
                                                 "every pass starts after the base run finishes (at 21363 ms)")
                       .value("guidance").toString().contains(QStringLiteral("before 21.36")),
               "passes after the finish: the message lost the base's finish time"))
        return false;
    if (!Check(forevertas::app::SearchDiagnostic(
                       "Loading the map",
                       "sandbox map could not be loaded; TMUnlimiter content not simulated: changed-blocks, triggers, scripts")
                               .value("reason") ==
                       "This map uses TMUnlimiter block changes, triggers and scripts, which ForeverTAS cannot simulate yet." &&
                       forevertas::app::TMUnlimiterNote({"scripts"}, {}) ==
                               "This map uses TMUnlimiter scripts, which ForeverTAS cannot simulate yet. "
                               "Runs here go without them and can differ from the game." &&
                       forevertas::app::TMUnlimiterNote({}, {}).isEmpty(),
               "the TMUnlimiter content of a map is not named"))
        return false;
    // the open dialog's sentence: neither our steps' names nor the notice the mod leaves in a map
    if (!Check(forevertas::app::FailureSentence(
                       "loading replay for session: sandbox map could not be loaded; TMUnlimiter content not simulated: "
                       "scripts; blocks missing: TMUnlimiter 2.0.0 is required, $l[http://unlimiter.net]this website$l. $l[") ==
                               "This map uses TMUnlimiter scripts, which ForeverTAS cannot simulate yet. "
                               "Choose a different replay or map." &&
                       forevertas::app::FailureSentence("mystery error") == "mystery error",
               "a map that cannot be opened does not say why in plain words"))
        return false;
    const QString magnets = QStringLiteral(
            "This map uses TMUnlimiter magnets. Their pull depends on the frame rate of the PC a run is driven "
            "on, which a replay does not store, so ForeverTAS may not reproduce runs exactly.");
    if (!Check(forevertas::app::TMUnlimiterNote({"magnets"}, {}) == magnets &&
                       forevertas::app::TMUnlimiterNote({"scripts", "magnets"}, {}) ==
                               forevertas::app::TMUnlimiterNote({"scripts"}, {}) + QLatin1Char(' ') + magnets &&
                       forevertas::app::SearchDiagnostic(
                               "Loading the map", "TMUnlimiter content not simulated: magnets")
                                       .value("reason") == magnets,
               "a map with magnets says why its runs cannot repeat exactly"))
        return false;
    const QString collisions = QStringLiteral(
            "On this map players on a server can push each other's cars. A replay holds only one car, so ForeverTAS "
            "cannot reproduce a run in which another player hit it.");
    if (!Check(forevertas::app::TMUnlimiterNote({"car-collisions"}, {}) == collisions &&
                       forevertas::app::TMUnlimiterNote({"scripts", "magnets", "car-collisions"}, {}) ==
                               forevertas::app::TMUnlimiterNote({"scripts", "magnets"}, {}) + QLatin1Char(' ') +
                                       collisions,
               "a map on which cars collide says that a replay holds one car"))
        return false;
    const QString unstored = QStringLiteral(
            "The TMUnlimiter scripts of this map can use things that a replay does not store: random numbers, keys they "
            "switch off, the mouse, the state of a server, or the frame rate of the PC a run is driven on. ForeverTAS may "
            "not reproduce runs exactly.");
    if (!Check(forevertas::app::TMUnlimiterNote({"unstored-input"}, {}) == unstored &&
                       forevertas::app::TMUnlimiterNote({"triggers", "magnets", "unstored-input"}, {}) ==
                               forevertas::app::TMUnlimiterNote({"triggers", "magnets"}, {}) + QLatin1Char(' ') +
                                       unstored,
               "a map whose scripts use keys or the mouse says why its runs cannot repeat exactly"))
        return false;
    const auto verdict = [](const char *report) { return QJsonDocument::fromJson(report).object(); };
    using forevertas::app::ReplayVerdictLabel;
    using forevertas::app::ReplayVerdictText;
    const QJsonObject valid = verdict(R"({"status":"valid","caveats":[],"reason":null})");
    const QJsonObject countdown = verdict(
            R"({"status":"valid","caveats":[{"kind":"countdown_length","recorded_ms":2540,"stock_ms":2600}],"reason":null})");
    const QJsonObject both = verdict(
            R"({"status":"valid","caveats":[{"kind":"countdown_length","recorded_ms":2540,"stock_ms":2600},)"
            R"({"kind":"map_world","world":"tmunlimiter","version":"1.3"}],"reason":null})");
    const QJsonObject wrong = verdict(
            R"({"status":"invalid","caveats":[],"reason":{"kind":"wrong_simulation"},"first_divergence":{"ghost_t_ms":11800}})");
    const QJsonObject puzzle = verdict(R"({"status":"valid","caveats":[{"kind":"puzzle_map"}],"reason":null})");
    if (!Check(ReplayVerdictText(puzzle) == "Valid: these inputs give the recorded run. The game itself does not check "
                                            "replays of Puzzle maps." &&
                       ReplayVerdictLabel(puzzle) == "Replay: valid",
               "a replay on a Puzzle map is not in plain words"))
        return false;
    const QJsonObject reloaded = verdict(
            R"({"status":"invalid","caveats":[],"reason":{"kind":"state_reloaded","at_ms":11800}})");
    const QJsonObject oldGame = verdict(
            R"({"status":"invalid","caveats":[],"reason":{"kind":"other_game_version","version":"2.11.4"}})");
    if (!Check(ReplayVerdictText(reloaded).startsWith(
                       "Invalid: at 11.80 s the recorded car jumps back to an earlier state") &&
                       ReplayVerdictText(oldGame).contains("recorded with version 2.11.4 of the game, from before its release, "
                                                            "which probably"),
               "why a replay is invalid is not in plain words"))
        return false;
    if (!Check(ReplayVerdictText(valid) == "Valid: the game accepts this replay." &&
                       ReplayVerdictLabel(valid) == "Replay: valid" &&
                       ReplayVerdictText(countdown) ==
                               "Valid when the countdown is 2.54 s (the game itself expects 2.60 s). "
                               "The game's own check does not accept it." &&
                       ReplayVerdictLabel(countdown) == "Replay: valid with conditions" &&
                       ReplayVerdictText(both) ==
                               "Valid when the countdown is 2.54 s (the game itself expects 2.60 s), and the map is played "
                               "with TMUnlimiter 1.3. The game's own check does not accept it." &&
                       ReplayVerdictText(wrong) ==
                               "Invalid: with these inputs the car leaves the recorded run at 11.80 s." &&
                       ReplayVerdictLabel(wrong) == "Replay: invalid" && ReplayVerdictText({}).isEmpty() &&
                       ReplayVerdictLabel(verdict(R"({"status":"unavailable"})")).isEmpty(),
               "a replay's verdict is not in plain words"))
        return false;
    if (!Check(forevertas::app::TMUnlimiterNote({}, {"A", "B", "C", "D", "E", "F"})
                               .startsWith(QStringLiteral(
                                       "ForeverTAS did not find these blocks of the map: A, B, C, D and 2 more. ")) &&
                       forevertas::app::SearchDiagnostic(
                               "Loading the map", "sandbox map could not be loaded; blocks missing: ESL_A, ESL_B")
                                       .value("reason") ==
                               "ForeverTAS did not find these blocks of the map: ESL_A, ESL_B.",
               "the blocks a map misses are not named"))
        return false;
    if (!Check(forevertas::app::SearchDiagnostic("Loading the map", "sandbox map has no start; blocks missing: TubeStart")
                                       .value("reason") ==
                               "ForeverTAS did not find these blocks of the map: TubeStart." &&
                       forevertas::app::SearchDiagnostic("Loading the map", "sandbox map has no start").value("reason") ==
                               "This map has no start block, so no run can begin on it.",
               "a map without a start does not say so"))
        return false;
    if (!Check(forevertas::app::TMUnlimiterNote({}, {}, {"Minecraft.dds"}) ==
                               "ForeverTAS did not find these textures of the map's blocks: Minecraft.dds. "
                               "Put them into the Blocks/Textures folder of your TrackMania documents. "
                               "Without them the In-game view shows these blocks in white; runs are not affected." &&
                       forevertas::app::TMUnlimiterNote({"scripts"}, {}, {"A.dds"})
                               .contains(QStringLiteral("Runs here go without them and can differ from the game. "
                                                        "ForeverTAS did not find these textures")),
               "the textures a map's blocks miss are not named"))
        return false;
    // A GPU winner the CPU did not confirm: its inputs are kept.
    const auto parity = forevertas::app::SearchDiagnostic(
            "Searching...",
            "executing GPU search batch failed: GPU/optimized CPU parity error: winner finish time disagrees\n"
            "GPU: finish at 23.105 s\nCPU: no finish\nInputs the GPU found:\n0-23.11 press up\n1.5 steer -65536\n");
    if (!Check(parity.value("category") == "gpu-parity" &&
                       parity.value("inputs") == "0-23.11 press up\n1.5 steer -65536\n",
               "a GPU parity failure lost the inputs the GPU found")) {
        std::cerr << parity.value("inputs").toString().toStdString() << '\n';
        return false;
    }
    if (!Check(!forevertas::app::SearchDiagnostic("Searching...", "mystery error").contains("inputs"),
               "a failure without inputs offered some")) {
        return false;
    }
    // A script mistake names the line in plain words.
    const auto script = forevertas::app::SearchDiagnostic(
            "Searching...", "applying base input script failed: Line 3: switch must be up, down, left, right, enter, horn, key1, or key2.");
    return Check(script.value("guidance").toString() ==
                         "Line 3: switch must be up, down, left, right, enter, horn, key1, or key2. Fix that line, then try again.",
                 "script diagnostic did not name the line to fix");
}

bool TestStateCompatibilityDiagnostics(const QString &packs, const QString &replay) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    const ReplayIdentity identity{replay.toStdString()};
    auto bytes = forevertas::ReadReplayFileUtf8(replay.toStdString(), identity);
    if (!bytes) return Check(false, "compatibility fixture could not be read");
    const auto make = [&](SimulationBackend backend, bool load) {
        PhysicsSandboxOptions options;
        options.backend = backend;
        auto assets = OpenInstalledPackDirectory(packs.toStdString());
        auto created = CreatePhysicsSandbox(std::move(assets).Value(), options);
        auto sandbox = std::move(created).Value();
        if (load && !sandbox.LoadScenario({bytes.Value().data(), bytes.Value().size()}, identity))
            throw std::runtime_error("compatibility fixture could not be loaded");
        return sandbox;
    };
    auto source = make(SimulationBackend::Reference, true);
    auto captured = source.CaptureState();
    auto state = std::move(captured).Value();
    auto destination = make(SimulationBackend::OptimizedCpu, true);
    auto rejected = destination.RestoreState(state);
    bool okay = Check(!rejected && rejected.Error().code == PhysicsSandboxErrorCode::IncompatibleState &&
                      rejected.Error().diagnostic == "sandbox state is incompatible: backend",
                      "state compatibility did not name backend mismatch");
    auto unloaded = make(SimulationBackend::Reference, false);
    rejected = unloaded.RestoreState(state);
    okay &= Check(!rejected && rejected.Error().diagnostic ==
                  "sandbox state is incompatible: destination is not loaded",
                  "state compatibility did not name unloaded destination");
    auto retained = std::move(state);
    rejected = source.RestoreState(state);
    okay &= Check(!rejected && rejected.Error().diagnostic ==
                  "sandbox state is incompatible: source state is empty",
                  "state compatibility did not name empty source");
    okay &= Check(static_cast<bool>(source.RestoreState(retained)),
                  "compatible state restore regressed");
    return okay;
}


bool WaitUntil(const std::function<bool()> &condition, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(10);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    return condition();
}

bool HasOption(const QVariantList &options,
               const QString &id,
               const QString &component) {
    for (const QVariant &value : options) {
        const QVariantMap option = value.toMap();
        if (option.value(QStringLiteral("id")).toString() == id &&
            option.value(QStringLiteral("settingsComponent")).toString() ==
                    component) {
            return true;
        }
    }
    return false;
}

[[maybe_unused]] bool HasDevice(const SearchController &controller, const QString &id) {
    for (const QVariant &device : controller.searchDevices())
        if (device.toMap().value(QStringLiteral("id")).toString() == id) return true;
    return false;
}

bool TestCompactNumberFormatting() {
    bool okay = true;
    okay &= Check(forevertas::app::FormatExactCount(9007199254740993ULL) ==
                          QStringLiteral("9,007,199,254,740,993") &&
                          forevertas::app::FormatExactCount(UINT64_MAX) ==
                          QStringLiteral("18,446,744,073,709,551,615") &&
                          forevertas::app::FormatExactCount(0) == QStringLiteral("0"),
                  "exact count formatting rounded or lost digits");
    const auto expect = [&okay](double value, const char *expected) {
        const QString actual = FormatCompactNumber(value);
        const QString expectedText = QString::fromLatin1(expected);
        if (actual != expectedText) {
            std::cerr << "compact number mismatch for " << value << ": "
                      << actual.toStdString() << " != " << expected << '\n';
            okay = false;
        }
    };
    expect(0.0, "0");
    expect(4.0, "4");
    expect(4.5, "4.5");
    expect(12.34, "12.3");
    expect(0.004, "0.004");
    expect(999.0, "999");
    expect(999.6, "1k");
    expect(1000.0, "1k");
    expect(1230.0, "1.23k");
    expect(12345.0, "12.3k");
    expect(600000.0, "600k");
    expect(612345.0, "612k");
    expect(999999.0, "1M");
    expect(1250000.0, "1.25M");
    expect(420000000.0, "420M");
    expect(1230000000.0, "1.23B");
    expect(1230000000000.0, "1.23T");
    expect(999999999999999.0, "1Q");
    expect(1230000000000000.0, "1.23Q");
    expect(1000000000000000000.0, "1000Q");
    expect(-12.0, "-12");
    expect(-12500.0, "-12.5k");
    expect(-0.0001, "-0.0001");
    return okay;
}

bool TestAutomaticSeedRandomization() {
    ClearSettings();
    {
        SearchController controller(&Setup(), &TestTas());
        if (!Check(controller.randomizeSeedsOnStart(),
                   "automatic seed randomization was not default-on")) {
            return false;
        }
        controller.setRandomizeSeedsOnStart(false);
    }
    {
        SearchController restored(&Setup(), &TestTas());
        if (!Check(!restored.randomizeSeedsOnStart(),
                   "automatic seed randomization was not persisted")) {
            return false;
        }
    }

    ClearSettings();
    forevertas::app::SearchConfigurationModel configuration(Setup());
    configuration.addModifierPass(
            QStringLiteral("existing-event-perturbation"));
    const QVariantList before = configuration.modifierPasses();
    if (!Check(configuration.randomizeModifierSeeds(123456789u),
               "seeded modifier passes were not randomized")) {
        return false;
    }
    const QVariantList after = configuration.modifierPasses();
    bool okay = Check(after.size() == before.size(),
                      "seed randomization changed modifier composition");
    for (qsizetype index = 0; index < after.size(); ++index) {
        const QVariantMap beforeSettings = before.at(index)
                .toMap()
                .value(QStringLiteral("settings"))
                .toMap();
        const QVariantMap afterSettings = after.at(index)
                .toMap()
                .value(QStringLiteral("settings"))
                .toMap();
        okay &= Check(afterSettings.value(QStringLiteral("seed")) !=
                                      beforeSettings.value(
                                              QStringLiteral("seed")),
                      "a modifier seed did not change");
    }
    forevertas::app::SearchConfigurationModel restored(Setup());
    okay &= Check(restored.modifierPasses() == after,
                  "randomized modifier seeds were not persisted");
    return okay;
}

bool TestTargetVisibilityPersistence() {
    ClearSettings();
    {
        SearchController controller(&Setup(), &TestTas());
        if (!Check(!Prefs().drawTargetsThroughBlocks(),
                   "targets did not default to block-occluded rendering")) {
            return false;
        }
        Prefs().setDrawTargetsThroughBlocks(true);
        Prefs().setTargetMouseEditingLocked(true);
    }
    SearchController restored(&Setup(), &TestTas());
    return Check(Prefs().drawTargetsThroughBlocks() && Prefs().targetMouseEditingLocked(),
                 "draw-through target rendering was not persisted");
}

// Windows chained in one color change together, as in TICK: a window that
// joins takes the chain's window; Search end and Preview extent share only
// the end; another color or an unlinked window stays as it is.
bool TestWindowChains() {
    ClearSettings();
    forevertas::app::SearchController controller(&Setup(), &TestTas());
    controller.setEvaluationTargetId(QStringLiteral("velocity"));
    controller.addModifierPass(QStringLiteral("input-deletion"));
    const auto pass = [&](int index, const char *key) {
        return controller.modifierPasses().value(index).toMap()
                .value(QStringLiteral("settings")).toMap()
                .value(QString::fromLatin1(key)).toString();
    };
    const auto target = [&](const char *key) {
        return controller.evaluationTargetSettings()
                .value(QString::fromLatin1(key)).toString();
    };
    bool okay = Check(!controller.windowChain(QStringLiteral("pass:0"))
                               .value(QStringLiteral("linked")).toBool() &&
                              controller.windowChain(QStringLiteral("pass:0"))
                                      .value(QStringLiteral("color")) ==
                                      QStringLiteral("white"),
                      "a new window was already chained");
    controller.setWindowChain(QStringLiteral("pass:0"), QStringLiteral("orange"), true);
    controller.setModifierPassSetting(0, QStringLiteral("minTimeMs"), QStringLiteral("1500"));
    controller.setModifierPassSetting(0, QStringLiteral("maxTimeMs"), QStringLiteral("3000"));
    controller.setWindowChain(QStringLiteral("target"), QStringLiteral("orange"), true);
    okay &= Check(target("minTimeMs") == QStringLiteral("1500") &&
                          target("maxTimeMs") == QStringLiteral("3000"),
                  "a window joining a chain did not take its window");
    controller.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("4000"));
    okay &= Check(pass(0, "maxTimeMs") == QStringLiteral("4000"),
                  "a chained window did not follow an edit");
    controller.setWindowChain(QStringLiteral("searchEnd"), QStringLiteral("orange"), true);
    okay &= Check(controller.simulationHorizonMs() == QStringLiteral("4000"),
                  "Search end did not take the chain's end");
    controller.setSimulationHorizonMs(QStringLiteral("5000"));
    okay &= Check(pass(0, "maxTimeMs") == QStringLiteral("5000") &&
                          target("maxTimeMs") == QStringLiteral("5000") &&
                          pass(0, "minTimeMs") == QStringLiteral("1500"),
                  "Search end did not move only the chain's end");
    controller.setWindowChain(QStringLiteral("pass:1"), QStringLiteral("lime"), true);
    const QString separate = pass(1, "minTimeMs");
    controller.setEvaluationTargetSetting(QStringLiteral("maxTimeMode"), QStringLiteral("horizon"));
    okay &= Check(pass(0, "maxTimeMode") == QStringLiteral("horizon") &&
                          pass(1, "minTimeMs") == separate &&
                          pass(1, "maxTimeMode") != QStringLiteral("horizon"),
                  "the End mode did not follow its chain only");
    controller.setWindowChain(QStringLiteral("pass:0"), QStringLiteral("orange"), false);
    controller.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("2000"));
    okay &= Check(pass(0, "minTimeMs") == QStringLiteral("1500") &&
                          controller.windowChain(QStringLiteral("pass:0"))
                                  .value(QStringLiteral("color")) ==
                                  QStringLiteral("orange"),
                  "an unlinked window followed its old chain or lost its color");
    // Chains survive a restart.
    forevertas::app::SearchController reloaded(&Setup(), &TestTas());
    okay &= Check(reloaded.windowChain(QStringLiteral("pass:1"))
                          .value(QStringLiteral("color")) == QStringLiteral("lime") &&
                          reloaded.windowChain(QStringLiteral("target"))
                                  .value(QStringLiteral("linked")).toBool(),
                  "window chains were not saved");
    return okay;
}

bool TestUntilHorizonMode() {
    ClearSettings();
    forevertas::app::SearchConfigurationModel configuration(Setup());
    configuration.setModifierPassSetting(0, "minTimeMs", "0");
    configuration.setModifierPassSetting(0, "maxTimeMs", "invalid retained draft");
    configuration.setModifierPassSetting(0, "maxTimeMode", "horizon");
    bool okay = true;
    for (const auto &target : forevertas::EvaluationTargetRegistry()) {
        if (!target.defaultSettings.count("maxTimeMs")) continue;
        configuration.setEvaluationTargetId(QString::fromStdString(target.id));
        configuration.setEvaluationTargetSetting("minTimeMs", "0");
        configuration.setEvaluationTargetSetting("maxTimeMs", "0");
        configuration.setEvaluationTargetSetting("maxTimeMode", "horizon");
        for (const auto horizon : {2000u, 3000u}) {
            const auto checked = configuration.validate(10, horizon);
            if (!Check(checked.configuration.has_value(), "until-horizon target did not validate"))
                return false;
            okay &= Check(checked.configuration->evaluationTarget.settings.at("maxTimeMs") ==
                                  std::to_string(horizon) &&
                          checked.configuration->modifiers.front().settings.at("maxTimeMs") ==
                                  std::to_string(horizon - 10) &&
                          !checked.configuration->evaluationTarget.settings.count("maxTimeMode"),
                          "horizon mode did not resolve at the request boundary");
        }
    }
    configuration.setEvaluationTargetId("velocity");
    for (const auto &modifier : forevertas::ModifierRegistry()) {
        configuration.setModifierPassId(0, QString::fromStdString(modifier.id));
        configuration.setModifierPassSetting(0, "minTimeMs", "0");
        configuration.setModifierPassSetting(0, "maxTimeMs", "0");
        configuration.setModifierPassSetting(0, "maxTimeMode", "horizon");
        const auto checked = configuration.validate(10, 2000);
        okay &= Check(checked.configuration &&
                              checked.configuration->modifiers.front().settings.at("maxTimeMs") == "1990",
                      "modifier horizon mode was not bounded in user input time");
    }
    forevertas::app::SearchConfigurationModel restored(Setup());
    okay &= Check(restored.modifierPasses() == configuration.modifierPasses() &&
                          restored.evaluationTargetSettings() == configuration.evaluationTargetSettings(),
                  "horizon mode did not persist");
    restored.setEvaluationTargetSetting("minTimeMs", "1000");
    restored.setEvaluationTargetSetting("maxTimeMode", "fixed");
    okay &= Check(!restored.validate(10, 2000).configuration &&
                          restored.evaluationTargetSettings().value("maxTimeMs").toString() == "0",
                  "literal zero was reinterpreted as a horizon sentinel");
    return okay;
}

bool TestDisabledModifierPasses() {
    ClearSettings();
    forevertas::app::SearchConfigurationModel configuration(Setup());
    configuration.setModifierPassSetting(0, "minTimeMs", "0");
    configuration.setModifierPassSetting(0, "maxTimeMs", "20");
    configuration.setEvaluationTargetSetting("minTimeMs", "0");
    configuration.setEvaluationTargetSetting("maxTimeMs", "20");
    configuration.addModifierPass("smooth-steering");
    configuration.setModifierPassSetting(1, "minTimeMs", "not a time");
    const auto refused = configuration.validate(10, 1000);
    bool okay = Check(!refused.configuration, "invalid enabled pass was accepted");
    // the setting at fault named as the window shows it, with its value
    if (refused.error != QStringLiteral("Pass 2 (Smooth steering): \"Window start\" can't be "
                                        "\"not a time\": it takes a whole number, 0 or more."))
        std::cerr << "refused as: " << refused.error.toStdString() << '\n';
    okay &= Check(refused.error.startsWith(QStringLiteral("Pass 2 (Smooth steering): \"Window start\"")),
                  "the refused pass setting was not named");
    configuration.setModifierPassEnabled(1, false);
    const QVariant disabled = configuration.modifierPasses().at(1);
    const auto active = configuration.validate(10, 1000);
    okay &= Check(active.configuration && active.configuration->modifiers.size() == 1,
                  "disabled pass was validated or included in execution");
    configuration.randomizeModifierSeeds(42);
    okay &= Check(configuration.modifierPasses().at(1) == disabled,
                  "disabled pass seed was changed");
    configuration.moveModifierPass(1, 0);
    configuration.setModifierPassId(0, "input-deletion");
    okay &= Check(!configuration.modifierPasses().at(0).toMap()
                          .value("enabled").toBool(),
                  "reorder or type change enabled a disabled pass");
    configuration.setModifierPassEnabled(1, false);
    okay &= Check(configuration.validate(10, 1000).error.contains("Turn on at least one"),
                  "all-disabled composition lacked an actionable error");
    forevertas::app::SearchConfigurationModel restored(Setup());
    okay &= Check(restored.modifierPasses() == configuration.modifierPasses(),
                  "disabled pass state or settings did not persist");
    restored.setModifierPassEnabled(1, true);
    okay &= Check(restored.validate(10, 1000).configuration.has_value(),
                  "re-enabling a pass failed");
    SearchController controller(&Setup(), &TestTas());
    controller.setModifierPassSetting(0, "maxTimeMs", "900000");
    okay &= Check(controller.requiredSimulationHorizonMs() < 900000,
                  "disabled pass extended the required horizon");

    // a pass keeps each type's settings: back to a type, back to them
    const auto setting = [&](const char *key) {
        return restored.modifierPasses().at(0).toMap().value("settings").toMap().value(key).toString();
    };
    restored.setModifierPassId(0, "input-insertion");
    restored.setModifierPassSetting(0, "steerMaxCount", "7");
    restored.setModifierPassId(0, "smooth-steering");
    okay &= Check(setting("steerMaxCount").isEmpty(), "another type kept the settings it doesn't have");
    restored.setModifierPassId(0, "input-insertion");
    okay &= Check(setting("steerMaxCount") == QStringLiteral("7"), "switching back lost the pass type's settings");
    forevertas::app::SearchConfigurationModel reopened(Setup());
    reopened.setModifierPassId(0, "smooth-steering");
    reopened.setModifierPassId(0, "input-insertion");
    okay &= Check(reopened.modifierPasses().at(0).toMap().value("settings").toMap().value("steerMaxCount").toString() ==
                          QStringLiteral("7"),
                  "the pass types' settings were not kept with the setup");
    return okay;
}

bool TestExplicitHorizonExtension() {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    controller.setModifierPassSetting(0, "minTimeMs", "0");
    controller.setModifierPassSetting(0, "maxTimeMs", "2340");
    controller.setEvaluationTargetSetting("minTimeMs", "0");
    controller.setEvaluationTargetSetting("maxTimeMs", "1000");
    controller.setSimulationHorizonMs("1000");
    bool okay = Check(controller.requiredSimulationHorizonMs() == 2350 &&
                      controller.simulationHorizonMs() == "1000" &&
                      controller.extendSimulationHorizon() &&
                      controller.simulationHorizonMs() == "2350",
                      "horizon extension lost the input tick or changed the bound implicitly");
    controller.setEvaluationTargetSetting("maxTimeMs", "3000");
    okay &= Check(controller.requiredSimulationHorizonMs() == 3000 &&
                  controller.extendSimulationHorizon() && controller.simulationHorizonMs() == "3000",
                  "target horizon extension applied an input offset");
    controller.setEvaluationTargetSetting("maxTimeMs", "1000");
    controller.setModifierPassSetting(0, "maxTimeMs", "990");
    okay &= Check(!controller.extendSimulationHorizon() && controller.simulationHorizonMs() == "3000",
                  "shortening a window shortened the user-owned search bound");
    controller.setModifierPassSetting(0, "maxTimeMs", QString::number(forevertas::kMaximumSimulationHorizonMs));
    okay &= Check(controller.requiredSimulationHorizonMs() == -1 && !controller.extendSimulationHorizon(),
                  "unrepresentable modifier endpoint enabled horizon extension");
    return okay;
}

bool TestAbsoluteTargetPlacement() {
    ClearSettings();
    CuboidTargetModel cuboid(Setup());
    CustomVolumeTargetModel customVolume(Setup());
    PoseTargetModel pose(Setup());
    QSignalSpy cuboidChanged(&cuboid,
                             &CuboidTargetModel::selectedTargetChanged);
    QSignalSpy customChanged(
            &customVolume,
            &CustomVolumeTargetModel::selectedTargetChanged);
    QSignalSpy poseChanged(&pose,
                           &PoseTargetModel::selectedTargetChanged);

    const QString polygon = customVolume.selectedTarget()
            .value(QStringLiteral("polygon"))
            .toString();
    const QQuaternion rotation =
            QQuaternion::fromEulerAngles(15.0F, -25.0F, 35.0F);
    bool okay = Check(cuboid.moveSelectedTo(11.0, 12.0, 13.0) &&
                              customVolume.moveSelectedTo(
                                      -21.0, -22.0, -23.0) &&
                              pose.moveSelectedTo(
                                      31.0, 32.0, 33.0, rotation),
                      "absolute target placement failed");
    const QVariantMap cuboidTarget = cuboid.selectedTarget();
    const QVariantMap customTarget = customVolume.selectedTarget();
    const QVariantMap poseTarget = pose.selectedTarget();
    okay &= Check(
            cuboidTarget.value(QStringLiteral("centerX")).toString() ==
                            QStringLiteral("11") &&
                    cuboidTarget.value(QStringLiteral("centerY")).toString() ==
                            QStringLiteral("12") &&
                    cuboidTarget.value(QStringLiteral("centerZ")).toString() ==
                            QStringLiteral("13") &&
                    customTarget.value(QStringLiteral("originX")).toString() ==
                            QStringLiteral("-21") &&
                    customTarget.value(QStringLiteral("originY")).toString() ==
                            QStringLiteral("-22") &&
                    customTarget.value(QStringLiteral("originZ")).toString() ==
                            QStringLiteral("-23") &&
                    customTarget.value(QStringLiteral("polygon")).toString() ==
                            polygon &&
                    poseTarget.value(QStringLiteral("x")).toString() ==
                            QStringLiteral("31") &&
                    poseTarget.value(QStringLiteral("y")).toString() ==
                            QStringLiteral("32") &&
                    poseTarget.value(QStringLiteral("z")).toString() ==
                            QStringLiteral("33") &&
                    std::abs(QQuaternion::dotProduct(
                            poseTarget.value(QStringLiteral("rotation"))
                                    .value<QQuaternion>(),
                            rotation.normalized())) > 0.99999F,
            "absolute placement stored an incorrect target pose");
    okay &= Check(cuboidChanged.count() == 1 &&
                          customChanged.count() == 1 &&
                          poseChanged.count() == 1,
                  "absolute placement was not an atomic model edit");
    okay &= Check(!cuboid.moveSelectedTo(
                            std::numeric_limits<double>::infinity(), 0, 0) &&
                          !customVolume.moveSelectedTo(10000001.0, 0, 0) &&
                          !pose.moveSelectedTo(
                                  0,
                                  0,
                                  0,
                                  QQuaternion(
                                          std::numeric_limits<float>::quiet_NaN(),
                                          0,
                                          0,
                                          0)),
                  "absolute placement accepted an invalid pose");
    return okay;
}

bool TestCuboidTargetModel() {
    ClearSettings();
    const QVariantMap legacy{
            {QStringLiteral("centerX"), QStringLiteral("1.5")},
            {QStringLiteral("centerY"), QStringLiteral("-2")},
            {QStringLiteral("centerZ"), QStringLiteral("3")},
            {QStringLiteral("sizeX"), QStringLiteral("4")},
            {QStringLiteral("sizeY"), QStringLiteral("5")},
            {QStringLiteral("sizeZ"), QStringLiteral("6")}};
    CuboidTargetModel model(Setup(), legacy);
    model.useMap(MapStore(), legacy);
    bool okay = Check(model.count() == 1 && model.editedIndex() == 0,
                      "cuboid model did not create its legacy target");
    QVariantMap selected = model.editedTarget();
    okay &= Check(selected.value(QStringLiteral("centerX")).toString() ==
                                  QStringLiteral("1.5") &&
                          selected.value(QStringLiteral("sizeZ")).toString() ==
                                  QStringLiteral("6"),
                  "cuboid model did not migrate legacy dimensions");
    okay &= Check(model.addTarget(
                              std::numeric_limits<double>::infinity(),
                              0.0,
                              0.0) == -1 &&
                          !model.setCenterComponent(
                                  0,
                                  QStringLiteral("x"),
                                  QStringLiteral("nan")) &&
                          !model.setCenterComponent(
                                  0,
                                  QStringLiteral("x"),
                                  QStringLiteral("1e300")) &&
                          !model.setSizeComponent(
                                  0,
                                  QStringLiteral("x"),
                                  QStringLiteral("0")),
                  "cuboid model accepted non-finite or non-positive values");

    const int added = model.addTarget(10.0, 20.0, 30.0);
    okay &= Check(added == 1 && model.editedIndex() == 1 &&
                          model.count() == 2,
                  "cuboid placement did not add and select a target");
    okay &= Check(model.setName(added, QStringLiteral("  Finish box  ")) &&
                          model.setCenterComponent(
                                  added,
                                  QStringLiteral("y"),
                                  QStringLiteral("21.25")) &&
                          model.setSizeComponent(
                                  added,
                                  QStringLiteral("z"),
                                  QStringLiteral("2.5")) &&
                          model.translateSelected(1.0, -1.0, 2.0) &&
                          model.resizeSelected(
                                  QStringLiteral("x"), -9.5),
                  "cuboid direct or 3D-style edits failed");
    selected = model.editedTarget();
    okay &= Check(selected.value(QStringLiteral("name")).toString() ==
                                  QStringLiteral("Finish box") &&
                          selected.value(QStringLiteral("centerX")).toString() ==
                                  QStringLiteral("11") &&
                          selected.value(QStringLiteral("centerY")).toString() ==
                                  QStringLiteral("20.25") &&
                          selected.value(QStringLiteral("sizeX")).toString() ==
                                  QStringLiteral("0.5"),
                  "cuboid edits produced incorrect properties");

    forevertas::app::AppSettings &settings = forevertas::app::AppSettings::Instance();
    settings.setValue(QStringLiteral("unrelated/largePayload"),
                      QByteArray(512 * 1024, 'x'));
    settings.sync();
    const auto cuboidKey = QStringLiteral("targets/cuboids");
    const QByteArray storedBeforeResize = MapStore().value(cuboidKey).toByteArray();
    QElapsedTimer resizeTimer;
    resizeTimer.start();
    constexpr int kResizeCount = 2000;
    for (int edit = 0; edit < kResizeCount; ++edit) {
        okay &= model.resizeSelected(QStringLiteral("x"), 0.001);
    }
    const qint64 resizeElapsedMs = resizeTimer.elapsed();
    std::cout << kResizeCount << " cuboid resizes in " << resizeElapsedMs << " ms\n";
    okay &= Check(resizeElapsedMs < 250, "continuous cuboid resize blocked the UI");
    okay &= Check(MapStore().value(cuboidKey).toByteArray() == storedBeforeResize,
                  "continuous cuboid resize synchronously rewrote settings");
    const QString finalSizeX =
            model.editedTarget().value(QStringLiteral("sizeX")).toString();
    okay &= Check(WaitUntil(
                              [&]() {
                                  const QJsonDocument persisted =
                                          QJsonDocument::fromJson(
                                                  MapStore()
                                                          .value(QStringLiteral(
                                                                  "targets/cuboids"))
                                                          .toByteArray());
                                  const QJsonArray targets =
                                          persisted.object()
                                                  .value(QStringLiteral("targets"))
                                                  .toArray();
                                  return targets.size() > added &&
                                          QString::number(
                                                  targets.at(added)
                                                          .toObject()
                                                          .value(QStringLiteral("size"))
                                                          .toArray()
                                                          .at(0)
                                                          .toDouble(),
                                                  'g',
                                                  15) == finalSizeX;
                              },
                              1000),
                  "deferred cuboid resize did not persist its final value");
    const int duplicate = model.duplicateSelected();
    okay &= Check(duplicate == 2 && model.count() == 3 &&
                          model.editedTarget()
                                          .value(QStringLiteral("centerX"))
                                          .toString() ==
                                  QStringLiteral("12"),
                  "cuboid duplication did not offset and select the copy");
    okay &= Check(model.removeTarget(1) && model.count() == 2 &&
                          model.editedIndex() == 1,
                  "cuboid removal did not preserve the selected copy");

    model.selectTarget(model.editedIndex());

    const QString selectedId =
            model.editedTarget().value(QStringLiteral("id")).toString();
    CuboidTargetModel restored(Setup());
    restored.useMap(MapStore(), {});
    okay &= Check(restored.count() == 2 &&
                          restored.selectedTarget()
                                          .value(QStringLiteral("id"))
                                          .toString() == selectedId,
                  "cuboid collection or selection did not persist");
    okay &= Check(restored.removeTarget(0) && restored.count() == 1 &&
                          !restored.removeTarget(0),
                  "cuboid model allowed removal of the final target");
    restored.setEditingEnabled(false);
    okay &= Check(!restored.editingEnabled() &&
                          restored.addTarget(0.0, 0.0, 0.0) == -1 &&
                          !restored.setName(
                                  0, QStringLiteral("Locked")) &&
                          !restored.translateSelected(1.0, 0.0, 0.0),
                  "cuboid edits were not frozen for a running search");

    MapStore().setValue(
            QStringLiteral("targets/cuboids"),
            QByteArrayLiteral("{\"version\":1,\"targets\":["
                              "{\"id\":\"bad\",\"name\":\"Bad\","
                              "\"center\":[0,0,0],\"size\":[1,0,1]}]}"));
    CuboidTargetModel recovered(Setup(), legacy);
    recovered.useMap(MapStore(), legacy);
    okay &= Check(recovered.count() == 1 &&
                          recovered.selectedTarget()
                                          .value(QStringLiteral("sizeY"))
                                          .toString() ==
                                  QStringLiteral("5"),
                  "corrupt cuboid persistence did not recover safely");
    return okay;
}

// Two tabs on one map: one list of boxes (an edit in one shows in the other),
// each its own selection; a tab's own list from before joins the map's.
bool TestTriggersSharedByMap() {
    ClearSettings();
    forevertas::app::SetupStore tabA;
    forevertas::app::SetupStore tabB;
    tabB.setValue(QStringLiteral("targets/cuboids"),
                  QByteArrayLiteral("{\"version\":1,\"selectedId\":\"old\",\"targets\":[{\"id\":\"old\","
                                    "\"name\":\"Box 1\",\"center\":[5,5,5],\"size\":[2,2,2]}]}"));
    CuboidTargetModel a(tabA);
    a.useMap(MapStore(), {});
    a.addTarget(1.0, 2.0, 3.0);
    const QString chosenInA = a.selectedTarget().value(QStringLiteral("id")).toString();
    CuboidTargetModel b(tabB);
    b.useMap(MapStore(), {});
    const auto name = [](const CuboidTargetModel &model, int index) {
        return model.targets().at(index).toMap().value(QStringLiteral("name")).toString();
    };
    bool okay = Check(b.count() == 3 && b.selectedTarget().value(QStringLiteral("id")).toString() == QStringLiteral("old") &&
                              name(b, 2) == QStringLiteral("Box 1 2"),
                      "a tab's own boxes did not join the map's, or kept a name the map had");
    okay &= Check(a.count() == 3 && a.selectedTarget().value(QStringLiteral("id")).toString() == chosenInA,
                  "the other tab did not see the joined boxes, or lost its own selection");
    okay &= Check(!tabB.value(QStringLiteral("targets/cuboids")).toString().contains(QStringLiteral("center")),
                  "the tab's setup still holds the boxes");
    b.setName(0, QStringLiteral("Renamed"));
    okay &= Check(name(a, 0) == QStringLiteral("Renamed") &&
                          a.selectedTarget().value(QStringLiteral("id")).toString() == chosenInA,
                  "an edit in one tab did not show in the other");
    CuboidTargetModel reopened(tabA);
    reopened.useMap(MapStore(), {});
    okay &= Check(reopened.count() == 3 &&
                          reopened.selectedTarget().value(QStringLiteral("id")).toString() == chosenInA,
                  "a tab reopened on the map lost the boxes or its selection");
    // a name given by default before is the one the conditions use now
    forevertas::app::SetupStore older;
    older.setValue(QStringLiteral("targets/cuboids"),
                   QByteArrayLiteral("{\"version\":1,\"targets\":[{\"id\":\"c\",\"name\":\"Cuboid 3\","
                                     "\"center\":[0,0,0],\"size\":[1,1,1]}]}"));
    CuboidTargetModel renamed(tabA);
    renamed.useMap(older, {});
    okay &= Check(name(renamed, 0) == QStringLiteral("Box 3"), "an old default name was not renamed");
    return okay;
}

// A map's boxes, shapes and poses as the conditions read them.
bool TestMapTriggersForConditions() {
    ClearSettings();
    const QString key = QStringLiteral("map-for-conditions-test");
    forevertas::app::SetupStore tab;
    CuboidTargetModel boxes(tab);
    boxes.useMap(forevertas::app::MapTriggers::Store(key), {});
    boxes.setName(0, QStringLiteral("Box 1"));
    boxes.setCenterComponent(0, QStringLiteral("x"), QStringLiteral("7"));
    CustomVolumeTargetModel shapes(tab);
    shapes.useMap(forevertas::app::MapTriggers::Store(key), {});
    PoseTargetModel poses(tab);
    poses.useMap(forevertas::app::MapTriggers::Store(key), {});
    // (a box is saved a moment after an edit, for dragging)
    WaitUntil([&] { return !forevertas::app::MapTriggers::ForConditions(key).empty() &&
                           forevertas::app::MapTriggers::ForConditions(key).front().x == 7.0; }, 1000);
    const forevertas::ConditionTriggers triggers = forevertas::app::MapTriggers::ForConditions(key);
    const auto find = [&](forevertas::ConditionTrigger::Kind kind) {
        return std::find_if(triggers.begin(), triggers.end(), [kind](const auto &t) { return t.kind == kind; });
    };
    const auto box = find(forevertas::ConditionTrigger::Kind::Box);
    const auto shape = find(forevertas::ConditionTrigger::Kind::Shape);
    return Check(box != triggers.end() && box->name == "Box 1" && box->x == 7.0 && box->sizeX > 0.0 &&
                         shape != triggers.end() && shape->polygon.size() >= 3u &&
                         find(forevertas::ConditionTrigger::Kind::Pose) != triggers.end() &&
                         forevertas::CompileConditionScript("inside(box1)", {}, triggers).program.has_value(),
                 "the map's triggers were not read for the conditions");
}

// A search started right after an edit (before it is saved to the map) uses
// the edited box, shape and pose.
bool TestConditionTriggersFollowEdits() {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    controller.cuboidTargets()->setCenterComponent(0, QStringLiteral("x"), QStringLiteral("3.25"));
    controller.cuboidTargets()->setSizeComponent(0, QStringLiteral("y"), QStringLiteral("4"));
    controller.customVolumeTargets()->setOriginComponent(0, QStringLiteral("z"), QStringLiteral("-2"));
    controller.poseTargets()->setPositionComponent(0, QStringLiteral("y"), QStringLiteral("9"));
    const forevertas::ConditionTriggers triggers = controller.conditionTriggers();
    const auto find = [&](forevertas::ConditionTrigger::Kind kind) {
        return std::find_if(triggers.begin(), triggers.end(), [kind](const auto &t) { return t.kind == kind; });
    };
    const auto box = find(forevertas::ConditionTrigger::Kind::Box);
    const auto shape = find(forevertas::ConditionTrigger::Kind::Shape);
    const auto pose = find(forevertas::ConditionTrigger::Kind::Pose);
    return Check(box != triggers.end() && box->x == 3.25 && box->sizeY == 4.0 &&
                         shape != triggers.end() && shape->z == -2.0 && shape->polygon.size() >= 3u &&
                         pose != triggers.end() && pose->y == 9.0,
                 "a search right after an edit used the box from before");
}

// Two tabs on one map: a trigger the other tab's target uses is not removed,
// neither by Remove nor by Undo, and the message names that tab.
bool TestTriggerOfAnotherTabStays() {
    using forevertas::app::SetupStore;
    using forevertas::app::Tas;
    bool okay = true;
    const auto check = [&okay](const char *targetId, const QString &kind,
                               forevertas::ConditionTrigger::Kind saidKind, const auto &modelOf) {
        ClearSettings();
        const QString key = QStringLiteral("two-tabs-") + kind;
        SetupStore setupA, setupB;
        Tas tasA(Tas::NewId()), tasB(Tas::NewId());
        tasA.setMap(QStringLiteral("/a.Replay.Gbx"), key, QStringLiteral("Map"));
        tasB.setMap(QStringLiteral("/b.Replay.Gbx"), key, QStringLiteral("Map"));
        SearchController a(&setupA, &tasA);
        a.setTab(QStringLiteral("a"), QStringLiteral("First"));
        auto &here = *modelOf(a);
        const QVariantList before = here.targets();
        okay &= Check(a.addTrigger(kind, QVector3D(1.0F, 2.0F, 3.0F)) == 1 &&
                              a.addTrigger(kind, QVector3D(4.0F, 5.0F, 6.0F)) == 2, "the triggers were not added");
        const auto idAt = [&here](int index) {
            return here.targets().at(index).toMap().value(QStringLiteral("id")).toString();
        };
        const QString usedId = idAt(1);
        {
            // (a box is saved a moment after an edit)
            WaitUntil([&] {
                const auto saved = forevertas::app::MapTriggers::ForConditions(key);
                return std::count_if(saved.begin(), saved.end(), [&](const forevertas::ConditionTrigger &trigger) {
                    return trigger.kind == saidKind;
                }) == 3;
            }, 2000);
            SearchController b(&setupB, &tasB);
            b.setTab(QStringLiteral("b"), QStringLiteral("Second"));
            auto &there = *modelOf(b);
            b.setEvaluationTargetId(QString::fromLatin1(targetId));
            there.selectTarget(1);
            const auto usedThere = [&there] {
                return there.selectedTarget().value(QStringLiteral("id")).toString();
            };
            okay &= Check(there.count() == 3 && usedThere() == usedId, "the other tab did not choose the trigger");
            QSignalSpy refused(&a, &SearchController::triggerRemovalRefused);
            okay &= Check(!a.removeTrigger(kind, 1) && !here.removeTarget(1) && here.count() == 3 &&
                                  usedThere() == usedId && refused.size() == 2 &&
                                  refused.at(0).at(0).toString().contains(QStringLiteral("\"Second\"")),
                          "a trigger another tab's target uses was removed, or the tab was not named");
            // Undo of its adding: the rest goes back, it stays
            refused.clear();
            okay &= Check(here.restoreTargets(before) && here.count() == 2 && idAt(1) == usedId &&
                                  usedThere() == usedId && refused.size() == 1,
                          "Undo removed the trigger another tab's target uses");
            // the tab's own target, not used elsewhere: as before
            okay &= Check(here.selectTarget(1) || here.selectedIndex() == 1, "the trigger was not chosen");
            okay &= Check(here.removeTarget(0) && here.count() == 1, "an unused trigger could not be removed");
            okay &= Check(a.addTrigger(kind, QVector3D(7.0F, 8.0F, 9.0F)) == 1, "a trigger was not added again");
            // the other tab on another target: it may go
            b.setEvaluationTargetId(QString::fromLatin1(forevertas::kVelocityEvaluationId));
            refused.clear();
            okay &= Check(here.removeTarget(0) && refused.isEmpty(),
                          "a trigger no target uses any more could not be removed");
            okay &= Check(a.addTrigger(kind, QVector3D(1.0F, 1.0F, 1.0F)) == 1, "a trigger was not added again");
            WaitUntil([&] { return there.count() == 2; }, 2000);
            there.selectTarget(1);
            b.setEvaluationTargetId(QString::fromLatin1(targetId));
            okay &= Check(!here.removeTarget(1), "a trigger another tab's target uses was removed");
        }
        // that tab closed
        okay &= Check(here.removeTarget(1) && here.count() == 1, "a closed tab still kept its trigger");
        // a tab closed while its work goes on (a map loading, a search stopping)
        okay &= Check(a.addTrigger(kind, QVector3D(2.0F, 2.0F, 2.0F)) == 1, "a trigger was not added again");
        SetupStore setupC;
        Tas tasC(Tas::NewId());
        tasC.setMap(QStringLiteral("/c.Replay.Gbx"), key, QStringLiteral("Map"));
        SearchController c(&setupC, &tasC);
        c.setTab(QStringLiteral("c"), QStringLiteral("Third"));
        auto &closing = *modelOf(c);
        WaitUntil([&] { return closing.count() == 2; }, 2000);
        c.setEvaluationTargetId(QString::fromLatin1(targetId));
        closing.selectTarget(1);
        okay &= Check(closing.count() == 2 && !here.removeTarget(1), "a trigger an open tab's target uses was removed");
        c.leaveTab();
        okay &= Check(here.removeTarget(1) && here.count() == 1, "a tab that is closing still kept its trigger");
    };
    check(forevertas::kVolumeEntryEvaluationId, QStringLiteral("box"),
          forevertas::ConditionTrigger::Kind::Box, [](SearchController &c) { return c.cuboidTargets(); });
    check(forevertas::kCustomVolumeEntryEvaluationId, QStringLiteral("shape"),
          forevertas::ConditionTrigger::Kind::Shape, [](SearchController &c) { return c.customVolumeTargets(); });
    check(forevertas::kPoseTargetEvaluationId, QStringLiteral("pose"),
          forevertas::ConditionTrigger::Kind::Pose, [](SearchController &c) { return c.poseTargets(); });
    ClearSettings();
    return okay;
}

// An outline being drawn stays its shape's: another row, a new trigger or a
// new target do not move it to another shape.
bool TestDrawingStaysOnItsShape() {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    controller.setEvaluationTargetId(QString::fromLatin1(forevertas::kCustomVolumeEntryEvaluationId));
    CustomVolumeTargetModel &shapes = *controller.customVolumeTargets();
    bool okay = Check(controller.addTrigger(QStringLiteral("shape"), QVector3D(50.0F, 0.0F, 50.0F)) == 1 &&
                              controller.addTrigger(QStringLiteral("box"), QVector3D()) == 1,
                      "the triggers were not added");
    const auto polygon = [&](int index) {
        return shapes.targets().at(index).toMap().value(QStringLiteral("polygon")).toString();
    };
    const QString first = polygon(0);
    const QString second = polygon(1);
    controller.editTrigger(QStringLiteral("shape"), 0);
    controller.beginCustomVolumeDrawing();
    okay &= Check(controller.customVolumeDrawing() && shapes.addVertexWorld(1.0, 0.0, 1.0),
                  "the outline did not start");
    controller.editTrigger(QStringLiteral("shape"), 1);
    controller.editTrigger(QStringLiteral("box"), 0);
    okay &= Check(!shapes.editTarget(1) && controller.addTrigger(QStringLiteral("box"), QVector3D()) == -1 &&
                          controller.customVolumeDrawing() && shapes.editedIndex() == 0 &&
                          controller.editedTriggerKind() == QStringLiteral("shape"),
                  "another trigger became the edited one while an outline was drawn");
    controller.cancelCustomVolumeDrawing();
    okay &= Check(polygon(0) == first && polygon(1) == second, "a cancelled outline changed a shape");
    // a target chosen meanwhile is followed once the outline is done
    controller.editTargetTrigger(true);
    controller.beginCustomVolumeDrawing();
    controller.setEvaluationTargetId(QString::fromLatin1(forevertas::kVolumeEntryEvaluationId));
    okay &= Check(shapes.addVertexWorld(0.0, 0.0, 0.0) && shapes.addVertexWorld(4.0, 0.0, 0.0) &&
                          shapes.addVertexWorld(0.0, 0.0, 4.0) &&
                          controller.editedTriggerKind() == QStringLiteral("shape"),
                  "the outline ended with the change of target");
    controller.finishCustomVolumeDrawing();
    okay &= Check(!controller.customVolumeDrawing() && polygon(0) != first && polygon(1) == second &&
                          controller.editedTriggerKind() == QStringLiteral("box"),
                  "the finished outline is not its shape's, or Edit did not go to the new target");
    controller.editTrigger(QStringLiteral("shape"), 1);
    okay &= Check(shapes.editedIndex() == 1, "a shape could not be edited after the outline");
    ClearSettings();
    return okay;
}

// With the Target panel's Edit on, the edited trigger is the target's: also
// after another one is removed.
bool TestEditedTriggerFollowsTargetAfterRemoval() {
    bool okay = true;
    const auto check = [&okay](const char *targetId, const auto &modelOf, const auto &add, const char *message) {
        ClearSettings();
        SearchController controller(&Setup(), &TestTas());
        controller.setEvaluationTargetId(QString::fromLatin1(targetId));
        auto &model = *modelOf(controller);
        for (int index = 1; index < 4; ++index) okay &= Check(add(model) == index, "a trigger was not added");
        model.selectTarget(3);
        controller.editTargetTrigger(true);
        okay &= Check(model.editedIndex() == 3, "Edit did not take the target's trigger");
        okay &= Check(model.removeTarget(0) && model.selectedIndex() == 2 && model.editedIndex() == 2, message);
        // without Edit: the one edited stays the one edited
        controller.editTargetTrigger(false);
        model.editTarget(1);
        okay &= Check(model.removeTarget(0) && model.selectedIndex() == 1 && model.editedIndex() == 0,
                      "removing a trigger changed which one is edited");
    };
    check(forevertas::kVolumeEntryEvaluationId, [](SearchController &c) { return c.cuboidTargets(); },
          [](CuboidTargetModel &model) { return model.addTarget(1.0, 2.0, 3.0); },
          "removing a box left Edit on a box that is not the target's");
    check(forevertas::kCustomVolumeEntryEvaluationId, [](SearchController &c) { return c.customVolumeTargets(); },
          [](CustomVolumeTargetModel &model) { return model.addTarget(QStringLiteral("xz"), 1.0, 2.0, 3.0); },
          "removing a shape left Edit on a shape that is not the target's");
    check(forevertas::kPoseTargetEvaluationId, [](SearchController &c) { return c.poseTargets(); },
          [](PoseTargetModel &model) { return model.addTarget(1.0, 2.0, 3.0, QQuaternion()); },
          "removing a pose left Edit on a pose that is not the target's");
    ClearSettings();
    return okay;
}

// A settings code's box never changes the map's box of that name: a
// different one comes in under the next free name, the same one is used.
bool TestPastedTriggerNeverOverwrites() {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    CuboidTargetModel *const boxes = controller.cuboidTargets();
    boxes->setName(0, QStringLiteral("Box 1"));
    boxes->setCenterComponent(0, QStringLiteral("x"), QStringLiteral("1"));
    forevertas::share::ShareSettings code;
    code.target = forevertas::OptionConfiguration{
            "volume-entry-time",
            {{"centerX", "5"}, {"centerY", "5"}, {"centerZ", "5"}, {"sizeX", "2"}, {"sizeY", "2"}, {"sizeZ", "2"},
             {"measure", "time"}}};
    code.targetShapeName = "Box 1";
    controller.applyShareSettings(code);
    const auto box = [&](int index) { return boxes->targets().at(index).toMap(); };
    bool okay = Check(boxes->count() == 2 && box(0).value(QStringLiteral("centerX")).toString() == QStringLiteral("1") &&
                              box(1).value(QStringLiteral("name")).toString() == QStringLiteral("Box 1 2") &&
                              boxes->selectedIndex() == 1 &&
                              box(1).value(QStringLiteral("centerX")).toString() == QStringLiteral("5"),
                      "a pasted box changed the map's box of its name, or did not come in under a free name");
    controller.applyShareSettings(code);
    okay &= Check(boxes->count() == 2, "the same pasted box came in twice");
    code.target->settings["centerX"] = "1";
    code.target->settings["centerY"] = box(0).value(QStringLiteral("centerY")).toString().toStdString();
    code.target->settings["centerZ"] = box(0).value(QStringLiteral("centerZ")).toString().toStdString();
    code.target->settings["sizeX"] = box(0).value(QStringLiteral("sizeX")).toString().toStdString();
    code.target->settings["sizeY"] = box(0).value(QStringLiteral("sizeY")).toString().toStdString();
    code.target->settings["sizeZ"] = box(0).value(QStringLiteral("sizeZ")).toString().toStdString();
    controller.applyShareSettings(code);
    okay &= Check(boxes->count() == 2 && boxes->selectedIndex() == 0, "the map's same box was not the one used");
    // without a name (an older TAS together window's code): the same rules
    code.targetShapeName.clear();
    controller.applyShareSettings(code);
    okay &= Check(boxes->count() == 2 && boxes->selectedIndex() == 0, "a box without a name that is the selected one was not used");
    code.target->settings["centerX"] = "77";
    controller.applyShareSettings(code);
    okay &= Check(boxes->count() == 3 && boxes->selectedIndex() == 2 &&
                          box(0).value(QStringLiteral("centerX")).toString() == QStringLiteral("1") &&
                          box(1).value(QStringLiteral("centerX")).toString() == QStringLiteral("5") &&
                          box(2).value(QStringLiteral("centerX")).toString() == QStringLiteral("77"),
                  "a box without a name changed one of the map's");
    // settings without a place keep the tab's own
    code.target->settings = {{"measure", "time"}};
    controller.applyShareSettings(code);
    okay &= Check(boxes->count() == 3 && boxes->selectedIndex() == 2, "settings without a place changed the box");
    // no room for one more: the map's stay as they are
    while (boxes->addTarget(0.0, 0.0, 0.0) >= 0) {}
    const int full = boxes->count();
    code.target->settings = {{"centerX", "88"}, {"measure", "time"}};
    code.targetShapeName = "Box of someone";
    controller.applyShareSettings(code);
    okay &= Check(boxes->count() == full && box(2).value(QStringLiteral("centerX")).toString() == QStringLiteral("77"),
                  "a box there was no room for changed one of the map's");
    return okay;
}

// A box turned by its angles or by a rotation: kept, copied, undone, given to
// the target and the conditions, and in settings codes.
bool TestTurnedBox() {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    controller.setEvaluationTargetId(QStringLiteral("volume-entry-time"));
    CuboidTargetModel *const boxes = controller.cuboidTargets();
    const auto angles = [&](int index) {
        const QVariantMap box = boxes->targets().at(index).toMap();
        return QVector3D(box.value(QStringLiteral("yawDegrees")).toFloat(), box.value(QStringLiteral("pitchDegrees")).toFloat(),
                         box.value(QStringLiteral("rollDegrees")).toFloat());
    };
    boxes->setName(0, QStringLiteral("Box 1"));
    boxes->moveSelectedTo(1, 2, 3);
    bool okay = Check(boxes->setAngle(0, QStringLiteral("yaw"), QStringLiteral("30")) &&
                              boxes->setAngle(0, QStringLiteral("roll"), QStringLiteral("-190")) &&
                              angles(0) == QVector3D(30, 0, 170),
                      "a box's typed angles were not kept, from -180 to 180");
    okay &= Check(!boxes->setAngle(0, QStringLiteral("yaw"), QStringLiteral("nan")) &&
                          !boxes->setAngle(0, QStringLiteral("x"), QStringLiteral("5")) &&
                          !boxes->rotateSelectedTo(QQuaternion(0, 0, 0, 0)) && angles(0) == QVector3D(30, 0, 170),
                  "a box took an angle that is none");
    // each step of 15 degrees comes back as typed, straight up included
    for (int yaw = -165; yaw <= 180; yaw += 15) {
        for (int pitch = -90; pitch <= 90; pitch += 15) {
            boxes->rotateSelectedTo(QQuaternion::fromEulerAngles(pitch, yaw, 0));
            if (angles(0) != QVector3D(yaw, pitch, 0)) {
                std::cerr << "yaw " << yaw << " pitch " << pitch << " became " << angles(0).x() << ' ' << angles(0).y() << ' '
                          << angles(0).z() << '\n';
                okay = Check(false, "a box turned in steps has crooked angles");
            }
        }
    }
    const QQuaternion turned = QQuaternion::fromEulerAngles(20, 40, 60);
    boxes->rotateSelectedTo(turned);
    okay &= Check(angles(0) == QVector3D(40, 20, 60) &&
                          std::abs(QQuaternion::dotProduct(boxes->editedTarget().value(QStringLiteral("rotation")).value<QQuaternion>(),
                                                           turned)) > 0.99999F,
                  "a box turned by a rotation has the wrong angles");
    okay &= Check(controller.evaluationTargetSettings().value(QStringLiteral("pitchDegrees")).toString() == QStringLiteral("20"),
                  "the target did not get the box's angles");
    const forevertas::ConditionTriggers triggers = controller.conditionTriggers();
    okay &= Check(triggers.front().yawDegrees == 40.0 && triggers.front().pitchDegrees == 20.0 && triggers.front().rollDegrees == 60.0,
                  "the conditions did not get the box's angles");
    controller.setEvaluationTargetSetting(QStringLiteral("rollDegrees"), QStringLiteral("10"));
    okay &= Check(angles(0) == QVector3D(40, 20, 10), "the target's angle did not reach its box");

    // as an undo puts it back
    const QVariantList before = boxes->targets();
    boxes->rotateSelectedTo(QQuaternion());
    okay &= Check(angles(0).isNull() && boxes->restoreTargets(before) && angles(0) == QVector3D(40, 20, 10),
                  "a box's angles were not restored");

    // a code's box: its angles come with it, and the map's box stays
    const forevertas::share::ShareSettings code = controller.shareSettings();
    boxes->setAngle(0, QStringLiteral("yaw"), QStringLiteral("0"));
    controller.applyShareSettings(code);
    okay &= Check(boxes->count() == 2 && angles(0) == QVector3D(0, 20, 10) && angles(1) == QVector3D(40, 20, 10),
                  "a code's turned box was taken for the map's, or lost its angles");
    // a code from before boxes could turn: a straight one
    forevertas::share::ShareSettings old = code;
    for (const char *key : {"yawDegrees", "pitchDegrees", "rollDegrees"}) old.target->settings.erase(key);
    controller.applyShareSettings(old);
    okay &= Check(boxes->count() == 3 && angles(2).isNull(), "an older code's straight box was taken for a turned one");

    // kept in the map's list
    const QString key = QStringLiteral("map-for-turned-box");
    forevertas::app::SetupStore tab;
    CuboidTargetModel saved(tab);
    saved.useMap(forevertas::app::MapTriggers::Store(key), {});
    saved.setAngle(0, QStringLiteral("pitch"), QStringLiteral("12.5"));
    saved.duplicateSelected();
    CuboidTargetModel reopened(tab);
    reopened.useMap(forevertas::app::MapTriggers::Store(key), {});
    const auto pitch = [&](int index) {
        return reopened.targets().at(index).toMap().value(QStringLiteral("pitchDegrees")).toString();
    };
    okay &= Check(reopened.count() == 2 && pitch(0) == QStringLiteral("12.5") && pitch(1) == QStringLiteral("12.5") &&
                          forevertas::app::MapTriggers::ForConditions(key).front().pitchDegrees == 12.5,
                  "a turned box was not saved with its angles");
    return okay;
}

bool TestCuboidControllerSynchronization() {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    controller.setEvaluationTargetId(QStringLiteral("volume-entry-time"));
    CuboidTargetModel *const cuboids = controller.cuboidTargets();
    bool okay = Check(cuboids != nullptr && cuboids->count() == 1,
                      "controller did not expose its cuboid collection");
    const int second = cuboids->addTarget(7.0, 8.0, 9.0);
    // a new box is the one edited, not the target's until it is picked
    okay &= Check(cuboids->selectedIndex() == 0 && cuboids->editedIndex() == second,
                  "a new box became the target's before it was picked");
    cuboids->selectTarget(second);
    okay &= Check(second == 1 &&
                          controller.evaluationTargetSettings()
                                          .value(QStringLiteral("centerX"))
                                          .toString() ==
                                  QStringLiteral("7") &&
                          controller.evaluationTargetSettings()
                                          .value(QStringLiteral("sizeX"))
                                          .toString() ==
                                  QStringLiteral("10"),
                  "selected cuboid did not become the active search target");
    okay &= Check(cuboids->setSizeComponent(
                              second,
                              QStringLiteral("y"),
                              QStringLiteral("3.25")) &&
                          controller.evaluationTargetSettings()
                                          .value(QStringLiteral("sizeY"))
                                          .toString() ==
                                  QStringLiteral("3.25"),
                  "cuboid property edit did not update evaluation settings");
    controller.setEvaluationTargetSetting(
            QStringLiteral("centerZ"), QStringLiteral("12.5"));
    okay &= Check(cuboids->selectedTarget()
                                  .value(QStringLiteral("centerZ"))
                                  .toString() == QStringLiteral("12.5"),
                  "legacy setting edit did not update the selected cuboid");
    cuboids->selectTarget(0);
    okay &= Check(controller.evaluationTargetSettings()
                                  .value(QStringLiteral("centerX"))
                                  .toString() == QStringLiteral("0"),
                  "cuboid selection did not switch the active target");
    return okay;
}

bool TestCustomVolumeTargets() {
    ClearSettings();
    CustomVolumeTargetModel model(Setup());
    model.useMap(MapStore(), {});
    QObject *const initialGeometry =
            model.selectedTarget()
                    .value(QStringLiteral("geometry"))
                    .value<QObject *>();
    bool okay = Check(model.count() == 1 &&
                              model.selectedTarget()
                                      .value(QStringLiteral("valid"))
                                      .toBool(),
                      "custom volume model did not create a valid target");
    const QString originalPolygon =
            model.selectedTarget()
                    .value(QStringLiteral("polygon"))
                    .toString();
    okay &= Check(model.setPlane(0, QStringLiteral("xy")) &&
                          model.setDepth(0, QStringLiteral("7.5")) &&
                          model.setVertex(
                                  0,
                                  0,
                                  QStringLiteral("u"),
                                  QStringLiteral("-6")),
                  "custom volume property edits failed");
    const QString editedPolygon =
            model.selectedTarget()
                    .value(QStringLiteral("polygon"))
                    .toString();
    QObject *const editedGeometry =
            model.selectedTarget()
                    .value(QStringLiteral("geometry"))
                    .value<QObject *>();
    okay &= Check(editedPolygon != originalPolygon &&
                          initialGeometry != nullptr &&
                          editedGeometry != nullptr &&
                          editedGeometry != initialGeometry &&
                          model.selectedTarget()
                                          .value(QStringLiteral("depth"))
                                          .toString() ==
                                  QStringLiteral("7.5"),
                  "polygon and extrusion geometry did not update");
    okay &= Check(model.beginDrawing() && model.drawing() &&
                          model.selectedTarget()
                                          .value(QStringLiteral("vertexCount"))
                                          .toInt() == 0 &&
                          model.addVertexWorld(0.0, 0.0, 0.0) &&
                          model.addVertexWorld(4.0, 0.0, 0.0) &&
                          model.addVertexWorld(0.0, 4.0, 0.0) &&
                          model.finishDrawing() && !model.drawing() &&
                          model.setVertex(
                                  0,
                                  0,
                                  QStringLiteral("u"),
                                  QStringLiteral("1.23456789")),
                  "3D polygon drawing lifecycle failed");
    const QString drawnPolygon =
            model.selectedTarget()
                    .value(QStringLiteral("polygon"))
                    .toString();
    const QVariantMap displayedVertex =
            model.selectedTarget()
                    .value(QStringLiteral("vertices"))
                    .toList()
                    .front()
                    .toMap();
    okay &= Check(
            displayedVertex.value(QStringLiteral("u")).toString() ==
                    QStringLiteral("1.235"),
            "custom volume vertex properties were not display-formatted");
    okay &= Check(model.resizeDepthSelected(1.0) &&
                          model.selectedTarget()
                                          .value(QStringLiteral("polygon"))
                                          .toString() == drawnPolygon,
                  "extrusion editing changed the 2D polygon");
    okay &= Check(!model.setDepth(0, QStringLiteral("10000001")) &&
                          !model.translateSelected(
                                  10000001.0, 0.0, 0.0),
                  "custom volume accepted out-of-range geometry");
    okay &= Check(model.beginDrawing() &&
                          model.addVertexWorld(1.0, 1.0, 0.0),
                  "custom volume redraw did not start");
    model.cancelDrawing();
    okay &= Check(!model.drawing() &&
                          model.selectedTarget()
                                          .value(QStringLiteral("polygon"))
                                          .toString() == drawnPolygon,
                  "cancel drawing did not restore the polygon");
    okay &= Check(model.beginDrawing() &&
                          model.addVertexWorld(0.0, 0.0, 0.0) &&
                          model.addVertexWorld(4.0, 4.0, 0.0) &&
                          model.addVertexWorld(0.0, 4.0, 0.0) &&
                          model.addVertexWorld(4.0, 0.0, 0.0) &&
                          !model.finishDrawing() && model.drawing(),
                  "self-intersecting drawn polygon was accepted");
    model.cancelDrawing();
    okay &= Check(
            model.setOriginComponent(
                    0, QStringLiteral("x"), QStringLiteral("10000000")) &&
                    model.setOriginComponent(
                            0,
                            QStringLiteral("z"),
                            QStringLiteral("10000000")) &&
                    model.duplicateSelected() == 1 &&
                    std::abs(
                            model.selectedTarget()
                                    .value(QStringLiteral("origin"))
                                    .value<QVector3D>()
                                    .x()) <= 10000000.0F &&
                    std::abs(
                            model.selectedTarget()
                                    .value(QStringLiteral("origin"))
                                    .value<QVector3D>()
                                    .z()) <= 10000000.0F,
            "custom volume duplication exceeded coordinate limits");
    model.selectTarget(0);
    CustomVolumeTargetModel restored(Setup());
    restored.useMap(MapStore(), {});
    okay &= Check(restored.selectedTarget()
                                  .value(QStringLiteral("polygon"))
                                  .toString() == drawnPolygon,
                  "custom volume did not persist");
    MapStore().setValue(
            QStringLiteral("targets/customVolumes"),
            QByteArrayLiteral("{not valid json"));
    CustomVolumeTargetModel recovered(Setup());
    recovered.useMap(MapStore(), {});
    okay &= Check(recovered.count() == 1 &&
                          recovered.selectedTarget()
                                  .value(QStringLiteral("valid"))
                                  .toBool(),
                  "custom volume did not recover from corrupt persistence");

    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    controller.setEvaluationTargetId(
            QStringLiteral("custom-volume-entry-time"));
    CustomVolumeTargetModel *const targets =
            controller.customVolumeTargets();
    targets->setDepth(0, QStringLiteral("8"));
    okay &= Check(controller.evaluationTargetSettings()
                                  .value(QStringLiteral("depth"))
                                  .toString() == QStringLiteral("8"),
                  "custom volume did not synchronize with search settings");
    return okay;
}

bool TestPoseOrientationRoundTrip() {
    ClearSettings();
    PoseTargetModel model(Setup());
    model.useMap(MapStore(), {});
    const auto angleDifference = [](const QQuaternion &a, const QQuaternion &b) {
        const QQuaternion d = a.conjugated() * b;
        return 2.0 * std::atan2(d.vector().length(), std::abs(d.scalar())) *
                180.0 / 3.14159265358979323846;
    };
    const auto score = [](const QVariantMap &target, const QQuaternion &car) {
        auto settings = forevertas::DefaultPoseTargetOptionSettings();
        settings["rotationWeightPercent"] = "100";
        for (const char *name : {"yawDegrees", "pitchDegrees", "rollDegrees"}) {
            settings[name] = target.value(QString::fromLatin1(name)).toString().toStdString();
        }
        auto evaluator = forevertas::CreatePoseTargetEvaluator(settings, 10u);
        if (!evaluator) return -1.0;
        forevervalidator::experimental::PhysicsSandboxStateView state;
        state.timeMs = 1000u;
        state.car.rotationX = car.x();
        state.car.rotationY = car.y();
        state.car.rotationZ = car.z();
        state.car.rotationW = car.scalar();
        const auto hit = evaluator->CreateSession()->Observe(std::nullopt, state);
        return hit ? hit->score : -1.0;
    };

    bool okay = true;
    double worstDegrees = 0.0, worstScore = 0.0;
    for (const float pitch : {-120.0f, -90.1f, -90.0f, -89.8f, -89.999f, 0.0f,
                              89.8f, 89.999f, 90.0f, 90.02f, 90.1f, 120.0f}) {
        for (const float yaw : {-179.999f, 123.0f, 179.999f}) {
            const QQuaternion car = QQuaternion::fromEulerAngles(pitch, yaw, 72.0f).normalized();
            const int index = model.addTarget(0, 0, 0, car);
            if (!Check(index >= 0, "could not create orientation target from car")) return false;
            const auto pose = model.editedTarget();
            const QQuaternion displayed = pose.value(QStringLiteral("rotation")).value<QQuaternion>();
            const double degrees = angleDifference(car, displayed);
            const double value = score(pose, car);
            const QQuaternion negative(-car.scalar(), -car.x(), -car.y(), -car.z());
            const double oppositeSign = score(pose, negative);
            worstDegrees = std::max(worstDegrees, degrees);
            worstScore = std::max(worstScore, value);
            okay &= Check(degrees < 0.001, "copying the car snapped a near-vertical pose");
            okay &= Check(value >= 0.0 && value < 0.00002 && std::abs(value - oppositeSign) < 1e-10,
                          "the copied target scored its own orientation as wrong");
        }
    }

    const int first = model.addTarget(0, 0, 0, QQuaternion());
    if (!Check(first >= 0, "could not make editable pose")) return false;
    const auto copied = QQuaternion::fromEulerAngles(89.8f, 123.0f, 72.0f);
    okay &= Check(model.turnSelectedTo(copied) && angleDifference(copied,
                  model.editedTarget().value(QStringLiteral("rotation")).value<QQuaternion>()) < 0.001,
                  "Rotation from Car lost the near-pole orientation");
    const int native = model.addTarget(0, 0, 0, QQuaternion());
    if (!Check(native >= 0, "could not make a second editable pose")) return false;
    (void)model.setRotationComponent(native, QStringLiteral("yaw"), QStringLiteral("123"));
    (void)model.setRotationComponent(native, QStringLiteral("pitch"), QStringLiteral("110"));
    (void)model.setRotationComponent(native, QStringLiteral("roll"), QStringLiteral("72"));
    const QVariantMap before = model.editedTarget();
    okay &= Check(model.moveSelectedPositionTo(1, 2, 3), "could not copy the position by itself");
    const QVariantMap after = model.editedTarget();
    for (const char *axis : {"yawDegrees", "pitchDegrees", "rollDegrees"})
        okay &= Check(before.value(QString::fromLatin1(axis)) == after.value(QString::fromLatin1(axis)),
                      "copying position alone rewrote the chosen rotation angles");

    std::cout << "Pose model worst orientation error " << worstDegrees
              << " deg; worst self-score " << worstScore << " rad (36 poses)\n";
    return okay;
}

bool TestPoseTargets() {
    ClearSettings();
    PoseTargetModel model(Setup());
    model.useMap(MapStore(), {});
    bool okay = Check(
            model.count() == 1 &&
                    model.selectedTarget()
                                    .value(QStringLiteral("name"))
                                    .toString() ==
                            QStringLiteral("Pose 1"),
            "pose target model did not create its default target");
    okay &= Check(
            model.setPositionComponent(
                    0, QStringLiteral("x"), QStringLiteral("12.5")) &&
                    model.setPositionComponent(
                            0, QStringLiteral("y"), QStringLiteral("3")) &&
                    model.setPositionComponent(
                            0, QStringLiteral("z"), QStringLiteral("-4")) &&
                    model.setRotationComponent(
                            0, QStringLiteral("yaw"), QStringLiteral("90")) &&
                    model.setRotationComponent(
                            0,
                            QStringLiteral("pitch"),
                            QStringLiteral("-20")) &&
                    model.setRotationComponent(
                            0,
                            QStringLiteral("roll"),
                            QStringLiteral("45")),
            "pose target property edits failed");
    const QQuaternion expected = QQuaternion::fromEulerAngles(
            -20.0F, 90.0F, 45.0F);
    const QQuaternion actual = model.selectedTarget()
                                       .value(QStringLiteral("rotation"))
                                       .value<QQuaternion>();
    okay &= Check(
            std::abs(QQuaternion::dotProduct(
                    expected.normalized(), actual.normalized())) > 0.9999F,
            "pose target Euler properties produced the wrong orientation");
    okay &= Check(
            model.translateSelected(1.0, 0.0, 0.0) &&
                    model.rotateSelected(QStringLiteral("yaw"), 300.0) &&
                    model.selectedTarget()
                                    .value(QStringLiteral("yawDegrees"))
                                    .toString() ==
                            QStringLiteral("30"),
            "pose target direct manipulation failed");
    const QVariantMap edited = model.selectedTarget();
    okay &= Check(
            model.duplicateSelected() == 1 &&
                    model.editedTarget()
                                    .value(QStringLiteral("name"))
                                    .toString() ==
                            QStringLiteral("Pose 2") &&
                    model.selectedIndex() == 0 && model.selectTarget(1) && model.selectTarget(0),
            "pose target list operations failed");
    PoseTargetModel restored(Setup());
    restored.useMap(MapStore(), {});
    okay &= Check(
            restored.selectedTarget()
                            .value(QStringLiteral("position"))
                            .value<QVector3D>() ==
                    edited.value(QStringLiteral("position"))
                            .value<QVector3D>() &&
                    restored.selectedTarget()
                                    .value(QStringLiteral("yawDegrees"))
                                    .toString() ==
                            QStringLiteral("30"),
            "pose targets did not persist");
    model.setEditingEnabled(false);
    okay &= Check(
            !model.translateSelected(1.0, 0.0, 0.0) &&
                    !model.rotateSelected(QStringLiteral("yaw"), 1.0) &&
                    !model.selectTarget(1) &&
                    !model.setPositionComponent(
                            0,
                            QStringLiteral("x"),
                            QStringLiteral("10000001")),
            "pose target editing lock or bounds were bypassed");
    model.setEditingEnabled(true);
    const QVariantMap lockedTarget = model.selectedTarget();
    okay &= Check(
            !model.setPositionComponent(
                    0, QStringLiteral("x"), QStringLiteral("nan")) &&
                    !model.setPositionComponent(
                            0,
                            QStringLiteral("z"),
                            QStringLiteral("10000001")) &&
                    !model.setRotationComponent(
                            0, QStringLiteral("spin"), QStringLiteral("5")) &&
                    !model.setRotationComponent(
                            0,
                            QStringLiteral("yaw"),
                            QStringLiteral("-10000001")) &&
                    !model.translateSelected(
                            std::numeric_limits<double>::infinity(),
                            0.0,
                            0.0) &&
                    !model.rotateSelected(
                            QStringLiteral("pitch"),
                            std::numeric_limits<double>::quiet_NaN()) &&
                    model.addTarget(
                            0.0,
                            0.0,
                            0.0,
                            QQuaternion(
                                    std::numeric_limits<float>::max(),
                                    std::numeric_limits<float>::max(),
                                    0.0F,
                                    0.0F)) == -1 &&
                    model.addTarget(
                            0.0,
                            0.0,
                            0.0,
                            QQuaternion(0.0F, 0.0F, 0.0F, 0.0F)) == -1 &&
                    !model.setName(0, QStringLiteral("   ")) &&
                    !model.removeTarget(99) &&
                    model.selectedTarget() == lockedTarget,
            "invalid pose target edits changed model state");
    okay &= Check(
            model.removeTarget(1) &&
                    model.count() == 1 &&
                    !model.removeTarget(0),
            "pose target removal did not preserve a usable final target");

    MapStore().setValue(
            QStringLiteral("targets/poses"),
            QByteArrayLiteral(
                    "{\"version\":2,\"selectedId\":\"missing\","
                    "\"targets\":[{\"id\":\"\",\"name\":\"Broken\","
                    "\"position\":[0,0,0],\"rotation\":[0,0,0]},"
                    "{\"id\":\"valid\",\"name\":\"Recovered\","
                    "\"position\":[1,2,3],\"rotation\":[450,-540,720]},"
                    "{\"id\":\"valid\",\"name\":\"Duplicate\","
                    "\"position\":[4,5,6],\"rotation\":[0,0,0]}]}"));
    PoseTargetModel recovered(Setup());
    recovered.useMap(MapStore(), {});
    okay &= Check(
            recovered.count() == 1 &&
                    recovered.selectedIndex() == 0 &&
                    recovered.selectedTarget()
                                    .value(QStringLiteral("name"))
                                    .toString() ==
                            QStringLiteral("Recovered") &&
                    recovered.selectedTarget()
                                    .value(QStringLiteral("yawDegrees"))
                                    .toString() ==
                            QStringLiteral("90") &&
                    recovered.selectedTarget()
                                    .value(QStringLiteral("pitchDegrees"))
                                    .toString() ==
                            QStringLiteral("-180") &&
                    recovered.selectedTarget()
                                    .value(QStringLiteral("rollDegrees"))
                                    .toString() ==
                            QStringLiteral("0"),
            "pose target persistence did not reject or normalize bad data");

    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    controller.setEvaluationTargetId(QStringLiteral("pose-target"));
    PoseTargetModel *const targets = controller.poseTargets();
    targets->setPositionComponent(
            0, QStringLiteral("x"), QStringLiteral("18"));
    targets->setRotationComponent(
            0, QStringLiteral("yaw"), QStringLiteral("75"));
    okay &= Check(
            controller.evaluationTargetSettings()
                            .value(QStringLiteral("x"))
                            .toString() == QStringLiteral("18") &&
                    controller.evaluationTargetSettings()
                                    .value(QStringLiteral("yawDegrees"))
                                    .toString() ==
                            QStringLiteral("75"),
            "selected pose target did not synchronize search settings");
    controller.setEvaluationTargetSetting(
            QStringLiteral("rollDegrees"), QStringLiteral("-35"));
    okay &= Check(
            targets->selectedTarget()
                            .value(QStringLiteral("rollDegrees"))
                                    .toString() == QStringLiteral("-35"),
            "pose search setting did not synchronize the selected target");
    const int alternateIndex = targets->addTarget(
            -8.0,
            4.0,
            6.0,
            QQuaternion::fromEulerAngles(15.0F, 25.0F, 35.0F));
    targets->selectTarget(alternateIndex);  // (picked for the target)
    okay &= Check(
            alternateIndex == 1 &&
                    controller.evaluationTargetSettings()
                                    .value(QStringLiteral("x"))
                                    .toString() ==
                            QStringLiteral("-8") &&
                    std::abs(
                            controller.evaluationTargetSettings()
                                            .value(
                                                    QStringLiteral(
                                                            "yawDegrees"))
                                            .toDouble() -
                            25.0) < 0.001 &&
                    targets->selectTarget(0) &&
                    controller.evaluationTargetSettings()
                                    .value(QStringLiteral("x"))
                                    .toString() ==
                            QStringLiteral("18") &&
                    controller.evaluationTargetSettings()
                                    .value(QStringLiteral("rollDegrees"))
                                    .toString() ==
                            QStringLiteral("-35"),
            "pose target selection did not switch the brute-force goal");
    return okay;
}

QVariantMap Pass(const SearchController &controller, int index) {
    return controller.modifierPasses().at(index).toMap();
}

QString PassId(const SearchController &controller, int index) {
    return Pass(controller, index).value(QStringLiteral("id")).toString();
}

QVariantMap PassSettings(const SearchController &controller, int index) {
    return Pass(controller, index)
            .value(QStringLiteral("settings"))
            .toMap();
}

void SetValidPaths(SearchController &controller,
                   const QString &packsDirectory,
                   const QString &replayPath) {
    Prefs().setPacksDirectory(packsDirectory);
    controller.setReplayPath(replayPath);
}

bool TestScenarioInputExtractionAvailability(
        const QString &packsDirectory,
        const QString &replayPath) {
    const QString challengePath = QDir(packsDirectory).filePath(
            QStringLiteral("map.Challenge.Gbx"));
    QFile challenge(challengePath);
    if (!challenge.open(QIODevice::WriteOnly)) {
        return Check(false, "failed to create challenge path fixture");
    }
    challenge.write("test");
    challenge.close();

    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    SetValidPaths(controller, packsDirectory, replayPath);
    bool okay = Check(controller.canExtractReplayInputs(),
                      "replay did not offer explicit input extraction");
    controller.setReplayPath(challengePath);
    okay &= Check(!controller.canExtractReplayInputs(),
                  "standalone challenge offered replay input extraction");
    return okay;
}

bool TestUserTimelineConfigurationBoundary() {
    ClearSettings();
    forevertas::app::SearchConfigurationModel configuration(Setup());
    bool okay = Check(
            configuration.setModifierPassId(
                    0, QStringLiteral("smooth-steering")),
            "failed to select a duration-bearing modifier");
    okay &= Check(configuration.setModifierPassSetting(
                              0,
                              QStringLiteral("minTimeMs"),
                              QStringLiteral("0")) &&
                          configuration.setModifierPassSetting(
                                  0,
                                  QStringLiteral("maxTimeMs"),
                                  QStringLiteral("20")) &&
                          configuration.setModifierPassSetting(
                                  0,
                                  QStringLiteral("radiusMs"),
                                  QStringLiteral("210")),
                  "failed to configure user timeline modifier values");
    okay &= Check(configuration.setEvaluationTargetSetting(
                              QStringLiteral("minTimeMs"),
                              QStringLiteral("0")) &&
                          configuration.setEvaluationTargetSetting(
                                  QStringLiteral("maxTimeMs"),
                                  QStringLiteral("20")),
                  "failed to configure user timeline evaluation values");

    const auto validated = configuration.validate(
            10u, forevertas::kDefaultSimulationHorizonMs);
    okay &= Check(validated.configuration.has_value() &&
                          validated.error.isEmpty(),
                  "zero-based user timeline settings did not validate");
    if (!validated.configuration) return false;

    const QVariantMap userModifier =
            configuration.modifierPasses().front().toMap()
                    .value(QStringLiteral("settings"))
                    .toMap();
    const QVariantMap userEvaluation =
            configuration.evaluationTargetSettings();
    const forevertas::OptionSettings &configuredModifier =
            validated.configuration->modifiers.front().settings;
    const forevertas::OptionSettings &configuredEvaluation =
            validated.configuration->evaluationTarget.settings;
    okay &= Check(userModifier.value(QStringLiteral("minTimeMs")).toString() ==
                                  QStringLiteral("0") &&
                          userModifier.value(QStringLiteral("maxTimeMs"))
                                          .toString() ==
                                  QStringLiteral("20") &&
                          userModifier.value(QStringLiteral("radiusMs"))
                                          .toString() ==
                                  QStringLiteral("210") &&
                          userEvaluation.value(QStringLiteral("minTimeMs"))
                                          .toString() ==
                                  QStringLiteral("0") &&
                          userEvaluation.value(QStringLiteral("maxTimeMs"))
                                          .toString() ==
                                  QStringLiteral("20"),
                  "validation rewrote persisted user timeline values");
    okay &= Check(configuredModifier.at("minTimeMs") == "0" &&
                          configuredModifier.at("maxTimeMs") == "20" &&
                          configuredModifier.at("radiusMs") == "210" &&
                          configuredEvaluation.at("minTimeMs") == "0" &&
                          configuredEvaluation.at("maxTimeMs") == "20",
                  "validated configuration did not preserve user timeline values");

    const auto *const modifierRegistration = forevertas::FindModifier(
            validated.configuration->modifiers.front().id);
    const auto *const evaluationRegistration =
            forevertas::FindEvaluationTarget(
                    validated.configuration->evaluationTarget.id);
    okay &= Check(modifierRegistration != nullptr &&
                          evaluationRegistration != nullptr,
                  "validated configuration referenced an unknown component");
    if (modifierRegistration == nullptr || evaluationRegistration == nullptr) {
        return false;
    }
    const std::unique_ptr<forevertas::InputMutator> modifier =
            modifierRegistration->create(configuredModifier, 10u);
    const std::unique_ptr<forevertas::IterationEvaluator> evaluator =
            evaluationRegistration->create(configuredEvaluation, 10u);
    const forevertas::EvaluationPlan plan = evaluator->Plan(
            1000, modifier->EarliestMutationTimeMs(), 10u);
    okay &= Check(modifier->EarliestMutationTimeMs() == 10 &&
                          plan.startTimeMs == 10 && plan.endTimeMs == 20,
                  "registry did not limit the one-tick offset to input "
                  "settings");
    return okay;
}

bool TestRegistryAndValidation(const QString &packsDirectory,
                               const QString &replayPath) {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    SetValidPaths(controller, packsDirectory, replayPath);

    bool okay = Check(controller.canStart(),
                      "valid defaults and paths did not enable Start");
    okay &= Check(controller.baseInputScript().isEmpty() &&
                          controller.baseInputScriptError().isEmpty(),
                  "empty base input script was not valid by default");
    controller.setBaseInputScript(
            QStringLiteral("0.00 press up\n0.20 steer 32768"));
    okay &= Check(controller.canStart() &&
                          controller.baseInputScriptError().isEmpty(),
                  "valid base input script disabled Start");
    controller.setBaseInputScript(QStringLiteral("0.001 press up"));
    okay &= Check(!controller.canStart() &&
                          controller.baseInputScriptError().contains(
                                  QStringLiteral("Line 1")),
                  "invalid base input script did not disable Start");
    okay &= Check(controller.canUndoBaseInputScript() &&
                          controller.undoBaseInputScript() &&
                          controller.baseInputScript() ==
                                  QStringLiteral(
                                          "0.00 press up\n0.20 steer 32768") &&
                          controller.baseInputScriptError().isEmpty(),
                  "script undo did not restore a non-manual replacement");
    controller.setBaseInputScript(QStringLiteral("0.001 press up"));
    controller.setBaseInputScript({});
    okay &= Check(controller.canStart(),
                  "empty base input script did not restore Start");
    // a new tab: the graphics cards that can search, or else the CPU (Optimized)
    const QVariantList devices = controller.searchDevices();
    okay &= Check(!devices.isEmpty() && devices.front().toMap().value("id") == QStringLiteral("cpu") &&
                          !devices.front().toMap().value("name").toString().isEmpty() &&
                          devices.front().toMap().value("summary").toString().contains(QStringLiteral("thread")),
                  "the CPU was not the first device, with its name and threads");
    okay &= Check(Prefs().cudaAvailable() || Prefs().hipAvailable()
                          ? !controller.searchDeviceIds().contains(QStringLiteral("cpu"))
                          : controller.searchDeviceIds().startsWith(QStringLiteral("cpu")) && !controller.cpuReference(),
                  "a new tab did not search on its graphics cards, or else on the CPU");
    okay &= Check(controller.simulationHorizonMs() ==
                          QStringLiteral("6000"),
                  "Simulation horizon did not default to 6000 ms");
    okay &= Check(controller.previewExtentMs() == QStringLiteral("6000"),
                  "Preview extent did not start at the search end");
    // after the base's last input by default: 3 s, changed, following the base
    const QString baseBefore = controller.baseInputScript();
    controller.setBaseInputScript(QStringLiteral("0.00 press up\n1.20 steer 100\n"));
    okay &= Check(controller.previewExtentAfterInputs() && controller.previewEndMs() == 4200,
                  "the preview did not end 3 s after the base's last input");
    controller.setPreviewExtentAfterMs(QStringLiteral("500"));
    controller.setBaseInputScript(QStringLiteral("0.00 press up\n2.00 steer 100\n"));
    okay &= Check(controller.previewEndMs() == 2500, "the preview end did not follow the base and its time after");
    controller.setBaseInputScript(baseBefore);
    controller.setPreviewExtentAfterMs(QStringLiteral("3000"));
    controller.setPreviewExtentMs(QStringLiteral("2500"));
    okay &= Check(!controller.previewExtentAfterInputs() && controller.previewEndMs() == 2500,
                  "a time set did not end the preview at it");
    {
        SearchController restored(&Setup(), &TestTas());
        okay &= Check(restored.previewExtentMs() == QStringLiteral("2500") && !restored.previewExtentAfterInputs() &&
                              restored.simulationHorizonMs() == QStringLiteral("6000"),
                      "Preview extent was not saved independently of the search end");
    }
    controller.setPreviewExtentAfterInputs(true);
    controller.setPreviewExtentMs(QStringLiteral("6000"));
    controller.setSimulationHorizonMs(QStringLiteral("5999"));
    okay &= Check(!controller.canStart() &&
                          controller.validationMessage().contains(
                                  QStringLiteral("search end must be")),
                  "unaligned Simulation horizon enabled Start");
    controller.setSimulationHorizonMs(QStringLiteral("6000"));
    controller.setModifierPassSetting(
            0, QStringLiteral("maxTimeMs"), QStringLiteral("6000"));
    okay &= Check(controller.canStart() &&
                          !controller.validationMessage().contains(
                                  QStringLiteral("maps to simulation time")),
                  "modifier time beyond the horizon was not silently clamped");
    controller.setModifierPassSetting(
            0, QStringLiteral("maxTimeMs"), QStringLiteral("4990"));
    controller.setSimulationHorizonMs(QStringLiteral("5000"));
    okay &= Check(!controller.canStart() &&
                          controller.validationMessage().contains(
                                  QStringLiteral("past the search end")),
                  "evaluation window beyond the Simulation horizon was accepted");
    okay &= Check(controller.applyValidationFix() && controller.canStart() && controller.validationFix().isEmpty() &&
                          controller.simulationHorizonMs() ==
                                  controller.evaluationTargetSettings().value(QStringLiteral("maxTimeMs")).toString(),
                  "the target's end past the search end was not fixed by extending the search end to it");
    okay &= Check(!controller.applyValidationFix(), "a setup without a warning had a fix");
    controller.setSimulationHorizonMs(QStringLiteral("6010"));
    okay &= Check(controller.canStart(),
                  "valid Simulation horizon did not enable Start");
    controller.setModifierPassSetting(
            0, QStringLiteral("maxTimeMs"), QStringLiteral("5990"));
    controller.setSimulationHorizonMs(QStringLiteral("6000"));
    controller.setConditionScript(QStringLiteral("iterations > 0"));
    okay &= Check(controller.canStart() &&
                          Setup().value(QStringLiteral(
                                  "search/conditionScript")) ==
                                  QStringLiteral("iterations > 0"),
                  "valid condition script was not accepted and persisted");
    controller.setConditionScript(QStringLiteral(
            "not_a_condition_variable = 1"));
    okay &= Check(!controller.canStart() &&
                          controller.validationMessage().contains(
                                  QStringLiteral("Condition line 1")),
                  "invalid condition script did not disable Start");
    controller.setConditionScript({});
    okay &= Check(controller.canStart(),
                  "clearing the condition script did not restore Start");
    // the backends of before, as devices
    controller.setSimulationBackendId(QStringLiteral("reference"));
    okay &= Check(controller.searchDeviceIds().split(',').contains(QStringLiteral("cpu")) && controller.cpuReference() &&
                          controller.simulationBackendId() == QStringLiteral("reference") && controller.canStart(),
                  "the Reference backend was not the CPU with Reference physics");
    controller.setCpuReference(false);
    okay &= Check(controller.simulationBackendId() == QStringLiteral("multi-threaded-cpu") ||
                          controller.simulationBackendId() == QStringLiteral("optimized-cpu"),
                  "the CPU with Optimized physics was not an optimized CPU backend");
    // no device ticked: no search
    controller.setDeviceUsed(QStringLiteral("cpu"), false);
    controller.setDeviceUsed(QStringLiteral("cuda"), false);
    controller.setDeviceUsed(QStringLiteral("hip"), false);
    okay &= Check(!controller.canStart() && controller.validationMessage().contains(QStringLiteral("Tick a device")),
                  "a tab with no device ticked could start");
    controller.setDeviceUsed(QStringLiteral("cpu"), true);
    okay &= Check(controller.canStart() &&
                          Setup().value(QStringLiteral("physics/devices")).toString().contains(QStringLiteral("cpu")),
                  "ticking the CPU again did not restore Start, or was not saved");
    okay &= Check(
            Prefs().cpuWorkerCount() ==
                    QString::number(forevertas::DefaultCpuWorkerCount()),
            "unexpected default CPU worker count");
#if FOREVERVALIDATOR_HAS_CUDA
    okay &= Check(HasDevice(controller, QStringLiteral("cuda")), "the NVIDIA card was not a device");
    const forevervalidator::CudaBackendDiagnostics cudaDiagnostics =
            forevervalidator::QueryCudaBackendDiagnostics();
    okay &= Check(Prefs().cudaAvailable() == cudaDiagnostics.IsReady() &&
                          !Prefs().cudaStatusText().isEmpty(),
                  "CUDA compatibility status did not match runtime diagnostics");
#endif
#if FOREVERVALIDATOR_HAS_HIP
    const auto hipDiagnostics = forevervalidator::QueryHipBackendDiagnostics();
    okay &= Check(HasDevice(controller, QStringLiteral("hip")), "the AMD card was not a device");
    okay &= Check(Prefs().hipAvailable() == hipDiagnostics.IsReady() &&
                          !Prefs().hipStatusText().isEmpty(),
                  "HIP status did not match its own runtime diagnostics");
    okay &= Check(Prefs().hipParallelSampleCount() ==
                          QString::number(forevertas::kDefaultCudaParallelSampleCount) &&
                          Prefs().hipCalibrationEnabled(),
                  "unexpected default HIP batching settings");
#endif
    okay &= Check(Prefs().cudaParallelSampleCount() ==
                          QString::number(
                                  forevertas::kDefaultCudaParallelSampleCount),
                  "unexpected default CUDA parallel sample count");
    okay &= Check(Prefs().cudaCalibrationEnabled(),
                  "CUDA calibration was not on by default");
    okay &= Check(controller.searchAlgorithmOptions().size() == 3,
                  "unexpected search algorithm count");
    okay &= Check(
            controller.searchAlgorithmSettings()
                            .value(QStringLiteral("autoPromoteBest"))
                            .toString() == QStringLiteral("true"),
            "building on each new best is not on by default");
    okay &= Check(controller.modifierOptions().size() == 5,
                  "required modifier options were not exposed");
    okay &= Check(controller.evaluationTargetOptions().size() == 12 &&
                          HasOption(controller.evaluationTargetOptions(),
                                    QStringLiteral("time"),
                                    QStringLiteral("TimeEvaluationSettings.qml")),
                  "required evaluation targets were not exposed");
    okay &= Check(HasOption(
                          controller.evaluationTargetOptions(),
                          QStringLiteral("scripted-target"),
                          QStringLiteral("ScriptedTargetEvaluationSettings.qml")),
                  "custom scripted target metadata was not exposed");
    okay &= Check(
            HasOption(controller.modifierOptions(),
                      QStringLiteral("existing-event-perturbation"),
                      QStringLiteral("ExistingEventPerturbationSettings.qml")),
            "existing-event perturbation metadata was not exposed");
    okay &= Check(
            HasOption(controller.modifierOptions(),
                      QStringLiteral("smooth-steering"),
                      QStringLiteral("SmoothSteeringSettings.qml")),
            "smooth steering metadata was not exposed");
    okay &= Check(
            HasOption(controller.modifierOptions(),
                      QStringLiteral("input-insertion"),
                      QStringLiteral("InputInsertionSettings.qml")),
            "input insertion metadata was not exposed");
    okay &= Check(
            HasOption(controller.modifierOptions(),
                      QStringLiteral("input-deletion"),
                      QStringLiteral("InputDeletionSettings.qml")),
            "input deletion metadata was not exposed");
    okay &= Check(
            HasOption(controller.evaluationTargetOptions(),
                      QStringLiteral("precise-finish-time"),
                      QStringLiteral(
                              "PreciseFinishTimeEvaluationSettings.qml")),
            "precise finish target metadata was not exposed");
    okay &= Check(
            HasOption(controller.evaluationTargetOptions(),
                      QStringLiteral("volume-entry-time"),
                      QStringLiteral("VolumeEntryEvaluationSettings.qml")),
            "volume target metadata was not exposed");
    okay &= Check(
            HasOption(controller.evaluationTargetOptions(),
                      QStringLiteral("custom-volume-entry-time"),
                      QStringLiteral("VolumeEntryEvaluationSettings.qml")),
            "custom volume target metadata was not exposed");
    okay &= Check(
            HasOption(controller.evaluationTargetOptions(),
                      QStringLiteral("stunt-points"),
                      QStringLiteral("StuntPointsEvaluationSettings.qml")),
            "stunt points target metadata was not exposed");
    okay &= Check(controller.modifierPasses().size() == 1 &&
                          PassId(controller, 0) ==
                                  QStringLiteral("random-steering"),
                  "default modifier pass was incorrect");

    controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
    okay &= Check(controller.searchDeviceIds().split(',').contains(QStringLiteral("cpu")) && !controller.cpuReference() &&
                          controller.canStart(),
                  "CPU Optimized backend was not selectable");
    const auto previousTarget = controller.evaluationTargetId();
    const auto previousTargetSettings = controller.evaluationTargetSettings();
    controller.setEvaluationTargetId(QStringLiteral("checkpoint-time"));
    okay &= Check(controller.canStart() && HasOption(controller.evaluationTargetOptions(),
                          QStringLiteral("checkpoint-time"), QStringLiteral("CheckpointTimeEvaluationSettings.qml")),
                  "checkpoint-time target was unavailable on CPU");
    controller.setEvaluationTargetSetting("eventIndex", "18446744073709551615");
    okay &= Check(controller.canStart() && controller.evaluationTargetSettings().value("eventIndex").toString() ==
                  QStringLiteral("18446744073709551615"), "checkpoint event identity was rounded");
    controller.setEvaluationTargetSetting("lap", "0");
    okay &= Check(!controller.canStart(), "invalid checkpoint lap enabled Start");
    controller.setEvaluationTargetSetting("lap", "1");
    for (const auto &option : controller.searchDevices()) {
        const auto id = option.toMap().value("id").toString();
        if (id != "cuda" && id != "hip") continue;
        controller.setSimulationBackendId(id);
        okay &= Check(!controller.validationMessage().contains("Checkpoint time"),
                      "checkpoint target was rejected on CUDA/HIP");
    }
    controller.setEvaluationTargetId(QStringLiteral("custom-volume-entry-time"));
    for (const auto &option : controller.searchDevices()) {
        const auto id = option.toMap().value("id").toString();
        if (id != "cuda" && id != "hip") continue;
        controller.setSimulationBackendId(id);
        okay &= Check(!controller.validationMessage().contains("Custom volume targets"),
                      "custom volume target was rejected on CUDA/HIP");
    }
    controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
    controller.setEvaluationTargetId(previousTarget);
    for (auto setting = previousTargetSettings.begin(); setting != previousTargetSettings.end(); ++setting)
        controller.setEvaluationTargetSetting(setting.key(), setting.value().toString());
    controller.setSimulationBackendId(
            QStringLiteral("multi-threaded-cpu"));
    okay &= Check(controller.searchDeviceIds().split(',').contains(QStringLiteral("cpu")) && controller.canStart(),
                  "CPU Multi-threaded backend was not selectable");
    Prefs().setCpuWorkerCount(QStringLiteral("0"));
    okay &= Check(!controller.canStart(),
                  "zero CPU workers enabled Start");
    Prefs().setCpuWorkerCount(QStringLiteral("257"));
    okay &= Check(!controller.canStart(),
                  "excessive CPU workers enabled Start");
    Prefs().setCpuWorkerCount(QStringLiteral("2"));
    okay &= Check(controller.canStart(),
                  "valid CPU worker count did not enable Start");
    const auto oldCondition = controller.conditionScript();
    controller.setConditionScript(QStringLiteral("car.y > last_improvement.y"));
    if (!forevertas::release_search::kLastImprovementCar) {
        const auto notice = QString::fromLatin1(forevertas::release_search::kLastCarNotice);
        for (const auto *backend : {"multi-threaded-cpu", "reference", "optimized-cpu"}) {
            controller.setSimulationBackendId(QString::fromLatin1(backend));
            okay &= Check(!controller.canStart() && controller.releaseHoldNotice() == notice &&
                          controller.validationMessage() == notice &&
                          controller.conditionScript() == QLatin1String("car.y > last_improvement.y"),
                          "held condition was silently rewritten, did not show a notice, or allowed Start");
        }
    } else {
        for (const auto *backend : {"multi-threaded-cpu", "reference", "optimized-cpu"}) {
            const auto id = QString::fromLatin1(backend);
            Prefs().setCpuWorkerCount(QStringLiteral("1"));
            if (id == QLatin1String("multi-threaded-cpu")) Prefs().setCpuWorkerCount(QStringLiteral("2"));
            controller.setSimulationBackendId(id);
            okay &= Check(controller.simulationBackendId() == id && controller.canStart(),
                          "local CPU backend cannot use last_improvement.y");
            const auto strategy = controller.searchAlgorithmId();
            for (const auto *other : {"tree-search", "adaptive-escalation"}) {
                controller.setSearchAlgorithmId(QString::fromLatin1(other));
                okay &= Check(controller.searchAlgorithmId() == QLatin1String(other) && controller.canStart(),
                              "Tree or Adaptive cannot use last_improvement.y");
            }
            controller.setSearchAlgorithmId(strategy);
        }
#if FOREVERVALIDATOR_HAS_CUDA
        if (Prefs().cudaAvailable()) {
            controller.setSimulationBackendId(QStringLiteral("cuda"));
            okay &= Check(controller.canStart(), "local CUDA cannot use last_improvement.y");
        }
#endif
#if FOREVERVALIDATOR_HAS_HIP
        if (Prefs().hipAvailable()) {
            controller.setSimulationBackendId(QStringLiteral("hip"));
            okay &= Check(controller.canStart(), "local HIP cannot use last_improvement.y");
        }
#endif
        controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
    }
    controller.setConditionScript(oldCondition);
    Prefs().setCpuWorkerCount(QStringLiteral("2"));
#if FOREVERVALIDATOR_HAS_CUDA
    controller.setSimulationBackendId(QStringLiteral("cuda"));
    okay &= Check(controller.simulationBackendId() == QStringLiteral("cuda"),
                  "CUDA backend was not selectable");
    if (Prefs().cudaAvailable()) {
        okay &= Check(controller.canStart(),
                      "available CUDA backend did not enable Start");
        Prefs().setCudaCalibrationEnabled(false);
        Prefs().setCudaParallelSampleCount(QStringLiteral("0"));
        okay &= Check(!controller.canStart(),
                      "zero CUDA parallel samples enabled Start");
        Prefs().setCudaParallelSampleCount(QStringLiteral("8192"));
        okay &= Check(controller.canStart(),
                      "CUDA batch size above 4096 did not enable Start");
        Prefs().setCudaParallelSampleCount(QStringLiteral("4294967296"));
        okay &= Check(!controller.canStart(),
                      "unrepresentable CUDA parallel sample count enabled Start");
        Prefs().setCudaCalibrationEnabled(true);
        okay &= Check(Prefs().cudaCalibrationEnabled() &&
                              controller.canStart(),
                      "CUDA calibration depended on the manual sample count");
        Prefs().setCudaCalibrationEnabled(false);
        okay &= Check(!controller.canStart(),
                      "manual CUDA mode ignored its invalid sample count");
        Prefs().setCudaParallelSampleCount(QStringLiteral("512"));
        okay &= Check(controller.canStart(), "a valid manual CUDA count disabled Start");
    } else {
        // (what is wrong with the card stands at the device's own tick)
        okay &= Check(!controller.canStart() && !controller.validationMessage().isEmpty() &&
                              !Prefs().cudaStatusText().isEmpty(),
                      "unavailable CUDA backend did not expose its incompatibility");
    }
    controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
#endif
#if FOREVERVALIDATOR_HAS_HIP
    const QString savedCudaBatchForHip = Prefs().cudaParallelSampleCount();
    const bool savedCudaCalibrationForHip = Prefs().cudaCalibrationEnabled();
    controller.setSimulationBackendId(QStringLiteral("hip"));
    okay &= Check(controller.simulationBackendId() == QStringLiteral("hip"),
                  "HIP backend was not selectable");
    if (Prefs().hipAvailable()) {
        okay &= Check(controller.canStart(),
                      "available HIP backend did not enable Start");
        Prefs().setHipCalibrationEnabled(false);
        Prefs().setHipParallelSampleCount(QStringLiteral("0"));
        okay &= Check(!controller.canStart(), "zero HIP batch enabled Start");
        Prefs().setHipParallelSampleCount(QStringLiteral("8192"));
        okay &= Check(controller.canStart(), "valid HIP batch disabled Start");
        Prefs().setHipParallelSampleCount(QStringLiteral("4294967296"));
        okay &= Check(!controller.canStart(), "overflow HIP batch enabled Start");
        Prefs().setHipCalibrationEnabled(true);
        okay &= Check(controller.canStart(),
                      "HIP calibration depended on the manual batch size");
        Prefs().setHipCalibrationEnabled(false);
        okay &= Check(!controller.canStart(), "invalid manual HIP batch accepted");
        Prefs().setHipParallelSampleCount(QStringLiteral("128"));
    } else {
        okay &= Check(!controller.canStart() &&
                              controller.validationMessage() == Prefs().hipStatusText(),
                      "unavailable HIP backend did not expose its diagnostic");
    }
    okay &= Check(Prefs().cudaParallelSampleCount() == savedCudaBatchForHip &&
                          Prefs().cudaCalibrationEnabled() == savedCudaCalibrationForHip,
                  "HIP configuration overwrote CUDA preferences");
    controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
#endif
    const QString devicesBefore = controller.searchDeviceIds();
    controller.setSimulationBackendId(QStringLiteral("missing-backend"));
    okay &= Check(controller.searchDeviceIds() == devicesBefore,
                  "invalid physics backend changed the selection");
    controller.setSimulationBackendId(QStringLiteral("reference"));


    controller.setModifierPassSetting(
            0, QStringLiteral("seed"), QStringLiteral("4294967296"));
    okay &= Check(!controller.canStart(),
                  "modifier seed overflow enabled Start");
    controller.setModifierPassSetting(
            0, QStringLiteral("seed"), QStringLiteral("123"));

    controller.setModifierPassSetting(
            0, QStringLiteral("minTimeMs"), QStringLiteral("1001"));
    okay &= Check(!controller.canStart(),
                  "unaligned modifier time enabled Start");
    controller.setModifierPassSetting(
            0, QStringLiteral("minTimeMs"), QStringLiteral("1000"));

    controller.setEvaluationTargetSetting(
            QStringLiteral("minTimeMs"), QStringLiteral("1001"));
    okay &= Check(!controller.canStart(),
                  "unaligned evaluation time enabled Start");
    controller.setEvaluationTargetSetting(
            QStringLiteral("minTimeMs"), QStringLiteral("1000"));

    controller.setEvaluationTargetId(QStringLiteral("finish-time"));
    okay &= Check(
            controller.evaluationTargetId() ==
                    QStringLiteral("precise-finish-time"),
            "legacy finish target ID did not migrate to precise finish");
    controller.setEvaluationTargetId(
            QStringLiteral("precise-finish-time"));
    okay &= Check(controller.canStart(),
                  "precise finish target defaults did not validate");
    controller.setEvaluationTargetId(QStringLiteral("stunt-points"));
    okay &= Check(
            controller.canStart() &&
                    controller.evaluationTargetSettings()
                                    .value(QStringLiteral("targetTimeMs"))
                                    .toString() == QStringLiteral("6000"),
            "stunt target defaults did not validate");
    controller.setEvaluationTargetSetting(
            QStringLiteral("targetTimeMs"), QStringLiteral("6001"));
    okay &= Check(!controller.canStart(),
                  "unaligned stunt target time enabled Start");
    controller.setEvaluationTargetSetting(
            QStringLiteral("targetTimeMs"), QStringLiteral("4320"));
    okay &= Check(controller.canStart(),
                  "valid stunt target time did not enable Start");
    controller.setEvaluationTargetSetting(
            QStringLiteral("targetTimeMs"), QStringLiteral("500"));
    okay &= Check(
            !controller.canStart() &&
                    controller.validationMessage().contains(
                            QStringLiteral("before any pass changes an input")),
            "stunt target accepted a deadline before any mutation");
    controller.setEvaluationTargetSetting(
            QStringLiteral("targetTimeMs"), QStringLiteral("4320"));
    controller.setEvaluationTargetId(QStringLiteral("missing-target"));
    okay &= Check(!controller.canStart(),
                  "unknown evaluation target enabled Start");
    controller.setEvaluationTargetId(QStringLiteral("velocity"));
    okay &= Check(controller.canStart(),
                  "restored valid target did not enable Start");
    return okay;
}

// The message that asks for Exact physics goes, and Start comes back, when
// Exact is chosen.
// A custom target longer than what the graphics cards hold: said when it is chosen, not thrown by the search.
bool TestLongCustomTargetIsChecked(const QString &packsDirectory, const QString &replayPath) {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    SetValidPaths(controller, packsDirectory, replayPath);
    controller.setSearchDeviceIds(QStringLiteral("cpu"));
    Prefs().setCpuWorkerCount(QStringLiteral("2"));
    const auto lines = [](int count) {
        QString script;
        for (int line = 0; line < count; ++line) script += QStringLiteral("target %1 car.gear\n").arg(line);
        return script;
    };
    controller.setEvaluationTargetId(QString::fromLatin1(forevertas::kScriptedTargetEvaluationId));
    controller.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("5000"));
    controller.setEvaluationTargetSetting(QStringLiteral("script"), lines(1200));
    bool okay = Check(controller.canStart(), "the CPU refused a custom target of 1,200 lines");
#if FOREVERVALIDATOR_HAS_CUDA
    if (Prefs().cudaAvailable()) {
        controller.setSearchDeviceIds(QStringLiteral("cuda"));
        okay &= Check(!controller.canStart() &&
                              controller.validationMessage().contains(QStringLiteral("too long for a graphics card")),
                      "a graphics card took a custom target of 1,200 lines");
        controller.setEvaluationTargetSetting(QStringLiteral("script"), lines(17));
        okay &= Check(controller.canStart(), "a graphics card refused a custom target of 17 lines");
    }
#endif
    ClearSettings();
    return okay;
}

bool TestCompositionEditing(const QString &packsDirectory,
                            const QString &replayPath) {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    SetValidPaths(controller, packsDirectory, replayPath);

    controller.addModifierPass(QStringLiteral("input-deletion"));
    bool okay = Check(controller.modifierPasses().size() == 2,
                      "modifier pass was not added");
    controller.setModifierPassSetting(
            1, QStringLiteral("steerMaxCount"), QStringLiteral("4"));
    okay &= Check(PassSettings(controller, 1)
                                  .value(QStringLiteral("steerMaxCount"))
                                  .toString() == QStringLiteral("4"),
                  "pass-owned setting was not changed");

    controller.moveModifierPass(1, 0);
    okay &= Check(PassId(controller, 0) ==
                          QStringLiteral("input-deletion") &&
                          PassId(controller, 1) ==
                                  QStringLiteral("random-steering"),
                  "modifier pass order did not change");

    controller.setModifierPassId(1, QStringLiteral("smooth-steering"));
    okay &= Check(PassId(controller, 1) ==
                          QStringLiteral("smooth-steering") &&
                          PassSettings(controller, 1).contains(
                                  QStringLiteral("radiusMs")),
                  "modifier pass type did not replace its settings");

    controller.removeModifierPass(1);
    controller.removeModifierPass(0);
    okay &= Check(controller.modifierPasses().isEmpty(),
                  "modifier passes were not removed");
    okay &= Check(!controller.canStart(),
                  "empty modifier composition enabled Start");
    controller.addModifierPass(QStringLiteral("random-steering"));
    okay &= Check(controller.canStart(),
                  "restored modifier composition did not enable Start");
    return okay;
}

// A tab saved with one backend (0.4.3 and before) opens on its devices.
bool TestDeviceMigration() {
    bool okay = true;
    const auto open = [](const QVariantMap &setup) {
        Setup().replace(setup);
        return std::make_unique<SearchController>(&Setup(), &TestTas());
    };
    auto tab = open({{QStringLiteral("physics/backend"), QStringLiteral("reference")}});
    okay &= Check(tab->searchDeviceIds() == QStringLiteral("cpu,remote") && tab->cpuReference(),
                  "a Reference tab did not open on the CPU with Reference physics");
    tab = open({{QStringLiteral("physics/backend"), QStringLiteral("multi-threaded-cpu")}});
    okay &= Check(tab->searchDeviceIds() == QStringLiteral("cpu,remote") && !tab->cpuReference(),
                  "a multi-threaded CPU tab did not open on the CPU");
    tab = open({{QStringLiteral("physics/backend"), QStringLiteral("gpus")},
                {QStringLiteral("physics/cudaCard"), false}});
    okay &= Check(tab->searchDeviceIds() == QStringLiteral("hip,remote"),
                  "a two-card tab did not open on its ticked card");
    tab = open({{QStringLiteral("physics/devices"), QStringLiteral("remote,cpu")}});
    okay &= Check(tab->searchDeviceIds() == QStringLiteral("cpu,remote"), "saved devices did not open in order");
    tab->setDeviceUsed(QStringLiteral("remote"), false);
    okay &= Check(Setup().value(QStringLiteral("physics/devices")).toString() == QStringLiteral("cpu"),
                  "an unticked device was still saved");
    tab.reset();
    Setup().replace({});
    return okay;
}

// The one autorestart mode of 0.4.3 and before opens as its tick; its goal
// only counted with a mode.
bool TestAutorestartMigration() {
    bool okay = true;
    const auto open = [](const QVariantMap &setup) {
        Setup().replace(setup);
        return std::make_unique<SearchController>(&Setup(), &TestTas());
    };
    auto tab = open({{QStringLiteral("search/autoRestartMode"), QStringLiteral("duration")},
                     {QStringLiteral("search/autoRestartGoalEnabled"), true}});
    okay &= Check(tab->autoRestartTimeEnabled() && !tab->autoRestartAttemptsEnabled() &&
                          !tab->autoRestartStallEnabled() && tab->autoRestartGoalEnabled(),
                  "a Duration tab did not open with its time and goal ticked");
    tab = open({{QStringLiteral("search/autoRestartMode"), QStringLiteral("off")},
                {QStringLiteral("search/autoRestartGoalEnabled"), true}});
    okay &= Check(!tab->autoRestarts(), "a tab with autorestart off opened restarting on its goal");
    tab = open({{QStringLiteral("search/autoRestartMode"), QStringLiteral("attempts")}});
    okay &= Check(tab->autoRestartAttemptsEnabled() && !tab->autoRestartTimeEnabled(),
                  "an Attempts tab did not open with its attempts ticked");
    tab->setAutoRestartStallEnabled(true);
    okay &= Check(!Setup().contains(QStringLiteral("search/autoRestartMode")) &&
                          Setup().value(QStringLiteral("search/autoRestartAttemptsEnabled")).toBool() &&
                          Setup().value(QStringLiteral("search/autoRestartStallEnabled")).toBool(),
                  "a tick changed did not save every tick in place of the mode");
    tab = open(Setup().values());
    okay &= Check(tab->autoRestartAttemptsEnabled() && tab->autoRestartStallEnabled() && !tab->autoRestartTimeEnabled(),
                  "saved ticks did not open as they were");
    tab.reset();
    Setup().replace({});
    return okay;
}

bool TestPersistence(const QString &packsDirectory,
                     const QString &replayPath) {
    ClearSettings();
    // a worker count other than this computer's default (one equal to it
    // is no change, so nothing to store)
    QString workers;
    {
        SearchController controller(&Setup(), &TestTas());
        workers = Prefs().cpuWorkerCount() == QStringLiteral("6") ? QStringLiteral("5")
                                                                     : QStringLiteral("6");
        SetValidPaths(controller, packsDirectory, replayPath);
        controller.setModifierPassSetting(
                0, QStringLiteral("seed"), QStringLiteral("321"));
        controller.addModifierPass(QStringLiteral("input-deletion"));
        controller.setModifierPassSetting(
                1, QStringLiteral("steerMaxCount"), QStringLiteral("4"));
        controller.moveModifierPass(1, 0);
        controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
        Prefs().setCpuWorkerCount(workers);
        Prefs().setCudaParallelSampleCount(QStringLiteral("384"));
        Prefs().setCudaCalibrationEnabled(true);
        Prefs().setUiSetting(QStringLiteral("zoom"), 1.25);
        Prefs().setViewerVisible(false);
        controller.setSearchAlgorithmSetting(
                QStringLiteral("autoPromoteBest"),
                QStringLiteral("true"));
        controller.setEvaluationTargetId(QStringLiteral("point-target"));
        controller.setEvaluationTargetSetting(
                QStringLiteral("x"), QStringLiteral("12.5"));
        controller.setEvaluationTargetId(QStringLiteral("stunt-points"));
        controller.setEvaluationTargetSetting(
                QStringLiteral("targetTimeMs"), QStringLiteral("4320"));
        controller.setBaseInputScript(
                QStringLiteral("0.00 press up\n0.50 steer -16384"));
        forevertas::app::AppSettings::Instance().sync();
    }

    SearchController restored(&Setup(), &TestTas());
    bool okay = Check(
            restored.searchAlgorithmSettings()
                            .value(QStringLiteral("autoPromoteBest"))
                            .toString() == QStringLiteral("true"),
            "auto-promote search mode was not persisted");
    okay &= Check(!Prefs().viewerVisible(), "viewer visibility did not persist");
    okay &= Check(
            restored.baseInputScript() ==
                    QStringLiteral("0.00 press up\n0.50 steer -16384") &&
                    restored.baseInputScriptError().isEmpty(),
            "base input script was not persisted");
    okay &= Check(restored.searchDeviceIds().split(',').contains(QStringLiteral("cpu")) && !restored.cpuReference(),
                  "the devices were not persisted");
    okay &= Check(Prefs().cudaParallelSampleCount() ==
                          QStringLiteral("384"),
                  "CUDA parallel sample count was not persisted");
    okay &= Check(Prefs().cpuWorkerCount() == workers,
                  "CPU worker count was not persisted");
    okay &= Check(Prefs().cudaCalibrationEnabled(),
                  "CUDA calibration mode was not persisted");
    okay &= Check(Prefs().uiSetting(QStringLiteral("zoom"), 1.0).toDouble() == 1.25 &&
                          Prefs().uiSetting(QStringLiteral("missing"), 7).toInt() == 7,
                  "UI settings were not persisted");
    okay &= Check(restored.modifierPasses().size() == 2,
                  "modifier pass count was not persisted");
    okay &= Check(PassId(restored, 0) == QStringLiteral("input-deletion") &&
                          PassSettings(restored, 0)
                                          .value(QStringLiteral(
                                                  "steerMaxCount"))
                                          .toString() == QStringLiteral("4"),
                  "first modifier pass was not persisted");
    okay &= Check(PassId(restored, 1) == QStringLiteral("random-steering") &&
                          PassSettings(restored, 1)
                                          .value(QStringLiteral("seed"))
                                          .toString() == QStringLiteral("321"),
                  "second modifier pass was not persisted");
    okay &= Check(restored.evaluationTargetId() ==
                          QStringLiteral("stunt-points") &&
                          restored.evaluationTargetSettings()
                                          .value(QStringLiteral("targetTimeMs"))
                                          .toString() == QStringLiteral("4320"),
                  "evaluation target configuration was not persisted");
    okay &= Check(Setup().contains(
                          QStringLiteral("composition/modifiers")),
                  "modifier composition JSON was not persisted");
    okay &= Check(Setup().value(QStringLiteral("physics/devices")).toString().startsWith(QStringLiteral("cpu")) &&
                          !Setup().contains(QStringLiteral("physics/backend")),
                  "the devices were not stored canonically");
    okay &= Check(forevertas::app::AppSettings::Instance().value(QStringLiteral(
                                  "backends/cuda/parallelSampleCount"))
                                  .toString() == QStringLiteral("384"),
                  "CUDA parallel sample count was not stored canonically");
    okay &= Check(forevertas::app::AppSettings::Instance().value(QStringLiteral(
                                  "backends/cpu/workerCount"))
                                  .toString() == workers,
                  "CPU worker count was not stored canonically");
    // (on is the default, which is not stored)
    okay &= Check(forevertas::app::AppSettings::Instance().value(QStringLiteral(
                                  "backends/cuda/calibrationEnabled"), true)
                                  .toBool(),
                  "CUDA calibration mode was not stored canonically");
    return okay;
}

// Calibration is on until turned off; a number set by hand (older versions,
// calibration never touched) stays in use, one a calibration chose does not
// turn calibration off at the next start.
bool TestCalibrationDefault() {
    const QString countKey = QStringLiteral("backends/cuda/parallelSampleCount");
    ClearSettings();
    bool okay = Check(Prefs().cudaCalibrationEnabled() && Prefs().hipCalibrationEnabled(),
                      "calibration was not on at first");
    forevertas::app::AppSettings::Instance().setValue(countKey, QStringLiteral("2048"));
    Prefs().reload();
    okay &= Check(!Prefs().cudaCalibrationEnabled() && Prefs().hipCalibrationEnabled() &&
                          Prefs().cudaParallelSampleCount() == QStringLiteral("2048"),
                  "a number of attempts set by hand was not kept");
    ClearSettings();
    for (const bool hip : {false, true}) Prefs().noteCalibratedSampleCount(hip, QStringLiteral("16384"));
    Prefs().reload();
    okay &= Check(Prefs().cudaCalibrationEnabled() && Prefs().hipCalibrationEnabled() &&
                          Prefs().cudaParallelSampleCount() == QStringLiteral("16384") &&
                          Prefs().hipParallelSampleCount() == QStringLiteral("16384"),
                  "a calibrated number turned calibration off");
    Prefs().setCudaCalibrationEnabled(false);
    Prefs().reload();
    okay &= Check(!Prefs().cudaCalibrationEnabled(), "calibration turned off came back");
    ClearSettings();
    return okay;
}

bool TestExtractionFailurePreservesDraft(const QString &packsDirectory,
                                         const QString &replayPath) {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    SetValidPaths(controller, packsDirectory, replayPath);
    const QString draft =
            QStringLiteral("0.00 press up\n0.50 steer -16384");
    controller.setBaseInputScript(draft);
    controller.extractReplayInputs();
    const bool finished = WaitUntil(
            [&controller]() {
                return !controller.extractingReplayInputs();
            },
            5000);
    const QVariantMap failure = controller.replayInputFailure();
    bool okay = Check(
            finished &&
                    controller.baseInputScript() == draft &&
                    controller.replayInputStatusText().startsWith(
                            QStringLiteral("Input extraction failed:")),
            "failed extraction replaced the existing base script");
    // The unreadable fixture is explained in plain words, with the exact
    // validator message kept as details.
    okay &= Check(failure.value("category") == QStringLiteral("input") &&
                          controller.replayInputStatusText() ==
                                  QStringLiteral("Input extraction failed: ") +
                                          failure.value("reason").toString() &&
                          failure.value("details").toString().contains(
                                  QStringLiteral("could not be decoded")),
                  "failed extraction was not explained in plain words");
    controller.extractReplayInputs();
    okay &= Check(controller.replayInputFailure().isEmpty(),
                  "a new extraction kept the old failure");
    okay &= Check(WaitUntil([&controller]() { return !controller.extractingReplayInputs(); }, 5000) &&
                          !controller.replayInputFailure().isEmpty(),
                  "the repeated extraction failure was not explained");
    return okay;
}

bool TestExtractionWorkerShutdown(const QString &packsDirectory,
                                  const QString &replayPath) {
    QElapsedTimer elapsed;
    elapsed.start();
    {
        SearchController controller(&Setup(), &TestTas());
        SetValidPaths(controller, packsDirectory, replayPath);
        controller.extractReplayInputs();
    }
    return Check(elapsed.elapsed() < 5000,
                 "input extraction worker did not stop during shutdown");
}

bool TestAutorestartSettings(const QString &packsDirectory,
                             const QString &replayPath) {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    SetValidPaths(controller, packsDirectory, replayPath);
    controller.setAutoRestartTimeEnabled(true);
    controller.setAutoRestartDuration(QStringLiteral("00:00:00"));
    bool okay = Check(controller.validationMessage().contains(
                              QStringLiteral("HH:MM:SS")),
                      "zero autorestart duration was accepted");
    controller.setAutoRestartDuration(QStringLiteral("00:00:02"));
    okay &= Check(controller.autoRestartDuration() ==
                          QStringLiteral("00:00:02") &&
                          !controller.validationMessage().contains(
                                  QStringLiteral("HH:MM:SS")),
                  "valid autorestart duration was rejected");
    controller.setAutoRestartTimeEnabled(false);
    controller.setAutoRestartDuration(QStringLiteral("00:00:00"));
    okay &= Check(!controller.validationMessage().contains(QStringLiteral("HH:MM:SS")),
                  "an unticked autorestart time was checked");
    controller.setAutoRestartDuration(QStringLiteral("00:00:02"));
    controller.setAutoRestartAttemptsEnabled(true);
    controller.setAutoRestartAttempts(QStringLiteral("0"));
    okay &= Check(controller.validationMessage().contains(
                          QStringLiteral("positive whole number")),
                  "zero autorestart attempts were accepted");
    controller.setAutoRestartAttempts(QStringLiteral("3"));
    okay &= Check(!controller.validationMessage().contains(
                          QStringLiteral("positive whole number")),
                  "valid autorestart attempt limit was rejected");
    controller.setAutoRestartStallEnabled(true);
    controller.setAutoRestartStall(QStringLiteral("1 minute"));
    okay &= Check(controller.validationMessage().contains(QStringLiteral("without improvement")),
                  "a time without improvement that is not HH:MM:SS was accepted");
    controller.setAutoRestartStall(QStringLiteral("00:00:30"));
    okay &= Check(controller.autoRestarts() && controller.canStart(), "valid autorestart ticks were rejected");
    controller.setAutoRestartStallEnabled(false);
    SearchController restored(&Setup(), &TestTas());
    okay &= Check(restored.autoRestartAttemptsEnabled() && !restored.autoRestartTimeEnabled() &&
                          !restored.autoRestartStallEnabled() &&
                          restored.autoRestartStall() == QStringLiteral("00:00:30") &&
                          restored.autoRestartAttempts() ==
                                  QStringLiteral("3") &&
                          restored.autoRestartDuration() ==
                                  QStringLiteral("00:00:02"),
                  "autorestart settings were not persisted");
    return okay;
}

bool TestDescriptiveSearchStageStatuses() {
    using forevertas::SearchProgressStage;
    using forevertas::app::SearchStageStatus;

    bool okay = Check(
            SearchStageStatus(
                    SearchProgressStage::OpeningPacksDirectory,
                    "reference") ==
                    QStringLiteral("Opening Packs directory..."),
            "Packs loading stage was not descriptive");
    okay &= Check(
            SearchStageStatus(
                    SearchProgressStage::ReadingScenario,
                    "reference") ==
                    QStringLiteral("Reading scenario file..."),
            "replay reading stage was not descriptive");
    okay &= Check(
            SearchStageStatus(
                    SearchProgressStage::CreatingSimulation,
                    "optimized-cpu")
                    .contains(QStringLiteral("optimized CPU")),
            "optimized CPU initialization was not identified");
    okay &= Check(
            SearchStageStatus(
                    SearchProgressStage::PreparingSearch,
                    "multi-threaded-cpu")
                            .contains(QStringLiteral(
                                    "independent optimized CPU workers")) &&
                    SearchStageStatus(
                            SearchProgressStage::Mutations,
                            "multi-threaded-cpu")
                            .contains(QStringLiteral(
                                    "across optimized CPU workers")),
            "multi-threaded CPU stages did not identify worker aggregation");
    const QString cudaInitialization = SearchStageStatus(
            SearchProgressStage::CreatingSimulation,
            "cuda");
    const QString cudaReplayLoad = SearchStageStatus(
            SearchProgressStage::LoadingScenario,
            "cuda");
    const QString cudaBaseline = SearchStageStatus(
            SearchProgressStage::Baseline,
            "cuda");
    const QString cudaCalibration = SearchStageStatus(
            SearchProgressStage::Calibration,
            "cuda");
    const QString cudaMutations = SearchStageStatus(
            SearchProgressStage::Mutations,
            "cuda");
    okay &= Check(
            cudaInitialization.contains(QStringLiteral("CUDA")) &&
                    cudaReplayLoad ==
                            QStringLiteral("Loading the map onto CUDA...") &&
                    cudaBaseline.contains(QStringLiteral("CUDA baseline")) &&
                    cudaCalibration.contains(
                            QStringLiteral("CUDA throughput")) &&
                    cudaMutations.contains(QStringLiteral("Searching on CUDA")) &&
                    !cudaInitialization.contains(
                            QStringLiteral("GPU availability")) &&
                    !cudaReplayLoad.contains(
                            QStringLiteral("GPU availability")),
            "CUDA stages did not describe the actual work clearly");
    okay &= Check(
            SearchStageStatus(
                    SearchProgressStage::FinalSamplingSetup,
                    "reference")
                    .contains(QStringLiteral("final best-run sampling")),
            "final sampling setup was not identified");
    return okay;
}

bool TestIterationBoundaryArbitration() {
    using forevertas::SearchIterationPhase;
    using forevertas::app::TryBeginSearchIteration;
    using forevertas::app::TryCancelBeforeSearchIteration;

    auto cancelled =
            std::make_shared<std::atomic<SearchIterationPhase>>(
                    SearchIterationPhase::Pending);
    bool okay = Check(
            TryCancelBeforeSearchIteration(cancelled) &&
                    !TryBeginSearchIteration(cancelled) &&
                    cancelled->load(std::memory_order_acquire) ==
                            SearchIterationPhase::Cancelled,
            "a pre-iteration cancellation did not win the boundary");

    auto started =
            std::make_shared<std::atomic<SearchIterationPhase>>(
                    SearchIterationPhase::Pending);
    okay &= Check(
            TryBeginSearchIteration(started) &&
                    !TryCancelBeforeSearchIteration(started) &&
                    TryBeginSearchIteration(started) &&
                    started->load(std::memory_order_acquire) ==
                            SearchIterationPhase::Started,
            "a started iteration did not retain the boundary");
    return okay;
}

bool TestStopAbortsBeforeFirstIteration(const QString &packsDirectory,
                                        const QString &replayPath) {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    SetValidPaths(controller, packsDirectory, replayPath);
    QSignalSpy completionSpy(
            &controller, &SearchController::searchCompleted);

    QElapsedTimer elapsed;
    elapsed.start();
    controller.startSearch();
    controller.stopSearch();
    QStringList told;
    QObject::connect(&controller, &SearchController::statusChanged, &controller,
                     [&] { told << controller.statusText(); });
    bool okay = Check(
            controller.running() && controller.stopping() &&
                    controller.statusText() ==
                            QStringLiteral("Stopping..."),
            "Stop did not request an immediate startup abort");
    okay &= Check(
            WaitUntil([&controller]() { return !controller.running(); }, 5000),
            "startup abort did not terminate promptly");
    okay &= Check(
            elapsed.elapsed() < 5000 &&
                    controller.statusText() ==
                            QStringLiteral("Search stopped") &&
                    completionSpy.isEmpty() &&
                    controller.resultText().isEmpty(),
            "startup abort ran or completed a search iteration");
    told.removeDuplicates();
    told.removeAll(QStringLiteral("Stopping..."));
    okay &= Check(told == QStringList{QStringLiteral("Search stopped")},
                  ("a stopping search told a stage: " + told.join(QStringLiteral(" | ")).toStdString()).c_str());
    return okay;
}

bool TestLocaleIndependentPersistedDecimals(const QString &packsDirectory,
                                             const QString &replayPath) {
    NumericLocaleGuard locale;
    if (!locale.ActivateCommaDecimalLocale()) {
        return Check(false, "no comma-decimal locale is installed for testing");
    }

    ClearSettings();
    {
        SearchController controller(&Setup(), &TestTas());
        SetValidPaths(controller, packsDirectory, replayPath);
        controller.setEvaluationTargetId(QStringLiteral("point-target"));
        controller.setEvaluationTargetSetting(
                QStringLiteral("x"), QStringLiteral("12.5"));
        controller.setEvaluationTargetSetting(
                QStringLiteral("y"), QStringLiteral("-3.25"));
        controller.setModifierPassId(
                0, QStringLiteral("existing-event-perturbation"));
        controller.setModifierPassSetting(
                0, QStringLiteral("steerDeltaMin"), QStringLiteral("-0.25"));
        controller.setModifierPassSetting(
                0, QStringLiteral("steerDeltaMax"), QStringLiteral("0.25"));

        bool okay = Check(
                controller.canStart(),
                "UI-entered dot decimals failed under comma LC_NUMERIC");
        controller.setEvaluationTargetSetting(
                QStringLiteral("x"), QStringLiteral("12,5"));
        okay &= Check(!controller.canStart(),
                      "UI-entered comma decimal was accepted");
        controller.setEvaluationTargetSetting(
                QStringLiteral("x"), QStringLiteral("12.5"));
        okay &= Check(controller.canStart(),
                      "restoring a dot decimal did not restore validation");
        if (!okay) return false;
        forevertas::app::AppSettings::Instance().sync();
    }

    SearchController restored(&Setup(), &TestTas());
    SetValidPaths(restored, packsDirectory, replayPath);
    bool okay = Check(
            restored.canStart(),
            "persisted dot decimals failed under comma LC_NUMERIC");
    okay &= Check(
            restored.evaluationTargetId() == QStringLiteral("point-target") &&
                    restored.evaluationTargetSettings()
                                    .value(QStringLiteral("x"))
                                    .toString() == QStringLiteral("12.5") &&
                    restored.evaluationTargetSettings()
                                    .value(QStringLiteral("y"))
                                    .toString() == QStringLiteral("-3.25"),
            "persisted evaluation decimals changed representation");
    okay &= Check(
            PassId(restored, 0) ==
                            QStringLiteral("existing-event-perturbation") &&
                    PassSettings(restored, 0)
                                    .value(QStringLiteral("steerDeltaMin"))
                                    .toString() == QStringLiteral("-0.25") &&
                    PassSettings(restored, 0)
                                    .value(QStringLiteral("steerDeltaMax"))
                                    .toString() == QStringLiteral("0.25"),
            "persisted modifier decimals changed representation");
    return okay;
}

bool TestIndefiniteSearchLifecycle(const QString &packsDirectory,
                                   const QString &replayPath) {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    SetValidPaths(controller, packsDirectory, replayPath);
    controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
    // (the CPU on one thread: CPU Optimized)
    Prefs().setCpuWorkerCount(QStringLiteral("1"));
    controller.setModifierPassSetting(
            0,
            QStringLiteral("minTimeMs"),
            QStringLiteral("0"));
    controller.setModifierPassSetting(
            0,
            QStringLiteral("maxTimeMs"),
            QStringLiteral("20"));
    controller.setEvaluationTargetSetting(
            QStringLiteral("minTimeMs"),
            QStringLiteral("0"));
    controller.setEvaluationTargetSetting(
            QStringLiteral("maxTimeMs"),
            QStringLiteral("20"));
    const bool zeroOriginConfigured =
            PassSettings(controller, 0)
                            .value(QStringLiteral("minTimeMs"))
                            .toString() == QStringLiteral("0") &&
            PassSettings(controller, 0)
                            .value(QStringLiteral("maxTimeMs"))
                            .toString() == QStringLiteral("20") &&
            controller.evaluationTargetSettings()
                            .value(QStringLiteral("minTimeMs"))
                            .toString() == QStringLiteral("0") &&
            controller.evaluationTargetSettings()
                            .value(QStringLiteral("maxTimeMs"))
                            .toString() == QStringLiteral("20");
    if (!Check(zeroOriginConfigured,
               "failed to configure the zero-based first input")) {
        return false;
    }
    if (!Check(controller.canStart(),
               "real replay configuration did not enable Start")) {
        return false;
    }
    controller.extractReplayInputs();
    if (!Check(
                WaitUntil(
                        [&controller]() {
                            return !controller.extractingReplayInputs();
                        },
                        30000) &&
                        controller.replayInputStatusText() ==
                                QStringLiteral("Replay inputs extracted") &&
                        !controller.baseInputScript().isEmpty() &&
                        controller.baseInputScriptError().isEmpty(),
                "real replay inputs were not extracted into the base script")) {
        return false;
    }

    QSignalSpy completionSpy(
            &controller, &SearchController::searchCompleted);
    QSignalSpy improvementSpy(
            &controller, &SearchController::searchImprovement);
    const QString seedBeforeStart = PassSettings(controller, 0)
            .value(QStringLiteral("seed"))
            .toString();
    controller.startSearch();
    bool okay = Check(controller.running() && !controller.canStart(),
                      "Start did not enter the running state");
    okay &= Check(PassSettings(controller, 0)
                                  .value(QStringLiteral("seed"))
                                  .toString() != seedBeforeStart,
                  "Start did not randomize modifier seeds");
    okay &= Check(
            WaitUntil(
                    [&controller]() {
                        return controller.running() &&
                                controller.statusText() ==
                                        QStringLiteral("Searching...") &&
                                controller.liveMetricsVisible() &&
                                QRegularExpression(QStringLiteral(
                                        "^[0-9]{1,3}(\\.[0-9]*[1-9])?[kMBTQ]?$"))
                                        .match(controller.iterationCountText())
                                        .hasMatch() &&
                                QRegularExpression(QStringLiteral(
                                        "^[0-9]{1,3}(\\.[0-9]*[1-9])?[kMBTQ]?$"))
                                        .match(controller.throughputText())
                                        .hasMatch() &&
                                controller.elapsedText().startsWith(
                                        QStringLiteral("00:")) &&
                                !controller.elapsedText().contains(
                                        QLatin1Char('.')) &&
                                controller.resultText().contains(
                                        QStringLiteral("Last improvement:")) &&
                                !controller.resultText()
                                         .section(QStringLiteral(
                                                          "Last improvement: "),
                                                  1,
                                                  1)
                                         .section(QLatin1Char('\n'), 0, 0)
                                         .contains(QLatin1Char('.')) &&
                                !controller.resultText().contains(
                                        QStringLiteral("iterations so far")) &&
                                !controller.bestInputsText().isEmpty();
                    },
                    30000),
            "live iteration metrics were not shown while running");
    if (!okay) {
        return false;
    }
    okay &= Check(
            WaitUntil(
                    [&improvementSpy]() {
                        return improvementSpy.count() > 0;
                    },
                    10000),
            "search did not publish a best-run improvement trajectory");
    std::uint64_t searchId = 0u;
    std::uint64_t improvementNumber = 0u;
    for (const QList<QVariant> &arguments : improvementSpy) {
        const auto improvement =
                qvariant_cast<forevertas::app::SearchImprovementPtr>(
                        arguments.at(0));
        const bool complete =
                improvement != nullptr &&
                improvement->searchId != 0u &&
                improvement->improvementNumber > improvementNumber &&
                improvement->packsDirectory == packsDirectory &&
                improvement->replayPath == replayPath &&
                improvement->simulationBackendId ==
                        QStringLiteral("optimized-cpu") &&
                !improvement->timeline.empty() &&
                improvement->timeline.front().timeMs == 0 &&
                improvement->timeline.back().timeMs > 0;
        if (improvement != nullptr) {
            if (searchId == 0u) {
                searchId = improvement->searchId;
            }
            improvementNumber = improvement->improvementNumber;
        }
        okay &= Check(complete && improvement->searchId == searchId,
                      "published improvement trajectory was incomplete");
    }
    if (!okay) {
        controller.stopSearch();
        WaitUntil([&controller]() { return !controller.running(); }, 30000);
        return false;
    }
    const QString firstElapsed = controller.elapsedText();
    okay &= Check(
            WaitUntil(
                    [&controller, &firstElapsed]() {
                        return controller.running() &&
                                controller.elapsedText() != firstElapsed;
                    },
                    5000),
            "live elapsed metric did not refresh without completion");
    if (!okay) {
        return false;
    }

    controller.stopSearch();
    okay &= Check(controller.stopping(),
                  "Stop did not enter the stopping state");
    okay &= Check(
            WaitUntil([&completionSpy]() {
                return completionSpy.count() > 0;
            }, 30000),
            "Stop did not complete final best-run sampling");
    okay &= Check(
            WaitUntil([&controller]() { return !controller.running(); }, 5000),
            "worker did not leave the running state after completion");
    if (completionSpy.isEmpty()) {
        return false;
    }

    const auto completion = qvariant_cast<
            forevertas::app::SearchCompletionPtr>(
            completionSpy.takeFirst().at(0));
    okay &= Check(completion != nullptr &&
                          completion->simulationBackendId ==
                                  QStringLiteral("optimized-cpu") &&
                          !completion->bestInputs.empty() &&
                          !completion->bestTimeline.empty(),
                  "completed search did not retain its backend and best run");
    if (completion && !completion->bestTimeline.empty()) {
        okay &= Check(completion->bestTimeline.front().timeMs == 0 &&
                              completion->bestTimeline.back().timeMs > 0,
                      "final sampling did not cover the replay timeline");
    }
    // Stop ends the search at once; the best found so far is its result.
    okay &= Check(!controller.stopping() &&
                          controller.statusText() ==
                                  QStringLiteral("Search stopped") &&
                          controller.resultText().startsWith(
                                  QStringLiteral("Search stopped. Best: ")) &&
                          controller.liveMetricsVisible() &&
                          !controller.iterationCountText().isEmpty() &&
                          !controller.throughputText().isEmpty() &&
                          !controller.elapsedText().isEmpty() &&
                          !controller.resultText().isEmpty() &&
                          !controller.bestInputsText().isEmpty(),
                  "completed search did not preserve the final best display");
    return okay;
}

bool TestBaseEvaluation(const QString &packsDirectory, const QString &replayPath) {
    using namespace forevertas;
    ClearSettings();
    SearchRequest request{packsDirectory.toStdString(), replayPath.toStdString()};
    request.backend = PhysicsBackend::OptimizedCpu;
    request.simulationHorizonMs = 100;
    request.modifiers[0].settings["minTimeMs"] = "0";
    request.modifiers[0].settings["maxTimeMs"] = "50";
    auto target = DefaultTimeOptionSettings();
    target["minTimeMs"] = "30";
    target["maxTimeMs"] = "100";
    request.evaluationTarget = {kTimeEvaluationId, target};
    // Always true: the Time target scores the window start.
    request.condition = CompileConditionScript("car.speed >= 0").program;
    SearchRunControl control;
    control.iterationLimit = 0;
    control.sampleBestTimeline = false;
    const auto ordinary = RunSearch(request, &control);
    request.modifiers = {{"invalid-disabled-pass", {}}};
    request.searchAlgorithm.id = "not-a-search";
    // Base evaluation ignores the search backend; pick one it cannot use.
    request.backend = PhysicsBackend::MultiThreadedCpu;
    const auto base = EvaluateBaseline(request);
    bool okay = Check(base && base->bestScore == 30.0 && base->iterations == 0 && base->mutationImprovementCount == 0 &&
                      base->winnerSource == SearchWinnerSource::Baseline && base->bestTimeline.empty() &&
                      base->bestScore == ordinary.bestScore && base->bestEvaluationTimeMs == ordinary.bestEvaluationTimeMs &&
                      base->metricValues == ordinary.metricValues && base->objectiveScores == ordinary.objectiveScores,
                      "base evaluation differs from authoritative search baseline");
    // what the search would try: the base and a few attempts, scored, best first
    {
        auto previewed = request;
        OptionSettings steering = FindModifier(kRandomSteeringModifierId)->defaultSettings;
        steering["minTimeMs"] = "0";
        steering["maxTimeMs"] = "50";
        previewed.modifiers = {{kRandomSteeringModifierId, steering}};
        const AttemptsPreview preview = PreviewAttempts(previewed, 4u);
        bool sorted = true;
        for (std::size_t index = 1; index < preview.attempts.size(); ++index)
            if (preview.attempts[index].sample && !preview.attempts[index - 1].sample) sorted = false;
        okay &= Check(preview.base.sample && preview.base.sample->score == base->bestScore &&
                              preview.attempts.size() == 4u && sorted &&
                              std::all_of(preview.attempts.begin(), preview.attempts.end(),
                                          [](const PreviewedRun &run) { return run.positions.size() >= 9u; }),
                      "the preview did not score the base and its attempts");
    }
    request.condition = CompileConditionScript("iterations > 0").program;
    okay &= Check(!EvaluateBaseline(request), "base evaluation ignored its condition");
    control.cancellationRequested = [] { return true; };
    bool cancelled = false;
    try { static_cast<void>(EvaluateBaseline(request, &control)); }
    catch (const SearchCancelled &) { cancelled = true; }
    okay &= Check(cancelled, "base evaluation did not honor cancellation");

    SearchController controller(&Setup(), &TestTas());
    SetValidPaths(controller, packsDirectory, replayPath);
    controller.setSimulationHorizonMs("100");
    controller.setEvaluationTargetId(QString::fromLatin1(kTimeEvaluationId));
    controller.setEvaluationTargetSetting("minTimeMs", "30");
    controller.setEvaluationTargetSetting("maxTimeMs", "100");
    controller.setConditionScript("// no condition yet");
    okay &= Check(!controller.canEvaluateBase() &&
                          controller.validationMessage().contains(QStringLiteral("at least one condition")),
                  "the Time target was accepted without a condition");
    controller.setConditionScript("car.speed >= 0");
    for (int i = 0; i < controller.modifierPasses().size(); ++i) controller.setModifierPassEnabled(i, false);
    controller.setAutoRestartAttemptsEnabled(true);
    controller.setAutoRestartAttempts("invalid");
    const auto script = controller.baseInputScript();
    const auto passes = controller.modifierPasses();
    const auto cycles = controller.cycleRows();
    const auto sessions = controller.sessionOptions();
    QSignalSpy completed(&controller, &SearchController::searchCompleted);
    okay &= Check(!controller.canStart() && controller.canEvaluateBase(), "base requires a mutation or restart configuration");
    controller.evaluateBase();
    okay &= Check(controller.evaluatingBase() && !controller.canStart() && !controller.canEvaluateBase(),
                  "base worker did not gate concurrent operations");
    okay &= Check(WaitUntil([&] { return !controller.evaluatingBase(); }, 30000), "base evaluation timed out");
    const auto result = controller.baseEvaluationResult();
    okay &= Check(result.value("eligible").toBool() && result.value("score").toDouble() == 30.0 &&
                          result.value("backend") == "optimized-cpu" && completed.isEmpty() &&
                          !controller.baseEvaluationText().contains(QStringLiteral("Optimized")) &&
                          controller.baseInputScript() == script && controller.modifierPasses() == passes &&
                          controller.cycleRows() == cycles && controller.sessionOptions() == sessions &&
                          controller.bestInputsText().isEmpty(), "base evaluation mutated the search or history");
    // the devices (another tab's search calibrates a card's attempts at once,
    // threads, ticks): the base's score stays; the packs folder: it goes
    Prefs().setCudaParallelSampleCount(QStringLiteral("4096"));
    Prefs().setHipParallelSampleCount(QStringLiteral("4096"));
    Prefs().setCpuWorkerCount(QStringLiteral("2"));
    controller.setCpuReference(true);
    controller.setCpuReference(false);
    okay &= Check(controller.baseEvaluationResult() == result,
                  "a change of the devices dropped the base's evaluation");
    Prefs().setPacksDirectory(QDir::tempPath());
    okay &= Check(controller.baseEvaluationResult().isEmpty(), "another packs folder kept the base's evaluation");
    Prefs().setPacksDirectory(packsDirectory);
    controller.evaluateBase();
    Prefs().setCudaParallelSampleCount(QStringLiteral("8192"));
    okay &= Check(WaitUntil([&] { return !controller.evaluatingBase(); }, 30000) &&
                          controller.baseEvaluationResult().value("score").toDouble() == 30.0,
                  "a change of the devices cancelled the base's evaluation");
    controller.setConditionScript("car.speed < 0");
    okay &= Check(controller.baseEvaluationResult().isEmpty(), "changed settings retained a current-looking base result");
    controller.evaluateBase();
    okay &= Check(WaitUntil([&] { return !controller.evaluatingBase(); }, 30000) &&
                          controller.baseEvaluationResult().contains("eligible") &&
                          !controller.baseEvaluationResult().value("eligible").toBool(),
                  "ineligible base was misreported as a score or a failure");
    // the line at fault named (each line tried alone), or none of them
    const auto baseText = [&](const QString &conditions) {
        controller.setConditionScript(conditions);
        controller.evaluateBase();
        WaitUntil([&] { return !controller.evaluatingBase(); }, 30000);
        return controller.baseEvaluationText();
    };
    QString text = baseText(QStringLiteral("car.speed >= 0\n\n# the impossible one\ncar.speed < 0 // never"));
    okay &= Check(text.contains(QStringLiteral("this line of the Conditions never holds")) &&
                          text.contains(QStringLiteral("line 4: car.speed < 0")) && !text.contains(QStringLiteral("line 1")),
                  ("the base evaluation did not name the condition line that never holds: " + text.toStdString()).c_str());
    text = baseText(QStringLiteral("race.time < 0.05\nrace.time > 0.08"));
    okay &= Check(text.contains(QStringLiteral("never all of them at once")),
                  ("lines that hold apart but never together were not told: " + text.toStdString()).c_str());
    controller.setConditionScript(QString());
    return okay;
}

bool TestStopRetainsBest(const QString &packsDirectory, const QString &replayPath) {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    SetValidPaths(controller, packsDirectory, replayPath);
    controller.setSimulationBackendId("optimized-cpu");
    controller.setBaseInputScript("0.00 press up");
    controller.setModifierPassSetting(0, "minTimeMs", "0");
    controller.setModifierPassSetting(0, "maxTimeMs", "20");
    controller.setEvaluationTargetSetting("minTimeMs", "0");
    controller.setEvaluationTargetSetting("maxTimeMs", "6000");
    QSignalSpy completed(&controller, &SearchController::searchCompleted);
    controller.startSearch();
    bool okay = Check(WaitUntil([&]() {
        return controller.iterationCountRawText().toULongLong() > 0 &&
                !controller.bestInputsText().isEmpty();
    }, 30000), "abort test did not reach a completed candidate");
    const auto attemptsBeforeHide = controller.iterationCountRawText().toULongLong();
    Prefs().setViewerVisible(false);
    okay &= Check(WaitUntil([&]() {
        return controller.iterationCountRawText().toULongLong() > attemptsBeforeHide;
    }, 10000), "hiding the viewer interrupted the search worker");
    Prefs().setViewerVisible(true);
    controller.stopSearch();
    okay &= Check(controller.stopping(), "Stop did not begin stopping");
    okay &= Check(WaitUntil([&]() { return !controller.running(); }, 10000),
                  "Stop did not shut the search down");
    okay &= Check(controller.statusText() == "Search stopped" && completed.size() == 1 &&
                          controller.baseInputScript() == "0.00 press up" &&
                          !controller.bestInputsText().isEmpty(),
                  "Stop promoted a partial result or discarded the best found so far");
    const auto rows = controller.cycleRows();
    okay &= Check(rows.size() == 1 && rows.front().toMap().value("aborted").toBool(),
                  "aborted cycle's completed best was not saved");
    if (!rows.isEmpty()) {
        const auto inputs = forevertas::app::SearchSessionStore::Inputs(
                controller.selectedSessionDirectory(), rows.front().toMap().value("inputFile").toString());
        okay &= Check(inputs == controller.bestInputsText(),
                      "aborted best inputs changed between UI and durable history");
    }
    controller.startSearch();
    controller.requestShutdown();
    controller.requestShutdown();
    okay &= Check(!controller.canStart() && !controller.canEvaluateBase() &&
                          WaitUntil([&] { return controller.shutdownReady(); }, 30000),
                  "shutdown did not cooperatively cancel active search work");
    controller.startSearch();
    okay &= Check(!controller.canStart() && controller.shutdownReady(),
                  "search restarted after shutdown began");
    return okay;
}

// A search that fails on the way (a graphics card or another computer lost)
// keeps its best in History, as a stopped one does.
bool TestFailedSearchKeepsItsBest(const QString &packsDirectory, const QString &replayPath) {
    using namespace forevertas;
    using forevertas::app::SearchSessionStore;
    using forevertas::app::SearchWorker;
    ClearSettings();
    SearchRequest request{packsDirectory.toUtf8().toStdString(), replayPath.toUtf8().toStdString()};
    request.backend = PhysicsBackend::OptimizedCpu;
    request.modifiers[0].settings["minTimeMs"] = "0";
    request.modifiers[0].settings["maxTimeMs"] = "20";
    request.evaluationTarget.settings["minTimeMs"] = "0";
    request.evaluationTarget.settings["maxTimeMs"] = "20";
    request.baseInputCommands = ParseInputScript("0.00 press up").commands;
    SearchWorker worker(request, 1u, std::make_shared<std::atomic_bool>(false),
                        std::make_shared<std::atomic_bool>(false),
                        std::make_shared<std::atomic<SearchIterationPhase>>(SearchIterationPhase::Pending));
    const auto live = std::make_shared<std::atomic_bool>(false);
    worker.setControlHooks([live](SearchRunControl &control) {
        control.liveChanged = [live, next = control.liveChanged](const SearchLiveUpdate &update) {
            next(update);
            live->store(true);
        };
        control.statisticsChanged = [live, next = control.statisticsChanged](const SearchStatisticsUpdate &update) {
            next(update);
            if (live->load() && update.iterations > 0u) throw std::runtime_error("the test's device was lost");
        };
    });
    QStringList order;
    QString directory;
    QString best;
    QObject::connect(&worker, &SearchWorker::sessionCreated,
                     [&](const QString &, const QString &path) { directory = path; });
    QObject::connect(&worker, &SearchWorker::bestChanged,
                     [&](const QString &, const QString &inputs) { best = inputs; });
    QObject::connect(&worker, &SearchWorker::cycleSaved, [&] { order << QStringLiteral("saved"); });
    QObject::connect(&worker, &SearchWorker::failed, [&](const QString &message) { order << message; });
    QObject::connect(&worker, &SearchWorker::finished, [&] { order << QStringLiteral("finished"); });
    worker.run();
    bool okay = Check(live->load() && !best.isEmpty(), "the search failed before it had a best");
    okay &= Check(order == QStringList{QStringLiteral("saved"), QStringLiteral("the test's device was lost"),
                                       QStringLiteral("finished")},
                  ("a failed search did not save its best and tell its failure: " +
                   order.join(QStringLiteral(" | ")).toStdString()).c_str());
    const QVariantList rows = SearchSessionStore::Cycles(directory);
    okay &= Check(rows.size() == 1 && rows.front().toMap().value(QStringLiteral("aborted")).toBool() &&
                          SearchSessionStore::Inputs(directory, rows.front().toMap()
                                                                        .value(QStringLiteral("inputFile"))
                                                                        .toString()) == best,
                  "the failed search's best is not in History");
    SearchSessionStore::RecoverInterrupted(directory);
    okay &= Check(SearchSessionStore::RestartNumbers(directory).size() == 1u, "the failed search's best came twice");
    ClearSettings();
    return okay;
}

bool TestFinishTimeHistoryDisplay() {
    using forevertas::app::SearchSessionStore;
    QTemporaryDir directory;
    forevertas::SearchRequest request{"", ""};
    request.evaluationTarget.id = forevertas::kPreciseFinishTimeEvaluationId;
    forevertas::SearchLiveUpdate result;
    result.bestScore = 24630000123.0;
    result.bestEvaluationTimeMs = 24630.000123;
    SearchSessionStore::SaveAbortedCycle({{}, {}, directory.path()}, request, 0, result);
    QFile file(directory.filePath(QStringLiteral("restart-000000.json")));
    if (!Check(file.open(QIODevice::ReadOnly), "finish history fixture was not saved")) return false;
    auto metadata = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    bool okay = Check(metadata.value("score").toDouble() == result.bestScore &&
                      metadata.value("metrics").toArray().first().toDouble() == result.bestScore,
                      "finish history changed the stored score units");
    for (bool legacy : {false, true}) {
        if (legacy) {
            // a record saved before rows carried their columns
            metadata.remove("columns");
            metadata.insert("metricLabels", QJsonArray{QStringLiteral("Finish upper bound (ns)")});
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
            file.write(QJsonDocument(metadata).toJson());
            file.close();
        }
        const auto row = SearchSessionStore::Cycle(directory.path(), 0);
        const QVariantList columns = row.value("columns").toList();
        okay &= Check(columns.size() == 1 &&
                      columns.first().toMap().value("label").toString() == QStringLiteral("Finish time") &&
                      columns.first().toMap().value("kind").toString() == QStringLiteral("finishTime") &&
                      columns.first().toMap().value("better").toString() == QStringLiteral("lower") &&
                      row.value("metrics").toList().first().toDouble() == result.bestScore &&
                      row.value("score").toDouble() == result.bestScore,
                      "finish session row lost its finish time column or its nanoseconds");
        okay &= Check(SearchSessionStore::Cycle(directory.path(), 0) == row,
                      "rereading history converted finish time twice");
    }
    return okay;
}

// The distance target's score is a reach time, or 1e12 + 1e6 per event
// before the target (counting it) + the distance: History shows its parts,
// also for rows saved before they were split.
bool TestDistanceHistoryDisplay() {
    using forevertas::app::SearchSessionStore;
    bool okay = true;
    struct Case {
        double score;
        QVariant reached;
        double before;
        double distance;
    };
    for (const Case &expected : {Case{1e12 + 2e6 + 12.5, QVariant(), 1.0, 12.5},
                                 Case{1e12 + 1e6 + 3.25, QVariant(), 0.0, 3.25},
                                 Case{7340.0, QVariant(7340.0), 0.0, 0.0}}) {
        for (bool legacy : {false, true}) {
            QTemporaryDir directory;
            forevertas::SearchRequest request{"", ""};
            request.evaluationTarget.id = forevertas::kDistanceTargetEvaluationId;
            forevertas::SearchLiveUpdate result;
            result.bestScore = expected.score;
            result.bestEvaluationTimeMs = 5120.0;
            SearchSessionStore::SaveAbortedCycle({{}, {}, directory.path()}, request, 0, result);
            if (legacy) {
                // saved before: one Distance column holding the raw score
                QFile file(directory.filePath(QStringLiteral("restart-000000.json")));
                if (!file.open(QIODevice::ReadOnly)) return false;
                auto metadata = QJsonDocument::fromJson(file.readAll()).object();
                file.close();
                metadata.insert("columns", QJsonArray{
                        QJsonObject{{"label", "Distance"}, {"kind", "distance"}, {"better", "lower"}},
                        QJsonObject{{"label", "At"}, {"kind", "time"}, {"better", ""}}});
                metadata.insert("metrics", QJsonArray{expected.score, 5120.0});
                if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
                file.write(QJsonDocument(metadata).toJson());
                file.close();
            }
            const auto row = SearchSessionStore::Cycle(directory.path(), 0);
            const QVariantList columns = row.value("columns").toList();
            const QVariantList metrics = row.value("metrics").toList();
            okay &= Check(columns.size() == 4 && metrics.size() == 4 &&
                                  columns.at(2).toMap().value("label").toString() == QStringLiteral("Distance") &&
                                  metrics.at(0).isNull() == expected.reached.isNull() &&
                                  (expected.reached.isNull() || metrics.at(0).toDouble() == expected.reached.toDouble()) &&
                                  metrics.at(1).toDouble() == expected.before &&
                                  std::abs(metrics.at(2).toDouble() - expected.distance) < 1e-6 &&
                                  metrics.at(3).toDouble() == 5120.0,
                          legacy ? "an old distance row was not split into reach, checkpoints and distance"
                                 : "a distance row does not show reach, checkpoints and distance");
        }
    }
    return okay;
}

// A script target's row: one column per objective, then when it was judged.
bool TestScriptedHistoryDisplay() {
    using forevertas::app::SearchSessionStore;
    QTemporaryDir directory;
    forevertas::SearchRequest request{"", ""};
    request.evaluationTarget.id = forevertas::kScriptedTargetEvaluationId;
    request.evaluationTarget.settings["script"] = "# objectives\ncar.speed\n\n-car.y";
    forevertas::SearchLiveUpdate result;
    result.bestScore = 55.0;
    result.bestEvaluationTimeMs = 4210.0;
    result.metricValues = {55.02921677, -12.5};
    result.objectiveScores = {55.02921677, -12.5};
    SearchSessionStore::SaveAbortedCycle({{}, {}, directory.path()}, request, 0, result);
    const auto row = SearchSessionStore::Cycle(directory.path(), 0);
    const QVariantList columns = row.value("columns").toList();
    const QVariantList metrics = row.value("metrics").toList();
    bool okay = Check(columns.size() == 3 && metrics.size() == 3 &&
                              columns.at(0).toMap().value("label").toString() == QStringLiteral("Objective 1") &&
                              columns.at(1).toMap().value("label").toString() == QStringLiteral("Objective 2") &&
                              columns.at(2).toMap().value("label").toString() == QStringLiteral("At") &&
                              metrics.at(0).toDouble() == 55.02921677 && metrics.at(1).toDouble() == -12.5 &&
                              metrics.at(2).toDouble() == 4210.0,
                      "a script target's row has no At column or its values moved");
    // before a best: empty cells, not a time in an objective's column
    const QVariantMap live = SearchSessionStore::LiveRow(request, 0, forevertas::SearchLiveUpdate{});
    const QVariantList empty = live.value("metrics").toList();
    okay &= Check(empty.size() == 3 && empty.at(0).isNull() && empty.at(1).isNull() && empty.at(2).isNull(),
                  "a script target's live row before a best is not empty");
    return okay;
}

// Tree search whose passes have nothing to change (random steering with no
// steering in the base) stops and says so instead of running no attempts.
bool TestTreeSearchWithNothingToChange(const QString &packsDirectory, const QString &replayPath) {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    SetValidPaths(controller, packsDirectory, replayPath);
    controller.setBaseInputScript(QStringLiteral("0.00 press up"));
    controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
    controller.setSearchAlgorithmId(QString::fromLatin1(forevertas::kTreeSearchId));
    controller.setModifierPassSetting(0, QStringLiteral("minTimeMs"), QStringLiteral("0"));
    controller.setModifierPassSetting(0, QStringLiteral("maxTimeMs"), QStringLiteral("500"));
    controller.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("0"));
    controller.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("500"));
    controller.setAutoRestartAttemptsEnabled(true);
    controller.setAutoRestartAttempts(QStringLiteral("3"));
    if (!Check(controller.canStart(), "tree fixture with nothing to change was invalid")) return false;
    controller.startSearch();
    const bool stopped = WaitUntil([&]() { return !controller.running(); }, 20000);
    if (!stopped) {
        controller.stopSearch();
        WaitUntil([&]() { return !controller.running(); }, 20000);
    }
    return Check(stopped && controller.failureDiagnostic().value("category") ==
                                    QStringLiteral("nothing-to-change"),
                 ("a tree search with nothing to change did not stop and say so: " +
                  controller.statusText().toStdString()).c_str());
}

bool TestAutorestartWithoutEligibleResult(const QString &packsDirectory,
                                         const QString &replayPath) {
    bool okay = true;
    // every search kind keeps restarting (Tree search and Adaptive escalation too)
    const std::pair<QString, QString> cases[] = {
            {QStringLiteral("attempts"), QString::fromLatin1(forevertas::kBasicBruteForceSearchId)},
            {QStringLiteral("duration"), QString::fromLatin1(forevertas::kBasicBruteForceSearchId)},
            {QStringLiteral("stall"), QString::fromLatin1(forevertas::kBasicBruteForceSearchId)},
            {QStringLiteral("duration,attempts"), QString::fromLatin1(forevertas::kBasicBruteForceSearchId)},
            {QStringLiteral("attempts"), QString::fromLatin1(forevertas::kTreeSearchId)},
            {QStringLiteral("attempts"), QString::fromLatin1(forevertas::kAdaptiveEscalationSearchId)}};
    for (const auto &[mode, algorithm] : cases) {
        {
            ClearSettings();
            SearchController controller(&Setup(), &TestTas());
            SetValidPaths(controller, packsDirectory, replayPath);
            controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
            controller.setSearchAlgorithmId(algorithm);
            if (algorithm == QString::fromLatin1(forevertas::kBasicBruteForceSearchId)) {
                controller.setBaseInputScript(QStringLiteral("0.00 press up"));
                controller.setModifierPassSetting(0, QStringLiteral("minTimeMs"), QStringLiteral("0"));
                controller.setModifierPassSetting(0, QStringLiteral("maxTimeMs"), QStringLiteral("20"));
                controller.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("0"));
                controller.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("20"));
            } else {
                // a tree grows from the replay's own run, with the default windows
                controller.extractReplayInputs();
                if (!Check(WaitUntil([&]() { return !controller.baseInputScript().isEmpty(); }, 20000),
                           "the replay's inputs did not load")) {
                    return false;
                }
            }
            controller.setConditionScript(QStringLiteral("iterations > 1000000000000"));
            controller.setAutoRestartTimeEnabled(mode.contains(QStringLiteral("duration")));
            controller.setAutoRestartAttemptsEnabled(mode.contains(QStringLiteral("attempts")));
            controller.setAutoRestartStallEnabled(mode.contains(QStringLiteral("stall")));
            controller.setAutoRestartAttempts(QStringLiteral("3"));
            controller.setAutoRestartDuration(QStringLiteral("00:00:01"));
            controller.setAutoRestartStall(QStringLiteral("00:00:01"));
            int restarts = 0;
            QSignalSpy completions(&controller, &SearchController::searchCompleted);
            QObject::connect(&controller, &SearchController::statusChanged, &controller, [&]() {
                if (controller.statusText() == QStringLiteral("Starting restart 1...")) restarts = 1;
                if (controller.statusText() == QStringLiteral("Starting restart 2...")) {
                    restarts = 2;
                    controller.stopSearch();
                }
            });
            if (!Check(controller.canStart(), "empty autorestart fixture was invalid")) return false;
            controller.startSearch();
            const bool stopped = WaitUntil([&]() { return !controller.running(); }, 30000);
            if (!stopped) {
                controller.stopSearch();
                WaitUntil([&]() { return !controller.running(); }, 30000);
            }
            okay &= Check(stopped && restarts >= 2 && controller.cycleRows().isEmpty() &&
                          completions.isEmpty() && controller.statusText() != QStringLiteral("Search failed"),
                          ("empty cycles failed to restart, ignored Stop, or saved a fake result: " +
                           algorithm.toStdString() + ", " + mode.toStdString() + " (stopped " +
                           (stopped ? "yes" : "no") + ", restarts " + std::to_string(restarts) + ", rows " +
                           std::to_string(controller.cycleRows().size()) + ", status " +
                           controller.statusText().toStdString() + ")").c_str());
        }
    }
    return okay;
}

bool TestAutorestartHistory(const QString &packsDirectory,
                            const QString &replayPath) {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    SetValidPaths(controller, packsDirectory, replayPath);
    controller.setBaseInputScript(QStringLiteral("0.00 press up"));
    controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
    controller.setRandomizeSeedsOnStart(false);
    controller.setModifierPassSetting(0, QStringLiteral("minTimeMs"),
                                      QStringLiteral("0"));
    controller.setModifierPassSetting(0, QStringLiteral("maxTimeMs"),
                                      QStringLiteral("20"));
    controller.setEvaluationTargetSetting(QStringLiteral("minTimeMs"),
                                          QStringLiteral("0"));
    controller.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"),
                                          QStringLiteral("20"));
    controller.setAutoRestartAttemptsEnabled(true);
    controller.setAutoRestartAttempts(QStringLiteral("3"));
    int sessionResets = 0;
    QObject::connect(&controller, &SearchController::searchSessionReset,
                     &controller, [&sessionResets]() { ++sessionResets; });
    // each restart starts with no best of its own: the last one's is gone
    int restartsStarted = 0;
    int staleBests = 0;
    QObject::connect(&controller, &SearchController::statusChanged, &controller, [&]() {
        if (!controller.statusText().startsWith(QStringLiteral("Starting restart"))) return;
        ++restartsStarted;
        if (!controller.resultText().isEmpty() || !controller.liveRow().isEmpty()) ++staleBests;
    });
    if (!Check(controller.canStart(),
               "autorestart test configuration could not start")) {
        return false;
    }
    controller.startSearch();
    bool okay = Check(WaitUntil(
            [&controller]() { return controller.cycleRows().size() >= 2; },
            30000), "autorestart did not save threshold-completed cycles");
    controller.selectCycle(0);
    const auto selectedHistory = controller.selectedInputsText();
    const auto selectedRestart = controller.selectedCycleRestart();
    okay &= Check(WaitUntil([&controller]() { return controller.cycleRows().size() >= 5; }, 30000) &&
                          controller.selectedInputsText() == selectedHistory &&
                          controller.selectedCycleRestart() == selectedRestart,
                  "background cycle updates replaced an explicit history selection");
    controller.stopSearch();
    okay &= Check(WaitUntil([&controller]() {
                      return !controller.running();
                  }, 30000), "autorestart Stop did not finish and save");
    const QVariantList rows = controller.cycleRows();
    const QString firstSession = controller.selectedSessionDirectory();
    okay &= Check(restartsStarted >= 1 && staleBests == 0,
                  "a restart started showing the previous restart's best");
    okay &= Check(controller.baseInputScript() == QStringLiteral("0.00 press up"),
                  "stopping autorestart overwrote the base input script");
    okay &= Check(sessionResets == 1 && !firstSession.isEmpty(),
                  "search cycles reset previews within the same session");
    const QString selectedInputFile = rows.isEmpty() ? QString{} :
            rows.last().toMap().value(QStringLiteral("inputFile"))
                    .toString();
    okay &= Check(rows.size() >= 2 &&
                          rows[0].toMap().value(QStringLiteral("attempts"))
                                  .toLongLong() == 3 &&
                          rows[1].toMap().value(QStringLiteral("attempts"))
                                  .toLongLong() == 3 &&
                          QFileInfo::exists(
                                  controller.selectedSessionDirectory() +
                                  '/' + selectedInputFile),
                  "cycle table lost exact attempts or selected inputs");
    if (rows.size() >= 2) {
        okay &= Check(rows[0].toMap()
                              .value(QStringLiteral("modifierSeeds")) ==
                              rows[1].toMap()
                                      .value(QStringLiteral("modifierSeeds")),
                      "disabled seed randomization changed cycle seeds");
        const QVariantMap first = rows[0].toMap();
        const QVariantList columns = first.value(
                QStringLiteral("columns")).toList();
        const QVariantList values = first.value(
                QStringLiteral("metrics")).toList();
        okay &= Check(columns.size() == values.size() &&
                              columns.size() == 2 &&
                              columns[0].toMap().value(QStringLiteral("label")).toString() ==
                                      QStringLiteral("Speed") &&
                              columns[0].toMap().value(QStringLiteral("kind")).toString() ==
                                      QStringLiteral("speed") &&
                              columns[1].toMap().value(QStringLiteral("label")).toString() ==
                                      QStringLiteral("At"),
                      "saved cycle did not expose target-specific numeric metrics");
    }
    const QString metadataPath = controller.selectedSessionDirectory() +
            QStringLiteral("/restart-000000.json");
    okay &= Check(QFileInfo::exists(metadataPath),
                  "cycle metadata was not saved atomically");
    SearchController restored(&Setup(), &TestTas());
    SetValidPaths(restored, packsDirectory, replayPath);
    okay &= Check(restored.sessionOptions().isEmpty(), "a new controller read the map's sessions before they were asked");
    restored.listSessions();
    okay &= Check(restored.cycleRows().size() >= 2 &&
                          !restored.sessionOptions().isEmpty(),
                  "saved map sessions did not reload");
    if (restored.cycleRows().size() >= 2) {
        restored.selectCycle(0);
        const QString firstFile = restored.cycleRows()[0].toMap()
                                          .value(QStringLiteral("inputFile"))
                                          .toString();
        okay &= Check(restored.selectedInputsText() ==
                              forevertas::app::SearchSessionStore::Inputs(
                                      restored.selectedSessionDirectory(),
                                      firstFile) &&
                              !restored.selectedInputsText().isEmpty(),
                      "selecting a saved row did not load its inputs");
        QSignalSpy basePreview(&restored, &SearchController::basePreviewRequested);
        const QVariantList restoredRows = restored.cycleRows();
        restored.previewBaseInputs();
        okay &= Check(basePreview.size() == 1 && restored.selectedCycleRestart() == -1 &&
                              restored.selectedInputsText().isEmpty() &&
                              restored.cycleRows() == restoredRows,
                      "previewing the base inputs left a history row selected");
    }
    controller.startSearch();
    okay &= Check(sessionResets == 2 && controller.cycleRows().isEmpty() &&
                          controller.selectedInputsText().isEmpty() &&
                          controller.selectedSessionDirectory().isEmpty(),
                  "new search retained the previous session's history");
    okay &= Check(WaitUntil([&controller]() {
                      return !controller.selectedSessionDirectory().isEmpty();
                  }, 30000), "new session was not announced before completion");
    const QString newSession = controller.selectedSessionDirectory();
    int previousIndex = -1;
    const QVariantList sessions = controller.sessionOptions();
    for (int i = 0; i < sessions.size(); ++i) {
        if (sessions[i].toMap().value(QStringLiteral("directory")).toString() ==
            firstSession) previousIndex = i;
    }
    controller.selectSession(previousIndex);
    okay &= Check(controller.selectedSessionDirectory() == newSession &&
                          newSession != firstSession && sessionResets == 2,
                  "history selection replaced a running search session");
    controller.stopSearch();
    okay &= Check(WaitUntil([&controller]() { return !controller.running(); },
                           30000), "second session did not stop");
    controller.selectSession(previousIndex);
    okay &= Check(controller.selectedSessionDirectory() == firstSession &&
                          sessionResets == 3 && !controller.cycleRows().isEmpty(),
                  "switching sessions did not reset previews and restore history");
    controller.selectSession(previousIndex);
    okay &= Check(sessionResets == 3,
                  "reselecting the same session cleared its previews");
    return okay;
}

// The results folder goes away while restarts run: the search goes on, and
// what it found meanwhile is saved once the folder is back.
bool TestAutorestartWithoutItsFolder(const QString &packsDirectory, const QString &replayPath) {
#if defined(Q_OS_WIN)
    // (a folder with an open file cannot be renamed there)
    Q_UNUSED(packsDirectory)
    Q_UNUSED(replayPath)
    return true;
#else
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    SetValidPaths(controller, packsDirectory, replayPath);
    controller.setBaseInputScript(QStringLiteral("0.00 press up"));
    controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
    controller.setModifierPassSetting(0, QStringLiteral("minTimeMs"), QStringLiteral("0"));
    controller.setModifierPassSetting(0, QStringLiteral("maxTimeMs"), QStringLiteral("20"));
    controller.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("0"));
    controller.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("20"));
    controller.setAutoRestartAttemptsEnabled(true);
    controller.setAutoRestartAttempts(QStringLiteral("3"));
    int started = 0;
    QObject::connect(&controller, &SearchController::statusChanged, &controller, [&]() {
        if (controller.statusText().startsWith(QStringLiteral("Starting restart"))) ++started;
    });
    QString folder;
    QObject::connect(&controller, &SearchController::historySessionCreated, &controller,
                     [&](const QString &, const QString &directory) { folder = directory; });
    QSignalSpy problems(&controller, &SearchController::resultSaveProblem);
    QSignalSpy completions(&controller, &SearchController::searchCompleted);
    if (!Check(controller.canStart(), "the search without its folder cannot start")) return false;
    controller.startSearch();
    bool okay = Check(WaitUntil([&] { return controller.cycleRows().size() >= 1; }, 30000), "no restart was saved");
    const QString away = folder + QStringLiteral("-away");
    // (a file in its place, so that nothing makes the folder again)
    QFile block(folder);
    okay &= Check(QFile::rename(folder, away) && block.open(QIODevice::WriteOnly), "the results folder could not be moved away");
    block.close();
    okay &= Check(WaitUntil([&] { return !problems.isEmpty(); }, 30000), "results that cannot be saved were not told");
    const int before = started;
    okay &= Check(WaitUntil([&] { return started >= before + 3; }, 30000) && controller.running() && problems.size() == 1,
                  "the search did not go on without its results folder");
    okay &= Check(block.remove() && QFile::rename(away, folder), "the results folder could not come back");
    const int back = started;
    okay &= Check(WaitUntil([&] { return started >= back + 2; }, 30000), "the search ended when its folder came back");
    controller.stopSearch();
    okay &= Check(WaitUntil([&] { return !controller.running(); }, 30000), "the search did not stop");
    const std::vector<std::uint64_t> saved = forevertas::app::SearchSessionStore::RestartNumbers(folder);
    bool whole = saved.size() >= 5u;
    for (std::size_t i = 0; i < saved.size(); ++i) whole = whole && saved[i] == i;
    okay &= Check(whole, "a restart finished while the folder was away is missing");
    okay &= Check(problems.size() == 1, "a loss was told although every result was saved");
    // (stopped as a restart began, there is no result of its own: no completion)
    okay &= Check(controller.statusText() == QStringLiteral("Search stopped") && completions.size() <= 1,
                  "the search did not end as a stopped one");
    return okay;
#endif
}

bool TestDurationAutorestartAndSaveFailure(
        const QString &packsDirectory, const QString &replayPath) {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    SetValidPaths(controller, packsDirectory, replayPath);
    controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
    controller.setRandomizeSeedsOnStart(true);
    controller.setModifierPassSetting(0, QStringLiteral("minTimeMs"),
                                      QStringLiteral("0"));
    controller.setModifierPassSetting(0, QStringLiteral("maxTimeMs"),
                                      QStringLiteral("20"));
    controller.setEvaluationTargetSetting(QStringLiteral("minTimeMs"),
                                          QStringLiteral("0"));
    controller.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"),
                                          QStringLiteral("20"));
    controller.setAutoRestartTimeEnabled(true);
    controller.setAutoRestartDuration(QStringLiteral("00:00:01"));
    const QString previousSession =
            controller.selectedSessionDirectory();
    controller.startSearch();
    bool okay = Check(WaitUntil(
            [&controller, &previousSession]() {
                return controller.selectedSessionDirectory() !=
                               previousSession &&
                        controller.cycleRows().size() >= 2;
            },
            30000), "duration autorestart did not complete two cycles");
    controller.stopSearch();
    okay &= Check(WaitUntil([&controller]() {
                      return !controller.running();
                  }, 30000), "duration autorestart did not stop");
    const QVariantList rows = controller.cycleRows();
    if (rows.size() >= 2) {
        okay &= Check(rows[0].toMap().value(QStringLiteral("attempts"))
                                      .toLongLong() > 0 &&
                              rows[1].toMap().value(QStringLiteral("attempts"))
                                      .toLongLong() > 0,
                      "duration cycles ended before any attempts");
        okay &= Check(rows[0].toMap()
                              .value(QStringLiteral("modifierSeeds")) !=
                              rows[1].toMap()
                                      .value(QStringLiteral("modifierSeeds")),
                      "enabled seed randomization reused cycle seeds");
    }

    forevertas::SearchRequest request{
            packsDirectory.toUtf8().toStdString(),
            replayPath.toUtf8().toStdString()};
    request.backend = forevertas::PhysicsBackend::OptimizedCpu;
    request.modifiers[0].settings["minTimeMs"] = "0";
    request.modifiers[0].settings["maxTimeMs"] = "20";
    request.evaluationTarget.settings["minTimeMs"] = "0";
    request.evaluationTarget.settings["maxTimeMs"] = "20";
    forevertas::SearchRunControl control;
    control.iterationLimit = 0u;
    control.sampleBestTimeline = false;
    const forevertas::SearchResult result =
            forevertas::RunSearch(request, &control);
    QTemporaryDir root;
    QFile blocked(root.filePath(QStringLiteral("blocked")));
    auto largeResult = result;
    largeResult.iterations = UINT64_MAX;
    forevertas::app::SearchSessionStore::SaveCycle({{}, {}, root.path()}, request, 0u, largeResult);
    const auto exactRows = forevertas::app::SearchSessionStore::Cycles(root.path());
    okay &= Check(exactRows.size() == 1 && exactRows.front().toMap()
                          .value(QStringLiteral("attemptsExact")).toString() ==
                          QStringLiteral("18446744073709551615") &&
                          exactRows.front().toMap().value(QStringLiteral("attemptsText")).toString() ==
                          QStringLiteral("18447Q") &&
                          exactRows.front().toMap().value(QStringLiteral("attemptsExactText")).toString() ==
                          QStringLiteral("18,446,744,073,709,551,615"),
                  "saved count lost uint64 precision or compact display");
    okay &= Check(blocked.open(QIODevice::WriteOnly),
                  "could not prepare save failure fixture");
    blocked.close();
    bool failedActionably = false;
    try {
        forevertas::app::SearchSessionStore::SaveCycle(
                {{}, {}, blocked.fileName()}, request, 0u, result);
    } catch (const std::exception &error) {
        failedActionably = QString::fromUtf8(error.what())
                                    .contains(QStringLiteral("Could not save"));
    }
    okay &= Check(failedActionably,
                  "cycle save failure was silently discarded");
    return okay;
}

bool TestMetricsWhenConditionExcludesBaseline(
        const QString &packsDirectory,
        const QString &replayPath) {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    SetValidPaths(controller, packsDirectory, replayPath);
    controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
    // (the CPU on one thread: CPU Optimized)
    Prefs().setCpuWorkerCount(QStringLiteral("1"));
    controller.setModifierPassSetting(
            0,
            QStringLiteral("minTimeMs"),
            QStringLiteral("0"));
    controller.setModifierPassSetting(
            0,
            QStringLiteral("maxTimeMs"),
            QStringLiteral("20"));
    controller.setEvaluationTargetSetting(
            QStringLiteral("minTimeMs"),
            QStringLiteral("0"));
    controller.setEvaluationTargetSetting(
            QStringLiteral("maxTimeMs"),
            QStringLiteral("20"));
    controller.setConditionScript(
            QStringLiteral("iterations > 1000000000000"));
    if (!Check(controller.canStart(),
               "baseline-excluding condition did not enable search")) {
        return false;
    }

    controller.startSearch();
    bool okay = Check(
            WaitUntil(
                    [&controller]() {
                        return controller.running() &&
                                controller.statusText() ==
                                        QStringLiteral("Searching...") &&
                                controller.liveMetricsVisible() &&
                                !controller.iterationCountText().isEmpty() &&
                                controller.iterationCountText() !=
                                        QStringLiteral("0.00") &&
                                !controller.throughputText().isEmpty() &&
                                !controller.elapsedText().isEmpty() &&
                                controller.resultText().isEmpty() &&
                                controller.bestInputsText().isEmpty();
                    },
                    30000),
            "live metrics stayed hidden while the condition excluded all "
            "current candidates");

    controller.stopSearch();
    okay &= Check(
            WaitUntil([&controller]() { return !controller.running(); },
                      30000),
            "baseline-excluding metrics test did not stop cleanly");
    return okay;
}

bool TestAutomaticPacksDetection() {
    ClearSettings();
    QTemporaryDir root;
    if (!root.isValid()) return Check(false, "failed to create search root");
    const QString packs = root.filePath(QStringLiteral(
            "Games/prefix/drive_c/Program Files (x86)/"
            "TmUnitedForever/Packs"));
    if (!QDir().mkpath(packs)) {
        return Check(false, "failed to create detected Packs directory");
    }
    QFile packList(QDir(packs).filePath(QStringLiteral("packlist.dat")));
    if (!packList.open(QIODevice::WriteOnly)) {
        return Check(false, "failed to create packlist.dat");
    }
    packList.write("test");
    packList.close();
    const QString pattern = root.filePath(QStringLiteral(
            "Games/*/drive_c/Program Files (x86)/TmUnitedForever/Packs"));
    const QString canonical = QFileInfo(packs).canonicalFilePath();

    SearchController controller(&Setup(), &TestTas());
    QSignalSpy spy(&Prefs(),
                   &forevertas::app::AppPreferences::autoDetectedPacksDirectoryChanged);
    QThread *publicationThread = nullptr;
    QObject::connect(
            &Prefs(),
            &forevertas::app::AppPreferences::autoDetectedPacksDirectoryChanged,
            &controller,
            [&]() { publicationThread = QThread::currentThread(); });
    const QStringList patterns{pattern};
    Prefs().detectPacksDirectory(&patterns);
    bool okay = Check(Prefs().autoDetectedPacksDirectory().isEmpty(),
                      "automatic detection blocked construction");
    okay &= Check(spy.wait(2000),
                  "automatic detection did not publish asynchronously");
    okay &= Check(Prefs().autoDetectedPacksDirectory() == canonical,
                  "automatic detection proposed the wrong path");
    okay &= Check(publicationThread == controller.thread(),
                  "automatic detection published off the controller thread");
    Prefs().applyAutoDetectedPacksDirectory();
    okay &= Check(Prefs().packsDirectory() == canonical &&
                          Prefs().autoDetectedPacksDirectory().isEmpty(),
                  "Apply did not activate and hide the detected path");
    return okay;
}

}  // namespace


// Saving results: the file name pattern and the restart goal's values.
bool TestResultNamesAndGoals() {
    using forevertas::app::ParseRestartGoal;
    using forevertas::app::ResultFileStem;
    using forevertas::app::RestartGoal;
    using forevertas::app::RestartGoalReached;
    bool okay = true;
    const QDateTime when(QDate(2026, 11, 16), QTime(18, 5, 9));
    const QJsonArray columns{QJsonObject{{"label", "Finish time"}, {"kind", "finishTime"}, {"better", "lower"}}};
    const QJsonArray metrics{23450000000.0};
    okay &= Check(ResultFileStem({}, QStringLiteral("A01"), 7, when, columns, metrics) ==
                          QStringLiteral("restart-000007"),
                  "an empty file name pattern does not give restart-000007");
    const QString named = ResultFileStem(QStringLiteral("{map} r{restart} {result} {date} {time}"),
                                         QStringLiteral("$o$fffA01:Race"), 12, when, columns, metrics);
    okay &= Check(named == QStringLiteral("A01_Race r000012 23.450 2026-11-16 18-05-09"),
                  "the file name pattern was not filled in as expected");
    if (named != QStringLiteral("A01_Race r000012 23.450 2026-11-16 18-05-09"))
        std::cerr << "  got " << named.toStdString() << '\n';
    okay &= Check(ResultFileStem(QStringLiteral(" ... "), QStringLiteral("A01"), 3, when, columns, metrics) ==
                          QStringLiteral("restart-000003"),
                  "a pattern that leaves no name did not fall back to restart-000003");
    // Windows takes these names, alone or before a dot, for its devices
    const auto fixed = [&](const char *name) {
        return ResultFileStem(QStringLiteral("{map}"), QString::fromLatin1(name), 3, when, columns, metrics);
    };
    okay &= Check(fixed("AUX") == QStringLiteral("AUX_") && fixed("con") == QStringLiteral("con_") &&
                          fixed("Com1.best") == QStringLiteral("Com1_.best") && fixed("nul .x") == QStringLiteral("nul_ .x") &&
                          fixed("LPT\xb2") == QString::fromLatin1("LPT\xb2_") && fixed("CONOUT$") == QStringLiteral("CONOUT$_"),
                  "a result file is named after a Windows device");
    okay &= Check(fixed("Auxerre") == QStringLiteral("Auxerre") && fixed("COM10") == QStringLiteral("COM10") &&
                          fixed("best con") == QStringLiteral("best con") && fixed("com") == QStringLiteral("com"),
                  "a name that is no Windows device was changed");
    okay &= Check(ResultFileStem(QStringLiteral("{result}"), QStringLiteral("A01"), 3, when,
                                 QJsonArray{QJsonObject{{"label", "Speed"}, {"kind", "speed"}, {"better", "higher"}}},
                                 QJsonArray{25.0}) == QStringLiteral("90.00"),
                  "{result} of a speed is not its km/h");
    // goals typed as the table shows them
    okay &= Check(ParseRestartGoal(QStringLiteral("speed"), QStringLiteral("90")).value_or(0) == 25.0 &&
                          ParseRestartGoal(QStringLiteral("time"), QStringLiteral("1:02.5")).value_or(0) == 62500.0 &&
                          ParseRestartGoal(QStringLiteral("finishTime"), QStringLiteral("23.45")).value_or(0) ==
                                  23.45e9 &&
                          ParseRestartGoal(QStringLiteral("distance"), QStringLiteral("1.5")).value_or(0) == 1.5 &&
                          !ParseRestartGoal(QStringLiteral("distance"), QStringLiteral("far")),
                  "restart goals were not read in the table's units");
    // and with the decimal comma of a French keyboard; what could be a
    // thousand is a number only where the comma is the decimal sign
    {
        const QLocale before;
        for (const QLocale::Language language : {QLocale::French, QLocale::English}) {
            QLocale::setDefault(QLocale(language));
            okay &= Check(ParseRestartGoal(QStringLiteral("distance"), QStringLiteral("82,5")).value_or(0) == 82.5 &&
                                  ParseRestartGoal(QStringLiteral("time"), QStringLiteral("1:02,5")).value_or(0) ==
                                          62500.0 &&
                                  ParseRestartGoal(QStringLiteral("distance"), QStringLiteral("1,000")).value_or(0) ==
                                          (language == QLocale::French ? 1.0 : 0.0),
                          "a restart goal's decimal comma was not read");
            const auto limit = [](const QString &text) {
                const QVariantList draft{QVariantMap{{"name", "far"}, {"min", "0"}, {"max", "10"}}};
                return forevertas::app::ScriptBank::Instance()
                        .withDraft(draft, 0, QStringLiteral("max"), text)
                        .value(0).toMap().value(QStringLiteral("max")).toString();
            };
            okay &= Check(limit(QStringLiteral("2,5")) == QStringLiteral("2.5") &&
                                  limit(QStringLiteral("far")) == QStringLiteral("10"),
                          "a script input's limit was not read as a number");
        }
        QLocale::setDefault(before);
    }
    const RestartGoal fast{0, 25.0, true};
    const RestartGoal near{1, 2.0, false};
    const QVariantMap row{{"metrics", QVariantList{30.0, 2.5}}};
    const QVariantMap unreached{{"metrics", QVariantList{QVariant::fromValue(nullptr), 1.0}}};
    okay &= Check(RestartGoalReached(fast, row) && !RestartGoalReached(near, row) &&
                          RestartGoalReached(near, unreached) &&
                          !RestartGoalReached(RestartGoal{0, 1.0, false}, unreached),
                  "a restart goal was judged reached or not wrongly");
    return okay;
}

// A search on a point target that improves often (steering inserted, the
// point far from the car), short attempts.
void SetImprovingSearch(SearchController &controller, const QString &packsDirectory,
                        const QString &replayPath) {
    // This group tests timer semantics and saved results, not parallel scaling.
    // hardware_concurrency() would otherwise build one simulator per host CPU
    // even on CI workers with just one or two CPUs in their assigned affinity.
    Prefs().setCpuWorkerCount(QStringLiteral("1"));
    SetValidPaths(controller, packsDirectory, replayPath);
    controller.setBaseInputScript(QStringLiteral("0.00 press up"));
    controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
    controller.setSimulationHorizonMs(QStringLiteral("1100"));
    controller.setModifierPassId(0, QStringLiteral("input-insertion"));
    for (const auto &[key, value] : std::vector<std::pair<const char *, const char *>>{
                 {"minTimeMs", "0"}, {"maxTimeMs", "500"}, {"steerEnabled", "true"},
                 {"steerMode", "absolute"}, {"steerMinCount", "1"}, {"steerMaxCount", "2"},
                 {"steerMaxHoldMs", "500"}})
        controller.setModifierPassSetting(0, QString::fromLatin1(key), QString::fromLatin1(value));
    controller.setEvaluationTargetId(QStringLiteral("point-target"));
    controller.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("500"));
    controller.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("1000"));
}

// "Also restart when the best reaches": each restart ends at its first
// improvement past the goal, long before its hour is up.
bool TestRestartGoal(const QString &packsDirectory, const QString &replayPath) {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    SetImprovingSearch(controller, packsDirectory, replayPath);
    controller.setAutoRestartTimeEnabled(true);
    controller.setAutoRestartDuration(QStringLiteral("01:00:00"));
    controller.setAutoRestartGoalEnabled(true);
    const QVariantList goalColumns = controller.restartGoalColumns();
    bool okay = Check(goalColumns.size() == 1 &&
                              goalColumns[0].toMap().value(QStringLiteral("label")) == QStringLiteral("Distance") &&
                              goalColumns[0].toMap().value(QStringLiteral("unit")) == QStringLiteral("m"),
                      "the point target's goal column is not its distance in m");
    controller.setAutoRestartGoal(QStringLiteral("far"));
    okay &= Check(!controller.canStart() &&
                          controller.validationMessage().contains(QStringLiteral("not a number")),
                  "a restart goal that is not a number was accepted");
    controller.setAutoRestartGoal(QStringLiteral("1000000000"));
    if (!Check(controller.canStart(), "the restart goal search could not start")) {
        std::cerr << "  " << controller.validationMessage().toStdString() << '\n';
        return false;
    }
    QElapsedTimer clock;
    clock.start();
    controller.startSearch();
    okay &= Check(WaitUntil([&]() { return controller.cycleRows().size() >= 3; }, 20000),
                  "restarts did not end when their best reached the goal");
    const qint64 elapsed = clock.elapsed();
    controller.stopSearch();
    okay &= Check(WaitUntil([&]() { return !controller.running(); }, 20000), "the goal search did not stop");
    const QVariantList rows = controller.cycleRows();
    for (int index = 0; index + 1 < rows.size(); ++index) {
        const QVariantMap row = rows[index].toMap();
        okay &= Check(!row.value(QStringLiteral("aborted")).toBool() &&
                              row.value(QStringLiteral("metrics")).toList().value(0).toDouble() <= 1e9,
                      "a restart ended by the goal was not saved with a reached best");
    }
    std::cout << "restart goal: " << rows.size() << " restarts in " << elapsed << " ms\n";
    return okay;
}

// "After a time without a better run": a restart ends that long after its
// last improvement, not while it is still improving.
bool TestRestartWithoutImprovement(const QString &packsDirectory, const QString &replayPath) {
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    SetImprovingSearch(controller, packsDirectory, replayPath);
    controller.setAutoRestartStallEnabled(true);
    controller.setAutoRestartStall(QStringLiteral("00:00:02"));
    if (!Check(controller.canStart(), "the search without improvement could not start")) return false;
    const auto started = std::chrono::steady_clock::now();
    const auto since = [started](std::chrono::steady_clock::time_point when) {
        return static_cast<qint64>(std::chrono::duration_cast<std::chrono::milliseconds>(when - started).count());
    };
    // each restart's start and its last improvement (ms since the start)
    std::vector<std::pair<qint64, qint64>> restarts{{0, 0}};
    QObject::connect(&controller, &SearchController::searchImprovement, &controller,
                     [&](const forevertas::app::SearchImprovementPtr &improvement) {
                         if (improvement && improvement->restartNumber + 1 == restarts.size())
                             restarts.back().second = since(improvement->generatedAt);
                     });
    QObject::connect(&controller, &SearchController::statusChanged, &controller, [&]() {
        if (controller.statusText() == QStringLiteral("Starting restart %1...").arg(restarts.size())) {
            const qint64 now = since(std::chrono::steady_clock::now());
            restarts.push_back({now, now});
        }
    });
    controller.startSearch();
    bool okay = Check(WaitUntil([&]() { return restarts.size() >= 3; }, 30000),
                      "restarts did not end after 2 s without a better run");
    controller.stopSearch();
    okay &= Check(WaitUntil([&]() { return !controller.running(); }, 20000), "the search did not stop");
    for (std::size_t index = 0; index + 1 < restarts.size() && index < 2; ++index) {
        const qint64 quiet = restarts[index + 1].first - std::max(restarts[index].first, restarts[index].second);
        std::cout << "restart " << index << ": last better run at " << restarts[index].second - restarts[index].first
                  << " ms, ended " << quiet << " ms later\n";
        okay &= Check(quiet >= 1900, "a restart ended before 2 s without a better run");
    }
    return okay;
}

// "Start the timer at the first valid run": with no valid run the restart
// never ends; with a valid base it ends after its duration.
bool TestDurationFromFirstValid(const QString &packsDirectory, const QString &replayPath) {
    bool okay = true;
    for (const bool valid : {false, true}) {
        ClearSettings();
        SearchController controller(&Setup(), &TestTas());
        SetImprovingSearch(controller, packsDirectory, replayPath);
        if (!valid) controller.setConditionScript(QStringLiteral("iterations > 1000000000000"));
        controller.setAutoRestartTimeEnabled(true);
        controller.setAutoRestartDuration(QStringLiteral("00:00:01"));
        controller.setAutoRestartFromFirstValid(true);
        bool restarted = false;
        QObject::connect(&controller, &SearchController::statusChanged, &controller, [&]() {
            if (controller.statusText().startsWith(QStringLiteral("Starting restart"))) restarted = true;
        });
        if (!Check(controller.canStart(), "the first-valid timer search could not start")) return false;
        controller.startSearch();
        // Loading the replay and creating a simulator are not part of the
        // first-valid timer. On the Windows VM and under CTest contention,
        // they alone can exceed the old 3.5-second allowance.
        const bool active = WaitUntil([&]() {
            return restarted || controller.attemptCount() > 0;
        }, 20000);
        okay &= Check(active, "the timer test never observed a completed attempt or restart");
        if (active && !restarted) {
            // A valid search must eventually restart; a negative witness must
            // stay running beyond a full configured period after real work.
            const bool observed = WaitUntil([&]() { return restarted || !controller.running(); },
                                            valid ? 8000 : 1600);
            if (!valid) okay &= Check(!observed && controller.running() && controller.attemptCount() > 0,
                                      "the invalid search did not remain active through a full timer period");
        }
        controller.stopSearch();
        okay &= Check(WaitUntil([&]() { return !controller.running(); }, 20000),
                      "the first-valid timer search did not stop");
        okay &= Check(restarted == valid, valid ? "with a valid run the timed restart never came"
                                                : "with no valid run the timer still ran out");
    }
    return okay;
}

// The chosen folder and file names: every restart's inputs land there under
// the pattern, and History reads them back.
bool TestChosenResultsFolder(const QString &packsDirectory, const QString &replayPath) {
    const QByteArray environmentRoot = qgetenv("FOREVERTAS_AUTORESTARTS_ROOT");
    qunsetenv("FOREVERTAS_AUTORESTARTS_ROOT");
    QTemporaryDir folder;
    ClearSettings();
    bool okay = true;
    {
        SearchController controller(&Setup(), &TestTas());
        SetImprovingSearch(controller, packsDirectory, replayPath);
        // The fresh tab's map is identified on a thread. If that lands after
        // the search stops, History is refreshed and drops the session just
        // saved; if it lands after the second controller lists sessions, there
        // is no map to list them for. Wait for it, like a user opening History.
        okay &= Check(WaitUntil([&]() { return !TestTas().mapKey().isEmpty(); }, 30000),
                      "the replay's map was not identified");
        okay &= Check(!Prefs().resultsFolderChosen() &&
                              Prefs().resultsFolder() ==
                                      QDir::toNativeSeparators(forevertas::app::SearchSessionStore::DefaultRoot()),
                      "results are not saved to the default folder");
        Prefs().setResultsFolder(folder.path());
        Prefs().setResultFileName(QStringLiteral("{map} r{restart} {result}"));
        controller.setAutoRestartAttemptsEnabled(true);
        controller.setAutoRestartAttempts(QStringLiteral("3"));
        okay &= Check(Prefs().resultsFolderChosen() &&
                              Prefs().resultsFolder() == QDir::toNativeSeparators(folder.path()),
                      "the chosen results folder is not the one in use");
        controller.startSearch();
        okay &= Check(WaitUntil([&]() { return controller.cycleRows().size() >= 2; }, 20000),
                      "no restarts were saved to the chosen folder");
        controller.stopSearch();
        WaitUntil([&]() { return !controller.running(); }, 20000);
        const QString session = controller.selectedSessionDirectory();
        okay &= Check(session.startsWith(folder.path()), "the session was not saved in the chosen folder");
        const QStringList inputs = QDir(session).entryList({QStringLiteral("*.txt")}, QDir::Files, QDir::Name);
        okay &= Check(!inputs.isEmpty() &&
                              QRegularExpression(QStringLiteral("^.+ r000000 [0-9.]+\\.txt$"))
                                      .match(inputs.front()).hasMatch(),
                      "the restart's inputs were not named by the pattern");
        if (!inputs.isEmpty()) std::cout << "saved as " << inputs.front().toStdString() << '\n';
        controller.selectCycle(0);
        okay &= Check(!controller.selectedInputsText().isEmpty(), "History did not read a named restart's inputs");
    }
    {
        // History lists the sessions of the chosen folder
        SearchController restored(&Setup(), &TestTas());
        SetValidPaths(restored, packsDirectory, replayPath);
        restored.listSessions();
        okay &= Check(!restored.sessionOptions().isEmpty() && restored.cycleRows().size() >= 2,
                      "History did not list the sessions in the chosen folder");
        Prefs().setResultsFolder(QString());
        okay &= Check(!Prefs().resultsFolderChosen(), "Default did not go back to the default folder");
    }
    ClearSettings();
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", environmentRoot);
    return okay;
}

// A real native optimized search owned by a disposable child. The parent
// terminates it while still running, without calling Stop or the destructor.
int RunCrashRecoveryChild(const QString &packs, const QString &replay, const QString &root, bool valid) {
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.toUtf8());
    ClearSettings();
    SearchController controller(&Setup(), &TestTas());
    SetImprovingSearch(controller, packs, replay);
    if (!valid) controller.setConditionScript(QStringLiteral("car.position.y > 1e9"));
    if (!Check(controller.canStart(), "crash-recovery fixture cannot start")) return 1;
    controller.startSearch();
    if (!Check(WaitUntil([&] {
                    return controller.running() && !controller.searchSessionDirectory().isEmpty() &&
                           controller.attemptCount() > 25 &&
                           (!valid || (!controller.bestInputsText().isEmpty() && !controller.liveRow().isEmpty()));
                }, 18000), "crash-recovery fixture never reached a live search")) return 1;
    // Allow a bounded checkpoint interval to elapse after a real result. No
    // action from the parent calls shutdown, or triggers the save itself.
    QTest::qWait(1600);
    if (!controller.running()) return 1;
    const QByteArray signal = QJsonDocument(QJsonObject{
        {"directory", controller.searchSessionDirectory()},
        {"attempts", controller.attemptCount()},
        {"eligible", !controller.liveRow().isEmpty()}
    }).toJson(QJsonDocument::Compact);
    std::cout << "CRASH_RECOVERY_WITNESS " << signal.constData() << std::endl;
    return QCoreApplication::exec();
}

bool TestSearchHistoryAfterProcessLoss(const QString &packs, const QString &replay) {
    using namespace forevertas::app;
    QTemporaryDir root;
    if (!root.isValid()) return false;
    bool okay = true;
    for (const bool valid : {true, false}) {
        const QString resultsRoot = root.filePath(valid ? QStringLiteral("eligible") : QStringLiteral("ineligible"));
        if (!QDir().mkpath(resultsRoot)) return false;
        QProcess child;
        child.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        child.start(QCoreApplication::applicationFilePath(),
                    {QStringLiteral("--crash-recovery-child"), packs, replay, resultsRoot,
                     valid ? QStringLiteral("eligible") : QStringLiteral("ineligible")});
        if (!child.waitForStarted(4000)) return false;
        QByteArray stdoutBytes;
        QJsonObject witness;
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < 24000 && child.state() != QProcess::NotRunning && witness.isEmpty()) {
            child.waitForReadyRead(200);
            stdoutBytes += child.readAllStandardOutput();
            for (const QByteArray &line : stdoutBytes.split('\n')) {
                const QByteArray prefix("CRASH_RECOVERY_WITNESS ");
                if (line.startsWith(prefix)) witness = QJsonDocument::fromJson(line.mid(prefix.size())).object();
            }
        }
        const QString session = witness.value("directory").toString();
        const bool stillWorking = child.state() == QProcess::Running;
        child.kill();
        const bool terminated = child.waitForFinished(7000);
        if (!Check(stillWorking && terminated &&
                           (child.exitStatus() == QProcess::CrashExit || child.exitCode() != 0) &&
                           session.startsWith(resultsRoot + '/') && witness.value("attempts").toDouble() > 25 &&
                           witness.value("eligible").toBool() == valid,
                   "disposable process must be killed with an actual search and known eligibility")) return false;
        okay &= Check(SearchSessionStore::RestartNumbers(session).empty(),
                      "crashed search did not exit via the normal save route");
        std::cout << (valid ? "eligible" : "ineligible") << " child killed after "
                  << witness.value("attempts").toInt() << " attempts, no final restart file" << std::endl;
        QFile snapshot(session + QStringLiteral("/.live-restart-v1.json"));
        QString checkpointInputs;
        if (snapshot.open(QIODevice::ReadOnly)) {
            const auto journal = QJsonDocument::fromJson(snapshot.readAll()).object();
            checkpointInputs = journal.value("inputs").toString();
            snapshot.close();
        }
        okay &= Check(valid == !checkpointInputs.isEmpty(), "journal must hold inputs only for an eligible result");
        const QString map = SearchSessionStore::Session(session).value(QStringLiteral("mapKey")).toString();
        if (!Check(!map.isEmpty(), "crash fixture did not save its session metadata")) return false;
        qputenv("FOREVERTAS_AUTORESTARTS_ROOT", resultsRoot.toUtf8());
        HistoryModel history(nullptr, nullptr);
        history.setMapKey(map);
        history.setHistoryShown(true);
        okay &= Check(WaitUntil([&] { return history.prepareLocalListing(); }, 6000),
                      "History did not finish loading after the crash");
        if (!valid) {
            okay &= Check(history.searchCount() == 0, "an ineligible search must not create recovery History");
            continue;
        }
        if (!Check(history.searchCount() == 1, "History lost the eligible active search after abrupt termination")) {
            okay = false;
            continue;
        }
        history.setSearch(session);
        okay &= Check(WaitUntil([&] { return !history.readingRows(); }, 6000) && history.count() == 1,
                      "History did not list one recovered restart");
        const auto row = history.get(0);
        okay &= Check(row.value(QStringLiteral("record")).toMap().value(QStringLiteral("recovered")).toBool() &&
                              row.value(QStringLiteral("aborted")).toBool() &&
                              !checkpointInputs.isEmpty() && history.inputsOf(0) == checkpointInputs,
                      "the recovered row was not marked as interrupted or lost its saved input script");
        history.reload();
        okay &= Check(WaitUntil([&] { return history.prepareLocalListing() && history.count() == 1; }, 6000),
                      "re-opening History lost or duplicated the recovered restart");
    }
    return okay;
}

bool TestRecoveryJournalOwnership() {
    using namespace forevertas;
    using namespace forevertas::app;
    QTemporaryDir directory;
    if (!directory.isValid()) return false;
    const SearchSessionLocation location{QString(), QString(), directory.path()};
    const QString checkpoint = directory.filePath(QStringLiteral(".live-restart-v1.json"));
    const QString inputScript = QStringLiteral("0.00 press up\n");
    SearchRequest request("packs", "replay");
    SearchLiveUpdate live;
    live.bestScore = 88.25;
    live.iterations = 51;
    const auto row = SearchSessionStore::LiveRow(request, 5, live);
    QVariantMap official;
    {
        SearchRecoveryJournal active(location);
        active.Publish(5, row, inputScript);
        if (!Check(WaitUntil([&] { return QFileInfo::exists(checkpoint); }, 4000), "the recovery writer never checkpointed")) return false;
        SearchSessionStore::RecoverInterrupted(directory.path());
        if (!Check(SearchSessionStore::Cycle(directory.path(), 5).isEmpty(),
                   "History promoted a still-live session's checkpoint")) return false;
        // Crash window: the normal save succeeded, but journal cleanup did
        // not run. Simulate it without overwriting the journal's live score.
        live.bestScore = 99.75;
        SearchSessionStore::SaveAbortedCycle(location, request, 5, live);
        official = SearchSessionStore::Cycle(directory.path(), 5);
    }
    bool okay = Check(QFileInfo::exists(checkpoint), "the test did not preserve the stale checkpoint");
    SearchSessionStore::RecoverInterrupted(directory.path());
    okay &= Check(!official.isEmpty() && !official.value(QStringLiteral("recovered")).toBool() &&
                          SearchSessionStore::Cycle(directory.path(), 5) == official &&
                          !QFileInfo::exists(checkpoint),
                  "recovery replaced a saved result or left a stale checkpoint");
    {
        SearchRecoveryJournal active(location);
        active.Publish(6, SearchSessionStore::LiveRow(request, 6, live), inputScript);
        okay &= Check(WaitUntil([&] { return QFileInfo::exists(checkpoint); }, 4000), "the next recovery checkpoint was not saved");
        SearchSessionStore::SaveAbortedCycle(location, request, 6, live);
        active.MarkCommitted(6);
    }
    okay &= Check(!QFileInfo::exists(checkpoint) && !SearchSessionStore::Cycle(directory.path(), 6).isEmpty(),
                  "a normal save left an unnecessary recovery file");
    return okay;
}

// Exercise the actual Start handler: only the finite test budget and observation
// hook are injected. No worker/physics/evaluator or UI validation is mocked.
bool TestAttemptWindowStart(const QString &packs, const QString &replay) {
    using namespace forevertas;
    for (const char *id : {kTreeSearchId, kAdaptiveEscalationSearchId}) {
        ClearSettings();
        auto &tas = TestTas();
        SearchController controller(&Setup(), &tas);
        SetValidPaths(controller, packs, replay);
        tas.setValidationSeed(8413);
        Prefs().setCpuWorkerCount("1");
        controller.setRandomizeSeedsOnStart(false);
        controller.setAutoRestartTimeEnabled(false);
        controller.setAutoRestartAttemptsEnabled(false);
        controller.setAutoRestartStallEnabled(false);
        controller.setAutoRestartGoalEnabled(false);
        controller.setSimulationBackendId("optimized-cpu");
        controller.setSimulationHorizonMs("1400");
        controller.setSearchAlgorithmId(QString::fromLatin1(id));
        controller.setSearchAlgorithmSetting("autoPromoteBest","false");
        for (int i=1; i<controller.modifierPasses().size(); ++i) controller.setModifierPassEnabled(i,false);
        controller.setModifierPassId(0,"input-insertion");
        controller.setModifierPassSetting(0,"minTimeMs","600");
        controller.setModifierPassSetting(0,"maxTimeMs","610");
        controller.setEvaluationTargetId(QString::fromLatin1(kScriptedTargetEvaluationId));
        controller.setEvaluationTargetSetting("minTimeMs","790");
        controller.setEvaluationTargetSetting("maxTimeMs","800");
        controller.setEvaluationTargetSetting("script","max car.speed");
        controller.setBaseInputScript(QString::fromStdString(ExtractReplayInputScript(packs.toStdString(),replay.toStdString())));
        controller.setConditionScript("once 0.20-0.22: iterations = 2");
        if (!Check(controller.canStart(),"frontend rejected a supported Tree/Adaptive attempt-local window")) {
            std::cerr<<id<<": "<<controller.statusText().toStdString()<<'\n';return false;
        }
        bool configured=false;
        std::optional<SearchLiveUpdate> observed;
        std::mutex guard;
        controller.setControlHooks([&](std::uint64_t,const SearchRequest &req,const std::vector<SearchDevice>&){
            configured=req.searchAlgorithm.id==id && req.backend==PhysicsBackend::OptimizedCpu &&
                req.condition && req.condition->HasWindows();
            return [&](SearchRunControl &bound){
                bound.iterationLimit=4u;
                auto next=std::move(bound.liveChanged);
                bound.liveChanged=[&,next=std::move(next)](const SearchLiveUpdate &update){
                    { std::lock_guard<std::mutex> hold(guard); if(update.winningIterationIndex) observed=update; }
                    if(next)next(update);
                };
            };
        });
        QSignalSpy finished(&controller,&SearchController::searchCompleted);
        controller.startSearch();
        const bool ended=WaitUntil([&]{return !controller.running();},60000);
        const std::lock_guard<std::mutex> hold(guard);
        if (!Check(ended && configured && finished.size()==1 && observed &&
                observed->winningIterationIndex==1u && observed->bestEvaluationTimeMs>=790. &&
                observed->bestEvaluationTimeMs<=800.,"actual Start did not qualify precisely mutation ordinal 1")) {
            std::cerr<<id<<": "<<controller.statusText().toStdString()<<" result="<<controller.resultText().toStdString()<<'\n';
            return false;
        }
        std::cout<<id<<" GUI Start: optimized CPU, winning ordinal 1, score "<<observed->bestEvaluationTimeMs<<" ms\n";
    }
    return true;
}

bool TestHeadlessSearchParity(const QString &binary, const QString &packs, const QString &replay,
                              bool expectMutation) {
    using namespace forevertas;
    ClearSettings();
    QTemporaryDir output;
    if (!Check(output.isValid(), "prepare a private CLI output")) return false;
    std::mutex liveMutex;
    std::optional<SearchLiveUpdate> observed;
    std::optional<SearchRequest> appRequest;
    auto &tas = TestTas();
    SearchController controller(&Setup(), &tas);
    SetValidPaths(controller, packs, replay);
    constexpr std::uint32_t seed = 519033u;
    constexpr std::uint64_t attempts = 24u;
    tas.setValidationSeed(seed);
    Prefs().setCpuWorkerCount(QStringLiteral("1"));
    controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
    controller.setSimulationHorizonMs(QStringLiteral("2200"));
    controller.setRandomizeSeedsOnStart(false);
    controller.setAutoRestartTimeEnabled(false);
    controller.setAutoRestartAttemptsEnabled(false);
    controller.setAutoRestartStallEnabled(false);
    controller.setAutoRestartGoalEnabled(false);
    controller.setSearchAlgorithmId(QStringLiteral("basic-brute-force"));
    controller.setSearchAlgorithmSetting(QStringLiteral("autoPromoteBest"), QStringLiteral("false"));
    for (int i = 1; i < controller.modifierPasses().size(); ++i)
        controller.setModifierPassEnabled(i, false);
    if (expectMutation) {
        controller.setModifierPassId(0, QStringLiteral("input-insertion"));
        const QVariantMap settings{{"minTimeMs", "1000"}, {"maxTimeMs", "1350"}, {"seed", "23"},
                                   {"steerMode", "absolute"}, {"steerMinCount", "1"}, {"steerMaxCount", "1"},
                                   {"steerMinHoldMs", "90"}, {"steerMaxHoldMs", "130"}};
        for (auto it = settings.cbegin(); it != settings.cend(); ++it)
            controller.setModifierPassSetting(0, it.key(), it.value().toString());
        controller.setEvaluationTargetId(QStringLiteral("scripted-target"));
        controller.setEvaluationTargetSetting(QStringLiteral("script"),
                                              QStringLiteral("max abs(car.yaw - 1.57079632679)"));
    } else {
        controller.setModifierPassId(0, QStringLiteral("random-steering"));
        controller.setModifierPassSetting(0, QStringLiteral("minTimeMs"), QStringLiteral("1000"));
        controller.setModifierPassSetting(0, QStringLiteral("maxTimeMs"), QStringLiteral("1100"));
        controller.setModifierPassSetting(0, QStringLiteral("seed"), QStringLiteral("23"));
        controller.setEvaluationTargetId(QStringLiteral("velocity"));
    }
    controller.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("1590"));
    controller.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("1590"));
    const QString condition = QStringLiteral("car.speed >= 0");
    controller.setConditionScript(condition);
    const QString base = QString::fromStdString(ExtractReplayInputScript(packs.toStdString(), replay.toStdString()));
    controller.setBaseInputScript(base);
    if (!Check(controller.canStart(), "A12 app can start with the explicit CLI parity setup")) {
        std::cerr << controller.statusText().toStdString() << '\n';
        return false;
    }
    controller.setControlHooks([&](std::uint64_t, const SearchRequest &request, const std::vector<SearchDevice> &) {
        appRequest = request;
        return [&](SearchRunControl &control) {
            control.iterationLimit = attempts;
            control.sampleImprovementTimelines = false;
            auto next = std::move(control.liveChanged);
            control.liveChanged = [&, next = std::move(next)](const SearchLiveUpdate &update) {
                {
                    const std::lock_guard<std::mutex> hold(liveMutex);
                    observed = update;
                }
                if (next) next(update);
            };
        };
    });
    QSignalSpy finished(&controller, &SearchController::searchCompleted);
    controller.startSearch();
    if (!Check(WaitUntil([&] { return !controller.running(); }, 60000) && finished.size() == 1 && appRequest &&
               appRequest->backend == PhysicsBackend::OptimizedCpu && appRequest->validationSeed == seed,
               "actual SearchController finished one exact CPU search with the explicit seed")) return false;
    const auto completion = finished.first().first().value<forevertas::app::SearchCompletionPtr>();
    SearchLiveUpdate appBest;
    {
        const std::lock_guard<std::mutex> hold(liveMutex);
        if (!Check(completion && observed.has_value(), "actual app best was observed")) return false;
        appBest = *observed;
    }
    const auto option = [](const OptionConfiguration &entry) {
        QJsonObject settings;
        for (const auto &[key, value] : entry.settings)
            settings.insert(QString::fromStdString(key), QString::fromStdString(value));
        return QJsonObject{{"id", QString::fromStdString(entry.id)}, {"settings", settings}};
    };
    QJsonArray passes;
    for (const auto &pass : appRequest->modifiers) passes.append(option(pass));
    QJsonObject settings{{"schema", 1}, {"attempts", static_cast<qint64>(attempts)},
                         {"validation_seed", static_cast<qint64>(seed)},
                         {"backend", "optimized-cpu"}, {"horizon_ms", static_cast<qint64>(appRequest->simulationHorizonMs)},
                         {"base_inputs", base}, {"condition", condition},
                         {"algorithm", option(appRequest->searchAlgorithm)},
                         {"target", option(appRequest->evaluationTarget)}, {"modifiers", passes}};
    // (a settings file of an older version may ask for approximate physics: the same exact result, and a note)
    if (expectMutation) {
        settings.insert(QStringLiteral("approximate"), true);
        settings.insert(QStringLiteral("approximate_tolerance_percent"), 5);
    }
    QByteArray childErrors;
    const QString jsonFile = output.filePath(QStringLiteral("settings.json"));
    const auto writeSettings = [&]() {
        QFile file(jsonFile);
        const QByteArray data = QJsonDocument(settings).toJson();
        return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(data) == data.size() && file.flush();
    };
    if (!Check(writeSettings(), "write settings from actual app request")) return false;
    auto launch = [&](const QString &directory) {
        QProcess child;
        auto environment = QProcessEnvironment::systemEnvironment();
        for (const QString &name : {QStringLiteral("DISPLAY"), QStringLiteral("WAYLAND_DISPLAY"),
                                     QStringLiteral("QT_QPA_PLATFORM")}) environment.remove(name);
        environment.insert(QStringLiteral("XDG_CONFIG_HOME"), output.filePath(QStringLiteral("child-config")));
        environment.insert(QStringLiteral("XDG_DATA_HOME"), output.filePath(QStringLiteral("child-data")));
        child.setProcessEnvironment(environment);
        child.start(binary, {"--search", jsonFile, "--packs", packs, "--replay", replay, "--out", directory, "--threads", "1"});
        if (!child.waitForFinished(60000)) {
            child.kill();
            child.waitForFinished();
            return -1;
        }
        if (child.exitStatus() != QProcess::NormalExit) return -1;
        childErrors = child.readAllStandardError();
        if (child.exitCode() != 0) std::cerr << childErrors.constData();
        return child.exitCode();
    };
    if (!Check(launch(output.path()) == 0, "CLI completed without a display server")) return false;
    if (!Check(childErrors.contains("approximate search is gone") == expectMutation,
               "CLI says that approximate search is gone exactly when the file asks for it")) return false;
    const QString resultPath = output.filePath(QStringLiteral("result.json"));
    QFile file(resultPath);
    if (!Check(file.open(QIODevice::ReadOnly), "CLI JSON exists")) return false;
    const QByteArray original = file.readAll();
    file.close();
    const auto result = QJsonDocument::fromJson(original).object();
    const QString winner = appBest.winnerSource == SearchWinnerSource::Mutation ? QStringLiteral("mutation")
                                                                                : QStringLiteral("baseline");
    const auto winningIteration = appBest.winningIterationIndex ? QString::number(*appBest.winningIterationIndex)
                                                                : QString();
    const bool parity = !result.isEmpty() && result.value("inputs").toString() == completion->inputsText &&
            result.value("score").toDouble() == appBest.bestScore &&
            result.value("time_ms").toDouble() == appBest.bestEvaluationTimeMs &&
            result.value("winner").toString() == winner &&
            result.value("winning_iteration").toString() == winningIteration &&
            result.value("attempts").toString() == QString::number(attempts) &&
            result.value("validation_seed").toInteger(-1) == seed;
    bool okay = Check(parity, "CLI result equals the real app's score, tick, attempt/seed and exported inputs");
    if (expectMutation) {
        okay &= Check(appBest.winnerSource == SearchWinnerSource::Mutation &&
                      appBest.winningIterationIndex.has_value() && completion->inputsText != base,
                      "the steering fixture exports an actual winning mutation");
    }
    std::cout.precision(17);
    std::cout << "A12 CLI vs app: " << appRequest->evaluationTarget.id << " score " << appBest.bestScore << " at " << appBest.bestEvaluationTimeMs
              << " ms; " << winner.toStdString() << " " << winningIteration.toStdString()
              << ", " << original.size() << " JSON bytes, " << attempts << " attempts, seed " << seed << '\n';
    if (expectMutation) return okay;
    for (const QString &backend : {QStringLiteral("cuda"), QStringLiteral("hip")}) {
        const bool cuda = backend == QLatin1String("cuda");
        // (built in: a developer build)
        if (forevertas::app::ComputeModules::Instance().Has(cuda ? PhysicsBackend::Cuda : PhysicsBackend::Hip)) continue;
        QJsonObject gpu = settings;
        gpu.insert(QStringLiteral("backend"), backend);
        const QString gpuFile = output.filePath(backend + QStringLiteral(".json"));
        const QString gpuOut = output.filePath(backend);
        QFile written(gpuFile);
        const QByteArray data = QJsonDocument(gpu).toJson();
        if (!Check(QDir().mkpath(gpuOut) && written.open(QIODevice::WriteOnly) && written.write(data) == data.size(),
                   "write settings for a graphics card")) return false;
        written.close();
        QProcess child;
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.remove(QStringLiteral("FOREVERTAS_COMPUTE_DIR"));
        environment.insert(QStringLiteral("XDG_DATA_HOME"), output.filePath(QStringLiteral("child-data")));
        child.setProcessEnvironment(environment);
        child.start(binary, {"--search", gpuFile, "--packs", packs, "--replay", replay, "--out", gpuOut});
        const bool ended = child.waitForFinished(20000);
        const QString error = QString::fromUtf8(child.readAllStandardError());
        const bool said = ended && child.exitStatus() == QProcess::NormalExit && child.exitCode() == 1 &&
                error.contains((cuda ? QStringLiteral("CUDA") : QStringLiteral("HIP")) + QStringLiteral(" is not installed. ")) &&
                error.contains(QStringLiteral("open the ForeverTAS window once"));
        if (!said) std::cerr << backend.toStdString() << ": " << error.toStdString() << '\n';
        okay &= Check(said, "the CLI does not say that a graphics card's backend is not installed");
    }
    okay &= Check(launch(output.path()) == 2 && file.open(QIODevice::ReadOnly) && file.readAll() == original,
                  "CLI refuses to overwrite an existing result");
    file.close();
    settings.insert("condition", "car.speed < 0");
    const auto rejectedDir = output.filePath(QStringLiteral("rejected"));
    okay &= Check(writeSettings() && QDir().mkpath(rejectedDir) && launch(rejectedDir) == 3 &&
                  !QFileInfo::exists(QDir(rejectedDir).filePath(QStringLiteral("result.json"))),
                  "an ineligible native search exits distinctly and writes no result");
    return okay;
}

int main(int argc, char **argv) {
    QCoreApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(
            QStringLiteral("SearchControllerTests"));
    QStandardPaths::setTestModeEnabled(true);
    if (argc == 6 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--crash-recovery-child")) {
        return RunCrashRecoveryChild(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]),
                                     QString::fromLocal8Bit(argv[4]), QString::fromLocal8Bit(argv[5]) == QStringLiteral("eligible"));
    }
    QTemporaryDir savedSessions;
    if (!savedSessions.isValid()) return 1;
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT",
            savedSessions.path().toUtf8());

    if (argc == 5 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--headless-cli")) {
        const QString binary = QString::fromLocal8Bit(argv[2]);
        const QString packs = QString::fromLocal8Bit(argv[3]);
        const QString replay = QString::fromLocal8Bit(argv[4]);
        return TestHeadlessSearchParity(binary, packs, replay, false) &&
                       TestHeadlessSearchParity(binary, packs, replay, true) ? 0 : 1;
    }
    if (argc == 4 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--crash-recovery")) {
        return TestSearchHistoryAfterProcessLoss(QString::fromLocal8Bit(argv[2]),
                                                 QString::fromLocal8Bit(argv[3])) &&
                       TestRecoveryJournalOwnership() ? 0 : 1;
    }
    if (argc==4 && QString::fromLocal8Bit(argv[1])==QStringLiteral("--attempt-windows"))
        return TestAttemptWindowStart(QString::fromLocal8Bit(argv[2]),QString::fromLocal8Bit(argv[3])) ? 0 : 1;
    if (argc == 4 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--stop")) {
        // Stop: at once, the best so far kept (with real packs and replay)
        const QString packs = QString::fromLocal8Bit(argv[2]);
        const QString replay = QString::fromLocal8Bit(argv[3]);
        const bool okay = TestStopAbortsBeforeFirstIteration(packs, replay) && TestStopRetainsBest(packs, replay) &&
                TestFailedSearchKeepsItsBest(packs, replay) &&
                TestAutorestartWithoutEligibleResult(packs, replay);
        std::cout << (okay ? "PASS" : "FAIL") << '\n';
        return okay ? 0 : 1;
    }
    if (argc == 4 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--autorestart-options")) {
        // the restart goal, the first-valid timer, the chosen folder and names
        const QString packs = QString::fromLocal8Bit(argv[2]);
        const QString replay = QString::fromLocal8Bit(argv[3]);
        const bool okay = TestResultNamesAndGoals() && TestRestartGoal(packs, replay) &&
                TestRestartWithoutImprovement(packs, replay) && TestDurationFromFirstValid(packs, replay) &&
                TestChosenResultsFolder(packs, replay) && TestAutorestartWithoutItsFolder(packs, replay);
        ClearSettings();
        std::cout << (okay ? "PASS" : "FAIL") << '\n';
        return okay ? 0 : 1;
    }
    if (argc == 4 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--session-fixes")) {
        const QString packs = QString::fromLocal8Bit(argv[2]);
        const QString replay = QString::fromLocal8Bit(argv[3]);
        const bool okay = TestFinishTimeHistoryDisplay() && TestDistanceHistoryDisplay() &&
                TestScriptedHistoryDisplay() && TestAutorestartWithoutEligibleResult(packs, replay) &&
                TestTreeSearchWithNothingToChange(packs, replay) &&
                TestAutorestartHistory(packs, replay) &&
                TestDurationAutorestartAndSaveFailure(packs, replay);
        ClearSettings();
        return okay ? 0 : 1;
    }

    if (argc == 2 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--pose-orientation-round-trip"))
        return TestPoseOrientationRoundTrip() ? 0 : 1;

    QTemporaryDir packsDirectory;
    if (!packsDirectory.isValid()) {
        std::cerr << "failed to create temporary Packs directory\n";
        return 1;
    }
    const QString replayPath =
            packsDirectory.filePath(QStringLiteral("run.Replay.Gbx"));
    QFile replay(replayPath);
    if (!replay.open(QIODevice::WriteOnly)) {
        std::cerr << "failed to create temporary replay file\n";
        return 1;
    }
    // A replay is recognized by its GBX class, not its name: "GBX", version 6, "BUCR", class 0x03093000.
    replay.write(QByteArray("GBX\x06\x00" "BUCR" "\x00\x30\x09\x03", 13));
    replay.close();

    bool okay = TestFinishTimeHistoryDisplay() && TestScriptedHistoryDisplay() && TestSearchDiagnostics() && TestCompactNumberFormatting() &&
            TestAutomaticSeedRandomization() &&
            TestTargetVisibilityPersistence() &&
            TestUntilHorizonMode() &&
            TestWindowChains() &&
            TestDisabledModifierPasses() &&
            TestExplicitHorizonExtension() &&
            TestAbsoluteTargetPlacement() &&
            TestCuboidTargetModel() &&
            TestTriggersSharedByMap() &&
            TestMapTriggersForConditions() &&
            TestConditionTriggersFollowEdits() &&
            TestPastedTriggerNeverOverwrites() &&
            TestEditedTriggerFollowsTargetAfterRemoval() &&
            TestDrawingStaysOnItsShape() &&
            TestTriggerOfAnotherTabStays() &&
            TestTurnedBox() &&
            TestCuboidControllerSynchronization() &&
            TestCustomVolumeTargets() &&
            TestPoseOrientationRoundTrip() &&
            TestPoseTargets() &&
            TestAutomaticPacksDetection() &&
            TestAutorestartSettings(packsDirectory.path(), replayPath) &&
            TestDescriptiveSearchStageStatuses() &&
            TestIterationBoundaryArbitration() &&
            TestUserTimelineConfigurationBoundary() &&
            TestDeviceMigration() &&
            TestAutorestartMigration() &&
            TestRegistryAndValidation(packsDirectory.path(), replayPath) &&
            TestLongCustomTargetIsChecked(packsDirectory.path(), replayPath) &&
            TestScenarioInputExtractionAvailability(
                    packsDirectory.path(), replayPath) &&
            TestCompositionEditing(packsDirectory.path(), replayPath) &&
            TestPersistence(packsDirectory.path(), replayPath) &&
            TestCalibrationDefault() &&
            TestStopAbortsBeforeFirstIteration(
                    packsDirectory.path(), replayPath) &&
            TestExtractionFailurePreservesDraft(
                    packsDirectory.path(), replayPath) &&
            TestExtractionWorkerShutdown(
                    packsDirectory.path(), replayPath) &&
            TestLocaleIndependentPersistedDecimals(
                    packsDirectory.path(), replayPath);
    if (okay && (argc == 4 || argc == 5) &&
        QString::fromLocal8Bit(argv[1]) == QStringLiteral("--lifecycle")) {
        const QString packs = QString::fromLocal8Bit(argv[2]);
        const QString replay = QString::fromLocal8Bit(argv[3]);
        const auto part = argc == 5 ? forevertas::tests::ParsePart(argv[4]) : forevertas::tests::TestPart{};
        if (!part) return 2;
        using Test = bool (*)(const QString &, const QString &);
        okay = forevertas::tests::RunPart<Test>(
                *part,
                {TestStateCompatibilityDiagnostics, TestBaseEvaluation, TestFailedSearchKeepsItsBest,
                 TestStopRetainsBest, TestAutorestartHistory, TestAutorestartWithoutEligibleResult,
                 TestDurationAutorestartAndSaveFailure, TestIndefiniteSearchLifecycle,
                 TestMetricsWhenConditionExcludesBaseline},
                [&](Test test) { return test(packs, replay); });
    }
    ClearSettings();
    return okay ? 0 : 1;
}
