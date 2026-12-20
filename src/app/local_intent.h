#ifndef FOREVERTAS_APP_LOCAL_INTENT_H
#define FOREVERTAS_APP_LOCAL_INTENT_H

#include "app/replay_event_reference.h"
#include "searches/modifier_access.h"

#include <QString>
#include <QStringList>

#include <memory>
#include <optional>

namespace forevertas::app {

struct LocalPassWindowPlan;

// The language front end cannot name an arbitrary QObject, method, file or
// shell command. Both the text field and a local transcript use this grammar.
enum class LocalAction {
    Help, Status, Clock, Inputs, Search, Tabs, JumpTab, NextTab, PreviousTab,
    Play, Pause, Speed, Faster, Slower, Seek, Step, Horizon, AddInput, Start, Stop,
    PassList, PassDisable, PassEnable, PassUndo, Explain, StrategySettings, PassWindow, CurrentBest,
    OpenHistoryCopy, OpenFirstRun, BuildOnBest, CompareFirstPickup,
    Telemetry, Checkpoints, Available, BaseScore, SetStrategy, SetTarget, UseCpu,
    KeepBest, UndoBase, EvaluateBase, DeleteInputsAfter,
    PassSetOne, PassAdd, PassRemove, PassMove, CpuWorkers, HistoryList,
    SelectRun, CopyBest, RestartEvery, RestartsOff, CancelEvaluation, DeleteInputsBetween,
    SetOption, Camera, OpenPicker, PreviewAttempts, AttemptPreviewRead,
    SetupsList, SetupUse, SetupSave, ComparisonPicker, RemoveComparison, PacksPicker,
    UseHistorySetup, DriveStart, DriveStop, ImprovementSound, ShiftInputs, DebugStart, DebugStop,
    TabNew, TabDuplicate, TabClose, CopyRunCode, CopySettingsCode,
    ConditionRead, ConditionClear, RandomizeSeeds, SetBackend,
    TasBranchHere, TasFromStart, TabRename, SetupToTas,
    HistoryKeep, HistoryShareRun, HistoryCopyInputs,
    ShowPanel, HidePanel, HideAllPanels, ResetLayout, TasList, TasOpen, InputsBetween, VideoExport, CueMode,
    HistorySelect, RestartAfterAttempts, RestartOnStall, PassRange, UndoVoiceEdit, RedoVoiceEdit, DeleteInputsAt, ChangeInput, TimeUnit, TogglePreference, NearestCheckpoint, ExamplesAbout, SetupSummary, PassDescribe, TasRename, Whiteboard, DrawingsVisible, Trajectory, PassesAll, OptionsList,
    PassDuplicate, PassReset, TabByName, InputJump, ResultsFolder, RestartGoal, Rewind, JumpBack, ResultsPicker,
    InspectLayout, CompareLines, AttemptAlert, RemoveAttemptAlert, ExportBest, UndoExport
};

enum class LocalEffect { Read, View, Undoable, Review, Create };
enum class LocalPickupReference { Unspecified, LoadedComparisonCar, ClarificationReply };
// Explicit, typed dependency. A resolved replay seek can feed playback, not a search, edit or arbitrary action.
enum class LocalReplayFollowup { None, PlayFromResolvedEvent };

struct PassPredicate {
    ModifierChannel channel = ModifierChannel::Brake;
    ModifierAccess access = ModifierAccess::Writes;
};

struct LocalIntent {
    LocalAction action;
    QString argument;
    int integer = 0;  // e.g. step count, window start ms, delete-after ms, or BrakeWriterExclusion for PassDisable.
    double rate = 0;
    PassPredicate predicate{};
    std::optional<ReplayEventReference> replayEvent{};
    std::optional<int> replayChoice{};  // 1-based position in offered options; 0 is the last one
    std::shared_ptr<const LocalPassWindowPlan> passWindow{};
    // A dependent step: resolve only in this action's newly opened replay.
    // It is not a seek in the active/source tab and is not an arbitrary list.
    std::optional<ReplayEventReference> openedReplaySeek{};
    LocalPickupReference pickupReference=LocalPickupReference::Unspecified;
    LocalReplayFollowup replayFollowup=LocalReplayFollowup::None;
    // SetOption: the spoken value ("true", "12", "1.5 s"); typed against the field at dispatch.
    QString optionValue{};
};

const char *LocalActionId(LocalAction action);
LocalEffect LocalActionEffect(LocalAction action);
// Offline acoustic grammar hints only, never a substitute for parsing.
QStringList LocalVoicePhrases();
// A separately activated read-only acoustic family; keep its vocabulary
// out of the general graph so it cannot bias existing write commands.
QStringList LocalPickupComparisonVoicePhrases();
// Optional acoustic vocabularies, never standalone action triggers.
QStringList LocalOrderedReplayVoicePhrases();
QStringList LocalScopedWindowVoicePhrases();
bool CorroborateReplayPlayback(const QString &ordinary, const QString &focused, const QString &independent);

QStringList LocalExamples(const QString &prefix, int limit = 6);
std::optional<LocalIntent> ParseLocalIntent(const QString &text, QString &problem);
// A strategy (or target) id, name or earlier id of the search registry, or a
// spoken form of one ("brute force", "speed").
bool IsKnownSearchName(bool strategy, const QString &label);
bool NeedsIndependentShortVoice(const LocalIntent &intent);
bool ConfirmShortVoiceIntent(const LocalIntent &chosen, const QString &independent);
// Two acoustic readings must agree on the entire ordered native pair.
// Its canonical text is only an app command, never a repair to typed input.
std::optional<QString> ReconcileSpokenReplayOrder(const QString &restricted, const QString &independent);


}  // namespace forevertas::app

#endif
