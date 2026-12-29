#include "app/map_triggers.h"
#include "share/share_code.h"
#include "app/app_settings.h"
#include "app/cuboid_target_model.h"
#include "app/compact_number_format.h"
#include "app/custom_volume_target_model.h"
#include "app/pose_target_model.h"
#include "app/packs_directory_finder.h"
#include "app/search_configuration_model.h"
#include "app/app_preferences.h"
#include "app/search_controller.h"
#include "app/search_worker.h"
#include "app/search_diagnostic.h"
#include "app/search_session_store.h"
#include "evaluators/time_evaluator.h"
#include "evaluators/scripted_target_evaluator.h"
#include "mutations/random_steering_mutator.h"
#include "replay_file_io.h"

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
#include <QRegularExpression>
#include <QSettings>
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
        {"approximate physics misjudges the base run on this setup (approximate 61.8, exact 115.2); run this search with exact physics", "approximate-base"},
        {"approximate physics misjudges the base run on this setup (approximate: no result, exact 6297502944.000000); run this search with exact physics", "approximate-base-unscored"},
        {"the graphics card is unusable until ForeverTAS starts again", "gpu-restart"},
        {"executing GPU search batch failed: GPU search batch failed: the GPU's batch result is invalid (status 3735928559): its driver probably reset it", "gpu-reset"},
        {"the graphics card is unusable until ForeverTAS starts again (the driver reset the card; executing GPU search batch failed)", "gpu-reset"},
        {"executing GPU search batch failed: CUDA search batch failed: synchronizing CUDA search batch failed: cudaErrorLaunchTimeout (the launch timed out and was terminated)", "gpu-time-limit"},
        {"creating resident GPU search session failed: CUDA resident search allocation rejected by memory headroom or allocator limits; reduce input density or use Optimized CPU", "gpu-memory"},
        {"GPU search rejected before probe: insufficient memory headroom; reduce GPU memory use or choose Optimized CPU", "gpu-memory"},
        {"creating resident GPU search session failed: CUDA search host allocation failed", "memory"},
        {"std::bad_alloc", "memory"},
        {"executing GPU search batch failed: CUDA search batch failed: CUDA search batch status: unsupported_physics_transition", "gpu-physics"},
        {"evaluating GPU baseline failed: GPU search batch failed: twin search batch status: unsupported_physics_transition", "approximate-physics"},
        {"executing GPU search batch failed: CUDA search batch failed: CUDA search batch status: capacity_exceeded", "gpu-capacity"},
        {"loading scenario into cached sandbox failed: CUDA simulation scope is unsupported", "gpu-map"},
        {"loading scenario into cached sandbox failed: sandbox simulation could not start", "gpu-unavailable"},
        {"creating resident GPU search session failed: CUDA search prerequisites are not ready", "gpu-unavailable"},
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
        {"reading replay for session: could not open replay file", "input"},
        {"loading replay for session: sandbox scenario could not be decoded", "input"},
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
    // passes after the base's finish: says when it finishes, in the race's seconds
    if (!Check(forevertas::app::SearchDiagnostic("Preparing search...",
                                                 "every pass starts after the base run finishes (at 21363 ms)")
                       .value("guidance").toString().contains(QStringLiteral("before 21.36")),
               "passes after the finish: the message lost the base's finish time"))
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
            "Searching...", "applying base input script failed: Line 3: switch must be up, down, left, right, or enter.");
    return Check(script.value("guidance").toString() ==
                         "Line 3: switch must be up, down, left, right, or enter. Fix that line, then try again.",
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
                                  QStringLiteral("Simulation horizon")),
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
                                  QStringLiteral("past the simulation horizon")),
                  "evaluation window beyond the Simulation horizon was accepted");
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
                          !Prefs().hipCalibrationEnabled(),
                  "unexpected default HIP batching settings");
#endif
    okay &= Check(Prefs().cudaParallelSampleCount() ==
                          QString::number(
                                  forevertas::kDefaultCudaParallelSampleCount),
                  "unexpected default CUDA parallel sample count");
    okay &= Check(!Prefs().cudaCalibrationEnabled(),
                  "CUDA calibration was unexpectedly enabled by default");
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
    controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
#if FOREVERVALIDATOR_HAS_CUDA
    controller.setSimulationBackendId(QStringLiteral("cuda"));
    okay &= Check(controller.simulationBackendId() == QStringLiteral("cuda"),
                  "CUDA backend was not selectable");
    if (Prefs().cudaAvailable()) {
        okay &= Check(controller.canStart(),
                      "available CUDA backend did not enable Start");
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
        okay &= Check(!controller.canStart() &&
                              controller.validationMessage() ==
                                      Prefs().cudaStatusText(),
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
    okay &= Check(forevertas::app::AppSettings::Instance().value(QStringLiteral(
                                  "backends/cuda/calibrationEnabled"))
                                  .toBool(),
                  "CUDA calibration mode was not stored canonically");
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

int main(int argc, char **argv) {
    QCoreApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(
            QStringLiteral("SearchControllerTests"));
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir savedSessions;
    if (!savedSessions.isValid()) return 1;
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT",
            savedSessions.path().toUtf8());

    if (argc == 4 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--stop")) {
        // Stop: at once, the best so far kept (with real packs and replay)
        const QString packs = QString::fromLocal8Bit(argv[2]);
        const QString replay = QString::fromLocal8Bit(argv[3]);
        const bool okay = TestStopAbortsBeforeFirstIteration(packs, replay) && TestStopRetainsBest(packs, replay) &&
                TestAutorestartWithoutEligibleResult(packs, replay);
        std::cout << (okay ? "PASS" : "FAIL") << '\n';
        return okay ? 0 : 1;
    }
    if (argc == 4 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--autorestart-options")) {
        // the restart goal, the first-valid timer, the chosen folder and names
        const QString packs = QString::fromLocal8Bit(argv[2]);
        const QString replay = QString::fromLocal8Bit(argv[3]);
        const bool okay = TestResultNamesAndGoals() && TestRestartGoal(packs, replay) &&
                TestRestartWithoutImprovement(packs, replay) && TestDurationFromFirstValid(packs, replay) && TestChosenResultsFolder(packs, replay);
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
            TestTurnedBox() &&
            TestCuboidControllerSynchronization() &&
            TestCustomVolumeTargets() &&
            TestPoseTargets() &&
            TestAutomaticPacksDetection() &&
            TestAutorestartSettings(packsDirectory.path(), replayPath) &&
            TestDescriptiveSearchStageStatuses() &&
            TestIterationBoundaryArbitration() &&
            TestUserTimelineConfigurationBoundary() &&
            TestDeviceMigration() &&
            TestAutorestartMigration() &&
            TestRegistryAndValidation(packsDirectory.path(), replayPath) &&
            TestScenarioInputExtractionAvailability(
                    packsDirectory.path(), replayPath) &&
            TestCompositionEditing(packsDirectory.path(), replayPath) &&
            TestPersistence(packsDirectory.path(), replayPath) &&
            TestStopAbortsBeforeFirstIteration(
                    packsDirectory.path(), replayPath) &&
            TestExtractionFailurePreservesDraft(
                    packsDirectory.path(), replayPath) &&
            TestExtractionWorkerShutdown(
                    packsDirectory.path(), replayPath) &&
            TestLocaleIndependentPersistedDecimals(
                    packsDirectory.path(), replayPath);
    if (okay && argc == 4 &&
        QString::fromLocal8Bit(argv[1]) == QStringLiteral("--lifecycle")) {
        const QString packs = QString::fromLocal8Bit(argv[2]);
        const QString replay = QString::fromLocal8Bit(argv[3]);
        okay = TestStateCompatibilityDiagnostics(packs, replay) && TestBaseEvaluation(packs, replay) &&
                TestStopRetainsBest(packs, replay) &&
                TestAutorestartHistory(packs, replay) &&
                TestAutorestartWithoutEligibleResult(packs, replay) &&
                TestDurationAutorestartAndSaveFailure(packs, replay) &&
                TestMetricsWhenConditionExcludesBaseline(packs, replay) &&
                TestIndefiniteSearchLifecycle(packs, replay);
    }
    ClearSettings();
    return okay ? 0 : 1;
}
