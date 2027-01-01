#include "local_semantic_program.h"
#include "local_language.h"
#include "local_catalog_language.h"
#include "local_number_normalizer.h"
#include <QHash>
#include "app/local_intent.h"
#include "app/local_frames.h"
#include "app/local_program.h"
#include <QSet>
#include "searches/algorithm_registry.h"
#include "app/local_help_words.inc" // ids only (header constants)
#include "app/local_pass_subset_intent.h"
#include "app/local_pass_window.h"

#include "mutations/input_event_formatter.h"
#include "searches/search_runner.h"
#include "viewer/go_to.h"

#include <QHash>
#include <QRegularExpression>

#include <array>
#include <cmath>

namespace forevertas::app {
namespace {

using A = LocalAction;
using E = LocalEffect;
struct Spec {
    A action;
    E effect;
    const char *id;
    const char *example;
    // Exact standalone utterances. Parameter parsers below match complete
    // utterances too; completion suggestions are deliberately not actions.
    const char *phrases;
};

constexpr Spec kCommands[]{
    {A::Status, E::Read, "app.status", "status", "status|what is happening|what's happening|what is my status|show status"},
    {A::Clock, E::Read, "viewer.clock", "where am I?", "time|what time is it|what tick am i on|where am i|current tick|current time"},
    {A::Seek, E::View, "viewer.seek", "go at checkpoint time", ""},
    {A::Speed, E::View, "viewer.speed", "speed 0.5x", ""},
    {A::PassDisable, E::Undoable, "passes.disable", "disable all passes that modify brake inputs", ""},
    {A::PassList, E::Read, "passes.list", "list passes that read steering inputs", ""},
    {A::PassEnable, E::Undoable, "passes.enable", "enable all passes that modify acceleration inputs", ""},
    {A::PassWindow, E::Undoable, "passes.set_window", "set input modification window from half a second until the next checkpoint", ""},
    {A::PassUndo, E::Undoable, "passes.undo", "undo last pass edit", "undo last pass edit|undo the last pass edit"},
    {A::Explain, E::Read, "app.explain", "explain adaptive escalation", ""},
    {A::Inputs, E::Read, "tas.inputs", "show inputs", "inputs|show inputs|check inputs|check my inputs|show base inputs|is my script valid"},
    {A::Search, E::Read, "search.status", "search status", "search status|how many attempts|is my search running|why can't i start|why can't i start a search|show search settings"},
    {A::StrategySettings, E::Read, "search.strategy_settings", "show strategy settings",
     "show strategy settings|show the active strategy settings|show active strategy settings|"
     "show the active strategy's settings|what are the active strategy settings|show the selected strategy settings"},
    {A::CurrentBest, E::Read, "search.current_best", "show current best result",
     "show current best result|show the current best result|what is the current best result|"
     "what is the current search's best result|show the current search best result"},
    {A::OpenHistoryCopy, E::Create, "history.open_copy", "open the selected history result in a new tab",
     "open the selected history result in a new tab|open the selected result in a new tab|"
     "open the selected saved result in a new tab|open selected history result in a new tab|"
     "open the selected completed history result in a new tab|open the selected completed result in a new tab|"
     "copy the selected history result to a new tab|make a new tas from the selected history result"},
    {A::OpenFirstRun, E::Create, "guide.open_first", "open the guided first run",
     "open the guided first run|open guided first run|start the guided first run|show me the guided first run|"
     "open the guided a12 run|show me the guided a12 run|open the guided a twelve run|show me the guided a twelve run"},
    {A::BuildOnBest, E::Undoable, "search.set_build_on_best", "turn on build on best",
     "turn on build on best|turn off build on best|enable build on best|disable build on best|"
     "turn on build on best for the active strategy|turn off build on best for the active strategy|"
     "enable build on each new best|disable build on each new best|"
     "turn on build on each new best|turn off build on each new best"},
    {A::CompareFirstPickup, E::Read, "history.compare_first_pickup",
     "compare the selected history run with the comparison car at the first checkpoint", ""},
    {A::Telemetry, E::Read, "viewer.telemetry", "show car state",
     "show car state|show the car state|what is my speed|show telemetry"},
    {A::Checkpoints, E::Read, "map.checkpoints", "list checkpoints",
     "list checkpoints|list the checkpoints|how many checkpoints|show checkpoints"},
    {A::Available, E::Read, "app.available", "what can i do here",
     "what can i do here|what can i say here|what works here"},
    {A::BaseScore, E::Read, "search.base_score", "show base score",
     "show base score|show the base score|what is the base score"},
    {A::SetStrategy, E::Review, "search.set_strategy", "set strategy to tree search", ""},
    {A::SetTarget, E::Review, "search.set_target", "set target to velocity", ""},
    {A::UseCpu, E::Review, "search.use_cpu", "search on the cpu only",
     "search on the cpu only|use the cpu only|use only the cpu"},
    {A::KeepBest, E::Review, "tas.keep_best", "keep the current best",
     "keep the current best|keep current best|use the current best as base"},
    {A::UndoBase, E::Review, "tas.undo_base", "undo the last base change",
     "undo the last base change|undo last base change"},
    {A::EvaluateBase, E::Review, "search.evaluate_base", "evaluate the base",
     "evaluate the base|evaluate base"},
    {A::DeleteInputsAfter, E::Review, "tas.delete_inputs_after", "delete all inputs after 5 seconds", ""},
    {A::HistoryList, E::Read, "history.list", "list saved results",
     "list saved results|list history|show history|how many saved results"},
    {A::PassSetOne, E::Review, "passes.set_one", "disable pass 2", ""},
    {A::PassAdd, E::Review, "passes.add", "add a random steering pass", ""},
    {A::PassRemove, E::Review, "passes.remove", "remove pass 2", ""},
    {A::PassMove, E::Review, "passes.move", "move pass 2 to position 1", ""},
    {A::CpuWorkers, E::Review, "settings.cpu_workers", "use 4 cpu workers", ""},
    {A::SelectRun, E::View, "viewer.select_run", "show the base run", ""},
    {A::CopyBest, E::View, "results.copy_best", "copy the best inputs",
     "copy the best inputs|copy the current best inputs|copy best inputs"},
    {A::RestartEvery, E::Review, "search.restart_every", "restart the search every 5 minutes", ""},
    {A::RestartsOff, E::Review, "search.restarts_off", "turn off automatic restarts",
     "turn off automatic restarts|turn off auto restart|disable automatic restarts|no automatic restarts"},
    {A::CancelEvaluation, E::Review, "search.cancel_evaluation", "cancel the base evaluation",
     "cancel the base evaluation|cancel base evaluation|stop the base evaluation"},
    {A::DeleteInputsBetween, E::Review, "tas.delete_inputs_between", "delete inputs between 1 and 2 seconds", ""},
    {A::SetOption, E::Review, "search.set_option", "set strategy option build on each new best to off", ""},
    {A::Camera, E::View, "viewer.camera", "far camera",
     "far camera|near camera|internal camera|use the far camera|use the near camera|use the internal camera|"
     "switch to the far camera|switch to the near camera|switch to the internal camera"},
    {A::OpenPicker, E::View, "replay.open_picker", "open a map or replay",
     "open a map or replay|open a replay|open a map|open map or replay"},
    {A::PreviewAttempts, E::View, "analysis.preview_attempts", "turn on attempt preview",
     "turn on attempt preview|turn off attempt preview|preview attempts|stop previewing attempts"},
    {A::AttemptPreviewRead, E::Read, "analysis.attempt_preview", "show attempt preview",
     "show attempt preview|show the attempt preview|what does the attempt preview say"},
    {A::SetupsList, E::Read, "setups.list", "list setups", "list setups|list my setups|show setups|which setups are there"},
    {A::SetupUse, E::Review, "setups.use", "use the speed setup", ""},
    {A::SetupSave, E::Review, "setups.save", "save this setup as my speed setup", ""},
    {A::ComparisonPicker, E::View, "replay.compare_picker", "compare with a replay",
     "compare with a replay|load a comparison car|add a comparison car"},
    {A::RemoveComparison, E::View, "replay.remove_comparison", "remove the comparison car",
     "remove the comparison car|remove comparison car|hide the comparison car"},
    {A::PacksPicker, E::View, "settings.packs_picker", "set the packs folder",
     "set the packs folder|choose the packs folder|set packs folder"},
    {A::UseHistorySetup, E::Review, "history.use_setup", "use the setup of the selected history result",
     "use the setup of the selected history result|use the selected history result's setup|use the selected result's setup"},
    {A::DriveStart, E::View, "viewer.drive_start", "start driving", "start driving|take over|drive it myself"},
    {A::DriveStop, E::View, "viewer.drive_stop", "stop driving", "stop driving|stop manual driving|end the drive"},
    {A::ImprovementSound, E::Review, "settings.improvement_sound", "play a sound on every improvement",
     "play a sound on every improvement|play a sound on the first improvement|turn off the improvement sound|"
     "tell me when the search improves|beep when it improves|no improvement sound"},
    {A::ShiftInputs, E::Review, "tas.shift_inputs_after", "shift inputs after 2 seconds by 0.1 seconds", ""},
    // ("debugger" is not in the recognizer's vocabulary; "debug" is.)
    {A::DebugStart, E::View, "analysis.debug_start", "start debugging",
     "start debugging|debug this tick|open the simulation debugger|start the simulation debugger"},
    {A::DebugStop, E::View, "analysis.debug_stop", "stop debugging",
     "stop debugging|close the simulation debugger|stop the simulation debugger"},
    {A::TabNew, E::View, "tabs.new", "open a new tab", "open a new tab|new tab|add a tab"},
    {A::TabDuplicate, E::View, "tabs.duplicate", "duplicate this tab", "duplicate this tab|duplicate the tab|copy this tab"},
    {A::TabClose, E::Review, "tabs.close", "close this tab", "close this tab|close the tab|close the current tab"},
    {A::CopyRunCode, E::View, "results.copy_run_code", "copy the run code",
     "copy the run code|share the run|copy the best run code|share this run"},
    {A::CopySettingsCode, E::View, "setups.copy_code", "copy the settings code",
     "copy the settings code|share the settings|copy the setup code"},
    {A::ConditionRead, E::Read, "search.condition", "show the condition",
     "show the condition|show the conditions|what is the condition|show the search condition"},
    {A::ConditionClear, E::Review, "search.clear_condition", "clear the condition",
     "clear the condition|clear the conditions|remove the condition|remove all conditions"},
    {A::RandomizeSeeds, E::Review, "search.randomize_seeds", "randomize seeds on start",
     "randomize seeds on start|turn on random seeds|turn off random seeds|keep the same seeds|use fixed seeds"},
    {A::SetBackend, E::Review, "search.set_backend", "use the optimized cpu simulation", ""},
    {A::TasBranchHere, E::Review, "tas.branch_here", "branch a new tas here",
     "branch a new tas here|make a new tas with the inputs up to here|branch here|new tas from here"},
    {A::TasFromStart, E::Review, "tas.new_from_start", "make a new tas from the start",
     "make a new tas from the start|new tas from the start of the map|start a new tas"},
    {A::TabRename, E::Review, "tabs.rename", "rename this tab to speed test", ""},
    {A::SetupToTas, E::Review, "tas.save_setup", "save the setup to the tas",
     "save the setup to the tas|save this setup to the tas|keep this setup with the tas"},
    {A::HistoryKeep, E::Review, "history.keep_selected", "make the selected history result the base",
     "make the selected history result the base|keep the selected history result|use the selected history result as the base"},
    {A::HistoryShareRun, E::View, "history.share_run", "share the selected history run",
     "share the selected history run|copy the selected history run code"},
    {A::HistoryCopyInputs, E::View, "history.copy_inputs", "copy the selected history inputs",
     "copy the selected history inputs|copy the inputs of the selected history result"},
    {A::ShowPanel, E::View, "app.show_panel", "show the history panel", ""},
    {A::HidePanel, E::View, "app.hide_panel", "close the history panel", ""},
    {A::HideAllPanels, E::View, "app.hide_all_panels", "hide all panels",
     "hide all panels|show all panels|hide the panels|show the panels"},
    {A::ResetLayout, E::Review, "app.reset_layout", "reset the layout", "reset the layout|reset layout|reset the panels"},
    // ("tases" is not in the recognizer's vocabulary.)
    {A::TasList, E::Read, "tas.list", "list every tas",
     "list every tas|list each tas|which tas are on this map|list the tas on this map"},
    {A::TasOpen, E::Review, "tas.open", "open tas 2", ""},
    {A::InputsBetween, E::Read, "tas.inputs_between", "show inputs from 5 to 6 seconds", ""},
    {A::VideoExport, E::View, "results.video_export", "export a video",
     "export a video|export the video|make a video|record a video of this run"},
    {A::CueMode, E::View, "settings.cue_mode", "use still highlights",
     "use the guided cursor|use still highlights|turn off cues|turn off the cues|turn on the guided cursor"},
    {A::HistorySelect, E::View, "history.select", "select history result 1", ""},
    {A::RestartAfterAttempts, E::Review, "search.restart_after_attempts", "restart the search after 1000 attempts", ""},
    {A::RestartOnStall, E::Review, "search.restart_on_stall", "restart the search after 2 minutes without improvement", ""},
    {A::PassRange, E::Review, "passes.set_range", "disable passes 2 to 3", ""},
    {A::UndoVoiceEdit, E::Undoable, "app.undo_voice_edit", "undo that",
     "undo that|undo the last voice change|undo my last voice edit|take that back"},
    {A::RedoVoiceEdit, E::Undoable, "app.redo_voice_edit", "redo that", "redo that|redo the last voice change"},
    {A::DeleteInputsAt, E::Review, "tas.delete_inputs_at", "delete the inputs at 1.2 seconds", ""},
    {A::ChangeInput, E::Review, "tas.change_input", "change the steer at 1.2 seconds to 20000", ""},
    {A::TimeUnit, E::View, "settings.time_unit", "show times in seconds",
     "show times in seconds|show times in milliseconds|show times as a clock|show times in minutes and seconds"},
    {A::TogglePreference, E::View, "settings.toggle", "turn on eco mode", ""},
    {A::NearestCheckpoint, E::Read, "map.nearest_checkpoint", "how far is the nearest checkpoint",
     "how far is the nearest checkpoint|where is the nearest checkpoint|how far is the finish|where is the finish"},
    {A::ExamplesAbout, E::Read, "app.examples_about", "what can i say about passes", ""},
    {A::SetupSummary, E::Read, "search.setup_summary", "summarize the setup",
     "summarize the setup|summarize the search setup|what is the setup|describe the setup"},
    {A::PassDescribe, E::Read, "passes.describe", "describe pass 1", ""},
    {A::TasRename, E::Review, "tas.rename", "rename the tas to speed test", ""},
    {A::Whiteboard, E::View, "map.whiteboard", "start drawing",
     "start drawing|stop drawing"},
    {A::DrawingsVisible, E::View, "map.drawings_visible", "hide the drawings",
     "hide the drawings|show the drawings"},
    // Spoken as "trajectory on/off": "show/hide the trajectory" hints lowered
    // a long scoped window sequence below the action threshold. Typed, both work.
    {A::Trajectory, E::View, "viewer.trajectory", "trajectory on", "trajectory on|trajectory off"},
    {A::PassesAll, E::Read, "passes.list_all", "list the passes", "list the passes|list all passes|which passes are there"},
    {A::OptionsList, E::Read, "search.list_options", "which strategies are there",
     "which strategies are there|which targets are there|which pass types are there"},
    // Typed-only so far (no hint phrases): free phrasing is for the planned model.
    {A::PassDuplicate, E::Review, "passes.duplicate", "duplicate pass 1", ""},
    {A::PassReset, E::Review, "passes.reset", "reset pass 1 to its defaults", ""},
    {A::TabByName, E::View, "tabs.focus_name", "switch to the speed test tab", ""},
    {A::InputJump, E::View, "viewer.input_jump", "go to the next input", ""},
    {A::ResultsFolder, E::Read, "results.folder", "where are results saved", ""},
    {A::RestartGoal, E::Review, "search.restart_on_goal", "restart when the best reaches 12.5", ""},
    {A::JumpBack, E::View, "viewer.back", "go back in time", "navigation back|go back in time|go back|back to where i was"},
    {A::Rewind, E::View, "viewer.rewind", "rewind 2 seconds", ""},
    // No hint phrases: as hints they dropped "where are results saved" to 0.66.
    {A::ResultsPicker, E::View, "settings.results_picker", "choose the results folder", ""},
    {A::ExportBest, E::Review, "results.export", "export the best inputs as finish run", ""},
    {A::UndoExport, E::Review, "results.undo_export", "undo the last export",
     "undo the last export|undo my last export|undo last export"},
    {A::AttemptAlert, E::Review, "notifications.existing_job", "ping me at 5000 attempts", ""},
    {A::RemoveAttemptAlert, E::Review, "notifications.cancel_existing", "remove my attempt alert",
     "remove my attempt alert|cancel my attempt alert|remove the attempt alert"},
    {A::InspectLayout, E::Read, "map.inspect_layout", "show the map layout",
     "show the map layout|show map layout|describe the map layout|how long is the driven line"},
    {A::CompareLines, E::Read, "analysis.compare_lines", "compare all splits with the comparison car",
     "compare all splits with the comparison car|compare all checkpoints with the comparison car|compare my line with the comparison car"},
    {A::Tabs, E::Read, "tabs.list", "list tabs", "tabs|list tabs|show tabs|how many tabs"},
    {A::JumpTab, E::View, "tabs.focus", "switch to tab 2", ""},
    {A::NextTab, E::View, "tabs.next", "next tab", "next tab|go to next tab|switch to next tab"},
    {A::PreviousTab, E::View, "tabs.previous", "previous tab", "previous tab|prev tab|go to previous tab|switch to previous tab"},
    {A::Play, E::View, "viewer.play", "play", "play|resume|play replay|play the replay|resume playback|playback"},
    {A::Pause, E::View, "viewer.pause", "pause", "pause|pause replay|pause the replay|pause playback"},
    {A::Faster, E::View, "viewer.faster", "faster", "faster|speed up|speed it up"},
    {A::Slower, E::View, "viewer.slower", "slower", "slower|slow down|slow it down"},
    {A::Step, E::View, "viewer.step", "step back 3 ticks", "step|step forward|next tick|step back|previous tick"},
    {A::Horizon, E::Review, "search.horizon", "set search end to 12.5s", ""},
    {A::AddInput, E::Review, "tas.add_input", "press left at 1.20", ""},
    {A::Start, E::Review, "search.start", "start search", "start search|start the search|run search|start a search"},
    {A::Stop, E::Review, "search.stop", "stop search", "stop search|stop the search|stop searching"},
    {A::Help, E::Read, "app.help", "help", "help|commands|list commands|what can i say|what can you do"}
};

const Spec &Describe(A action) {
    for (const Spec &spec : kCommands)
        if (spec.action == action) return spec;
    Q_UNREACHABLE();
}

const QStringList &SmallWords() {
    static const QStringList words{QStringLiteral("zero"), QStringLiteral("one"), QStringLiteral("two"),
        QStringLiteral("three"), QStringLiteral("four"), QStringLiteral("five"), QStringLiteral("six"),
        QStringLiteral("seven"), QStringLiteral("eight"), QStringLiteral("nine"), QStringLiteral("ten"),
        QStringLiteral("eleven"), QStringLiteral("twelve"), QStringLiteral("thirteen"), QStringLiteral("fourteen"),
        QStringLiteral("fifteen"), QStringLiteral("sixteen"), QStringLiteral("seventeen"), QStringLiteral("eighteen"),
        QStringLiteral("nineteen")};
    return words;
}
const QStringList &TensWords() {
    static const QStringList words{QStringLiteral("twenty"), QStringLiteral("thirty"), QStringLiteral("forty"),
        QStringLiteral("fifty"), QStringLiteral("sixty"), QStringLiteral("seventy"), QStringLiteral("eighty"),
        QStringLiteral("ninety")};
    return words;
}

std::optional<int> UnderHundred(const QStringList &parts) {
    if (parts.size() == 1) {
        const auto n = SmallWords().indexOf(parts.first());
        if (n >= 0) return static_cast<int>(n);
    }
    if (parts.empty() || parts.size() > 2) return {};
    const auto tens = TensWords().indexOf(parts.first());
    if (tens < 0) return {};
    const auto unit = parts.size() == 2 ? SmallWords().indexOf(parts.last()) : 0;
    if (unit < (parts.size() == 2 ? 1 : 0) || unit > 9) return {};
    return (static_cast<int>(tens) + 2) * 10 + static_cast<int>(unit);
}

std::optional<int> UnderThousand(QStringList parts) {
    if (parts.size() < 2 || parts[1] != QLatin1String("hundred")) return UnderHundred(parts);
    const auto hundred = SmallWords().indexOf(parts.takeFirst());
    if (hundred < 1 || hundred > 9) return {};
    parts.removeFirst();
    if (parts.empty()) return static_cast<int>(hundred) * 100;
    if (parts.first() == QLatin1String("and")) parts.removeFirst();
    const auto rest = UnderHundred(parts);
    if (!rest || *rest == 0) return {};
    return static_cast<int>(hundred) * 100 + *rest;
}

QString SpokenNumber(QString value) {
    auto words = value.simplified().replace(u'-', u' ').split(u' ', Qt::SkipEmptyParts);
    const auto thousand = words.indexOf(QStringLiteral("thousand"));
    if (thousand < 0) {
        const auto number = UnderThousand(words);
        return number ? QString::number(*number) : value;
    }
    const auto leading = UnderHundred(words.mid(0, thousand));
    if (!leading || *leading == 0) return value;
    words = words.mid(thousand + 1);
    if (words.empty()) return QString::number(*leading * 1000);
    if (words.first() == QLatin1String("and")) words.removeFirst();
    const auto rest = UnderThousand(words);
    if (!rest || *rest == 0) return value;
    return QString::number(*leading * 1000 + *rest);
}

// Only rewrite a complete grammar value in a parameter position. A
// malformed number is not truncated to a plausible shorter input.
QString SpokenArguments(QString text) {
    static const auto small = SmallWords().join(u'|');
    static const auto tens = TensWords().join(u'|');
    static const auto first = QStringLiteral("(?:%1|%2)").arg(small, tens);
    static const auto compound = first + QStringLiteral("(?:[ -](?:%1|hundred|thousand|and)){0,6}").arg(first);
    static const auto digit = QStringLiteral("(?:[0-9]|%1)").arg(SmallWords().mid(0, 10).join(u'|'));
    static const QRegularExpression decimal(QStringLiteral(R"(\b([0-9]+|%1) point (%2(?: %2){0,2})\b)").arg(compound,digit));
    static const QRegularExpression number(QStringLiteral(R"(\b(%1)\b)").arg(compound));
    // Resolve fractional digits before generic whole-number replacement.
    const auto fraction = decimal.match(text);
    if (fraction.hasMatch()) {
        auto parts = fraction.captured(2).split(u' ');
        for (auto &part : parts) part = SpokenNumber(part);
        text.replace(fraction.capturedStart(), fraction.capturedLength(),
                     SpokenNumber(fraction.captured(1)) + u'.' + parts.join(QString()));
    }
    auto words = number.globalMatch(text);
    QString out;
    qsizetype start = 0;
    while (words.hasNext()) {
        const auto word = words.next();
        out += text.mid(start, word.capturedStart() - start);
        out += SpokenNumber(word.captured(0));
        start = word.capturedEnd();
    }
    out += text.mid(start);
    return out;
}

QString Normalize(QString text) {
    text = text.simplified().toLower();
    // "CPU" is spoken as letters; the recognizer writes them as words.
    static const QRegularExpression cpu(QStringLiteral(R"(\b(?:c p u|cp you|c pu)\b)"));
    text.replace(cpu, QStringLiteral("cpu"));
    if (text.endsWith(u'?') || text.endsWith(u'.') || text.endsWith(u'!')) text.chop(1);
    for (const char *intro : {"could you ", "can you ", "please "}) {
        if (text.startsWith(QLatin1String(intro))) text.remove(0, QLatin1String(intro).size());
    }
    if (text.endsWith(QLatin1String(" please"))) text.chop(7);
    return text.trimmed();
}


std::optional<LocalIntent> ReplayEventIntent(QString text) {
    // Movement verbs are independent of the reference. Never interpret a
    // question about a checkpoint's timing as permission to move there.
    static const QRegularExpression move(QStringLiteral(
        R"(^(?:(?:go|jump|skip|seek|move)(?: to| at)? |take me to |(?:put|set|move) (?:the )?(?:playhead|replay|race) (?:to|at) ))"));
    static const QRegularExpression when(QStringLiteral(
        R"(^(?:at the time |to the time )?when (?:it|the car|we) (?:picks? up|reaches|hits|crosses) )"));
    static const QRegularExpression just(QStringLiteral(R"(^(?:just|immediately) (before|after) )"));
    static const QRegularExpression later(QStringLiteral(
        R"(^(.{1,38}?) (milliseconds?|ms|seconds?|secs?|s|ticks?) (before|after) )"));
    static const QRegularExpression checkpoint(QStringLiteral(
        R"(^(?:the )?(?:(current|next|previous|first|second|third|fourth|last) )?checkpoint(?: (?:number )?([a-z0-9 -]{1,34}))?(?: (?:pick ?up )?time)?$)"));
    static const QRegularExpression clockWords(QStringLiteral(R"( (?:pick ?up )?time$)"));
    static const QRegularExpression finish(QStringLiteral(
        R"(^((?:the )?(?:finish|finish line|finish time|finish crossing)|when (?:it|the car|we) (?:finishes|finish|crosses the finish line))$)"));
    auto chop=[&text](const QRegularExpression &pattern) {
        const auto m=pattern.match(text);
        if (m.hasMatch()) text=text.mid(m.capturedEnd());
        return m;
    };
    text.replace(QStringLiteral("check point"), QStringLiteral("checkpoint"));
    const bool askedToMove = chop(move).hasMatch();
    ReplayEventReference ref;
    if (const auto seam=chop(just); seam.hasMatch()) {
        // The native replay clock advances in 10 ms ticks.
        ref.offsetMs = seam.captured(1) == QLatin1String("before") ? -10 : 10;
    } else if (const auto span=chop(later); span.hasMatch()) {
        const auto amountText=SpokenArguments(span.captured(1));
        const auto unit=span.captured(2);
        bool read=false;
        double amount=amountText.toDouble(&read);
        if (!read && (amountText == "half" || amountText == "half a")) {
            amount=0.5;
            read=true;
        }
        const double scale = unit.startsWith(QLatin1String("tick")) ? 10. :
            (unit == QLatin1String("ms") || unit.startsWith(QLatin1String("millisecond"))) ? 1. : 1000.;
        const double ms=amount * scale;
        if (!read || !std::isfinite(ms) || ms < 0 || ms > 600000 ||
            std::abs(ms/10. - std::round(ms/10.)) > 1e-8) return {};
        ref.offsetMs = static_cast<qint64>(std::llround(ms)) *
                       (span.captured(3) == QLatin1String("before") ? -1 : 1);
    }
    static const QRegularExpression relativePickup(QStringLiteral(
        R"(^(?:it|the car|we) (?:picks? up|reaches|hits|crosses) )"));
    const bool pickupWording=chop(when).hasMatch() || (ref.offsetMs && chop(relativePickup).hasMatch());
    QString label;
    if (finish.match(text).hasMatch()) {
        if (!askedToMove && ref.offsetMs == 0) return {};
        ref.kind = ReplayEventKind::Finish;
        label = QStringLiteral("finish");
    } else {
        const auto clock=clockWords.match(text);
        if (clock.hasMatch()) text=text.left(clock.capturedStart());
        const auto selected=checkpoint.match(text);
        if (!selected.hasMatch()) return {};
        const auto modifier=selected.captured(1), number=selected.captured(2);
        if (!askedToMove && !ref.offsetMs && !pickupWording && modifier.isEmpty() && number.isEmpty()) return {};
        if (!modifier.isEmpty() && !number.isEmpty()) return {};
        label=QStringLiteral("checkpoint");
        if (!number.isEmpty()) {
            bool valid=false;
            const int index=SpokenNumber(number).toInt(&valid);
            if (!valid || index <= 0 || index > 99999) return {};
            ref.kind=ReplayEventKind::Number;
            ref.number=index;
            label += QStringLiteral(" %1").arg(index);
        } else if (!modifier.isEmpty()) {
            if (modifier == QLatin1String("current")) ref.kind=ReplayEventKind::Current;
            if (modifier == QLatin1String("next")) ref.kind=ReplayEventKind::Next;
            if (modifier == QLatin1String("previous")) ref.kind=ReplayEventKind::Previous;
            if (modifier == QLatin1String("first")) ref.kind=ReplayEventKind::First;
            if (modifier == QLatin1String("last")) ref.kind=ReplayEventKind::Last;
            if (modifier=="second" || modifier=="third" || modifier=="fourth") {
                ref.kind=ReplayEventKind::Ordinal;
                ref.number=modifier=="second" ? 2 : modifier=="third" ? 3 : 4;
            }
            label = modifier + u' ' + label;
        }
    }
    LocalIntent intent{A::Seek, label};
    intent.replayEvent=ref;
    return intent;
}

std::optional<int> PassWindowStart(QString text) {
    if (text == "start" || text == "the start" || text == "the beginning") return 0;
    static const QRegularExpression duration(QStringLiteral(
        R"(^(.{1,40}?)\s*(milliseconds?|ms|seconds?|secs?|s|ticks?)$)"));
    static const QRegularExpression value(QStringLiteral(R"(^(\d{0,10})(?:\.(\d{1,3}))?$)"));
    const auto unit = duration.match(text);
    if (!unit.hasMatch()) return {};
    auto quantity = SpokenArguments(unit.captured(1).trimmed());
    if (quantity == "half" || quantity == "half a") quantity = QStringLiteral("0.5");
    const auto digits = value.match(quantity);
    if (!digits.hasMatch() || (digits.captured(1).isEmpty() && digits.captured(2).isEmpty())) return {};
    const auto kind = unit.captured(2);
    const auto whole = digits.captured(1).toLongLong();
    const auto fraction = digits.captured(2).leftJustified(3, u'0').toLongLong();
    qint64 ms = 0;
    if (kind.startsWith(QLatin1String("tick"))) {
        if (fraction) return {};
        ms = whole * 10;
    } else if (kind == "ms" || kind.startsWith(QLatin1String("millisecond"))) {
        if (fraction) return {};
        ms = whole;
    } else {
        ms = whole * 1000 + fraction;
    }
    if (ms > kMaximumSimulationHorizonMs || ms % 10) return {};
    return static_cast<int>(ms);
}

std::optional<LocalPassCapability> PassWindowCapability(QString text, bool &preserve) {
    // All ordinals refer to the unchanged ordered capability match. An
    // unqualified "the first" is not inferred to be an exclusion.
    static const QRegularExpression exception(QStringLiteral(
        R"( except (?:the )?(?:first matching(?: one| pass)?|first match)$)"));
    static const QRegularExpression compact(QStringLiteral(
        R"(^(?:all |the )?(brake|steering|acceleration|accelerate|gas)[ -](writing|reading) passes$)"));
    static const QRegularExpression descriptive(QStringLiteral(
        R"(^(?:all |the )?passes (?:that|which) (write|modify|change|read)(?: to)? (?:the )?(brake|steering|acceleration|accelerate|gas)(?: inputs?)?$)"));
    if (const auto except = exception.match(text); except.hasMatch()) {
        preserve = true;
        text = text.left(except.capturedStart());
    }
    const auto fixed = compact.match(text);
    const auto described = descriptive.match(text);
    if (!fixed.hasMatch() && !described.hasMatch()) return {};
    const auto channel = fixed.hasMatch() ? fixed.captured(1) : described.captured(2);
    const bool read = fixed.hasMatch() ? fixed.captured(2) == "reading" : described.captured(1) == "read";
    return LocalPassCapability{
        channel == "brake" ? ModifierChannel::Brake :
        channel == "steering" ? ModifierChannel::Steering :
        channel == "gas" ? ModifierChannel::Gas : ModifierChannel::Accelerate,
        read ? ModifierAccess::Reads : ModifierAccess::Writes};
}

std::optional<ReplayEventReference> PassWindowEvent(QString text) {
    text.replace(QStringLiteral("pick-up"), QStringLiteral("pickup"));
    text.replace(QStringLiteral("check point"), QStringLiteral("checkpoint"));
    // The range's "until" already denotes time; restore "when" before a
    // natural event clause for the shared replay-reference reader.
    if (text.startsWith("it ") || text.startsWith("the car ") || text.startsWith("we "))
        text.prepend(QStringLiteral("when "));
    const auto event = ReplayEventIntent(QStringLiteral("go to ") + text);
    return event ? event->replayEvent : std::nullopt;
}

std::optional<LocalWindowNavigation> WindowFollowUp(const QString &target, const LocalPassWindowPlan &plan) {
    static const QRegularExpression endpoint(QStringLiteral(
        R"(^(?:the |that )?window (start|end)$|^(?:its |the )(start|end)(?: of (?:the |that )?window)?$)"));
    if (target.isEmpty()) return LocalWindowNavigation::None;
    if (target == "there") return LocalWindowNavigation::End;  // the last named bound
    if (const auto bound = endpoint.match(target); bound.hasMatch())
        return (bound.captured(1) == "start" || bound.captured(2) == "start")
            ? LocalWindowNavigation::Start : LocalWindowNavigation::End;
    if (target == "that checkpoint" || target == "the checkpoint") {
        const auto anchor = plan.endAtStartEvent ? plan.startEvent : plan.endEvent;
        if (anchor && anchor->kind != ReplayEventKind::Finish && (plan.endAtStartEvent || !anchor->offsetMs))
            return LocalWindowNavigation::End;
    }
    return {};
}

// Questions and refusals the grammar gives on purpose: the wording layers
// may not turn them into an action (see ParseLocalIntent).
static const QString kAskAllPasses = QStringLiteral("Do you mean all matching passes? Say ‘all passes’ to apply to every match.");
static const QString kAskPauseOrStop = QStringLiteral("Pause playback or stop search? Specify which.");
static const QString kAskOneThing = QStringLiteral("Ask one thing at a time.");
static const QString kCancelled = QStringLiteral("Cancelled. Nothing changed.");
static const QString kSwitchTabsFirst = QStringLiteral("Switch tabs first, then ask for that checkpoint.");
static const QString kLabelsNotPaths = QStringLiteral("Use ‘export the best inputs as finish run’. Labels only, not paths.");
static const QString kOneInputOnly = QStringLiteral("Add just one input, without a comment or another command.");
static const QString kOneShortCommand = QStringLiteral("Use a single command of at most 256 characters.");
static const QString kAskPassFilter = QStringLiteral("Name a pass input and an explicit filter. Say first matching pass for an exclusion.");
static bool DecisiveProblem(const QString &problem) {
    for (const QString *p : {&kAskAllPasses, &kAskPauseOrStop, &kAskOneThing, &kCancelled, &kSwitchTabsFirst, &kLabelsNotPaths, &kOneInputOnly, &kOneShortCommand, &kAskPassFilter})
        if (problem == *p) return true;
    return false;
}
std::optional<LocalIntent> PassWindowIntent(const QString &text, QString &problem) {
    static const QRegularExpression general(QStringLiteral(
        R"(^(?:set|change|make|limit|restrict|keep) (?:the )?(?:(?:all )?enabled pass windows?|(?:input )?(?:modifications|mutations)|(?:(?:input )?modifications?|mutation|pass) windows?) from )"));
    static const QRegularExpression scoped(QStringLiteral(
        R"(^for (.{1,118}?)(?:,)? (?:set|change|limit) (?:the )?(?:(?:input modification|modifier|pass) )?windows? from )"));
    static const QRegularExpression range(QStringLiteral(R"(^(.{1,68}?) (?:to|until|through) (.{1,95})$)"));
    const auto generalOrder = general.match(text);
    const auto scopedOrder = scoped.match(text);
    if (!generalOrder.hasMatch() && !scopedOrder.hasMatch()) return {};
    LocalPassWindowPlan plan;
    if (scopedOrder.hasMatch()) {
        plan.capability = PassWindowCapability(scopedOrder.captured(1), plan.preserveFirstMatch);
        if (!plan.capability) {
            problem = kAskPassFilter;
            return {};
        }
    }
    problem = QStringLiteral("Use a start time and a checkpoint in the selected replay.");
    auto body = text.mid(scopedOrder.hasMatch() ? scopedOrder.capturedEnd() : generalOrder.capturedEnd());
    static const QRegularExpression sequence(QStringLiteral(
        R"((?:(?:[,.;])? (?:and )?then(?:,)? |(?:[,.;])? after that(?:,)? |,? and |[.;] )(?:go|jump|seek|move (?:the )?play ?head)(?: to| at)? (.{1,55})$)"));
    const auto following = sequence.match(body);
    if (following.hasMatch()) body = body.left(following.capturedStart());
    const auto parts = range.match(body);
    if (!parts.hasMatch()) return {};
    if (const auto fixed = PassWindowStart(parts.captured(1)); fixed) {
        plan.startMs = *fixed;
    } else {
        plan.startEvent = PassWindowEvent(parts.captured(1));
        if (!plan.startEvent) {
            problem = QStringLiteral("Use a 10 ms-aligned start or a replay event with an offset.");
            return {};
        }
    }
    auto endText = parts.captured(2);
    endText.replace(QStringLiteral("check point"), QStringLiteral("checkpoint"));
    if (plan.startEvent &&
        ((plan.startEvent->kind != ReplayEventKind::Finish && (endText == "that checkpoint" || endText == "the checkpoint")) ||
         (plan.startEvent->kind == ReplayEventKind::Finish && (endText == "the finish" || endText == "that finish")))) {
        plan.endAtStartEvent = true;
    } else {
        plan.endEvent = PassWindowEvent(endText);
        if (!plan.endEvent) return {};
    }
    const auto navigation = WindowFollowUp(following.captured(1), plan);
    if (!navigation) {
        problem = QStringLiteral("Say ‘then go to the window start’ or ‘then go to the window end’.");
        return {};
    }
    plan.navigation = *navigation;
    LocalIntent intent{A::PassWindow, {}};
    intent.passWindow = std::make_shared<const LocalPassWindowPlan>(std::move(plan));
    problem.clear();
    return intent;
}

bool HasPhrase(const Spec &spec, const QString &text) {
    if (!spec.phrases[0]) return false;
    const QLatin1String phrases(spec.phrases);
    qsizetype start = 0;
    for (;;) {
        const qsizetype end = phrases.indexOf(QLatin1Char('|'), start);
        if (text == phrases.mid(start, end == -1 ? -1 : end - start)) return true;
        if (end == -1) return false;
        start = end + 1;
    }
}

std::optional<LocalIntent> CheckpointComparison(const QString &text) {
    // The History subject, first pickup, and orientation are explicit;
    // no generic "compare" can reinterpret Base or a different result.
    static const QRegularExpression inquiry(QStringLiteral(
        R"(^(?:how (?:far|much) (?:ahead|behind) (?:was|is) |compare )(?:the )?selected (?:completed )?history (?:run|result|preview) at (?:the |its )?first (?:checkpoint|check point|pick ?up)(?: (compared (?:with|to)|versus|against|with) (?:the |a )?(?:loaded )?comparison car)?$)"));
    static const QRegularExpression reverseOrder(QStringLiteral(
        R"(^compare (?:the )?selected (?:completed )?history (?:run|result|preview) (?:with|against|to) (?:the |a )?(?:loaded )?comparison car at (?:the |its )?first (?:checkpoint|check point|pick ?up)$)"));
    static const QRegularExpression reply(QStringLiteral(
        R"(^(?:compare (?:it )?with )?(?:the |a )?(?:loaded )?comparison car$)"));
    LocalIntent intent{A::CompareFirstPickup,{}};
    if (const auto match=inquiry.match(text); match.hasMatch()) {
        intent.pickupReference=match.captured(1).isEmpty()
            ? LocalPickupReference::Unspecified : LocalPickupReference::LoadedComparisonCar;
        return intent;
    }
    if (reverseOrder.match(text).hasMatch()) {
        intent.pickupReference=LocalPickupReference::LoadedComparisonCar;
        return intent;
    }
    if (reply.match(text).hasMatch()) {
        intent.pickupReference=LocalPickupReference::ClarificationReply;
        return intent;
    }
    return {};
}

QRegularExpressionMatch OrderedLocalParts(const QString &text) {
    // Separate two clauses only where order is explicit. Callers must
    // fully parse both clauses and explicitly permit that dependency.
    static const QRegularExpression order(QStringLiteral(
        R"(^(.[^;]{0,150}?)(?:\s*[,.;]\s*|\s+)(?:and )?then (.+)$)"));
    return order.match(text);
}

std::optional<LocalIntent> ReplayViewSequence(const QString &text, QString &problem) {
    const auto parts=OrderedLocalParts(text);
    if (!parts.hasMatch()) return {};
    auto seek=ReplayEventIntent(parts.captured(1).trimmed());
    if (!seek || !seek->replayEvent) return {};
    const auto next=parts.captured(2).trimmed();
    static const QRegularExpression fromBound(QStringLiteral(
        R"(^(?:play|resume(?: playback)?) from (?:there|that (?:one|point|checkpoint))$)"));
    if (!HasPhrase(Describe(A::Play),next) && next!="start playback" && !fromBound.match(next).hasMatch()) {
        problem=QStringLiteral("After a replay jump, say ‘then play from there’. No steps were applied.");
        return {};
    }
    seek->replayFollowup=LocalReplayFollowup::PlayFromResolvedEvent;
    return seek;
}

std::optional<LocalIntent> OpenReplaySequence(const QString &text) {
    static const QRegularExpression move(QStringLiteral(R"(^(?:go|jump|seek|move) (?:to|at) )"));
    // Speech cannot distinguish the spellings "its" and "it's". Admit
    // either spelling only in this closed, same-new-tab destination.
    static const QRegularExpression possessive(QStringLiteral(R"(\bit(?:['’])?s )"));
    const auto parts=OrderedLocalParts(text);
    if (!parts.hasMatch() || !HasPhrase(Describe(A::OpenHistoryCopy),parts.captured(1).trimmed())) return {};
    auto destination=parts.captured(2);
    const auto verb=move.match(destination);
    if (!verb.hasMatch()) return {};
    if (destination.endsWith(QLatin1String(" in the new tab"))) destination.chop(15);
    destination.replace(possessive,QStringLiteral("the "));
    const auto seek=ReplayEventIntent(destination);
    if (!seek || !seek->replayEvent || seek->replayEvent->offsetMs!=0) return {};
    switch (seek->replayEvent->kind) {
    case ReplayEventKind::Only: case ReplayEventKind::First: case ReplayEventKind::Last:
    case ReplayEventKind::Number: case ReplayEventKind::Ordinal:
        break;
    default: return {};
    }
    LocalIntent intent{A::OpenHistoryCopy,{}};
    intent.openedReplaySeek=seek->replayEvent;
    return intent;
}

// These narrowly scoped acoustic spellings never modify typed commands.
// Every successful match is parsed again into the complete semantic plan,
// which must agree with the other decoder on all effect-bearing fields.
// The free witness decoder's observed spellings of pass-number and worker
// commands (generated speech): "disabled past to", "move cast free to
// position one", "used to workers", "use far superior workers", "use to cp
// you workers". Only these
// actions, only whole words; the repaired witness must still parse to the
// same typed command, so a different number never agrees.
std::optional<LocalIntent> RepairRegistryNumberWitness(const LocalIntent &chosen, const QString &independent) {
    const bool passes = chosen.action == A::PassSetOne || chosen.action == A::PassRemove || chosen.action == A::PassMove;
    const bool workers = chosen.action == A::CpuWorkers;
    const bool cuts = chosen.action == A::DeleteInputsAfter || chosen.action == A::DeleteInputsBetween;
    if (!passes && !workers && !cuts) return {};
    static const QHash<QString, QString> verbs{{QStringLiteral("disabled"), QStringLiteral("disable")},
        {QStringLiteral("enabled"), QStringLiteral("enable")}, {QStringLiteral("removed"), QStringLiteral("remove")},
        {QStringLiteral("moved"), QStringLiteral("move")}, {QStringLiteral("used"), QStringLiteral("use")},
        {QStringLiteral("past"), QStringLiteral("pass")}, {QStringLiteral("passed"), QStringLiteral("pass")},
        {QStringLiteral("cast"), QStringLiteral("pass")}, {QStringLiteral("path"), QStringLiteral("pass")}};
    static const QHash<QString, QString> numbers{{QStringLiteral("to"), QStringLiteral("two")},
        {QStringLiteral("too"), QStringLiteral("two")}, {QStringLiteral("for"), QStringLiteral("four")},
        {QStringLiteral("fore"), QStringLiteral("four")}, {QStringLiteral("won"), QStringLiteral("one")},
        {QStringLiteral("free"), QStringLiteral("three")}, {QStringLiteral("tree"), QStringLiteral("three")},
        {QStringLiteral("ate"), QStringLiteral("eight")}};
    auto heard = Normalize(independent);
    if (workers) heard.replace(QStringLiteral(" cp you "), QStringLiteral(" cpu "));
    if (cuts) {
        heard.replace(QStringLiteral(" and puts "), QStringLiteral(" inputs "));
        heard.replace(QStringLiteral(" in puts "), QStringLiteral(" inputs "));
    }
    auto words = heard.split(u' ', Qt::SkipEmptyParts);
    for (qsizetype i = 0; i < words.size(); ++i) {
        auto &word = words[i];
        if (verbs.contains(word)) { word = verbs.value(word); continue; }
        const bool beforePosition = i + 1 < words.size() && words[i + 1] == QLatin1String("position");
        if (numbers.contains(word) && !beforePosition) word = numbers.value(word);
        else if (workers && word == QLatin1String("far")) word = QStringLiteral("four");
        else if (workers && word == QLatin1String("superior")) word = QStringLiteral("cpu");
    }
    QString problem;
    auto repaired = ParseLocalIntent(words.join(u' '), problem);
    if (!repaired || repaired->action != chosen.action) return {};
    return repaired;
}

// This works on a complete, otherwise unparseable audio reading only.
// A checkpoint's displayed number is not its position in the sequence:
// never reinterpret "first" as "one", or guess a missing reference.
QString ReplayPairWitness(QString heard, bool openingCopy) {
    static const QRegularExpression thenSound(QStringLiteral(
        R"(\bthan (?=(?:play|resume|start playback|jump|seek|go|move|moved)\b))"));
    heard.replace(thenSound, QStringLiteral("then "));
    if (!openingCopy) {
        // "And play from there" has one possible causal ordering once
        // the general decoder has heard an explicit seek-then-play pair.
        // Never infer order for independent actions or an unspecified Play.
        static const QRegularExpression dependent(QStringLiteral(
            R"(\band (?=(?:play the replay|(?:play|resume(?: playback)?) from (?:there|that (?:checkpoint|point|one)))$))"));
        heard.replace(dependent,QStringLiteral("then "));
    }
    const auto parts = OrderedLocalParts(heard);
    if (!parts.hasMatch()) return {};
    auto left = parts.captured(1).trimmed();
    auto right = parts.captured(2).trimmed();
    if (openingCopy) {
        if (!HasPhrase(Describe(A::OpenHistoryCopy),left)) return {};
        if (right.startsWith(QLatin1String("moved to ")))
            right.replace(0,5,QStringLiteral("move"));
    } else if (right.startsWith(QLatin1String("resume play back"))) {
        right.replace(7,9,QStringLiteral("playback"));
    }

    // Only the single number occupying the last slot of the event clause.
    // Both the reference and the continuation have to parse in full again.
    static const QRegularExpression numberSound(QStringLiteral(
        R"(\bcheck ?point (?:number )?(won|to|too|for|fore|ate)(?=$| in the new tab$))"));
    auto &event = openingCopy ? right : left;
    if (const auto match=numberSound.match(event); match.hasMatch()) {
        static const QHash<QString, QString> spelling{
            {QStringLiteral("won"),QStringLiteral("one")}, {QStringLiteral("to"),QStringLiteral("two")},
            {QStringLiteral("too"),QStringLiteral("two")}, {QStringLiteral("for"),QStringLiteral("four")},
            {QStringLiteral("fore"),QStringLiteral("four")}, {QStringLiteral("ate"),QStringLiteral("eight")}};
        event.replace(match.capturedStart(1), match.capturedLength(1), spelling.value(match.captured(1)));
    }
    return left + QStringLiteral(" then ") + right;
}

std::optional<LocalIntent> RepairScopedIndependentSpelling(const LocalIntent &chosen,
                                                         const QString &independent) {
    if (independent.size()>256 || independent.contains(u'\n') || independent.contains(u'\r') ||
        independent.contains(QChar::LineSeparator) || independent.contains(QChar::ParagraphSeparator)) return {};
    auto heard=Normalize(independent);
    bool changed=false;
    const bool copy = chosen.action==A::OpenHistoryCopy && chosen.openedReplaySeek;
    if (copy || (chosen.action==A::Seek && chosen.replayEvent &&
                 chosen.replayFollowup==LocalReplayFollowup::PlayFromResolvedEvent)) {
        const auto repaired=ReplayPairWitness(heard,copy);
        if (repaired.isEmpty() || repaired==heard) return {};
        heard=repaired;
        changed=true;
    } else if (chosen.action==A::PassWindow && chosen.passWindow) {
        if (chosen.passWindow->capability && chosen.passWindow->capability->access==ModifierAccess::Writes) {
            // Only the verb after "passes that" is a write homophone. A
            // direction, right-side input, or an explicit read is not.
            static const QRegularExpression verb(QStringLiteral(
                R"(^(for (?:the )?passes that )right(?= (?:the )?(?:steering|brake|gas|acceleration) inputs?\b))"));
            const auto match=verb.match(heard);
            if (match.hasMatch()) {
                heard.replace(match.capturedEnd(1),5,QStringLiteral("write"));
                changed=true;
            }
        }
        // A named input channel, never a generic "break" or Stop command.
        if (chosen.passWindow->capability && chosen.passWindow->capability->channel==ModifierChannel::Brake) {
            static const QRegularExpression compact(QStringLiteral(
                R"(^(for (?:the |all )?)break(?=[ -](?:writing|reading) passes\b))"));
            if (const auto match=compact.match(heard); match.hasMatch()) {
                heard.replace(match.capturedEnd(1),5,QStringLiteral("brake"));
                changed=true;
            }
            static const QRegularExpression brake(QStringLiteral(
                R"(^(for (?:the |all )?passes (?:that|which) (?:write|modify|change|read)(?: to)? (?:the )?)break(?= inputs?\b))"));
            const auto match=brake.match(heard);
            if (match.hasMatch()) {
                heard.replace(match.capturedEnd(1),5,QStringLiteral("brake"));
                changed=true;
            }
        }
        if (chosen.passWindow->navigation!=LocalWindowNavigation::None) {
            static const QRegularExpression possessive(QStringLiteral(
                R"(\b((?:go|jump|seek) (?:to|at) )it['’]s (?=(?:start|end)$))"));
            const auto match=possessive.match(heard);
            if (match.hasMatch()) {
                heard.replace(match.capturedEnd(1),match.capturedEnd()-match.capturedEnd(1),QStringLiteral("its "));
                changed=true;
            }
        }
    } else if (chosen.action==A::CompareFirstPickup &&
               chosen.pickupReference==LocalPickupReference::LoadedComparisonCar) {
        // Only function-word pronunciation. Do not repair "previous"
        // into "preview", a different run role, or a changed checkpoint.
        static const QRegularExpression copula(QStringLiteral(
            R"(^(how (?:far|much) (?:ahead|behind) )his(?= (?:the )?selected (?:completed )?history (?:run|result|preview)\b))"));
        const auto lead=copula.match(heard);
        if (lead.hasMatch()) {
            heard.replace(lead.capturedEnd(1),3,QStringLiteral("is"));
            changed=true;
        }
        // The boundary in "the selected" can slide one phoneme.
        // This is a question about an explicit History/Comparison pair,
        // never permission to copy, edit or infer a missing subject.
        static const QRegularExpression selected(QStringLiteral(
            R"(^compare this elected (?=(?:completed )?history (?:run|result|preview)\b))"));
        if (selected.match(heard).hasMatch()) {
            heard.replace(8,12,QStringLiteral("the selected"));
            changed=true;
        }
        static const QRegularExpression ownership(QStringLiteral(
            R"(\b((?:history (?:run|result|preview)|comparison car) at )it(?:['’]s)?(?= first (?:checkpoint|check point|pick ?up)\b))"));
        const auto whose=ownership.match(heard);
        if (whose.hasMatch()) {
            heard.replace(whose.capturedEnd(1),whose.capturedEnd()-whose.capturedEnd(1),QStringLiteral("its"));
            changed=true;
        }
    }
    QString problem;
    return changed ? ParseLocalIntent(heard,problem) : std::nullopt;
}

}  // namespace

const char *LocalActionId(A action) { return Describe(action).id; }
LocalEffect LocalActionEffect(A action) { return Describe(action).effect; }

QStringList LocalVoicePhrases() {
    QStringList phrases=language::CommandHints();
    for (const Spec &spec : kCommands)
        phrases.append(QString::fromLatin1(spec.phrases).split(u'|', Qt::SkipEmptyParts));
    phrases += {
        // Keep the comparison graph anchors narrow: generic checkpoint
        // alternatives measurably biased a previously working pass window.
        QStringLiteral("how far ahead was the selected history run at the first checkpoint compared with the loaded comparison car"),
        QStringLiteral("how far behind was the selected history result at the first checkpoint versus the comparison car"),
        QStringLiteral("compare the selected history run with the loaded comparison car at the first checkpoint"),
        QStringLiteral("the comparison car"), QStringLiteral("the loaded comparison car")
    };
    // Bounded language hints for one native create→seek dependency. The
    // independently decoded complete text must still agree on the result.
    for (const auto *open : {"open the selected history result in a new tab",
                             "open the selected completed history result in a new tab",
                             "open the selected saved result in a new tab",
                             "copy the selected history result to a new tab"}) {
        for (const auto *destination : {"go to its first checkpoint","jump to its first checkpoint",
                                        "go to its last checkpoint","go to its checkpoint",
                                        "go to its checkpoint one","go to its checkpoint two"})
            phrases.append(QStringLiteral("%1 then %2").arg(QLatin1String(open),QLatin1String(destination)));
    }
    phrases += {QStringLiteral("speed half"), QStringLiteral("set playback speed to one point five"),
                QStringLiteral("step back three ticks"), QStringLiteral("step forward two ticks"),
                QStringLiteral("go to the start"), QStringLiteral("go to start"), QStringLiteral("go to end"),
                QStringLiteral("go to finish"), QStringLiteral("go to tick ten"),
                QStringLiteral("go to checkpoint three"), QStringLiteral("next checkpoint"),
                QStringLiteral("go at checkpoint time"), QStringLiteral("go to the checkpoint pickup time"),
                QStringLiteral("put the race at the checkpoint time"),
                QStringLiteral("move to half a second before the next checkpoint"),
                QStringLiteral("go to when it picks up the checkpoint"),
                QStringLiteral("go to when the car picks up the checkpoint"),
                QStringLiteral("just before the last checkpoint"), QStringLiteral("just after the first checkpoint"),
                QStringLiteral("go to the last checkpoint"), QStringLiteral("go to the first checkpoint"),
                QStringLiteral("go to the second checkpoint"), QStringLiteral("go to the third checkpoint"),
                QStringLiteral("go to the fourth checkpoint"),
                QStringLiteral("go to one second before the next checkpoint"),
                QStringLiteral("go to the finish line"), QStringLiteral("just before the finish"),
                QStringLiteral("previous checkpoint"), QStringLiteral("switch to tab two"),
                // Existing seek, Play and competing Pause/Search
                // words still serve both routes. A small hint list avoids
                // perturbing unrelated pass and checkpoint phrases.
                QStringLiteral("then resume playback"), QStringLiteral("play from there"),
                QStringLiteral("set search end to five seconds"), QStringLiteral("set horizon to two seconds"),
                QStringLiteral("set the search end to zero point five seconds"),
                QStringLiteral("set the search end to half a second"),
                QStringLiteral("press left at one second"), QStringLiteral("release right at two seconds"),
                QStringLiteral("press up at zero"), QStringLiteral("release down at three"),
                QStringLiteral("zero one two three four five six seven eight nine ten"),
                QStringLiteral("do not"), QStringLiteral("don't"), QStringLiteral("cancel"),
                QStringLiteral("stop"), QStringLiteral("[unk]")};
    for (const char *verb : {"disable all", "enable all", "turn off all", "turn on all", "list", "show"}) {
        for (const char *channel : {"brake", "steering", "acceleration", "gas"}) {
            phrases.append(QStringLiteral("%1 passes that modify %2 inputs")
                                   .arg(QString::fromLatin1(verb), QString::fromLatin1(channel)));
            phrases.append(QStringLiteral("%1 passes that read %2 inputs")
                                   .arg(QString::fromLatin1(verb), QString::fromLatin1(channel)));
        }
    }
    phrases += {QStringLiteral("speed two"), QStringLiteral("please do not disable all passes"),
                QStringLiteral("don't disable all passes"), QStringLiteral("except brake inputs"),
                QStringLiteral("only read brake inputs"), QStringLiteral("no wait"), QStringLiteral("not now")};
    phrases += {QStringLiteral("explain adaptive escalation"), QStringLiteral("help with steering"),
                QStringLiteral("explain search end"), QStringLiteral("what is input insertion")};
    // Competing quantities belong in the short graph even when their
    // spelling is close to an existing hint (three vs thirty, etc.).
    for (const auto &n : SmallWords().mid(11) + TensWords()) {
        phrases.append(QStringLiteral("step back %1 ticks").arg(n));
        phrases.append(QStringLiteral("step forward %1 ticks").arg(n));
        phrases.append(QStringLiteral("go to tick %1").arg(n));
        phrases.append(QStringLiteral("press left at %1 seconds").arg(n));
        phrases.append(QStringLiteral("set search end to %1 seconds").arg(n));
    }
    // Add non-action acoustic competitors so literal “take N” isn't
    // forced onto a dangerous-lookalike command. The parser does NOT
    // make these phrases executable.
    for (const auto &n : SmallWords() + TensWords()) {
        phrases.append(QStringLiteral("go to take %1").arg(n));
    }
    phrases += {QStringLiteral("first one"), QStringLiteral("second one"), QStringLiteral("third one"),
                QStringLiteral("fourth one"), QStringLiteral("fifth one"), QStringLiteral("sixth one"),
                QStringLiteral("last one"), QStringLiteral("the first one"), QStringLiteral("the last one")};
    phrases += {QStringLiteral("one hundred"), QStringLiteral("one thousand"),
                QStringLiteral("thirty seconds"), QStringLiteral("thirteen milliseconds"),
                QStringLiteral("thirty milliseconds"), QStringLiteral("two seconds"),
                QStringLiteral("abort"), QStringLiteral("forget it"), QStringLiteral("hold on")};
    phrases += {
        QStringLiteral("set input modification window from half a second until the next checkpoint"),
        QStringLiteral("set the input modification window from half a second until it picks up the checkpoint"),
        QStringLiteral("make the input modifications from zero point five seconds to the checkpoint pickup time"),
        QStringLiteral("set enabled pass windows from five hundred milliseconds to the next checkpoint"),
        QStringLiteral("set enabled pass windows from thirty milliseconds to checkpoint one"),
        QStringLiteral("limit mutations from the start until the first checkpoint"),
        QStringLiteral("set pass windows from half a second until the finish"),
        QStringLiteral("change the pass window from five seconds to the last checkpoint"),
        QStringLiteral("all enabled pass windows"), QStringLiteral("the checkpoint pickup time"),
        QStringLiteral("until it picks up the checkpoint"), QStringLiteral("until the previous checkpoint"),
        QStringLiteral("until the first checkpoint"), QStringLiteral("until the next checkpoint"),
        QStringLiteral("do not set pass windows"), QStringLiteral("except the first pass"),
        QStringLiteral("for steering writing passes except the first matching one set the window from half a second before the next checkpoint to the checkpoint"),
        QStringLiteral("for passes that write brake inputs set the window from just before the last checkpoint to that checkpoint"),
        QStringLiteral("for steering writing passes"), QStringLiteral("for brake writing passes"),
        QStringLiteral("for steering reading passes"), QStringLiteral("for gas writing passes"),
        QStringLiteral("for passes that write steering inputs"), QStringLiteral("for passes that modify steering inputs"),
        QStringLiteral("for passes that read steering inputs"), QStringLiteral("except the first matching one"),
        QStringLiteral("except the first matching pass"), QStringLiteral("from half a second before"),
        QStringLiteral("just before the first checkpoint"), QStringLiteral("just before the last checkpoint"),
        QStringLiteral("to that checkpoint"), QStringLiteral("set the window from"),
        QStringLiteral("then go to the window end"), QStringLiteral("then go to the window start"),
        QStringLiteral("then jump there"), QStringLiteral("then go there"),
        // The small English vocabulary has "play" and "head" but no
        // "playhead"; one missing token otherwise discards the whole hint.
        QStringLiteral("then move the play head to the window start"),
        QStringLiteral("then move the play head to the window end"), QStringLiteral("go to the end of that window"),
        QStringLiteral("after that seek to its start"), QStringLiteral("then go to that checkpoint"),
        QStringLiteral("set pass windows from half a second until the next checkpoint then go to the window end"),
        QStringLiteral("for steering writing passes except the first matching one set the window from half a second before the next checkpoint to the checkpoint then jump there")
    };
    // One test utterance per parameterized registry command; free phrasing
    // is left to the later model.
    phrases += {QStringLiteral("set strategy to tree search"),
                QStringLiteral("set target to velocity"), QStringLiteral("delete all inputs after five seconds"),
                QStringLiteral("disable pass two"), QStringLiteral("enable pass one"), QStringLiteral("remove pass three"),
                QStringLiteral("move pass two to position one"), QStringLiteral("add a steering pass"),
                QStringLiteral("use four cpu workers"), QStringLiteral("show the base run"),
                QStringLiteral("restart the search every five minutes"),
                QStringLiteral("delete inputs between one and two seconds"),
                QStringLiteral("set strategy option build on best to off"),
                QStringLiteral("set pass one option window start to half a second"),
                QStringLiteral("set strategy option build on each new best to off"),
                QStringLiteral("add a random steering pass"), QStringLiteral("move pass three to position one"),
                QStringLiteral("save this setup as speed"), QStringLiteral("use the speed setup"),
                QStringLiteral("show the preview run"),
                QStringLiteral("shift inputs after two seconds by zero point one seconds"),
                QStringLiteral("shift inputs after one second by minus fifty milliseconds"),
                QStringLiteral("use the reference simulation"), QStringLiteral("use the optimized c p u simulation"),
                QStringLiteral("use the multi threaded c p u simulation"),
                QStringLiteral("set strategy to basic brute force"), QStringLiteral("rename this tab to speed test"),
                QStringLiteral("show the history panel"), QStringLiteral("show the passes panel"),
                QStringLiteral("show the telemetry panel"), QStringLiteral("close the history panel"),
                QStringLiteral("open tas one"), QStringLiteral("open tas two"), QStringLiteral("open tas three"),
                QStringLiteral("open tas two here"), QStringLiteral("show inputs from five to six seconds"),
                QStringLiteral("show inputs between one and two seconds"),
                QStringLiteral("open history search one"), QStringLiteral("open history search two"),
                QStringLiteral("select history result one"), QStringLiteral("select history result two"),
                QStringLiteral("export the best inputs"), QStringLiteral("export the best inputs as finish run"),
                QStringLiteral("save the best inputs as first try"),
                QStringLiteral("ping me at five thousand attempts"),
                QStringLiteral("notify me at one thousand attempts"),
                QStringLiteral("restart the search after one thousand attempts"),
                QStringLiteral("restart the search after two minutes without improvement"),
                // ("to three" here measurably competed with "to tree search".)
                QStringLiteral("disable passes one to two"), QStringLiteral("enable passes one to two"),
                QStringLiteral("turn off passes one to two"), QStringLiteral("turn on passes one to two"),
                QStringLiteral("delete the inputs at one point two seconds"),
                QStringLiteral("change the steer at one point two seconds to twenty thousand"),
                QStringLiteral("change the gas at two seconds to sixty five thousand"),
                QStringLiteral("turn on eco mode"), QStringLiteral("turn off eco mode"), QStringLiteral("show checkpoint numbers"),
                QStringLiteral("hide checkpoint numbers"), QStringLiteral("show ghost cars"), QStringLiteral("hide ghost cars"),
                QStringLiteral("show the race view"), QStringLiteral("hide the race view"),
                QStringLiteral("what can i say about passes"), QStringLiteral("what can i say about history"),
                QStringLiteral("what can i say about inputs"), QStringLiteral("describe pass one"),
                QStringLiteral("describe pass two"), QStringLiteral("rename the tas to speed test"),
                QStringLiteral("which passes are there"), QStringLiteral("which strategies are there"),
                QStringLiteral("duplicate pass one"), QStringLiteral("duplicate pass two"),
                QStringLiteral("reset pass one"), QStringLiteral("reset pass two"),
                QStringLiteral("go to the next input"), QStringLiteral("go to the previous input"),
                QStringLiteral("go to the first input"), QStringLiteral("go to the last input"),
                QStringLiteral("where are results saved")};
    // Keep a single anchor for the driving vocabulary, not a row for
    // each duration. The elapsed time must be independently witnessed.
    phrases.append(QStringLiteral("rewind two seconds"));
    // Small closed number ranges for the pass-number and worker commands.
    for (const auto &n : SmallWords().mid(1, 6)) {
        for (const char *verb : {"disable pass", "enable pass", "remove pass"})
            phrases.append(QStringLiteral("%1 %2").arg(QLatin1String(verb), n));
    }
    phrases += {QStringLiteral("search on the c p u only"), QStringLiteral("use the c p u only"),
                QStringLiteral("use only the c p u")};
    for (const char *n : {"one", "two", "four", "six", "eight", "twelve", "sixteen"})
    {
        phrases.append(QStringLiteral("use %1 c p u workers").arg(QLatin1String(n)));
        phrases.append(QStringLiteral("use %1 cpu workers").arg(QLatin1String(n)));
        phrases.append(QStringLiteral("use %1 workers").arg(QLatin1String(n)));
    }
    phrases += BrakeWriterExclusionSpeechHints();
    phrases.removeDuplicates();
    return phrases;
}

QStringList LocalPickupComparisonVoicePhrases() {
    // Closed role/event slots with actual opposing references also in the
    // graph. One spelling of "pick up" avoids splitting the same event's
    // word alignment between two homophonic spellings. No full request
    // template or source/id choice is taken from a candidate utterance.
    auto words=QStringLiteral(
        "how far ahead|how far behind|how much ahead|how much behind|how many|how long|what time|"
        "is the selected|was the selected|selected history run|selected completed history run|"
        "selected history result|selected completed history result|selected history preview|"
        "history previous|previous history run|last history result|current replay|current run|live result|the base run|"
        "compare the selected|compare against|compared with|compared to|versus a loaded|versus the loaded|versus the base run|"
        "with a loaded comparison car|with the loaded comparison car|a loaded comparison car|the loaded comparison car|the comparison car|"
        "at its first pick up|at its first checkpoint|at the first pick up|at the first checkpoint|"
        "at the second pick up|at the second checkpoint|at the previous checkpoint|at its last pick up|at the finish|"
        "do not|stop|no wait|no cancel|forget it|never mind|then start the search|no not that|instead|[unk]|"
        "selected completed history preview"
    ).split(u'|');
    for (const char *subject : {"history run","history result","history preview","comparison car"})
        for (const char *event : {"first pick up","first checkpoint","last checkpoint","second checkpoint",
                                  "second pick up","previous checkpoint","finish"})
            for (const char *owner : {"its","the"})
                words.append(QStringLiteral("%1 at %2 %3").arg(QLatin1String(subject),QLatin1String(owner),QLatin1String(event)));
    for (const char *op : {"compared to","compared with","against","versus","with"})
        for (const char *role : {"a loaded comparison car","the current run","the base run"})
            words.append(QStringLiteral("%1 %2").arg(QLatin1String(op),QLatin1String(role)));
    words.removeDuplicates();
    return words;
}

QStringList LocalOrderedReplayVoicePhrases() {
    // Separate grammar means a new checkpoint hint cannot bias the
    // main graph's pass settings, search or registry commands. Include
    // competing numbers, other subjects, stops, and corrections.
    auto words=QStringLiteral(
        "go to|go at|jump to|skip to|seek to|move to|take me to|put the race at|move the replay to|"
        "please go to|set the race to|"
        "open the selected|copy the selected|open selected|the selected completed result|"
        "selected completed history result|selected history result|selected saved result|the selected result|"
        "the current best|the current tab|the original tab|the previous tab|the selected tab|the new tab|"
        "in a new tab|to a new tab|in this tab|in that tab|in the new tab|the base run|the latest result|"
        "the checkpoint|its checkpoint|checkpoint time|checkpoint pick up time|first checkpoint|"
        "last checkpoint|next checkpoint|previous checkpoint|current checkpoint|checkpoint number|"
        "the first checkpoint|the second checkpoint|the third checkpoint|the fourth checkpoint|"
        "the next checkpoint|the last checkpoint|the previous checkpoint|"
        "its first checkpoint|its last checkpoint|the finish|the finish line|the start|the end|"
        "just before|just after|half a second before|half a second after|five hundred milliseconds|"
        "ten ticks before|one second before|zero point five seconds|it picks up|when it reaches|"
        "and then|then play|then resume|then pause|then stop|then go to|then move to|then jump to|then seek to|"
        "then start|resume playback|play the replay|play replay|start playback|from there|from that one|"
        "from that point|from that checkpoint|from a different one|here|"
        "no wait|do not|please do not|don't|stop|no|cancel|forget it|never mind|hold on|actually|instead|"
        "start the search|keep it|the original|or two|or three|or four|or five|or six|[unk]"
    ).split(u'|');
    // Give every number the same transitions into both supported
    // continuations and competitors. Keep literal "to" and "two": never
    // obtain a high score by taking the competing word out of the graph.
    const auto numbers=SmallWords()+TensWords();
    for (const auto &n : numbers) words.append(QStringLiteral("checkpoint ") + n);
    for (const auto &n : numbers)
        for (const char *tail : {"then play","then resume","and then","or","in the new tab","instead",
                                "then pause","then stop","then go","then move","then start","now"})
            words.append(QStringLiteral("checkpoint %1 %2").arg(n,QLatin1String(tail)));
    for (const auto &n : numbers) words.append(QStringLiteral("checkpoint number ") + n);
    for (const char *link : {"then","and then","now"})
        for (const char *action : {"play the replay","play from there","play from that checkpoint","resume from there",
                                   "resume playback","pause the replay","stop","start the search"})
            words.append(QStringLiteral("%1 %2").arg(QLatin1String(link),QLatin1String(action)));
    words.removeDuplicates();
    return words;
}

QStringList LocalScopedWindowVoicePhrases() {
    // All channels, both access roles, exclusions, competing destinations
    // and corrections remain alternatives. No full demonstration scripts.
    auto words=QStringLiteral(
        "for passes|for the passes|for the first pass|for the current pass|for the selected pass|for all passes|"
        "passes that|passes which|have to|write|right steering|write steering|modify steering|read steering|"
        "change steering|change brake|modify brake|read brake|write brake|change gas|modify gas|read gas|"
        "write gas|"
        "brake inputs|brake input|gas inputs|steering inputs|read only|steer inputs|acceleration inputs|"
        "accelerator inputs|"
        "except the first matching pass|except the first matching one|except the last matching pass|"
        "except the first enabled pass|except the last enabled pass|set the window|set windows|pass window|"
        "set their window|"
        "the whole run|from the start|from half a second|from five hundred milliseconds|from the end|"
        "one second before|"
        "just before|just after|before the next|after the next|first checkpoint|next checkpoint|"
        "previous checkpoint|"
        "last checkpoint|current checkpoint|checkpoint time|to that checkpoint|until that checkpoint|the finish|"
        "and then|then go|then jump|then move|then seek|go to its end|go to its start|to the window start|"
        "to the window end|go there|to the middle|the start|the end|later|pause|play|start the search|"
        "begin the search|"
        "instead|do not|not that one|cancel|don't|no wait|actually|stop|no|forget it|never mind|[unk]"
    ).split(u'|');
    for (const auto &number : SmallWords() + TensWords())
        words.append(QStringLiteral("checkpoint ") + number);
    for (const char *channel : {"steering","brake","gas","acceleration"})
        for (const char *access : {"writing","reading"})
            words.append(QStringLiteral("for %1 %2 passes").arg(QLatin1String(channel),QLatin1String(access)));
    words+=QStringLiteral(
        "then move the play head|move play head to|the window end|the window start|the window middle|the replay|"
        "the play time|the end of the window|the beginning of that window|the first enabled one|the first matching one|"
        "the last matching one|the last enabled one|the last checkpoint|the first checkpoint|to that checkpoint|"
        "the second checkpoint|the third checkpoint|the fourth checkpoint|"
        "before the last|before the first|after the last|after the first"
    ).split(u'|');
    return words;
}

bool CorroborateReplayPlayback(const QString &ordinary, const QString &focused, const QString &independent) {
    QString reason;
    const auto plan = ParseLocalIntent(focused,reason);
    if (!plan || plan->action!=A::Seek || !plan->replayEvent ||
        plan->replayFollowup!=LocalReplayFollowup::PlayFromResolvedEvent ||
        !ConfirmShortVoiceIntent(*plan,independent)) return false;
    // A competing ordinary instruction, including a standalone seek, is
    // always a veto. Normalise only unparseable grammar-specific spellings;
    // neither the original number nor the continuation may be discarded.
    if (ParseLocalIntent(ordinary,reason)) return ConfirmShortVoiceIntent(*plan,ordinary);
    // Never use two unparseable readings to back each other up.
    if (!ParseLocalIntent(independent,reason)) return false;
    if (ConfirmShortVoiceIntent(*plan,ordinary)) return true;
    static const QRegularExpression plural(QStringLiteral(
        R"(\bcheckpoint numbers (?=[a-z]+ (?:and )?then ))"));
    auto corrected=ordinary;
    corrected.replace(plural,QStringLiteral("checkpoint number "));
    if (corrected!=ordinary && ConfirmShortVoiceIntent(*plan,corrected)) return true;
    const auto order=ReconcileSpokenReplayOrder(ordinary,independent);
    return order && ConfirmShortVoiceIntent(*plan,*order);
}

bool NeedsIndependentShortVoice(const LocalIntent &intent) {
    // Names resolved against a live list (strategy, target, pass type, setup,
    // run), option labels/values, pass moves, input shifts and new setup names are shown in the review
    // before anything changes, and the preview toggle is harmless; they need
    // no second decoder, whose free vocabulary misses those words.
    // A constrained decoder can drop a quantity altogether: a bare
    // "step back" or "the checkpoint" is not proof no qualifier was spoken.
    return intent.action == A::JumpBack || intent.action == A::Rewind || intent.action == A::ExportBest || intent.action == A::UndoExport ||
           intent.action == A::AttemptAlert || intent.action == A::RemoveAttemptAlert ||
           intent.action == A::HistorySelect ||
           intent.action == A::Step || intent.action == A::Seek || intent.action == A::Horizon ||
           intent.action == A::Speed || intent.action == A::AddInput || intent.action == A::JumpTab ||
           intent.action == A::PassWindow || intent.action == A::OpenHistoryCopy || intent.action == A::OpenFirstRun ||
           intent.action == A::BuildOnBest || intent.action == A::CompareFirstPickup ||
           intent.action == A::DeleteInputsAfter || intent.action == A::PassSetOne ||
           intent.action == A::PassRemove || intent.action == A::CpuWorkers ||
           intent.action == A::RestartEvery || intent.action == A::DeleteInputsBetween ||
           intent.action == A::Camera || intent.action == A::RestartAfterAttempts || intent.action == A::RestartOnStall;
}

std::optional<QString> ReconcileSpokenReplayOrder(const QString &restricted, const QString &independent) {
    // A literal replay end is not an "and". Only reparse one homophone
    // immediately before a heard "then", and require a real event seek on
    // its left plus the independently named exact same continuation.
    const auto heard=Normalize(restricted);
    static const QRegularExpression seam(QStringLiteral(R"(\bend then )"));
    const auto found=seam.match(heard);
    if (!found.hasMatch() || seam.match(heard,found.capturedEnd()).hasMatch()) return {};
    auto command=heard;
    command.replace(found.capturedStart(),3,QStringLiteral("and"));
    QString problem;
    const auto candidate=ReplayViewSequence(command,problem);
    const auto witness=ParseLocalIntent(independent,problem);
    if (!candidate || !witness || !candidate->replayEvent ||
        witness->replayFollowup!=LocalReplayFollowup::PlayFromResolvedEvent ||
        witness->replayEvent!=candidate->replayEvent) return {};
    return command;
}

bool ConfirmShortVoiceIntent(const LocalIntent &chosen, const QString &independent) {
    QString problem;
    auto other = ParseLocalIntent(independent, problem);
    // An actually parsed competing effect is not spelling noise. Only
    // repair an unreadable witness, not a different typed interpretation.
    if (!other) other=RepairScopedIndependentSpelling(chosen,independent);
    if (!other) other=RepairRegistryNumberWitness(chosen,independent);
    if (!other || chosen.action != other->action ||
        (chosen.action == A::Seek && chosen.argument != other->argument)) {
        const auto heard = Normalize(independent);
        // Observed free-model pronunciations of "ticks". They only
        // normalize as the final unit of the same complete Step, never
        // as a seconds/ms unit, plain number, or unrelated target.
        static const QRegularExpression stepTickSound(QStringLiteral(
            R"(^(step (?:back|backward|backwards|forward|forwards) [a-z0-9 -]{1,38}) (?:tex|tax|tics)$)"));
        if (chosen.action == A::Step) {
            const auto match = stepTickSound.match(heard);
            if (match.hasMatch()) other = ParseLocalIntent(match.captured(1) + QStringLiteral(" ticks"), problem);
        }
        if (chosen.action == A::Horizon) {
            static const QRegularExpression endSound(QStringLiteral(R"(^set (?:the )?search and to (.+)$)"));
            const auto match = endSound.match(heard);
            if (match.hasMatch())
                other = ParseLocalIntent(QStringLiteral("set search end to ") + match.captured(1), problem);
        }
        // An open recognizer may spell "tick N" as "take N". The chosen
        // parse must still explicitly say tick and agree on the count.
        if (chosen.action == A::Seek && chosen.argument.startsWith(QLatin1String("tick "))) {
            static const QRegularExpression tickSound(QStringLiteral(
                R"(^(go to|seek to|jump to) take ([a-z0-9 -]{1,38})$)"));
            const auto match = tickSound.match(heard);
            if (match.hasMatch()) other = ParseLocalIntent(match.captured(1)+QStringLiteral(" tick ")+match.captured(2), problem);
        }
    }
    if (!other || chosen.action != other->action) return false;
    switch (chosen.action) {
    case A::Rewind:
    case A::Step: case A::JumpTab: case A::Horizon: case A::BuildOnBest:
        return chosen.integer == other->integer;
    case A::Speed:
        return std::abs(chosen.rate - other->rate) < 1e-10;
    case A::PassWindow:
        return chosen.passWindow && other->passWindow && *chosen.passWindow == *other->passWindow;
    case A::OpenHistoryCopy:
        return chosen.openedReplaySeek==other->openedReplaySeek;
    case A::OpenFirstRun: case A::JumpBack:
        return true;
    case A::SetStrategy: case A::SetTarget:
        return chosen.argument == other->argument;
    case A::DeleteInputsAfter: case A::PassRemove: case A::CpuWorkers:
        return chosen.integer == other->integer;
    case A::ExportBest: case A::UndoExport:
    case A::AttemptAlert: case A::RemoveAttemptAlert:
    case A::HistorySelect:
    case A::PassSetOne: case A::PassMove: case A::DeleteInputsBetween: case A::ShiftInputs:
        return chosen.integer == other->integer && chosen.argument == other->argument;
    case A::RestartEvery: case A::Camera: case A::PreviewAttempts: case A::RestartAfterAttempts: case A::RestartOnStall:
        return chosen.integer == other->integer;
    case A::SetOption:
        return chosen.integer == other->integer && chosen.argument == other->argument &&
               chosen.optionValue == other->optionValue;
    case A::SelectRun: case A::SetupUse: case A::SetupSave:
        return chosen.argument == other->argument;
    case A::PassAdd:
        return chosen.argument == other->argument;
    case A::CompareFirstPickup:
        return chosen.pickupReference==other->pickupReference;
    case A::Seek:
        if (chosen.replayFollowup != other->replayFollowup) return false;
        if (chosen.replayChoice || other->replayChoice) return chosen.replayChoice == other->replayChoice;
        return chosen.replayEvent || other->replayEvent ? chosen.replayEvent == other->replayEvent
                                                     : chosen.argument == other->argument;
    case A::AddInput: {
        const auto a = ParseInputScript(chosen.argument.toStdString());
        const auto b = ParseInputScript(other->argument.toStdString());
        if (!a || !b || a.commands.size() != b.commands.size()) return false;
        for (std::size_t i = 0; i < a.commands.size(); ++i) {
            const auto &x = a.commands[i], &y = b.commands[i];
            if (x.userTimeMs != y.userTimeMs || x.action != y.action ||
                x.value.kind != y.value.kind || x.value.switchState != y.value.switchState ||
                x.value.analog != y.value.analog) return false;
        }
        return true;
    }
    default:
        return false;
    }
}

QStringList LocalExamples(const QString &prefix, int limit) {
    const QString query = Normalize(prefix.left(256));
    QStringList out;
    for (const Spec &spec : kCommands) {
        if (out.size() >= limit) break;
        if (query.isEmpty() || QLatin1String(spec.example).contains(query, Qt::CaseInsensitive) ||
            QLatin1String(spec.phrases).contains(query) || QLatin1String(spec.id).contains(query)) {
            out.append(QString::fromLatin1(spec.example));
        }
    }
    return out;
}

namespace {
// A seek target must be one whole place the viewer's own Go to reads. Try it
// on a long synthetic race with every checkpoint and a finish, so only the
// wording decides: leftover words ("tab three and tell me ...") never reach
// the viewer as a partly understood request.
bool IsWholeGoToTarget(const QString &target) {
    static const viewer::GoToContext everywhere = [] {
        viewer::GoToContext context;
        context.durationMs = 24LL * 3600 * 1000;
        context.currentMs = context.durationMs / 2;
        for (int i = 1; i <= 9999; ++i)
            context.marks.push_back({context.currentMs - 10000 + i, i, false});
        context.marks.push_back({context.durationMs - 10, 0, true});
        return context;
    }();
    return viewer::ResolveGoTo(target, everywhere).timeMs.has_value();
}
}  // namespace

namespace {
// A spoken name followed by a retraction ("... no wait") is not a name.
bool EndsRetracted(const QString &name) {
    for (const char *tail : {" no wait", " cancel", " no cancel", " never mind", " forget it", " wait no"})
        if (name.endsWith(QLatin1String(tail))) return true;
    return false;
}
}  // namespace

static const QString kNoLocalMatch = QStringLiteral("No match. Type help or choose an example below.");
static std::optional<LocalIntent> ParseLegacyIntent(const QString &raw, QString &problem) {
    problem.clear();
    if (raw.size() > 256 || raw.contains(u'\n') || raw.contains(u'\r') ||
        raw.contains(QChar::Null) || raw.contains(QChar::LineSeparator) ||
        raw.contains(QChar::ParagraphSeparator)) {
        problem = kOneShortCommand;
        return {};
    }
    QString normalized = Normalize(raw);
    if (normalized == QStringLiteral("show the active strategy’s settings"))
        normalized = QStringLiteral("show the active strategy's settings");
    if (normalized == QStringLiteral("what is the current search’s best result"))
        normalized = QStringLiteral("what is the current search's best result");
    if (normalized.startsWith(QLatin1String("export the best ")) ||
        normalized.startsWith(QLatin1String("export best ")) ||
        normalized.startsWith(QLatin1String("save the best inputs")) ||
        normalized.startsWith(QLatin1String("save best inputs"))) {
        static const QRegularExpression request(QStringLiteral(
                R"(^(?:export|save) (?:the )?best inputs(?: as ([a-z0-9]+(?: [a-z0-9]+){0,4}))?$)"));
        static const QRegularExpression reserved(QStringLiteral(
                R"(\b(?:and|then|wait|stop|no|cancel|instead|actually|never|mind|forget|or|overwrite|to|into|from|under|dot|slash|backslash|folder|directory|path)\b)"));
        const auto match = request.match(normalized);
        const auto label = match.captured(1);
        if (!match.hasMatch() || label.size() > 32 || EndsRetracted(label) || reserved.match(label).hasMatch()) {
            problem = kLabelsNotPaths;
            return {};
        }
        return LocalIntent{A::ExportBest, label};
    }
    if (auto compare=CheckpointComparison(normalized)) return compare;
    if (auto sequence=OpenReplaySequence(normalized)) return sequence;
    if (auto sequence=ReplayViewSequence(normalized,problem)) return sequence;
    if (!problem.isEmpty()) return {};
    if (auto replay = ReplayEventIntent(normalized)) return replay;
    static const QStringList choices{QStringLiteral("last"), QStringLiteral("first"), QStringLiteral("second"),
        QStringLiteral("third"), QStringLiteral("fourth"), QStringLiteral("fifth"), QStringLiteral("sixth")};
    static const QRegularExpression choiceWord(QStringLiteral(
        R"(^(?:the )?(last|first|second|third|fourth|fifth|sixth)(?: one| pickup| option)?$)"));
    if (const auto option = choiceWord.match(normalized); option.hasMatch()) {
        LocalIntent answer{A::Seek, QString()};
        answer.replayChoice = static_cast<int>(choices.indexOf(option.captured(1)));
        return answer;
    }
    for (const Spec &spec : kCommands) {
        if (!HasPhrase(spec, normalized)) continue;
        LocalIntent intent{spec.action, {}};
        if (spec.action == A::Step)
            intent.integer = normalized == QLatin1String("step back") || normalized == QLatin1String("previous tick") ? -1 : 1;
        if (spec.action == A::CueMode)
            intent.integer = normalized.contains(QLatin1String("still")) ? 1 : normalized.contains(QLatin1String("cues")) ? 2 : 0;
        if (spec.action == A::OptionsList)
            intent.argument = normalized.contains(QLatin1String("target")) ? QStringLiteral("target")
                            : normalized.contains(QLatin1String("pass")) ? QStringLiteral("pass") : QStringLiteral("strategy");
        if (spec.action == A::Trajectory) intent.integer = normalized.endsWith(QLatin1String(" on")) ? 1 : 0;
        if (spec.action == A::Whiteboard)
            intent.integer = normalized.startsWith(QLatin1String("start")) || normalized.startsWith(QLatin1String("open")) ? 1 : 0;
        if (spec.action == A::DrawingsVisible) intent.integer = normalized.startsWith(QLatin1String("show")) ? 1 : 0;
        if (spec.action == A::TimeUnit)
            intent.argument = normalized.contains(QLatin1String("milli")) ? QStringLiteral("ms")
                            : normalized.contains(QLatin1String("clock")) || normalized.contains(QLatin1String("minutes"))
                            ? QStringLiteral("clock") : QStringLiteral("seconds");
        if (spec.action == A::HideAllPanels) intent.integer = normalized.startsWith(QLatin1String("hide")) ? 1 : 0;
        if (spec.action == A::RandomizeSeeds)
            intent.integer = normalized.contains(QLatin1String("turn off")) || normalized.contains(QLatin1String("same")) ||
                             normalized.contains(QLatin1String("fixed")) ? 0 : 1;
        if (spec.action == A::ImprovementSound)
            intent.argument = normalized.contains(QLatin1String("first")) ? QStringLiteral("first")
                    : normalized.contains(QLatin1String("turn off")) || normalized.startsWith(QLatin1String("no "))
                    ? QStringLiteral("off") : QStringLiteral("every");
        if (spec.action == A::Camera)
            intent.integer = normalized.contains(QLatin1String("far")) ? 1 : normalized.contains(QLatin1String("near")) ? 2 : 3;
        if (spec.action == A::PreviewAttempts)
            intent.integer = normalized.startsWith(QLatin1String("turn off")) || normalized.startsWith(QLatin1String("stop")) ? 0 : 1;
        if (spec.action == A::BuildOnBest)
            intent.integer = normalized.startsWith(QLatin1String("turn on ")) ||
                             normalized.startsWith(QLatin1String("enable ")) ? 1 : 0;
        return intent;
    }
    static const QRegularExpression about(QStringLiteral(R"(^what can i (?:say|do) (?:about|with|for) (?:the )?([a-z ]{2,30})$)"));
    if (const auto match = about.match(normalized); match.hasMatch())
        return LocalIntent{A::ExamplesAbout, match.captured(1).trimmed()};
    for (const char *intro : {"explain ", "what is ", "what are ", "how do i ", "how to ", "help with ", "help "}) {
        if (!normalized.startsWith(QLatin1String(intro))) continue;
        const QString query = normalized.mid(QLatin1String(intro).size()).trimmed();
        // "help with steering and start the search": the topic must not
        // hide a second command that would be silently dropped.
        static const QRegularExpression joint(QStringLiteral(R"( (?:and then|and|then) )"));
        for (auto it = joint.globalMatch(query); it.hasNext();) {
            QString ignored;
            const auto rest = ParseLocalIntent(query.mid(it.next().capturedEnd()), ignored);
            if (rest && rest->action != A::Explain) {
                problem = kAskOneThing;
                return {};
            }
        }
        // "what are some pass commands": the commands about a topic.
        static const QRegularExpression commandsAbout(QStringLiteral(R"(^(?:some|the|all|any|all the)?\s*([a-z ]{2,30}?) (?:commands|voice commands|phrases)$)"));
        if (const auto m = commandsAbout.match(query); m.hasMatch() && !m.captured(1).trimmed().isEmpty()) {
            // A noun before "commands" is singular ("pass commands"); topics are plural ("about passes").
            QString topic = m.captured(1).trimmed();
            if (!topic.contains(u' ') && (!topic.endsWith(u's') || topic.endsWith(QLatin1String("ss"))))
                topic += (topic.endsWith(u's') || topic.endsWith(u'x') || topic.endsWith(QLatin1String("ch")) || topic.endsWith(QLatin1String("sh"))) ? QStringLiteral("es") : QStringLiteral("s");
            return LocalIntent{A::ExamplesAbout, topic};
        }
        if (query.size() >= 2) return LocalIntent{A::Explain, query};
    }
    if (auto window = PassWindowIntent(normalized, problem)) return window;
    if (!problem.isEmpty()) return {};
    if (const auto subset=ParseBrakeWriterExclusion(normalized))
        return LocalIntent{A::PassDisable, QStringLiteral("brake"), static_cast<int>(*subset)};
    const QString text = (normalized.contains(QLatin1String("point ")) ||
                          normalized.endsWith(QLatin1String(" second")) ||
                          normalized.endsWith(QLatin1String(" seconds")) ||
                          normalized.endsWith(QLatin1String(" milliseconds")) ||
                          normalized.endsWith(QLatin1String(" millisecond")) ||
                          normalized.contains(QLatin1String(" at ")) ||
                          normalized.contains(QLatin1String("inputs after ")) ||
                          normalized.startsWith(QLatin1String("restart ")) ||
                          normalized.startsWith(QLatin1String("ping me ")) ||
                          normalized.startsWith(QLatin1String("notify me ")) ||
                          normalized.contains(QLatin1String("inputs after ")) ||
                          normalized.startsWith(QLatin1String("change the ")) || normalized.startsWith(QLatin1String("set the steer")))
            ? SpokenArguments(normalized) : normalized;
    static const QRegularExpression passes(QStringLiteral(
            R"(^(disable|enable|turn off|turn on|list|show|which) (all )?(?:modifier )?passes (?:that |which )?(modify|write|write to|change|read) (?:the )?(brake|steering|acceleration|accelerate|gas) inputs?$)"));
    if (const auto match = passes.match(text); match.hasMatch()) {
        const auto verb = match.captured(1);
        const auto channel = match.captured(4);
        const A action = verb == QLatin1String("disable") || verb == QLatin1String("turn off") ? A::PassDisable
                : verb == QLatin1String("enable") || verb == QLatin1String("turn on") ? A::PassEnable : A::PassList;
        if (action != A::PassList && match.captured(2).isEmpty()) {
            problem = kAskAllPasses;
            return {};
        }
        LocalIntent intent{action, channel};
        intent.predicate.access = match.captured(3) == QLatin1String("read")
                ? ModifierAccess::Reads : ModifierAccess::Writes;
        intent.predicate.channel = channel == QLatin1String("brake") ? ModifierChannel::Brake
                : channel == QLatin1String("steering") ? ModifierChannel::Steering
                : channel == QLatin1String("gas") ? ModifierChannel::Gas : ModifierChannel::Accelerate;
        return intent;
    }
    // Option names are resolved against the live tab's own lists at dispatch.
    static const QRegularExpression option(QStringLiteral(
            R"(^(?:set|change|switch) (?:the )?(?:search )?(strategy|algorithm|target) to ([a-z0-9][a-z0-9 ()+/-]{1,59})$)"));
    if (const auto match = option.match(normalized); match.hasMatch())
    {
        if (EndsRetracted(match.captured(2))) { problem = kCancelled; return {}; }
        return LocalIntent{match.captured(1) == QLatin1String("target") ? A::SetTarget : A::SetStrategy,
                           match.captured(2).trimmed()};
    }
    // Passes by their number in the Passes list (1 = first). Numbers are
    // checked against the live list at dispatch.
    const auto ordinal = [](const QString &spoken) {
        const auto n = SpokenNumber(spoken);
        static const QRegularExpression small(QStringLiteral(R"(^[1-9][0-9]{0,2}$)"));
        return small.match(n).hasMatch() ? n.toInt() : 0;
    };
    // One registered option of the strategy, the target or pass N. The field
    // and its value kind are resolved against the live setup at dispatch.
    static const QRegularExpression setOption(QStringLiteral(
            R"(^set (?:the )?(strategy|target|pass ([a-z0-9 -]{1,24}?)) option (.{1,40}?) to (.{1,30})$)"));
    if (const auto match = setOption.match(normalized); match.hasMatch()) {
        int owner = match.captured(1) == QLatin1String("strategy") ? 0 : match.captured(1) == QLatin1String("target") ? -1 : 0;
        if (match.captured(1).startsWith(QLatin1String("pass"))) {
            owner = ordinal(match.captured(2));
            if (!owner) {
                problem = QStringLiteral("Name a pass by its number in Passes, from 1.");
                return {};
            }
        }
        auto value = match.captured(4).trimmed();
        static const QHash<QString, QString> words{{QStringLiteral("on"), QStringLiteral("true")},
            {QStringLiteral("off"), QStringLiteral("false")}, {QStringLiteral("true"), QStringLiteral("true")},
            {QStringLiteral("false"), QStringLiteral("false")}, {QStringLiteral("yes"), QStringLiteral("true")},
            {QStringLiteral("no"), QStringLiteral("false")}};
        static const QRegularExpression number(QStringLiteral(
                R"(^(minus |-)?([0-9]{1,9}(?:\.[0-9]{1,6})?) ?(ms|milliseconds?|s|seconds?)?$)"));
        if (words.contains(value)) {
            value = words.value(value);
        } else {
            const auto unitless = SpokenArguments(value);
            const auto m = number.match(unitless);
            if (!m.hasMatch()) {
                problem = QStringLiteral("Say on, off or a number for the option value.");
                return {};
            }
            const auto unit = m.captured(3);
            value = (m.captured(1).isEmpty() ? QString() : QStringLiteral("-")) + m.captured(2) +
                    (unit.isEmpty() ? QString() : unit.startsWith(u'm') ? QStringLiteral(" ms") : QStringLiteral(" s"));
        }
        LocalIntent intent{A::SetOption, match.captured(3).trimmed(), owner};
        intent.optionValue = value;
        return intent;
    }
    static const QRegularExpression onePass(QStringLiteral(
            R"(^(enable|disable|turn on|turn off) pass (?:number )?([a-z0-9 -]{1,24})$)"));
    if (const auto match = onePass.match(normalized); match.hasMatch()) {
        const auto verb = match.captured(1);
        const bool on = verb == QLatin1String("enable") || verb == QLatin1String("turn on");
        if (const int n = ordinal(match.captured(2)))
            return LocalIntent{A::PassSetOne, on ? QStringLiteral("on") : QStringLiteral("off"), n};
        problem = QStringLiteral("Name a pass by its number in Passes, from 1.");
        return {};
    }
    static const QRegularExpression openTas(QStringLiteral(R"(^open tas (?:number )?([a-z0-9 -]{1,24}?)( here| in this tab)?$)"));
    if (const auto match = openTas.match(normalized); match.hasMatch()) {
        if (const int n = ordinal(match.captured(1))) return LocalIntent{A::TasOpen, match.captured(2).isEmpty() ? QStringLiteral("new") : QStringLiteral("here"), n};
        problem = QStringLiteral("Say the TAS's number from ‘list every tas’.");
        return {};
    }
    static const QRegularExpression openHistoryGroup(QStringLiteral(
            R"(^(?:open|select) (?:the )?history search (?:number )?([a-z0-9 -]{1,24})$)"));
    if (const auto match = openHistoryGroup.match(normalized); match.hasMatch()) {
        if (const int n = ordinal(match.captured(1))) return LocalIntent{A::HistorySelect, QStringLiteral("search"), n};
        problem = QStringLiteral("Say the search's position in History, from 1.");
        return {};
    }
    static const QRegularExpression pickRow(QStringLiteral(R"(^(?:select|choose) history (?:result|row) (?:number )?([a-z0-9 -]{1,24})$)"));
    if (const auto match = pickRow.match(normalized); match.hasMatch()) {
        if (const int n = ordinal(match.captured(1))) return LocalIntent{A::HistorySelect, {}, n};
        problem = QStringLiteral("Say the row's number in History, from 1.");
        return {};
    }
    // integer = first pass, argument = "on|off:last"
    static const QRegularExpression passRange(QStringLiteral(
            R"(^(enable|disable|turn on|turn off) passes (?:from )?([a-z0-9 -]{1,24}?) (?:to|through) ([a-z0-9 -]{1,24})$)"));
    if (const auto match = passRange.match(normalized); match.hasMatch()) {
        const int first = ordinal(match.captured(2)), last = ordinal(match.captured(3));
        const bool on = match.captured(1) == QLatin1String("enable") || match.captured(1) == QLatin1String("turn on");
        if (first && last && first < last)
            return LocalIntent{A::PassRange, QStringLiteral("%1:%2").arg(on ? QStringLiteral("on") : QStringLiteral("off")).arg(last), first};
        problem = QStringLiteral("Say a range of pass numbers, the first lower.");
        return {};
    }
    static const QRegularExpression describePass(QStringLiteral(R"(^(?:describe|show) pass (?:number )?([a-z0-9 -]{1,24})$)"));
    if (const auto match = describePass.match(normalized); match.hasMatch()) {
        if (const int n = ordinal(match.captured(1))) return LocalIntent{A::PassDescribe, {}, n};
        problem = QStringLiteral("Name a pass by its number in Passes, from 1.");
        return {};
    }
    if (normalized == QLatin1String("where are results saved") || normalized == QLatin1String("where are the results saved") ||
        normalized == QLatin1String("which folder are results saved to") || normalized == QLatin1String("where do results go"))
        return LocalIntent{A::ResultsFolder, {}, 0};
    if (normalized == QLatin1String("choose the results folder") || normalized == QLatin1String("set the results folder") ||
        normalized == QLatin1String("change the results folder"))
        return LocalIntent{A::ResultsPicker, {}, 0};
    // argument: "<value>\x1f<column words>" (column words may be empty)
    static const QRegularExpression restartGoal(QStringLiteral(
        R"(^restart (?:the search )?when (?:the )?best reaches (-?[0-9]+(?:\.[0-9]+)?)(?: (?:in|on|for) (?:the )?([a-z0-9][a-z0-9 ()/-]{0,39}?)(?: column)?)?$)"));
    if (const auto match = restartGoal.match(normalized); match.hasMatch())
        return LocalIntent{A::RestartGoal, match.captured(1) + QChar(0x1f) + match.captured(2).trimmed(), 0};
    // integer: 1 next, -1 previous, 2 last, 0 first input event of the base
    static const QRegularExpression inputJump(QStringLiteral(R"(^(?:go to |jump to )?(?:the )?(next|previous|last|first) input(?: event)?$)"));
    if (const auto match = inputJump.match(normalized); match.hasMatch()) {
        const auto which = match.captured(1);
        return LocalIntent{A::InputJump, {}, which == QLatin1String("next") ? 1 : which == QLatin1String("previous") ? -1
                                              : which == QLatin1String("last") ? 2 : 0};
    }
    static const QRegularExpression dupPass(QStringLiteral(R"(^(duplicate|copy|reset) pass (?:number )?([a-z0-9 -]{1,24}?)(?: to (?:its )?defaults?)?$)"));
    if (const auto match = dupPass.match(normalized); match.hasMatch()) {
        const bool reset = match.captured(1) == QLatin1String("reset");
        if (!reset && normalized.contains(QLatin1String(" to "))) { problem = QStringLiteral("Duplicate one pass by its number."); return {}; }
        if (const int n = ordinal(match.captured(2))) return LocalIntent{reset ? A::PassReset : A::PassDuplicate, {}, n};
        problem = QStringLiteral("Name a pass by its number in Passes, from 1.");
        return {};
    }
    static const QRegularExpression tabName(QStringLiteral(R"(^(?:switch to|go to|show) (?:the )?([a-z0-9][a-z0-9 ()+/'-]{0,39}) tab$)"));
    if (const auto match = tabName.match(normalized); match.hasMatch() && !match.captured(1).startsWith(QLatin1String("next")) &&
        !match.captured(1).startsWith(QLatin1String("previous"))) {
        // A replay request scoped to another tab is not a request to
        // switch to a tab named "third checkpoint in the other".
        static const QRegularExpression nested(QStringLiteral(
            R"(\bcheck ?point\b.*\b(?:in|on|of|from|then|at)\b)"));
        if (nested.match(match.captured(1)).hasMatch()) {
            problem = kSwitchTabsFirst;
            return {};
        }
        return LocalIntent{A::TabByName, match.captured(1).trimmed()};
    }
    static const QRegularExpression removePass(QStringLiteral(R"(^(?:remove|delete) pass (?:number )?([a-z0-9 -]{1,24})$)"));
    if (const auto match = removePass.match(normalized); match.hasMatch()) {
        if (const int n = ordinal(match.captured(1))) return LocalIntent{A::PassRemove, {}, n};
        problem = QStringLiteral("Name a pass by its number in Passes, from 1.");
        return {};
    }
    static const QRegularExpression movePass(QStringLiteral(
            R"(^move pass (?:number )?([a-z0-9 -]{1,24}?) to (?:position |place )?([a-z0-9 -]{1,24})$)"));
    if (const auto match = movePass.match(normalized); match.hasMatch()) {
        const int from = ordinal(match.captured(1)), to = ordinal(match.captured(2));
        if (from && to) return LocalIntent{A::PassMove, QString::number(to), from};
        problem = QStringLiteral("Say which pass number moves to which position.");
        return {};
    }
    static const QRegularExpression addPass(QStringLiteral(R"(^add (?:a |an |one )?([a-z0-9][a-z0-9 ()+/-]{1,49}?) pass$)"));
    if (const auto match = addPass.match(normalized); match.hasMatch())
    {
        if (EndsRetracted(match.captured(1))) { problem = kCancelled; return {}; }
        return LocalIntent{A::PassAdd, match.captured(1).trimmed()};
    }
    static const QRegularExpression workers(QStringLiteral(
            R"(^(?:use|search with|set (?:the )?cpu workers to) ([a-z0-9 -]{1,24}?)(?: cpu workers?| workers?| threads?)?$)"));
    if (const auto match = workers.match(normalized); match.hasMatch() &&
        (normalized.endsWith(QLatin1String("workers")) || normalized.endsWith(QLatin1String("worker")) ||
         normalized.endsWith(QLatin1String("threads")) || normalized.startsWith(QLatin1String("set ")))) {
        if (const int n = ordinal(match.captured(1))) return LocalIntent{A::CpuWorkers, {}, n};
        problem = QStringLiteral("Say a whole number of CPU workers.");
        return {};
    }
    static const QRegularExpression renameTas(QStringLiteral(R"(^rename (?:this|the) tas (?:to|as) ([a-z0-9][a-z0-9 ()+/'-]{0,39})$)"));
    if (const auto match = renameTas.match(normalized); match.hasMatch()) {
        if (EndsRetracted(match.captured(1))) { problem = kCancelled; return {}; }
        return LocalIntent{A::TasRename, match.captured(1).trimmed()};
    }
    static const QRegularExpression renameTab(QStringLiteral(R"(^rename (?:this|the) tab (?:to|as) ([a-z0-9][a-z0-9 ()+/'-]{0,39})$)"));
    if (const auto match = renameTab.match(normalized); match.hasMatch()) {
        if (EndsRetracted(match.captured(1))) { problem = kCancelled; return {}; }
        return LocalIntent{A::TabRename, match.captured(1).trimmed()};
    }
    // Dock panels by a closed list of spoken names (ids are the window's own).
    static const QRegularExpression panel(QStringLiteral(
            R"(^(show|open|close|hide) (?:the )?([a-z ]{3,24}?) panel$)"));
    if (const auto match = panel.match(normalized); match.hasMatch()) {
        static const QHash<QString, QString> panels{
            {QStringLiteral("passes"), QStringLiteral("passes")}, {QStringLiteral("target"), QStringLiteral("target")},
            {QStringLiteral("search"), QStringLiteral("search")}, {QStringLiteral("results"), QStringLiteral("results")},
            {QStringLiteral("search controls"), QStringLiteral("searchControls")},
            {QStringLiteral("history"), QStringLiteral("history")}, {QStringLiteral("inputs"), QStringLiteral("inputs")},
            {QStringLiteral("base"), QStringLiteral("base")}, {QStringLiteral("base inputs"), QStringLiteral("base")},
            {QStringLiteral("playback"), QStringLiteral("playback")}, {QStringLiteral("telemetry"), QStringLiteral("telemetry")},
            {QStringLiteral("splits"), QStringLiteral("splits")}, {QStringLiteral("help"), QStringLiteral("help")},
            {QStringLiteral("camera"), QStringLiteral("camera")}, {QStringLiteral("drawings"), QStringLiteral("drawings")},
            {QStringLiteral("whiteboard"), QStringLiteral("whiteboard")}, {QStringLiteral("attempts"), QStringLiteral("attempts")},
            {QStringLiteral("triggers"), QStringLiteral("triggers")}, {QStringLiteral("code"), QStringLiteral("code")},
            {QStringLiteral("conditions"), QStringLiteral("conditions")},
            {QStringLiteral("graphics"), QStringLiteral("graphics")}, {QStringLiteral("tas"), QStringLiteral("tases")},
            {QStringLiteral("tas list"), QStringLiteral("tases")}, {QStringLiteral("race"), QStringLiteral("race")},
            {QStringLiteral("race view"), QStringLiteral("race")}, {QStringLiteral("manual drive"), QStringLiteral("manualDrive")},
            {QStringLiteral("driving"), QStringLiteral("manualDrive")}, {QStringLiteral("live tas"), QStringLiteral("liveTas")}};
        const auto id = panels.value(match.captured(2));
        if (id.isEmpty()) {
            problem = QStringLiteral("No panel named that.");
            return {};
        }
        const bool show = match.captured(1) == QLatin1String("show") || match.captured(1) == QLatin1String("open");
        return LocalIntent{show ? A::ShowPanel : A::HidePanel, id};
    }
    // Display preferences: a closed list; integer = on/off.
    static const QRegularExpression toggle(QStringLiteral(
            R"(^(turn on|turn off|show|hide) (?:the )?(eco mode|checkpoint numbers|other tabs' cars|other tab cars|ghost cars|targets through blocks|race view)$)"));
    if (const auto match = toggle.match(normalized); match.hasMatch()) {
        static const QHash<QString, QString> keys{
            {QStringLiteral("eco mode"), QStringLiteral("ecoMode")},
            {QStringLiteral("checkpoint numbers"), QStringLiteral("checkpointNumbers")},
            {QStringLiteral("other tabs' cars"), QStringLiteral("tabGhosts")}, {QStringLiteral("other tab cars"), QStringLiteral("tabGhosts")},
            {QStringLiteral("ghost cars"), QStringLiteral("tabGhosts")},
            {QStringLiteral("targets through blocks"), QStringLiteral("drawTargetsThroughBlocks")},
            {QStringLiteral("race view"), QStringLiteral("viewerVisible")}};
        const bool on = match.captured(1) == QLatin1String("turn on") || match.captured(1) == QLatin1String("show");
        return LocalIntent{A::TogglePreference, keys.value(match.captured(2)), on ? 1 : 0};
    }
    if (normalized == QLatin1String("show the trajectory") || normalized == QLatin1String("hide the trajectory"))
        return LocalIntent{A::Trajectory, {}, normalized.startsWith(QLatin1String("show")) ? 1 : 0};
    // Saved setups by their name in Edit > Setups.
    static const QRegularExpression useSetup(QStringLiteral(R"(^(?:use|apply|load) (?:the |my )?(.{1,40}?) setup$)"));
    if (const auto match = useSetup.match(normalized); match.hasMatch() && match.captured(1) != QLatin1String("this"))
    {
        if (EndsRetracted(match.captured(1))) { problem = kCancelled; return {}; }
        return LocalIntent{A::SetupUse, match.captured(1).trimmed()};
    }
    static const QRegularExpression saveSetup(QStringLiteral(R"(^save (?:this|the current) setup as ([a-z0-9][a-z0-9 ()+/'-]{0,39})$)"));
    if (const auto match = saveSetup.match(normalized); match.hasMatch())
    {
        if (EndsRetracted(match.captured(1))) { problem = kCancelled; return {}; }
        return LocalIntent{A::SetupSave, match.captured(1).trimmed()};
    }
    // A run by its name in the run list (base, preview, a result...).
    static const QRegularExpression run(QStringLiteral(
            R"(^(?:show|select|view) (?:the )?([a-z0-9][a-z0-9 #()+/-]{0,40}?) run$)"));
    if (const auto match = run.match(normalized); match.hasMatch())
    {
        if (EndsRetracted(match.captured(1))) { problem = kCancelled; return {}; }
        return LocalIntent{A::SelectRun, match.captured(1).trimmed()};
    }
    // Absolute attempts on the already-running search. "N more" and
    // combined alternatives are not interchangeable with that threshold.
    static const QRegularExpression notifyAttempts(QStringLiteral(
            R"(^(?:ping|notify) me (?:at|when (?:this|the) search reaches) ([1-9][0-9]{0,8}) (?:attempts|iterations)$)"));
    if (const auto match = notifyAttempts.match(text); match.hasMatch())
        return LocalIntent{A::AttemptAlert, {}, match.captured(1).toInt()};
    static const QRegularExpression afterAttempts(QStringLiteral(
            R"(^restart (?:the search )?(?:after|every) ([0-9]{2,9}) attempts$)"));
    if (const auto match = afterAttempts.match(text); match.hasMatch())
        return LocalIntent{A::RestartAfterAttempts, {}, match.captured(1).toInt()};
    static const QRegularExpression stall(QStringLiteral(
            R"(^restart (?:the search )?after ([0-9]{1,4}) ?(seconds?|minutes?|hours?) without (?:an )?improvement$)"));
    if (const auto match = stall.match(text); match.hasMatch()) {
        const auto unit = match.captured(2);
        const qint64 seconds = match.captured(1).toLongLong() * (unit.startsWith(u'h') ? 3600 : unit.startsWith(u'm') ? 60 : 1);
        if (seconds >= 10 && seconds < 100 * 3600) return LocalIntent{A::RestartOnStall, {}, static_cast<int>(seconds)};
        problem = QStringLiteral("Use 10 seconds to 99 hours.");
        return {};
    }
    static const QRegularExpression every(QStringLiteral(
            R"(^restart (?:the search )?every ([0-9]{1,4}) ?(seconds?|minutes?|hours?)$)"));
    if (const auto match = every.match(text); match.hasMatch()) {
        const auto unit = match.captured(2);
        const qint64 seconds = match.captured(1).toLongLong() *
                (unit.startsWith(u'h') ? 3600 : unit.startsWith(u'm') ? 60 : 1);
        if (seconds >= 10 && seconds < 100 * 3600) return LocalIntent{A::RestartEvery, {}, static_cast<int>(seconds)};
        problem = QStringLiteral("Restart every 10 seconds to 99 hours.");
        return {};
    }
    // A read of the base's lines in a range: integer = from ms, argument = to ms.
    static const QRegularExpression readRange(QStringLiteral(
            R"(^(?:show|read|list) (?:the )?inputs (?:between|from) (.{1,30}?) (?:and|to) (.{1,30}?) ?(?:s|seconds?)$)"));
    if (const auto match = readRange.match(normalized); match.hasMatch()) {
        static const QRegularExpression plain(QStringLiteral(R"(^[0-9]{1,6}(?:\.[0-9]{1,3})?$)"));
        const auto bound = [](QString side) -> std::optional<qint64> {
            side = SpokenArguments(side + QStringLiteral(" seconds"));
            side.chop(8);
            if (!plain.match(side).hasMatch()) return {};
            return std::llround(side.toDouble() * 1000.0);
        };
        const auto from = bound(match.captured(1)), to = bound(match.captured(2));
        if (from && to && *from <= *to && *to <= kMaximumSimulationHorizonMs)
            return LocalIntent{A::InputsBetween, QString::number(*to), static_cast<int>(*from)};
        problem = QStringLiteral("Say two times, the first not later.");
        return {};
    }
    // Each bound is read on its own: "one and two" is two numbers here.
    static const QRegularExpression between(QStringLiteral(
            R"(^(?:delete|remove) (?:all )?(?:the )?inputs (?:between|from) (.{1,30}?) (?:and|to) (.{1,30}?) ?(?:s|seconds?)$)"));
    if (const auto match = between.match(normalized); match.hasMatch()) {
        static const QRegularExpression plain(QStringLiteral(R"(^[0-9]{1,6}(?:\.[0-9]{1,3})?$)"));
        const auto bound = [](QString side) -> std::optional<qint64> {
            side = SpokenArguments(side + QStringLiteral(" seconds"));
            side.chop(8);
            if (!plain.match(side).hasMatch()) return {};
            return std::llround(side.toDouble() * 1000.0);
        };
        const auto from = bound(match.captured(1)), to = bound(match.captured(2));
        if (from && to && *from % 10 == 0 && *to % 10 == 0 && *from < *to && *to <= kMaximumSimulationHorizonMs)
            return LocalIntent{A::DeleteInputsBetween, QString::number(*to), static_cast<int>(*from)};
        problem = QStringLiteral("Use two 10 ms-aligned times, the first earlier.");
        return {};
    }
    // Shift every input after a time by a signed amount: integer = after ms,
    // argument = delta ms.
    static const QRegularExpression shift(QStringLiteral(
            R"(^(?:shift|move) (?:all )?(?:the )?inputs after ([0-9]{1,6}(?:\.[0-9]{1,3})?) ?(?:s|seconds?)? (?:by|later by|earlier by) (minus |-)?([0-9]{1,6}(?:\.[0-9]{1,3})?) ?(ms|milliseconds?|s|seconds?)$)"));
    if (const auto match = shift.match(text); match.hasMatch()) {
        const qint64 after = std::llround(match.captured(1).toDouble() * 1000.0);
        const bool ms = match.captured(4).startsWith(u'm');
        qint64 delta = std::llround(match.captured(3).toDouble() * (ms ? 1.0 : 1000.0));
        if (!match.captured(2).isEmpty() || normalized.contains(QLatin1String(" earlier by "))) delta = -delta;
        if (after % 10 == 0 && delta % 10 == 0 && delta != 0 && after <= kMaximumSimulationHorizonMs &&
            std::abs(delta) <= 60000)
            return LocalIntent{A::ShiftInputs, QString::number(delta), static_cast<int>(after)};
        problem = QStringLiteral("Use a 10 ms-aligned time and a nonzero 10 ms-aligned shift up to 60 s.");
        return {};
    }
    // The CPU simulation backends only (GPU choice stays in the app).
    static const QRegularExpression backend(QStringLiteral(
            R"(^use (?:the )?(reference|exact|optimized cpu|optimised cpu|multi threaded cpu|multithreaded cpu|multi-threaded cpu) (?:simulation|backend|engine)$)"));
    if (const auto match = backend.match(normalized); match.hasMatch()) {
        const auto name = match.captured(1);
        const auto id = name == QLatin1String("reference") || name == QLatin1String("exact") ? QStringLiteral("reference")
                      : name.startsWith(QLatin1String("optimi")) ? QStringLiteral("optimized-cpu")
                      : QStringLiteral("multi-threaded-cpu");
        return LocalIntent{A::SetBackend, id};
    }
    // integer = time ms
    static const QRegularExpression deleteAt(QStringLiteral(
            R"(^(?:delete|remove) (?:the |all )?inputs? at ([0-9]{1,6}(?:\.[0-9]{1,3})?) ?(?:s|seconds?)?$)"));
    if (const auto match = deleteAt.match(text); match.hasMatch()) {
        const qint64 at = std::llround(match.captured(1).toDouble() * 1000.0);
        if (at % 10 == 0 && at <= kMaximumSimulationHorizonMs) return LocalIntent{A::DeleteInputsAt, {}, static_cast<int>(at)};
        problem = QStringLiteral("Use a 10 ms-aligned time.");
        return {};
    }
    // integer = time ms, argument = "steer|gas:value"
    static const QRegularExpression change(QStringLiteral(
            R"(^(?:change|set) (?:the )?(steer|steering|gas)(?: input)? at ([0-9]{1,6}(?:\.[0-9]{1,3})?) ?(?:s|seconds?)? to (minus |-)?([0-9]{1,5})$)"));
    if (const auto match = change.match(text); match.hasMatch()) {
        const qint64 at = std::llround(match.captured(2).toDouble() * 1000.0);
        const int value = match.captured(4).toInt() * (match.captured(3).isEmpty() ? 1 : -1);
        if (at % 10 != 0 || std::abs(value) > 65536) {
            problem = QStringLiteral("Use a 10 ms-aligned time and a value from -65536 to 65536.");
            return {};
        }
        const auto verb = match.captured(1) == QLatin1String("gas") ? QStringLiteral("gas") : QStringLiteral("steer");
        return LocalIntent{A::ChangeInput, QStringLiteral("%1:%2").arg(verb).arg(value), static_cast<int>(at)};
    }
    static const QRegularExpression rewind(QStringLiteral(
            R"(^(?:rewind|go back|jump back)(?: by)? ([0-9]{1,3})(?:\.([0-9]{1,3}))? ?(ms|milliseconds?|s|seconds?)$)"));
    if (const auto match = rewind.match(text); match.hasMatch()) {
        const bool ms = match.captured(3).startsWith(u'm');
        if (ms && !match.captured(2).isEmpty()) {
            problem = QStringLiteral("Give milliseconds as a whole number.");
            return {};
        }
        const qint64 value = ms ? match.captured(1).toLongLong()
                                : match.captured(1).toLongLong() * 1000 + match.captured(2).leftJustified(3, u'0').toLongLong();
        if (value <= 0 || value % 10 != 0) {
            problem = QStringLiteral("Rewind by a 10 ms-aligned time.");
            return {};
        }
        return LocalIntent{A::Rewind, {}, static_cast<int>(value)};
    }
    static const QRegularExpression cut(QStringLiteral(
            R"(^(?:delete|remove) (?:all )?(?:the )?inputs after ([0-9]{1,6})(?:\.([0-9]{1,3}))? ?(ms|milliseconds?|s|seconds?)?$)"));
    if (const auto match = cut.match(text); match.hasMatch()) {
        const bool ms = match.captured(3).startsWith(u'm');
        if (ms && !match.captured(2).isEmpty()) {
            problem = QStringLiteral("Give milliseconds as a whole number.");
            return {};
        }
        const qint64 value = ms ? match.captured(1).toLongLong()
                                : match.captured(1).toLongLong() * 1000 + match.captured(2).leftJustified(3, u'0').toLongLong();
        if (value < 0 || value > kMaximumSimulationHorizonMs || value % 10 != 0) {
            problem = QStringLiteral("Use a 10 ms-aligned time inside the simulation clock.");
            return {};
        }
        return LocalIntent{A::DeleteInputsAfter, {}, static_cast<int>(value)};
    }
    static const QRegularExpression tab(QStringLiteral(R"(^(?:switch to |go to |select )?tab ([a-z0-9 -]{1,38})$)"));
    static const QRegularExpression count(QStringLiteral(R"(^[1-9][0-9]{0,4}$)"));
    if (const auto match = tab.match(text); match.hasMatch()) {
        const QString index = SpokenNumber(match.captured(1));
        if (count.match(index).hasMatch()) return LocalIntent{A::JumpTab, {}, index.toInt()};
        problem = QStringLiteral("Use a tab number starting at 1.");
        return {};
    }
    static const QRegularExpression step(QStringLiteral(R"(^(?:step|move) (?:(back|backward|backwards|forward|forwards) )?([a-z0-9 -]{1,38}?)(?: ticks?)?$)"));
    if (const auto match = step.match(text); match.hasMatch()) {
        const QString ticks = SpokenNumber(match.captured(2));
        if (!count.match(ticks).hasMatch()) {
            problem = QStringLiteral("Step by 1 to 99999 ticks.");
            return {};
        }
        const int sign = match.captured(1).startsWith(QLatin1String("back")) ? -1 : 1;
        LocalIntent intent{A::Step, {}, ticks.toInt() * sign};
        return intent;
    }
    static const QRegularExpression speed(QStringLiteral(
            R"(^(?:(?:set (?:the )?)?(?:playback )?speed (?:to )?|play at )([a-z -]{1,37}?|(?:[0-9]{1,4}(?:\.[0-9]{1,4})?|\.[0-9]{1,4}))(?:x| times| percent|%)?$)"));
    if (const auto match = speed.match(text); match.hasMatch()) {
        const QString word = match.captured(1);
        double value = word == QLatin1String("half") ? 0.5 : SpokenNumber(word).toDouble();
        if (text.endsWith(u'%') || text.endsWith(QLatin1String(" percent"))) value /= 100;
        if (std::isfinite(value) && value >= 0.01 && value <= 50.0)
            return LocalIntent{A::Speed, {}, 0, value};
        problem = QStringLiteral("Playback speed must be from 0.01x to 50x.");
        return {};
    }
    static const QRegularExpression seek(QStringLiteral(R"(^(?:go to |jump to |seek (?:to )?|skip to )(.+)$)"));
    static const QRegularExpression tooLong(QStringLiteral(R"([0-9]{10})"));
    const auto seekMatch = seek.match(text);
    if (seekMatch.hasMatch() || text == QLatin1String("next checkpoint") ||
        text == QLatin1String("previous checkpoint") || text.startsWith(QLatin1String("checkpoint "))) {
        QString target = seekMatch.hasMatch() ? seekMatch.captured(1) : text;
        if (target.startsWith(QLatin1String("take ")) || target.startsWith(QLatin1String("tech "))) {
            problem = QStringLiteral("Name a checkpoint, replay time, or tick.");
            return {};
        }
        if (target.endsWith(QLatin1String(" seconds"))) target.chop(8);
        else if (target.endsWith(QLatin1String(" second"))) target.chop(7);
        if (target == QLatin1String("the start")) target = QStringLiteral("start");
        if (target.startsWith(QLatin1String("checkpoint ")) || target.startsWith(QLatin1String("tick "))) {
            const qsizetype space = target.indexOf(u' ');
            target = target.left(space + 1) + SpokenNumber(target.mid(space + 1));
        }
        if (tooLong.match(target).hasMatch()) {
            problem = QStringLiteral("Use a shorter timeline value.");
            return {};
        }
        if (target == QLatin1String("the end") || target == QLatin1String("the beginning")) target.remove(0, 4);
        if (!IsWholeGoToTarget(target)) {
            problem = QStringLiteral("Say one place to go to: a time, tick, checkpoint, start or finish. "
                                     "Give other requests separately.");
            return {};
        }
        // The viewer resolves and clamps these with its actual marks, tick and duration.
        LocalIntent intent{A::Seek, target};
        return intent;
    }
    static const QRegularExpression end(QStringLiteral(
            R"(^(?:set )?(?:the )?(?:search end|horizon) (?:to )?([0-9]{1,10})(?:\.([0-9]{1,3}))?\s*(ms|s|seconds?|milliseconds?)$)"));
    if (const auto match = end.match(text); match.hasMatch()) {
        const bool ms = match.captured(3).startsWith(u'm');
        const qint64 fraction = match.captured(2).leftJustified(3, u'0').toLongLong();
        const qint64 value = match.captured(1).toLongLong() * (ms ? 1 : 1000) + (ms ? 0 : fraction);
        if ((!ms || fraction == 0) && value >= 10 && value <= kMaximumSimulationHorizonMs && value % 10 == 0)
            return LocalIntent{A::Horizon, {}, static_cast<int>(value)};
        problem = QStringLiteral("Search end needs a positive 10 ms-aligned time (e.g. 12.50s).");
        return {};
    }
    static const QRegularExpression input(QStringLiteral(R"(^(?:add input |append input )(.+)$)"));
    static const QRegularExpression at(QStringLiteral(R"(^((?:press|rel|release|gas|steer) [^ ]+) at ([0-9:.-]+)(?:s| seconds?)?$)"));
    const auto add = input.match(text);
    const auto timed = at.match(text);
    if (add.hasMatch() || timed.hasMatch()) {
        // A whole number in an input *script* means milliseconds. A
        // spoken time in "at N [seconds]" must mean N seconds instead.
        QString time = timed.captured(2);
        if (timed.hasMatch()) {
            auto ends = time.split(u'-');
            for (auto &point : ends)
                if (!point.isEmpty() && !point.contains(u'.') && !point.contains(u':')) point += QStringLiteral(".00");
            time = ends.join(u'-');
        }
        const QString line = add.hasMatch() ? add.captured(1) : time + u' ' + timed.captured(1);
        if (line.contains(u'#') || line.contains(u'/') || line.contains(u';')) {
            problem = kOneInputOnly;
            return {};
        }
        const auto parsed = ParseInputScript(line.toStdString());
        if (!parsed || parsed.commands.empty() || parsed.commands.size() > 2) {
            problem = parsed.error ? QString::fromStdString(*parsed.error) : QStringLiteral("Enter one input.");
            return {};
        }
        if (parsed.commands.back().userTimeMs > kMaximumSimulationHorizonMs) {
            problem = QStringLiteral("That input is outside the simulation clock.");
            return {};
        }
        return LocalIntent{A::AddInput, line};
    }
    problem = text == QLatin1String("stop") ? kAskPauseOrStop
                                           : kNoLocalMatch;
    return {};
}

// A second independent surface for the entire registered app. Each entry
// comes from the same authoritative catalog as the help and API. Collisions
// between commands, parameter roles or different relative verbs never dispatch.
static QString CatalogMatch(const QString &spoken) {
    struct Entry { const Spec *spec; QString phrase; QStringList numbers; };
    static const auto index=[]{
        QHash<QString,QList<Entry>> v;
        for(const auto &spec:kCommands) {
            auto aliases=QString::fromLatin1(spec.phrases).split(u'|',Qt::SkipEmptyParts);
            aliases.prepend(QString::fromLatin1(spec.example));
            for(auto phrase:aliases) {
                phrase=phrase.simplified().toLower();
                auto shape=language::ShapeOf(phrase);
                if(!shape.key.isEmpty())v[shape.key].append({&spec,phrase,shape.values});
            }
        }
        return v;
    }();
    const auto shape=language::ShapeOf(spoken);
    const auto it=index.constFind(shape.key);if(it==index.cend())return {};
    const Spec *resolved=nullptr;QString sample;QStringList previous;
    for(const auto &entry:*it) {
        if(entry.numbers.size()!=shape.values.size())continue;
        if(resolved && (entry.spec->action!=resolved->action || previous!=entry.numbers))return {};
        if(!resolved){resolved=entry.spec;sample=entry.phrase;previous=entry.numbers;}
    }
    if(!resolved || shape.values.isEmpty())return sample;
    // Keep typed quantities in their original order and spelling. Reparse
    // with the native command validator, so all bounds/units still apply.
    static const QRegularExpression numbers(R"((?<![a-z0-9])[-+]?[0-9]+(?:\.[0-9]+)?)");
    QString replaced;auto values=numbers.globalMatch(sample);qsizetype i=0,end=0;
    while(values.hasNext()){auto m=values.next();if(i>=shape.values.size())return {};
        replaced+=sample.mid(end,m.capturedStart()-end)+shape.values[i++];end=m.capturedEnd();}
    if(i!=shape.values.size())return {};
    return replaced+sample.mid(end);
}

// Strategy and target names (ids, names and earlier ids of the search
// registry, compared without case or punctuation) plus spoken forms. The
// registry itself pulls in the simulator, so the names are listed here and a
// test checks them against it (local_control_tests).
bool IsKnownSearchName(bool strategy, const QString &label) {
    const auto plain=[](QString t){
        t=t.toLower();
        for(auto &c:t) if(!c.isLetterOrNumber()) c=u' ';
        return t.simplified();
    };
    static const QStringList strategies{
        QString::fromLatin1(kBasicBruteForceSearchId),QString::fromLatin1(kTreeSearchId),QString::fromLatin1(kAdaptiveEscalationSearchId),
        QStringLiteral("Basic bruteforce"),QStringLiteral("Tree search"),QStringLiteral("Adaptive escalation"),
        QStringLiteral("serial-brute-force"),
        QStringLiteral("basic brute force"),QStringLiteral("brute force"),QStringLiteral("bruteforce")};
    static const QStringList targets{
        QString::fromLatin1(kVelocityEvaluationId),QString::fromLatin1(kPreciseFinishTimeEvaluationId),
        QString::fromLatin1(kStuntPointsEvaluationId),QString::fromLatin1(kCheckpointTimeEvaluationId),
        QString::fromLatin1(kDistanceTargetEvaluationId),QString::fromLatin1(kVolumeEntryEvaluationId),
        QString::fromLatin1(kCustomVolumeEntryEvaluationId),QString::fromLatin1(kGateEntryEvaluationId),
        QString::fromLatin1(kPointTargetEvaluationId),QString::fromLatin1(kPoseTargetEvaluationId),
        QString::fromLatin1(kScriptedTargetEvaluationId),QString::fromLatin1(kTimeEvaluationId),
        QStringLiteral("Speed"),QStringLiteral("Stunt points"),QStringLiteral("Finish time"),QStringLiteral("Box or shape"),
        QStringLiteral("Gates"),QStringLiteral("Point"),QStringLiteral("Car pose"),QStringLiteral("Custom"),
        QStringLiteral("Distance"),QStringLiteral("Checkpoint time"),QStringLiteral("Time"),
        QStringLiteral("maximum-speed"),QStringLiteral("finish-time")};
    auto wanted=plain(label);
    if(wanted.startsWith(QLatin1String("the ")))wanted=wanted.mid(4);
    // The whole name, or whole words of one ("pose" for "Car pose").
    if(wanted.isEmpty()) return false;
    for(const auto &n:strategy?strategies:targets)
        if((u' '+plain(n)+u' ').contains(u' '+wanted+u' ')) return true;
    return false;
}

// "passes 2 and 5" names two passes; "between 2 and 5" and "2 to 5" name a range. The range frame reads all three,
// so a list with passes left out between its two numbers must not reach it.
static bool SkipsListedPasses(const QString &raw) {
    static const QRegularExpression two(R"(\b(\d+)(?:st|nd|rd|th)?((?:\s+[a-z]+)*)\s+(\d+)(?:st|nd|rd|th)?\b)");
    static const QRegularExpression joined(R"(\band\b)"), range(R"(\b(?:to|through|thru|until|till|up to)\b)"),
        between(R"(\bbetween\b)");
    const auto text=language::PrepareSpoken(raw).toLower();
    const auto m=two.match(text);
    if(!m.hasMatch() || !joined.match(m.captured(2)).hasMatch() || range.match(m.captured(2)).hasMatch() ||
       between.match(text.left(m.capturedStart())).hasMatch()) return false;
    return m.captured(3).toInt()!=m.captured(1).toInt()+1;
}

static std::optional<LocalIntent> ParseLocalIntentOnce(const QString &raw, QString &problem) {
    if(raw.size()>256||raw.contains(u'\n')||raw.contains(u'\r')||raw.contains(QChar::Null)||
       raw.contains(QChar::LineSeparator)||raw.contains(QChar::ParagraphSeparator))
        return ParseLegacyIntent(raw,problem);
    static const QRegularExpression retract(R"(\b(?:do not|don't|never mind|forget (?:it|that)|cancel that|instead of|what if|suppose|what would happen if|do not actually)\b)",QRegularExpression::CaseInsensitiveOption);
    if(retract.match(raw).hasMatch()) {problem=QStringLiteral("Nothing changed.");return {};}
    // "leave automatic restarts on", "keep it as it is", "hold on": nothing to change.
    static const QRegularExpression keep(R"(^\W*(?:(?:just\s+)?(?:leave|keep)\b.*\b(?:on|enabled|running|as (?:it|they) (?:is|are)|as is|alone|the same|like (?:that|this|it is))|hold on|hang on|one (?:sec|second|moment))\W*$)",QRegularExpression::CaseInsensitiveOption);
    if(keep.match(raw).hasMatch()) {problem=QStringLiteral("Nothing changed.");return {};}
    // Talking about a command is not asking for it: what it would do, what
    // might happen, what the user was about to do.
    static const QRegularExpression hypothetical(R"(\b(?:would|will|could|might) (?:it|that|this|they|disabling|enabling|removing|adding|deleting|changing|switching|turning|stopping|starting)\b(?! be possible| be ok| be okay| be alright)|\bi(?: was| am|'m| m) (?:about|going|planning|meaning) to\b|\bi (?:almost|nearly|wanted to|thought about|was thinking)\b|\b(?:might|maybe|perhaps)\b|\bmay\b(?! i\b| we\b))",QRegularExpression::CaseInsensitiveOption);
    if(hypothetical.match(raw).hasMatch()) {problem=QStringLiteral("That sounds like a question about the command, not a request. Nothing changed.");return {};}
    // A command word asking which one ("Undo which pass edit?") is a question back.
    static const QRegularExpression askWhich(R"(^(?:undo|delete|remove|disable|enable|rename|open|close|move|copy|duplicate|reset|set|change|switch|use|start|stop) .*\b(?:which|what)\b.*\?\s*$)",QRegularExpression::CaseInsensitiveOption);
    if(askWhich.match(raw.trimmed()).hasMatch()) {problem=QStringLiteral("Which one? Say it with its number or name.");return {};}
    // Trailing off ("Go to checkpoint...") is still thinking.
    if(raw.contains(QLatin1String("...")) || raw.contains(QChar(0x2026))) {problem=QStringLiteral("It sounds unfinished. Say the whole request.");return {};}
    // A request that stops on a connector is unfinished ("enable passes 2 to").
    static const QRegularExpression dangling(R"((?:^|\s)(?:to|from|until|till|at|by|as|called|named|into|onto|between|and|through|of|with|the|a|an)\s*[.,!]*$)",QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression question(R"(^(?:what|where|which|how|who|when)\b|\?\s*$)",QRegularExpression::CaseInsensitiveOption);
    if(dangling.match(raw.trimmed()).hasMatch() && !question.match(raw.trimmed()).hasMatch()) {problem=QStringLiteral("It sounds unfinished. Say the whole request.");return {};}
    static const QRegularExpression politeStart(R"(^(?:would you|could you|can you|please |(?:okay|ok|well|um|uh)[, ]|i(?:'d| would) like (?:you )?to |i (?:need|want) (?:you )?to |let's ))",QRegularExpression::CaseInsensitiveOption);
    const auto spoken=language::NormalizeSpoken(raw);
    auto existing = ParseLegacyIntent(politeStart.match(raw.trimmed()).hasMatch()?spoken:raw,problem);
    // Recognizers punctuate pauses ("the completed history, result"): when
    // the raw words match nothing, the same words without a comma between two
    // words get the same grammar before the guards below judge the sentence.
    // (Commas inside numbers stay.)
    if(!existing && problem==kNoLocalMatch) {
        static const QRegularExpression pauseComma(QStringLiteral(R"((?<=[A-Za-z]),(?= [A-Za-z]))"));
        QString plain=raw;plain.remove(pauseComma);
        QString again;
        if(plain!=raw) if(auto repaired=ParseLegacyIntent(plain,again)){existing=repaired;problem.clear();}
    }
    // A name/explanation is an open text slot, not a way to swallow
    // unexecuted second commands or speculative conditions. Legitimate
    // registered ordered actions are already represented structurally.
    // A deliberate question or refusal from the authoritative grammar stands
    // when the normalized words get it too: the rewrite layers below repair
    // wording and values, they never answer a question the grammar asked the
    // user ("all passes?", "pause or stop?").
    if(!existing && DecisiveProblem(problem)) {
        QString again;
        if(auto normalized=ParseLegacyIntent(spoken,again)){problem.clear();return normalized;}
        if(DecisiveProblem(again)){problem=again;return {};}
    }
    // A frame that explains every word as one command goes first: the guards
    // below judge sentences the grammar read only in part.
    const auto frames=language::MatchFrames(raw);
    if(!existing && frames.id==QLatin1String("passes.set_range") && SkipsListedPasses(raw)) {
        problem=QStringLiteral("Say one pass at a time, or a range such as “passes 2 to 5”. Nothing changed.");
        return {};
    }
    if(!existing && !frames.canonical.isEmpty()){
        QString detail;
        if(auto match=ParseLegacyIntent(frames.canonical,detail)){problem.clear();return match;}
    }
    static const QRegularExpression unboundOp(R"(\b(?:assuming|unless|maybe|perhaps|or (?:something|maybe|rather)|actually don.t|no wait|wait no|hold on|then|and (?:erase|delete|remove|disable|enable|launch|stop|start|select|open|close|move|reset|switch|change|set|save|export|copy))\b)");
    if(unboundOp.match(spoken).hasMatch() && !(existing && (existing->openedReplaySeek ||
       existing->passWindow || existing->replayFollowup!=LocalReplayFollowup::None))) {
        problem=existing && (existing->action==A::SetTarget||existing->action==A::SetStrategy||existing->action==A::SetOption)
            ?QStringLiteral("Give each setting change separately."):QStringLiteral("Give one unambiguous command. Nothing changed.");
        return {};
    }
    static const QRegularExpression leftover(R"(\b(?:then|instead|unless|except|or|and (?:remove|delete|start|stop|open|go|change|set|save|export))\b)");
    if(existing && (existing->action==A::SetTarget || existing->action==A::SetStrategy ||
                    existing->action==A::SetOption) && leftover.match(existing->argument).hasMatch()){
        problem=QStringLiteral("Give each setting change separately.");return {};
    }
    // A recognized native option-edit schema that failed value or pass
    // validation must not degrade into changing the *entire* strategy.
    static const QRegularExpression optionEdit(R"(^(?:set|change|switch) (?:the )?(?:strategy|target|pass [^ ]+) (?:option|parameter|setting) )");
    if(!existing && optionEdit.match(spoken).hasMatch()) {
        QString detail;
        auto typed=ParseLegacyIntent(spoken,detail);
        if(typed && typed->action==A::SetOption){problem.clear();return typed;}
        return {};
    }
    const bool isBroad=existing && (existing->action==A::Explain || existing->action==A::ExamplesAbout ||
                       existing->action==A::SetTarget || existing->action==A::SetStrategy);
    // Free phrasing: the frame matcher (app/local_frames.h) names one catalog
    // command with the spoken arguments, or two that compete (ask, run nothing).
    // When the grammar already read the same command, the frame can only settle
    // arguments the way people mean them (see "convention" below).
    if(existing && !isBroad){
        // Only where people's words differ from the grammar's: pass channels
        // ("gas" is the acceleration channel) and pass types ("random steer").
        const bool convention=existing->action==A::PassDisable||existing->action==A::PassEnable||
                              existing->action==A::PassList||existing->action==A::PassAdd;
        if(convention && !frames.canonical.isEmpty()){
            QString detail;
            if(auto match=ParseLegacyIntent(frames.canonical,detail);match && match->action==existing->action){problem.clear();return match;}
        }
        return existing;
    }
    {
        if(!frames.canonical.isEmpty()){
            QString detail;
            if(auto match=ParseLegacyIntent(frames.canonical,detail)){problem.clear();return match;}
        }
        if(frames.competing.size()>1){
            problem=QStringLiteral("Did you mean ‘%1’ or ‘%2’? Nothing changed.").arg(frames.competing.at(0),frames.competing.at(1));
            return {};
        }
    }
    // A strategy or target name is matched against the live names later. A
    // rewrite may tidy the sentence around it, never change the name's words
    // ("basic brute force" must not become "basic search").
    const auto keepsName=[&](const std::optional<LocalIntent> &rewritten){
        if(!existing || !rewritten || rewritten->action!=existing->action ||
           (existing->action!=A::SetTarget && existing->action!=A::SetStrategy)) return true;
        const auto words=[](const QString &t){return t.toLower().split(QRegularExpression(QStringLiteral("[^a-z0-9.]+")),Qt::SkipEmptyParts).join(u' ');};
        return (u' '+words(spoken)+u' ').contains(u' '+words(rewritten->argument)+u' ');
    };
    const auto canonical=language::CanonicalCommand(spoken);
    if(canonical.isEmpty())return existing;
    // Strongest grounding: the unchanged authoritative command or a whole
    // slot grammar, before lexical catalog expansion. No arbitrary edits.
    if(canonical!=spoken || !existing){
        QString detail;if(auto match=ParseLegacyIntent(canonical,detail)){
            if(match->action!=A::Explain){if(!keepsName(match))return existing;problem.clear();return match;}
        }
    }
    const auto catalog=CatalogMatch(canonical);
    if(!catalog.isEmpty()) {QString detail;
        if(auto match=ParseLegacyIntent(catalog,detail)) {if(!keepsName(match))return existing;problem.clear();return match;}
    }
    const auto structured=language::CompileSemanticGoal(spoken);
    if(!structured.isEmpty()){
        QString detail;if(auto ir=ParseLegacyIntent(structured,detail)){if(!keepsName(ir))return existing;problem.clear();return ir;}
    }
    return existing;
}

// Spoken padding at either end ("okay so ...", "..., then", "..., cheers").
static QString TrimSpokenPadding(QString text) {
    static const QRegularExpression lead(R"(^\s*(?:ok(?:ay)?|right|alright|all right|so|um+|uh+|er+m?|hmm+|well|hey|now)\b[,\s]+)",QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression tail(R"([,\s]+(?:then|cheers|mate|thanks|thank you|ta|please|now|ok|okay|yeah|right)\s*([.!?]*)\s*$)",QRegularExpression::CaseInsensitiveOption);
    for(int i=0;i<4;++i){
        const auto before=text;
        text.remove(lead);
        text.replace(tail,QStringLiteral("\\1"));
        if(text==before)break;
    }
    return text.trimmed();
}

std::optional<LocalIntent> ParseLocalIntent(const QString &spokenRaw, QString &problem) {
    QString raw=TrimSpokenPadding(language::StripDiscourse(spokenRaw));
    // Self-corrections inside one command: "rename this tab to practice, no,
    // speed test" -> the repaired words (the later value wins); a retraction
    // ("..., no wait, forget it") repairs to nothing and is refused below.
    static const QRegularExpression correction(R"((?:^|[,;.]\s*|\s)(?:no|i mean|sorry|actually|make that|or rather|rather|wait)\s*[,;]?\s+\S)",QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression openChoice(R"(\bor\b|\?)",QRegularExpression::CaseInsensitiveOption);
    if(correction.match(raw).hasMatch() && !openChoice.match(raw).hasMatch()){
        const auto repaired=RepairSpoken(raw);
        if(repaired.isEmpty()){problem=QStringLiteral("Cancelled. Nothing changed.");return {};}
        raw=repaired;
        raw.remove(QRegularExpression(QStringLiteral(R"(\s+([,.;!?]))")));
    }
    auto intent=ParseLocalIntentOnce(raw,problem);
    // Help is about ForeverTAS: every word of the topic is a word of the help
    // ("how do I repair a car engine" is not a help request).
    // "help me choose that folder" asks for the action, not for help about it.
    if(intent && intent->action==LocalAction::Explain && intent->argument.trimmed().toLower().startsWith(QLatin1String("me "))) {
        problem=QStringLiteral("Say the command itself. Nothing changed.");
        return {};
    }
    // Help is about ForeverTAS only, and talking about a command is not asking for it.
    if(intent && (intent->action==LocalAction::Explain||intent->action==LocalAction::ExamplesAbout||intent->action==LocalAction::Help||
                  intent->action==LocalAction::Available)) {
        static const QRegularExpression elsewhere(R"(\b(?:real car|real life|in real|manual car|google|youtube|another app|other app|other apps|another program|windows help|the word|driver'?s licen[cs]e)\b)");
        static const QRegularExpression meta(R"(\b(?:talking about|referring to|was saying|i meant)\b)");
        const auto said = raw.toLower();
        if(elsewhere.match(said).hasMatch()) {problem=QStringLiteral("That is not about ForeverTAS. Nothing changed.");return {};}
        if(meta.match(said).hasMatch()) {problem=QStringLiteral("Say the command itself. Nothing changed.");return {};}
    }
    // "help the car accelerate": help to do something is not a help topic.
    if(intent && intent->action==LocalAction::Explain) {
        static const QRegularExpression helpDo(R"(^\s*help\s+(?:the|a|an|my|our|this|that|it|him|her|them|us)\b)");
        if(helpDo.match(raw.toLower()).hasMatch()) {problem=QStringLiteral("Say the command itself. Nothing changed.");return {};}
    }
    if(intent && intent->action==LocalAction::Explain) {
        // A feature question is one question: "explain how to rename a tas and
        // also beat this map" adds a request; "how do I improve / win / get
        // faster" asks for advice, which is not a ForeverTAS feature.
        static const QRegularExpression second(R"(\b(?:and also|and then|as well as|and after that)\b|\band\s+(?:also\s+)?(?:beat|win|drive|make|do|start|run|play|set|save|open|close|delete|remove|add|fix|finish)\b)");
        static const QRegularExpression advice(R"(^(?:i\s+|we\s+)?(?:improve|get better|get faster|be faster|go faster|win|beat|master|learn to|practi[sc]e|train|drive better|become)\b)");
        if(second.match(intent->argument.toLower()).hasMatch()) {problem=kAskOneThing;return {};}
        // An extra the answer cannot honour ("in 9000 words", "after 9000 seconds")
        // or a condition: not a plain feature question.
        static const QRegularExpression extra(R"(\d|\b(?:after|before|until|unless|when|whenever|if|seconds?|minutes?|words?|later|tomorrow)\b)");
        if(extra.match(intent->argument.toLower()).hasMatch()) {problem=QStringLiteral("Ask the question on its own. Nothing changed.");return {};}
        // "all those little input rules I have set up": the user's own state,
        // not a feature question; the matching list command answers that.
        static const QRegularExpression own(R"(\b(?:i have|i've|i had|i set|i made|i added|i saved|i've got|i got|my)\b)");
        if(own.match(intent->argument.toLower()).hasMatch()) {
            problem=QStringLiteral("Ask for the list itself (for example: list the passes). Nothing changed.");return {};}
        if(advice.match(intent->argument.toLower()).hasMatch()) {
            problem=QStringLiteral("I can explain ForeverTAS features, not give advice. Nothing changed.");return {};}
    }
    if(intent && (intent->action==LocalAction::Explain||intent->action==LocalAction::ExamplesAbout)) {
        static const QSet<QString> help=[]{
            QSet<QString> out;
            for(const auto &w:QString::fromLatin1(kHelpWords).split(u' ',Qt::SkipEmptyParts)) out.insert(w);
            for(const char *w:{"how","to","do","does","i","you","the","a","an","work","works","working","use","using","what","is","are",
                               "about","of","in","on","for","my","this","that","it","with","and","can","mean","means","me","its","there","here"})
                out.insert(QString::fromLatin1(w));
            return out;
        }();
        static const QSet<QString> filler{QStringLiteral("how"),QStringLiteral("to"),QStringLiteral("do"),QStringLiteral("does"),QStringLiteral("i"),
            QStringLiteral("you"),QStringLiteral("the"),QStringLiteral("a"),QStringLiteral("an"),QStringLiteral("it"),QStringLiteral("this"),QStringLiteral("that"),
            QStringLiteral("what"),QStringLiteral("is"),QStringLiteral("are"),QStringLiteral("me"),QStringLiteral("my"),QStringLiteral("work"),QStringLiteral("works")};
        static const QRegularExpression word(R"([a-z][a-z0-9]*)");
        bool topic=false;
        for(auto it=word.globalMatch(intent->argument.toLower());it.hasNext();) {
            auto w=it.next().captured(0);
            topic=topic||!filler.contains(w);
            if(!help.contains(w) && !(w.endsWith(u's') && help.contains(w.chopped(1)))) {
                problem=QStringLiteral("That is not something ForeverTAS has help for. Nothing changed.");
                return {};
            }
        }
        if(!topic){problem=QStringLiteral("Name what you want explained.");return {};}
    }
    // A spoken name is words, not a second request or a question ("speed test
    // and upload the replay", "me the search status for which").
    if(intent && (intent->action==LocalAction::TasRename||intent->action==LocalAction::TabRename||
                  intent->action==LocalAction::TabByName||intent->action==LocalAction::SetupSave||
                  intent->action==LocalAction::SetupUse||intent->action==LocalAction::SelectRun||
                  intent->action==LocalAction::ExportBest)) {
        if(intent->action==LocalAction::SetupUse||intent->action==LocalAction::SelectRun||intent->action==LocalAction::TabByName) {
            static const QRegularExpression pointer(R"(^(?:that|this|those|these)\s+)",QRegularExpression::CaseInsensitiveOption);
            intent->argument.remove(pointer);
        }
        static const QRegularExpression notName(R"(\b(?:and|then|also|plus|but|or|which|what|who|where|me|um+|uh+|er|wait|sorry|forgot|forget|think|whatever|something|at|seconds?|minutes?|ms|before|after|for|i|you|it|cheers|please|thanks|mate|is|are|was|no|not|while|when|whenever|if|during|until|unless|because|selected|history|run's)\b|^(?:\d+(?:st|nd|rd|th)|first|second|third|fourth|fifth|last|next|previous|prior|preceding|other|this|that|this one|that one|the other one)$|\b\d+(?:st|nd|rd|th)\b|^tabs? \d+\b|[\\/:*<>|])",QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression pathSpoken(R"([\\/:*<>|]|\?(?=\S))");
        if(notName.match(intent->argument).hasMatch() || pathSpoken.match(raw).hasMatch()) {problem=QStringLiteral("Say just the name. Nothing changed.");return {};}
        static const QRegularExpression placeholder(R"(^(?:(?:a|an|some|any|the)\s+)?(?:name|empty name|blank name|blank|empty|nothing|no name|setup|tab|run|one|thing)$|^(?:the|a|an|my|this|that|it|those|these)$)",QRegularExpression::CaseInsensitiveOption);
        if(intent->argument.trimmed().isEmpty() || placeholder.match(intent->argument.trimmed()).hasMatch()) {
            problem=QStringLiteral("Which name? Nothing changed.");return {};}
    }
    // A pass type is one of the pass types (search registry names).
    if(intent && intent->action==LocalAction::PassAdd) {
        static const QStringList types{QStringLiteral("random steering"),QStringLiteral("input changes"),QStringLiteral("smooth steering"),
                                       QStringLiteral("added inputs"),QStringLiteral("removed inputs"),
                                       QString::fromLatin1(kRandomSteeringModifierId),QString::fromLatin1(kExistingEventPerturbationModifierId),
                                       QString::fromLatin1(kSmoothSteeringModifierId),QString::fromLatin1(kInputInsertionModifierId),
                                       QString::fromLatin1(kInputDeletionModifierId)};
        auto wanted=intent->argument.toLower();wanted.replace(u'-',u' ');
        bool known=false;
        for(auto t:types){t.replace(u'-',u' ');known=known||(u' '+t+u' ').contains(u' '+wanted.simplified()+u' ');}
        if(!known){problem=QStringLiteral("There is no pass of that type. Nothing changed.");return {};}
    }
    // A pass number or position above 99, a time before 0 or beyond a day: no such thing.
    if(intent) {
        const QString id=QString::fromLatin1(LocalActionId(intent->action));
        static const QRegularExpression bigNumber(R"((?<![\d.])(?:[1-9]\d{2,})(?![\d.]))");
        if(id.startsWith(QLatin1String("passes.")) && (intent->integer>99 || bigNumber.match(intent->argument).hasMatch()))
            {problem=QStringLiteral("There is no such pass. Nothing changed.");return {};}
        static const QRegularExpression negative(R"((?:^|\s)(?:-|minus\s+|negative\s+)\d)");
        if((intent->action==LocalAction::Seek||intent->action==LocalAction::Horizon) && negative.match(raw.toLower()).hasMatch())
            {problem=QStringLiteral("Times start at 0. Nothing changed.");return {};}
        static const QRegularExpression hugeTime(R"((?<![\d.])(\d{6,})(?:\.\d+)?\s*(?:s|sec|secs|seconds?)?\b)");
        if(intent->action==LocalAction::Horizon && hugeTime.match(raw).hasMatch())
            {problem=QStringLiteral("That time is longer than a day. Nothing changed.");return {};}
    }
    // A lone question word ("uh, where?") does not say what is asked.
    {
        static const QRegularExpression lone(R"(^\W*(?:where|what|which|how|when|who|why|huh)\W*$)",QRegularExpression::CaseInsensitiveOption);
        if(intent && lone.match(raw).hasMatch()) {problem=QStringLiteral("Say the whole question. Nothing changed.");return {};}
    }
    // Tab, pass and TAS numbers people can have.
    if(intent && (intent->action==LocalAction::JumpTab||intent->action==LocalAction::TasOpen||
                  intent->action==LocalAction::HistorySelect||intent->action==LocalAction::PassSetOne) &&
       intent->integer>99) {problem=QStringLiteral("There is no such number. Nothing changed.");return {};}
    // A strategy or target name the registry does not know is not a command
    // ("set the target to velocity squared divided by lap time"), whichever
    // layer produced it.
    if(intent && (intent->action==LocalAction::SetTarget||intent->action==LocalAction::SetStrategy) &&
       !IsKnownSearchName(intent->action==LocalAction::SetStrategy,intent->argument)) {
        problem=intent->action==LocalAction::SetStrategy
                ?QStringLiteral("No strategy has that name. Say Basic bruteforce, Tree search or Adaptive escalation.")
                :QStringLiteral("No target has that name. Say Speed, Finish time, Checkpoint time, Distance, Stunt points, Box or shape, Gates, Point, Car pose, Time or Custom.");
        return {};
    }
    return intent;
}

}  // namespace forevertas::app
