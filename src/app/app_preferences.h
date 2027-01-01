#ifndef FOREVERTAS_APP_APP_PREFERENCES_H
#define FOREVERTAS_APP_APP_PREFERENCES_H

#include "app/improvement_sound.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariant>

#include <optional>

#include <array>

class QThread;

namespace forevertas::app {

enum class GraphicsViewOption : size_t { InGameWireframe, SimplifiedRealCar };

struct GraphicsViewPreference {
    bool enabled = false;
    quint64 revision = 0;
    quint64 externalRevision = 0;
};

// What holds for every tab (docs/TABS.md): where the game is, this
// computer's processor threads and graphics cards and how they batch, the
// sounds, the look and the panels, where results are saved. Kept in the
// app's settings. Each tab's own setup (passes, target, search, physics) is
// in its SetupStore; each TAS's run in its Tas.
class AppPreferences final : public QObject {
    Q_OBJECT

    Q_PROPERTY(QString packsDirectory READ packsDirectory WRITE setPacksDirectory NOTIFY
                       packsDirectoryChanged)
    Q_PROPERTY(QString autoDetectedPacksDirectory READ autoDetectedPacksDirectory NOTIFY
                       autoDetectedPacksDirectoryChanged)
    // Threads every CPU search shares (the tabs searching on the CPU split
    // them equally).
    Q_PROPERTY(QString cpuWorkerCount READ cpuWorkerCount WRITE setCpuWorkerCount NOTIFY
                       cpuWorkerCountChanged)
    // A warning when Worker threads asks for more threads than this computer has.
    Q_PROPERTY(QString cpuWorkerWarning READ cpuWorkerWarning NOTIFY cpuWorkerCountChanged)
    Q_PROPERTY(QString cudaParallelSampleCount READ cudaParallelSampleCount WRITE
                       setCudaParallelSampleCount NOTIFY cudaParallelSampleCountChanged)
    Q_PROPERTY(bool cudaCalibrationEnabled READ cudaCalibrationEnabled WRITE
                       setCudaCalibrationEnabled NOTIFY cudaCalibrationEnabledChanged)
    Q_PROPERTY(QString hipParallelSampleCount READ hipParallelSampleCount WRITE
                       setHipParallelSampleCount NOTIFY hipParallelSampleCountChanged)
    Q_PROPERTY(bool hipCalibrationEnabled READ hipCalibrationEnabled WRITE
                       setHipCalibrationEnabled NOTIFY hipCalibrationEnabledChanged)
    Q_PROPERTY(bool cudaAvailable READ cudaAvailable NOTIFY computeBackendsChanged)
    Q_PROPERTY(QString cudaStatusText READ cudaStatusText NOTIFY computeBackendsChanged)
    Q_PROPERTY(bool hipAvailable READ hipAvailable NOTIFY computeBackendsChanged)
    Q_PROPERTY(QString hipStatusText READ hipStatusText NOTIFY computeBackendsChanged)
    // An NVIDIA and an AMD graphics card: the "GPU" backend, a box per card.
    Q_PROPERTY(bool multipleGpus READ multipleGpus NOTIFY computeBackendsChanged)
    Q_PROPERTY(QString cudaCardName READ cudaCardName NOTIFY computeBackendsChanged)
    Q_PROPERTY(QString hipCardName READ hipCardName NOTIFY computeBackendsChanged)
    // The panels shown compact (smaller text and spacing), by panel id.
    Q_PROPERTY(QStringList compactPanels READ compactPanels NOTIFY compactPanelsChanged)
    // The questions a "Remember my choice" box answers once for all, as
    // Preferences > Questions lists them: each {id, title, choices: [{label,
    // value}]}, "ask" (ask each time) first.
    Q_PROPERTY(QVariantList questions READ questions CONSTANT)
    // goes up at each answer remembered or changed (bindings on answer())
    Q_PROPERTY(int answersRevision READ answersRevision NOTIFY answersChanged)
    // When a sound plays: "off", "first" (each restart's first improvement)
    // or "every" improvement.
    Q_PROPERTY(QString improvementSound READ improvementSound WRITE setImprovementSound NOTIFY
                       improvementSoundChanged)
    Q_PROPERTY(bool drawTargetsThroughBlocks READ drawTargetsThroughBlocks WRITE
                       setDrawTargetsThroughBlocks NOTIFY drawTargetsThroughBlocksChanged)
    // Voice and typed commands: a clear command runs at once (one undo step) instead of showing a card first.
    Q_PROPERTY(bool voiceFeedbackEnabled READ voiceFeedbackEnabled WRITE setVoiceFeedbackEnabled NOTIFY voiceFeedbackEnabledChanged)
    Q_PROPERTY(QString voiceFeedbackNotice READ voiceFeedbackNotice NOTIFY voiceFeedbackNoticeChanged)
    Q_PROPERTY(bool voiceConfirmConsequences READ voiceConfirmConsequences WRITE setVoiceConfirmConsequences NOTIFY voiceConfirmConsequencesChanged)
    Q_PROPERTY(bool voiceRunClearCommands READ voiceRunClearCommands WRITE setVoiceRunClearCommands NOTIFY
                       voiceRunClearCommandsChanged)
    // Graphics: eco mode (viewer/eco_mode.h), In-game only when the race
    // view is set to it; ecoModeNote says why it is on by itself ("" else).
    Q_PROPERTY(bool ecoMode READ ecoMode WRITE setEcoMode NOTIFY ecoModeChanged)
    Q_PROPERTY(QString ecoModeNote READ ecoModeNote NOTIFY ecoModeChanged)
    // Graphics: the runs of the other tabs on the same map, as ghost cars.
    Q_PROPERTY(bool tabGhosts READ tabGhosts WRITE setTabGhosts NOTIFY tabGhostsChanged)
    // The checkpoints' numbers over the race view.
    Q_PROPERTY(bool checkpointNumbers READ checkpointNumbers WRITE setCheckpointNumbers NOTIFY checkpointNumbersChanged)
    Q_PROPERTY(bool texturedWireframe READ texturedWireframe NOTIFY graphicsViewChanged)
    Q_PROPERTY(bool simplifiedGameCar READ simplifiedGameCar NOTIFY graphicsViewChanged)
    Q_PROPERTY(int trajectoryTailMs READ trajectoryTailMs WRITE setTrajectoryTailMs NOTIFY trajectoryTailMsChanged)
    // Panels stay where they are: none dragged elsewhere or floating.
    Q_PROPERTY(bool panelsLocked READ panelsLocked WRITE setPanelsLocked NOTIFY panelsLockedChanged)
    // Space around and between the panels (off: edge to edge, square)
    Q_PROPERTY(bool panelGaps READ panelGaps WRITE setPanelGaps NOTIFY panelGapsChanged)
    // The Wireframe view: the huge sphere around the stadium (Stadium maps), off by default.
    Q_PROPERTY(bool stadiumSphere READ stadiumSphere WRITE setStadiumSphere NOTIFY stadiumSphereChanged)
    // TAS together: the others' runs as cars in the race view.
    Q_PROPERTY(bool togetherCars READ togetherCars WRITE setTogetherCars NOTIFY togetherCarsChanged)
    Q_PROPERTY(bool viewerVisible READ viewerVisible WRITE setViewerVisible NOTIFY viewerVisibleChanged)
    // The list of properties and functions beside conditions and scripts
    // (folded: only its header).
    Q_PROPERTY(bool conditionReferenceShown READ conditionReferenceShown WRITE setConditionReferenceShown NOTIFY
                       conditionReferenceShownChanged)
    // The machine code, the worker command and the groups' invites on screen
    // (hidden: dots, until shown; Copy still copies them).
    Q_PROPERTY(bool codesShown READ codesShown WRITE setCodesShown NOTIFY codesShownChanged)
    Q_PROPERTY(bool targetMouseEditingLocked READ targetMouseEditingLocked WRITE
                       setTargetMouseEditingLocked NOTIFY targetMouseEditingLockedChanged)
    // Where each restart's result is saved (the folder in use) and how its
    // inputs file is named (ResultFileStem's pattern; empty: restart-000001).
    Q_PROPERTY(QString resultsFolder READ resultsFolder NOTIFY resultsSavingChanged)
    Q_PROPERTY(bool resultsFolderChosen READ resultsFolderChosen NOTIFY resultsSavingChanged)
    Q_PROPERTY(QString resultFileName READ resultFileName WRITE setResultFileName NOTIFY
                       resultFileNameChanged)

public:
    static AppPreferences &Instance();
    ~AppPreferences() override;

    QString packsDirectory() const { return packsDirectory_; }
    QString autoDetectedPacksDirectory() const { return autoDetectedPacksDirectory_; }
    QString cpuWorkerCount() const { return cpuWorkerCount_; }
    QString cpuWorkerWarning() const;
    // The thread count, or nullopt when the field is not a valid one.
    std::optional<std::uint32_t> cpuThreads() const;
    QString cudaParallelSampleCount() const { return cudaParallelSampleCount_; }
    QString hipParallelSampleCount() const { return hipParallelSampleCount_; }
    bool cudaCalibrationEnabled() const { return cudaCalibrationEnabled_; }
    bool hipCalibrationEnabled() const { return hipCalibrationEnabled_; }
    bool cudaAvailable() const { return cudaAvailable_; }
    bool hipAvailable() const { return hipAvailable_; }
    QString cudaStatusText() const { return cudaStatusText_; }
    QString hipStatusText() const { return hipStatusText_; }
    bool multipleGpus() const;
    QString cudaCardName() const { return cudaCardName_; }
    QString hipCardName() const { return hipCardName_; }
    QString improvementSound() const { return improvementSound_; }
    bool drawTargetsThroughBlocks() const { return drawTargetsThroughBlocks_; }
    bool voiceFeedbackEnabled() const { return voiceFeedbackEnabled_; }
    QString voiceFeedbackNotice() const { return voiceFeedbackNotice_; }
    void setVoiceFeedbackEnabled(bool enabled);
    Q_INVOKABLE void beginVoiceFeedback();
    // Every row of the feedback log accepted so far is written (for an app that ends without its aboutToQuit).
    static void FlushVoiceFeedback();
    Q_INVOKABLE QString feedbackModuleVersion() const;
    Q_INVOKABLE void recordVoiceFeedback(const QString &source,const QString &engine,const QString &version,
        const QString &transcript,const QString &command,const QString &status,const QString &message,
        const QString &configuredVersion = {});
    Q_INVOKABLE void openVoiceFeedbackFolder();
    Q_INVOKABLE void copyFailedVoiceFeedback();
    Q_INVOKABLE void clearVoiceFeedback();
    bool voiceConfirmConsequences() const { return voiceConfirmConsequences_; }
    bool voiceRunClearCommands() const { return voiceRunClearCommands_; }
    bool ecoMode() const;
    QString ecoModeNote() const;
    bool tabGhosts() const { return tabGhosts_; }
    bool checkpointNumbers() const { return checkpointNumbers_; }
    static constexpr int kMaxTrajectoryTailMs = 120000;
    int trajectoryTailMs() const { return trajectoryTailMs_; }
    GraphicsViewPreference graphicsViewPreference(GraphicsViewOption option) const {
        return graphicsView_[static_cast<size_t>(option)];
    }
    bool texturedWireframe() const { return graphicsViewPreference(GraphicsViewOption::InGameWireframe).enabled; }
    bool simplifiedGameCar() const { return graphicsViewPreference(GraphicsViewOption::SimplifiedRealCar).enabled; }
    bool applyLocalGraphicsView(GraphicsViewOption option, bool expected, bool wanted, quint64 externalRevision);
    bool panelsLocked() const { return panelsLocked_; }
    void setPanelsLocked(bool value);
    bool panelGaps() const { return panelGaps_; }
    void setPanelGaps(bool value);
    bool stadiumSphere() const { return stadiumSphere_; }
    bool togetherCars() const { return togetherCars_; }
    bool viewerVisible() const { return viewerVisible_; }
    bool conditionReferenceShown() const { return conditionReferenceShown_; }
    bool codesShown() const { return codesShown_; }
    bool targetMouseEditingLocked() const { return targetMouseEditingLocked_; }
    QString resultsFolder() const;
    bool resultsFolderChosen() const;
    QString resultFileName() const;

    // Everything read again from the app's settings (they were replaced).
    void reload();
    // Looks for the game's Packs folder once (none set yet); patterns: where
    // to look instead of the usual places (tests).
    void detectPacksDirectory(const QStringList *patterns = nullptr);
    void requestShutdown();
    bool shutdownReady() const;

public slots:
    void setPacksDirectory(const QString &value);
    void setCpuWorkerCount(const QString &value);
    void setCudaParallelSampleCount(const QString &value);
    void setHipParallelSampleCount(const QString &value);
    // The number a search's calibration chose: kept beside calibration's own setting.
    void noteCalibratedSampleCount(bool hip, const QString &value);
    void setCudaCalibrationEnabled(bool value);
    void setHipCalibrationEnabled(bool value);
    void setImprovementSound(const QString &value);
    void setDrawTargetsThroughBlocks(bool value);
    void setVoiceRunClearCommands(bool value);
    void setVoiceConfirmConsequences(bool value);
    void setEcoMode(bool value);
    void setTabGhosts(bool value);
    void setCheckpointNumbers(bool value);
    void setTrajectoryTailMs(int value);
    void setStadiumSphere(bool value);
    void setTogetherCars(bool value);
    void setViewerVisible(bool value);
    void setConditionReferenceShown(bool value);
    void setCodesShown(bool value);
    void setTargetMouseEditingLocked(bool value);
    // "" goes back to the default folder.
    void setResultsFolder(const QString &value);
    void setResultFileName(const QString &value);

    // Both return whether a path was picked.
    Q_INVOKABLE bool browseForPacksDirectory();
    Q_INVOKABLE void applyAutoDetectedPacksDirectory();
    Q_INVOKABLE bool browseForResultsFolder();
    // A text box's height as dragged (its name: what it is remembered as);
    // fallback when never dragged. A height of 0 forgets it.
    Q_INVOKABLE double boxHeight(const QString &box, double fallback) const;
    Q_INVOKABLE void setBoxHeight(const QString &box, double height);
    // The results folder in the system's file manager (made if missing).
    Q_INVOKABLE void openResultsFolder() const;
    // GPU backends again (after a GPU module was installed)
    Q_INVOKABLE void refreshComputeBackends();
    // The improvement sound, now (to hear it).
    Q_INVOKABLE void playImprovementSound();
    QStringList compactPanels() const;
    Q_INVOKABLE void toggleCompactPanel(const QString &panelId);
    // A question's remembered answer: one of its choices, "ask" when none.
    Q_INVOKABLE QString answer(const QString &question) const;
    Q_INVOKABLE void setAnswer(const QString &question, const QString &choice);
    QVariantList questions() const;
    int answersRevision() const { return answersRevision_; }
    // Saved window and panel preferences (panel layout, zoom, glass look).
    Q_INVOKABLE QVariant uiSetting(const QString &key, const QVariant &fallback) const;
    Q_INVOKABLE void setUiSetting(const QString &key, const QVariant &value);
    // Whether the keyboard's letters sit like AZERTY's (for default keys).
    Q_INVOKABLE bool keyboardIsAzerty() const;
    Q_INVOKABLE QString formatCompactNumber(double value) const;
    Q_INVOKABLE QString formatSpeed(double metersPerSecond) const;

signals:
    void uiSettingChanged(const QString &key);
    void packsDirectoryChanged();
    void autoDetectedPacksDirectoryChanged();
    void cpuWorkerCountChanged();
    void cudaParallelSampleCountChanged();
    void hipParallelSampleCountChanged();
    void cudaCalibrationEnabledChanged();
    void hipCalibrationEnabledChanged();
    // a GPU backend came or went (a GPU module was installed)
    void computeBackendsChanged();
    void improvementSoundChanged();
    void answersChanged();
    void compactPanelsChanged();
    void drawTargetsThroughBlocksChanged();
    void voiceRunClearCommandsChanged();
    void voiceFeedbackEnabledChanged();
    void voiceFeedbackNoticeChanged();
    void voiceConfirmConsequencesChanged();
    void ecoModeChanged();
    void tabGhostsChanged();
    void checkpointNumbersChanged();
    void trajectoryTailMsChanged();
    void graphicsViewChanged();
    void panelsLockedChanged();
    void panelGapsChanged();
    void stadiumSphereChanged();
    void togetherCarsChanged();
    void viewerVisibleChanged();
    void conditionReferenceShownChanged();
    void codesShownChanged();
    void targetMouseEditingLockedChanged();
    // the results folder (every TAS and the tabs are saved in the new one)
    void resultsSavingChanged();
    void resultFileNameChanged();
    // Anything a search's validity depends on changed.
    void searchPreferencesChanged();

private:
    AppPreferences();
    void readComputeBackends();
    void publishAutoDetectedPacksDirectory(const QString &detected);
    void clearAutoDetectedPacksDirectory();

    QString packsDirectory_;
    QString autoDetectedPacksDirectory_;
    bool autoDetectionScheduled_ = false;
    QThread *autoDetectionThread_ = nullptr;
    bool shuttingDown_ = false;
    QString cpuWorkerCount_;
    QString cudaParallelSampleCount_;
    QString hipParallelSampleCount_;
    bool cudaCalibrationEnabled_ = true;
    bool hipCalibrationEnabled_ = true;
    bool cudaAvailable_ = false;
    bool hipAvailable_ = false;
    QString cudaStatusText_;
    QString hipStatusText_;
    QString cudaCardName_;
    QString hipCardName_;
    QString improvementSound_ = QStringLiteral("off");
    int answersRevision_ = 0;
    ImprovementSound chime_;
    bool drawTargetsThroughBlocks_ = false;
    bool voiceRunClearCommands_ = false;
    bool voiceFeedbackEnabled_ = false;
    QString voiceFeedbackNotice_;
    void feedbackNotice(const QString &text);
    bool voiceConfirmConsequences_ = false;
    bool tabGhosts_ = false;
    bool checkpointNumbers_ = true;
    int trajectoryTailMs_ = 0;
    std::array<GraphicsViewPreference, 2> graphicsView_{};
    void setGraphicsView(GraphicsViewOption option, bool value, bool external);
    bool panelsLocked_ = false;
    bool panelGaps_ = true;
    bool stadiumSphere_ = false;
    bool togetherCars_ = true;
    bool viewerVisible_ = true;
    bool conditionReferenceShown_ = true;
    bool codesShown_ = false;
    bool targetMouseEditingLocked_ = false;
};

}  // namespace forevertas::app

#endif
