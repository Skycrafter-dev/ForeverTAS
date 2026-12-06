#ifndef FOREVERTAS_APP_SEARCH_CONTROLLER_H
#define FOREVERTAS_APP_SEARCH_CONTROLLER_H

#include "app/autorestart_options.h"
#include "app/improvement_sound.h"
#include "app/search_configuration_model.h"
#include "app/search_completion.h"
#include "app/cuboid_target_model.h"
#include "app/custom_volume_target_model.h"
#include "app/pose_target_model.h"
#include "app/setup_store.h"
#include "app/tas.h"
#include "share/share_code.h"

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>

class QThread;
class QTimer;

namespace forevertas::app {

namespace remote {
class RemoteSearch;
}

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
    Q_PROPERTY(QVariantList simulationBackendOptions READ
                       simulationBackendOptions NOTIFY
                       computeBackendsChanged)
    Q_PROPERTY(QString simulationBackendId READ simulationBackendId WRITE
                       setSimulationBackendId NOTIFY simulationBackendIdChanged)
    Q_PROPERTY(QString simulationHorizonMs READ simulationHorizonMs WRITE
                       setSimulationHorizonMs NOTIFY simulationHorizonMsChanged)
    Q_PROPERTY(QString previewExtentMs READ previewExtentMs WRITE
                       setPreviewExtentMs NOTIFY previewExtentMsChanged)
    Q_PROPERTY(qint64 requiredSimulationHorizonMs READ requiredSimulationHorizonMs
                       NOTIFY requiredSimulationHorizonMsChanged)
    Q_PROPERTY(QString conditionScript READ conditionScript WRITE
                       setConditionScript NOTIFY conditionScriptChanged)
    Q_PROPERTY(QVariantList conditionReference READ conditionReference CONSTANT)
    // CUDA: "Exact" (false) or "Approximate" (true) physics for the search.
    Q_PROPERTY(bool approximatePhysics READ approximatePhysics WRITE
                       setApproximatePhysics NOTIFY approximatePhysicsChanged)
    // Approximate: how far (percent) the approximate score of the base run may
    // be from the exact one before the search stops; 0 = it never stops.
    Q_PROPERTY(int approximateTolerance READ approximateTolerance WRITE
                       setApproximateTolerance NOTIFY approximateToleranceChanged)
    // The chosen GPU (or every ticked graphics card) can run Approximate physics.
    Q_PROPERTY(bool approximatePhysicsOnGpu READ approximatePhysicsOnGpu NOTIFY gpuCardsChanged)
    Q_PROPERTY(bool cudaCardEnabled READ cudaCardEnabled WRITE setCudaCardEnabled NOTIFY gpuCardsChanged)
    Q_PROPERTY(bool hipCardEnabled READ hipCardEnabled WRITE setHipCardEnabled NOTIFY gpuCardsChanged)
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

    Q_PROPERTY(bool canStart READ canStart NOTIFY canStartChanged)
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(bool stopping READ stopping NOTIFY stoppingChanged)
    Q_PROPERTY(bool progressIndeterminate READ progressIndeterminate NOTIFY
                       progressChanged)
    Q_PROPERTY(double progressValue READ progressValue NOTIFY progressChanged)
    Q_PROPERTY(QString validationMessage READ validationMessage NOTIFY
                       validationChanged)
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
    Q_PROPERTY(QString autoRestartMode READ autoRestartMode WRITE
                       setAutoRestartMode NOTIFY autoRestartChanged)
    Q_PROPERTY(QString autoRestartDuration READ autoRestartDuration WRITE
                       setAutoRestartDuration NOTIFY autoRestartChanged)
    Q_PROPERTY(QString autoRestartAttempts READ autoRestartAttempts WRITE
                       setAutoRestartAttempts NOTIFY autoRestartChanged)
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
    QVariantList simulationBackendOptions() const;
    QString simulationBackendId() const;
    QString simulationHorizonMs() const;
    QString previewExtentMs() const { return previewExtentMs_; }
    qint64 requiredSimulationHorizonMs() const;
    QString conditionScript() const;
    bool approximatePhysics() const;
    bool approximatePhysicsOnGpu() const;
    int approximateTolerance() const { return approximateTolerance_; }
    bool cudaCardEnabled() const;
    bool hipCardEnabled() const;
    bool randomizeSeedsOnStart() const;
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
    QString autoRestartMode() const;
    QString autoRestartDuration() const;
    QString autoRestartAttempts() const;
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
    void setSimulationHorizonMs(const QString &value);
    void setPreviewExtentMs(const QString &value);
    void setConditionScript(const QString &value);
    void setCudaCardEnabled(bool value);
    void setHipCardEnabled(bool value);
    void setApproximatePhysics(bool value);
    void setApproximateTolerance(int percent);
    void setRandomizeSeedsOnStart(bool value);
    void setAutoRestartMode(const QString &value);
    void setAutoRestartDuration(const QString &value);
    void setAutoRestartAttempts(const QString &value);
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
    Q_INVOKABLE void addModifierPass(const QString &id);
    Q_INVOKABLE void removeModifierPass(int index);
    Q_INVOKABLE void moveModifierPass(int fromIndex, int toIndex);
    Q_INVOKABLE void setModifierPassId(int index, const QString &id);
    Q_INVOKABLE void setModifierPassEnabled(int index, bool enabled);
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
    void tasChanged();
    void searchBaseChanged();
    // a GPU backend came or went (a GPU module was installed)
    void computeBackendsChanged();
    void gpuCardsChanged();
    void baseEvaluationChanged();
    void replayPathChanged();
    void baseInputScriptChanged();
    void replayInputStateChanged();
    void simulationBackendIdChanged();
    void simulationHorizonMsChanged();
    void previewExtentMsChanged();
    void conditionScriptChanged();
    void requiredSimulationHorizonMsChanged();
    void approximatePhysicsChanged();
    void approximateToleranceChanged();
    void randomizeSeedsOnStartChanged();
    void searchAlgorithmIdChanged();
    void evaluationTargetIdChanged();
    void searchAlgorithmSettingsChanged();
    void modifierPassesChanged();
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
    void historyChanged();
    void liveRowChanged();
    void searchSessionReset();
    void searchStarted(std::uint64_t searchId);
    void basePreviewRequested();
    void searchImprovement(
            forevertas::app::SearchImprovementPtr improvement);
    void searchCompleted(forevertas::app::SearchCompletionPtr completion);
    void cuboidFocusRequested(const QVector3D &center,
                              const QVector3D &size);
    void customVolumeFocusRequested(const QVector3D &center,
                                    const QVector3D &size);
    void customVolumeDrawingChanged();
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
        // the "GPU" backend with two cards ticked: both (the request is the first's)
        std::vector<SearchDevice> devices = {};
    };
    // The "GPU" backend (two cards) is chosen: simulationBackend_ is then the
    // first ticked card's.
    bool gpusChosen() const;
    void setGpusChosen(bool chosen);
    remote::RemoteSearch *remoteSearch_ = nullptr;
    ControlHooks controlHooks_;
    QString deviceSettings(PhysicsBackend backend, SearchDevice *device) const;

    ValidationResult validate(bool baselineOnly = false) const;
    void refreshValidation();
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
    QString tabName_;
    QStringList remoteDevices_;
    QString baseInputScriptError_;
    std::vector<QString> baseInputScriptUndoHistory_;
    QString replayInputStatusText_;
    QVariantMap replayInputFailure_;
    std::vector<ParsedInputCommand> parsedBaseInputCommands_;
    PhysicsBackend simulationBackend_ = PhysicsBackend::Reference;
    QString simulationHorizonMs_ = QString::number(
            kDefaultSimulationHorizonMs);
    // How far the viewer previews inputs; independent of the search end.
    QString previewExtentMs_;
    QString conditionScript_;
    bool approximatePhysics_ = false;
    // A running search's last sign of progress (a stage, a count, its
    // metrics): one with none for minutes is reported as stuck, its threads'
    // stacks logged once.
    QElapsedTimer searchActivity_;
    QTimer searchActivityWatch_;
    bool stuckReported_ = false;
    qint64 stuckAfterMs_ = 2 * 60 * 1000;
    void noteSearchActivity();
    void checkSearchActivity();
    int approximateTolerance_ = 1;
    bool gpusMode_ = false;
    bool cudaCardEnabled_ = true;
    bool hipCardEnabled_ = true;
    bool randomizeSeedsOnStart_ = true;
    ImprovementSoundRule improvementSoundRule_;
    SearchConfigurationModel configuration_;
    CuboidTargetModel cuboidTargets_;
    CustomVolumeTargetModel customVolumeTargets_;
    PoseTargetModel poseTargets_;
    QString validationMessage_;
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
    QString autoRestartMode_ = QStringLiteral("off");
    QString autoRestartDuration_ = QStringLiteral("00:05:00");
    QString autoRestartAttempts_ = QStringLiteral("1000");
    bool autoRestartGoalEnabled_ = false;
    int autoRestartGoalColumn_ = 0;
    QString autoRestartGoal_;
    bool autoRestartFromFirstValid_ = false;
    // The restart goal as set, for the selected target (nullopt when off);
    // *error says why it can't be used.
    std::optional<RestartGoal> restartGoal(QString *error) const;
    QVariantList sessionOptions_;
    QVariantList cycleRows_;
    QVariantMap liveRow_;
    bool historyHasOlder_ = false;
    bool historyHasNewer_ = false;
    bool historySelectionExplicit_ = false;
    qint64 selectedCycleRestart_ = -1;
    QString selectedSessionDirectory_;
    // The packs and file whose map identifyMap reads ("" when none), and
    // its key being applied (the settings stay as they are).
    QString identifyingMap_;
    bool applyingMapKey_ = false;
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
};

}  // namespace forevertas::app

#endif
