#include "app/search_controller.h"
#include "app/background_threads.h"
#include "app/gbx_file.h"

#include "app/map_triggers.h"
#include "app/script_bank.h"
#include "evaluators/built_in_targets.h"
#include "evaluators/scripted_target_evaluator.h"
#include "app/remote/remote_search.h"
#include "app/remote/remote_worker.h"
#include "app/app_preferences.h"
#include "app/stall_watch.h"
#include "app/app_settings.h"
#include "diagnostics/diagnostics_log.h"

#include "app/compact_number_format.h"
#include "app/compute_modules.h"
#include "app/keyboard_layout.h"
#include "app/packs_directory_finder.h"
#include "app/search_worker.h"
#include "app/search_diagnostic.h"
#include "app/search_session_store.h"
#include "app/setup_library.h"
#include "app/system_file_dialog.h"
#include "conditions/condition_catalog.h"
#include "mutations/input_event_formatter.h"
#include "mutations/replay_input_script.h"
#include "searches/cuda_search_configuration.h"
#include "searches/algorithm_registry.h"
#include "searches/setting_labels.h"
#include "searches/option_settings_utils.h"
#include "time_format.h"
#include "speed_format.h"

#include <forevervalidator/validation.h>

#include <QApplication>
#include <QColor>
#include <QDesktopServices>
#include <QJsonArray>
#include <QUrl>
#include <QCoreApplication>
#include <QDir>
#include <QDebug>
#include <QFileInfo>
#include <QPalette>
#include <QPointer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <cstdlib>
#include <chrono>
#include <limits>
#include <mutex>
#include <utility>

namespace forevertas::app {
namespace {

// Every controller there is (one per open tab), on the UI's thread.
std::vector<SearchController *> &Controllers() {
    static std::vector<SearchController *> controllers;
    return controllers;
}

// A search's number, counted over every tab and every run of the app (its
// log lines say "search N", its History session's searchId).
constexpr char kLastSearchNumberKey[] = "search/lastNumber";

std::uint64_t NextSearchNumber() {
    static std::mutex lock;
    static std::uint64_t last = 0u;
    static bool read = false;
    const std::lock_guard<std::mutex> hold(lock);
    AppSettings &settings = AppSettings::Instance();
    if (!read) {
        last = settings.value(QLatin1String(kLastSearchNumberKey)).toULongLong();
        read = true;
    }
    // (another window's searches count too)
    last = std::max<std::uint64_t>(last, AppSettings::Saved(QLatin1String(kLastSearchNumberKey)).toULongLong());
    settings.setValue(QLatin1String(kLastSearchNumberKey), QVariant::fromValue<qulonglong>(++last));
    return last;
}

// The box of a box target that was never placed: at the map's origin.
bool BoxUnplaced(const OptionSettings &settings) {
    for (const char *const key : {"centerX", "centerY", "centerZ"}) {
        const auto value = settings.find(key);
        if (value == settings.end() || ParseFiniteDouble(value->second).value_or(1.0) != 0.0) return false;
    }
    return true;
}

// A tab's setup (SetupStore): its keys.
// the devices ticked ("cpu,cuda,remote"), the CPU's physics ("reference" or none)
constexpr char kSearchDevicesKey[] = "physics/devices";
constexpr char kCpuEngineKey[] = "physics/cpuEngine";
// 0.4.3 and before: one backend (and the GPU backend's two cards), read once
constexpr char kSimulationBackendKey[] = "physics/backend";
// (setups saved by 0.5.1 and before: read to say that approximate search is gone)
constexpr char kApproximatePhysicsKey[] = "physics/approximate";
constexpr char kApproximateToleranceKey[] = "physics/approximateTolerance";
constexpr char kCudaCardEnabledKey[] = "physics/cudaCard";
constexpr char kHipCardEnabledKey[] = "physics/hipCard";
constexpr char kSimulationHorizonKey[] = "search/simulationHorizonMs";
constexpr char kPreviewExtentKey[] = "viewer/previewExtentMs";
constexpr char kPreviewExtentAfterInputsKey[] = "viewer/previewExtentAfterInputs";
constexpr char kPreviewExtentAfterMsKey[] = "viewer/previewExtentAfterMs";
constexpr char kConditionScriptKey[] = "search/conditionScript";
// the backend id of both graphics cards at once (simulationBackendId)
constexpr char kGpusBackendId[] = "gpus";
// the devices a tab can search on, in the Search panel's order
const QStringList kDeviceOrder{QStringLiteral("cpu"), QStringLiteral("cuda"), QStringLiteral("hip"),
                               QStringLiteral("remote")};

QStringList CanonicalDevices(const QStringList &ids) {
    QStringList devices;
    for (const QString &id : kDeviceOrder)
        if (ids.contains(id)) devices << id;
    return devices;
}
constexpr char kRandomizeSeedsOnStartKey[] =
        "search/randomizeSeedsOnStart";
constexpr char kAutoRestartGoalEnabledKey[] = "search/autoRestartGoalEnabled";
constexpr char kAutoRestartGoalColumnKey[] = "search/autoRestartGoalColumn";
constexpr char kAutoRestartGoalKey[] = "search/autoRestartGoal";
constexpr char kAutoRestartFromFirstValidKey[] = "search/autoRestartFromFirstValid";
// the one autorestart mode of 0.4.3 and before ("off", "duration", "attempts")
constexpr char kAutoRestartModeKey[] = "search/autoRestartMode";
constexpr char kAutoRestartTimeEnabledKey[] = "search/autoRestartTimeEnabled";
constexpr char kAutoRestartDurationKey[] = "search/autoRestartDuration";
constexpr char kAutoRestartAttemptsEnabledKey[] = "search/autoRestartAttemptsEnabled";
constexpr char kAutoRestartAttemptsKey[] = "search/autoRestartAttempts";
constexpr char kAutoRestartStallEnabledKey[] = "search/autoRestartStallEnabled";
constexpr char kAutoRestartStallKey[] = "search/autoRestartStall";

AppPreferences &Preferences() {
    return AppPreferences::Instance();
}

std::optional<std::chrono::seconds> ParseRestartDuration(
        const QString &value) {
    static const QRegularExpression format(
            QStringLiteral("^([0-9]{2,}):([0-5][0-9]):([0-5][0-9])$"));
    const auto match = format.match(value);
    if (!match.hasMatch()) return std::nullopt;
    bool valid = false;
    const qulonglong hours = match.captured(1).toULongLong(&valid);
    const int remainingSeconds =
            match.captured(2).toInt() * 60 + match.captured(3).toInt();
    if (!valid || hours > static_cast<qulonglong>(
                          (std::numeric_limits<std::int64_t>::max() -
                           remainingSeconds) / 3600)) {
        return std::nullopt;
    }
    const auto seconds = static_cast<std::int64_t>(
            hours * 3600 + remainingSeconds);
    const auto maximum = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::duration::max()).count();
    return seconds > 0 && seconds <= maximum
            ? std::optional(std::chrono::seconds(seconds))
            : std::nullopt;
}

struct ReplayInputExtractionResult {
    QString script;
    QString error;
};

ReplayInputExtractionResult ExtractReplayInputScript(
        const QString &packsDirectory,
        const QString &replayPath) {
    ReplayInputExtractionResult result;
    try {
        result.script = QString::fromStdString(
                forevertas::ExtractReplayInputScript(
                        packsDirectory.toUtf8().toStdString(),
                        replayPath.toUtf8().toStdString()));
    } catch (const std::exception &exception) {
        result.error = QString::fromUtf8(exception.what());
    } catch (...) {
        result.error =
                QStringLiteral("Unexpected replay input extraction failure");
    }
    return result;
}


QString BackendId(PhysicsBackend backend) {
    const std::string_view id = PhysicsBackendId(backend);
    return QString::fromLatin1(id.data(), static_cast<qsizetype>(id.size()));
}

// Why the base inputs have no score: they never reach the target, a line of
// the Conditions never holds where the target looks (each line tried alone),
// or the lines never hold all at once.
QString WhyBaseHasNoScore(SearchRequest request, const QString &script, const ConditionVariables &variables,
                          const ConditionTriggers &triggers, SearchRunControl control) {
    // (the map stays loaded between the runs)
    control.reuseLoadedSandbox = true;
    // (the Time target is its conditions)
    if (request.evaluationTarget.id != kTimeEvaluationId) {
        request.condition.reset();
        if (!EvaluateBaseline(request, &control)) return QStringLiteral("No score: the base inputs don't reach the target.");
    }
    QStringList never;
    const QStringList lines = QString::fromStdString(BlankBlockComments(script.toStdString())).split(QLatin1Char('\n'));
    for (qsizetype index = 0; index < lines.size(); ++index) {
        const std::string line = lines[index].toStdString();
        const std::string_view stripped = StripScriptComment(line);
        const QString rule = QString::fromUtf8(stripped.data(), static_cast<qsizetype>(stripped.size())).trimmed();
        if (rule.isEmpty()) continue;
        auto compiled = CompileConditionScript(rule.toStdString(), variables, triggers);
        if (!compiled.program) continue;
        request.condition = std::move(compiled.program);
        if (EvaluateBaseline(request, &control)) continue;
        const auto anti = ReadAntiTriggerRule(line);
        never.push_back(anti ? QStringLiteral("anti-trigger %1: the car touches it").arg(QString::fromStdString(anti->trigger))
                             : QStringLiteral("line %1: %2").arg(index + 1).arg(rule));
    }
    if (never.size() == 1)
        return QStringLiteral("No score: this line of the Conditions never holds where the target looks.\n%1")
                .arg(never.front());
    if (!never.isEmpty())
        return QStringLiteral("No score: these lines of the Conditions never hold where the target looks.\n%1")
                .arg(never.join(QLatin1Char('\n')));
    return QStringLiteral("No score: each line of the Conditions holds where the target looks, but never all "
                          "of them at once.");
}

}  // namespace

SearchController::SearchController(QObject *parent)
    : QObject(parent),
      ownSetup_(std::make_unique<SetupStore>()),
      ownTas_(std::make_unique<Tas>(Tas::NewId())),
      setup_(ownSetup_.get()),
      tas_(ownTas_.get()),
      configuration_(*setup_),
      cuboidTargets_(*setup_, configuration_.evaluationTargetSettingsFor(
              QString::fromLatin1(kVolumeEntryEvaluationId))),
      customVolumeTargets_(*setup_, configuration_.evaluationTargetSettingsFor(
              QString::fromLatin1(kCustomVolumeEntryEvaluationId))),
      poseTargets_(*setup_, configuration_.evaluationTargetSettingsFor(
              QString::fromLatin1(kPoseTargetEvaluationId))) {
    initialize();
}

SearchController::SearchController(SetupStore *setup, Tas *tas, QObject *parent)
    : QObject(parent),
      setup_(setup),
      tas_(tas),
      configuration_(*setup_),
      cuboidTargets_(*setup_, configuration_.evaluationTargetSettingsFor(
              QString::fromLatin1(kVolumeEntryEvaluationId))),
      customVolumeTargets_(*setup_, configuration_.evaluationTargetSettingsFor(
              QString::fromLatin1(kCustomVolumeEntryEvaluationId))),
      poseTargets_(*setup_, configuration_.evaluationTargetSettingsFor(
              QString::fromLatin1(kPoseTargetEvaluationId))) {
    initialize();
}

void SearchController::initialize() {
    tas_->pinPayload();
    Controllers().push_back(this);
    const auto refuse = [this](const QString &name, const QString &tab) {
        const QString message = tr("\"%1\" was not removed: the target of the tab \"%2\" uses it. "
                                   "Choose another target in that tab first.").arg(name, tab);
        diagnostics::Log("triggers: %s", qUtf8Printable(message));
        emit triggerRemovalRefused(message);
    };
    cuboidTargets_.setUsedElsewhere([this](const QString &id) { return tabTargeting(kVolumeEntryEvaluationId, id); });
    customVolumeTargets_.setUsedElsewhere(
            [this](const QString &id) { return tabTargeting(kCustomVolumeEntryEvaluationId, id); });
    poseTargets_.setUsedElsewhere([this](const QString &id) { return tabTargeting(kPoseTargetEvaluationId, id); });
    connect(&cuboidTargets_, &CuboidTargetModel::removalRefused, this, refuse);
    connect(&customVolumeTargets_, &CustomVolumeTargetModel::removalRefused, this, refuse);
    connect(&poseTargets_, &PoseTargetModel::removalRefused, this, refuse);
    // FOREVERTAS_STUCK_MS: a shorter limit than two minutes (for tests)
    const int stuckMs = qEnvironmentVariableIntValue("FOREVERTAS_STUCK_MS");
    stuckAfterMs_ = stuckMs > 0 ? stuckMs : 2 * 60 * 1000;
    searchActivityWatch_.setInterval(static_cast<int>(std::min<qint64>(15000, std::max<qint64>(200, stuckAfterMs_ / 4))));
    connect(&searchActivityWatch_, &QTimer::timeout, this, &SearchController::checkSearchActivity);
    connect(this, &SearchController::modifierPassesChanged,
            this, &SearchController::requiredSimulationHorizonMsChanged);
    connect(this, &SearchController::evaluationTargetSettingsChanged,
            this, &SearchController::requiredSimulationHorizonMsChanged);
    qRegisterMetaType<SearchCompletionPtr>();
    qRegisterMetaType<SearchImprovementPtr>();
    connect(&cuboidTargets_,
            &CuboidTargetModel::selectedTargetChanged,
            this,
            &SearchController::synchronizeSelectedCuboid);

    connect(&customVolumeTargets_,
            &CustomVolumeTargetModel::selectedTargetChanged,
            this,
            &SearchController::synchronizeSelectedCustomVolume);
    connect(&customVolumeTargets_,
            &CustomVolumeTargetModel::drawingChanged,
            this,
            &SearchController::customVolumeDrawingChanged);
    connect(&customVolumeTargets_, &CustomVolumeTargetModel::drawingChanged, this, [this] {
        if (!customVolumeDrawing() && followTargetAfterDrawing_) followTargetTrigger();
    });
    // (the Triggers panel's rows: once for a burst of edits, as a drag makes)
    triggersTimer_.setSingleShot(true);
    triggersTimer_.setInterval(150);
    connect(&triggersTimer_, &QTimer::timeout, this, &SearchController::triggersChanged);
    const auto later = [this] {
        if (!triggersTimer_.isActive()) triggersTimer_.start();
    };
    connect(&cuboidTargets_, &CuboidTargetModel::targetsChanged, this, later);
    // (before the list is asked for again: a renamed trigger's anti-triggers keep it)
    const auto follow = [this] { followAntiTriggerNames(true); };
    connect(&cuboidTargets_, &CuboidTargetModel::targetsChanged, this, follow);
    connect(&customVolumeTargets_, &CustomVolumeTargetModel::targetsChanged, this, follow);
    connect(this, &SearchController::conditionScriptChanged, this, [this] {
        followAntiTriggerNames(false);
        emit antiTriggersChanged();
    });
    connect(this, &SearchController::triggersChanged, this, &SearchController::antiTriggersChanged);
    connect(&cuboidTargets_, &CuboidTargetModel::selectedTargetChanged, this, later);
    connect(&customVolumeTargets_, &CustomVolumeTargetModel::targetsChanged, this, later);
    connect(&customVolumeTargets_, &CustomVolumeTargetModel::selectedTargetChanged, this, later);
    connect(&poseTargets_, &PoseTargetModel::targetsChanged, this, later);
    connect(&poseTargets_, &PoseTargetModel::selectedTargetChanged, this, later);
    connect(&cuboidTargets_, &CuboidTargetModel::editedTargetChanged, this, later);
    connect(&customVolumeTargets_, &CustomVolumeTargetModel::editedTargetChanged, this, later);
    connect(&poseTargets_, &PoseTargetModel::editedTargetChanged, this, later);
    connect(&poseTargets_,
            &PoseTargetModel::selectedTargetChanged,
            this,
            &SearchController::synchronizeSelectedPoseTarget);
    connect(&cuboidTargets_, &CuboidTargetModel::selectedTargetChanged, this, &SearchController::followTargetTrigger);
    connect(&customVolumeTargets_, &CustomVolumeTargetModel::selectedTargetChanged, this,
            &SearchController::followTargetTrigger);
    connect(&poseTargets_, &PoseTargetModel::selectedTargetChanged, this, &SearchController::followTargetTrigger);
    connect(this, &SearchController::evaluationTargetIdChanged, this, &SearchController::followTargetTrigger);
    AppPreferences &preferences = Preferences();
    connect(&preferences, &AppPreferences::searchPreferencesChanged, this,
            &SearchController::checkValidation);
    // (the devices' lines: their threads, their batches)
    connect(&preferences, &AppPreferences::searchPreferencesChanged, this, &SearchController::searchDevicesChanged);
    connect(&preferences, &AppPreferences::packsDirectoryChanged, this, [this] {
        dropBaseEvaluation();
        emit replayInputStateChanged();
        refreshSessions();
    });
    connect(&preferences, &AppPreferences::computeBackendsChanged, this,
            &SearchController::refreshComputeBackends);
    connect(&preferences, &AppPreferences::resultsSavingChanged, this, [this] {
        // History lists the sessions saved in the new folder
        if (!running_) refreshSessions();
    });
    loadSetup();
    connectTas();
    useMapTriggers();
    parseBaseInputScript();
    synchronizeSelectedCuboid();
    synchronizeSelectedCustomVolume();
    synchronizeSelectedPoseTarget();
    refreshValidation();
    refreshSessions();
}

// The setup's own values (the configuration and target models read theirs).
void SearchController::loadSetup() {
    const SetupStore &setup = *setup_;
    simulationHorizonMs_ = setup.value(QLatin1String(kSimulationHorizonKey),
                                       QString::number(kDefaultSimulationHorizonMs)).toString();
    // The preview extent starts at the search end, then only changes when
    // the user edits it.
    previewExtentMs_ = setup.value(QLatin1String(kPreviewExtentKey), simulationHorizonMs_).toString();
    // after the last input unless a time is chosen (a tab from before too)
    previewExtentAfterInputs_ = setup.value(QLatin1String(kPreviewExtentAfterInputsKey), true).toBool();
    previewExtentAfterMs_ = setup.value(QLatin1String(kPreviewExtentAfterMsKey), QStringLiteral("3000")).toString();
    conditionScript_ = setup.value(QLatin1String(kConditionScriptKey)).toString();
    if (setup.value(QLatin1String(kApproximatePhysicsKey), false).toBool()) noteApproximateGone();
    setup_->remove(QLatin1String(kApproximatePhysicsKey));
    setup_->remove(QLatin1String(kApproximateToleranceKey));
    randomizeSeedsOnStart_ = setup.value(QLatin1String(kRandomizeSeedsOnStartKey), true).toBool();
    autoRestartDuration_ =
            setup.value(QLatin1String(kAutoRestartDurationKey), QStringLiteral("00:05:00")).toString();
    autoRestartAttempts_ =
            setup.value(QLatin1String(kAutoRestartAttemptsKey), QStringLiteral("1000")).toString();
    autoRestartStall_ = setup.value(QLatin1String(kAutoRestartStallKey), QStringLiteral("00:01:00")).toString();
    autoRestartGoalEnabled_ = setup.value(QLatin1String(kAutoRestartGoalEnabledKey), false).toBool();
    if (setup.contains(QLatin1String(kAutoRestartTimeEnabledKey)) ||
        setup.contains(QLatin1String(kAutoRestartAttemptsEnabledKey)) ||
        setup.contains(QLatin1String(kAutoRestartStallEnabledKey))) {
        autoRestartTimeEnabled_ = setup.value(QLatin1String(kAutoRestartTimeEnabledKey), false).toBool();
        autoRestartAttemptsEnabled_ = setup.value(QLatin1String(kAutoRestartAttemptsEnabledKey), false).toBool();
        autoRestartStallEnabled_ = setup.value(QLatin1String(kAutoRestartStallEnabledKey), false).toBool();
    } else {
        // the mode of 0.4.3 and before, whose goal only counted with a mode
        const QString mode = setup.value(QLatin1String(kAutoRestartModeKey)).toString();
        autoRestartTimeEnabled_ = mode == QLatin1String("duration");
        autoRestartAttemptsEnabled_ = mode == QLatin1String("attempts");
        autoRestartStallEnabled_ = false;
        autoRestartGoalEnabled_ = autoRestartGoalEnabled_ && (autoRestartTimeEnabled_ || autoRestartAttemptsEnabled_);
    }
    autoRestartGoalColumn_ = setup.value(QLatin1String(kAutoRestartGoalColumnKey), 0).toInt();
    autoRestartGoal_ = setup.value(QLatin1String(kAutoRestartGoalKey)).toString();
    autoRestartFromFirstValid_ = setup.value(QLatin1String(kAutoRestartFromFirstValidKey), false).toBool();
    cpuReference_ = setup.value(QLatin1String(kCpuEngineKey)).toString() == QLatin1String("reference");
    deviceIds_.clear();
    deviceIdsSet_ = false;
    if (setup.contains(QLatin1String(kSearchDevicesKey))) {
        deviceIds_ = CanonicalDevices(
                setup.value(QLatin1String(kSearchDevicesKey)).toString().split(QLatin1Char(','), Qt::SkipEmptyParts));
        deviceIdsSet_ = true;
    } else if (setup.contains(QLatin1String(kSimulationBackendKey))) {
        // the backend of 0.4.3 and before: its devices (with the other computers, which always joined)
        const QString backend = setup.value(QLatin1String(kSimulationBackendKey)).toString();
        deviceIdsSet_ = true;
        if (backend == QLatin1String("reference")) {
            deviceIds_ = {QStringLiteral("cpu")};
            cpuReference_ = true;
        } else if (backend == QLatin1String("optimized-cpu") || backend == QLatin1String("multi-threaded-cpu")) {
            deviceIds_ = {QStringLiteral("cpu")};
        } else if (backend == QLatin1String("cuda") || backend == QLatin1String("hip")) {
            deviceIds_ = {backend};
        } else if (backend == QLatin1String(kGpusBackendId)) {
            if (setup.value(QLatin1String(kCudaCardEnabledKey), true).toBool()) deviceIds_ << QStringLiteral("cuda");
            if (setup.value(QLatin1String(kHipCardEnabledKey), true).toBool()) deviceIds_ << QStringLiteral("hip");
        } else {
            deviceIdsSet_ = false;
        }
        if (deviceIdsSet_) deviceIds_ << QStringLiteral("remote");
    }
}

void SearchController::reloadSetup() {
    if (running_) return;
    configuration_.reload();
    loadSetup();
    cuboidTargets_.reload(configuration_.evaluationTargetSettingsFor(
            QString::fromLatin1(kVolumeEntryEvaluationId)));
    customVolumeTargets_.reload(configuration_.evaluationTargetSettingsFor(
            QString::fromLatin1(kCustomVolumeEntryEvaluationId)));
    poseTargets_.reload(configuration_.evaluationTargetSettingsFor(
            QString::fromLatin1(kPoseTargetEvaluationId)));
    synchronizeSelectedCuboid();
    synchronizeSelectedCustomVolume();
    synchronizeSelectedPoseTarget();
    ++windowChainRevision_;
    emit searchDevicesChanged();
    emit simulationHorizonMsChanged();
    emit previewExtentMsChanged();
    emit conditionScriptChanged();
    emit randomizeSeedsOnStartChanged();
    emit autoRestartChanged();
    emit searchAlgorithmIdChanged();
    emit searchAlgorithmSettingsChanged();
    emit modifierPassesChanged();
    emit windowChainsChanged();
    emit evaluationTargetIdChanged();
    emit evaluationTargetSettingsChanged();
    refreshValidation();
}

void SearchController::connectTas() {
    connect(tas_, &Tas::baseChanged, this, &SearchController::onTasBaseChanged);
    connect(tas_, &Tas::mapChanged, this, [this] {
        useMapTriggers();
        // only the key of the same file's map (identifyMap): its History
        // (a running search's shows already)
        if (applyingMapKey_) {
            if (!running_) refreshSessions();
            return;
        }
        diagnostics::Log("replay: %s", qUtf8Printable(tas_->scenarioPath()));
        emit replayPathChanged();
        emit replayInputStateChanged();
        refreshValidation();
        refreshSessions();
    });
}

void SearchController::useMapTriggers() {
    // the boxes, shapes and poses of the TAS's map, shared by its tabs
    const QString key = tas_->mapKey();
    if (key.isEmpty() || key == triggersMapKey_) return;
    triggersMapKey_ = key;
    SetupStore &map = MapTriggers::Store(key);
    cuboidTargets_.useMap(map, configuration_.evaluationTargetSettingsFor(QString::fromLatin1(kVolumeEntryEvaluationId)));
    customVolumeTargets_.useMap(
            map, configuration_.evaluationTargetSettingsFor(QString::fromLatin1(kCustomVolumeEntryEvaluationId)));
    poseTargets_.useMap(map, configuration_.evaluationTargetSettingsFor(QString::fromLatin1(kPoseTargetEvaluationId)));
    synchronizeSelectedCuboid();
    synchronizeSelectedCustomVolume();
    synchronizeSelectedPoseTarget();
    // (names are followed on one map only, once all its triggers are here)
    antiTriggerMap_ = key;
    antiTriggerIds_.clear();
    followAntiTriggerNames(false);
}

bool SearchController::setTas(Tas *tas) {
    if (tas == nullptr || tas == tas_) return tas == tas_;
    if (running_ || extractingReplayInputs_ || evaluatingBase()) return false;
    disconnect(tas_, nullptr, this, nullptr);
    tas_->unpinPayload();
    tas_ = tas;
    tas_->pinPayload();
    if (ownTas_ && ownTas_.get() != tas) ownTas_.reset();
    connectTas();
    useMapTriggers();
    baseInputScriptUndoHistory_.clear();
    parseBaseInputScript();
    emit tasChanged();
    emit replayPathChanged();
    emit baseInputScriptChanged();
    emit replayInputStateChanged();
    refreshValidation();
    refreshSessions();
    return true;
}

void SearchController::setTab(const QString &id, const QString &name) {
    tabId_ = id;
    tabName_ = name;
}

void SearchController::parseBaseInputScript() {
    InputScriptParseResult parsed = ParseInputScript(tas_->baseScript().toStdString());
    parsedBaseInputCommands_ = std::move(parsed.commands);
    baseInputScriptError_ = parsed.error ? QString::fromStdString(*parsed.error) : QString{};
}

void SearchController::onTasBaseChanged(int, const QString &) {
    parseBaseInputScript();
    emit baseInputScriptChanged();
    if (previewExtentAfterInputs_) emit previewExtentMsChanged();
    emit searchBaseChanged();
    refreshValidation();
}

bool SearchController::searchBaseBehind() const {
    return running_ && searchBaseRevision_ >= 0 && searchBaseRevision_ != tas_->baseRevision();
}

void SearchController::setSearchBaseRevision(int revision) {
    if (searchBaseRevision_ == revision) return;
    searchBaseRevision_ = revision;
    if (revision >= 0) tas_->noteSearched(revision);
    emit searchBaseChanged();
}

SearchController::~SearchController() {
    std::vector<SearchController *> &controllers = Controllers();
    controllers.erase(std::remove(controllers.begin(), controllers.end(), this), controllers.end());
    waitForWorker();
    tas_->unpinPayload();
}

QString SearchController::packsDirectory() const {
    return Preferences().packsDirectory();
}

QString SearchController::replayPath() const {
    return tas_->scenarioPath();
}

QString SearchController::baseInputScript() const {
    return tas_->baseScript();
}

QString SearchController::baseInputScriptError() const {
    return baseInputScriptError_;
}

bool SearchController::canUndoBaseInputScript() const {
    return !baseInputScriptUndoHistory_.empty();
}

bool SearchController::extractingReplayInputs() const {
    return extractingReplayInputs_;
}

bool SearchController::canExtractReplayInputs() const {
    const QFileInfo packsInfo(packsDirectory());
    const QFileInfo replayInfo(replayPath());
    return !shuttingDown_ && !running_ && !extractingReplayInputs_ && !evaluatingBase() &&
            packsInfo.isDir() && packsInfo.isReadable() &&
            replayInfo.isFile() && replayInfo.isReadable() &&
            // Same 13-byte class check as File > Open. Public replays can
            // have a plain .gbx or extensionless download name.
            ReadGbxFileKind(replayInfo.absoluteFilePath()) == GbxFileKind::Replay;
}

QString SearchController::replayInputStatusText() const {
    return replayInputStatusText_;
}

void SearchController::refreshComputeBackends() {
    // (a GPU module installed or gone: the tab's ticks stay, its rows change)
    emit computeBackendsChanged();
    emit searchDevicesChanged();
    checkValidation();
}

void SearchController::setRemoteSearch(remote::RemoteSearch *remoteSearch) {
    if (remoteSearch_ == remoteSearch) return;
    if (remoteSearch_ != nullptr) disconnect(remoteSearch_, nullptr, this, nullptr);
    remoteSearch_ = remoteSearch;
    emit searchDevicesChanged();
    if (remoteSearch_ != nullptr)
        connect(remoteSearch_, &remote::RemoteSearch::devicesChanged, this, [this] {
            emit searchDevicesChanged();
            checkValidation();
        });
    checkValidation();
}

QStringList SearchController::usedDeviceIds() const {
    if (deviceIdsSet_) return deviceIds_;
    // the graphics cards that can search here, or else the CPU (and the other computers)
    QStringList devices;
    if (Preferences().cudaAvailable()) devices << QStringLiteral("cuda");
    if (Preferences().hipAvailable()) devices << QStringLiteral("hip");
    if (devices.isEmpty()) devices << QStringLiteral("cpu");
    devices << QStringLiteral("remote");
    return devices;
}

bool SearchController::deviceAvailable(const QString &id, QString *reason) const {
    const AppPreferences &preferences = Preferences();
    QString why;
    if (id == QLatin1String("cuda") && !preferences.cudaAvailable()) why = preferences.cudaStatusText();
    if (id == QLatin1String("hip") && !preferences.hipAvailable()) why = preferences.hipStatusText();
    if (id == QLatin1String("remote") && remoteMachineNames().isEmpty())
        why = tr("No other computer is in this computer's room or groups.");
    if (reason != nullptr) *reason = why;
    return why.isEmpty();
}

QStringList SearchController::remoteMachineNames() const {
    QStringList names;
    if (remoteSearch_ == nullptr) return names;
    for (const SearchDevice &device : remoteSearch_->devices(tas_ != nullptr ? tas_->mapKey() : QString())) {
        const QString name = remoteSearch_->deviceMachineName(QString::fromStdString(device.remote));
        if (!names.contains(name)) names << name;
    }
    return names;
}

QStringList SearchController::searchDeviceRows() const {
    QStringList ids;
    for (const QVariant &row : searchDevices()) ids << row.toMap().value(QStringLiteral("id")).toString();
    return ids;
}

QVariantList SearchController::searchDevices() const {
    const AppPreferences &preferences = Preferences();
    const QStringList used = usedDeviceIds();
    QVariantList rows;
    const auto add = [&](const QString &id, const QString &name, const QString &summary) {
        QString reason;
        const bool available = deviceAvailable(id, &reason);
        rows.push_back(QVariantMap{{QStringLiteral("id"), id},
                                   {QStringLiteral("name"), name},
                                   {QStringLiteral("summary"), summary},
                                   {QStringLiteral("used"), used.contains(id)},
                                   {QStringLiteral("available"), available},
                                   {QStringLiteral("reason"), reason},
                                   {QStringLiteral("sharedWith"), devicesInOtherTabs_.value(id).toStringList().join(
                                                                          QStringLiteral(", "))}});
    };
    const std::optional<std::uint32_t> threads = preferences.cpuThreads();
    add(QStringLiteral("cpu"), remote::CpuName(),
        cpuReference_ ? tr("Reference, one thread")
        : threads     ? (*threads == 1u ? tr("1 thread") : tr("%1 threads").arg(*threads))
                      : tr("threads not set"));
    const auto gpuSummary = [](bool calibrate, const QString &count) {
        return calibrate ? (count.trimmed().isEmpty() || count.trimmed() == QLatin1String("0")
                                    ? tr("attempts at once: automatic")
                                    : tr("attempts at once: automatic (%1)").arg(count.trimmed()))
                         : tr("%1 attempts at once").arg(count.trimmed());
    };
    if (ComputeModules::Instance().Has(PhysicsBackend::Cuda))
        add(QStringLiteral("cuda"), preferences.cudaCardName(),
            gpuSummary(preferences.cudaCalibrationEnabled(), preferences.cudaParallelSampleCount()));
    if (ComputeModules::Instance().Has(PhysicsBackend::Hip))
        add(QStringLiteral("hip"), preferences.hipCardName(),
            gpuSummary(preferences.hipCalibrationEnabled(), preferences.hipParallelSampleCount()));
    const QStringList machines = remoteMachineNames();
    if (!machines.isEmpty())
        add(QStringLiteral("remote"), tr("Other computers"), machines.join(QStringLiteral(", ")));
    return rows;
}

QVariant SearchController::searchDeviceChoice() const {
    return deviceIdsSet_ ? QVariant(deviceIds_.join(QLatin1Char(','))) : QVariant();
}

void SearchController::setSearchDeviceChoice(const QVariant &choice) {
    if (choice.isValid()) {
        setSearchDeviceIds(choice.toString());
        return;
    }
    if (!deviceIdsSet_) return;
    deviceIds_.clear();
    deviceIdsSet_ = false;
    setup_->remove(QLatin1String(kSearchDevicesKey));
    setup_->remove(QLatin1String(kSimulationBackendKey));
    diagnostics::Log("settings: search devices not chosen");
    emit searchDevicesChanged();
    refreshValidation();
}

QString SearchController::searchDeviceIds() const {
    return usedDeviceIds().join(QLatin1Char(','));
}

void SearchController::setSearchDeviceIds(const QString &ids) {
    const QStringList devices = CanonicalDevices(ids.split(QLatin1Char(','), Qt::SkipEmptyParts));
    if (deviceIdsSet_ && deviceIds_ == devices) return;
    deviceIds_ = devices;
    deviceIdsSet_ = true;
    persist(kSearchDevicesKey, devices.join(QLatin1Char(',')));
    diagnostics::Log("settings: search devices %s", qUtf8Printable(devices.join(QLatin1Char(','))));
    emit searchDevicesChanged();
    checkValidation();
}

void SearchController::setDeviceUsed(const QString &id, bool used) {
    QStringList devices = usedDeviceIds();
    if (used == devices.contains(id) || !kDeviceOrder.contains(id)) return;
    if (used) devices << id;
    else devices.removeAll(id);
    setSearchDeviceIds(devices.join(QLatin1Char(',')));
}

void SearchController::setCpuReference(bool reference) {
    if (cpuReference_ == reference) return;
    cpuReference_ = reference;
    persist(kCpuEngineKey, reference ? QStringLiteral("reference") : QString());
    diagnostics::Log("settings: CPU physics %s", reference ? "reference" : "optimized");
    emit searchDevicesChanged();
    checkValidation();
}

QString SearchController::simulationBackendId() const {
    QStringList devices = usedDeviceIds();
    devices.removeAll(QStringLiteral("remote"));
    if (devices == QStringList{QStringLiteral("cpu")}) {
        if (cpuReference_) return BackendId(PhysicsBackend::Reference);
        const std::optional<std::uint32_t> threads = Preferences().cpuThreads();
        return BackendId(threads && *threads > 1u ? PhysicsBackend::MultiThreadedCpu : PhysicsBackend::OptimizedCpu);
    }
    if (devices.size() == 1) return devices.front();
    if (devices == QStringList{QStringLiteral("cuda"), QStringLiteral("hip")}) return QString::fromLatin1(kGpusBackendId);
    return QStringLiteral("devices");
}

void SearchController::setSimulationBackendId(const QString &value) {
    // (as the backends of before: the CPU's threads are this computer's)
    const bool remote = usedDeviceIds().contains(QStringLiteral("remote"));
    QStringList devices;
    bool reference = false;
    if (value == QLatin1String("reference")) {
        devices << QStringLiteral("cpu");
        reference = true;
    } else if (value == QLatin1String("optimized-cpu") || value == QLatin1String("multi-threaded-cpu")) {
        devices << QStringLiteral("cpu");
    } else if (value == QLatin1String("cuda") || value == QLatin1String("hip")) {
        if (!ComputeModules::Instance().Has(value == QLatin1String("cuda") ? PhysicsBackend::Cuda
                                                                           : PhysicsBackend::Hip)) return;
        devices << value;
    } else if (value == QLatin1String(kGpusBackendId)) {
        if (!Preferences().multipleGpus()) return;
        devices << QStringLiteral("cuda") << QStringLiteral("hip");
    } else {
        return;
    }
    if (remote) devices << QStringLiteral("remote");
    setCpuReference(reference);
    setSearchDeviceIds(devices.join(QLatin1Char(',')));
}

void SearchController::noteDeviceIterations(const QVector<qulonglong> &counts) {
    // attempts a second per device (other computers: added up), at most once a second, over the last 8 s: a
    // graphics card counts a batch at a time, seconds apart
    constexpr qint64 kWindowMs = 8000;
    if (!running_ || static_cast<std::size_t>(counts.size()) != deviceCounts_.size()) return;
    const qint64 now = deviceClock_.elapsed();
    if (!deviceCounts_.empty() && !deviceCounts_.front().empty() && now - deviceCounts_.front().back().first < 1000)
        return;
    QVariantMap speeds = deviceSpeeds_;
    std::map<QString, double> sums;
    for (std::size_t index = 0; index < deviceCounts_.size(); ++index) {
        auto &samples = deviceCounts_[index];
        const qulonglong count = counts[static_cast<qsizetype>(index)];
        if (!samples.empty() && count < samples.back().second) samples.clear();   // (a new restart)
        samples.emplace_back(now, count);
        while (samples.size() > 2 && now - samples[1].first >= kWindowMs) samples.pop_front();
        const auto &[since, from] = samples.front();
        sums[runningDeviceIds_[static_cast<qsizetype>(index)]] +=
                now > since ? static_cast<double>(count - from) * 1000.0 / static_cast<double>(now - since) : 0.0;
    }
    if (deviceCounts_.empty() || deviceCounts_.front().size() < 2) return;
    for (const auto &[id, rate] : sums) speeds.insert(id, tr("%1/s").arg(FormatCompactNumber(rate)));
    deviceSpeeds_ = speeds;
    emit deviceSpeedsChanged();
}

void SearchController::setDevicesInOtherTabs(const QVariantMap &tabsByDevice) {
    if (devicesInOtherTabs_ == tabsByDevice) return;
    devicesInOtherTabs_ = tabsByDevice;
    emit searchDevicesChanged();
}

void SearchController::setTasRestartingInOtherTabs(const QStringList &names) {
    if (tasRestartingInOtherTabs_ == names) return;
    tasRestartingInOtherTabs_ = names;
    emit tasRestartingInOtherTabsChanged();
}

bool SearchController::searchingOnLocalGpu() const {
    return running_ && (runningDeviceIds_.contains(QStringLiteral("cuda")) ||
                        runningDeviceIds_.contains(QStringLiteral("hip")));
}

QString SearchController::simulationHorizonMs() const {
    return simulationHorizonMs_;
}

qint64 SearchController::requiredSimulationHorizonMs() const {
    constexpr qint64 tick = 10;
    qint64 required = tick;
    bool representable = true;
    const auto include = [&](const QVariantMap &settings, bool inputTime) {
        for (const char *key : {"minTimeMs", "maxTimeMs", "targetTimeMs"}) {
            if (QLatin1String(key) == QLatin1String("maxTimeMs") &&
                settings.value("maxTimeMode").toString() == QLatin1String("horizon")) continue;
            bool valid = false;
            qint64 time = settings.value(QString::fromLatin1(key)).toLongLong(&valid);
            if (!valid || time < 0) continue;
            const qint64 offset = inputTime ? tick : 0;
            if (time > kMaximumSimulationHorizonMs - offset) {
                representable = false;
                continue;
            }
            time += offset;
            required = std::max(required, ((time + tick - 1) / tick) * tick);
        }
    };
    for (const QVariant &pass : modifierPasses()) {
        if (!pass.toMap().value(QStringLiteral("enabled"), true).toBool()) continue;
        include(pass.toMap().value(QStringLiteral("settings")).toMap(), true);
    }
    include(evaluationTargetSettings(), false);
    return representable && required <= kMaximumSimulationHorizonMs ? required : -1;
}

bool SearchController::extendSimulationHorizon() {
    if (running_) return false;
    bool valid = false;
    const qint64 current = simulationHorizonMs_.toLongLong(&valid);
    const qint64 required = requiredSimulationHorizonMs();
    if (!valid || required <= current || required < 10) return false;
    setSimulationHorizonMs(QString::number(required));
    return true;
}

bool SearchController::applyValidationFix() {
    if (running_ || validationFix_.isEmpty()) return false;
    // (each change validates again, and this fix with it)
    const QVariantMap fix = validationFix_;
    if (fix.value(QStringLiteral("onlyCpu")).toBool()) setSearchDeviceIds(QStringLiteral("cpu"));
    if (const qint64 horizonMs = fix.value(QStringLiteral("horizonMs")).toLongLong(); horizonMs > 0)
        setSimulationHorizonMs(QString::number(horizonMs));
    return true;
}

void SearchController::previewBaseInputs() {
    // Leaving the history: no restart stays highlighted, and new restarts
    // saved by a running search are not selected behind the base preview.
    selectedCycleRestart_ = -1;
    selectedInputsText_.clear();
    historySelectionExplicit_ = true;
    emit historyChanged();
    emit basePreviewRequested();
}

QString SearchController::conditionScript() const {
    return conditionScript_;
}

QString SearchController::ApproximateGoneText() {
    return tr("Approximate search is gone: searches always run on the game's exact physics now.");
}

void SearchController::noteApproximateGone() {
    diagnostics::Log("settings: saved for approximate search, which is gone: exact physics");
    setupNote_ = ApproximateGoneText();
    emit setupNoteChanged();
}

void SearchController::clearSetupNote() {
    if (setupNote_.isEmpty()) return;
    setupNote_.clear();
    emit setupNoteChanged();
}

bool SearchController::randomizeSeedsOnStart() const {
    return randomizeSeedsOnStart_;
}

QVariantList SearchController::searchAlgorithmOptions() const {
    return configuration_.searchAlgorithmOptions();
}

QVariantList SearchController::modifierOptions() const {
    return configuration_.modifierOptions();
}

QVariantList SearchController::evaluationTargetOptions() const {
    return configuration_.evaluationTargetOptions();
}

QString SearchController::searchAlgorithmId() const {
    return configuration_.searchAlgorithmId();
}

QString SearchController::evaluationTargetId() const {
    return configuration_.evaluationTargetId();
}

QVariantMap SearchController::searchAlgorithmSettings() const {
    return configuration_.searchAlgorithmSettings();
}

QVariantList SearchController::modifierPasses() const {
    return configuration_.modifierPasses();
}

QVariantMap SearchController::evaluationTargetSettings() const {
    return configuration_.evaluationTargetSettings();
}

CuboidTargetModel *SearchController::cuboidTargets() {
    return &cuboidTargets_;
}

CustomVolumeTargetModel *SearchController::customVolumeTargets() {
    return &customVolumeTargets_;
}

bool SearchController::customVolumeDrawing() const {
    return customVolumeTargets_.drawing();
}

PoseTargetModel *SearchController::poseTargets() {
    return &poseTargets_;
}

ConditionTriggers SearchController::conditionTriggers() const {
    // the tab's own lists: an edit counts at once (the map's store gets it a
    // moment later), another tab's comes in as that tab saves it
    ConditionTriggers triggers;
    const auto number = [](const QVariantMap &item, const char *key) {
        return item.value(QLatin1String(key)).toDouble();
    };
    for (const QVariant &value : cuboidTargets_.targets()) {
        const QVariantMap item = value.toMap();
        ConditionTrigger box;
        box.kind = ConditionTrigger::Kind::Box;
        box.name = item.value(QStringLiteral("name")).toString().toStdString();
        box.x = number(item, "centerX");
        box.y = number(item, "centerY");
        box.z = number(item, "centerZ");
        box.sizeX = number(item, "sizeX");
        box.sizeY = number(item, "sizeY");
        box.sizeZ = number(item, "sizeZ");
        box.yawDegrees = number(item, "yawDegrees");
        box.pitchDegrees = number(item, "pitchDegrees");
        box.rollDegrees = number(item, "rollDegrees");
        triggers.push_back(std::move(box));
    }
    for (const QVariant &value : customVolumeTargets_.targets()) {
        const QVariantMap item = value.toMap();
        ConditionTrigger shape;
        shape.kind = ConditionTrigger::Kind::Shape;
        shape.name = item.value(QStringLiteral("name")).toString().toStdString();
        shape.x = number(item, "originX");
        shape.y = number(item, "originY");
        shape.z = number(item, "originZ");
        const QString plane = item.value(QStringLiteral("plane")).toString();
        shape.plane = plane == QLatin1String("xy") ? 0 : plane == QLatin1String("xz") ? 1 : 2;
        shape.depth = number(item, "depth");
        for (const QString &corner : item.value(QStringLiteral("polygon")).toString().split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
            const QStringList uv = corner.split(QLatin1Char(','));
            if (uv.size() == 2) shape.polygon.emplace_back(uv[0].toDouble(), uv[1].toDouble());
        }
        if (shape.polygon.size() >= 3u) triggers.push_back(std::move(shape));
    }
    for (const QVariant &value : poseTargets_.targets()) {
        const QVariantMap item = value.toMap();
        ConditionTrigger pose;
        pose.kind = ConditionTrigger::Kind::Pose;
        pose.name = item.value(QStringLiteral("name")).toString().toStdString();
        pose.x = number(item, "x");
        pose.y = number(item, "y");
        pose.z = number(item, "z");
        triggers.push_back(std::move(pose));
    }
    return triggers;
}

QVariantList SearchController::triggers() const {
    const auto number = [](const QVariant &value) { return QString::number(value.toDouble(), 'g', 6); };
    const auto condition = [](const QString &name) {
        return QString::fromStdString(ConditionTriggerName(name.toStdString()));
    };
    QVariantList rows;
    const auto add = [&](const QString &kind, const QVariantList &items, int count, const auto &detail) {
        for (qsizetype index = 0; index < items.size(); ++index) {
            const QVariantMap item = items[index].toMap();
            const QString name = item.value(QStringLiteral("name")).toString();
            const bool edited = kind == editedTriggerKind_ && static_cast<int>(index) == editedIndexOf(kind);
            const QString summary = tr("%1 · conditions: %2").arg(detail(item), condition(name));
            rows.append(QVariantMap{{QStringLiteral("kind"), kind},
                                    {QStringLiteral("index"), static_cast<int>(index)},
                                    {QStringLiteral("name"), name},
                                    {QStringLiteral("condition"), condition(name)},
                                    {QStringLiteral("summary"), summary},
                                    {QStringLiteral("edited"), edited},
                                    {QStringLiteral("removable"), count > 1}});
        }
    };
    add(QStringLiteral("box"), cuboidTargets_.targets(), cuboidTargets_.count(), [&](const QVariantMap &box) {
        return tr("Box %1 × %2 × %3 m at %4, %5, %6")
                .arg(number(box.value(QStringLiteral("sizeX"))), number(box.value(QStringLiteral("sizeY"))),
                     number(box.value(QStringLiteral("sizeZ"))), number(box.value(QStringLiteral("centerX"))),
                     number(box.value(QStringLiteral("centerY"))), number(box.value(QStringLiteral("centerZ"))));
    });
    add(QStringLiteral("shape"), customVolumeTargets_.targets(), customVolumeTargets_.count(), [&](const QVariantMap &shape) {
        return tr("Shape on the %1 plane at %2, %3, %4")
                .arg(shape.value(QStringLiteral("plane")).toString(), number(shape.value(QStringLiteral("originX"))),
                     number(shape.value(QStringLiteral("originY"))), number(shape.value(QStringLiteral("originZ"))));
    });
    add(QStringLiteral("pose"), poseTargets_.targets(), poseTargets_.count(), [&](const QVariantMap &pose) {
        return tr("Car pose at %1, %2, %3")
                .arg(number(pose.value(QStringLiteral("x"))), number(pose.value(QStringLiteral("y"))),
                     number(pose.value(QStringLiteral("z"))));
    });
    return rows;
}

QVariantList SearchController::entryTriggers() const {
    QVariantList rows = triggers();
    rows.removeIf([](const QVariant &row) {
        return row.toMap().value(QStringLiteral("kind")).toString() == QLatin1String("pose");
    });
    return rows;
}

QString SearchController::builtInTargetScript(const QString &name) const {
    for (const BuiltInTarget &target : BuiltInTargets()) {
        if (QString::fromStdString(target.name) != name) continue;
        QString script = QString::fromStdString(target.kinds.front().script);
        const QVariantList choices = entryTriggers();
        if (choices.isEmpty()) return script;
        // the shape the Shape target uses while it is the target, else the box the Box target uses (the one
        // chosen in the Target panel); the map's first box or shape when it uses none
        QString chosen = choices.front().toMap().value(QStringLiteral("condition")).toString();
        const bool shape = evaluationTargetId() == QLatin1String(kCustomVolumeEntryEvaluationId);
        for (const QVariant &row : shape ? customVolumeTargets_.targets() : cuboidTargets_.targets()) {
            const QVariantMap item = row.toMap();
            if (item.value(QStringLiteral("selected")).toBool())
                chosen = QString::fromStdString(ConditionTriggerName(item.value(QStringLiteral("name")).toString().toStdString()));
        }
        for (const BuiltInTargetInput &input : target.inputs) {
            if (input.as == "trigger")
                script = ScriptBank::Instance().setLet(script, QString::fromStdString(input.let), chosen);
        }
        return script;
    }
    return {};
}

int SearchController::addTrigger(const QString &kind, const QVector3D &at) {
    if (customVolumeDrawing()) return -1;   // (the new one would be the edited one)
    int added = -1;
    if (kind == QLatin1String("box")) added = cuboidTargets_.addTarget(at.x(), at.y(), at.z());
    if (kind == QLatin1String("shape")) added = customVolumeTargets_.addTarget(QStringLiteral("xz"), at.x(), at.y(), at.z());
    if (kind == QLatin1String("pose")) added = poseTargets_.addTarget(at.x(), at.y(), at.z(), QQuaternion());
    if (added >= 0) setEditedTriggerKind(kind);
    return added;
}

int SearchController::editedIndexOf(const QString &kind) const {
    if (kind == QLatin1String("box")) return cuboidTargets_.editedIndex();
    if (kind == QLatin1String("shape")) return customVolumeTargets_.editedIndex();
    if (kind == QLatin1String("pose")) return poseTargets_.editedIndex();
    return -1;
}

void SearchController::setEditedTriggerKind(const QString &kind) {
    if (editedTriggerKind_ == kind) return;
    // (a shape's outline is drawn with its editor open)
    if (kind != QLatin1String("shape")) customVolumeTargets_.endDrawing();
    editedTriggerKind_ = kind;
    emit editedTriggerKindChanged();
    if (!triggersTimer_.isActive()) triggersTimer_.start();
}

void SearchController::editTrigger(const QString &kind, int index) {
    // An outline being drawn is the edited shape's, which stays the edited one
    // until the outline is finished or cancelled.
    if (customVolumeDrawing() &&
        (kind != QLatin1String("shape") || index != customVolumeTargets_.editedIndex()))
        return;
    if (kind == QLatin1String("box")) cuboidTargets_.editTarget(index);
    else if (kind == QLatin1String("shape")) customVolumeTargets_.editTarget(index);
    else if (kind == QLatin1String("pose")) poseTargets_.editTarget(index);
    else return;
    setEditedTriggerKind(kind);
}

void SearchController::editTargetTrigger(bool editing) {
    if (targetTriggerEditing_ != editing) {
        targetTriggerEditing_ = editing;
        emit targetTriggerEditingChanged();
    }
    followTargetTrigger();
}

void SearchController::followTargetTrigger() {
    followTargetAfterDrawing_ = targetTriggerEditing_ && customVolumeDrawing();
    if (!targetTriggerEditing_ || followTargetAfterDrawing_) return;
    const QString target = evaluationTargetId();
    if (target == QLatin1String(kVolumeEntryEvaluationId)) {
        editTrigger(QStringLiteral("box"), cuboidTargets_.selectedIndex());
    } else if (target == QLatin1String(kCustomVolumeEntryEvaluationId)) {
        editTrigger(QStringLiteral("shape"), customVolumeTargets_.selectedIndex());
    } else if (target == QLatin1String(kPoseTargetEvaluationId)) {
        editTrigger(QStringLiteral("pose"), poseTargets_.selectedIndex());
    } else {
        // (a target without a trigger of its own)
        targetTriggerEditing_ = false;
        emit targetTriggerEditingChanged();
    }
}

bool SearchController::renameTrigger(const QString &kind, int index, const QString &name) {
    if (kind == QLatin1String("box")) return cuboidTargets_.setName(index, name);
    if (kind == QLatin1String("shape")) return customVolumeTargets_.setName(index, name);
    if (kind == QLatin1String("pose")) return poseTargets_.setName(index, name);
    return false;
}

QString SearchController::tabTargeting(const char *targetId, const QString &triggerId) const {
    if (triggersMapKey_.isEmpty()) return {};
    for (const SearchController *other : Controllers()) {
        // (one without a tab edits a setup: it searches nothing; one whose tab
        // was closed only ends its work)
        if (other == this || other->tabId_.isEmpty() || other->tabClosed_ || other->triggersMapKey_ != triggersMapKey_ ||
            other->evaluationTargetId() != QLatin1String(targetId))
            continue;
        const QString target = QString::fromLatin1(targetId);
        const QVariantMap used = target == QLatin1String(kVolumeEntryEvaluationId) ? other->cuboidTargets_.selectedTarget()
                : target == QLatin1String(kCustomVolumeEntryEvaluationId)
                        ? other->customVolumeTargets_.selectedTarget()
                        : other->poseTargets_.selectedTarget();
        if (used.value(QStringLiteral("id")).toString() == triggerId) return other->tabName_;
    }
    return {};
}

bool SearchController::removeTrigger(const QString &kind, int index) {
    if (kind == QLatin1String("box")) return cuboidTargets_.removeTarget(index);
    if (kind == QLatin1String("shape")) return customVolumeTargets_.removeTarget(index);
    if (kind == QLatin1String("pose")) return poseTargets_.removeTarget(index);
    return false;
}

bool SearchController::canStart() const {
    return !shuttingDown_ && valid_ && !running_ && !extractingReplayInputs_ && !evaluatingBase();
}

bool SearchController::canEvaluateBase() const {
    return !shuttingDown_ && !running_ && !extractingReplayInputs_ && !evaluatingBase() && validate(true).request.has_value();
}

void SearchController::cancelBaseEvaluation() {
    if (baselineEvaluationCancelled_) baselineEvaluationCancelled_->store(true, std::memory_order_relaxed);
}

void SearchController::evaluateBase() {
    if (!canEvaluateBase()) return;
    auto validation = validate(true);
    if (!validation.request) return;
    baselineEvaluationCancelled_ = std::make_shared<std::atomic_bool>(false);
    const auto cancelled = baselineEvaluationCancelled_;
    const auto generation = baselineEvaluationGeneration_;
    baseEvaluationResult_.clear();
    baseEvaluationText_ = QStringLiteral("Evaluating base inputs...");
    QThread *const thread = QThread::create([this, request = *validation.request, cancelled, generation,
                                             script = conditionScript_,
                                             variables = std::move(validation.conditionVariables),
                                             triggers = conditionTriggers()] {
        BackgroundThreadPoint("evaluating the base");
        QVariantMap data{{QStringLiteral("backend"), QStringLiteral("optimized-cpu")},
                         {QStringLiteral("targetId"), QString::fromStdString(request.evaluationTarget.id)},
                         {QStringLiteral("horizonMs"), request.simulationHorizonMs}};
        QString text;
        try {
            SearchRunControl control;
            control.cancellationRequested = [cancelled] { return cancelled->load(std::memory_order_relaxed); };
            const auto result = EvaluateBaseline(request, &control);
            data.insert(QStringLiteral("eligible"), result.has_value());
            if (result) {
                data.insert(QStringLiteral("score"), result->bestScore);
                data.insert(QStringLiteral("evaluationTimeMs"), result->bestEvaluationTimeMs);
                data.insert(QStringLiteral("description"), QString::fromStdString(result->bestEvaluationDescription));
                QVariantList objectives, metrics;
                for (const auto value : result->objectiveScores) objectives.append(value);
                for (const auto value : result->metricValues) metrics.append(value);
                data.insert(QStringLiteral("objectiveScores"), objectives);
                data.insert(QStringLiteral("metricValues"), metrics);
                text = QStringLiteral("Base evaluation\n%1\nScore: %2 at %3 ms")
                        .arg(QString::fromStdString(result->bestEvaluationDescription),
                             QString::number(result->bestScore, 'g', 17),
                             QString::number(result->bestEvaluationTimeMs, 'g', 17));
            } else {
                text = QStringLiteral("Base evaluation\n%1").arg(WhyBaseHasNoScore(request, script, variables, triggers, control));
            }
        } catch (const SearchCancelled &) {
            text = QStringLiteral("Base evaluation cancelled.");
            data.insert(QStringLiteral("cancelled"), true);
        } catch (const std::exception &error) {
            const auto failure = SearchDiagnostic(QStringLiteral("Evaluating base inputs"),
                                                  QString::fromUtf8(error.what()));
            text = QStringLiteral("Base evaluation failed\n%1\n%2")
                    .arg(failure.value(QStringLiteral("reason")).toString(),
                         failure.value(QStringLiteral("guidance")).toString());
            data.insert(QStringLiteral("error"), QString::fromUtf8(error.what()));
            data.insert(QStringLiteral("failure"), failure);
        } catch (...) {
            const auto failure = SearchDiagnostic(QStringLiteral("Evaluating base inputs"),
                                                  QStringLiteral("Unexpected base evaluation failure"));
            text = QStringLiteral("Base evaluation failed\n%1\n%2")
                    .arg(failure.value(QStringLiteral("reason")).toString(),
                         failure.value(QStringLiteral("guidance")).toString());
            data.insert(QStringLiteral("error"), failure.value(QStringLiteral("details")));
            data.insert(QStringLiteral("failure"), failure);
        }
        QMetaObject::invokeMethod(this, [this, generation, data = std::move(data), text = std::move(text)] {
            if (generation != baselineEvaluationGeneration_) {
                baseEvaluationResult_.clear();
                baseEvaluationText_ = QStringLiteral("Settings changed; evaluate base inputs again.");
            } else {
                baseEvaluationResult_ = data;
                baseEvaluationText_ = text;
                diagnostics::Log("base inputs: %s", qUtf8Printable(text));
            }
            emit baseEvaluationChanged();
        }, Qt::QueuedConnection);
    });
    baselineEvaluationThread_ = thread;
    connect(thread, &QThread::finished, this, [this, thread] {
        if (baselineEvaluationThread_ == thread) {
            baselineEvaluationThread_ = nullptr;
            baselineEvaluationCancelled_.reset();
        }
        thread->deleteLater();
        emit baseEvaluationChanged();
        emit canStartChanged();
        emit replayInputStateChanged();
    });
    emit baseEvaluationChanged();
    emit canStartChanged();
    emit replayInputStateChanged();
    thread->setStackSize(static_cast<uint>(kSearchThreadStackBytes));
    thread->start();
}

bool SearchController::running() const {
    return running_;
}

bool SearchController::stopping() const {
    return stopping_;
}

bool SearchController::progressIndeterminate() const {
    return progressIndeterminate_;
}

double SearchController::progressValue() const {
    return progressValue_;
}

QString SearchController::validationMessage() const {
    return validationMessage_;
}

QVariantList SearchController::conditionReference() const {
    QVariantList result;
    const auto append = [&](const auto &entry, const QString &insertion, bool needsPointTarget, bool telemetryOnly,
                            bool notInCustomTargets, bool notInTelemetry, bool customTargetsOnly) {
        QStringList aliases;
        for (const auto &alias : entry.aliases) aliases.push_back(QString::fromStdString(alias));
        result.push_back(QVariantMap{
            {QStringLiteral("name"), QString::fromStdString(entry.name)},
            {QStringLiteral("aliases"), aliases},
            {QStringLiteral("type"), QString::fromStdString(entry.type)},
            {QStringLiteral("units"), QString::fromStdString(entry.units)},
            {QStringLiteral("description"), QString::fromStdString(entry.description)},
            {QStringLiteral("insertion"), insertion},
            {QStringLiteral("conditionsOnly"), entry.conditionsOnly},
            {QStringLiteral("needsPointTarget"), needsPointTarget},
            {QStringLiteral("telemetryOnly"), telemetryOnly},
            {QStringLiteral("notInCustomTargets"), notInCustomTargets},
            {QStringLiteral("notInTelemetry"), notInTelemetry},
            {QStringLiteral("customTargetsOnly"), customTargetsOnly}});
    };
    for (const auto &entry : ConditionSymbols()) {
        if ((!release_search::kStuntExpressions && entry.stuntPoints) ||
            (!release_search::kLastImprovementCar && entry.lastImprovement)) continue;
        append(entry, QString::fromStdString(entry.name), false, entry.telemetryOnly, false, false, false);
    }
    for (const auto &entry : ConditionFunctions())
        append(entry, QString::fromStdString(entry.example), entry.needsPointTarget, false, entry.notInCustomTargets,
               entry.notInTelemetry, entry.customTargetsOnly);
    return result;
}

QString SearchController::statusText() const {
    return statusText_;
}

bool SearchController::liveMetricsVisible() const {
    return liveMetricsVisible_;
}

QString SearchController::iterationCountText() const {
    return iterationCountText_;
}

QString SearchController::iterationCountExactText() const {
    return FormatExactCount(iterationCount_);
}

QString SearchController::iterationCountRawText() const {
    return QString::number(static_cast<qulonglong>(iterationCount_));
}

QString SearchController::throughputText() const {
    return throughputText_;
}

QString SearchController::elapsedText() const {
    return elapsedText_;
}

QString SearchController::resultText() const {
    return resultText_;
}

QString SearchController::bestInputsText() const {
    return bestInputsText_;
}

QString SearchController::autoRestartDuration() const {
    return autoRestartDuration_;
}

QString SearchController::autoRestartAttempts() const {
    return autoRestartAttempts_;
}

// The ticks are saved together, and the mode of 0.4.3 and before goes.
void SearchController::persistAutoRestartTicks() {
    persist(kAutoRestartTimeEnabledKey, autoRestartTimeEnabled_);
    persist(kAutoRestartAttemptsEnabledKey, autoRestartAttemptsEnabled_);
    persist(kAutoRestartStallEnabledKey, autoRestartStallEnabled_);
    persist(kAutoRestartGoalEnabledKey, autoRestartGoalEnabled_);
    setup_->remove(QLatin1String(kAutoRestartModeKey));
}

void SearchController::setAutoRestartTimeEnabled(bool value) {
    if (autoRestartTimeEnabled_ == value) return;
    autoRestartTimeEnabled_ = value;
    persistAutoRestartTicks();
    emit autoRestartChanged();
    refreshValidation();
}

void SearchController::setAutoRestartAttemptsEnabled(bool value) {
    if (autoRestartAttemptsEnabled_ == value) return;
    autoRestartAttemptsEnabled_ = value;
    persistAutoRestartTicks();
    emit autoRestartChanged();
    refreshValidation();
}

void SearchController::setAutoRestartStallEnabled(bool value) {
    if (autoRestartStallEnabled_ == value) return;
    autoRestartStallEnabled_ = value;
    persistAutoRestartTicks();
    emit autoRestartChanged();
    refreshValidation();
}

void SearchController::setAutoRestartStall(const QString &value) {
    if (autoRestartStall_ == value) return;
    autoRestartStall_ = value;
    persist(kAutoRestartStallKey, value);
    emit autoRestartChanged();
    refreshValidation();
}

void SearchController::setAutoRestartGoalEnabled(bool value) {
    if (autoRestartGoalEnabled_ == value) return;
    autoRestartGoalEnabled_ = value;
    persistAutoRestartTicks();
    emit autoRestartChanged();
    refreshValidation();
}

void SearchController::setAutoRestartGoalColumn(int value) {
    if (autoRestartGoalColumn_ == value) return;
    autoRestartGoalColumn_ = value;
    persist(kAutoRestartGoalColumnKey, value);
    emit autoRestartChanged();
    refreshValidation();
}

void SearchController::setAutoRestartGoal(const QString &value) {
    if (autoRestartGoal_ == value) return;
    autoRestartGoal_ = value;
    persist(kAutoRestartGoalKey, value);
    emit autoRestartChanged();
    refreshValidation();
}

void SearchController::setAutoRestartFromFirstValid(bool value) {
    if (autoRestartFromFirstValid_ == value) return;
    autoRestartFromFirstValid_ = value;
    persist(kAutoRestartFromFirstValidKey, value);
    emit autoRestartChanged();
}

QVariantList SearchController::restartGoalColumns() const {
    OptionSettings settings;
    const QVariantMap values = configuration_.evaluationTargetSettings();
    for (auto entry = values.cbegin(); entry != values.cend(); ++entry)
        settings[entry.key().toStdString()] = entry.value().toString().toStdString();
    const QVariantList columns = SearchSessionStore::TargetColumns(
            configuration_.evaluationTargetId().toStdString(), settings);
    QVariantList usable;
    for (qsizetype index = 0; index < columns.size(); ++index) {
        const QVariantMap column = columns.at(index).toMap();
        const QString better = column.value(QStringLiteral("better")).toString();
        if (better.isEmpty()) continue;
        const QString kind = column.value(QStringLiteral("kind")).toString();
        const QString unit = kind == QLatin1String("speed") ? QStringLiteral("km/h")
                : kind == QLatin1String("time") || kind == QLatin1String("finishTime") ? QStringLiteral("s")
                : kind == QLatin1String("distance") ? QStringLiteral("m") : QString();
        usable.append(QVariantMap{{QStringLiteral("index"), static_cast<int>(index)},
                                  {QStringLiteral("label"), column.value(QStringLiteral("label"))},
                                  {QStringLiteral("kind"), kind},
                                  {QStringLiteral("better"), better},
                                  {QStringLiteral("unit"), unit}});
    }
    return usable;
}

std::optional<RestartGoal> SearchController::restartGoal(QString *error) const {
    if (!autoRestartGoalEnabled_) return std::nullopt;
    const QVariantList columns = restartGoalColumns();
    if (columns.isEmpty()) {
        if (error != nullptr) *error = QStringLiteral("This target has no result to reach.");
        return std::nullopt;
    }
    QVariantMap column = columns.front().toMap();
    for (const QVariant &entry : columns) {
        if (entry.toMap().value(QStringLiteral("index")).toInt() == autoRestartGoalColumn_) column = entry.toMap();
    }
    const auto value = ParseRestartGoal(column.value(QStringLiteral("kind")).toString(), autoRestartGoal_);
    if (!value) {
        if (error != nullptr)
            *error = QStringLiteral("The %1 to reach is not a number.")
                             .arg(column.value(QStringLiteral("label")).toString().toLower());
        return std::nullopt;
    }
    return RestartGoal{column.value(QStringLiteral("index")).toInt(), *value,
                       column.value(QStringLiteral("better")).toString() == QLatin1String("higher")};
}

void SearchController::openResultsFolder() {
    QString folder = selectedSessionDirectory_;
    if (folder.isEmpty() || !QFileInfo(folder).isDir()) {
        folder = SearchSessionStore::Root();
        QDir().mkpath(folder);
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
}

QString SearchController::resultFileNameExample(const QString &pattern) const {
    QJsonArray metrics;
    const QVariantList all = SearchSessionStore::TargetColumns(
            configuration_.evaluationTargetId().toStdString(), {});
    for (const QVariant &column : all) {
        const QString kind = column.toMap().value(QStringLiteral("kind")).toString();
        metrics.append(kind == QLatin1String("speed") ? 86.4
                       : kind == QLatin1String("time") ? 23450.0
                       : kind == QLatin1String("finishTime") ? 23450000000.0
                       : kind == QLatin1String("distance") ? 1.25 : 42.0);
    }
    return ResultFileStem(pattern, QStringLiteral("A01-Race"), 12, QDateTime::currentDateTime(),
                          QJsonArray::fromVariantList(all), metrics) + QStringLiteral(".txt");
}

QVariantList SearchController::sessionOptions() const {
    return sessionOptions_;
}

QString SearchController::selectedSessionDirectory() const {
    return selectedSessionDirectory_;
}

QVariantList SearchController::cycleRows() const {
    return cycleRows_;
}

QVariantMap SearchController::liveRow() const {
    return liveRow_;
}

QString SearchController::selectedInputsText() const {
    return selectedInputsText_;
}

void SearchController::setAutoRestartDuration(const QString &value) {
    if (autoRestartDuration_ == value) return;
    autoRestartDuration_ = value;
    persist(kAutoRestartDurationKey, value);
    emit autoRestartChanged();
    refreshValidation();
}

void SearchController::setAutoRestartAttempts(const QString &value) {
    if (autoRestartAttempts_ == value) return;
    autoRestartAttempts_ = value;
    persist(kAutoRestartAttemptsKey, value);
    emit autoRestartChanged();
    refreshValidation();
}

void SearchController::setReplayPath(const QString &value) {
    if (tas_->scenarioPath() == value) return;
    // A saved TAS keeps its map: another file opens in a TAS of its own
    // (TabManager). A TAS not saved yet takes the file, its map found by
    // refreshSessions.
    if (tas_->stored()) {
        diagnostics::Log("replay: %s refused: the TAS %s has a map",
                         qUtf8Printable(value), qUtf8Printable(tas_->name()));
        return;
    }
    tas_->setMap(value, {}, {});
}

void SearchController::setBaseInputScript(const QString &value) {
    applyBaseInputScript(value, true);
}

void SearchController::applyBaseInputScript(const QString &value,
                                            bool recordUndo) {
    if (tas_->baseScript() == value) {
        return;
    }
    if (recordUndo) {
        constexpr std::size_t MaximumUndoEntries = 100u;
        if (baseInputScriptUndoHistory_.size() == MaximumUndoEntries) {
            baseInputScriptUndoHistory_.erase(
                    baseInputScriptUndoHistory_.begin());
        }
        baseInputScriptUndoHistory_.push_back(tas_->baseScript());
    }
    tas_->setBase(value, {QStringLiteral("edit"), tabId_, tabName_, {}, {}});
}

bool SearchController::undoBaseInputScript() {
    if (baseInputScriptUndoHistory_.empty()) {
        return false;
    }
    QString previous = std::move(baseInputScriptUndoHistory_.back());
    baseInputScriptUndoHistory_.pop_back();
    applyBaseInputScript(previous, false);
    return true;
}

void SearchController::keepInputs(const QString &script, const QVariantMap &source) {
    if (script.trimmed().isEmpty() || tas_->baseScript() == script) return;
    constexpr std::size_t MaximumUndoEntries = 100u;
    if (baseInputScriptUndoHistory_.size() == MaximumUndoEntries)
        baseInputScriptUndoHistory_.erase(baseInputScriptUndoHistory_.begin());
    baseInputScriptUndoHistory_.push_back(tas_->baseScript());
    diagnostics::Log("TAS %s: a result kept as the base", qUtf8Printable(tas_->name()));
    // the search's best: which History row it is (its session and restart)
    QVariantMap from = source;
    if (from.value(QStringLiteral("search")).toString() == QLatin1String("best") &&
        !from.contains(QStringLiteral("session")) && !searchSessionDirectory_.isEmpty() &&
        liveRow_.contains(QStringLiteral("restart"))) {
        from.insert(QStringLiteral("session"), searchSessionDirectory_);
        from.insert(QStringLiteral("restart"), liveRow_.value(QStringLiteral("restart")).toLongLong());
    }
    tas_->setBase(script, {QStringLiteral("keep"), tabId_, tabName_, from, {}});
}

void SearchController::setSearchAlgorithmId(const QString &value) {
    if (!configuration_.setSearchAlgorithmId(value)) return;
    emit searchAlgorithmIdChanged();
    emit searchAlgorithmSettingsChanged();
    refreshValidation();
}

void SearchController::setSimulationHorizonMs(const QString &value) {
    if (simulationHorizonMs_ == value) {
        return;
    }
    simulationHorizonMs_ = value;
    persist(kSimulationHorizonKey, value);
    emit simulationHorizonMsChanged();
    setConditionScript(conditionScript_);  // (anti-triggers that last to the search's end)
    refreshValidation();
    propagateWindowChain(QStringLiteral("searchEnd"));
}

// A time set: the base run is drawn to it (not after its last input).
void SearchController::setPreviewExtentMs(const QString &value) {
    const bool wasAfterInputs = previewExtentAfterInputs_;
    if (previewExtentMs_ == value && !wasAfterInputs) return;
    previewExtentMs_ = value;
    previewExtentAfterInputs_ = false;
    persist(kPreviewExtentKey, value);
    persist(kPreviewExtentAfterInputsKey, false);
    emit previewExtentMsChanged();
    propagateWindowChain(QStringLiteral("previewExtent"));
}

void SearchController::setPreviewExtentAfterInputs(bool value) {
    if (previewExtentAfterInputs_ == value) return;
    previewExtentAfterInputs_ = value;
    persist(kPreviewExtentAfterInputsKey, value);
    emit previewExtentMsChanged();
    propagateWindowChain(QStringLiteral("previewExtent"));
}

void SearchController::setPreviewExtentAfterMs(const QString &value) {
    if (previewExtentAfterMs_ == value) return;
    previewExtentAfterMs_ = value;
    persist(kPreviewExtentAfterMsKey, value);
    emit previewExtentMsChanged();
    propagateWindowChain(QStringLiteral("previewExtent"));
}

qint64 SearchController::previewEndMs() const {
    bool ok = false;
    if (!previewExtentAfterInputs_) {
        const qint64 time = previewExtentMs_.toLongLong(&ok);
        return ok ? time : -1;
    }
    const qint64 after = previewExtentAfterMs_.toLongLong(&ok);
    if (!ok || after < 0) return -1;
    qint64 last = 0;
    for (const ParsedInputCommand &command : parsedBaseInputCommands_) last = std::max<qint64>(last, command.userTimeMs);
    // on the 10 ms tick
    const qint64 end = (last + after + 9) / 10 * 10;
    return std::clamp<qint64>(end, 10, kMaximumSimulationHorizonMs);
}

void SearchController::setConditionScript(const QString &given) {
    const QString value = withSearchEnd(given);
    if (conditionScript_ == value) {
        return;
    }
    conditionScript_ = value;
    persist(kConditionScriptKey, value);
    emit conditionScriptChanged();
    refreshValidation();
}

void SearchController::noteSearchActivity() {
    searchActivity_.start();
    stuckReported_ = false;
}

// A search that reports nothing for two minutes (no stage, count or metrics:
// a GPU batch that never returns, a wait that never ends) is stuck: the user
// is told, and the log gets where each thread is, once.
void SearchController::checkSearchActivity() {
    if (!running_) {
        searchActivityWatch_.stop();
        return;
    }
    if (stopping_ || stuckReported_ || !searchActivity_.isValid() || searchActivity_.elapsed() < stuckAfterMs_) return;
    stuckReported_ = true;
    app::LogThreadStacks("search " + std::to_string(searchSerial_) + ": no progress for " +
                         std::to_string(searchActivity_.elapsed() / 1000) + " s");
    setStatusText(tr("The search has made no progress for 2 minutes: it may be stuck (a graphics card that stopped "
                     "responding can do this). Stop it and start it again; the log says where it stopped."));
}

void SearchController::setRandomizeSeedsOnStart(bool value) {
    if (randomizeSeedsOnStart_ == value) {
        return;
    }
    randomizeSeedsOnStart_ = value;
    persist(kRandomizeSeedsOnStartKey, value);
    emit randomizeSeedsOnStartChanged();
}

void SearchController::setEvaluationTargetId(const QString &value) {
    if (!configuration_.setEvaluationTargetId(value)) return;
    diagnostics::Log("settings: target %s", qUtf8Printable(value));
    // Each target keeps its own chain.
    ++windowChainRevision_;
    emit windowChainsChanged();
    emit evaluationTargetIdChanged();
    emit evaluationTargetSettingsChanged();
    synchronizeSelectedCuboid();
    synchronizeSelectedCustomVolume();
    synchronizeSelectedPoseTarget();
    refreshValidation();
}

void SearchController::setSearchAlgorithmSetting(const QString &key,
                                                 const QString &value) {
    if (!configuration_.setSearchAlgorithmSetting(key, value)) return;
    emit searchAlgorithmSettingsChanged();
    refreshValidation();
}

bool SearchController::setLocalBasicBuildOnBest(quint64 revision, const BasicBuildOnBestState &expected,
                                                const BasicBuildOnBestState &wanted) {
    if (shuttingDown_ || running_ || stopping_ || extractingReplayInputs_ || evaluatingBase() ||
        setup_->revision() != revision) return false;
    const auto changed = configuration_.setBasicBuildOnBest(expected, wanted);
    if (setup_->revision() != revision) {
        emit searchAlgorithmSettingsChanged();
        refreshValidation();
    }
    return changed && setup_->revision() == revision + 1 && configuration_.basicBuildOnBest() == wanted;
}

void SearchController::addModifierPass(const QString &id) {
    if (!configuration_.addModifierPass(id)) return;
    emit modifierPassesChanged();
    refreshValidation();
}

void SearchController::removeModifierPass(int index) {
    if (!configuration_.removeModifierPass(index)) return;
    emit modifierPassesChanged();
    refreshValidation();
}

void SearchController::moveModifierPass(int fromIndex, int toIndex) {
    if (!configuration_.moveModifierPass(fromIndex, toIndex)) return;
    emit modifierPassesChanged();
    refreshValidation();
}

void SearchController::setModifierPassId(int index, const QString &id) {
    if (!configuration_.setModifierPassId(index, id)) return;
    emit modifierPassesChanged();
    refreshValidation();
}

void SearchController::setModifierPassEnabled(int index, bool enabled) {
    if (running_ || !configuration_.setModifierPassEnabled(index, enabled)) return;
    emit modifierPassesChanged();
    refreshValidation();
}

bool SearchController::setModifierPassFlags(const QVariantList &expected, const QList<bool> &enabled) {
    if (shuttingDown_ || running_ || stopping_ || extractingReplayInputs_ || evaluatingBase() ||
        !configuration_.setModifierPassFlags(expected, enabled)) return false;
    emit modifierPassesChanged();
    refreshValidation();
    return true;
}

void SearchController::restoreModifierPasses(const QVariantList &recorded) {
    const auto chains = [this] {
        QVariantList result;
        for (int index = 0; index < configuration_.modifierPasses().size(); ++index)
            result.push_back(configuration_.modifierPassChain(index));
        return result;
    };
    const QVariantList before = chains();
    if (!configuration_.restoreModifierPasses(recorded)) return;
    emit modifierPassesChanged();
    if (chains() != before) {
        ++windowChainRevision_;
        emit windowChainsChanged();
    }
    refreshValidation();
}

bool SearchController::restoreModifierPassWindows(const QVariantList &wanted) {
    if (shuttingDown_ || running_ || stopping_ || extractingReplayInputs_ || evaluatingBase() ||
        !configuration_.restoreModifierWindows(wanted)) return false;
    emit modifierPassesChanged();
    refreshValidation();
    return true;
}

void SearchController::setModifierPassSetting(int index,
                                              const QString &key,
                                              const QString &value) {
    if (!configuration_.setModifierPassSetting(index, key, value)) return;
    emit modifierPassesChanged();
    refreshValidation();
    if (key == QStringLiteral("minTimeMs") ||
        key == QStringLiteral("maxTimeMs") ||
        key == QStringLiteral("maxTimeMode")) {
        propagateWindowChain(QStringLiteral("pass:") + QString::number(index));
    }
}

namespace {

// White when never chained, like TICK.
QVariantMap NormalizedChain(const QVariantMap &chain) {
    return {{QStringLiteral("color"),
             chain.value(QStringLiteral("color"), QStringLiteral("white"))},
            {QStringLiteral("linked"),
             chain.value(QStringLiteral("linked"), false).toBool()}};
}

bool ChainedTogether(const QVariantMap &first, const QVariantMap &second) {
    return first.value(QStringLiteral("linked")).toBool() &&
           second.value(QStringLiteral("linked")).toBool() &&
           first.value(QStringLiteral("color")) ==
                   second.value(QStringLiteral("color"));
}

QString StoredChainKey(const QString &key, const QString &evaluationTargetId) {
    return key == QStringLiteral("target")
            ? QStringLiteral("chains/evaluation/") + evaluationTargetId
            : QStringLiteral("chains/") + key;
}

}  // namespace

QStringList SearchController::windowChainKeys() const {
    QStringList keys;
    for (int index = 0; index < configuration_.modifierPasses().size(); ++index) {
        keys << QStringLiteral("pass:") + QString::number(index);
    }
    keys << QStringLiteral("target") << QStringLiteral("searchEnd")
         << QStringLiteral("previewExtent");
    return keys;
}

QVariantMap SearchController::windowChain(const QString &key) const {
    if (key.startsWith(QStringLiteral("pass:"))) {
        return NormalizedChain(configuration_.modifierPassChain(
                key.mid(5).toInt()));
    }
    return NormalizedChain(
            setup_->value(StoredChainKey(key, configuration_.evaluationTargetId())).toMap());
}

void SearchController::setWindowChain(const QString &key, const QString &color,
                                      bool linked) {
    const QVariantMap chain{{QStringLiteral("color"), color},
                            {QStringLiteral("linked"), linked}};
    if (key.startsWith(QStringLiteral("pass:"))) {
        configuration_.setModifierPassChain(key.mid(5).toInt(), chain);
        emit modifierPassesChanged();
    } else {
        setup_->setValue(StoredChainKey(key, configuration_.evaluationTargetId()), chain);
    }
    ++windowChainRevision_;
    emit windowChainsChanged();
    if (!linked) return;
    // A window joining a chain takes the window the chain already has.
    for (const QString &other : windowChainKeys()) {
        if (other == key || !ChainedTogether(chain, windowChain(other))) continue;
        if (const auto window = chainWindow(other)) {
            propagatingWindowChain_ = true;
            applyChainWindow(key, *window);
            propagatingWindowChain_ = false;
            return;
        }
    }
}

std::optional<SearchController::ChainWindow> SearchController::chainWindow(
        const QString &key) const {
    if (key == QStringLiteral("searchEnd")) {
        return ChainWindow{false, {}, simulationHorizonMs_,
                           QStringLiteral("fixed")};
    }
    if (key == QStringLiteral("previewExtent")) {
        return ChainWindow{false, {}, QString::number(previewEndMs()), QStringLiteral("fixed")};
    }
    const QVariantMap settings = key == QStringLiteral("target")
            ? configuration_.evaluationTargetSettings()
            : configuration_.modifierPasses()
                      .value(key.mid(5).toInt())
                      .toMap()
                      .value(QStringLiteral("settings"))
                      .toMap();
    if (!settings.contains(QStringLiteral("minTimeMs")) ||
        !settings.contains(QStringLiteral("maxTimeMs"))) {
        return std::nullopt;
    }
    return ChainWindow{
            true, settings.value(QStringLiteral("minTimeMs")).toString(),
            settings.value(QStringLiteral("maxTimeMs")).toString(),
            settings.value(QStringLiteral("maxTimeMode"), QStringLiteral("fixed"))
                    .toString()};
}

void SearchController::applyChainWindow(const QString &key,
                                        const ChainWindow &window) {
    // "Until search end" ends at Search end.
    const QString end = window.endMode == QStringLiteral("horizon")
            ? simulationHorizonMs_ : window.end;
    if (key == QStringLiteral("searchEnd")) {
        if (window.endMode != QStringLiteral("horizon")) {
            setSimulationHorizonMs(end);
        }
        return;
    }
    if (key == QStringLiteral("previewExtent")) {
        setPreviewExtentMs(end);
        return;
    }
    const auto target = chainWindow(key);
    if (!target) return;
    const auto set = [&](const QString &name, const QString &value) {
        if (key == QStringLiteral("target")) {
            setEvaluationTargetSetting(name, value);
        } else {
            setModifierPassSetting(key.mid(5).toInt(), name, value);
        }
    };
    if (window.hasStart) set(QStringLiteral("minTimeMs"), window.start);
    set(QStringLiteral("maxTimeMode"), window.endMode);
    set(QStringLiteral("maxTimeMs"), window.end);
}

void SearchController::beginWindowRestore() { propagatingWindowChain_ = true; }

void SearchController::endWindowRestore() {
    const QString shown = QStringLiteral("previewExtent");
    const QVariantMap chain = windowChain(shown);
    for (const QString &other : windowChainKeys()) {
        if (other == shown || !ChainedTogether(chain, windowChain(other))) continue;
        if (const auto window = chainWindow(other)) {
            applyChainWindow(shown, *window);
            break;
        }
    }
    propagatingWindowChain_ = false;
}

void SearchController::propagateWindowChain(const QString &key) {
    if (propagatingWindowChain_) return;
    const QVariantMap chain = windowChain(key);
    if (!chain.value(QStringLiteral("linked")).toBool()) return;
    const auto window = chainWindow(key);
    if (!window) return;
    propagatingWindowChain_ = true;
    for (const QString &other : windowChainKeys()) {
        if (other != key && ChainedTogether(chain, windowChain(other))) {
            applyChainWindow(other, *window);
        }
    }
    propagatingWindowChain_ = false;
}

QString SearchController::changedSettings(const QString &componentId, const QVariantMap &settings,
                                          const QStringList &keys, const QVariantMap &labels) const {
    const std::string id = componentId.toStdString();
    const OptionSettings *defaults = nullptr;
    if (const auto *target = FindEvaluationTarget(id)) defaults = &target->defaultSettings;
    if (const auto *modifier = FindModifier(id)) defaults = &modifier->defaultSettings;
    if (const auto *algorithm = FindSearchAlgorithm(id)) defaults = &algorithm->defaultSettings;
    QStringList changed;
    for (const QString &key : keys) {
        const auto found = defaults != nullptr ? defaults->find(key.toStdString()) : OptionSettings::const_iterator();
        const QString fallback = defaults != nullptr && found != defaults->end()
                ? QString::fromStdString(found->second) : QString();
        if (settings.value(key, fallback).toString() == fallback) continue;
        // the form's own short name, else the one the window uses
        const QString label = labels.value(key).toString();
        changed.append(!label.isEmpty() ? label : QString::fromStdString(SettingLabel(id, key.toStdString())));
    }
    changed.removeAll(QString());
    changed.removeDuplicates();
    return changed.join(QStringLiteral(", "));
}

void SearchController::setEvaluationTargetSetting(const QString &key,
                                                  const QString &value) {
    const bool isCuboid = configuration_.evaluationTargetId() ==
            QString::fromLatin1(kVolumeEntryEvaluationId);
    // Cuboid geometry belongs to the cuboid list; how a cuboid is judged
    // is a setting like any other.
    if (!configuration_.setEvaluationTargetSetting(
                key, value, !isCuboid || key == QStringLiteral("measure"))) {
        return;
    }
    if (isCuboid) {
        synchronizeCuboidSetting(key, value);
    } else if (configuration_.evaluationTargetId() ==
               QString::fromLatin1(kCustomVolumeEntryEvaluationId)) {
        synchronizeCustomVolumeSetting(key, value);
    } else if (configuration_.evaluationTargetId() ==
               QString::fromLatin1(kPoseTargetEvaluationId)) {
        synchronizePoseTargetSetting(key, value);
    }
    emit evaluationTargetSettingsChanged();
    refreshValidation();
    if (key == QStringLiteral("minTimeMs") ||
        key == QStringLiteral("maxTimeMs") ||
        key == QStringLiteral("maxTimeMode")) {
        propagateWindowChain(QStringLiteral("target"));
    }
}

void SearchController::synchronizeSelectedCuboid() {
    if (configuration_.evaluationTargetId() !=
        QString::fromLatin1(kVolumeEntryEvaluationId)) {
        return;
    }
    const QVariantMap target = cuboidTargets_.selectedTarget();
    bool changed = false;
    constexpr const char *keys[] = {
            "centerX", "centerY", "centerZ", "sizeX", "sizeY", "sizeZ",
            "yawDegrees", "pitchDegrees", "rollDegrees"};
    for (const char *const key : keys) {
        const QString qKey = QString::fromLatin1(key);
        changed |= configuration_.setEvaluationTargetSetting(
                qKey, target.value(qKey).toString(), false);
    }
    if (changed) {
        emit evaluationTargetSettingsChanged();
        refreshValidation();
    }
}

void SearchController::synchronizeCuboidSetting(const QString &key,
                                                const QString &value) {
    const int index = cuboidTargets_.selectedIndex();
    if (key == QStringLiteral("centerX")) {
        cuboidTargets_.setCenterComponent(index, QStringLiteral("x"), value);
    } else if (key == QStringLiteral("centerY")) {
        cuboidTargets_.setCenterComponent(index, QStringLiteral("y"), value);
    } else if (key == QStringLiteral("centerZ")) {
        cuboidTargets_.setCenterComponent(index, QStringLiteral("z"), value);
    } else if (key == QStringLiteral("sizeX")) {
        cuboidTargets_.setSizeComponent(index, QStringLiteral("x"), value);
    } else if (key == QStringLiteral("sizeY")) {
        cuboidTargets_.setSizeComponent(index, QStringLiteral("y"), value);
    } else if (key == QStringLiteral("sizeZ")) {
        cuboidTargets_.setSizeComponent(index, QStringLiteral("z"), value);
    } else if (key.endsWith(QStringLiteral("Degrees"))) {
        cuboidTargets_.setAngle(index, key.chopped(7), value);
    }
}

void SearchController::focusSelectedCuboid() {
    const QVariantMap target = cuboidTargets_.editedTarget();
    const QVariant center = target.value(QStringLiteral("center"));
    const QVariant size = target.value(QStringLiteral("size"));
    if (!center.canConvert<QVector3D>() || !size.canConvert<QVector3D>()) {
        return;
    }
    emit cuboidFocusRequested(
            center.value<QVector3D>(), size.value<QVector3D>());
}

void SearchController::synchronizeSelectedCustomVolume() {
    if (configuration_.evaluationTargetId() !=
        QString::fromLatin1(kCustomVolumeEntryEvaluationId)) {
        return;
    }
    const QVariantMap target = customVolumeTargets_.selectedTarget();
    bool changed = false;
    constexpr const char *keys[] = {
            "plane", "originX", "originY", "originZ", "depth", "polygon"};
    for (const char *const key : keys) {
        const QString qKey = QString::fromLatin1(key);
        changed |= configuration_.setEvaluationTargetSetting(
                qKey, target.value(qKey).toString());
    }
    if (changed) {
        emit evaluationTargetSettingsChanged();
        refreshValidation();
    }
}

void SearchController::synchronizeCustomVolumeSetting(
        const QString &key,
        const QString &value) {
    const int index = customVolumeTargets_.selectedIndex();
    if (key == QStringLiteral("plane")) {
        customVolumeTargets_.setPlane(index, value);
    } else if (key == QStringLiteral("originX")) {
        customVolumeTargets_.setOriginComponent(
                index, QStringLiteral("x"), value);
    } else if (key == QStringLiteral("originY")) {
        customVolumeTargets_.setOriginComponent(
                index, QStringLiteral("y"), value);
    } else if (key == QStringLiteral("originZ")) {
        customVolumeTargets_.setOriginComponent(
                index, QStringLiteral("z"), value);
    } else if (key == QStringLiteral("depth")) {
        customVolumeTargets_.setDepth(index, value);
    } else if (key == QStringLiteral("polygon")) {
        customVolumeTargets_.setPolygon(index, value);
    }
}

void SearchController::focusSelectedCustomVolume() {
    const QVariantMap target = customVolumeTargets_.editedTarget();
    emit customVolumeFocusRequested(
            target.value(QStringLiteral("focusCenter")).value<QVector3D>(),
            target.value(QStringLiteral("focusSize")).value<QVector3D>());
}

void SearchController::beginCustomVolumeDrawing() {
    // The shape edited, whatever the target: conditions use shapes too.
    customVolumeTargets_.beginDrawing();
}

void SearchController::finishCustomVolumeDrawing() {
    customVolumeTargets_.finishDrawing();
}

void SearchController::cancelCustomVolumeDrawing() {
    customVolumeTargets_.cancelDrawing();
}

void SearchController::synchronizeSelectedPoseTarget() {
    if (configuration_.evaluationTargetId() !=
        QString::fromLatin1(kPoseTargetEvaluationId)) {
        return;
    }
    const QVariantMap target = poseTargets_.selectedTarget();
    bool changed = false;
    constexpr const char *keys[] = {
            "x", "y", "z", "yawDegrees", "pitchDegrees", "rollDegrees"};
    for (const char *const key : keys) {
        const QString qKey = QString::fromLatin1(key);
        changed |= configuration_.setEvaluationTargetSetting(
                qKey, target.value(qKey).toString());
    }
    if (changed) {
        emit evaluationTargetSettingsChanged();
        refreshValidation();
    }
}

void SearchController::synchronizePoseTargetSetting(
        const QString &key,
        const QString &value) {
    const int index = poseTargets_.selectedIndex();
    if (key == QStringLiteral("x") ||
        key == QStringLiteral("y") ||
        key == QStringLiteral("z")) {
        poseTargets_.setPositionComponent(index, key, value);
    } else if (key == QStringLiteral("yawDegrees")) {
        poseTargets_.setRotationComponent(
                index, QStringLiteral("yaw"), value);
    } else if (key == QStringLiteral("pitchDegrees")) {
        poseTargets_.setRotationComponent(
                index, QStringLiteral("pitch"), value);
    } else if (key == QStringLiteral("rollDegrees")) {
        poseTargets_.setRotationComponent(
                index, QStringLiteral("roll"), value);
    }
}

void SearchController::focusSelectedPoseTarget() {
    const QVariantMap target = poseTargets_.editedTarget();
    emit poseTargetFocusRequested(
            target.value(QStringLiteral("position")).value<QVector3D>(),
            QVector3D(4.0F, 2.5F, 7.0F));
}

bool SearchController::browseForReplay() {
    const QFileInfo current(replayPath());
    const QString initialPath = current.isFile()
            ? current.absoluteFilePath()
            : QDir::homePath();
    const QString selected = OpenSystemFileDialog(
            QStringLiteral("Select replay or challenge"), initialPath);
    if (selected.isEmpty()) {
        return false;
    }
    setReplayPath(selected);
    return true;
}

QString SearchController::chooseReplayFile() {
    const QFileInfo current(replayPath());
    return OpenSystemFileDialog(QStringLiteral("Select replay or challenge"),
                                current.isFile() ? current.absoluteFilePath() : QDir::homePath());
}

QString SearchController::chooseComparisonReplay() {
    const QFileInfo current(replayPath());
    return OpenSystemFileDialog(QStringLiteral("Compare with a replay"),
                                current.isFile() ? current.absolutePath() : QDir::homePath());
}

void SearchController::extractReplayInputs() {
    if (!canExtractReplayInputs() || inputExtractionThread_ != nullptr) {
        return;
    }
    const QString packsDirectory = QFileInfo(this->packsDirectory())
            .absoluteFilePath();
    const QString replayPath = QFileInfo(this->replayPath()).absoluteFilePath();
    const QString tasId = tas_->id();
    const int baseRevision = tas_->baseRevision();
    const QString base = tas_->baseScript();
    setExtractingReplayInputs(true);
    setReplayInputStatusText(QStringLiteral("Extracting replay inputs..."));

    QThread *const thread = QThread::create(
            [this, packsDirectory, replayPath, tasId, baseRevision, base]() {
                BackgroundThreadPoint("extracting inputs");
                ReplayInputExtractionResult result =
                        ExtractReplayInputScript(packsDirectory, replayPath);
                QMetaObject::invokeMethod(
                        this,
                        [this,
                         packsDirectory,
                         replayPath,
                         tasId, baseRevision, base,
                         result = std::move(result)]() mutable {
                            if (tasId != tas_->id() || packsDirectory !=
                                        QFileInfo(this->packsDirectory())
                                                .absoluteFilePath() ||
                                replayPath !=
                                        QFileInfo(this->replayPath())
                                                .absoluteFilePath()) {
                                setReplayInputStatusText(QStringLiteral(
                                        "Replay selection changed; extracted "
                                        "inputs were discarded."));
                            } else if (baseRevision != tas_->baseRevision() ||
                                       base != tas_->baseScript()) {
                                setReplayInputStatusText(QStringLiteral(
                                        "Base inputs changed; extracted inputs "
                                        "were discarded."));
                            } else if (!result.error.isEmpty()) {
                                const QVariantMap failure = SearchDiagnostic(
                                        QStringLiteral("Extracting replay inputs"),
                                        result.error);
                                setReplayInputStatusText(
                                        QStringLiteral(
                                                "Input extraction failed: %1")
                                                .arg(failure.value(QStringLiteral("reason"))
                                                             .toString()));
                                replayInputFailure_ = failure;
                                diagnostics::Log("replay inputs failed: %s",
                                                 qUtf8Printable(result.error));
                                emit replayInputStateChanged();
                            } else if (result.script.trimmed().isEmpty()) {
                                setReplayInputStatusText(QStringLiteral(
                                        "This replay has no recorded input events. "
                                        "Base inputs were left unchanged."));
                            } else {
                                if (result.script != base) {
                                    constexpr std::size_t MaximumUndoEntries = 100u;
                                    if (baseInputScriptUndoHistory_.size() == MaximumUndoEntries) {
                                        baseInputScriptUndoHistory_.erase(baseInputScriptUndoHistory_.begin());
                                    }
                                    baseInputScriptUndoHistory_.push_back(base);
                                    tas_->setBase(result.script,
                                                  {QStringLiteral("replay"), tabId_, tabName_,
                                                   {{QStringLiteral("replay"), replayPath}}, {}});
                                }
                                setReplayInputStatusText(
                                        QStringLiteral(
                                                "Replay inputs extracted"));
                            }
                            setExtractingReplayInputs(false);
                        },
                        Qt::QueuedConnection);
            });
    inputExtractionThread_ = thread;
    connect(thread, &QThread::finished, this, [this, thread]() {
        if (inputExtractionThread_ == thread) {
            inputExtractionThread_ = nullptr;
        }
        thread->deleteLater();
    });
    thread->start();
}

QStringList SearchController::resolvedSearchDevices() const {
    const auto validation = validate();
    return validation.request ? validation.deviceIds : QStringList{};
}

void SearchController::startLocalSearch(const QStringList &reviewedDevices) {
    if (reviewedDevices.isEmpty()) return;
    for (const QString &id : reviewedDevices) {
        if (id != QLatin1String("cpu") && id != QLatin1String("cuda") && id != QLatin1String("hip")) return;
    }
    startSearchChecked(reviewedDevices);
}


QStringList SearchController::localVoiceGpuBackends() const {
    // Read existing discovery results. This does not load a driver or probe a device.
    QStringList choices;
    if (Preferences().cudaAvailable()) choices << QStringLiteral("cuda");
    if (Preferences().hipAvailable()) choices << QStringLiteral("hip");
    return choices;
}

bool SearchController::localVoiceSearchSetupEditable() const {
    return !shuttingDown_ && !running_ && !stopping() && !evaluatingBase() && !extractingReplayInputs_;
}

bool SearchController::applyLocalVoiceSearchSetup(const LocalVoiceSearchSetup &edit, QString &problem) {
    problem.clear();
    const auto fail = [&](QString why) { problem = std::move(why); return false; };
    if (!localVoiceSearchSetupEditable()) return fail(tr("Finish the current operation first."));
    const auto before = setup_->values();
    SetupStore shadow(before);
    SearchConfigurationModel configuration(shadow);
    const auto basic = QString::fromLatin1(kBasicBruteForceSearchId);
    using Kind = LocalVoiceSearchSetup::Kind;
    if ((edit.kind != Kind::ConfigureFinishDistance || edit.useBasic) && !FindSearchAlgorithm(kBasicBruteForceSearchId))
        return fail(tr("Basic bruteforce is not available in this build."));
    if (edit.kind != Kind::ConfigureFinishDistance || edit.useBasic)
        configuration.setSearchAlgorithmId(basic);

    switch (edit.kind) {
    case Kind::GpuWithBasic: {
        if (!localVoiceGpuBackends().contains(edit.gpu))
            return fail(tr("That GPU isn't available for search."));
        if (simulationBackendId() != edit.gpu) {
            // Match the native backend setter, including preserving the remote checkbox.
            // No search is started, locally or remotely.
            QStringList devices{edit.gpu};
            if (usedDeviceIds().contains(QStringLiteral("remote"))) devices << QStringLiteral("remote");
            shadow.setValue(QLatin1String(kSearchDevicesKey), devices.join(u','));
            shadow.setValue(QLatin1String(kCpuEngineKey), QString());
        }
        break;
    }
    case Kind::ConfigureFinishDistance: {
        bool ok = false;
        const auto horizon = simulationHorizonMs_.toLongLong(&ok);
        if (!ok || edit.lap < 1 || edit.atMs < kSearchTickDurationMs || edit.atMs > horizon ||
            edit.atMs > kMaximumSimulationHorizonMs || edit.atMs % kSearchTickDurationMs)
            return fail(tr("Pick a 10 ms race time within the search horizon."));
        if (!FindEvaluationTarget(kDistanceTargetEvaluationId)) return fail(tr("Distance is unavailable in this build."));
        configuration.setEvaluationTargetId(QString::fromLatin1(kDistanceTargetEvaluationId));
        const auto at = QString::number(edit.atMs);
        const QList<std::pair<QString, QString>> values{
            {QStringLiteral("eventType"), QStringLiteral("finish")},
            {QStringLiteral("minTimeMs"), at}, {QStringLiteral("maxTimeMs"), at},
            {QStringLiteral("maxTimeMode"), QStringLiteral("fixed")},
            {QStringLiteral("checkpointIndex"), QStringLiteral("1")},
            {QStringLiteral("lap"), QString::number(edit.lap)}, {QStringLiteral("eventIndex"), QStringLiteral("0")},
            {QStringLiteral("checkpointSlot"), QStringLiteral("-1")}};
        for (const auto &[key, value] : values) configuration.setEvaluationTargetSetting(key, value);
        const auto accepted = configuration.evaluationTargetSettings();
        for (const auto &[key, value] : values)
            if (accepted.value(key).toString() != value) return fail(tr("The finish-distance target did not accept these values."));
        break;
    }
    case Kind::BasicStart:
        break;
    }

    QStringList devices;
    if (edit.kind == Kind::BasicStart) {
        // Validate the proposed strategy before any write, not the old
        // strategy. The selected devices, horizon, base and target are unchanged.
        const auto prepared = validate(false, &configuration);
        if (!prepared.request) return fail(prepared.error);
        devices = prepared.deviceIds;
        if (devices.isEmpty() || devices.contains(QStringLiteral("remote")))
            return fail(tr("Choose local devices only before starting from this palette."));
    }
    const auto commit = [&](const QVariantMap &values, bool rollback = false) {
        if (setup_->values() == values) return;
        const bool updateTarget = edit.kind == Kind::ConfigureFinishDistance;
        const auto oldAlgorithm = searchAlgorithmId();
        const auto oldTarget = evaluationTargetId();
        setup_->replace(values);
        configuration_.reloadVoiceSelections(updateTarget, rollback);
        if (rollback) emit modifierPassesChanged();
        if (edit.kind == Kind::GpuWithBasic && simulationBackendId() != edit.gpu) {
            deviceIds_ = CanonicalDevices(values.value(QLatin1String(kSearchDevicesKey)).toString().split(u','));
            deviceIdsSet_ = true;
            cpuReference_ = false;
            emit searchDevicesChanged();
        }
        if (oldAlgorithm != searchAlgorithmId()) {
            emit searchAlgorithmIdChanged();
            emit searchAlgorithmSettingsChanged();
        }
        if (updateTarget) {
            if (oldTarget != evaluationTargetId()) emit evaluationTargetIdChanged();
            emit evaluationTargetSettingsChanged();
            ++windowChainRevision_;
            emit windowChainsChanged();
        }
        refreshValidation();
    };
    const auto serial = searchSerial_;
    commit(shadow.values());
    if (edit.kind != Kind::BasicStart) return true;
    startLocalSearch(devices); // revalidates the same full allocation at the launch point
    if (running_ && searchSerial_ != serial) return true;
    if (!running_ && searchSerial_ == serial) commit(before, true);
    return fail(tr("The search did not start. Check the Search panel."));
}

namespace {

bool IsLocalPassWindowValid(int startMs, qint64 endMs, const QString &horizonText, QString &problem) {
    if (startMs < 0 || endMs <= startMs || startMs % kSearchTickDurationMs || endMs % kSearchTickDurationMs) {
        problem = QObject::tr("The pass window needs a later end on the 10 ms clock.");
        return false;
    }
    bool ok = false;
    const auto horizon = horizonText.toLongLong(&ok);
    if (!ok || endMs > horizon || endMs > std::numeric_limits<int>::max()) {
        problem = QObject::tr("The pass window ends after the current search horizon.");
        return false;
    }
    return true;
}

}  // namespace

std::optional<QVariantList> SearchController::previewLocalPassWindows(int minTimeMs, qint64 checkpointMs,
        QString &problem, const std::optional<QList<int>> &onlyOrdinals) const {
    // The very same model operation is used for preview and commit, and
    // this store is never shared with the controller or any search worker.
    if (running_ || stopping() || evaluatingBase() || extractingReplayInputs_ || shuttingDown_) {
        problem = tr("Finish the current operation before changing pass windows.");
        return std::nullopt;
    }
    if (!IsLocalPassWindowValid(minTimeMs, checkpointMs, simulationHorizonMs_, problem)) return std::nullopt;
    SetupStore shadow(setup_->values());
    SearchConfigurationModel configuration(shadow);
    return configuration.setEnabledModifierWindows(minTimeMs, static_cast<int>(checkpointMs), problem, onlyOrdinals);
}

std::optional<QVariantList> SearchController::applyLocalPassWindows(const QVariantList &expected, int minTimeMs,
        qint64 endMs, QString &problem, const std::optional<QList<int>> &onlyOrdinals) {
    if (running_ || stopping() || evaluatingBase() || extractingReplayInputs_ || shuttingDown_ ||
        expected != modifierPasses()) {
        problem = tr("The pass list or search changed. Nothing applied.");
        return std::nullopt;
    }
    if (!IsLocalPassWindowValid(minTimeMs, endMs, simulationHorizonMs_, problem)) return std::nullopt;
    const auto changed = configuration_.setEnabledModifierWindows(minTimeMs, static_cast<int>(endMs), problem, onlyOrdinals);
    if (changed && !changed->isEmpty()) {
        emit modifierPassesChanged();
        refreshValidation();
    }
    return changed;
}

std::optional<LocalSpeedSearchSetup> SearchController::prepareLocalSpeedSearch(
        const LocalSearchPlan &plan, qint64 checkpointMs, QString &problem) const {
    problem.clear();
    auto fail = [&](QString why) -> std::optional<LocalSpeedSearchSetup> {
        problem = std::move(why);
        return std::nullopt;
    };
    if (running_ || stopping() || evaluatingBase() || extractingReplayInputs_ || shuttingDown_)
        return fail(tr("Finish the current operation before preparing a search."));
    if (plan.keepBasicStrategy && searchAlgorithmId()!=QLatin1String(kBasicBruteForceSearchId))
        return fail(tr("The current strategy is not Basic brute force. Nothing applied."));
    if (autoRestarts())
        return fail(tr("Disable autorestarts for a one-search ping rule."));
    if (!Preferences().cpuThreads())
        return fail(tr("Choose a valid local CPU worker count."));
    if (plan.modificationStartMs < 0 || checkpointMs <= plan.modificationStartMs ||
        plan.modificationStartMs % kSearchTickDurationMs || checkpointMs % kSearchTickDurationMs ||
        !std::isfinite(plan.improvementKph) || plan.improvementKph <= 0 ||
        !plan.attemptsLimit || (plan.minimumWorldY && !std::isfinite(*plan.minimumWorldY)))
        return fail(tr("Check the modification window and ping thresholds."));

    const auto current = validate(true);
    if (!current.request) return fail(current.error);
    const auto horizon = current.request->simulationHorizonMs;
    if (checkpointMs > horizon) return fail(tr("The checkpoint is after the search end."));

    LocalSpeedSearchSetup result;
    result.before = setup_->values();
    result.setupRevision = setup_->revision();
    result.baseRevision = tas_->baseRevision();
    result.searchSerial = searchSerial_;
    result.checkpointMs = checkpointMs;
    result.horizonMs = static_cast<int>(horizon);
    result.plan = plan;
    // The benchmark refers to the original base, not an already-constrained
    // mutation. Keep the existing rules. The new Y rule applies to candidates.
    // The native total-speed window/horizon and exact engine are identical.
    result.baseCondition = current.request->condition;

    SetupStore shadow(result.before);
    SearchConfigurationModel configuration(shadow);
    configuration.setConditionTriggers(conditionTriggers());
    if (!plan.keepBasicStrategy) configuration.setSearchAlgorithmId(QString::fromLatin1(kBasicBruteForceSearchId));
    configuration.setEvaluationTargetId(QString::fromLatin1(kVelocityEvaluationId));
    const auto start = QString::number(plan.modificationStartMs);
    for (const auto &[name, value] : std::initializer_list<std::pair<QString, QString>>{
            {QStringLiteral("minTimeMs"), start},
            {QStringLiteral("maxTimeMs"), QString::number(horizon)},
            {QStringLiteral("maxTimeMode"), QStringLiteral("fixed")},
            {QStringLiteral("mode"), QStringLiteral("total")},
            {QStringLiteral("alignmentEnabled"), QStringLiteral("false")}})
        configuration.setEvaluationTargetSetting(name, value);
    const auto windows = configuration.setEnabledModifierWindows(
            plan.modificationStartMs, static_cast<int>(checkpointMs), problem);
    if (!windows) return std::nullopt;
    result.passes = *windows;
    if (randomizeSeedsOnStart_)
        configuration.randomizeModifierSeeds(QRandomGenerator::system()->generate());

    QString condition = conditionScript_;
    if (plan.minimumWorldY) {
        const auto rule = QStringLiteral("car.position.y >= %1").arg(QString::number(*plan.minimumWorldY, 'g', 14));
        if (!condition.split(u'\n').contains(rule)) {
            if (!condition.isEmpty() && !condition.endsWith(u'\n')) condition += u'\n';
            condition += rule;
        }
    }
    // A previous Point target's symbolic point may not be retained by Speed.
    const auto compiled = CompileConditionScript(condition.toStdString(), {}, conditionTriggers());
    if (compiled.error) return fail(QString::fromStdString(*compiled.error));
    shadow.setValue(QLatin1String(kConditionScriptKey), condition);
    shadow.setValue(QLatin1String(kSearchDevicesKey), QStringLiteral("cpu"));
    shadow.setValue(QLatin1String(kCpuEngineKey), QString());
    const auto validated = configuration.validate(kSearchTickDurationMs, horizon);
    if (!validated.configuration) return fail(validated.error);
    result.after = shadow.values();
    return result;
}

bool SearchController::startLocalSpeedSearch(const LocalSpeedSearchSetup &prepared, QString &problem) {
    problem.clear();
    if (running_ || stopping() || evaluatingBase() || extractingReplayInputs_ || shuttingDown_ ||
        autoRestarts() || searchSerial_ != prepared.searchSerial || setup_->revision() != prepared.setupRevision ||
        setup_->values() != prepared.before || tas_->baseRevision() != prepared.baseRevision ||
        (prepared.plan.keepBasicStrategy && searchAlgorithmId()!=QLatin1String(kBasicBruteForceSearchId))) {
        problem = tr("The tab or search settings changed. Nothing applied.");
        return false;
    }
    // One replacement of the actual setup; normal controller signals update
    // the native controls and record one EditHistory gesture in the caller.
    setup_->replace(prepared.after);
    reloadSetup();
    if (canStart() && !cpuReference_ &&
        (!prepared.plan.keepBasicStrategy || searchAlgorithmId()==QLatin1String(kBasicBruteForceSearchId)) &&
        resolvedSearchDevices() == QStringList{QStringLiteral("cpu")}) {
        startSearchChecked({QStringLiteral("cpu")}, LocalSearchWatchSpec{
            prepared.plan.improvementKph, prepared.plan.attemptsLimit, prepared.baseCondition});
        if (running_ && searchSerial_ != prepared.searchSerial) return true;
    }
    problem = validationMessage();
    if (problem.isEmpty()) problem = tr("Could not start the validated local CPU search.");
    if (!running_ && setup_->values() == prepared.after) {
        setup_->replace(prepared.before);
        reloadSetup();
    }
    return false;
}

void SearchController::startSearch() { startSearchChecked({}); }

void SearchController::startSearchChecked(const QStringList &requiredDevices,
                                           std::optional<LocalSearchWatchSpec> watch) {
    if (shuttingDown_ || running_ || extractingReplayInputs_ || evaluatingBase()) {
        return;
    }

    ValidationResult validation = validate();
    if (!validation.request || (!requiredDevices.isEmpty() && validation.deviceIds != requiredDevices)) {
        refreshValidation();
        return;
    }
    const auto passesBefore = modifierPasses();
    if (!watch && randomizeSeedsOnStart_ &&
        configuration_.randomizeModifierSeeds(
                QRandomGenerator::system()->generate())) {
        emit modifierSeedsDrawn(passesBefore, modifierPasses());
        emit modifierPassesChanged();
        validation = validate();
        if (!validation.request || (!requiredDevices.isEmpty() && validation.deviceIds != requiredDevices)) {
            refreshValidation();
            return;
        }
    }

    emit searchSessionReset();
    selectedSessionDirectory_.clear();
    cycleRows_.clear();
    selectedInputsText_.clear();
    emit historyChanged();
    liveRow_.clear();
    emit liveRowChanged();
    setResultText({});
    failureDiagnostic_.clear();
    emit resultChanged();
    setBestInputsText({});
    iterationCount_ = 0u;
    setLiveMetrics({}, {}, {}, false);
    lastCompletion_.reset();
    setProgress(true, 0.0);
    searchSerial_ = NextSearchNumber();
    diagnostics::Log("search %llu: start", static_cast<unsigned long long>(searchSerial_));
    setStatusText(QStringLiteral("Starting search..."));
    setStopping(false);
    // (before running is announced: the other tabs and lending read them then)
    runningDeviceIds_ = validation.deviceIds;
    setRunning(true);

    stopRequested_ = std::make_shared<std::atomic_bool>(false);
    cancellationRequested_ = std::make_shared<std::atomic_bool>(false);
    iterationPhase_ = std::make_shared<std::atomic<SearchIterationPhase>>(
            SearchIterationPhase::Pending);
    AutoRestartPolicy restartPolicy;
    if (autoRestartTimeEnabled_) restartPolicy.duration = ParseRestartDuration(autoRestartDuration_);
    if (autoRestartAttemptsEnabled_) restartPolicy.attempts = autoRestartAttempts_.toULongLong();
    if (autoRestartStallEnabled_) restartPolicy.withoutImprovement = ParseRestartDuration(autoRestartStall_);
    restartPolicy.goal = restartGoal(nullptr);
    restartPolicy.fromFirstValid =
            autoRestartFromFirstValid_ && (restartPolicy.duration || restartPolicy.withoutImprovement);
    restartPolicy.randomizeSeeds = randomizeSeedsOnStart_;
    QThread *const thread = new QThread(this);
    thread->setObjectName(QStringLiteral("Search"));
    thread->setStackSize(static_cast<uint>(kSearchThreadStackBytes));
    SearchWorker *const worker = new SearchWorker(
            *validation.request,
            searchSerial_,
            stopRequested_,
            cancellationRequested_,
            iterationPhase_,
            restartPolicy,
            validation.devices);
    if (watch) {
        const auto serial = searchSerial_;
        worker->watchLocalSearch(std::move(*watch));
        connect(worker, &SearchWorker::localWatchBaseline, this, [this, serial](const QVariantMap &report) {
            if (searchSerial_ == serial && running_ && !stopping()) emit localSearchBaseline(report);
        });
        connect(worker, &SearchWorker::localWatchTriggered, this, [this, serial](const QVariantMap &report) {
            if (searchSerial_ != serial || !running_ || stopping()) return;
            Preferences().playImprovementSound();
            emit localSearchPing(report);
        });
    }
    // the TAS's map, identified from this replay already (as Identify does)
    const bool mapKnown = !tas_->mapKey().isEmpty() && tas_->scenarioPath() == replayPath();
    worker->setTags({tas_->id(), tas_->name(), tabId_, tabName_, 0u, mapKnown ? tas_->mapKey() : QString(),
                     mapKnown ? tas_->mapName() : QString(), SetupLibrary::SearchSetup(*this)});
    remoteDevices_.clear();
    for (const SearchDevice &device : validation.devices)
        if (!device.remote.empty()) remoteDevices_ << QString::fromStdString(device.remote);
    // (each device's speed, while it runs)
    deviceCounts_.assign(static_cast<std::size_t>(runningDeviceIds_.size()), {});
    deviceSpeeds_.clear();
    deviceClock_.start();
    emit deviceSpeedsChanged();
    worker->followBase(tas_->feed(), tas_->baseRevision(), tas_->baseScript());
    if (controlHooks_) worker->setControlHooks(controlHooks_(searchSerial_, *validation.request, validation.devices));
    worker->moveToThread(thread);
    workerThread_ = thread;
    setSearchBaseRevision(tas_->baseRevision());
    attemptsPerSecond_ = 0.0;

    connect(thread, &QThread::started, worker, &SearchWorker::run);
    noteSearchActivity();
    searchActivityWatch_.start();
    connect(worker, &SearchWorker::metricsChanged, this, &SearchController::noteSearchActivity);
    connect(worker, &SearchWorker::iterationCountChanged, this, &SearchController::noteSearchActivity);
    connect(worker, &SearchWorker::deviceIterationsChanged, this, &SearchController::noteDeviceIterations);
    connect(worker, &SearchWorker::iterationCountChanged, this, [this](qulonglong count) {
        if (runningDeviceIds_.size() == 1) noteDeviceIterations({count});
    });
    connect(worker, &SearchWorker::progressChanged, this, &SearchController::noteSearchActivity);
    connect(worker,
            &SearchWorker::stageChanged,
            this,
            [this](const QString &status, bool indeterminate) {
                noteSearchActivity();
                diagnostics::Log("search: %s", qUtf8Printable(status));
                // (a stage reached after Stop: it still says that it stops)
                if (stopping_ && indeterminate) return;
                setStatusText(status);
                setProgress(indeterminate, progressValue_);
            });
    connect(worker,
            &SearchWorker::progressChanged,
            this,
            [this](double value, const QString &status) {
                setStatusText(status);
                setProgress(false, value);
            });
    connect(worker,
            &SearchWorker::metricsChanged,
            this,
            [this](const QString &iterationCountText,
                   const QString &throughputText,
                   const QString &elapsedText) {
                setLiveMetrics(iterationCountText,
                               throughputText,
                               elapsedText,
                               true);
            });
    connect(worker, &SearchWorker::throughputChanged, this, [this](double rate) {
        attemptsPerSecond_ = rate;
    });
    connect(worker, &SearchWorker::baseRevisionChanged, this,
            &SearchController::setSearchBaseRevision);
    connect(worker, &SearchWorker::iterationCountChanged, this,
            [this, serial = searchSerial_](qulonglong count) {
                if (serial != searchSerial_ || iterationCount_ == count) return;
                iterationCount_ = count;
                if (localAttemptAlert_ && running_ && !stopping() && count >= localAttemptAlert_) {
                    // Reports arrive in batches. The first crossing wins,
                    // and callbacks must already observe the disarmed state.
                    const auto threshold = localAttemptAlert_;
                    localAttemptAlert_ = 0;
                    ++localAttemptAlertRevision_;
                    Preferences().playImprovementSound();
                    emit localSearchPing({{QStringLiteral("reason"), QStringLiteral("attempts")},
                                          {QStringLiteral("attempts"), QString::number(count)},
                                          {QStringLiteral("threshold"), QString::number(threshold)},
                                          {QStringLiteral("search_id"), QString::number(qulonglong(serial))}});
                }
                emit metricsChanged();
            });
    connect(worker,
            &SearchWorker::cudaBatchSizeChanged,
            this,
            [this](std::uint32_t batchSize) {
                diagnostics::Log("search: batch size %u", batchSize);
                // (the graphics card it calibrated: the first of its devices that is one)
                const auto gpu = std::find_if(runningDeviceIds_.begin(), runningDeviceIds_.end(), [](const QString &id) {
                    return id == QLatin1String("cuda") || id == QLatin1String("hip");
                });
                Preferences().noteCalibratedSampleCount(
                        gpu != runningDeviceIds_.end() && *gpu == QLatin1String("hip"), QString::number(batchSize));
            });
    connect(worker,
            &SearchWorker::bestChanged,
            this,
            [this](const QString &summary, const QString &inputsText) {
                setResultText(summary);
                setBestInputsText(inputsText);
            });
    improvementSoundRule_.Reset();
    connect(worker, &SearchWorker::liveRowChanged, this,
            [this](const QVariantMap &row) {
                liveRow_ = row;
                emit liveRowChanged();
                if (!row.isEmpty() &&
                    improvementSoundRule_.Observe(
                            Preferences().improvementSound(),
                            row.value(QStringLiteral("restart")).toULongLong(),
                            row.value(QStringLiteral("improvements")).toULongLong()))
                    Preferences().playImprovementSound();
            });
    connect(worker,
            &SearchWorker::improvementFound,
            this,
            [this](SearchImprovementPtr improvement) {
                emit searchImprovement(std::move(improvement));
            });
    connect(worker, &SearchWorker::sessionCreated, this,
            [this](const QString &mapKey, const QString &directory) {
                searchSessionDirectory_ = directory;
                emit historySessionCreated(mapKey, directory);
                sessionOptions_.append(SearchSessionStore::Session(directory));
                selectedSessionDirectory_ = directory;
                cycleRows_.clear();
                selectedInputsText_.clear();
                selectedCycleRestart_ = -1;
                historySelectionExplicit_ = false;
                historyHasOlder_ = historyHasNewer_ = false;
                emit historyChanged();
            });
    connect(worker, &SearchWorker::saveProblem, this, [this](const QString &message) {
        diagnostics::Log("search: %s", qUtf8Printable(message));
        emit resultSaveProblem(message);
    });
    connect(worker, &SearchWorker::cycleSaved, this,
            [this](const QString &mapKey, const QString &directory, std::uint64_t restart) {
                emit historyRowSaved(mapKey, directory, static_cast<qint64>(restart));
                if (directory != selectedSessionDirectory_) return;
                if (historyHasNewer_) {
                    emit historyChanged();
                    return;
                }
                const auto row = SearchSessionStore::Cycle(directory, restart);
                if (row.isEmpty()) return;
                cycleRows_.append(row);
                if (cycleRows_.size() > static_cast<qsizetype>(SearchSessionStore::kCyclePageSize)) {
                    cycleRows_.removeFirst();
                    historyHasOlder_ = true;
                }
                if (!historySelectionExplicit_) {
                    selectCycle(static_cast<int>(cycleRows_.size()) - 1);
                    historySelectionExplicit_ = false;
                } else emit historyChanged();
            });
    connect(worker,
            &SearchWorker::succeeded,
            this,
            [this](SearchCompletionPtr completion) {
                lastCompletion_ = completion;
                diagnostics::Log("search complete: %s", qUtf8Printable(completion->summary));
                setResultText(completion->summary);
                setBestInputsText(completion->inputsText);
                setProgress(false, 1.0);
                setStatusText(QStringLiteral("Search complete"));
                emit searchCompleted(std::move(completion));
            });
    connect(worker,
            &SearchWorker::stopped,
            this,
            [this](SearchCompletionPtr completion) {
                lastCompletion_ = completion;
                diagnostics::Log("search stopped: %s", qUtf8Printable(completion->summary));
                setResultText(completion->summary);
                setBestInputsText(completion->inputsText);
                setProgress(false, progressValue_);
                setStatusText(QStringLiteral("Search stopped"));
                emit searchCompleted(std::move(completion));
            });
    connect(worker, &SearchWorker::cancelled, this, [this]() {
        diagnostics::Log("search stopped with no result");
        setStatusText(QStringLiteral("Search stopped"));
        setProgress(false, progressValue_);
    });
    connect(worker,
            &SearchWorker::failed,
            this,
            [this](const QString &message) {
                failureDiagnostic_ = SearchDiagnostic(statusText_, message);
                const auto category = failureDiagnostic_.value(QStringLiteral("category")).toString();
                if (category == QLatin1String("gpu-restart") || category == QLatin1String("gpu-reset"))
                    Preferences().refreshComputeBackends();
                const QString diagnostic = FormatSearchDiagnostic(failureDiagnostic_);
                qWarning().noquote() << diagnostic;
                setResultText(diagnostic);
                setStatusText(QStringLiteral("Search failed"));
                setProgress(false, progressValue_);
            });
    connect(worker, &SearchWorker::finished, this, [this]() {
        if (liveRow_.isEmpty()) return;
        liveRow_.insert(QStringLiteral("running"), false);
        emit liveRowChanged();
    });
    connect(worker, &SearchWorker::finished, thread, &QThread::quit);
    connect(worker, &SearchWorker::finished, worker, &QObject::deleteLater);
    connect(thread, &QThread::finished, this, [this, thread]() {
        if (workerThread_ == thread) {
            workerThread_ = nullptr;
            stopRequested_.reset();
            cancellationRequested_.reset();
            iterationPhase_.reset();
            setStopping(false);
            setRunning(false);
            setSearchBaseRevision(-1);
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);

    emit searchStarted(searchSerial_);
    thread->start();
}

// Stop shuts the search down at once: the running batch is dropped, the best
// found so far stays the result.
void SearchController::stopSearch() {
    if (!running_ || stopping_ || !stopRequested_ || !cancellationRequested_) {
        return;
    }
    diagnostics::Log("search: stop requested");
    setStopping(true);
    if (iterationPhase_ != nullptr) TryCancelBeforeSearchIteration(iterationPhase_);
    stopRequested_->store(true, std::memory_order_relaxed);
    cancellationRequested_->store(true, std::memory_order_relaxed);
    emit stoppingChanged();
    setStatusText(QStringLiteral("Stopping..."));
}

SearchController::ValidationResult SearchController::validate(bool baselineOnly,
                                                               const SearchConfigurationModel *strategyPreview) const {
    const auto fixable = [](const QString &error, const QVariantMap &fix) {
        ValidationResult result{{}, error};
        result.fix = fix;
        return result;
    };
    const auto &selected = strategyPreview ? *strategyPreview : configuration_;
    if (const QString notice = selected.releaseHoldNotice(conditionScript_); !notice.isEmpty())
        return {{}, notice};
    if (!baselineOnly && autoRestartTimeEnabled_ && !ParseRestartDuration(autoRestartDuration_)) {
        return {{}, QStringLiteral(
                "Autorestart duration must be HH:MM:SS and greater than zero.")};
    }
    if (!baselineOnly && autoRestartStallEnabled_ && !ParseRestartDuration(autoRestartStall_)) {
        return {{}, QStringLiteral(
                "Autorestart: the time without improvement must be HH:MM:SS and greater than zero.")};
    }
    if (!baselineOnly && autoRestartGoalEnabled_) {
        QString goalError;
        if (!restartGoal(&goalError) && !goalError.isEmpty())
            return {{}, QStringLiteral("Autorestart: %1").arg(goalError)};
    }
    if (!baselineOnly && autoRestartAttemptsEnabled_) {
        bool valid = false;
        const qulonglong attempts =
                autoRestartAttempts_.toULongLong(&valid);
        if (!valid || attempts == 0 || attempts > 9007199254740991ULL ||
            !QRegularExpression(QStringLiteral("^[0-9]+$"))
                     .match(autoRestartAttempts_).hasMatch()) {
            return {{}, QStringLiteral(
                    "Autorestart attempts must be a positive whole number "
                    "no greater than 9,007,199,254,740,991.")};
        }
    }
    const QString packsDirectory = this->packsDirectory();
    const QString replayPath = this->replayPath();
    const QFileInfo packsInfo(packsDirectory);
    if (packsDirectory.isEmpty()) {
        return {{}, QStringLiteral("Select a Packs directory.")};
    }
    if (!packsInfo.exists() || !packsInfo.isDir() ||
        !packsInfo.isReadable()) {
        return {{}, QStringLiteral(
                            "The Packs path must be a readable directory.")};
    }

    const QFileInfo replayInfo(replayPath);
    if (replayPath.isEmpty()) {
        return {{}, QStringLiteral("Select a replay or challenge file.")};
    }
    if (!replayInfo.exists() || !replayInfo.isFile() ||
        !replayInfo.isReadable()) {
        return {{}, QStringLiteral(
                            "The scenario path must be a readable file.")};
    }

    bool horizonParsed = false;
    const QString trimmedHorizon = simulationHorizonMs_.trimmed();
    const qulonglong horizonValue =
            trimmedHorizon.toULongLong(&horizonParsed);
    if (!horizonParsed || trimmedHorizon != simulationHorizonMs_ ||
        horizonValue < kSearchTickDurationMs ||
        horizonValue > kMaximumSimulationHorizonMs ||
        horizonValue % kSearchTickDurationMs != 0u) {
        return {
                {},
                QStringLiteral(
                        "The search end must be a whole number of "
                        "milliseconds between 10 and %1, aligned to 10 ms.")
                        .arg(kMaximumSimulationHorizonMs)};
    }
    const std::uint32_t simulationHorizonMs =
            static_cast<std::uint32_t>(horizonValue);
    configuration_.setConditionTriggers(conditionTriggers());
    const SearchConfigurationValidation configurationValidation =
            configuration_.validate(kSearchTickDurationMs, simulationHorizonMs, baselineOnly, strategyPreview);
    if (!configurationValidation.configuration) {
        const qint64 horizonMs = configurationValidation.fixingHorizonMs;
        return fixable(configurationValidation.error,
                       horizonMs > 0 ? QVariantMap{{QStringLiteral("horizonMs"), horizonMs}} : QVariantMap{});
    }
    const SearchComponentConfiguration &configuration =
            *configurationValidation.configuration;
    // What it runs on: the ticked devices that can search here (the graphics cards first: the first one
    // runs the request, the others join it), and the other computers' (in a TAS together session: on its
    // map only).
    std::vector<SearchDevice> devices;
    QStringList deviceIds;
    bool otherComputers = false;
    if (!baselineOnly) {
        const QStringList used = usedDeviceIds();
        for (const QString &id : {QStringLiteral("cuda"), QStringLiteral("hip")}) {
            if (!used.contains(id) || !deviceAvailable(id)) continue;
            SearchDevice device;
            if (const QString error = deviceSettings(id == QLatin1String("cuda") ? PhysicsBackend::Cuda
                                                                                : PhysicsBackend::Hip,
                                                     &device);
                !error.isEmpty()) {
                return {{}, error};
            }
            devices.push_back(device);
            deviceIds << id;
        }
        if (used.contains(QStringLiteral("cpu"))) {
            SearchDevice device;
            device.backend = PhysicsBackend::Reference;
            if (!cpuReference_) {
                const std::optional<std::uint32_t> threads = Preferences().cpuThreads();
                if (!threads) {
                    return {{}, tr("CPU worker threads must be a whole number between 1 and %1.")
                                        .arg(kMaximumCpuWorkerCount)};
                }
                device.backend = *threads > 1u ? PhysicsBackend::MultiThreadedCpu : PhysicsBackend::OptimizedCpu;
                device.parallelSampleCount = *threads;
            }
            devices.push_back(device);
            deviceIds << QStringLiteral("cpu");
        }
        if (used.contains(QStringLiteral("remote")) && remoteSearch_ != nullptr) {
            for (const SearchDevice &device : remoteSearch_->devices(tas_ != nullptr ? tas_->mapKey() : QString())) {
                devices.push_back(device);
                deviceIds << QStringLiteral("remote");
                otherComputers = true;
            }
        }
        if (devices.empty()) {
            // (the other computers' tick, without their row, is not one shown)
            const bool shown = std::any_of(used.begin(), used.end(), [this](const QString &id) {
                return id != QLatin1String("remote") || !remoteMachineNames().isEmpty();
            });
            return {{}, shown ? tr("None of the ticked devices can search here: tick another one under Devices.")
                              : tr("Tick a device to search on, under Devices.")};
        }
        // several devices search through the GPU path, as a graphics card does
        const bool pool = devices.size() > 1u || otherComputers;
        const bool gpu = std::any_of(devices.begin(), devices.end(),
                                     [](const SearchDevice &device) { return IsGpuBackend(device.backend); });
        const SearchAlgorithmRegistration *const searchRegistration =
                FindSearchAlgorithm(configuration.searchAlgorithm.id);
        if ((pool || gpu) && searchRegistration != nullptr && !searchRegistration->supportsGpuBackends) {
            return fixable(tr("%1 searches on the CPU alone: untick the graphics cards and the other computers.")
                                   .arg(QString::fromStdString(searchRegistration->displayName)),
                           {{QStringLiteral("onlyCpu"), true}});
        }
        // A custom target on the GPU path: 2048 operations at most, all lines together.
        if ((pool || gpu) && configuration.evaluationTarget.id == kScriptedTargetEvaluationId) {
            const ScriptedTargetSize size =
                    MeasureScriptedTarget(configuration.evaluationTarget.settings, kSearchTickDurationMs);
            if (size.operations > kSharedScriptedTargetOperations) {
                const QString much = tr("%1 operations, %2 at most (a shape's distance takes about 100 per corner)")
                                             .arg(size.operations).arg(kSharedScriptedTargetOperations);
                return fixable(tr("This custom target is too long for a graphics card or several devices: %1. Search on "
                                  "this computer's CPU alone, or use fewer lines or a box.").arg(much),
                               {{QStringLiteral("onlyCpu"), true}});
            }
        }
    }
    // A box never placed sits at the map's origin, outside the map.
    if (configuration.evaluationTarget.id == kVolumeEntryEvaluationId && BoxUnplaced(configuration.evaluationTarget.settings)) {
        return {{}, QStringLiteral("Place the box first: in the Target panel, Move to > Car puts it where "
                                   "the car is; then move and size it.")};
    }
    ConditionVariables conditionVariables;
    if (configuration.evaluationTarget.id == kPointTargetEvaluationId) {
        const OptionSettings &settings =
                configuration.evaluationTarget.settings;
        const auto coordinate = [&](const char *key) -> std::optional<double> {
            const auto value = settings.find(key);
            return value != settings.end() ? ParseFiniteDouble(value->second) : std::nullopt;
        };
        const std::optional<double> x = coordinate("x"), y = coordinate("y"), z = coordinate("z");
        if (!x || !y || !z) {
            return {{}, QStringLiteral(
                                "Point target cannot be exposed to the condition script.")};
        }
        conditionVariables.emplace("bf_target_point", ConditionVariable{*x, *y, *z, true});
    }
    ConditionCompileResult condition = CompileConditionScript(
            conditionScript_.toStdString(), conditionVariables, conditionTriggers());
    if (condition.error) {
        return {{}, QString::fromStdString(ConditionErrorInPanel(conditionScript_.toStdString(), *condition.error))};
    }
    if (configuration.evaluationTarget.id == kTimeEvaluationId && !condition.program) {
        return {{}, QStringLiteral(
                "The Time target needs at least one condition. Add one under "
                "Rules in the Conditions panel.")};
    }
    if (!baseInputScriptError_.isEmpty()) {
        return {{}, baseInputScriptError_};
    }

    // one device: the request runs on it alone
    std::uint32_t parallelSampleCount = 1u;
    bool calibrateCudaParallelSampleCount = false;
    PhysicsBackend backend = kAuxiliarySimulationBackend;
    if (!devices.empty()) {
        parallelSampleCount = devices.front().parallelSampleCount;
        calibrateCudaParallelSampleCount = devices.front().calibrate;
        backend = devices.front().backend;
        if (devices.size() == 1u && !otherComputers) devices.clear();
    }
    SearchRequest request{
            packsInfo.absoluteFilePath().toUtf8().toStdString(),
            replayInfo.absoluteFilePath().toUtf8().toStdString()};
    request.backend = backend;
    request.parallelSampleCount = parallelSampleCount;
    request.calibrateCudaParallelSampleCount =
            calibrateCudaParallelSampleCount;
    request.searchAlgorithm = configuration.searchAlgorithm;
    request.modifiers = configuration.modifiers;
    request.evaluationTarget = configuration.evaluationTarget;
    request.baseInputCommands = parsedBaseInputCommands_;
    request.simulationHorizonMs = simulationHorizonMs;
    request.condition = std::move(condition.program);
    if (const auto *reason = HeldSearchFeature(request)) return {{}, QString::fromLatin1(reason)};
    if (const auto *error = LastImprovementSearchRestriction(request, otherComputers || !devices.empty()))
        return {{}, QString::fromUtf8(error)};
    if (const auto *error = StuntPointsSearchRestriction(request, otherComputers || !devices.empty()))
        return {{}, QString::fromUtf8(error)};
    if (const auto *error = CarTriggerDistanceSearchRestriction(request, otherComputers || !devices.empty()))
        return {{}, QString::fromUtf8(error)};
    // a map rebuilt from a run code: the run's seed, for this computer's
    // searches and the room's and group's machines alike
    request.validationSeed = validationSeed();
    return {std::move(request), {}, std::move(devices), deviceIds, std::move(conditionVariables)};
}

QString SearchController::deviceSettings(PhysicsBackend backend, SearchDevice *device) const {
    const bool cuda = backend == PhysicsBackend::Cuda;
    const AppPreferences &preferences = Preferences();
    if (!(cuda ? preferences.cudaAvailable() : preferences.hipAvailable()))
        return cuda ? preferences.cudaStatusText() : preferences.hipStatusText();
    device->backend = backend;
    device->calibrate = cuda ? preferences.cudaCalibrationEnabled() : preferences.hipCalibrationEnabled();
    device->parallelSampleCount = 1u;
    if (!device->calibrate) {
        const QString text = cuda ? preferences.cudaParallelSampleCount() : preferences.hipParallelSampleCount();
        bool parsed = false;
        const QString trimmed = text.trimmed();
        const uint value = trimmed.toUInt(&parsed);
        if (!parsed || trimmed != text || value == 0u) {
            return tr("%1: \"Attempts at once\" must be a whole number above 0.")
                    .arg(cuda ? preferences.cudaCardName() : preferences.hipCardName());
        }
        device->parallelSampleCount = value;
    }
    return {};
}

double SearchController::evaluationStartMs() const {
    bool parsed = false;
    const qulonglong horizon = simulationHorizonMs_.trimmed().toULongLong(&parsed);
    if (!parsed || horizon < kSearchTickDurationMs || horizon > kMaximumSimulationHorizonMs) {
        return -1.0;
    }
    const SearchConfigurationValidation validation = configuration_.validate(
            kSearchTickDurationMs, static_cast<std::uint32_t>(horizon));
    if (!validation.configuration) return -1.0;
    const std::optional<std::int64_t> start = EvaluationStartMs(
            validation.configuration->modifiers, static_cast<std::uint32_t>(horizon));
    return start ? static_cast<double>(*start) : -1.0;
}

void SearchController::refreshSessions() {
    // The map's sessions are read when asked (listSessions): read here, at
    // every start and in every tab, a long History kept the window from
    // opening for a minute.
    historyHasOlder_ = historyHasNewer_ = false;
    historySelectionExplicit_ = false;
    selectedCycleRestart_ = -1;
    sessionsListed_ = false;
    sessionOptions_.clear();
    cycleRows_.clear();
    selectedSessionDirectory_.clear();
    selectedInputsText_.clear();
    emit searchSessionReset();
    // a file of a TAS not saved yet: its map, found once
    if (QFileInfo(packsDirectory()).isDir() && QFileInfo(replayPath()).isFile() && tas_->mapKey().isEmpty())
        identifyMap();
    emit historyChanged();
}

void SearchController::listSessions() {
    if (sessionsListed_ || running_) return;
    sessionsListed_ = true;
    const QString mapKey = tas_->mapKey();
    if (mapKey.isEmpty()) return;
    try {
        sessionOptions_ = SearchSessionStore::SessionsForMap(mapKey);
    } catch (const std::exception &) {
        sessionOptions_.clear();
    }
    if (sessionOptions_.isEmpty()) {
        emit historyChanged();
        return;
    }
    selectSession(static_cast<int>(sessionOptions_.size()) - 1);
}

void SearchController::identifyMap() {
    // off this thread: it loads the whole map (seconds on a large one)
    const QString packs = packsDirectory();
    const QString replay = replayPath();
    if (identifyingMap_ == packs + QLatin1Char('\n') + replay) return;
    identifyingMap_ = packs + QLatin1Char('\n') + replay;
    QPointer<SearchController> self(this);
    QThread *const thread = NewBackgroundThread("identifying a map", [self, packs, replay] {
        std::optional<SearchSessionLocation> map;
        try {
            map = SearchSessionStore::Identify(SearchRequest{packs.toUtf8().toStdString(),
                                                             replay.toUtf8().toStdString()});
        } catch (const std::exception &failure) {
            diagnostics::Log("history: the map of %s: %s", qUtf8Printable(replay), failure.what());
        }
        QMetaObject::invokeMethod(qApp, [self, packs, replay, map] {
            if (self == nullptr) return;
            self->identifyingMap_.clear();
            // still that file, its map still unknown
            if (!map || self->packsDirectory() != packs || self->replayPath() != replay ||
                !self->tas_->mapKey().isEmpty()) {
                return;
            }
            self->applyingMapKey_ = true;
            self->tas_->setMap(self->tas_->scenarioPath(), map->mapKey, map->mapName);
            self->applyingMapKey_ = false;
        }, Qt::QueuedConnection);
    });
    thread->start();
}

void SearchController::selectSession(int index) {
    if (running_ || index < 0 || index >= sessionOptions_.size()) return;
    const QString directory = sessionOptions_[index].toMap()
                                        .value(QStringLiteral("directory"))
                                        .toString();
    if (directory != selectedSessionDirectory_) emit searchSessionReset();
    selectedSessionDirectory_ = directory;
    auto page = SearchSessionStore::ReadCyclePage(selectedSessionDirectory_);
    cycleRows_ = std::move(page.rows);
    historyHasOlder_ = page.hasOlder;
    historyHasNewer_ = page.hasNewer;
    historySelectionExplicit_ = false;
    selectedCycleRestart_ = -1;
    selectedInputsText_.clear();
    emit historyChanged();
    if (!cycleRows_.isEmpty()) selectCycle(
            static_cast<int>(cycleRows_.size()) - 1);
    historySelectionExplicit_ = false;
}

void SearchController::selectCycle(int index) {
    if (index < 0 || index >= cycleRows_.size()) return;
    historySelectionExplicit_ = true;
    selectedCycleRestart_ = cycleRows_[index].toMap().value(QStringLiteral("restart")).toLongLong();
    const QString fileName = cycleRows_[index].toMap()
                                     .value(QStringLiteral("inputFile"))
                                     .toString();
    selectedInputsText_ = SearchSessionStore::Inputs(
            selectedSessionDirectory_, fileName);
    emit historyChanged();
}

bool SearchController::selectHistoryRow(const QString &sessionDirectory, qint64 restart) {
    if (sessionDirectory.isEmpty() || restart < 0) return false;
    const QVariantMap row = SearchSessionStore::Cycle(sessionDirectory, static_cast<std::uint64_t>(restart));
    if (row.isEmpty()) return false;
    const QString inputs = SearchSessionStore::Inputs(sessionDirectory,
                                                      row.value(QStringLiteral("inputFile")).toString());
    if (inputs.isEmpty()) return false;
    if (sessionDirectory != selectedSessionDirectory_) {
        // the session's page, when the row is in it (MCP lists it)
        const bool listed = std::any_of(sessionOptions_.cbegin(), sessionOptions_.cend(), [&](const QVariant &option) {
            return option.toMap().value(QStringLiteral("directory")).toString() == sessionDirectory;
        });
        if (!listed) sessionOptions_.append(SearchSessionStore::Session(sessionDirectory));
        selectedSessionDirectory_ = sessionDirectory;
        auto page = SearchSessionStore::ReadCyclePage(sessionDirectory);
        cycleRows_ = std::move(page.rows);
        historyHasOlder_ = page.hasOlder;
        historyHasNewer_ = page.hasNewer;
    }
    historySelectionExplicit_ = true;
    selectedCycleRestart_ = restart;
    selectedInputsText_ = inputs;
    emit historyChanged();
    return true;
}

void SearchController::changeCyclePage(bool older) {
    if (cycleRows_.isEmpty() || (older ? !historyHasOlder_ : !historyHasNewer_)) return;
    const auto anchor = (older ? cycleRows_.front() : cycleRows_.back()).toMap()
                                .value(QStringLiteral("restart")).toULongLong();
    auto page = SearchSessionStore::ReadCyclePage(selectedSessionDirectory_, anchor, older);
    if (page.rows.isEmpty()) return;
    cycleRows_ = std::move(page.rows);
    historyHasOlder_ = page.hasOlder;
    historyHasNewer_ = page.hasNewer;
    historySelectionExplicit_ = true;
    emit historyChanged();
}

void SearchController::refreshValidation() {
    dropBaseEvaluation();
    checkValidation();
}

void SearchController::dropBaseEvaluation() {
    ++baselineEvaluationGeneration_;
    cancelBaseEvaluation();
    if (!evaluatingBase() && !baseEvaluationResult_.isEmpty()) {
        baseEvaluationResult_.clear();
        baseEvaluationText_ = QStringLiteral("Settings changed; evaluate base inputs again.");
        emit baseEvaluationChanged();
    }
}

void SearchController::checkValidation() {
    emit baseEvaluationChanged();
    const ValidationResult validation = validate();
    const QString newMessage = validation.error;
    const bool newValid = newMessage.isEmpty();
    const bool oldCanStart = canStart();
    const bool messageChanged = validationMessage_ != newMessage;
    valid_ = newValid;
    validationMessage_ = newMessage;
    validationFix_ = validation.fix;
    if (messageChanged) {
        emit validationChanged();
    }
    if (oldCanStart != canStart()) {
        emit canStartChanged();
    }
}

bool SearchController::changeLocalAttemptAlert(quint64 serial, quint64 revision, quint64 at) {
    if (!running_ || stopping() || serial != searchSerial_ || revision != localAttemptAlertRevision_ ||
        runningDeviceIds_.contains(QStringLiteral("remote"))) return false;
    if (at ? (localAttemptAlert_ || autoRestarts() || at > 999999999 || at <= iterationCount_)
           : !localAttemptAlert_) return false;
    localAttemptAlert_ = at;
    ++localAttemptAlertRevision_;
    return true;
}

void SearchController::setRunning(bool value) {
    if (running_ == value) {
        return;
    }
    const bool oldCanStart = canStart();
    running_ = value;
    if (!value && localAttemptAlert_) {
        localAttemptAlert_ = 0;
        ++localAttemptAlertRevision_;
    }
    if (!value && !deviceSpeeds_.isEmpty()) {
        deviceSpeeds_.clear();
        emit deviceSpeedsChanged();
    }
    cuboidTargets_.setEditingEnabled(!value);
    customVolumeTargets_.setEditingEnabled(!value);
    poseTargets_.setEditingEnabled(!value);
    emit runningChanged();
    emit baseEvaluationChanged();
    emit replayInputStateChanged();
    if (oldCanStart != canStart()) {
        emit canStartChanged();
    }
}

void SearchController::setExtractingReplayInputs(bool value) {
    if (extractingReplayInputs_ == value) {
        return;
    }
    const bool oldCanStart = canStart();
    extractingReplayInputs_ = value;
    emit baseEvaluationChanged();
    emit replayInputStateChanged();
    if (oldCanStart != canStart()) {
        emit canStartChanged();
    }
}

void SearchController::setReplayInputStatusText(const QString &value) {
    if (replayInputStatusText_ == value && replayInputFailure_.isEmpty()) {
        return;
    }
    replayInputStatusText_ = value;
    diagnostics::Log("replay inputs: %s", qUtf8Printable(value));
    replayInputFailure_.clear();
    emit replayInputStateChanged();
}

void SearchController::setStopping(bool value) {
    if (stopping_ == value) {
        return;
    }
    stopping_ = value;
    emit stoppingChanged();
}

void SearchController::setStatusText(const QString &value) {
    if (statusText_ == value) {
        return;
    }
    statusText_ = value;
    emit statusChanged();
}

void SearchController::setLiveMetrics(
        const QString &iterationCountText,
        const QString &throughputText,
        const QString &elapsedText,
        bool visible) {
    if (iterationCountText_ == iterationCountText &&
        throughputText_ == throughputText && elapsedText_ == elapsedText &&
        liveMetricsVisible_ == visible) {
        return;
    }
    iterationCountText_ = iterationCountText;
    throughputText_ = throughputText;
    elapsedText_ = elapsedText;
    liveMetricsVisible_ = visible;
    emit metricsChanged();
}

void SearchController::setResultText(const QString &value) {
    if (resultText_ == value) {
        return;
    }
    resultText_ = value;
    emit resultChanged();
}

void SearchController::setBestInputsText(const QString &value) {
    if (bestInputsText_ == value) {
        return;
    }
    bestInputsText_ = value;
    emit resultChanged();
}

void SearchController::setProgress(bool indeterminate, double value) {
    value = std::clamp(value, 0.0, 1.0);
    if (progressIndeterminate_ == indeterminate &&
        progressValue_ == value) {
        return;
    }
    progressIndeterminate_ = indeterminate;
    progressValue_ = value;
    emit progressChanged();
}

void SearchController::persist(const char *key, const QVariant &value) {
    setup_->setValue(QLatin1String(key), value);
}

void SearchController::requestShutdown() {
    if (shuttingDown_) return;
    shuttingDown_ = true;
    cancelBaseEvaluation();
    if (stopRequested_) stopRequested_->store(true, std::memory_order_relaxed);
    if (cancellationRequested_) cancellationRequested_->store(true, std::memory_order_relaxed);
    for (auto thread : {workerThread_, inputExtractionThread_, baselineEvaluationThread_})
        if (thread != nullptr) thread->requestInterruption();
    emit canStartChanged();
    emit baseEvaluationChanged();
    emit replayInputStateChanged();
}

bool SearchController::shutdownReady() const {
    return shutdownPending().isEmpty();
}

QStringList SearchController::shutdownPending() const {
    QStringList pending;
    if (workerThread_ != nullptr && workerThread_->isRunning()) pending << QStringLiteral("the search");
    if (inputExtractionThread_ != nullptr && inputExtractionThread_->isRunning())
        pending << QStringLiteral("extracting inputs");
    if (baselineEvaluationThread_ != nullptr && baselineEvaluationThread_->isRunning())
        pending << QStringLiteral("evaluating the base");
    return pending;
}

void SearchController::waitForWorker() {
    cancelBaseEvaluation();
    if (baselineEvaluationThread_ != nullptr) {
        disconnect(baselineEvaluationThread_, nullptr, this, nullptr);
        baselineEvaluationThread_->wait();
        delete baselineEvaluationThread_;
        baselineEvaluationThread_ = nullptr;
    }
    if (inputExtractionThread_ != nullptr) {
        disconnect(inputExtractionThread_, nullptr, this, nullptr);
        inputExtractionThread_->wait();
        delete inputExtractionThread_;
        inputExtractionThread_ = nullptr;
    }
    if (stopRequested_) {
        stopRequested_->store(true, std::memory_order_relaxed);
    }
    if (cancellationRequested_) {
        cancellationRequested_->store(true, std::memory_order_relaxed);
    }
    if (workerThread_ != nullptr) {
        workerThread_->quit();
        workerThread_->wait();
        workerThread_ = nullptr;
    }
}

}  // namespace forevertas::app
