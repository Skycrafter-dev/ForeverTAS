#include "app/search_controller.h"
#include "app/remote/remote_search.h"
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
#include "app/system_file_dialog.h"
#include "conditions/condition_catalog.h"
#include "mutations/input_event_formatter.h"
#include "mutations/replay_input_script.h"
#include "searches/algorithm_registry.h"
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
constexpr char kSimulationBackendKey[] = "physics/backend";
constexpr char kApproximatePhysicsKey[] = "physics/approximate";
constexpr char kApproximateToleranceKey[] = "physics/approximateTolerance";
constexpr char kCudaCardEnabledKey[] = "physics/cudaCard";
constexpr char kHipCardEnabledKey[] = "physics/hipCard";
constexpr char kSimulationHorizonKey[] = "search/simulationHorizonMs";
constexpr char kPreviewExtentKey[] = "viewer/previewExtentMs";
constexpr char kConditionScriptKey[] = "search/conditionScript";
// the backend id of "GPU" (an NVIDIA and an AMD card, a box per card)
constexpr char kGpusBackendId[] = "gpus";
constexpr char kRandomizeSeedsOnStartKey[] =
        "search/randomizeSeedsOnStart";
constexpr char kAutoRestartGoalEnabledKey[] = "search/autoRestartGoalEnabled";
constexpr char kAutoRestartGoalColumnKey[] = "search/autoRestartGoalColumn";
constexpr char kAutoRestartGoalKey[] = "search/autoRestartGoal";
constexpr char kAutoRestartFromFirstValidKey[] = "search/autoRestartFromFirstValid";
constexpr char kAutoRestartModeKey[] = "search/autoRestartMode";
constexpr char kAutoRestartDurationKey[] = "search/autoRestartDuration";
constexpr char kAutoRestartAttemptsKey[] = "search/autoRestartAttempts";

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
    connect(&poseTargets_,
            &PoseTargetModel::selectedTargetChanged,
            this,
            &SearchController::synchronizeSelectedPoseTarget);
    AppPreferences &preferences = Preferences();
    connect(&preferences, &AppPreferences::searchPreferencesChanged, this,
            &SearchController::refreshValidation);
    connect(&preferences, &AppPreferences::packsDirectoryChanged, this, [this] {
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
    conditionScript_ = setup.value(QLatin1String(kConditionScriptKey)).toString();
    approximatePhysics_ = setup.value(QLatin1String(kApproximatePhysicsKey), false).toBool();
    approximateTolerance_ = std::clamp(setup.value(QLatin1String(kApproximateToleranceKey), 1).toInt(), 0, 50);
    randomizeSeedsOnStart_ = setup.value(QLatin1String(kRandomizeSeedsOnStartKey), true).toBool();
    autoRestartMode_ = setup.value(QLatin1String(kAutoRestartModeKey), QStringLiteral("off")).toString();
    autoRestartDuration_ =
            setup.value(QLatin1String(kAutoRestartDurationKey), QStringLiteral("00:05:00")).toString();
    autoRestartAttempts_ =
            setup.value(QLatin1String(kAutoRestartAttemptsKey), QStringLiteral("1000")).toString();
    autoRestartGoalEnabled_ = setup.value(QLatin1String(kAutoRestartGoalEnabledKey), false).toBool();
    autoRestartGoalColumn_ = setup.value(QLatin1String(kAutoRestartGoalColumnKey), 0).toInt();
    autoRestartGoal_ = setup.value(QLatin1String(kAutoRestartGoalKey)).toString();
    autoRestartFromFirstValid_ = setup.value(QLatin1String(kAutoRestartFromFirstValidKey), false).toBool();
    cudaCardEnabled_ = setup.value(QLatin1String(kCudaCardEnabledKey), true).toBool();
    hipCardEnabled_ = setup.value(QLatin1String(kHipCardEnabledKey), true).toBool();
    const QString storedBackend = setup.value(QLatin1String(kSimulationBackendKey),
                                              BackendId(PhysicsBackend::Reference)).toString();
    const std::optional<PhysicsBackend> parsedBackend =
            ParsePhysicsBackend(storedBackend.toStdString());
    // a GPU backend whose module is not installed (yet): Reference until it is
    gpusMode_ = false;
    simulationBackend_ = parsedBackend && ComputeModules::Instance().Has(*parsedBackend)
            ? *parsedBackend : PhysicsBackend::Reference;
    // both cards: "GPU", whichever of the two was chosen
    if (Preferences().multipleGpus() && (storedBackend == QLatin1String(kGpusBackendId) ||
                                         (parsedBackend && IsGpuBackend(*parsedBackend)))) {
        setGpusChosen(true);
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
    emit simulationBackendIdChanged();
    emit gpuCardsChanged();
    emit approximatePhysicsChanged();
    emit approximateToleranceChanged();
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

bool SearchController::setTas(Tas *tas) {
    if (tas == nullptr || tas == tas_) return tas == tas_;
    if (running_ || extractingReplayInputs_ || evaluatingBase()) return false;
    disconnect(tas_, nullptr, this, nullptr);
    tas_ = tas;
    if (ownTas_ && ownTas_.get() != tas) ownTas_.reset();
    connectTas();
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
    waitForWorker();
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
            replayInfo.fileName().endsWith(
                    QStringLiteral(".Replay.Gbx"),
                    Qt::CaseInsensitive);
}

QString SearchController::replayInputStatusText() const {
    return replayInputStatusText_;
}

void SearchController::refreshComputeBackends() {
    // back to the GPU backend chosen before its module was installed
    const QString storedId = setup_->value(QLatin1String(kSimulationBackendKey),
                                           BackendId(PhysicsBackend::Reference)).toString();
    const std::optional<PhysicsBackend> stored = ParsePhysicsBackend(storedId.toStdString());
    if (Preferences().multipleGpus() && !gpusChosen() &&
        (storedId == QLatin1String(kGpusBackendId) || (stored && IsGpuBackend(*stored)))) {
        setGpusChosen(true);
        emit simulationBackendIdChanged();
    } else if (!Preferences().multipleGpus() && gpusMode_) {
        setGpusChosen(false);
        emit simulationBackendIdChanged();
    } else if (stored && IsGpuBackend(*stored) && simulationBackend_ != *stored &&
               !gpusChosen() && ComputeModules::Instance().Has(*stored)) {
        simulationBackend_ = *stored;
        emit simulationBackendIdChanged();
    }
    emit computeBackendsChanged();
    emit gpuCardsChanged();
    refreshValidation();
}

void SearchController::setRemoteSearch(remote::RemoteSearch *remoteSearch) {
    if (remoteSearch_ == remoteSearch) return;
    if (remoteSearch_ != nullptr) disconnect(remoteSearch_, nullptr, this, nullptr);
    remoteSearch_ = remoteSearch;
    if (remoteSearch_ != nullptr)
        connect(remoteSearch_, &remote::RemoteSearch::devicesChanged, this, &SearchController::refreshValidation);
    refreshValidation();
}

bool SearchController::gpusChosen() const {
    return gpusMode_ && Preferences().multipleGpus();
}

void SearchController::setGpusChosen(bool chosen) {
    gpusMode_ = chosen && Preferences().multipleGpus();
    if (gpusMode_) {
        // the first ticked card's backend runs the request (the other joins it)
        simulationBackend_ = cudaCardEnabled_ || !hipCardEnabled_ ? PhysicsBackend::Cuda
                                                                  : PhysicsBackend::Hip;
    } else if (IsGpuBackend(simulationBackend_) &&
               !ComputeModules::Instance().Has(simulationBackend_)) {
        simulationBackend_ = ComputeModules::Instance().Has(PhysicsBackend::Cuda) ? PhysicsBackend::Cuda
                : ComputeModules::Instance().Has(PhysicsBackend::Hip)              ? PhysicsBackend::Hip
                                                                                   : PhysicsBackend::Reference;
    }
}

bool SearchController::cudaCardEnabled() const {
    return cudaCardEnabled_;
}

bool SearchController::hipCardEnabled() const {
    return hipCardEnabled_;
}

void SearchController::setCudaCardEnabled(bool value) {
    if (cudaCardEnabled_ == value) return;
    cudaCardEnabled_ = value;
    persist(kCudaCardEnabledKey, value);
    diagnostics::Log("settings: CUDA card %s", value ? "on" : "off");
    if (gpusChosen()) setGpusChosen(true);
    emit gpuCardsChanged();
    refreshValidation();
}

void SearchController::setHipCardEnabled(bool value) {
    if (hipCardEnabled_ == value) return;
    hipCardEnabled_ = value;
    persist(kHipCardEnabledKey, value);
    diagnostics::Log("settings: HIP card %s", value ? "on" : "off");
    if (gpusChosen()) setGpusChosen(true);
    emit gpuCardsChanged();
    refreshValidation();
}

QVariantList SearchController::simulationBackendOptions() const {
    QVariantList options{
            QVariantMap{
                    {QStringLiteral("id"),
                     BackendId(PhysicsBackend::Reference)},
                    {QStringLiteral("label"), QStringLiteral("Reference")},
                    {QStringLiteral("description"),
                     QStringLiteral("Broadest compatibility")}},
            QVariantMap{
                    {QStringLiteral("id"),
                     BackendId(PhysicsBackend::OptimizedCpu)},
                    {QStringLiteral("label"),
                     QStringLiteral("CPU Optimized")},
                    {QStringLiteral("description"),
                     QStringLiteral(
                             "Faster runtime optimized for Stadium, may "
                             "break compatibility in other environments")}},
            QVariantMap{
                    {QStringLiteral("id"),
                     BackendId(PhysicsBackend::MultiThreadedCpu)},
                    {QStringLiteral("label"),
                     QStringLiteral("CPU Multi-threaded")},
                    {QStringLiteral("description"),
                     QStringLiteral(
                             "Runs independent optimized CPU simulations "
                             "across multiple worker threads")}},
    };
    if (Preferences().multipleGpus()) {
        options.push_back(QVariantMap{
                {QStringLiteral("id"), QString::fromLatin1(kGpusBackendId)},
                {QStringLiteral("label"), QStringLiteral("GPU")},
                {QStringLiteral("description"),
                 QStringLiteral("The graphics cards ticked below, together")}});
        return options;
    }
    if (ComputeModules::Instance().Has(PhysicsBackend::Cuda)) options.push_back(QVariantMap{
            {QStringLiteral("id"),
             BackendId(PhysicsBackend::Cuda)},
            {QStringLiteral("label"), QStringLiteral("CUDA")},
            {QStringLiteral("description"),
             QStringLiteral("NVIDIA CUDA; compute capability 5.0+")}});
    if (ComputeModules::Instance().Has(PhysicsBackend::Hip)) options.push_back(QVariantMap{
            {QStringLiteral("id"), BackendId(PhysicsBackend::Hip)},
            {QStringLiteral("label"), QStringLiteral("HIP")},
            {QStringLiteral("description"),
             QStringLiteral("HIP Compute on compatible GPUs")}});
    return options;
}

QString SearchController::simulationBackendId() const {
    return gpusChosen() ? QString::fromLatin1(kGpusBackendId) : BackendId(simulationBackend_);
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

bool SearchController::approximatePhysics() const {
    return approximatePhysics_;
}

bool SearchController::approximatePhysicsOnGpu() const {
    if (gpusChosen()) {
        return (cudaCardEnabled_ || hipCardEnabled_) &&
                (!cudaCardEnabled_ || Preferences().cudaApproximate()) &&
                (!hipCardEnabled_ || Preferences().hipApproximate());
    }
    return (simulationBackend_ == PhysicsBackend::Cuda && Preferences().cudaApproximate()) ||
            (simulationBackend_ == PhysicsBackend::Hip && Preferences().hipApproximate());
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
    QThread *const thread = QThread::create([this, request = *validation.request, cancelled, generation] {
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
                text = QStringLiteral("Base evaluation\nThe base inputs do not reach the target, or its conditions are never met.");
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
    const auto append = [&](const auto &entry, const QString &insertion, bool needsPointTarget, bool telemetryOnly) {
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
            {QStringLiteral("telemetryOnly"), telemetryOnly}});
    };
    for (const auto &entry : ConditionSymbols()) append(entry, QString::fromStdString(entry.name), false, entry.telemetryOnly);
    for (const auto &entry : ConditionFunctions()) append(entry, QString::fromStdString(entry.example), entry.needsPointTarget, false);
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

QString SearchController::autoRestartMode() const {
    return autoRestartMode_;
}

QString SearchController::autoRestartDuration() const {
    return autoRestartDuration_;
}

QString SearchController::autoRestartAttempts() const {
    return autoRestartAttempts_;
}

void SearchController::setAutoRestartGoalEnabled(bool value) {
    if (autoRestartGoalEnabled_ == value) return;
    autoRestartGoalEnabled_ = value;
    persist(kAutoRestartGoalEnabledKey, value);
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

void SearchController::setAutoRestartMode(const QString &value) {
    if (autoRestartMode_ == value) return;
    autoRestartMode_ = value;
    persist(kAutoRestartModeKey, value);
    emit autoRestartChanged();
    refreshValidation();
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

void SearchController::setSimulationBackendId(const QString &value) {
    if (value == QLatin1String(kGpusBackendId)) {
        if (!Preferences().multipleGpus() || gpusChosen()) return;
        setGpusChosen(true);
        diagnostics::Log("settings: physics backend %s", qUtf8Printable(value));
        persist(kSimulationBackendKey, value);
        emit simulationBackendIdChanged();
        emit gpuCardsChanged();
        refreshValidation();
        return;
    }
    const std::optional<PhysicsBackend> parsed =
            ParsePhysicsBackend(value.toStdString());
    if (!parsed || (!gpusChosen() && simulationBackend_ == *parsed) ||
        !ComputeModules::Instance().Has(*parsed)) {
        return;
    }
    gpusMode_ = false;
    simulationBackend_ = *parsed;
    diagnostics::Log("settings: physics backend %s", qUtf8Printable(value));
    persist(kSimulationBackendKey, BackendId(simulationBackend_));
    emit simulationBackendIdChanged();
    emit gpuCardsChanged();
    refreshValidation();
}

void SearchController::setSimulationHorizonMs(const QString &value) {
    if (simulationHorizonMs_ == value) {
        return;
    }
    simulationHorizonMs_ = value;
    persist(kSimulationHorizonKey, value);
    emit simulationHorizonMsChanged();
    refreshValidation();
    propagateWindowChain(QStringLiteral("searchEnd"));
}

void SearchController::setPreviewExtentMs(const QString &value) {
    if (previewExtentMs_ == value) return;
    previewExtentMs_ = value;
    persist(kPreviewExtentKey, value);
    emit previewExtentMsChanged();
    propagateWindowChain(QStringLiteral("previewExtent"));
}

void SearchController::setConditionScript(const QString &value) {
    if (conditionScript_ == value) {
        return;
    }
    conditionScript_ = value;
    persist(kConditionScriptKey, value);
    emit conditionScriptChanged();
    refreshValidation();
}

void SearchController::setApproximatePhysics(bool value) {
    if (approximatePhysics_ == value) {
        return;
    }
    approximatePhysics_ = value;
    diagnostics::Log("settings: %s physics", value ? "approximate" : "exact");
    persist(kApproximatePhysicsKey, value);
    emit approximatePhysicsChanged();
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

void SearchController::setApproximateTolerance(int percent) {
    percent = std::clamp(percent, 0, 50);
    if (approximateTolerance_ == percent) return;
    approximateTolerance_ = percent;
    persist(kApproximateToleranceKey, percent);
    emit approximateToleranceChanged();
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
        return ChainWindow{false, {}, previewExtentMs_, QStringLiteral("fixed")};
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
            "centerX", "centerY", "centerZ", "sizeX", "sizeY", "sizeZ"};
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
    }
}

void SearchController::focusSelectedCuboid() {
    const QVariantMap target = cuboidTargets_.selectedTarget();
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
    const QVariantMap target = customVolumeTargets_.selectedTarget();
    emit customVolumeFocusRequested(
            target.value(QStringLiteral("focusCenter")).value<QVector3D>(),
            target.value(QStringLiteral("focusSize")).value<QVector3D>());
}

void SearchController::beginCustomVolumeDrawing() {
    if (configuration_.evaluationTargetId() ==
        QString::fromLatin1(kCustomVolumeEntryEvaluationId)) {
        customVolumeTargets_.beginDrawing();
    }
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
    const QVariantMap target = poseTargets_.selectedTarget();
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
    setExtractingReplayInputs(true);
    setReplayInputStatusText(QStringLiteral("Extracting replay inputs..."));

    QThread *const thread = QThread::create(
            [this, packsDirectory, replayPath]() {
                ReplayInputExtractionResult result =
                        ExtractReplayInputScript(packsDirectory, replayPath);
                QMetaObject::invokeMethod(
                        this,
                        [this,
                         packsDirectory,
                         replayPath,
                         result = std::move(result)]() mutable {
                            if (packsDirectory !=
                                        QFileInfo(this->packsDirectory())
                                                .absoluteFilePath() ||
                                replayPath !=
                                        QFileInfo(this->replayPath())
                                                .absoluteFilePath()) {
                                setReplayInputStatusText(QStringLiteral(
                                        "Replay selection changed; extracted "
                                        "inputs were discarded."));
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
                            } else {
                                baseInputScriptUndoHistory_.push_back(tas_->baseScript());
                                tas_->setBase(result.script,
                                              {QStringLiteral("replay"), tabId_, tabName_,
                                               {{QStringLiteral("replay"), replayPath}}, {}});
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

void SearchController::startSearch() {
    if (shuttingDown_ || running_ || extractingReplayInputs_ || evaluatingBase()) {
        return;
    }

    ValidationResult validation = validate();
    if (!validation.request) {
        refreshValidation();
        return;
    }
    if (randomizeSeedsOnStart_ &&
        configuration_.randomizeModifierSeeds(
                QRandomGenerator::system()->generate())) {
        emit modifierPassesChanged();
        validation = validate();
        if (!validation.request) {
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
    setRunning(true);

    stopRequested_ = std::make_shared<std::atomic_bool>(false);
    cancellationRequested_ = std::make_shared<std::atomic_bool>(false);
    iterationPhase_ = std::make_shared<std::atomic<SearchIterationPhase>>(
            SearchIterationPhase::Pending);
    AutoRestartPolicy restartPolicy;
    if (autoRestartMode_ == QLatin1String("duration")) {
        restartPolicy.mode = AutoRestartPolicy::Mode::Duration;
        restartPolicy.duration = *ParseRestartDuration(autoRestartDuration_);
    } else if (autoRestartMode_ == QLatin1String("attempts")) {
        restartPolicy.mode = AutoRestartPolicy::Mode::Attempts;
        restartPolicy.attempts = autoRestartAttempts_.toULongLong();
    }
    if (restartPolicy.mode != AutoRestartPolicy::Mode::Off) restartPolicy.goal = restartGoal(nullptr);
    restartPolicy.durationFromFirstValid =
            restartPolicy.mode == AutoRestartPolicy::Mode::Duration && autoRestartFromFirstValid_;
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
    // the TAS's map, identified from this replay already (as Identify does)
    const bool mapKnown = !tas_->mapKey().isEmpty() && tas_->scenarioPath() == replayPath();
    worker->setTags({tas_->id(), tas_->name(), tabId_, tabName_, 0u, mapKnown ? tas_->mapKey() : QString(),
                     mapKnown ? tas_->mapName() : QString()});
    remoteDevices_.clear();
    for (const SearchDevice &device : validation.devices)
        if (!device.remote.empty()) remoteDevices_ << QString::fromStdString(device.remote);
    worker->followBase(tas_->feed(), tas_->baseRevision());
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
    connect(worker, &SearchWorker::progressChanged, this, &SearchController::noteSearchActivity);
    connect(worker,
            &SearchWorker::stageChanged,
            this,
            [this](const QString &status, bool indeterminate) {
                noteSearchActivity();
                diagnostics::Log("search: %s", qUtf8Printable(status));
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
            [this](qulonglong count) {
                if (iterationCount_ == count) return;
                iterationCount_ = count;
                emit metricsChanged();
            });
    connect(worker,
            &SearchWorker::cudaBatchSizeChanged,
            this,
            [this](std::uint32_t batchSize) {
                diagnostics::Log("search: batch size %u", batchSize);
                if (PhysicsBackendId(simulationBackend_) == "hip") {
                    Preferences().setHipParallelSampleCount(QString::number(batchSize));
                } else {
                    Preferences().setCudaParallelSampleCount(QString::number(batchSize));
                }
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

SearchController::ValidationResult SearchController::validate(bool baselineOnly) const {
    if (!baselineOnly && autoRestartMode_ != QLatin1String("off") &&
        autoRestartMode_ != QLatin1String("duration") &&
        autoRestartMode_ != QLatin1String("attempts")) {
        return {{}, QStringLiteral("Choose an autorestart mode.")};
    }
    if (!baselineOnly && autoRestartMode_ == QLatin1String("duration") &&
        !ParseRestartDuration(autoRestartDuration_)) {
        return {{}, QStringLiteral(
                "Autorestart duration must be HH:MM:SS and greater than zero.")};
    }
    if (!baselineOnly && autoRestartMode_ != QLatin1String("off")) {
        QString goalError;
        if (!restartGoal(&goalError) && !goalError.isEmpty())
            return {{}, QStringLiteral("Autorestart: %1").arg(goalError)};
    }
    if (!baselineOnly && autoRestartMode_ == QLatin1String("attempts")) {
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
                        "Simulation horizon must be a whole number of "
                        "milliseconds between 10 and %1, aligned to 10 ms.")
                        .arg(kMaximumSimulationHorizonMs)};
    }
    const std::uint32_t simulationHorizonMs =
            static_cast<std::uint32_t>(horizonValue);
    const SearchConfigurationValidation configurationValidation =
            configuration_.validate(
                    kSearchTickDurationMs,
                    simulationHorizonMs, baselineOnly);
    if (!configurationValidation.configuration) {
        return {{}, configurationValidation.error};
    }
    const SearchComponentConfiguration &configuration =
            *configurationValidation.configuration;
    if (!baselineOnly && IsGpuBackend(simulationBackend_)) {
        const SearchAlgorithmRegistration *const searchRegistration =
                FindSearchAlgorithm(configuration.searchAlgorithm.id);
        if (searchRegistration != nullptr &&
            !searchRegistration->supportsGpuBackends) {
            return {{},
                    QStringLiteral(
                            "%1 currently requires a CPU physics backend.")
                            .arg(QString::fromStdString(
                                    searchRegistration->displayName))};
        }
    }
    // A box never placed sits at the map's origin, outside the map.
    if (configuration.evaluationTarget.id == kVolumeEntryEvaluationId && BoxUnplaced(configuration.evaluationTarget.settings)) {
        return {{}, QStringLiteral("Place the box first: in the Target panel, Move to > Car puts it where "
                                   "the car is; then move and size it.")};
    }
    // The Gates target has no GPU or twin version.
    if (!baselineOnly && configuration.evaluationTarget.id == kGateEntryEvaluationId &&
        (IsGpuBackend(simulationBackend_) || approximatePhysics_ ||
         (remoteSearch_ != nullptr && !remoteSearch_->devices(tas_ != nullptr ? tas_->mapKey() : QString()).empty()))) {
        return {{}, QStringLiteral("The Gates target runs on the CPU backends with exact physics: "
                                   "choose CPU Optimized, CPU Multi-threaded or Reference, and turn "
                                   "Approximate physics off.")};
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
            conditionScript_.toStdString(), conditionVariables);
    if (condition.error) {
        return {{}, QString::fromStdString(*condition.error)};
    }
    if (configuration.evaluationTarget.id == kTimeEvaluationId && !condition.program) {
        return {{}, QStringLiteral(
                "The Time target needs at least one condition. Add one under "
                "Conditions in the Search panel.")};
    }
    if (!baseInputScriptError_.isEmpty()) {
        return {{}, baseInputScriptError_};
    }

    std::uint32_t parallelSampleCount = 1u;
    bool calibrateCudaParallelSampleCount = false;
    if (!baselineOnly && simulationBackend_ == PhysicsBackend::MultiThreadedCpu) {
        const std::optional<std::uint32_t> value = Preferences().cpuThreads();
        if (!value) {
            return {
                    {},
                    QStringLiteral(
                            "CPU worker threads must be a whole number "
                            "between 1 and %1.")
                            .arg(kMaximumCpuWorkerCount)};
        }
        parallelSampleCount = *value;
    }
    std::vector<SearchDevice> devices;
    if (!baselineOnly && IsGpuBackend(simulationBackend_)) {
        if (gpusChosen() && !cudaCardEnabled_ && !hipCardEnabled_) {
            return {{}, QStringLiteral("Tick at least one graphics card.")};
        }
        for (const PhysicsBackend backend : {PhysicsBackend::Cuda, PhysicsBackend::Hip}) {
            const bool used = gpusChosen() ? (backend == PhysicsBackend::Cuda ? cudaCardEnabled_ : hipCardEnabled_)
                                           : backend == simulationBackend_;
            if (!used) continue;
            SearchDevice device;
            if (const QString error = deviceSettings(backend, &device); !error.isEmpty()) {
                return {{}, error};
            }
            devices.push_back(device);
        }
    }
    // Machines that joined the room (docs/REMOTE.md): devices too, beside this computer's GPUs, or alone
    // when this computer searches on a CPU backend. (Those lent in a TAS together session: on its map only.)
    const std::vector<SearchDevice> remoteDevices =
            !baselineOnly && remoteSearch_ != nullptr ? remoteSearch_->devices(tas_ != nullptr ? tas_->mapKey() : QString())
                                                      : std::vector<SearchDevice>{};
    // on a CPU backend this computer's CPU searches beside them, one device on all its threads (approximate
    // physics on the CPU needs two: one rebuilds)
    const bool localCpu = !remoteDevices.empty() && !IsGpuBackend(simulationBackend_) &&
            (!approximatePhysics_ || (Preferences().approximatePhysicsCpuAvailable() && parallelSampleCount >= 2u));
    if (localCpu) devices.push_back(SearchDevice{simulationBackend_, parallelSampleCount, false, {}});
    devices.insert(devices.end(), remoteDevices.begin(), remoteDevices.end());
    if (!devices.empty()) {
        // the first device runs the request, the others join it
        parallelSampleCount = devices.front().parallelSampleCount;
        calibrateCudaParallelSampleCount = devices.front().calibrate;
        if (devices.size() < 2u && remoteDevices.empty()) devices.clear();
    }

    // Approximate physics: the twin on the GPU, or on every multi-threaded CPU
    // worker but the one that rebuilds.
    const bool approximateOnCpu = Preferences().approximatePhysicsCpuAvailable() &&
            simulationBackend_ == PhysicsBackend::MultiThreadedCpu &&
            parallelSampleCount >= 2u;
    const bool approximate = !baselineOnly && approximatePhysics_ &&
            (approximatePhysicsOnGpu() || approximateOnCpu || !remoteDevices.empty());
    SearchRequest request{
            packsInfo.absoluteFilePath().toUtf8().toStdString(),
            replayInfo.absoluteFilePath().toUtf8().toStdString()};
    request.backend = baselineOnly ? kAuxiliarySimulationBackend
            : !remoteDevices.empty() && !IsGpuBackend(simulationBackend_) && !localCpu ? remoteDevices.front().backend
                                                                          : simulationBackend_;
    request.approximatePhysics = approximate;
    request.approximateTolerancePercent = static_cast<std::uint32_t>(approximateTolerance_);
    request.parallelSampleCount = parallelSampleCount;
    request.calibrateCudaParallelSampleCount =
            calibrateCudaParallelSampleCount;
    request.searchAlgorithm = configuration.searchAlgorithm;
    request.modifiers = configuration.modifiers;
    request.evaluationTarget = configuration.evaluationTarget;
    request.baseInputCommands = parsedBaseInputCommands_;
    request.simulationHorizonMs = simulationHorizonMs;
    request.condition = std::move(condition.program);
    // a map rebuilt from a run code: the run's seed, for this computer's
    // searches and the room's and group's machines alike
    request.validationSeed = validationSeed();
    return {std::move(request), {}, std::move(devices)};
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
            return cuda ? QStringLiteral("CUDA parallel samples must be a positive whole number.")
                        : QStringLiteral("HIP parallel samples must be a positive whole number.");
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
    historyHasOlder_ = historyHasNewer_ = false;
    historySelectionExplicit_ = false;
    selectedCycleRestart_ = -1;
    emit searchSessionReset();
    if (!QFileInfo(packsDirectory()).isDir() ||
        !QFileInfo(replayPath()).isFile()) {
        sessionOptions_.clear();
        cycleRows_.clear();
        selectedSessionDirectory_.clear();
        selectedInputsText_.clear();
        emit historyChanged();
        return;
    }
    try {
        QString mapKey = tas_->mapKey();
        if (mapKey.isEmpty()) {
            // a file of a TAS not saved yet: its map, found once (no
            // sessions to show until then)
            identifyMap();
            sessionOptions_.clear();
            cycleRows_.clear();
            selectedSessionDirectory_.clear();
            selectedInputsText_.clear();
            emit historyChanged();
            return;
        }
        sessionOptions_ = SearchSessionStore::SessionsForMap(mapKey);
        if (sessionOptions_.isEmpty()) {
            selectedSessionDirectory_.clear();
            cycleRows_.clear();
            selectedInputsText_.clear();
            emit historyChanged();
            return;
        }
        selectSession(static_cast<int>(sessionOptions_.size()) - 1);
    } catch (const std::exception &) {
        sessionOptions_.clear();
        cycleRows_.clear();
        selectedSessionDirectory_.clear();
        selectedInputsText_.clear();
        emit historyChanged();
    }
}

void SearchController::identifyMap() {
    // off this thread: it loads the whole map (seconds on a large one)
    const QString packs = packsDirectory();
    const QString replay = replayPath();
    if (identifyingMap_ == packs + QLatin1Char('\n') + replay) return;
    identifyingMap_ = packs + QLatin1Char('\n') + replay;
    QPointer<SearchController> self(this);
    QThread *const thread = QThread::create([self, packs, replay] {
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
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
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
    ++baselineEvaluationGeneration_;
    cancelBaseEvaluation();
    if (!evaluatingBase() && !baseEvaluationResult_.isEmpty()) {
        baseEvaluationResult_.clear();
        baseEvaluationText_ = QStringLiteral("Settings changed; evaluate base inputs again.");
    }
    emit baseEvaluationChanged();
    const QString newMessage = validate().error;
    const bool newValid = newMessage.isEmpty();
    const bool oldCanStart = canStart();
    const bool messageChanged = validationMessage_ != newMessage;
    valid_ = newValid;
    validationMessage_ = newMessage;
    if (messageChanged) {
        emit validationChanged();
    }
    if (oldCanStart != canStart()) {
        emit canStartChanged();
    }
}

void SearchController::setRunning(bool value) {
    if (running_ == value) {
        return;
    }
    const bool oldCanStart = canStart();
    running_ = value;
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
