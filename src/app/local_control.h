#ifndef FOREVERTAS_APP_LOCAL_CONTROL_H
#define FOREVERTAS_APP_LOCAL_CONTROL_H

#include "app/local_feature_setup.h"

#include "app/local_beam_choices.h"
#include "app/local_intent.h"
#include "app/local_result_export.h"
#include "app/local_plan_ledger.h"
#include "app/local_search_plan.h"
#include "app/local_voice_decision.h"

#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QVariantMap>

#include <functional>
#include <memory>
#include <optional>

namespace forevertas::app {

class EditHistory;
class TabManager;
class TabSession;
class Tas;
struct LocalSpeedSearchSetup;

// In-process only. No listener, polling, shell, or event injection.
// Begin when the field opens (before an utterance, not after decoding it).
// Tickets are single-use, UI-thread-affine, and scoped to one window.
// One pending operation: new input supersedes rather than queues behind it.
struct LocalProgram;

class LocalControl final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QObject* voiceDockLayout READ voiceDockLayout WRITE setVoiceDockLayout)
    Q_PROPERTY(bool voiceDockReady READ voiceDockReady WRITE setVoiceDockReady)
    Q_PROPERTY(bool voiceInGameWireframeReady READ voiceInGameWireframeReady WRITE setVoiceInGameWireframeReady)
    Q_PROPERTY(bool voiceSimplifiedRealCarReady READ voiceSimplifiedRealCarReady WRITE setVoiceSimplifiedRealCarReady)
    Q_PROPERTY(bool canUndoPassEdit READ canUndoPassEdit NOTIFY passUndoChanged)
    Q_PROPERTY(bool historyCopyPending READ historyCopyPending NOTIFY historyCopyPendingChanged)
    Q_PROPERTY(bool firstRunPending READ firstRunPending NOTIFY firstRunPendingChanged)
    Q_PROPERTY(bool openedReplayLoading READ openedReplayLoading NOTIFY openedReplayLoadingChanged)

public:
    using MutationBlocked = std::function<bool()>;
    explicit LocalControl(TabManager &tabs, MutationBlocked blocked = {}, QObject *parent = nullptr);

    bool canUndoPassEdit() const { return undo_.has_value(); }
    bool historyCopyPending() const { return historyCopyPending_; }
    bool firstRunPending() const { return firstRunTicket_ != 0; }
    bool openedReplayLoading() const { return openedReplayWaiting_.has_value(); }
    Q_INVOKABLE void bindHistory(QObject *history);
    Q_INVOKABLE void bindHistoryPanel(QObject *panel);
    // Called only by the explicit button inside the existing native paste dialog.
    Q_INVOKABLE bool stageComparisonDraft(const QString &script, const QString &document);
    // Owned by the application, not invokable by QML or a voice command.
    void beginVoiceStartup() { moduleStarting_=true; }
    quint64 nextVoiceLoad(){return ++moduleLoad_;}
    void finishVoiceStartup(quint64 generation,bool usable);
    Q_INVOKABLE QString begin();
    // Read-only grounded arbitration of a single recognizer's genuine beam.
    // Does not consume the ticket, preview, switch tabs, or mutate the app.
    Q_INVOKABLE QVariantMap resolveSpeechAlternatives(const QString &ticket,const QVariantList &alternatives,const QString &witness) const;
    Q_INVOKABLE QVariantMap offerSpeechAlternatives(const QString &ticket,const QVariantList &alternatives,const QString &witness,bool permitNavigation);
    Q_INVOKABLE QString beginAlternativeReply(const QString &offer);
    Q_INVOKABLE QVariantMap answerNativeAlternative(const QString &offer,const QString &reply,const QString &words,bool guided=false);
    Q_INVOKABLE QVariantMap answerAlternativeFinal(const QString &offer,const QString &reply,const QString &words,
                                                  const QVariantList &readings,double confidence,bool nativeFinal,bool guided=false);
    // A spoken final with the recognizer's readings ([0] = the final, {text, score}): the voice module
    // decides (run, card, proposal, or why not) and this does it. Consumes the ticket when something runs.
    Q_INVOKABLE QVariantMap speakFinal(const QString &ticket,const QString &text,const QVariantList &readings,double confidence,
                                       bool nativeFinal,bool stable,bool guidePasses);
    Q_INVOKABLE QVariantMap answerAlternative(const QString &offer,const QString &reply,const QString &words,double confidence,bool guided=false);
    Q_INVOKABLE QVariantMap clickAlternative(const QString &offer,int index,bool guided=false);
    Q_INVOKABLE QStringList suggest(const QString &partial) const;
    Q_INVOKABLE QVariantMap submitPresented(const QString &ticket,const QString &text);
    Q_INVOKABLE QVariantMap submit(const QString &ticket, const QString &text);
    // Called only on a final, released utterance with command mode selected.
    Q_INVOKABLE QVariantMap submitSpeech(const QString &ticket, const QString &text, double confidence);
    // Guided execution never writes before the visible input sequence.
    // Each admitted row is provisional until the exact plan is committed.
    Q_INVOKABLE QVariantMap stageSpeech(const QString &ticket, const QString &text, double confidence);
    Q_INVOKABLE QVariantMap previewSpeechPrefix(const QString &ticket, const QString &stable);
    Q_INVOKABLE bool previewCurrent(const QString &ticket) const;
    Q_INVOKABLE bool visitCheckpoint(const QString &ticket);
    Q_INVOKABLE QVariantMap finishGuided(const QString &ticket);
    Q_INVOKABLE QVariantMap visitGuidedPass(const QString &ticket, int number, const QString &id);
    Q_INVOKABLE bool visitGuidedWindowNavigation(const QString &ticket);
    Q_INVOKABLE bool visitGuidedReplaySequence(const QString &ticket, bool playControl);
    Q_INVOKABLE bool visitGuidedBuildOnBest(const QString &ticket, const QString &strategyId, bool before);
    Q_INVOKABLE bool markGuidedArrival(const QString &ticket,const QString &command,int paintedFrame);
    Q_INVOKABLE bool guidedCurrent(const QString &ticket) const;
    Q_INVOKABLE void watchGuidedInput(QObject *window);
    // Only the explicit review gesture calls confirm. A transcript cannot do so.
    Q_INVOKABLE QVariantMap confirm(const QString &ticket);
    Q_INVOKABLE void cancel();
    // The window's answer to a uiAction it carried out (called from the handler).
    Q_INVOKABLE void reportUiAction(bool done) { uiResult_ = done; }
    QObject *voiceDockLayout() const;
    void setVoiceDockLayout(QObject *layout);
    bool voiceDockReady() const { return voiceDockReady_; }
    void setVoiceDockReady(bool ready) { voiceDockReady_ = ready; }
    bool voiceInGameWireframeReady() const { return graphicsView_->ingameWireframeReady; }
    bool voiceSimplifiedRealCarReady() const { return graphicsView_->simplifiedRealCarReady; }
    void setVoiceInGameWireframeReady(bool ready);
    void setVoiceSimplifiedRealCarReady(bool ready);

signals:
    void startupCommandFinished(const QString &ticket,const QVariantMap &outcome);
    void passUndoChanged();
    void guidedInterrupted(const QString &ticket);
    void historyCopyPendingChanged();
    void historyCopyFinished(const QVariantMap &result);
    void historyListingFinished(const QVariantMap &result);
    void firstRunPendingChanged();
    void firstRunFinished(const QVariantMap &result);
    void openedReplayLoadingChanged();
    // A checked request the window carries out with the same code as its own
    // control (viewer.camera's car focus, replay.open_picker's dialog).
    void uiAction(const QString &id, const QVariantMap &data);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    struct PassUndo {
        QPointer<TabSession> tab;
        quint64 revision;
        quint64 searchSerial;
        QVariantList before;
        QVariantList affected;
    };
    void clearPassUndo();
    struct ViewPreview {
        PlanCheckpoint checkpoint;
        qint64 timeMs = 0;
        qint64 priorTick = 0;
        qint64 ownedTick = 0;
        bool priorPlaying = false;
        bool moved = false;
    };
    struct OpenedReplayContext {
        QVariantMap receipt;
        QByteArray scriptHash;
        ReplayEventIdentity replay;
        quint64 previewSerial=0;
    };
    struct Request {
        QString ticket;
        QElapsedTimer age;
        QPointer<TabSession> tab;
        QPointer<Tas> tas;
        int revision = -1;
        QString map;
        QString run;
        QVariantMap setup;
        QString devices;
        QStringList resolved;
        quint64 searchSerial = 0;
        quint64 setupRevision = 0;
        std::optional<quint64> settledComparison;
        qint64 comparisonOffset = 0;
        int trajectoryTail = 0;
        quint64 graphicsViewRevision = 0;
        quint64 graphicsScenario = 0;
        std::array<GraphicsViewPreference, 2> graphicsPreferences{};
        QPointer<DockLayoutModel> voiceDock;
        int voiceDockRevision = -1;
        bool voiceDockReady = false;
        QString comparisonDocument;
        std::optional<LocalIntent> review;
        // Registry commands: the exact preview and value that were reviewed.
        QString reviewed;
        std::optional<LocalIntent> guided;
        std::shared_ptr<LocalProgram> guidedProgram;
        bool wholeGuide=false, runClearAfterGuide=false, genericGuide=false, confirmPlan=false, confirmProgram=false, paintedArrival=false;
        std::optional<ReplayEventResolution> replaySelection;
        LocalReplayFollowup replayFollowup = LocalReplayFollowup::None;
        std::optional<LocalPlanLedger> replaySequence;
        bool playControlReached = false;
        std::optional<OpenedReplayContext> openedReplay;
        std::optional<ViewPreview> preview;
        std::optional<LocalSearchPrefix> prefix;
        bool previewWindowsOk = false;
        std::shared_ptr<LocalSpeedSearchSetup> composed;
        QElapsedTimer guideAge;
        QVariantList guidedRows;
        qsizetype visitedRows = 0;
    };

    struct ComparisonSource { QString id, kind, name, script; };
    QList<ComparisonSource> comparisonSources(const QString &document, bool completing = false, const QString &wanted = {}) const;
    std::optional<ComparisonSource> resolveComparisonSource(const Request &request, const QJsonObject &args,
                                                            bool completing = false) const;
    QVariantMap runComparisonSource(Request request, const QJsonObject &args);
    QString comparisonDraft_, comparisonDraftDocument_, comparisonDraftNonce_;
    QPointer<TabSession> comparisonDraftTab_;
    Request requestFor(TabSession &tab);
    bool valid(const Request &request) const;
    bool openedReplayCurrent(const Request &request) const;
    QVariantMap continueOpenedReplay(Request request, const ReplayEventReference &reference, bool guide,
                                    std::optional<ReplayEventResolution> chosen={});
    void abandonOpenedReplay(const QVariantMap &receipt);
    void setOpenedReplayWaiting(std::optional<QVariantMap> receipt);
    bool scopedView(const Request &request) const;
    LocalPlanObservation observeReplaySequence(const Request &request) const;
    bool seekReplaySequence(Request &request);
    QVariantMap playReplaySequence(Request &request);
    void cancelReplaySequence(Request &request);
    bool validGuided(const Request &request) const;
    void restorePreview(const Request &request);
    bool movePreview(Request &request);
    void forgetPrefix(Request &request);
    QVariantMap prepareComposed(Request request, const LocalSearchPlan &plan, bool guided);
    QVariantMap commitComposed(Request &request);
    // Not `approved`: a program with a change returns its card once it is known to be possible, and writes nothing.
    QVariantMap runProgram(Request request, const LocalProgram &program, bool approved);
    QVariantMap programCard(Request request, const LocalProgram &program, LocalAction action);
    // One command of a program, on the tab shown now, applied exactly as it was prepared (no card in between:
    // the program was approved as a whole). `spoken`: the program's request, with what it pinned when it began.
    // `apply` false: only prepares it, to learn whether it is possible.
    QVariantMap runProgramCommand(const Request &spoken, const LocalIntent &command, bool apply = true);
    std::optional<LocalFeatureEdit> stageFeatureSetup(const Request &request, LocalFeatureSetup kind,
                                                     const QJsonObject &args, QString &problem) const;
    QVariantMap runFeatureSetup(Request request, LocalFeatureSetup kind, const QJsonObject &args);
    QVariantMap programConsentOrRun(Request request,const LocalProgram &program);
    QVariantMap planConsentOrCommit(Request &request);
    QVariantMap finishGuidedChecked(const QString &ticket);
    QVariantMap prepare(Request request, const LocalIntent &intent, QVariantMap data, QVariantList rows = {});
    QVariantMap speech(const QString &ticket, const QString &text, double confidence, bool guidePasses,bool nativeFinal=false,bool stable=false);
    QVariantMap choiceResponse(const QString &offer,const QString &reply,const QString &words,double confidence,
                               bool nativeFinal,bool guided=false,const QVariantList &readings={});
    QVariantMap dispatch(Request request, const LocalIntent &intent, bool confirmed, bool guidePasses = false);
    QVariantMap openHistoryCopy(Request request, const LocalIntent &intent, bool guide);
    QVariantMap compareFirstPickup(Request request,const LocalIntent &intent,std::optional<Request> offered);
    QVariantMap editBuildOnBest(Request request, const LocalIntent &intent, bool guide);
    void setHistoryCopyPending(bool pending);
    QVariantMap openFirstRun(Request request, const LocalIntent &intent, bool guide);
    bool guideSourceSafe(const Request &request) const;
    void setFirstRunTicket(quint64 ticket);
    struct PendingListing {
        Request request;
        QString mapKey;
        QString group;
    };
    void finishHistoryListing(bool timedOut);
    std::optional<PendingListing> listing_;
    struct ExportReceipt {
        QPointer<TabSession> tab;
        QPointer<Tas> tas;
        LocalResultExport file;
    };
    std::optional<ExportReceipt> lastExport_;
    quint64 serial_ = 0;
    quint64 replayOwnership_ = 0;
    bool dispatching_ = false;
    // Edit gestures the running program holds itself (0 or 1): its own command may edit inside them.
    int ownedGesture_ = 0;
    // The last key release in the watched window: X11 sends a held key as releases and presses.
    int releasedKey_ = 0;
    quint32 releasedScan_ = 0;
    quint64 releasedStamp_ = 0;
    bool heldKeyRepeat(const QEvent *event);
    TabManager &tabs_;
    QPointer<EditHistory> history_;
    std::optional<bool> uiResult_;
    QPointer<QObject> watchedWindow_;
    QPointer<DockLayoutModel> voiceDock_;
    bool voiceDockReady_ = false;
    const std::shared_ptr<LocalFeatureGraphicsView> graphicsView_ = std::make_shared<LocalFeatureGraphicsView>();
    QPointer<QObject> historyPanel_;
    quint64 historyCopyGeneration_ = 0;
    bool historyCopyPending_ = false;
    std::optional<QVariantMap> openedReplayWaiting_;
    quint64 firstRunTicket_ = 0;
    quint64 firstRunGeneration_ = 0;
    QMetaObject::Connection historyChanged_;
    std::optional<PassUndo> undo_;
    MutationBlocked blocked_;
    struct SpeechChoiceReview {QString id,origin,reply;QElapsedTimer age,replyAge;QList<BeamChoice> choices;bool allowDefault=false;};
    bool freshChoice(const QString &offer) const;
    std::optional<LocalIntent> bindSpeechCandidate(const Request&,const LocalIntent&) const;
    std::optional<SpeechChoiceReview> choiceReview_;
    std::optional<QJsonObject> askReadings(const QString &ticket,const QVariantList &rows,const QString &witness,
                                           bool permitNavigation,bool rankOnly,QString *error) const;
    QVariantMap readingsResult(const QJsonObject &answer) const;
    QVariantMap presentChoices(const QString &ticket,const QJsonObject &answer);
    // The voice request's context: pending_choice while an offered replay or comparison choice is still fresh.
    QJsonObject voiceContext() const;
    void recordVoiceEdit(const QPointer<TabSession> &tab, quint64 stepsBefore, const QString &what);
    QVariantMap followSpeech(const QString &ticket,const QString &text,const LocalVoiceDecision &decision,bool guidePasses,
                             bool applyClear = false);

    bool moduleStarting_=false; quint64 moduleLoad_=0;
    struct HeldFinal {QString ticket;std::function<QVariantMap()> resume;};
    std::optional<HeldFinal> heldFinal_;
    QVariantMap holdFinal(QString ticket,const char *source,std::function<QVariantMap()> resume);
    std::optional<Request> active_;
    std::optional<Request> replayChoice_;
    std::optional<Request> comparisonChoice_;
};

}  // namespace forevertas::app

#endif
