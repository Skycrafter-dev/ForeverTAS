#ifndef FOREVERTAS_APP_SEARCH_CONTROLLER_H
#define FOREVERTAS_APP_SEARCH_CONTROLLER_H

#include "app/local_feature_setup.h"
#include "conditions/anti_trigger_rules.h"
#include "searches/release_search_features.h"

#include "app/autorestart_options.h"
#include "app/improvement_sound.h"
#include "app/local_search_plan.h"
#include "app/local_search_watch_spec.h"
#include "app/search_configuration_model.h"
#include "app/search_completion.h"
#include "app/cuboid_target_model.h"
#include "app/custom_volume_target_model.h"
#include "app/pose_target_model.h"
#include "app/setup_store.h"
#include "app/tas.h"
#include "share/share_code.h"

#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QVector3D>

#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <optional>

class QThread;
class QTimer;

namespace forevertas::app {

namespace remote {
class RemoteSearch;
}

// A detached, already validated next setup. All mutations remain local until
// the originating UI has presented the relevant controls.
struct LocalSpeedSearchSetup {
    QVariantMap before, after;
    QVariantList passes;
    quint64 setupRevision = 0;
    int baseRevision = -1;
    qint64 checkpointMs = 0;
    int horizonMs = 0;
    quint64 searchSerial = 0;
    LocalSearchPlan plan;
    std::optional<ConditionProgram> baseCondition;
};

// These are closed, versioned voice setup operations. Only BasicStart can
// launch; neither kind of setup-only edit can run a search.
struct LocalVoiceSearchSetup {
    enum class Kind { GpuWithBasic, BasicStart, ConfigureFinishDistance };
    Kind kind;
    QString gpu;
    qint64 atMs = 0;
    int lap = 0;
    bool useBasic = false;
};

// One tab's search (docs/TABS.md): its setup (SetupStore), the TAS whose
// base it searches from (Tas, shared with the other tabs on that TAS), the
// search that runs and its results and history. What holds for every tab is
// in AppPreferences.
class SearchController final : public QObject {
    Q_OBJECT

    // The TAS this tab shows: its base inputs and its map.
    Q_PROPERTY(forevertas::app::Tas *tas READ tas NOTIFY tasChanged)
    Q_PROPERTY(forevertas::app::SetupStore *setup READ setup CONSTANT)
    // The TAS's map file (replay or challenge).
    Q_PROPERTY(QString replayPath READ replayPath WRITE setReplayPath NOTIFY
                       replayPathChanged)
    Q_PROPERTY(QString baseInputScript READ baseInputScript WRITE
                       setBaseInputScript NOTIFY baseInputScriptChanged)
    Q_PROPERTY(QString baseInputScriptError READ baseInputScriptError NOTIFY
                       baseInputScriptChanged)
    Q_PROPERTY(bool canUndoBaseInputScript READ canUndoBaseInputScript NOTIFY
                       baseInputScriptChanged)
    Q_PROPERTY(bool extractingReplayInputs READ extractingReplayInputs NOTIFY
                       replayInputStateChanged)
    Q_PROPERTY(bool canExtractReplayInputs READ canExtractReplayInputs NOTIFY
                       replayInputStateChanged)
    Q_PROPERTY(QString replayInputStatusText READ replayInputStatusText NOTIFY
                       replayInputStateChanged)
    // Plain explanation of the last extraction failure; empty otherwise.
    Q_PROPERTY(QVariantMap replayInputFailure READ replayInputFailure NOTIFY
                       replayInputStateChanged)
    // What the tab searches on, one row a device (this computer's CPU, each
    // graphics card ForeverTAS has a GPU module for, the other computers in
    // its room and groups), in the Search panel's order:
    // [{id: "cpu" | "cuda" | "hip" | "remote", name, summary, used,
    //   available, reason (why not available)}]
    Q_PROPERTY(QVariantList searchDevices READ searchDevices NOTIFY searchDevicesChanged)
    // Their ids alone: a list that changes only when a row comes or goes.
    Q_PROPERTY(QStringList searchDeviceRows READ searchDeviceRows NOTIFY searchDevicesChanged)
    // The ticked ones' ids, comma-separated (the tab's setting; undo).
    Q_PROPERTY(QString searchDeviceIds READ searchDeviceIds WRITE setSearchDeviceIds NOTIFY
                       searchDevicesChanged)
    // The CPU's physics for this tab: Optimized (false, the usual) or
    // Reference (the original engine, slower, the same results).
    Q_PROPERTY(bool cpuReference READ cpuReference WRITE setCpuReference NOTIFY searchDevicesChanged)
    // While a search runs: each device's attempts a second (id -> "1.2M/s").
    Q_PROPERTY(QVariantMap deviceSpeeds READ deviceSpeeds NOTIFY deviceSpeedsChanged)
    // The ticks as a single backend of before: reference, optimized-cpu,
    // multi-threaded-cpu, cuda, hip or gpus (both cards); "devices" for any
    // other mix. Setting one ticks its devices (MCP, tests).
    Q_PROPERTY(QString simulationBackendId READ simulationBackendId WRITE
                       setSimulationBackendId NOTIFY searchDevicesChanged)
    Q_PROPERTY(QString simulationHorizonMs READ simulationHorizonMs WRITE
                       setSimulationHorizonMs NOTIFY simulationHorizonMsChanged)
    // How far the base run is drawn: after its last input
    // (previewExtentAfterInputs, the default: its last input's time plus
    // previewExtentAfterMs), or to the time previewExtentMs. previewEndMs is
    // that time, whichever way it is set (-1 when not a valid time).
    Q_PROPERTY(QString previewExtentMs READ previewExtentMs WRITE
                       setPreviewExtentMs NOTIFY previewExtentMsChanged)
    Q_PROPERTY(bool previewExtentAfterInputs READ previewExtentAfterInputs WRITE
                       setPreviewExtentAfterInputs NOTIFY previewExtentMsChanged)
    Q_PROPERTY(QString previewExtentAfterMs READ previewExtentAfterMs WRITE
                       setPreviewExtentAfterMs NOTIFY previewExtentMsChanged)
    Q_PROPERTY(qint64 previewEndMs READ previewEndMs NOTIFY previewExtentMsChanged)
    Q_PROPERTY(qint64 requiredSimulationHorizonMs READ requiredSimulationHorizonMs
                       NOTIFY requiredSimulationHorizonMsChanged)
    Q_PROPERTY(QString conditionScript READ conditionScript WRITE
                       setConditionScript NOTIFY conditionScriptChanged)
    // The Conditions panel's two parts of that script: the rules' text, and
    // the anti-triggers (boxes and shapes that reject an attempt touching
    // them): [{name, kind ("box", "shape", "" when the map has none of that
    // name), index, enabled, minTimeMs, maxTimeMs, maxTimeMode ("fixed",
    // "horizon": to the search's end), problem}].
    Q_PROPERTY(QString conditionRules READ conditionRules WRITE setConditionRules NOTIFY conditionScriptChanged)
    Q_PROPERTY(QVariantList antiTriggers READ antiTriggers NOTIFY antiTriggersChanged)
    Q_PROPERTY(QVariantList conditionReference READ conditionReference CONSTANT)
    // What loading the tab's saved setup has to say, once: "" when nothing,
    // or when it was shown (clearSetupNote).
    Q_PROPERTY(QString setupNote READ setupNote NOTIFY setupNoteChanged)
    Q_PROPERTY(bool randomizeSeedsOnStart READ randomizeSeedsOnStart WRITE
                       setRandomizeSeedsOnStart NOTIFY
                       randomizeSeedsOnStartChanged)
    Q_PROPERTY(QVariantList searchAlgorithmOptions READ searchAlgorithmOptions
                       CONSTANT)
    Q_PROPERTY(QVariantList modifierOptions READ modifierOptions CONSTANT)
    Q_PROPERTY(QVariantList evaluationTargetOptions READ evaluationTargetOptions
                       CONSTANT)
    Q_PROPERTY(QString searchAlgorithmId READ searchAlgorithmId WRITE
                       setSearchAlgorithmId NOTIFY searchAlgorithmIdChanged)
    Q_PROPERTY(QString evaluationTargetId READ evaluationTargetId WRITE
                       setEvaluationTargetId NOTIFY evaluationTargetIdChanged)
    Q_PROPERTY(QVariantMap searchAlgorithmSettings READ searchAlgorithmSettings
                       NOTIFY searchAlgorithmSettingsChanged)
    // Bumped whenever a window chain changes, for bindings on windowChain().
    Q_PROPERTY(int windowChainRevision READ windowChainRevision NOTIFY
                       windowChainsChanged)
    Q_PROPERTY(QVariantList modifierPasses READ modifierPasses NOTIFY
                       modifierPassesChanged)
    Q_PROPERTY(QVariantMap evaluationTargetSettings READ
                       evaluationTargetSettings NOTIFY
                       evaluationTargetSettingsChanged)
    Q_PROPERTY(forevertas::app::CuboidTargetModel* cuboidTargets READ
                       cuboidTargets CONSTANT)
    Q_PROPERTY(forevertas::app::CustomVolumeTargetModel*
                       customVolumeTargets READ customVolumeTargets CONSTANT)
    Q_PROPERTY(bool customVolumeDrawing READ customVolumeDrawing NOTIFY
                       customVolumeDrawingChanged)
    Q_PROPERTY(forevertas::app::PoseTargetModel* poseTargets READ
                       poseTargets CONSTANT)
    // The map's boxes, shapes and car poses (its triggers), for the Triggers
    // panel: [{kind ("box", "shape", "pose"), index, name, condition (how
    // conditions name it), summary (what it is, its name in conditions),
    // edited (the one the panel edits), removable}].
    Q_PROPERTY(QVariantList triggers READ triggers NOTIFY triggersChanged)
    // Those a car can enter, its boxes and shapes: what a Custom target's
    // trigger input chooses from.
    Q_PROPERTY(QVariantList entryTriggers READ entryTriggers NOTIFY triggersChanged)
    // The kind ("box", "shape", "pose") of the one edited in the Triggers panel.
    Q_PROPERTY(QString editedTriggerKind READ editedTriggerKind NOTIFY editedTriggerKindChanged)
    // The target's own box, shape or pose edited in the Target panel (Edit):
    // the edited trigger follows the target's choice; its handles show in the
    // race view as with the Triggers panel.
    Q_PROPERTY(bool targetTriggerEditing READ targetTriggerEditing NOTIFY targetTriggerEditingChanged)

    Q_PROPERTY(bool canStart READ canStart NOTIFY canStartChanged)
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(bool stopping READ stopping NOTIFY stoppingChanged)
    Q_PROPERTY(bool progressIndeterminate READ progressIndeterminate NOTIFY
                       progressChanged)
    Q_PROPERTY(double progressValue READ progressValue NOTIFY progressChanged)
    Q_PROPERTY(QString validationMessage READ validationMessage NOTIFY
                       validationChanged)
    Q_PROPERTY(QString releaseHoldNotice READ releaseHoldNotice NOTIFY validationChanged)
    // What applyValidationFix changes to answer validationMessage, for the
    // messages with one clear answer (else empty): horizonMs, the search end;
    // exactPhysics; onlyCpu, this computer's CPU the only device.
    Q_PROPERTY(QVariantMap validationFix READ validationFix NOTIFY validationChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusChanged)
    Q_PROPERTY(bool liveMetricsVisible READ liveMetricsVisible NOTIFY
                       metricsChanged)
    Q_PROPERTY(QString iterationCountText READ iterationCountText NOTIFY
                       metricsChanged)
    Q_PROPERTY(QString iterationCountExactText READ iterationCountExactText NOTIFY metricsChanged)
    Q_PROPERTY(QString iterationCountRawText READ iterationCountRawText NOTIFY metricsChanged)
    Q_PROPERTY(QString throughputText READ throughputText NOTIFY metricsChanged)
    Q_PROPERTY(QString elapsedText READ elapsedText NOTIFY metricsChanged)
    // The running search's attempts and attempts per second (all restarts),
    // as numbers.
    Q_PROPERTY(double attemptCount READ attemptCount NOTIFY metricsChanged)
    Q_PROPERTY(double attemptsPerSecond READ attemptsPerSecond NOTIFY metricsChanged)
    // The base revision the running restart searches from; -1 when idle.
    Q_PROPERTY(int searchBaseRevision READ searchBaseRevision NOTIFY searchBaseChanged)
    // The TAS's base changed since the running restart started (the next
    // restart searches from it).
    Q_PROPERTY(bool searchBaseBehind READ searchBaseBehind NOTIFY searchBaseChanged)
    Q_PROPERTY(QString resultText READ resultText NOTIFY resultChanged)
    Q_PROPERTY(QVariantMap failureDiagnostic READ failureDiagnostic NOTIFY resultChanged)
    Q_PROPERTY(QString bestInputsText READ bestInputsText NOTIFY resultChanged)
    // Autorestart: each ticked limit ends a restart, the first one reached
    // starting the next (after a time, after attempts, after a time without
    // a better run, when the best reaches a goal); none ticked: no restarts.
    Q_PROPERTY(bool autoRestarts READ autoRestarts NOTIFY autoRestartChanged)
    Q_PROPERTY(QStringList tasRestartingInOtherTabs READ tasRestartingInOtherTabs NOTIFY
                       tasRestartingInOtherTabsChanged)
    Q_PROPERTY(bool autoRestartTimeEnabled READ autoRestartTimeEnabled WRITE
                       setAutoRestartTimeEnabled NOTIFY autoRestartChanged)
    Q_PROPERTY(QString autoRestartDuration READ autoRestartDuration WRITE
                       setAutoRestartDuration NOTIFY autoRestartChanged)
    Q_PROPERTY(bool autoRestartAttemptsEnabled READ autoRestartAttemptsEnabled WRITE
                       setAutoRestartAttemptsEnabled NOTIFY autoRestartChanged)
    Q_PROPERTY(QString autoRestartAttempts READ autoRestartAttempts WRITE
                       setAutoRestartAttempts NOTIFY autoRestartChanged)
    Q_PROPERTY(bool autoRestartStallEnabled READ autoRestartStallEnabled WRITE
                       setAutoRestartStallEnabled NOTIFY autoRestartChanged)
    Q_PROPERTY(QString autoRestartStall READ autoRestartStall WRITE
                       setAutoRestartStall NOTIFY autoRestartChanged)
    // Also restart when the restart's best reaches autoRestartGoal (as the
    // Results table shows it) in the target's column autoRestartGoalColumn.
    Q_PROPERTY(bool autoRestartGoalEnabled READ autoRestartGoalEnabled WRITE
                       setAutoRestartGoalEnabled NOTIFY autoRestartChanged)
    Q_PROPERTY(int autoRestartGoalColumn READ autoRestartGoalColumn WRITE
                       setAutoRestartGoalColumn NOTIFY autoRestartChanged)
    Q_PROPERTY(QString autoRestartGoal READ autoRestartGoal WRITE
                       setAutoRestartGoal NOTIFY autoRestartChanged)
    // Duration: counted from each restart's first valid run.
    Q_PROPERTY(bool autoRestartFromFirstValid READ autoRestartFromFirstValid WRITE
                       setAutoRestartFromFirstValid NOTIFY autoRestartChanged)
    Q_PROPERTY(QVariantList sessionOptions READ sessionOptions NOTIFY
                       historyChanged)
    Q_PROPERTY(QString selectedSessionDirectory READ
                       selectedSessionDirectory NOTIFY historyChanged)
    Q_PROPERTY(QVariantList cycleRows READ cycleRows NOTIFY historyChanged)
    // The current search's best as a table row (SearchSessionStore::LiveRow);
    // "running" turns false when the search ends. Empty before a search.
    Q_PROPERTY(QVariantMap liveRow READ liveRow NOTIFY liveRowChanged)
    Q_PROPERTY(bool evaluatingBase READ evaluatingBase NOTIFY baseEvaluationChanged)
    Q_PROPERTY(bool canEvaluateBase READ canEvaluateBase NOTIFY baseEvaluationChanged)
    Q_PROPERTY(QString baseEvaluationText READ baseEvaluationText NOTIFY baseEvaluationChanged)
    Q_PROPERTY(QVariantMap baseEvaluationResult READ baseEvaluationResult NOTIFY baseEvaluationChanged)
    Q_PROPERTY(bool historyHasOlder READ historyHasOlder NOTIFY historyChanged)
    Q_PROPERTY(bool historyHasNewer READ historyHasNewer NOTIFY historyChanged)
    Q_PROPERTY(qint64 selectedCycleRestart READ selectedCycleRestart NOTIFY historyChanged)
    Q_PROPERTY(QString selectedInputsText READ selectedInputsText NOTIFY
                       historyChanged)

public:
    // The machines that joined the room (docs/REMOTE.md): searches use the ticked ones.
    void setRemoteSearch(remote::RemoteSearch *remoteSearch);
    // What each search of this tab is given to share this computer with the
    // other tabs' (ComputeShares): called as a search starts, with its id,
    // request and devices; the hooks it returns go on its run control.
    using ControlHooks = std::function<std::function<void(SearchRunControl &)>(
            std::uint64_t searchId, const SearchRequest &, const std::vector<SearchDevice> &)>;
    void setControlHooks(ControlHooks hooks) { controlHooks_ = std::move(hooks); }
    // A search of its own: a setup and a TAS not saved anywhere (tests,
    // tools).
    explicit SearchController(QObject *parent = nullptr);
    // A tab's: its setup and its TAS (neither owned).
    SearchController(SetupStore *setup, Tas *tas, QObject *parent = nullptr);
    ~SearchController() override;

    Tas *tas() const { return tas_; }
    // Another TAS in this tab (not while searching): the tab's setup stays.
    bool setTas(Tas *tas);
    SetupStore *setup() const { return setup_; }
    // The tab, for the lineage and the history (tagged with it).
    void setTab(const QString &id, const QString &name);
    QString tabId() const { return tabId_; }
    // The tab was closed (its work may still have to end): its target keeps
    // no trigger from being removed any more.
    void leaveTab() { tabClosed_ = true; }
    QString tabName() const { return tabName_; }
    // The remote machines the running search uses (SearchDevice::remote; none when it is not running): those
    // there when it started (a machine that joins later is used from the next start).
    QStringList remoteDevices() const { return running_ ? remoteDevices_ : QStringList(); }
    // The race's validation seed when the TAS's map file does not carry the
    // run's (a map rebuilt from a run code); unset: the file's own.
    std::optional<std::uint32_t> validationSeed() const { return tas_ != nullptr ? tas_->validationSeed() : std::nullopt; }
    // The tab's setup as a settings code holds it (its map's key and name
    // with it), and a settings code applied to the tab: each part it has
    // replaces the tab's (the passes all at once; the search's and the
    // target's settings one by one, so those it leaves out stay). A target
    // with a shape takes the shape of that name (a new one when there is
    // none). False while the tab searches.
    share::ShareSettings shareSettings() const;
    // The tab's settings of a target, also one it does not use now.
    QVariantMap targetSettingsFor(const QString &id) const { return configuration_.evaluationTargetSettingsFor(id); }
    bool applyShareSettings(const share::ShareSettings &settings);
    // The game's Packs folder (AppPreferences).
    QString packsDirectory() const;
    QString replayPath() const;
    QString baseInputScript() const;
    QString baseInputScriptError() const;
    bool canUndoBaseInputScript() const;
    bool extractingReplayInputs() const;
    bool canExtractReplayInputs() const;
    QString replayInputStatusText() const;
    QVariantMap replayInputFailure() const { return replayInputFailure_; }
    QVariantList searchDevices() const;
    QStringList searchDeviceRows() const;
    QString searchDeviceIds() const;
    bool cpuReference() const { return cpuReference_; }
    QVariantMap deviceSpeeds() const { return deviceSpeeds_; }
    QString simulationBackendId() const;
    QString simulationHorizonMs() const;
    QString previewExtentMs() const { return previewExtentMs_; }
    bool previewExtentAfterInputs() const { return previewExtentAfterInputs_; }
    QString previewExtentAfterMs() const { return previewExtentAfterMs_; }
    qint64 previewEndMs() const;
    qint64 requiredSimulationHorizonMs() const;
    QString conditionScript() const;
    QString setupNote() const { return setupNote_; }
    Q_INVOKABLE void clearSetupNote();
    // A setup, session or script of an older version asked for approximate
    // search: it runs on exact physics, and this says so.
    static QString ApproximateGoneText();
    bool randomizeSeedsOnStart() const;
    // A running search uses this computer's graphics card (lent machines
    // then wait).
    bool searchingOnLocalGpu() const;
    // While running: the devices the search runs on.
    QStringList runningDeviceIds() const { return running_ ? runningDeviceIds_ : QStringList(); }
    std::uint64_t searchSerial() const { return searchSerial_; }
    // A one-shot monitor on a running local search, independent of the
    // worker's composed speed watch. No controller settings or restart.
    quint64 localAttemptAlert() const { return localAttemptAlert_; }
    quint64 localAttemptAlertRevision() const { return localAttemptAlertRevision_; }
    bool changeLocalAttemptAlert(quint64 serial, quint64 revision, quint64 at);
    // Raw ticks can include "remote" even with no peers. Review the resolved
    // request, then reject a different allocation at the actual launch point.
    QStringList resolvedSearchDevices() const;
    void startLocalSearch(const QStringList &reviewedDevices);
    QStringList localVoiceGpuBackends() const;
    bool localVoiceSearchSetupEditable() const;
    bool applyLocalVoiceSearchSetup(const LocalVoiceSearchSetup &edit, QString &problem);
    std::optional<LocalFeatureEdit> stageLocalFeatureEdit(LocalFeatureSetup kind, const QJsonObject &args,
                                                        QString &problem) const;
    bool applyLocalFeatureEdit(const LocalFeatureEdit &edit, bool undo);
    std::optional<QVariantList> previewLocalPassWindows(int minTimeMs, qint64 checkpointMs, QString &problem,
            const std::optional<QList<int>> &onlyOrdinals = std::nullopt) const;
    std::optional<QVariantList> applyLocalPassWindows(const QVariantList &expected, int minTimeMs,
            qint64 endMs, QString &problem, const std::optional<QList<int>> &onlyOrdinals = std::nullopt);
    bool restoreModifierPassWindows(const QVariantList &wanted);
    std::optional<LocalSpeedSearchSetup> prepareLocalSpeedSearch(const LocalSearchPlan &plan,
                                                                qint64 checkpointMs, QString &problem) const;
    bool startLocalSpeedSearch(const LocalSpeedSearchSetup &prepared, QString &problem);
    // The request a search would run now (the base and settings checked as
    // for Evaluate base), for previews; none when it can't run.
    std::optional<SearchRequest> previewRequest() const { return validate(true).request; }
    // The other tabs' searches on this computer's devices (TabManager): device
    // id -> their tabs' names, shown on its row.
    void setDevicesInOtherTabs(const QVariantMap &tabsByDevice);
    // The other tabs searching on this tab's TAS that restart (TabManager):
    // their next restarts search from the base edited here.
    QStringList tasRestartingInOtherTabs() const { return tasRestartingInOtherTabs_; }
    void setTasRestartingInOtherTabs(const QStringList &names);
    QVariantList searchAlgorithmOptions() const;
    QVariantList modifierOptions() const;
    QVariantList evaluationTargetOptions() const;
    QString searchAlgorithmId() const;
    QString evaluationTargetId() const;
    QVariantMap searchAlgorithmSettings() const;
    QVariantList modifierPasses() const;
    QVariantMap evaluationTargetSettings() const;
    CuboidTargetModel *cuboidTargets();
    CustomVolumeTargetModel *customVolumeTargets();
    bool customVolumeDrawing() const;
    PoseTargetModel *poseTargets();
    QVariantList triggers() const;
    QVariantList entryTriggers() const;
    // The script of the built-in target `name` (its first kind's) for this map:
    // a trigger it asks for is the box or shape the Box or shape target has.
    Q_INVOKABLE QString builtInTargetScript(const QString &name) const;
    // The same for the conditions and custom targets (inside(box1)).
    ConditionTriggers conditionTriggers() const;
    QString editedTriggerKind() const { return editedTriggerKind_; }
    bool targetTriggerEditing() const { return targetTriggerEditing_; }
    Q_INVOKABLE void editTargetTrigger(bool editing);
    // A new one of that kind at `at` (the car), the one edited.
    Q_INVOKABLE int addTrigger(const QString &kind, const QVector3D &at);
    // The one the Triggers panel (and the race view's handles) edits.
    Q_INVOKABLE void editTrigger(const QString &kind, int index);
    Q_INVOKABLE bool renameTrigger(const QString &kind, int index, const QString &name);
    Q_INVOKABLE bool removeTrigger(const QString &kind, int index);
    // The condition script with that box as one more anti-trigger, not set.
    std::optional<QString> stageAntiTriggerRule(int boxIndex, const QString &fromMs, const QString &toMs,
                                                QString &problem) const;
    // The conditions without the anti-triggers, which keep theirs.
    QString conditionRules() const;
    void setConditionRules(const QString &value);
    QVariantList antiTriggers() const;
    // One more, from the start to the search's end, and changes to row `row`:
    // why it can't be, "" once done.
    Q_INVOKABLE QString addAntiTrigger(const QString &kind, int index);
    Q_INVOKABLE QString setAntiTriggerTrigger(int row, const QString &kind, int index);
    Q_INVOKABLE QString setAntiTriggerWindow(int row, const QString &fromMs, const QString &toMs, bool toSearchEnd);
    Q_INVOKABLE bool setAntiTriggerEnabled(int row, bool enabled);
    Q_INVOKABLE bool removeAntiTrigger(int row);

    bool canStart() const;
    void requestShutdown();
    bool shutdownReady() const;
    // what shutdownReady waits for, in words
    QStringList shutdownPending() const;
    bool evaluatingBase() const { return baselineEvaluationThread_ != nullptr; }
    bool canEvaluateBase() const;
    QString baseEvaluationText() const { return baseEvaluationText_; }
    QVariantMap baseEvaluationResult() const { return baseEvaluationResult_; }
    bool running() const;
    bool stopping() const;
    bool progressIndeterminate() const;
    double progressValue() const;
    QString validationMessage() const;
    QString releaseHoldNotice() const { return configuration_.releaseHoldNotice(conditionScript_); }
    QVariantMap validationFix() const { return validationFix_; }
    Q_INVOKABLE bool applyValidationFix();
    QVariantList conditionReference() const;
    QString statusText() const;
    QVariantMap failureDiagnostic() const { return failureDiagnostic_; }
    bool liveMetricsVisible() const;
    QString iterationCountText() const;
    QString iterationCountExactText() const;
    QString iterationCountRawText() const;
    QString throughputText() const;
    QString elapsedText() const;
    double attemptCount() const { return static_cast<double>(iterationCount_); }
    double attemptsPerSecond() const { return attemptsPerSecond_; }
    int searchBaseRevision() const { return searchBaseRevision_; }
    bool searchBaseBehind() const;
    QString resultText() const;
    QString bestInputsText() const;
    bool autoRestarts() const {
        return autoRestartTimeEnabled_ || autoRestartAttemptsEnabled_ || autoRestartStallEnabled_ ||
               autoRestartGoalEnabled_;
    }
    bool autoRestartTimeEnabled() const { return autoRestartTimeEnabled_; }
    QString autoRestartDuration() const;
    bool autoRestartAttemptsEnabled() const { return autoRestartAttemptsEnabled_; }
    QString autoRestartAttempts() const;
    bool autoRestartStallEnabled() const { return autoRestartStallEnabled_; }
    QString autoRestartStall() const { return autoRestartStall_; }
    bool autoRestartGoalEnabled() const { return autoRestartGoalEnabled_; }
    int autoRestartGoalColumn() const { return autoRestartGoalColumn_; }
    QString autoRestartGoal() const { return autoRestartGoal_; }
    bool autoRestartFromFirstValid() const { return autoRestartFromFirstValid_; }
    QVariantList sessionOptions() const;
    QString selectedSessionDirectory() const;
    QVariantList cycleRows() const;
    QVariantMap liveRow() const;
    bool historyHasOlder() const { return historyHasOlder_; }
    bool historyHasNewer() const { return historyHasNewer_; }
    qint64 selectedCycleRestart() const { return selectedCycleRestart_; }
    QString selectedInputsText() const;
    // The History session of this tab's search (running, or the last one).
    QString searchSessionDirectory() const { return searchSessionDirectory_; }

public slots:
    void setReplayPath(const QString &value);
    void setBaseInputScript(const QString &value);
    void setSimulationBackendId(const QString &value);
    void setSearchDeviceIds(const QString &ids);
    Q_INVOKABLE void setDeviceUsed(const QString &id, bool used);
    void setCpuReference(bool reference);
    void setSimulationHorizonMs(const QString &value);
    void setPreviewExtentMs(const QString &value);
    void setPreviewExtentAfterInputs(bool value);
    void setPreviewExtentAfterMs(const QString &value);
    void setConditionScript(const QString &value);
    void setRandomizeSeedsOnStart(bool value);
    void setAutoRestartTimeEnabled(bool value);
    void setAutoRestartDuration(const QString &value);
    void setAutoRestartAttemptsEnabled(bool value);
    void setAutoRestartAttempts(const QString &value);
    void setAutoRestartStallEnabled(bool value);
    void setAutoRestartStall(const QString &value);
    void setAutoRestartGoalEnabled(bool value);
    void setAutoRestartGoalColumn(int value);
    void setAutoRestartGoal(const QString &value);
    void setAutoRestartFromFirstValid(bool value);
    void setSearchAlgorithmId(const QString &value);
    void setEvaluationTargetId(const QString &value);

    // Whether a path was picked.
    Q_INVOKABLE bool browseForReplay();
    // A replay or a map to open (TabManager.prepareOpen): its path, "" when none.
    Q_INVOKABLE QString chooseReplayFile();
    // A replay to compare with (the comparison car): its path, "" when none.
    Q_INVOKABLE QString chooseComparisonReplay();
    Q_INVOKABLE bool extendSimulationHorizon();
    Q_INVOKABLE void previewBaseInputs();
    // Where the search starts judging its target (ms); -1 when unknown.
    Q_INVOKABLE double evaluationStartMs() const;
    Q_INVOKABLE void extractReplayInputs();
    Q_INVOKABLE bool undoBaseInputScript();
    // A result kept: these inputs become the TAS's base (the base of every
    // tab on it). source says where they come from (a History row
    // {session, restart}, "best" of the running search, an attempt).
    Q_INVOKABLE void keepInputs(const QString &script, const QVariantMap &source);
    // The setup was replaced (a TAS's default, a settings code): everything
    // is read again from it.
    Q_INVOKABLE void reloadSetup();
    Q_INVOKABLE void setSearchAlgorithmSetting(const QString &key,
                                               const QString &value);
    std::optional<BasicBuildOnBestState> localBasicBuildOnBest() const { return configuration_.basicBuildOnBest(); }
    bool setLocalBasicBuildOnBest(quint64 revision, const BasicBuildOnBestState &expected,
                                 const BasicBuildOnBestState &wanted);
    Q_INVOKABLE void addModifierPass(const QString &id);
    Q_INVOKABLE void removeModifierPass(int index);
    Q_INVOKABLE void moveModifierPass(int fromIndex, int toIndex);
    Q_INVOKABLE void setModifierPassId(int index, const QString &id);
    Q_INVOKABLE void setModifierPassEnabled(int index, bool enabled);
    bool setModifierPassFlags(const QVariantList &expected, const QList<bool> &enabled);
    // Undo: every pass at once, as recorded, chains included.
    void restoreModifierPasses(const QVariantList &recorded);
    // Undo restores each window as it was: meanwhile a window changed moves
    // no other of its chain. (What undo does not restore, how far the run is
    // shown, follows its chain at the end.)
    void beginWindowRestore();
    void endWindowRestore();
    // The devices as chosen for the tab; invalid: never chosen (whatever
    // can search here).
    QVariant searchDeviceChoice() const;
    void setSearchDeviceChoice(const QVariant &choice);
    Q_INVOKABLE void setModifierPassSetting(int index,
                                            const QString &key,
                                            const QString &value);
    // Window chains (as in TICK): windows linked in the same color change
    // together. Keys: "pass:<index>", "target", "searchEnd",
    // "previewExtent". A chain is {color, linked}.
    Q_INVOKABLE QVariantMap windowChain(const QString &key) const;
    int windowChainRevision() const { return windowChainRevision_; }
    Q_INVOKABLE void setWindowChain(const QString &key, const QString &color,
                                    bool linked);
    Q_INVOKABLE void setEvaluationTargetSetting(const QString &key,
                                                const QString &value);
    // The names of the settings among `keys` that `settings` has changed
    // from the defaults of the target, pass or search `componentId`, as its
    // form shows them ("" when none): a folded part's closed line.
    Q_INVOKABLE QString changedSettings(const QString &componentId, const QVariantMap &settings,
                                        const QStringList &keys, const QVariantMap &labels = {}) const;
    Q_INVOKABLE void focusSelectedCuboid();
    Q_INVOKABLE void focusSelectedCustomVolume();
    Q_INVOKABLE void beginCustomVolumeDrawing();
    Q_INVOKABLE void finishCustomVolumeDrawing();
    Q_INVOKABLE void cancelCustomVolumeDrawing();
    Q_INVOKABLE void focusSelectedPoseTarget();
    Q_INVOKABLE void startSearch();
    // The selected target's result columns a restart goal can use:
    // {index, label, kind, better, unit}.
    Q_INVOKABLE QVariantList restartGoalColumns() const;
    // The selected History session's folder, else the results folder.
    Q_INVOKABLE void openResultsFolder();
    // The inputs file name a pattern gives (for restart 12 now).
    Q_INVOKABLE QString resultFileNameExample(const QString &pattern) const;
    Q_INVOKABLE void evaluateBase();
    Q_INVOKABLE void cancelBaseEvaluation();
    Q_INVOKABLE void stopSearch();
    // Reads the map's sessions (sessionOptions) and chooses the newest, once
    // after each change of map (the MCP tools ask; nothing reads them at
    // start).
    void listSessions();
    Q_INVOKABLE void selectSession(int index);
    Q_INVOKABLE void selectCycle(int index);
    Q_INVOKABLE void changeCyclePage(bool older);
    // A History row chosen (any session of the map, the History panel's):
    // its inputs become selectedInputsText. False when it cannot be read.
    Q_INVOKABLE bool selectHistoryRow(const QString &sessionDirectory, qint64 restart);

signals:
    // A search of this tab started a History session, saved a restart.
    void historySessionCreated(const QString &mapKey, const QString &directory);
    void historyRowSaved(const QString &mapKey, const QString &directory, qint64 restart);
    // Results of this tab's search cannot be saved.
    void resultSaveProblem(const QString &message);
    void tasChanged();
    void searchBaseChanged();
    // a GPU backend came or went (a GPU module was installed)
    void computeBackendsChanged();
    void searchDevicesChanged();
    void deviceSpeedsChanged();
    void baseEvaluationChanged();
    void replayPathChanged();
    void baseInputScriptChanged();
    void replayInputStateChanged();
    void simulationHorizonMsChanged();
    void previewExtentMsChanged();
    void conditionScriptChanged();
    void requiredSimulationHorizonMsChanged();
    void setupNoteChanged();
    void randomizeSeedsOnStartChanged();
    void searchAlgorithmIdChanged();
    void evaluationTargetIdChanged();
    void searchAlgorithmSettingsChanged();
    void modifierPassesChanged();
    // Start drew new random seeds: the passes just before and after. No edit of the user's.
    void modifierSeedsDrawn(const QVariantList &before, const QVariantList &after);
    void windowChainsChanged();
    void evaluationTargetSettingsChanged();
    void canStartChanged();
    void runningChanged();
    void stoppingChanged();
    void progressChanged();
    void validationChanged();
    void statusChanged();
    void metricsChanged();
    void resultChanged();
    void autoRestartChanged();
    void tasRestartingInOtherTabsChanged();
    void historyChanged();
    void liveRowChanged();
    void searchSessionReset();
    void searchStarted(std::uint64_t searchId);
    // App-local and one-shot; does not message a service or stop the worker.
    void localSearchPing(const QVariantMap &report);
    void localSearchBaseline(const QVariantMap &report);
    void basePreviewRequested();
    void searchImprovement(
            forevertas::app::SearchImprovementPtr improvement);
    void searchCompleted(forevertas::app::SearchCompletionPtr completion);
    void cuboidFocusRequested(const QVector3D &center,
                              const QVector3D &size);
    void customVolumeFocusRequested(const QVector3D &center,
                                    const QVector3D &size);
    void customVolumeDrawingChanged();
    void triggersChanged();
    void antiTriggersChanged();
    void editedTriggerKindChanged();
    // A trigger was not removed, and why (another tab's target uses it).
    void triggerRemovalRefused(const QString &message);
    void targetTriggerEditingChanged();
    void poseTargetFocusRequested(const QVector3D &center,
                                  const QVector3D &size);

private:
    struct ChainWindow {
        bool hasStart = false;
        QString start;
        QString end;
        QString endMode;
    };
    QStringList windowChainKeys() const;
    std::optional<ChainWindow> chainWindow(const QString &key) const;
    void applyChainWindow(const QString &key, const ChainWindow &window);
    void propagateWindowChain(const QString &key);
    bool propagatingWindowChain_ = false;
    int windowChainRevision_ = 0;

    struct ValidationResult {
        std::optional<SearchRequest> request;
        QString error;
        // two devices or more (or another computer's): all of them (the request is the first's)
        std::vector<SearchDevice> devices = {};
        // the device ids the search runs on, in its devices' order (one when it runs on one)
        QStringList deviceIds = {};
        // the names the Conditions may read besides the car's (the point target's)
        ConditionVariables conditionVariables = {};
        // what fixes the error, when one change clearly does (validationFix)
        QVariantMap fix = {};
    };
    // The ticked devices (the tab's, or else the default: the graphics cards
    // that can search here, or the CPU).
    QStringList usedDeviceIds() const;
    bool deviceAvailable(const QString &id, QString *reason = nullptr) const;
    QStringList remoteMachineNames() const;
    remote::RemoteSearch *remoteSearch_ = nullptr;
    ControlHooks controlHooks_;
    QString deviceSettings(PhysicsBackend backend, SearchDevice *device) const;

    ValidationResult validate(bool baselineOnly = false,
                              const SearchConfigurationModel *strategyPreview = nullptr) const;
    void startSearchChecked(const QStringList &requiredDevices, std::optional<LocalSearchWatchSpec> watch = {});
    // A setting changed: the base's evaluation is out of date, and the search
    // is checked again.
    void refreshValidation();
    // Only the devices changed (the preferences', the other computers'): the
    // base's score does not depend on them.
    void checkValidation();
    void dropBaseEvaluation();
    void setRunning(bool value);
    void setStopping(bool value);
    void setStatusText(const QString &value);
    void setLiveMetrics(const QString &iterationCountText,
                        const QString &throughputText,
                        const QString &elapsedText,
                        bool visible);
    void setResultText(const QString &value);
    void setBestInputsText(const QString &value);
    void setExtractingReplayInputs(bool value);
    void setReplayInputStatusText(const QString &value);
    void setProgress(bool indeterminate, double value);
    void initialize();
    void loadSetup();
    void connectTas();
    void useMapTriggers();
    void onTasBaseChanged(int revision, const QString &tabId);
    void parseBaseInputScript();
    void persist(const char *key, const QVariant &value);
    void waitForWorker();
    void synchronizeSelectedCuboid();
    void synchronizeCuboidSetting(const QString &key,
                                   const QString &value);
    void synchronizeSelectedCustomVolume();
    void synchronizeCustomVolumeSetting(const QString &key,
                                        const QString &value);
    void synchronizeSelectedPoseTarget();
    void synchronizePoseTargetSetting(const QString &key,
                                      const QString &value);
    void applyBaseInputScript(const QString &value, bool recordUndo);
    void refreshSessions();
    // A TAS not saved yet: its map's key, found on a thread of its own.
    void identifyMap();
    void setSearchBaseRevision(int revision);
    // the GPU backends after a GPU module was installed
    void refreshComputeBackends();

    // Standalone searches own these; a tab's are its own and its TAS's.
    std::unique_ptr<SetupStore> ownSetup_;
    std::unique_ptr<Tas> ownTas_;
    SetupStore *setup_ = nullptr;
    Tas *tas_ = nullptr;
    QString tabId_;
    bool tabClosed_ = false;
    QString tabName_;
    QStringList remoteDevices_;
    QString baseInputScriptError_;
    std::vector<QString> baseInputScriptUndoHistory_;
    QString replayInputStatusText_;
    QVariantMap replayInputFailure_;
    std::vector<ParsedInputCommand> parsedBaseInputCommands_;
    // The tab's ticks (empty and unset: the default), its CPU physics.
    QStringList deviceIds_;
    bool deviceIdsSet_ = false;
    bool cpuReference_ = false;
    // The running search's devices (ids) and their attempts so far, for
    // their speeds.
    QVariantMap devicesInOtherTabs_;
    QStringList tasRestartingInOtherTabs_;
    QStringList runningDeviceIds_;
    // each running device's attempt counts lately: (ms since start, count)
    std::vector<std::deque<std::pair<qint64, qulonglong>>> deviceCounts_;
    QVariantMap deviceSpeeds_;
    QElapsedTimer deviceClock_;
    void noteDeviceIterations(const QVector<qulonglong> &counts);
    QString simulationHorizonMs_ = QString::number(
            kDefaultSimulationHorizonMs);
    // How far the viewer previews inputs; independent of the search end.
    QString previewExtentMs_;
    bool previewExtentAfterInputs_ = true;
    QString previewExtentAfterMs_ = QStringLiteral("3000");
    QString conditionScript_;
    QString setupNote_;
    void noteApproximateGone();
    // A running search's last sign of progress (a stage, a count, its
    // metrics): one with none for minutes is reported as stuck, its threads'
    // stacks logged once.
    QElapsedTimer searchActivity_;
    QTimer searchActivityWatch_;
    bool stuckReported_ = false;
    qint64 stuckAfterMs_ = 2 * 60 * 1000;
    void noteSearchActivity();
    void checkSearchActivity();
    bool randomizeSeedsOnStart_ = true;
    ImprovementSoundRule improvementSoundRule_;
    SearchConfigurationModel configuration_;
    CuboidTargetModel cuboidTargets_;
    CustomVolumeTargetModel customVolumeTargets_;
    PoseTargetModel poseTargets_;
    QString validationMessage_;
    QVariantMap validationFix_;
    QString statusText_ = QStringLiteral("Ready");
    QVariantMap failureDiagnostic_;
    QString iterationCountText_;
    std::uint64_t iterationCount_ = 0u;
    QString throughputText_;
    QString elapsedText_;
    double attemptsPerSecond_ = 0.0;
    int searchBaseRevision_ = -1;
    QString resultText_;
    QString bestInputsText_;
    bool autoRestartTimeEnabled_ = false;
    QString autoRestartDuration_ = QStringLiteral("00:05:00");
    bool autoRestartAttemptsEnabled_ = false;
    QString autoRestartAttempts_ = QStringLiteral("1000");
    bool autoRestartStallEnabled_ = false;
    QString autoRestartStall_ = QStringLiteral("00:01:00");
    bool autoRestartGoalEnabled_ = false;
    int autoRestartGoalColumn_ = 0;
    QString autoRestartGoal_;
    bool autoRestartFromFirstValid_ = false;
    // The restart goal as set, for the selected target (nullopt when off);
    // *error says why it can't be used.
    std::optional<RestartGoal> restartGoal(QString *error) const;
    void persistAutoRestartTicks();
    QVariantList sessionOptions_;
    QVariantList cycleRows_;
    QVariantMap liveRow_;
    bool historyHasOlder_ = false;
    bool historyHasNewer_ = false;
    bool historySelectionExplicit_ = false;
    bool sessionsListed_ = false;
    qint64 selectedCycleRestart_ = -1;
    QString selectedSessionDirectory_;
    // The packs and file whose map identifyMap reads ("" when none), and
    // its key being applied (the settings stay as they are).
    QString identifyingMap_;
    bool applyingMapKey_ = false;
    // the map whose triggers the boxes, shapes and poses are
    QString triggersMapKey_;
    QTimer triggersTimer_;
    // The trigger each anti-trigger's name meant when it was last on that map
    // (its id): a new name given to it is followed.
    QHash<QString, QString> antiTriggerIds_;
    QString antiTriggerMap_;
    std::optional<AntiTriggerRule> antiTriggerAt(int row) const;
    std::optional<QString> stageAntiTrigger(int row, AntiTriggerRule rule, QString &problem) const;
    QString changeAntiTrigger(int row, const AntiTriggerRule &rule);
    QString changeAntiTriggerTo(int row, AntiTriggerRule rule, const QString &kind, int index);
    QString withSearchEnd(const QString &script) const;
    void followAntiTriggerNames(bool renamed);
    QString editedTriggerKind_ = QStringLiteral("box");
    bool targetTriggerEditing_ = false;
    // the target's trigger changed while an outline was drawn
    bool followTargetAfterDrawing_ = false;
    int editedIndexOf(const QString &kind) const;
    // The other open tab on this map whose target is that trigger ("" none).
    QString tabTargeting(const char *targetId, const QString &triggerId) const;
    void setEditedTriggerKind(const QString &kind);
    // (editTargetTrigger's: the target's trigger made the edited one)
    void followTargetTrigger();
    QString searchSessionDirectory_;
    QString selectedInputsText_;
    bool valid_ = false;
    bool liveMetricsVisible_ = false;
    bool running_ = false;
    bool shuttingDown_ = false;
    bool stopping_ = false;
    bool progressIndeterminate_ = false;
    double progressValue_ = 0.0;
    QThread *baselineEvaluationThread_ = nullptr;
    std::shared_ptr<std::atomic_bool> baselineEvaluationCancelled_;
    quint64 baselineEvaluationGeneration_ = 0;
    QString baseEvaluationText_;
    QVariantMap baseEvaluationResult_;
    QThread *inputExtractionThread_ = nullptr;
    QThread *workerThread_ = nullptr;
    bool extractingReplayInputs_ = false;
    std::shared_ptr<std::atomic_bool> stopRequested_;
    std::shared_ptr<std::atomic_bool> cancellationRequested_;
    std::shared_ptr<std::atomic<SearchIterationPhase>> iterationPhase_;
    SearchCompletionPtr lastCompletion_;
    std::uint64_t searchSerial_ = 0u;
    quint64 localAttemptAlert_ = 0;
    quint64 localAttemptAlertRevision_ = 0;
};

}  // namespace forevertas::app

#endif
