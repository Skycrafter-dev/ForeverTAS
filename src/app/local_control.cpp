#include "app/local_nbest.h"
#include "app/local_beam_choices.h"
#include <QUuid>
#include "viewer/go_to.h"
#include "app/local_clarification.h"
#include "app/local_control.h"
#include "searches/release_search_features.h"
#include "app/local_pass_subset_intent.h"
#include "app/local_pass_window.h"

#include "app/tab_manager.h"
#include "app/guided_run.h"
#include "app/edit_history.h"
#include "app/dock_layout.h"
#include "app/help_catalog.h"
#include "app/manual_catalog.h"
#include "app/local_option_discovery.h"
#include "app/local_strategy_inspection.h"
#include "app/local_current_result.h"
#include "app/local_checkpoint_comparison.h"
#include "app/local_route_analysis.h"
#include "app/local_result_discovery.h"
#include "app/app_preferences.h"
#include "app/local_registry_edits.h"
#include "viewer/whiteboard_model.h"
#include "app/setup_library.h"
#include "app/unit_display.h"
#include "app/share_codes.h"
#include "searches/algorithm_registry.h"
#include "conditions/anti_trigger_rules.h"
#include "conditions/condition_program.h"
#include "app/cuboid_target_model.h"
#include "app/local_program.h"
#include "app/local_target_geometry.h"
#include "app/voice_understanding.h"
#include "diagnostics/diagnostics_log.h"
#include "app/local_voice_codec.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include "mutations/input_event_formatter.h"
#include "evaluators/distance_target_evaluator.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QFileInfo>
#include <QIODevice>
#include <QTimer>
#include <QScopedValueRollback>
#include <QEvent>
#include <QKeyEvent>
#include <QWindow>
#include <QClipboard>
#include <QGuiApplication>
#include <QThread>

#include <algorithm>
#include <optional>
#include <cmath>
#include <limits>
#include <utility>

Q_DECLARE_METATYPE(forevertas::app::PreparedLocalPassSubset)

namespace forevertas::app {
struct LocalPassWindowOrigin { ReplayEventIdentity replay; qint64 playheadMs = 0; };
struct LocalHistoryCopyPin {
    QString key, directory;
    QVariantMap record;
    qint64 restart = -1;
    quint64 selectionVersion = 0;
    LocalResultRef result;
    QByteArray scriptHash;
    ReplayEventIdentity replay;
    bool operator==(const LocalHistoryCopyPin &b) const {
        return key==b.key && directory==b.directory && record==b.record && restart==b.restart &&
               selectionVersion==b.selectionVersion && result==b.result && scriptHash==b.scriptHash &&
               replay.runId==b.replay.runId && replay.loadSerial==b.replay.loadSerial;
        // The native History preview may still rebuild geometry for this
        // exact selection. We copy verified saved bytes, not source frames.
        // Changes to the selected run/map or row still invalidate the copy.
    }
};
struct LocalPassWindowReceipt {
    LocalPassWindowRange clocks;
    std::optional<PreparedLocalPassSubset> subset;
    QVariantList originalRows;
};
}
Q_DECLARE_METATYPE(forevertas::app::LocalPassWindowOrigin)
Q_DECLARE_METATYPE(forevertas::app::LocalHistoryCopyPin)
Q_DECLARE_METATYPE(forevertas::app::LocalPassWindowReceipt)

namespace forevertas::app {
namespace {

using A = LocalAction;

QVariantMap Result(const char *state, const QString &message, const QVariantMap &data = {}) {
    return {{QStringLiteral("status"), QString::fromLatin1(state)},
            {QStringLiteral("message"), message}, {QStringLiteral("data"), data}};
}

QVariantMap Stale() {
    return Result("stale", QStringLiteral("The command expired, was cancelled or its target changed. Try again."));
}

QVariantMap Busy() {
    return Result("busy", QStringLiteral("Use the command palette on the window thread when it is ready."));
}

QVariantMap Blocked(const QString &message) { return Result("blocked", message); }

// The voice notice shows a short brief. Commands added with the typed
// registry batch derive one from their message: the first clause, cut at a
// " · " boundary. Older commands keep their own briefs unchanged.
// Ids in words, as the app's own controls name them: what a card or answer shows (never an internal id).
QString DeviceWords(const QString &id) {
    if (id == QLatin1String("cpu")) return QStringLiteral("the CPU");
    if (id == QLatin1String("cuda")) return QStringLiteral("the NVIDIA graphics card");
    if (id == QLatin1String("hip")) return QStringLiteral("the AMD graphics card");
    if (id == QLatin1String("remote")) return QStringLiteral("other computers");
    return id;
}
QString DevicesWords(const QStringList &ids) {
    QStringList words;
    for (const auto &id : ids) words << DeviceWords(id);
    return words.join(QStringLiteral(" and "));
}
QString BackendWords(const QString &id) {
    if (id == QLatin1String("reference")) return QStringLiteral("the reference CPU engine");
    if (id == QLatin1String("optimized-cpu")) return QStringLiteral("the optimized CPU engine");
    if (id == QLatin1String("multi-threaded-cpu")) return QStringLiteral("the optimized CPU engine on several threads");
    return DeviceWords(id);
}
// Two simulator evaluators back one visible "Box or shape" tile. Resolve that
// one family before matching names, without merging unrelated duplicate labels.
// Explicit evaluator IDs remain usable; an unqualified family name preserves
// the current shape mode if it is already selected.
QVariantList VoiceTargetChoices(const QVariantList &raw, const QString &current, const QString &spoken = {}) {
    const auto box = QString::fromLatin1(kVolumeEntryEvaluationId);
    const auto shape = QString::fromLatin1(kCustomVolumeEntryEvaluationId);
    const auto idOf = [](const QVariant &row) { return row.toMap().value(QStringLiteral("id")).toString(); };
    bool hasBox = false, hasShape = false;
    for (const auto &row : raw) {
        const auto id = idOf(row);
        hasBox |= id == box;
        hasShape |= id == shape;
    }
    if (!hasBox || !hasShape) return raw;
    const auto name = OptionKey(spoken);
    const bool chooseShape = name == OptionKey(shape) || name == QLatin1String("shape") ||
                             (current == shape && name != OptionKey(box) && name != QLatin1String("box"));
    const auto hidden = chooseShape ? box : shape;
    QVariantList choices;
    for (const auto &row : raw)
        if (idOf(row) != hidden) choices.append(row);
    return choices;
}

std::optional<LocalOptionReply> ExactVoiceOption(const TabManager &tabs,const LocalIntent &intent){
        const auto options = ReadActiveLocalOptionSnapshot(tabs);
        if (!options) return std::nullopt;
        LocalOptionQuery query;
        query.owner = intent.integer == 0 ? LocalOptionOwner::Strategy
                    : intent.integer < 0 ? LocalOptionOwner::Target : LocalOptionOwner::ModifierPass;
        if (intent.integer > 0) query.oneBasedPass = intent.integer;
        query.ownerIdOrLabel = intent.integer == 0 ? options->strategyId : intent.integer < 0 ? options->targetId
                : options->passes.value(intent.integer - 1).toMap().value(QStringLiteral("id")).toString();
        // Spoken words split compounds ("brute force"): find the one label
        // that matches without spaces, then ask for exactly that field.
        query.field = LocalOptionField::All;
        const auto all = DiscoverLocalOptions(*options, query);
        // A label's parenthetical note ("(multi-threaded CPU)") is not spoken.
        static const QRegularExpression note(QStringLiteral(R"(\s*\([^)]*\))"));
        const auto compact = [](QString text) { return OptionKey(text.remove(note)).remove(u' '); };
        QString fieldName = intent.argument;
        int matches = 0;
        for (const auto &field : all.fields)
            if (compact(field.label) == compact(intent.argument) || compact(field.key) == compact(intent.argument)) {
                fieldName = field.key;
                ++matches;
            }
        query.field = LocalOptionField::Named;
        query.fieldName = matches == 1 ? fieldName : intent.argument;
        return DiscoverLocalOptions(*options,query);
}
QString OptionWords(const QVariantList &options, const QString &id) {
    for (const auto &value : options)
        if (const auto row = value.toMap(); row.value(QStringLiteral("id")).toString() == id)
            return row.value(QStringLiteral("label")).toString();
    return id;
}
QString PanelWords(const QString &id) {
    if (id == QLatin1String("manualDrive")) return QStringLiteral("Manual drive");
    if (id == QLatin1String("tases")) return QStringLiteral("TAS list");
    if (id == QLatin1String("race")) return QStringLiteral("Race view");
    if (id == QLatin1String("base")) return QStringLiteral("Base inputs");
    return id.isEmpty() ? id : id.left(1).toUpper() + id.mid(1);
}
QString SoundWords(const QString &id) {
    if (id == QLatin1String("first")) return QStringLiteral("on each restart's first improvement");
    if (id == QLatin1String("every")) return QStringLiteral("on every improvement");
    return QStringLiteral("off");
}

// A step's result in words for a summary: its first sentence, without the tab prefix.
QString StepWords(const QVariantMap &result) {
    QString text = result.value(QStringLiteral("message")).toString().simplified();
    static const QRegularExpression tab(QStringLiteral(R"(^Tab [0-9]+ · )"));
    text.remove(tab);
    if (const auto stop = text.indexOf(QStringLiteral(". ")); stop > 0) text = text.left(stop);
    if (text.endsWith(u'.')) text.chop(1);
    return text;
}

void AddRegistryBrief(QVariantMap &result, LocalAction action) {
    if (static_cast<int>(action) < static_cast<int>(LocalAction::Telemetry) || result.contains(QStringLiteral("brief")))
        return;
    const auto status = result.value(QStringLiteral("status")).toString();
    if (status != QLatin1String("ok") && status != QLatin1String("accepted") && status != QLatin1String("review")) return;
    QString text = result.value(QStringLiteral("message")).toString().simplified();
    static const QRegularExpression tab(QStringLiteral(R"(^Tab [0-9]+ · )"));
    text.remove(tab);
    if (const auto stop = text.indexOf(QStringLiteral(". ")); stop > 0) text = text.left(stop);
    if (text.endsWith(u'.')) text.chop(1);
    while (text.size() > 72) {
        const auto cut = text.lastIndexOf(QStringLiteral(" · "));
        if (cut <= 0) { text = text.left(71) + QStringLiteral("…"); break; }
        text = text.left(cut);
    }
    if (status == QLatin1String("review")) text += u'?';
    result.insert(QStringLiteral("brief"), text);
}

QVariantMap Answer(const QString &message, const QVariantMap &data = {}) {
    return Result("ok", message, data);
}

struct PassPlan {
    QVariantList before;
    QList<bool> enabled;
    QVariantList matches;
    QList<int> changed;
    QList<int> already;
    QString error;
    std::optional<LocalPassSubsetQuery> query;
    std::optional<PreparedLocalPassSubset> receipt;
    LocalPassSubsetStatus subsetStatus = LocalPassSubsetStatus::Prepared;
};

const auto kPassReceipt = QStringLiteral("local.passSubsetReceipt");
const auto kWindowOrigin = QStringLiteral("local.passWindowOrigin");
const auto kWindowReceipt = QStringLiteral("local.passWindowReceipt");
const auto kWindowNavigationSeen = QStringLiteral("local.passWindowNavigationSeen");
const auto kBuildOnBestBefore = QStringLiteral("local.buildOnBestBefore");
const auto kBuildOnBestVisited = QStringLiteral("local.buildOnBestVisited");

QVariantMap RememberBuildOnBest(const BasicBuildOnBestState &value) {
    return {{QStringLiteral("enabled"), value.enabled}, {QStringLiteral("stored"), value.stored}};
}

std::optional<BasicBuildOnBestState> BoundBuildOnBest(const QVariantMap &setup) {
    const auto value = setup.value(kBuildOnBestBefore).toMap();
    if (value.isEmpty()) return std::nullopt;
    return BasicBuildOnBestState{value.value(QStringLiteral("enabled")).toBool(), value.value(QStringLiteral("stored"))};
}
const auto kHistoryCopyPin = QStringLiteral("local.historyCopyPin");
const auto kComparisonClocks = QStringLiteral("local.comparisonClocks");
const auto kLineComparison = QStringLiteral("local.lineComparison");
const auto kHistoryCopyCommand = QStringLiteral("history.open_copy");
const auto kFirstRunCommand = QStringLiteral("guide.open_first");

QByteArray ScriptToken(const QString &text) {
    return QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha256);
}

std::optional<LocalHistoryCopyPin> SelectedHistoryCopy(const TabManager &tabs, const QObject *panel) {
    const auto *const tab = tabs.current();
    if (!tab || !tab->tas() || !tab->viewer() || !tab->controller() || !panel ||
        !tabs.history() || tabs.history()->mapKey() != tab->tas()->mapKey()) return {};
    const auto key = panel->property("voiceResultKey").toString();
    if (key.isEmpty()) return {};
    const auto row = tabs.history()->get(tabs.history()->indexOfKey(key));
    if (row.value("key").toString() != key || !row.value("local").toBool() ||
        row.value("running").toBool() || row.value("aborted").toBool() ||
        row.value("tasId").toString() != tab->tas()->id()) return {};
    const auto directory = row.value("session").toString();
    const auto restart = row.value("restart").toLongLong();
    const auto *const search = tab->controller();
    const auto record = row.value("record").toMap();
    const auto &inputs = search->selectedInputsText();
    if (directory.isEmpty() || restart < 0 || search->selectedSessionDirectory() != directory ||
        search->selectedCycleRestart() != restart || record.isEmpty() || inputs.isEmpty() || inputs.size() > 1024*1024)
        return {};
    const auto replay = tab->viewer()->localReplayEventSnapshot().identity;
    if (replay.runId.isEmpty()) return {};
    LocalResultContext scope;
    scope.tabId=tab->id(); scope.tasId=tab->tas()->id(); scope.mapKey=tab->tas()->mapKey();
    scope.runId=replay.runId; scope.baseRevision=tab->tas()->baseRevision();
    scope.setupRevision=tab->setup()->revision(); scope.searchSerial=search->searchSerial();
    scope.historySessionToken=ScriptToken(directory);
    scope.historyOwner={scope.tasId,scope.mapKey,row.value("tabId").toString(),{}};
    const auto cached=ReadLocalCachedResults(scope,{},QVariantList{record},restart,false,false);
    LocalResultRequest query;
    query.scope=LocalResultScopeKind::SelectedHistory; query.selection=LocalResultSelection::SelectedCompleted;
    const auto result=DiscoverLocalResult(cached,query);
    if (!result.result || result.status!=LocalResultStatus::Ok ||
        !result.result->savedInputDeclared || !result.result->observedSaveUtcMs ||
        !result.result->attempts || *result.result->attempts==0) return {};
    return LocalHistoryCopyPin{key,directory,record,restart,
        panel->property("voiceResultRevision").toULongLong(),result.result->identity,ScriptToken(inputs),replay};
}

QVariantMap HistoryCopyReply(const char *state, const QString &brief, const QString &detail,
                             const QVariantMap &data = {}) {
    auto result=Result(state,detail,data);
    result.insert(QStringLiteral("command"),kHistoryCopyCommand);
    result.insert(QStringLiteral("brief"),brief);
    return result;
}


QVariantMap FirstRunReply(const char *state, const QString &brief, const QString &detail,
                           const QVariantMap &data = {}) {
    auto result=Result(state,detail,data);
    result.insert(QStringLiteral("command"),kFirstRunCommand);
    result.insert(QStringLiteral("brief"),brief);
    return result;
}

QVariantMap CopyNotMoved(const QVariantMap &receipt, const QString &why) {
    auto data=receipt;
    data.insert(QStringLiteral("navigation_done"),false);
    return HistoryCopyReply("changed",QStringLiteral("Copy opened · Not moved"),why,data);
}

bool IsPassSubset(const LocalIntent &intent) {
    return intent.action == A::PassDisable && intent.integer != 0;
}

PassPlan PlanPassSubset(const TabManager &tabs, const SearchController &search,
                        const LocalIntent &intent, const QVariant &stored) {
    PassPlan plan;
    plan.query=BrakeWriterExclusionQuery(static_cast<BrakeWriterExclusion>(intent.integer));
    const auto fresh=ReadActiveLocalPassSnapshot(tabs);
    if (!fresh || !plan.query) {
        plan.error=QStringLiteral("The active pass setup could not be checked. Nothing changed.");
        return plan;
    }
    const auto checked=stored.isValid()
        ? RevalidateLocalPassSubset(*fresh,*plan.query,stored.value<PreparedLocalPassSubset>())
        : PlanLocalPassSubset(*fresh,*plan.query);
    plan.subsetStatus=checked.status;
    if (!checked.prepared) {
        plan.error=checked.detail;
        return plan;
    }
    plan.receipt=checked.prepared;
    plan.before=search.modifierPasses();
    if (size_t(plan.before.size())!=fresh->rows().size()) {
        plan.error=QStringLiteral("The pass list changed. Nothing applied.");
        plan.subsetStatus=LocalPassSubsetStatus::Stale;
        return plan;
    }
    for (const auto &row:fresh->rows()) plan.enabled.append(row.enabled);
    for (const auto &target:plan.receipt->targets) {
        plan.enabled[target.setupOrdinal-1]=false;
        plan.matches.append(QVariantMap{{QStringLiteral("number"), target.setupOrdinal},
                                        {QStringLiteral("id"), target.nativeTypeId},
                                        {QStringLiteral("name"), target.label},
                                        {QStringLiteral("enabled_before"), target.enabledBefore},
                                        {QStringLiteral("enabled_after"), false}});
        (target.enabledBefore?plan.changed:plan.already).append(target.setupOrdinal);
    }
    return plan;
}

PassPlan PlanPasses(const SearchController &search, const LocalIntent &intent) {
    PassPlan plan;
    plan.before = search.modifierPasses();
    if (plan.before.size() > 1024) {
        plan.error = QStringLiteral("Use the Passes panel for more than 1024 passes.");
        return plan;
    }
    const bool target = intent.action == A::PassEnable;
    for (qsizetype i = 0; i < plan.before.size(); ++i) {
        const auto row = plan.before.at(i).toMap();
        const auto id = row.value(QStringLiteral("id")).toString();
        const auto *const descriptor = FindModifier(id.toStdString());
        const auto settings = row.value(QStringLiteral("settings")).toMap();
        OptionSettings options;
        for (auto entry = settings.cbegin(); entry != settings.cend(); ++entry)
            options.emplace(entry.key().toStdString(), entry.value().toString().toStdString());
        const auto match = descriptor
                ? descriptor->accesses(options, intent.predicate.channel, intent.predicate.access)
                : std::nullopt;
        if (!match) {
            plan.error = QStringLiteral("Pass %1 has missing or invalid capability settings. Nothing changed.").arg(i + 1);
            return plan;
        }
        const bool current = row.value(QStringLiteral("enabled"), true).toBool();
        plan.enabled.append(*match && intent.action != A::PassList ? target : current);
        if (!*match) continue;
        const int position = static_cast<int>(i + 1);
        plan.matches.append(QVariantMap{{QStringLiteral("number"), position}, {QStringLiteral("id"), id},
                                        {QStringLiteral("name"), QString::fromStdString(descriptor->displayName)},
                                        {QStringLiteral("enabled_before"), current},
                                        {QStringLiteral("enabled_after"), plan.enabled.last()}});
        if (intent.action != A::PassList) (target == current ? plan.already : plan.changed).append(position);
    }
    return plan;
}

QVariantMap DescribePasses(const PassPlan &plan, const LocalIntent &intent, int tab) {
    const bool inspect = intent.action == A::PassList;
    const bool enable = intent.action == A::PassEnable;
    const QString target = intent.predicate.access == ModifierAccess::Writes
            ? QStringLiteral("write %1 inputs").arg(intent.argument) : QStringLiteral("read %1 inputs").arg(intent.argument);
    const auto count = plan.matches.size();
    QString summary;
    if (!count) {
        summary = QStringLiteral("No passes %1. Nothing changed.").arg(target);
    } else if (inspect) {
        summary = QStringLiteral("%1 pass(es) %2:").arg(count).arg(target);
    } else {
        summary = QStringLiteral("%1 %2 of %3 passes that %4; %5 already %6.")
                          .arg(enable ? QStringLiteral("Enabled") : QStringLiteral("Disabled"))
                          .arg(plan.changed.size()).arg(count).arg(target).arg(plan.already.size())
                          .arg(enable ? QStringLiteral("on") : QStringLiteral("off"));
    }
    QStringList names;
    for (const auto &row : plan.matches) {
        const auto pass = row.toMap();
        const int n = pass.value(QStringLiteral("number")).toInt();
        if (!inspect && !plan.changed.contains(n)) continue;
        if (names.size() == 8) { names.append(QStringLiteral("…")); break; }
        names.append(QStringLiteral("#%1 %2%3").arg(n).arg(pass.value(QStringLiteral("name")).toString(),
                inspect ? (pass.value(QStringLiteral("enabled_before")).toBool() ? QStringLiteral(" (on)")
                                                                               : QStringLiteral(" (off)")) : QString()));
    }
    if (plan.receipt)
        summary += QStringLiteral(" Left %1 excluded match(es) unchanged.").arg(plan.receipt->excluded);
    if (!names.isEmpty()) summary += u' ' + names.join(QStringLiteral(", "));
    QVariantMap data{{QStringLiteral("matched"), count}, {QStringLiteral("passes"), plan.matches},
                     {QStringLiteral("channel"), intent.argument}, {QStringLiteral("tab"), tab},
                     {QStringLiteral("access"), intent.predicate.access == ModifierAccess::Writes
                             ? QStringLiteral("writes") : QStringLiteral("reads")},
                     {QStringLiteral("changed"), plan.changed.size()}, {QStringLiteral("already"), plan.already.size()}};
    if (plan.receipt) data.insert(QStringLiteral("excluded"), plan.receipt->excluded);
    return Answer(QStringLiteral("Tab %1 · %2").arg(tab).arg(summary), data);
}

QString SearchState(const SearchController &search) {
    if (search.stopping()) return QStringLiteral("stopping");
    if (search.running()) return QStringLiteral("searching");
    if (search.evaluatingBase()) return QStringLiteral("evaluating");
    return QStringLiteral("idle");
}

QVariantMap CurrentClock(const viewer::RaceViewerController &race) {
    if (!race.loaded() || race.tickCount() == 0)
        return Blocked(QStringLiteral("Open a map and select a run first."));
    return Answer(QStringLiteral("%1 · tick %2 · %3x · %4")
                          .arg(race.timeText()).arg(race.currentTick()).arg(race.playbackSpeed())
                          .arg(race.playing() ? QStringLiteral("playing") : QStringLiteral("paused")),
                  {{QStringLiteral("time_ms"), race.timeMs()}, {QStringLiteral("tick"), race.currentTick()},
                   {QStringLiteral("playing"), race.playing()}, {QStringLiteral("speed"), race.playbackSpeed()}});
}

// Telemetry of the selected run at the shown tick, read from the same frames
// the viewer draws. No interpolation, no recomputation.
QVariantMap CarState(const viewer::RaceViewerController &race) {
    if (!race.loaded() || race.tickCount() == 0)
        return Blocked(QStringLiteral("Open a map and select a run first."));
    const auto &frames = race.selectedRunFrames();
    const auto at = std::lower_bound(frames.begin(), frames.end(), race.timeMs(),
                                     [](const viewer::RaceViewerFrame &f, qint64 t) { return f.timeMs < t; });
    if (at == frames.end() || at->timeMs != race.timeMs())
        return Blocked(QStringLiteral("No simulated frame at this tick yet. Wait for the run to load."));
    const auto &f = *at;
    const double kmh = static_cast<double>(f.linearSpeed.length()) * 3.6;
    const int ground = static_cast<int>(std::count(f.wheelContact.begin(), f.wheelContact.end(), true));
    const auto percent = [](float v) { return static_cast<int>(std::lround(v * 100.0f)); };
    QString text = QStringLiteral("%1 · %2 km/h · gear %3 · gas %4% · brake %5% · steer %6% · %7/4 wheels down · CP %8/%9")
                           .arg(race.timeText()).arg(kmh, 0, 'f', 1).arg(f.gear).arg(percent(f.accelerate))
                           .arg(percent(f.brake)).arg(percent(f.steering)).arg(ground)
                           .arg(f.checkpointsCollected).arg(f.checkpointsTotal);
    if (f.raceCompleted) text += QStringLiteral(" · finished");
    return Answer(text, {{QStringLiteral("time_ms"), static_cast<qlonglong>(f.timeMs)},
                         {QStringLiteral("speed_kmh"), kmh}, {QStringLiteral("gear"), f.gear},
                         {QStringLiteral("rpm"), f.rpm}, {QStringLiteral("gas"), f.accelerate},
                         {QStringLiteral("brake"), f.brake}, {QStringLiteral("steering"), f.steering},
                         {QStringLiteral("wheels_down"), ground},
                         {QStringLiteral("checkpoints"), f.checkpointsCollected},
                         {QStringLiteral("checkpoints_total"), f.checkpointsTotal},
                         {QStringLiteral("finished"), f.raceCompleted}});
}

// The map's checkpoint count and where the selected run picked them up,
// from the run's own simulated frames (not a static layout survey).
QVariantMap CheckpointList(const viewer::RaceViewerController &race) {
    if (!race.loaded() || race.tickCount() == 0)
        return Blocked(QStringLiteral("Open a map and select a run first."));
    const auto &frames = race.selectedRunFrames();
    if (frames.empty()) return Blocked(QStringLiteral("The selected run has no frames yet."));
    QStringList picked;
    QVariantList times;
    std::uint32_t seen = frames.front().checkpointsCollected;
    std::optional<qint64> finish;
    for (const auto &f : frames) {
        while (seen < f.checkpointsCollected) {
            ++seen;
            times.append(static_cast<qlonglong>(f.timeMs));
            if (picked.size() < 12) picked.append(QStringLiteral("%1 at %2 s").arg(seen).arg(f.timeMs / 1000.0, 0, 'f', 2));
        }
        if (!finish && f.raceCompleted) finish = f.timeMs;
    }
    const auto total = frames.back().checkpointsTotal;
    QString text = QStringLiteral("%1 checkpoint%2 on this map").arg(total).arg(total == 1 ? QString() : QStringLiteral("s"));
    text += picked.isEmpty() ? QStringLiteral(" · none picked up by this run")
                             : QStringLiteral(" · picked up: %1%2").arg(picked.join(QStringLiteral(", ")),
                                   times.size() > picked.size() ? QStringLiteral(", …") : QString());
    if (finish) text += QStringLiteral(" · finish at %1 s").arg(*finish / 1000.0, 0, 'f', 2);
    return Answer(text, {{QStringLiteral("total"), total}, {QStringLiteral("pickup_ms"), times},
                         {QStringLiteral("finish_ms"), finish ? QVariant(static_cast<qlonglong>(*finish)) : QVariant()}});
}

// The explicitly selected, completed History row of this TAS (as the History
// copy command requires), with its inputs; nothing when there is none.
std::optional<QVariantMap> SelectedHistoryRow(TabManager &tabs, const QObject *panel) {
    const auto pin = SelectedHistoryCopy(tabs, panel);
    auto *const model = tabs.history();
    if (!pin || !model) return {};
    const int row = model->indexOfKey(pin->key);
    if (row < 0) return {};
    auto values = model->get(row);
    values.insert(QStringLiteral("inputs"), model->inputsOf(row));
    if (values.value(QStringLiteral("inputs")).toString().trimmed().isEmpty()) return {};
    return values;
}

// Validate against the same parser as the search controller. A second event
// for the same action and tick would replace the first during materialization,
// so refuse instead of silently turning an append into an overwrite.
QString AppendInput(const QString &base, const QString &line, QString &candidate) {
    constexpr qsizetype kInteractiveLimit = 64 * 1024;
    if (base.size() > kInteractiveLimit)
        return QStringLiteral("This script is too large for a quick edit. Use the Inputs panel.");
    const auto old = ParseInputScript(base.toStdString());
    const auto add = ParseInputScript(line.toStdString());
    if (!old || !add || add.commands.empty()) return QStringLiteral("Resolve the script errors in Inputs first.");
    for (const auto &event : add.commands) {
        for (const auto &existing : old.commands) {
            if (existing.action == event.action && existing.userTimeMs == event.userTimeMs)
                return QStringLiteral("An input for this control already exists at %1 ms. Edit it in Inputs.")
                        .arg(event.userTimeMs);
        }
    }
    candidate = base;
    if (!candidate.isEmpty() && !candidate.endsWith(u'\n')) candidate += u'\n';
    candidate += line + u'\n';
    const auto parsed = ParseInputScript(candidate.toStdString());
    if (!parsed) return QString::fromStdString(*parsed.error);
    return {};
}

// Only semantic identity for presenting a control. Actual command admission and
// execution happen in the regular native dispatcher, including within programs.
QString GuidedCommandDetails(const TabManager &tabs,SearchController &search,const LocalIntent &intent,QVariantMap &data) {
    data={{"number",intent.integer},{"argument",intent.argument}};
    const auto action=intent.action;
    if(action==A::SetStrategy || action==A::SetTarget){
        const bool strategy=action==A::SetStrategy;
        const auto options=strategy ? search.searchAlgorithmOptions()
            : VoiceTargetChoices(search.evaluationTargetOptions(),search.evaluationTargetId(),intent.argument);
        QStringList labels;const auto choice=ResolveOption(options,intent.argument,labels,true);
        if(!choice)return QStringLiteral("No single option named %1. Nothing changed.").arg(intent.argument.left(60));
        data["id"]=choice->value("id");
    }
    if(action==A::SetOption){
        const auto found=ExactVoiceOption(tabs,intent);
        if(!found || found->status!=LocalOptionStatus::Ok || found->fields.size()!=1 || !found->owner)
            return found && !found->message.isEmpty()?found->message:QStringLiteral("No such option in this setup.");
        data["fieldKey"]=found->fields.front().key;data["ownerId"]=found->owner->id;
    }
    if((action==A::SetOption && intent.integer>0)||action==A::PassSetOne||action==A::PassMove||action==A::PassRemove||action==A::PassReset||
       action==A::PassDuplicate||action==A::PassRange||action==A::PassDescribe){
        const auto passes=search.modifierPasses();QVariantList rows;
        const auto last=action==A::PassRange?intent.argument.section(u':',1).toInt():intent.integer;
        if(intent.integer<1||last<intent.integer||last>passes.size())
            return QStringLiteral("No such pass in this setup. Nothing changed.");
        for(int n=intent.integer;n<=last;++n){
            const auto row=passes[n-1].toMap();
            rows<<QVariantMap{{"number",n},{"id",row.value("id")},{"enabled",row.value("enabled",true)}};
        }
        data["rowVisits"]=rows;
    }
    return {};
}

}  // namespace

LocalControl::LocalControl(TabManager &tabs, MutationBlocked blocked, QObject *parent)
    : QObject(parent), tabs_(tabs), blocked_(std::move(blocked)) {
    if (auto *model = tabs_.history()) {
        connect(model, &HistoryModel::rowsChanged, this, [this] {
            if (listing_) finishHistoryListing(false);
        }, Qt::QueuedConnection);
    }
    connect(&tabs_, &TabManager::currentChanged, this, &LocalControl::cancel);
    connect(&tabs_, &TabManager::currentChanged, this, &LocalControl::clearPassUndo);
    connect(&tabs_, &TabManager::countChanged, this, &LocalControl::cancel);
    connect(&tabs_, &TabManager::searchingChanged, this, &LocalControl::cancel);
}

void LocalControl::clearPassUndo() {
    if (!undo_) return;
    undo_.reset();
    emit passUndoChanged();
}

void LocalControl::bindHistory(QObject *history) {
    if (QThread::currentThread() != thread() || dispatching_ || history == history_) return;
    disconnect(historyChanged_);
    clearPassUndo();
    history_ = qobject_cast<EditHistory *>(history);
    if (history_) historyChanged_ = connect(history_, &EditHistory::stateChanged, this, &LocalControl::clearPassUndo);
}

void LocalControl::bindHistoryPanel(QObject *panel) {
    if (QThread::currentThread()!=thread() || dispatching_ || historyPanel_==panel) return;
    if (panel && panel->objectName()!=QLatin1String("historyPanel")) return;
    cancel();
    historyPanel_=panel;
}

void LocalControl::setHistoryCopyPending(bool pending) {
    if (historyCopyPending_==pending) return;
    historyCopyPending_=pending;
    emit historyCopyPendingChanged();
}

void LocalControl::setFirstRunTicket(quint64 ticket) {
    const bool before=firstRunPending();
    firstRunTicket_=ticket;
    if (firstRunPending()!=before) emit firstRunPendingChanged();
}

QVariantMap LocalControl::holdFinal(QString ticket,const char *source,std::function<QVariantMap()> resume){
    // One foreground request, as for all other in-flight native commands.
    // Keep only the final text/recognizer evidence, never audio or a pre-approved intent.
    if(heldFinal_)return Busy();
    heldFinal_=HeldFinal{ticket,std::move(resume)};
    if(qEnvironmentVariableIntValue("FOREVERTAS_VOICE_DIAGNOSTICS")==1)
        forevertas::diagnostics::Log("voice startup: held %s final (no text)",source);
    return {{"status",QStringLiteral("warming")},{"ticket",ticket},{"message",tr("Getting voice ready…")}};
}
void LocalControl::finishVoiceStartup(quint64 generation,bool usable){
    if(QThread::currentThread()!=thread() || generation!=moduleLoad_ || !moduleStarting_)return;
    moduleStarting_=false;
    if(qEnvironmentVariableIntValue("FOREVERTAS_VOICE_DIAGNOSTICS")==1)
        forevertas::diagnostics::Log("voice startup: verified module available=%d",int(usable));
    auto held=std::exchange(heldFinal_,std::nullopt);
    if(!held)return;
    const auto &ticket=held->ticket;
    const bool same=active_ && active_->ticket==ticket && valid(*active_) &&
        active_->setupRevision==active_->tab->setup()->revision() &&
        active_->searchSerial==active_->tab->controller()->searchSerial() &&
        active_->run==active_->tab->viewer()->selectedRunId();
    QVariantMap out;
    if(!same)out=Stale();
    else if(!usable)out=Blocked(tr("The voice module failed its check. Nothing ran."));
    else out=held->resume(); // normal arbitration, native permission checks, presentation and Undo
    if((!usable||!same)&&active_&&active_->ticket==ticket)cancel();
    emit startupCommandFinished(ticket,out);
}

QString LocalControl::begin() {
    if (QThread::currentThread() != thread() || dispatching_) return {};
    auto offered = std::exchange(replayChoice_,std::nullopt);
    auto comparison = std::exchange(comparisonChoice_,std::nullopt);
    cancel();
    if (offered && !offered->age.hasExpired(16000) && scopedView(*offered))
        replayChoice_ = std::move(offered);
    if (comparison && !comparison->age.hasExpired(16000) && scopedView(*comparison))
        comparisonChoice_=std::move(comparison);
    auto *const tab = tabs_.current();
    if (!tab || !tab->tas()) return {};
    Request &request=active_.emplace(requestFor(*tab));
    if (const auto option = tab->controller()->localBasicBuildOnBest())
        request.setup.insert(kBuildOnBestBefore, RememberBuildOnBest(*option));
    // Pin the original run and playhead before the utterance. Later playback
    // must not change what “next checkpoint” meant when the request began.
    if (!request.run.isEmpty()) {
        const auto snapshot = tab->viewer()->localReplayEventSnapshot();
        if (!snapshot.identity.runId.isEmpty())
            request.setup.insert(kWindowOrigin, QVariant::fromValue(LocalPassWindowOrigin{
                snapshot.identity, snapshot.currentMs}));
    }
    if (const auto serial = tab->viewer()->localSettledComparisonSerial())
        request.setup.insert(kLineComparison, QVariant::fromValue(*serial));
    if (const auto copy = SelectedHistoryCopy(tabs_,historyPanel_)) {
        request.setup.insert(kHistoryCopyPin,QVariant::fromValue(*copy));
        // Just remember identities at start. Do not inspect two timelines
        // or read archive files for a request whose final intent is unknown.
        const auto *const race=tab->viewer();
        QVariantMap epochs;
        if (const auto preview=race->localSettledInputPreviewSerial(tab->controller()->selectedInputsText(),true))
            epochs.insert(QStringLiteral("history"),QVariant::fromValue(*preview));
        if (const auto comparisonSerial=race->localSettledComparisonSerial())
            epochs.insert(QStringLiteral("comparison"),QVariant::fromValue(*comparisonSerial));
        request.setup.insert(kComparisonClocks,epochs);
    }
    return request.ticket;
}


QObject *LocalControl::voiceDockLayout() const { return voiceDock_.data(); }
void LocalControl::setVoiceDockLayout(QObject *layout) {
    voiceDock_ = qobject_cast<DockLayoutModel *>(layout);
}

void LocalControl::setVoiceInGameWireframeReady(bool ready) {
    if (graphicsView_->ingameWireframeReady == ready) return;
    graphicsView_->ingameWireframeReady = ready;
    ++graphicsView_->revision;
}

void LocalControl::setVoiceSimplifiedRealCarReady(bool ready) {
    if (graphicsView_->simplifiedRealCarReady == ready) return;
    graphicsView_->simplifiedRealCarReady = ready;
    ++graphicsView_->revision;
}

LocalControl::Request LocalControl::requestFor(TabSession &tab) {
    Request request;
    request.ticket=QString::number(++serial_);
    request.age.start();
    request.tab=&tab;
    request.tas=tab.tas();
    request.revision=request.tas->baseRevision();
    request.map=request.tas->scenarioPath();
    request.run=tab.viewer()->selectedRunId();
    request.searchSerial=tab.controller()->searchSerial();
    request.setupRevision=tab.setup()->revision();
    request.settledComparison=tab.viewer()->localSettledComparisonSerial();
    request.comparisonOffset=tab.viewer()->comparisonOffsetMs();
    auto &prefs = AppPreferences::Instance();
    request.trajectoryTail = prefs.trajectoryTailMs();
    request.graphicsViewRevision = graphicsView_->revision;
    request.graphicsScenario = tab.viewer()->localScenarioLoadSerial();
    request.graphicsPreferences = {prefs.graphicsViewPreference(GraphicsViewOption::InGameWireframe),
                                   prefs.graphicsViewPreference(GraphicsViewOption::SimplifiedRealCar)};
    request.voiceDock=voiceDock_;
    request.voiceDockReady=voiceDockReady_;
    request.voiceDockRevision=voiceDock_ ? voiceDock_->revision() : -1;
    request.comparisonDocument=tab.viewer()->comparisonSourceContext();
    return request;
}

void LocalControl::setOpenedReplayWaiting(std::optional<QVariantMap> receipt) {
    const bool before=openedReplayLoading();
    openedReplayWaiting_=std::move(receipt);
    if (openedReplayLoading()!=before) emit openedReplayLoadingChanged();
}

void LocalControl::abandonOpenedReplay(const QVariantMap &receipt) {
    // Defer the notice until ordinary focus/cancel cleanup is done. A
    // newer command owns its own receipt and must never be overwritten.
    const auto serial=serial_;
    QTimer::singleShot(0,this,[this,serial,receipt] {
        if (serial_==serial && !active_) {
            const bool remains=tabs_.indexOf(receipt.value(QStringLiteral("tab_id")).toString())>=0;
            emit historyCopyFinished(CopyNotMoved(receipt,remains
                ? QStringLiteral("The separate result tab remains. The checkpoint move was cancelled or its context changed.")
                : QStringLiteral("The result tab was opened, then closed before the checkpoint move.")));
        }
    });
}

QStringList LocalControl::suggest(const QString &partial) const {
    // No dispatch, state change, I/O or timer for prefixes or partial speech.
    return LocalExamples(partial);
}

void LocalControl::cancel() {
    choiceReview_.reset();
    if (QThread::currentThread() != thread()) return;
    if(auto held=std::exchange(heldFinal_,std::nullopt))
        emit startupCommandFinished(held->ticket,Result("cancelled",tr("Command cancelled before voice was ready.")));
    listing_.reset();
    ++replayOwnership_;
    if (openedReplayWaiting_) {
        const auto opened=*openedReplayWaiting_;
        setOpenedReplayWaiting(std::nullopt);
        abandonOpenedReplay(opened);
    }
    if (replayChoice_ && replayChoice_->openedReplay)
        abandonOpenedReplay(replayChoice_->openedReplay->receipt);
    replayChoice_.reset();
    comparisonChoice_.reset();
    if (historyCopyPending_) {
        ++historyCopyGeneration_;
        setHistoryCopyPending(false);
    }
    if (firstRunPending()) {
        const auto ticket=firstRunTicket_;
        ++firstRunGeneration_;
        setFirstRunTicket(0);
        GuidedRun::Instance().cancelLocal(ticket);
    }
    if (!active_) return;
    Request waiting = std::move(*active_);
    active_.reset();
    if (waiting.openedReplay) abandonOpenedReplay(waiting.openedReplay->receipt);
    if (waiting.replaySequence) cancelReplaySequence(waiting);
    restorePreview(waiting);
}

void LocalControl::finishHistoryListing(bool timedOut) {
    auto *const model = tabs_.history();
    if (!listing_ || dispatching_) return;
    if (!timedOut && model && (model->loading() || model->readingRows())) return;
    auto pending = std::move(*listing_);
    listing_.reset();
    auto result = Stale();
    const auto ticket = pending.request.ticket;
    if (model && valid(pending.request) && model->mapKey() == pending.mapKey && model->search() == pending.group) {
        QScopedValueRollback<bool> guard(dispatching_, true);
        result = timedOut ? Blocked(QStringLiteral("History is still loading. Open the panel to see progress."))
                          : dispatch(std::move(pending.request), LocalIntent{A::HistoryList, {}}, false);
        if (result.value(QStringLiteral("status")) == QLatin1String("accepted")) return;
    }
    AddRegistryBrief(result, A::HistoryList);
    result.insert(QStringLiteral("command"), QStringLiteral("history.list"));
    result.insert(QStringLiteral("request"), ticket);
    emit historyListingFinished(result);
}

bool LocalControl::valid(const Request &request) const {
    return !request.age.hasExpired(60000) && request.tab && request.tas &&
           request.tab == tabs_.current() && request.tas == request.tab->tas() &&
           request.tas->baseRevision() == request.revision && request.tas->scenarioPath() == request.map;
}

std::optional<LocalIntent> LocalControl::bindSpeechCandidate(const Request&request,const LocalIntent&in) const {
    const auto &race=*request.tab->viewer();auto &search=*request.tab->controller();
        LocalIntent v=in;
        if(v.passWindow||v.openedReplaySeek||v.replayFollowup!=LocalReplayFollowup::None||v.replayChoice)return {};
        switch(v.action){
        case A::SetTarget:case A::SetStrategy:{
            const auto options=v.action==A::SetTarget?VoiceTargetChoices(search.evaluationTargetOptions(), search.evaluationTargetId(), v.argument):search.searchAlgorithmOptions();
            QStringList labels;const auto row=ResolveOption(options,v.argument,labels,true);if(!row)return {};
            v.argument=row->value("id").toString();return v;}
        case A::PassSetOne:case A::PassRemove:case A::PassDescribe:case A::PassReset:case A::PassDuplicate:case A::PassMove:{
            const auto count=search.modifierPasses().size();
            if(v.integer<1||v.integer>count)return {};
            if(v.action==A::PassMove){bool ok=false;const int dest=v.argument.toInt(&ok);if(!ok||dest<1||dest>count)return {};}
            return v;}
        case A::JumpTab:return v.integer>=1&&v.integer<=tabs_.rowCount()?std::optional<LocalIntent>(v):std::nullopt;
        case A::Seek:{
            if(!race.loaded()||race.loading()||!race.tickCount())return {};
            if(v.replayEvent){const auto r=ResolveReplayEvent(*v.replayEvent,race.localReplayEventSnapshot());
                if(r.status!=ReplayEventStatus::Unique)return {};
                if(!r.timeMs)return {};
                v.argument=QString::number(*r.timeMs);return v;}
            viewer::GoToContext context;context.currentMs=race.timeMs();context.durationMs = race.durationMs();context.tickMs=10;
            const auto resolved=viewer::ResolveGoTo(v.argument,context);if(!resolved.timeMs)return {};
            v.argument=QString::number(*resolved.timeMs);return v;}
        case A::RestartGoal:{
            bool ok=false;(void)v.argument.section(QChar(0x1f),0,0).toDouble(&ok);if(!ok)return {};
            const auto cols=search.restartGoalColumns();if(cols.isEmpty())return {};
            const auto field=v.argument.section(QChar(0x1f),1);
            if(!field.isEmpty()){int found=0;for(const auto &c:cols)if(OptionKey(c.toMap().value("label").toString())==OptionKey(field))++found;
                if(found!=1)return {};}
            return v;}
        case A::Horizon:case A::CpuWorkers:case A::RestartAfterAttempts:return !search.running()&&v.integer>0?std::optional<LocalIntent>(v):std::nullopt;
        case A::SetBackend: {
            const auto &preferences=AppPreferences::Instance();
            const bool available=v.argument==QLatin1String("cuda") ? preferences.cudaAvailable() :
                                 v.argument==QLatin1String("hip") && preferences.hipAvailable();
            return !search.running() && available ? std::optional<LocalIntent>(v) : std::nullopt;
        }
        case A::Start:return !search.running()&&race.loaded()?std::optional<LocalIntent>(v):std::nullopt;
        case A::Stop:return search.running()?std::optional<LocalIntent>(v):std::nullopt;
        case A::Play:case A::Pause:case A::JumpBack:case A::Rewind:case A::Step:case A::Speed:
            return race.loaded()&&!race.loading()&&race.tickCount()>0?std::optional<LocalIntent>(v):std::nullopt;
        case A::Clock:case A::Status:case A::Help:return v;
        default: break;
        }
        // State-sensitive operations require their *own* validator. A
        // text-only route and a registry entry do not establish availability.
        return {};
}

QJsonObject LocalControl::voiceContext() const {
    const bool replay=replayChoice_&&!replayChoice_->age.hasExpired(16000)&&scopedView(*replayChoice_);
    const bool comparison=comparisonChoice_&&!comparisonChoice_->age.hasExpired(16000)&&scopedView(*comparisonChoice_);
    QJsonObject context;
    context.insert(QStringLiteral("search_controls_panel_ready_v1"), voiceDockReady_ && voiceDock_);
    context.insert(QStringLiteral("ingame_wireframe_ready_v1"), voiceInGameWireframeReady());
    context.insert(QStringLiteral("simplified_real_car_ready_v1"), voiceSimplifiedRealCarReady());
    // Exposed only by a host whose engine understands search-clock/ordinal
    // windows. An older host's generic setup.condition proves no such support.
    context.insert(QStringLiteral("condition_search_windows_v1"), true);
    if(replay||comparison) context.insert(QStringLiteral("pending_choice"),true);
    if(auto *tab=tabs_.current();tab && tab->viewer()) {
        QJsonArray rows;
        for(const auto &row:comparisonSources(tab->viewer()->comparisonSourceContext()))
            rows.append(QJsonObject{{"id",row.id},{"kind",row.kind},{"name",row.name}});
        context.insert(QStringLiteral("comparison_input_sources_v1"),rows);
    }
    if(auto *const tab=tabs_.current()) {
        const auto &search = *tab->controller();
        QJsonArray goals;
        for (const auto &row : search.evaluationTargetOptions()) {
            const auto id = row.toMap().value(QStringLiteral("id")).toString();
            if (id == u"stunt-points")
                goals.append(id);
        }
        context.insert(QStringLiteral("race_goal_choices_v1"),
                       QJsonObject{{"available",goals},{"selected",search.evaluationTargetId()},
                                   {"editable",search.localVoiceSearchSetupEditable() && !(blocked_ && blocked_())}});
        const auto ready = search.localVoiceGpuBackends();
        const auto devices = QJsonArray::fromStringList(ready);
        const auto configured = search.simulationBackendId();
        const bool selectedReady = ready.contains(configured);
        // Keep the older request fields for modules already in use.
        context.insert(QStringLiteral("local_gpu_choices_v1"), devices);
        if (selectedReady) context.insert(QStringLiteral("selected_local_gpu_v1"), configured);
        context.insert(QStringLiteral("local_gpu_setter_v1"),
                       QJsonObject{{"available",devices},
                                   {"selected",selectedReady ? QJsonValue(configured) : QJsonValue(QJsonValue::Null)},
                                   {"editable",search.localVoiceSearchSetupEditable() && !(blocked_ && blocked_())}});
    }
    return context;
}

bool LocalControl::freshChoice(const QString &id) const {
    if(id.isEmpty()||!choiceReview_||choiceReview_->id!=id||choiceReview_->age.hasExpired(30000)||!active_||
       active_->ticket!=choiceReview_->origin||!valid(*active_)||dispatching_||QThread::currentThread()!=thread())return false;
    return active_->tab->setup()->revision()==active_->setupRevision &&
           active_->tab->controller()->searchSerial()==active_->searchSerial &&
           active_->tab->viewer()->selectedRunId()==active_->run;
}
// The recognizer's readings ({text, score}) as the request's alternatives ({text, logprob}).
static QJsonArray SpeechReadings(const QVariantList &rows){
    QJsonArray alternatives;
    for(const auto &row:rows){
        const auto value=row.toMap();bool ok=false;const auto score=value.value("score").toDouble(&ok);
        QJsonObject reading{{"text",value.value("text").canConvert<QString>()?QJsonValue(value.value("text").toString()):QJsonValue()}};
        if(ok&&std::isfinite(score))reading.insert(QStringLiteral("logprob"),score);
        else if(ok)reading.insert(QStringLiteral("nonfinite"),true);
        else reading.insert(QStringLiteral("logprob"),QJsonValue());
        alternatives.append(reading);
    }
    return alternatives;
}
QVariantMap LocalControl::offerSpeechAlternatives(const QString &ticket,const QVariantList &rows,const QString &witness,bool permitNavigation){
    // The readings are understood by the voice module (agreement, the card, the one seek every
    // reading names); binding them to the shown run stays here. A card never changes an edit.
    QString error;
    const auto answer=askReadings(ticket,rows,witness,permitNavigation,false,&error);
    if(!answer)return error.isEmpty()?Stale():Blocked(error);
    const auto status=answer->value(QStringLiteral("status_hint")).toString();
    if(status==QLatin1String("navigate")){
        const auto text=answer->value(QStringLiteral("chosen_text")).toString();
        auto out=submit(ticket,text);out["beam_navigation"]=out.value("status")=="ok";out["text"]=text;return out;
    }
    if(status!=QLatin1String("choices"))return readingsResult(*answer);
    return presentChoices(ticket,*answer);
}
// The card of readings a module answer offers (options with their bound intents): shown, never run here.
QVariantMap LocalControl::presentChoices(const QString &ticket,const QJsonObject &answer){
    if(!active_||active_->ticket!=ticket||!valid(*active_))return Stale();
    QList<BeamChoice> entries;
    for(const auto &o:answer.value(QStringLiteral("options")).toArray()){
        const auto option=o.toObject();QString why;
        const auto steps=option.value(QStringLiteral("steps")).toArray();
        const auto step=steps.size()==1?DecodeLocalProgramStep(steps.first().toObject(),&why):std::nullopt;
        const auto bound=DecodeLocalIntent(option.value(QStringLiteral("bound")).toObject(),&why);
        if(!step||!step->command||!bound)return Blocked(QStringLiteral("The voice module offered a reading this ForeverTAS cannot read. Nothing changed."));
        QStringList numbers;for(const auto &n:option.value(QStringLiteral("numbers")).toArray())numbers<<n.toString();
        entries<<BeamChoice{option.value(QStringLiteral("label")).toString(),numbers,0.,*bound,*step->command};
    }
    auto &offer=choiceReview_.emplace();offer.origin=ticket;offer.id=QUuid::createUuid().toString(QUuid::WithoutBraces);
    offer.choices=entries;offer.allowDefault=answer.value(QStringLiteral("allow_default")).toBool();offer.age.start();QVariantList shown;
    for(const auto &c:offer.choices)shown<<QVariantMap{{"text",c.text},{"command",QString::fromLatin1(LocalActionId(c.intent.action))},{"numbers",c.numbers}};
    return {{"status","choices"},{"offer",offer.id},{"choices",shown},{"unavailable",answer.value(QStringLiteral("unavailable")).toInt()},
            {"top_available",offer.allowDefault},{"vocabulary",ChoiceVocabulary(offer.choices)},{"message",answer.value(QStringLiteral("question")).toString()}};
}
// One readings request (with its bind rounds); nullopt + empty error = stale ticket.
std::optional<QJsonObject> LocalControl::askReadings(const QString &ticket,const QVariantList &rows,const QString &witness,
                                                     bool permitNavigation,bool rankOnly,QString *error) const {
    if(QThread::currentThread()!=thread()||dispatching_||!active_||active_->ticket!=ticket||!valid(*active_))return std::nullopt;
    QJsonObject fields{{"mode","readings"},{"transcript",witness},{"alternatives",SpeechReadings(rows)},
                       {"permit_navigation",permitNavigation},{"rank_only",rankOnly}};
    if(const auto context=voiceContext();!context.isEmpty())fields.insert(QStringLiteral("context"),context);
    const Request &request=*active_;
    auto answer=AskVoiceUnderstandingBound(fields,[&](const LocalIntent &v){return bindSpeechCandidate(request,v);},error);
    if(answer.isEmpty()){if(error->isEmpty())*error=QStringLiteral("Voice understanding is not available. Nothing changed.");return std::nullopt;}
    return answer;
}
// Today's result of the agreement step from a readings answer.
QVariantMap LocalControl::readingsResult(const QJsonObject &answer) const {
    const auto status=answer.value(QStringLiteral("status_hint")).toString();
    const auto reason=answer.value(QStringLiteral("reason")).toString();
    if(status==QLatin1String("agree"))
        return {{QStringLiteral("status"),QStringLiteral("ok")},{QStringLiteral("text"),answer.value(QStringLiteral("chosen_text")).toString()},
                {QStringLiteral("command"),answer.value(QStringLiteral("command")).toString()},{QStringLiteral("live_checked"),true},
                {QStringLiteral("witness_agreed"),answer.value(QStringLiteral("witness_agreed")).toBool()}};
    if(status==QLatin1String("blocked"))return Blocked(reason);
    return Result(status==QLatin1String("disagree")?"disagree":"unsupported",reason);
}
QString LocalControl::beginAlternativeReply(const QString &offer){
    if(!freshChoice(offer))return {};
    choiceReview_->reply=QUuid::createUuid().toString(QUuid::WithoutBraces);choiceReview_->replyAge.start();return choiceReview_->reply;
}
QVariantMap LocalControl::answerAlternative(const QString &offer,const QString &reply,const QString &words,double confidence,bool guided){
    return choiceResponse(offer,reply,words,confidence,false,guided);
}
QVariantMap LocalControl::answerNativeAlternative(const QString &offer,const QString &reply,const QString &words,bool guided){
    // Public Moonshine top-1 has no calibrated probabilities; do not make one
    // up. The user must have deliberately pressed to answer an existing,
    // focused card, and the complete final must match a displayed option.
    return choiceResponse(offer,reply,words,-1.,true,guided);
}
QVariantMap LocalControl::answerAlternativeFinal(const QString &offer,const QString &reply,const QString &words,
                                              const QVariantList &readings,double confidence,bool nativeFinal,bool guided) {
    return choiceResponse(offer, reply, words, nativeFinal ? -1. : confidence, nativeFinal, guided, readings);
}

QVariantMap LocalControl::choiceResponse(const QString &offer,const QString &reply,const QString &words,double confidence,
                                        bool nativeFinal,bool guided,const QVariantList &readings){
    if(!freshChoice(offer)||reply.isEmpty()||reply!=choiceReview_->reply||choiceReview_->replyAge.hasExpired(15000))return Stale();
    choiceReview_->reply.clear();
    if (words.size() > 256 || words.contains(u'\n') || words.contains(u'\r') ||
        words.contains(QChar::Null) || readings.size() > 12)
        return Result("unrelated", tr("Choose an option or cancel."));
    const auto alternatives = SpeechReadings(readings);
    double best = -std::numeric_limits<double>::infinity();
    for (const auto &row : alternatives) {
        const auto item = row.toObject();
        const auto text = item.value(QStringLiteral("text"));
        const auto score = item.value(QStringLiteral("logprob"));
        if (!text.isString() || text.toString().trimmed().isEmpty() || text.toString().size() > 256 ||
            text.toString().contains(u'\n') || text.toString().contains(u'\r') || text.toString().contains(QChar::Null) ||
            item.value(QStringLiteral("nonfinite")).toBool() || !score.isDouble() || !std::isfinite(score.toDouble()))
            return Result("unrelated", tr("Choose an option or cancel."));
        best = std::max(best, score.toDouble());
    }
    // The words are understood by the voice module against the options shown; the card's
    // freshness, the binding and the execution stay here.
    QJsonArray options;
    for(const auto &c:choiceReview_->choices)
        options.append(QJsonObject{{"label",c.text},{"numbers",QJsonArray::fromStringList(c.numbers)},
                                   {"steps",QJsonArray{QJsonObject{{"capability",VoiceCapabilityName(c.intent.action)},
                                                                   {"args",EncodeLocalIntent(c.parsed.value_or(c.intent))}}}}});
    LocalVoiceInput input;
    input.text=words;input.speech=true;input.confidence=confidence;input.nativeFinal=nativeFinal;
    input.pending=LocalVoicePending{choiceReview_->id,options,choiceReview_->allowDefault};
    auto context = voiceContext();
    context.insert(QStringLiteral("choice_reply_readings_v1"), true);
    QString error;
    const auto decision=UnderstandVoiceText(input,&error,context,alternatives);
    if(!decision)return Blocked(error);
    using B=LocalVoiceDecision::Branch;
    if (decision->branch == B::Cancelled || decision->branch == B::Choice) {
        if (!freshChoice(offer)) return Stale();
        // An older module may still answer from top-1. Rebind the displayed
        // reply independently before allowing it to choose or dismiss a card.
        const auto agrees = [&](const QString &heard) {
            const auto v = ResolveChoiceAnswer(heard, choiceReview_->choices, true);
            if (decision->branch == B::Cancelled) return v.action == ChoiceAnswer::Cancel;
            return v.action == ChoiceAnswer::Select && v.index == decision->choice &&
                   (!v.genericDefault || choiceReview_->allowDefault);
        };
        const bool observed = nativeFinal || (std::isfinite(confidence) && confidence <= 1. &&
                                              confidence >= (decision->branch == B::Cancelled ? .5 : .92));
        bool agree = observed && agrees(words);
        for (const auto &row : alternatives) {
            const auto item = row.toObject();
            if (item.value(QStringLiteral("logprob")).toDouble() >= best - 3. &&
                !agrees(item.value(QStringLiteral("text")).toString())) agree = false;
        }
        if (!agree) return Result("unrelated", tr("I heard more than one choice. Say its number or click it."));
    }
    if(decision->branch==B::Cancelled){cancel();return Result("cancelled",decision->message);}
    if(decision->branch==B::Choice)return clickAlternative(offer,decision->choice,guided);
    return Result("unrelated",decision->branch==B::Unrelated?decision->message:QStringLiteral("Choose an option or cancel."));
}
QVariantMap LocalControl::clickAlternative(const QString &offer,int index,bool guided){
    if(!freshChoice(offer)||index<0||index>=choiceReview_->choices.size())return Stale();
    const auto selected=choiceReview_->choices[index];const auto origin=choiceReview_->origin;
    const auto &parsed=selected.parsed;  // the reading as understood when the card was made
    if(!parsed||!bindSpeechCandidate(*active_,*parsed))return Stale();
    choiceReview_.reset();
    if(guided && !watchedWindow_.isNull()){
        // Only the freshly bound reading explicitly selected on this card.
        // Do not reinterpret it as a new acoustic command or approve another edit.
        LocalVoiceDecision chosen;chosen.branch=LocalVoiceDecision::Branch::Intent;chosen.intent=parsed;
        auto out=followSpeech(origin,selected.text,chosen,true,true);out["chosen_text"]=selected.text;return out;
    }
    auto result=submit(origin,selected.text);
    // This user's single explicit choice approves exactly this freshly
    // materialized native edit, not any earlier or unrelated generic review.
    if(result.value("status")=="review"&&result.value("command").toString()==QString::fromLatin1(LocalActionId(selected.intent.action))){
        const auto token=result.value("ticket").toString();if(!token.isEmpty())result=confirm(token);
    }
    result["chosen_text"]=selected.text;return result;
}

QVariantMap LocalControl::resolveSpeechAlternatives(const QString &ticket,const QVariantList &rows,const QString &witness) const {
    QString error;
    const auto answer=askReadings(ticket,rows,witness,false,true,&error);
    if(!answer)return error.isEmpty()?Stale():Blocked(error);
    return readingsResult(*answer);
}

namespace {
bool ClearCommandKeepsCard(LocalAction action);
// A command that may add the one edit-history step a later voice "undo" takes back.
bool MayOwnVoiceStep(LocalAction action) {
    const auto effect = LocalActionEffect(action);
    return effect != LocalEffect::Read && effect != LocalEffect::View && action != LocalAction::UndoVoiceEdit &&
           action != LocalAction::RedoVoiceEdit;
}
}  // namespace

QVariantMap LocalControl::submit(const QString &ticket, const QString &text) {
    if (QThread::currentThread() != thread() || dispatching_) return Busy();
    if (!active_ || active_->ticket != ticket || active_->review || active_->guided || active_->composed) return Stale();
    if(moduleStarting_){
        if(!valid(*active_))return Stale();
        if(text.size()>kMaxVoiceText)return Blocked(VoiceTextTooLong());
        return holdFinal(ticket,"typed",[this,ticket,text]{return submit(ticket,text);});
    }
    std::optional<LocalIntent> intent;
    QVariantMap result;
    QPointer<TabSession> tab;
    quint64 steps = 0;
    {
        QScopedValueRollback<bool> guard(dispatching_, true);
        Request request = std::move(*active_);
        active_.reset();  // consume before a controller can synchronously re-enter
        if (!valid(request)) return Stale();
        LocalVoiceInput input;
        input.text = text;
        QString error;
        const auto decision = UnderstandVoiceText(input, &error, voiceContext());
        if (!decision) return Blocked(error);
        using B = LocalVoiceDecision::Branch;
        switch (decision->branch) {
        case B::Plan: return prepareComposed(std::move(request), *decision->plan, false);
        case B::Program: return programConsentOrRun(std::move(request), *decision->program);  // one program, all or nothing
        case B::Clarify: return Result("clarify", decision->message);
        case B::Blocked: return Blocked(decision->message);
        case B::Invalid: case B::None:
        case B::Choice: case B::Cancelled: case B::Unrelated:  // card answers: only for a pending card
            return Result("invalid", decision->message);
        case B::Proposal: case B::Uncertain: return Result("proposal", decision->message);
        case B::Intent: break;
        }
        intent = *decision->intent;
        tab = request.tab;
        if (MayOwnVoiceStep(intent->action) && history_ && tab && history_->controller() == tab->controller())
            history_->flush();
        steps = history_ ? history_->recordedSteps() : 0;
        result = dispatch(std::move(request), *intent, false);
    }
    // "Run clear commands" holds for typed commands as for a spoken one on release: a clear change runs at once
    // as one undo step where available. The optional consequence preference is independent of acoustic ambiguity.
    if (AppPreferences::Instance().voiceRunClearCommands() &&
        result.value(QStringLiteral("status")).toString() == QLatin1String("review") &&
        !ClearCommandKeepsCard(intent->action))
        result = confirm(result.value(QStringLiteral("ticket")).toString());
    if (MayOwnVoiceStep(intent->action) && result.value(QStringLiteral("status")).toString() == QLatin1String("ok"))
        recordVoiceEdit(tab, steps, text.simplified().left(80));
    AddRegistryBrief(result, intent->action);
    result.insert(QStringLiteral("command"), QString::fromLatin1(LocalActionId(intent->action)));
    result.insert(QStringLiteral("request"), ticket);
    return result;
}

QVariantMap LocalControl::submitSpeech(const QString &ticket, const QString &text, double confidence) {
    return speech(ticket, text, confidence, false);
}

QVariantMap LocalControl::stageSpeech(const QString &ticket, const QString &text, double confidence) {
    return speech(ticket, text, confidence, true);
}

QVariantMap LocalControl::speakFinal(const QString &ticket,const QString &text,const QVariantList &readings,double confidence,
                                     bool nativeFinal,bool stable,bool guidePasses){
    // One speech request with the engine's N-best readings: the module's answer is the whole decision
    // (interface Change 4); the app binds readings to the shown run when asked and does what it says.
    if (QThread::currentThread() != thread() || dispatching_) return Busy();
    if (!active_ || active_->ticket != ticket || active_->review || active_->guided ||
        active_->composed || !valid(*active_)) return Stale();
    if(text.size()>kMaxVoiceText)return Blocked(VoiceTextTooLong());
    if(readings.size()>32)return Blocked(tr("Too much recognition data. Nothing ran."));
    for(const auto &row:readings){
        const auto v=row.toMap();
        if(v.value("text").toString().size()>kMaxVoiceText)return Blocked(VoiceTextTooLong());
        if(v.size()>4)return Blocked(tr("Too much recognition data. Nothing ran."));
    }
    if(moduleStarting_){
        return holdFinal(ticket,"spoken",[this,ticket,text,readings,confidence,nativeFinal,stable,guidePasses]{
            return speakFinal(ticket,text,readings,confidence,nativeFinal,stable,guidePasses);
        });
    }
    LocalVoiceInput input;
    input.text = text;
    input.speech = true;
    input.confidence = nativeFinal ? -1. : confidence;
    input.nativeFinal = nativeFinal;
    input.stable = stable;
    input.previewStaged = active_->preview.has_value();
    QJsonObject fields = LocalVoiceRequestFields(input);
    fields.insert(QStringLiteral("alternatives"), SpeechReadings(readings));
    if (const auto context = voiceContext(); !context.isEmpty()) fields.insert(QStringLiteral("context"), context);
    QString error;
    const Request &request = *active_;
    const auto answer = AskVoiceUnderstandingBound(fields, [&](const LocalIntent &v){return bindSpeechCandidate(request,v);}, &error);
    if (answer.isEmpty()) return error.isEmpty() ? Stale() : Blocked(error);
    if (!active_ || active_->ticket != ticket || !valid(*active_)) return Stale();
    const auto heard = answer.value(QStringLiteral("text")).toString();
    const QString said = heard.isEmpty() ? text : heard;
    auto withText = [&](QVariantMap out){ if (!heard.isEmpty()) out.insert(QStringLiteral("text"), heard); return out; };
    const auto status = answer.value(QStringLiteral("status_hint")).toString();
    if (answer.value(QStringLiteral("kind")).toString() == QLatin1String("clarify") &&
        !answer.value(QStringLiteral("options")).toArray().isEmpty())
        return withText(presentChoices(ticket, answer));
    if (answer.value(QStringLiteral("kind")).toString() == QLatin1String("refuse") && status == QLatin1String("disagree"))
        return withText(Result("disagree", answer.value(QStringLiteral("reason")).toString()));
    QString why;
    const auto decision = DecodeLocalVoiceDecision(answer, &why);
    if (!decision)
        return Blocked(QStringLiteral("The voice module answered something this ForeverTAS cannot use (%1). Nothing changed.").arg(why));
    return withText(followSpeech(ticket, said, *decision, guidePasses, true));
}
QVariantMap LocalControl::speech(const QString &ticket, const QString &text, double confidence, bool guidePasses,bool nativeFinal,bool stable) {
    if (QThread::currentThread() != thread() || dispatching_) return Busy();
    if (!active_ || active_->ticket != ticket || active_->review || active_->guided ||
        active_->composed || !valid(*active_)) return Stale();
    LocalVoiceInput input;
    input.text = text;
    input.speech = true;
    input.confidence = confidence;
    input.nativeFinal = nativeFinal;
    input.stable = stable;
    input.previewStaged = active_->preview.has_value();
    QString error;
    const auto decision = UnderstandVoiceText(input, &error, voiceContext());
    if (!decision) return Blocked(error);
    return followSpeech(ticket, text, *decision, guidePasses);
}
// What a spoken final does once the module has decided it: run (destructive commands reach the
// ordinary review), the one-option card, a proposal, or why not.
namespace {
// Review-class actions that keep their card even for a clear spoken command: they delete, overwrite or export, close a
// tab, or start / stop / evaluate a search.
bool ClearCommandKeepsCard(LocalAction action) {
    if (!AppPreferences::Instance().voiceConfirmConsequences()) return false;
    using A = LocalAction;
    switch (action) {
    case A::DeleteInputsAfter: case A::DeleteInputsBetween: case A::DeleteInputsAt: case A::PassRemove: case A::PassReset:
    case A::ConditionClear: case A::TabClose: case A::RemoveAttemptAlert: case A::ExportBest: case A::UndoExport:
    case A::KeepBest: case A::UndoBase: case A::SetupToTas: case A::HistoryKeep: case A::TasOpen: case A::ResetLayout:
    case A::Start: case A::Stop: case A::EvaluateBase: case A::CancelEvaluation:
    // not in the edit history (no undo step to take them back): they keep their card
    case A::SetupSave: case A::ImprovementSound: case A::TasBranchHere: case A::TasFromStart: case A::TabRename:
    case A::TasRename: case A::AttemptAlert:
        return true;
    default:
        return false;
    }
}
}  // namespace

// Mark the one real history step a completed command just added. If no step
// was added, there is nothing for a later voice Undo to own.
void LocalControl::recordVoiceEdit(const QPointer<TabSession> &tab, quint64 stepsBefore, const QString &what) {
    if (!history_ || !tab || history_->controller() != tab->controller()) return;
    history_->flush();
    history_->markVoiceStep(stepsBefore, tab->id(), what.isEmpty() ? QStringLiteral("the voice change") : what);
}

QVariantMap LocalControl::submitPresented(const QString &ticket,const QString &text){
    if(watchedWindow_.isNull())return submit(ticket,text);
    if(QThread::currentThread()!=thread() || dispatching_)return Busy();
    if(!active_||active_->ticket!=ticket||active_->review||active_->guided||active_->composed||!valid(*active_))return Stale();
    if(moduleStarting_){
        if(text.size()>kMaxVoiceText)return Blocked(VoiceTextTooLong());
        return holdFinal(ticket,"typed",[this,ticket,text]{return submitPresented(ticket,text);});
    }
    LocalVoiceInput input;input.text=text;QString error;
    const auto decision=UnderstandVoiceText(input,&error,voiceContext());
    if(!decision)return Blocked(error);
    // This is a typed final, not a synthetic high-confidence microphone reading.
    return followSpeech(ticket,text,*decision,true,AppPreferences::Instance().voiceRunClearCommands());
}

QVariantMap LocalControl::followSpeech(const QString &ticket, const QString &text, const LocalVoiceDecision &decisionValue, bool guidePasses, bool applyClear) {
    const bool present=guidePasses && !watchedWindow_.isNull();
    if(active_){active_->wholeGuide=present;active_->runClearAfterGuide=applyClear;}
    const auto *const decision = &decisionValue;
    using B = LocalVoiceDecision::Branch;
    switch (decision->branch) {
    case B::Program: {
        QScopedValueRollback<bool> guard(dispatching_, true);
        Request request = std::move(*active_);
        active_.reset();
        if(present){
            QVariantList visits;
            for(const auto &step:decision->program->steps){
                QVariantMap visit;
                if(step.command){
                    const auto problem=GuidedCommandDetails(tabs_,*request.tab->controller(),*step.command,visit);
                    if(!problem.isEmpty())return Blocked(problem);
                }
                visit["key"]=step.command ? QString::fromLatin1(LocalActionId(step.command->action)) : step.kind;
                if (step.kind == u"race_goal_v1")
                    visit["race_goal"] = step.fields.value(QStringLiteral("goal")).toString();
                if(step.kind==QLatin1String("gpu_basic_v1"))
                    visit["backend"]=step.fields.value(QStringLiteral("backend")).toString();
                if(step.kind==QLatin1String("distance_to_finish_configure_v1"))
                    visit["basic"]=step.fields.value(QStringLiteral("basic")).toBool();
                if (const auto feature = LocalFeatureSetupKind(step.kind, step.fields)) {
                    const auto failFeature = [&](const QString &problem) {
                        restorePreview(request);
                        return problem.isEmpty() ? Stale() : Blocked(problem + tr(" Nothing changed."));
                    };
                    if (decision->program->steps.size() != 1)
                        return failFeature(tr("Give that setting on its own."));
                    QString problem;
                    if (!stageFeatureSetup(request, *feature, step.fields, problem)) return failFeature(problem);
                    // The view locates the actual controls just before visiting
                    // them. In particular, visit the named pass's dropdown first.
                    if (*feature == LocalFeatureSetup::SteeringHold) {
                        visit["pass_number"] = step.fields.value("pass_number").toInt();
                        QStringList keys;
                        if (step.fields.contains("minimum_ms")) keys << QStringLiteral("steerMinHoldMs");
                        if (step.fields.contains("maximum_ms")) keys << QStringLiteral("steerMaxHoldMs");
                        visit["feature_fields"] = keys;
                    }
                    if (*feature == LocalFeatureSetup::ComparisonShift)
                        visit["key"] = QStringLiteral("comparison_offset_v1"); // the same Graphics control
                    if (*feature == LocalFeatureSetup::VelocityHold)
                        visit["feature_field"] = QStringLiteral("holdTicks");
                }
                if(step.kind==QLatin1String("window")){
                    const auto from=qRound64(step.fields.value("from_s").toDouble()*1000.);
                    const auto to=qRound64(step.fields.value("to_s").toDouble()*1000.);
                    if(from<0||from>std::numeric_limits<int>::max())return Blocked(QStringLiteral("Invalid pass window."));
                    QString problem;const auto rows=request.tab->controller()->previewLocalPassWindows(int(from),to,problem);
                    if(!rows)return Blocked(problem);
                    visit["passes"]=*rows;visit["min_ms"]=from;visit["max_ms"]=to;
                }
                visits<<visit;
            }
            request.guidedProgram=std::make_shared<LocalProgram>(*decision->program);
            auto out=prepare(std::move(request),LocalIntent{A::Status, {}},{{"steps",visits}});
            out["command"]=QStringLiteral("voice.program");return out;
        }
        return programConsentOrRun(std::move(request), *decision->program);
    }
    case B::Plan: case B::Blocked: {
        QScopedValueRollback<bool> guard(dispatching_, true);
        Request request = std::move(*active_);
        active_.reset();
        if (decision->branch == B::Plan) return prepareComposed(std::move(request), *decision->plan, guidePasses);
        if (decision->restorePreview) restorePreview(request);
        return Blocked(decision->message);
    }
    case B::Clarify: return Result("clarify", decision->message);
    case B::Uncertain: {
        // One reading, offered as a card when it binds to the current run.
        if (const auto bound = bindSpeechCandidate(*active_, *decision->intent)) {
            auto &offer=choiceReview_.emplace();offer.origin=ticket;offer.id=QUuid::createUuid().toString(QUuid::WithoutBraces);
            offer.choices={BeamChoice{text,decision->numbers,0.,*bound,*decision->intent}};offer.allowDefault=true;offer.age.start();
            const auto &c=offer.choices.first();
            QVariantList shown{QVariantMap{{"text",c.text},{"command",QString::fromLatin1(LocalActionId(c.intent.action))},{"numbers",c.numbers}}};
            return {{"status","choices"},{"offer",offer.id},{"choices",shown},{"top_available",true},{"source","native_final"},
                    {"vocabulary",ChoiceVocabulary(offer.choices)},{"message",QStringLiteral("Apply what I heard?")}};
        }
        return Result("proposal", decision->message);
    }
    case B::Proposal: return Result("proposal", decision->message);
    case B::Invalid: case B::None:
    case B::Choice: case B::Cancelled: case B::Unrelated:  // card answers: only for a pending card
        return Result("invalid", decision->message);
    case B::Intent: break;
    }
    const LocalIntent &intent = *decision->intent;
    // A real guided window visits the control before applying. Clear actions may
    // skip their optional consequence card, never an acoustic ambiguity or native check.
    const auto effect = LocalActionEffect(intent.action);
    const bool guide = present || (guidePasses && !(applyClear && (effect == LocalEffect::Read || effect == LocalEffect::View)));
    QVariantMap result;
    QPointer<TabSession> tab = active_->tab;
    const bool mayOwnStep = effect != LocalEffect::Read && effect != LocalEffect::View &&
                            intent.action != LocalAction::UndoVoiceEdit && intent.action != LocalAction::RedoVoiceEdit;
    if (mayOwnStep && history_ && tab && history_->controller() == tab->controller()) history_->flush();
    const auto steps = history_ ? history_->recordedSteps() : 0;
    {
        QScopedValueRollback<bool> guard(dispatching_, true);
        Request request = std::move(*active_);
        active_.reset();
        result = dispatch(std::move(request), intent, false, guide);
    }
    if (applyClear && result.value(QStringLiteral("status")).toString() == QLatin1String("review") && !ClearCommandKeepsCard(intent.action))
        result = confirm(result.value(QStringLiteral("ticket")).toString());
    if (mayOwnStep && result.value(QStringLiteral("status")).toString() == QLatin1String("ok")) {
        QString said = text.simplified();
        while (!said.isEmpty() && QStringLiteral(".!?,;:").contains(said.back())) said.chop(1);
        if (said.size() > 80) said = said.left(79) + QStringLiteral("…");
        recordVoiceEdit(tab, steps, said);
    }
    AddRegistryBrief(result, intent.action);
    result.insert(QStringLiteral("command"), QString::fromLatin1(LocalActionId(intent.action)));
    result.insert(QStringLiteral("request"), ticket);
    return result;
}



bool LocalControl::scopedView(const Request &request) const {
    if (!valid(request) || (blocked_ && blocked_()) ||
        request.setupRevision != request.tab->setup()->revision() ||
        request.searchSerial != request.tab->controller()->searchSerial()) return false;
    auto &race = *request.tab->viewer();
    return request.run == race.selectedRunId() && !race.loading() && !race.manualDriving() &&
           !race.rewinding() && !race.simulationDebugger()->active();
}

bool LocalControl::validGuided(const Request &request) const {
    const bool readonly=request.guided && LocalActionEffect(request.guided->action)==LocalEffect::Read;
    if(request.genericGuide && request.guided && (readonly || request.guided->action==A::DriveStop || request.guided->action==A::DebugStop)){
        // A stop-driving guide must remain possible while driving, just as a
        // stop-debugging guide must work while the debugger is open. The
        // ordinary dispatch repeats the operation-specific checks at commit.
        return !request.guideAge.hasExpired(14000) && valid(request) && request.tab && (readonly || !(blocked_ && blocked_())) &&
               request.setupRevision==request.tab->setup()->revision() &&
               request.searchSerial==request.tab->controller()->searchSerial() &&
               request.run==request.tab->viewer()->selectedRunId();
    }
    return (request.guided || request.composed) && !request.guideAge.hasExpired(14000) && scopedView(request);
}

LocalPlanObservation LocalControl::observeReplaySequence(const Request &request) const {
    LocalPlanObservation out;
    if (!scopedView(request)) return out;
    const auto *const tab=request.tab.data();
    const auto *const race=tab->viewer();
    auto &replay=out.replay;
    replay=race->localReplayEventSnapshot();
    if (replay.identity.runId.isEmpty()) return out;
    // Serialize the exact native value types, not reinterpreted transcript
    // values. This only happens at the native stages (not every paint frame).
    QByteArray setup;
    QDataStream stream(&setup,QIODevice::WriteOnly);
    stream.setVersion(QDataStream::Qt_6_0);
    stream << tab->setup()->values();
    if (stream.status()!=QDataStream::Ok) return out;
    out.tab={request.ticket.toULongLong(), tab->id(), request.tas->id(),request.tas->mapKey(),
             request.tas->baseRevision(),tab->setup()->revision(),tab->controller()->searchSerial(),
             QCryptographicHash::hash(setup,QCryptographicHash::Sha256)};
    out.pin.identity=replay.identity;
    if (request.run==QLatin1String("preview")) {
        const bool history=race->previewingHistory();
        const auto inputs=history ? tab->controller()->selectedInputsText() : request.tas->baseScript();
        const auto serial=race->localSettledInputPreviewSerial(inputs,history);
        if (!serial) return out;
        out.pin.role=LocalPlanReplayRole::SettledInputPreview;
        out.pin.previewSerial=*serial;
        out.pin.inputToken=ScriptToken(inputs);
    }
    out.playing=race->playing();
    out.allowed=true;
    return out;
}

bool LocalControl::seekReplaySequence(Request &request) {
    if (!request.replaySequence) return false;
    auto &ledger=*request.replaySequence;
    const auto before=observeReplaySequence(request);
    const auto target=ledger.admitSeek(before);
    if (!target) return false;
    QPointer<viewer::RaceViewerController> race=request.tab->viewer();
    const auto owner=replayOwnership_;
    race->pause();
    if (!race || owner!=replayOwnership_ || !scopedView(request))
        return ledger.recordSeek({},LocalPlanNativeAck::Uncertain);
    race->setCurrentTick(*target / before.replay.tickMs);
    if (!race || owner!=replayOwnership_)
        return ledger.recordSeek({},LocalPlanNativeAck::Uncertain);
    return ledger.recordSeek(observeReplaySequence(request),LocalPlanNativeAck::Applied);
}

QVariantMap LocalControl::playReplaySequence(Request &request) {
    auto &ledger=*request.replaySequence;
    const auto before=observeReplaySequence(request);
    auto absent=[&](bool uncertain) {
        auto result=Result("changed",uncertain
            ? QStringLiteral("Playback could not be verified on the original run.")
            : QStringLiteral("Playback did not start from the requested point."));
        result.insert(QStringLiteral("brief"),uncertain ? QStringLiteral("Check playback") : QStringLiteral("Playback not started"));
        return result;
    };
    if (!ledger.admitPlay(before)) {
        cancelReplaySequence(request);
        return absent(false);
    }
    QPointer<viewer::RaceViewerController> race=request.tab->viewer();
    const auto owner=replayOwnership_;
    race->play();
    const auto after=owner==replayOwnership_ && race ? observeReplaySequence(request) : LocalPlanObservation{};
    const bool knownNoStart=after.hasReplay() && !after.playing;
    if (!ledger.recordPlay(after,knownNoStart ? LocalPlanNativeAck::None : LocalPlanNativeAck::Applied)) {
        if (knownNoStart) cancelReplaySequence(request);
        return absent(!knownNoStart);
    }
    auto answer=Answer(QStringLiteral("Playback started from %1 s on the selected run.")
                       .arg(static_cast<double>(before.replay.currentMs)/1000.0,0,'f',3),
                       {{QStringLiteral("seek_ms"),before.replay.currentMs},
                        {QStringLiteral("playback_started"),true}});
    answer.insert(QStringLiteral("brief"),QStringLiteral("Playing from %1 s")
                  .arg(static_cast<double>(before.replay.currentMs)/1000.0,0,'f',3));
    return answer;
}

void LocalControl::cancelReplaySequence(Request &request) {
    if (!request.replaySequence) return;
    auto &ledger=*request.replaySequence;
    ledger.cancel();
    const auto before=observeReplaySequence(request);
    const auto previous=ledger.admitSeekRestore(before);
    if (!previous) return; // target replaced or the human already took over
    QScopedValueRollback<bool> guard(dispatching_,true);
    QPointer<viewer::RaceViewerController> race=request.tab->viewer();
    const auto owner=replayOwnership_;
    race->setCurrentTick(previous->timeMs / before.replay.tickMs);
    if (race && owner==replayOwnership_ && scopedView(request) && previous->playing)
        race->play();
    const auto after=owner==replayOwnership_ && race ? observeReplaySequence(request) : LocalPlanObservation{};
    ledger.recordSeekRestore(after,LocalPlanNativeAck::Applied);
}

void LocalControl::restorePreview(const Request &request) {
    if (!request.preview || !request.preview->moved || !scopedView(request)) return;
    auto &race = *request.tab->viewer();
    const auto &view = *request.preview;
    // Do not roll back a change made by the human, a changed run or a new job.
    if (race.playing() || race.currentTick() != view.ownedTick) return;
    race.setCurrentTick(view.priorTick);
    if (view.priorPlaying) race.play();
}

bool LocalControl::movePreview(Request &request) {
    if (!scopedView(request) || !request.preview) return false;
    auto &race = *request.tab->viewer();
    auto &view = *request.preview;
    if (view.moved) return !race.playing() && race.currentTick() == view.ownedTick;
    view.priorTick = race.currentTick();
    view.priorPlaying = race.playing();
    race.pause();
    race.setTimeMs(view.timeMs);
    const QString error = race.timeMs()==view.timeMs ? QString{} : QStringLiteral("Position changed");
    view.ownedTick = race.currentTick();
    view.moved = error.isEmpty() && view.ownedTick == view.timeMs / 10;
    if (!view.moved) {
        race.setCurrentTick(view.priorTick);
        if (view.priorPlaying) race.play();
    }
    return view.moved;
}

void LocalControl::forgetPrefix(Request &request) {
    restorePreview(request);
    request.preview.reset();
    request.prefix.reset();
    request.previewWindowsOk = false;
    request.guidedRows.clear();
    request.visitedRows = 0;
}

QVariantMap LocalControl::previewSpeechPrefix(const QString &ticket, const QString &stable) {
    if (QThread::currentThread() != thread() || dispatching_ || !active_ || active_->ticket != ticket ||
        active_->review || active_->guided || active_->composed || !scopedView(*active_)) return {};
    QScopedValueRollback<bool> guard(dispatching_, true);
    auto &request = *active_;
    const auto next = UnderstandVoicePrefix(stable);
    if (!next) {
        if (!request.prefix) return {};
        forgetPrefix(request);
        return Result("preview-reset", QStringLiteral("Provisional plan withdrawn."));
    }
    const auto old = request.prefix;
    if (old == next) return {};
    const bool reset = old && (old->checkpoint != next->checkpoint ||
        (old->modificationStartMs && old->modificationStartMs != next->modificationStartMs) ||
        (old->maximumSpeed && !next->maximumSpeed) ||
        (old->minimumWorldY && old->minimumWorldY != next->minimumWorldY) ||
        (old->optimizedCpu && !next->optimizedCpu));
    if (reset) forgetPrefix(request);
    const auto &race = *request.tab->viewer();
    auto &search = *request.tab->controller();
    if (!request.preview) {
        const auto time = ResolveLocalPlanCheckpoint(next->checkpoint,race.localReplayEventSnapshot());
        if (!time || *time % 10 || *time < 0)
            return reset ? Result("preview-reset", QStringLiteral("Provisional plan withdrawn.")) : QVariantMap{};
        request.preview = ViewPreview{next->checkpoint, *time};
    }
    const auto &view = *request.preview;
    request.prefix = *next;
    if (next->modificationStartMs && (reset || !old || !old->modificationStartMs)) {
        QString problem;
        // An unsupported/linked pass is left untouched. Full validation
        // after release reports it rather than previewing a subset.
        const auto rows = search.previewLocalPassWindows(*next->modificationStartMs, view.timeMs, problem);
        request.previewWindowsOk = rows.has_value();
        request.guidedRows = rows.value_or(QVariantList{});
    }
    const bool stage = request.previewWindowsOk;
    auto result = Result("preview", QStringLiteral("Provisional plan; nothing saved."),
         {{QStringLiteral("checkpoint_ms"), view.timeMs},
          {QStringLiteral("seek_needed"), !view.moved},
          {QStringLiteral("passes"), request.guidedRows},
          {QStringLiteral("min_ms"), next->modificationStartMs.value_or(0)},
          {QStringLiteral("stage_target"), stage && next->maximumSpeed},
          {QStringLiteral("choose_algorithm"), stage && next->maximumSpeed &&
             search.searchAlgorithmId() != QString::fromLatin1(kBasicBruteForceSearchId)},
          {QStringLiteral("choose_cpu"), stage && next->optimizedCpu && (search.cpuReference() ||
             search.searchDeviceIds() != QStringLiteral("cpu"))},
          {QStringLiteral("condition"), stage && next->minimumWorldY
            ? QStringLiteral("car.position.y >= %1").arg(*next->minimumWorldY) : QString()},
          {QStringLiteral("reset_preview"), reset}});
    result.insert(QStringLiteral("ticket"), ticket);
    result.insert(QStringLiteral("command"), QStringLiteral("search.checkpoint-preview"));
    return result;
}

bool LocalControl::previewCurrent(const QString &ticket) const {
    return QThread::currentThread() == thread() && !dispatching_ && active_ &&
           active_->ticket == ticket && active_->preview && scopedView(*active_);
}

bool LocalControl::visitCheckpoint(const QString &ticket) {
    if (!previewCurrent(ticket)) return false;
    QScopedValueRollback<bool> guard(dispatching_, true);
    return movePreview(*active_);
}

QVariantMap LocalControl::prepareComposed(Request request, const LocalSearchPlan &plan, bool guided) {
    if (!scopedView(request)) return Stale();
    auto &search = *request.tab->controller();
    auto &race = *request.tab->viewer();
    if (request.preview && request.preview->checkpoint != plan.checkpoint) {
        restorePreview(request);
        return Blocked(QStringLiteral("The checkpoint reference changed. Say the final plan again."));
    }
    if (!request.preview) {
        const auto time = ResolveLocalPlanCheckpoint(plan.checkpoint,race.localReplayEventSnapshot());
        if (!time || *time % 10 || *time < 0) {
            if (plan.keepBasicStrategy)
                return Result("clarify", tr("Which checkpoint? Give its number, or say next checkpoint in the full plan."));
            return Blocked(QStringLiteral("No single checkpoint pickup was resolved. Name its number or say next checkpoint."));
        }
        request.preview = ViewPreview{plan.checkpoint, *time};
    }
    if (plan.keepBasicStrategy && search.searchAlgorithmId()!=QLatin1String(kBasicBruteForceSearchId)) {
        restorePreview(request);
        return Result("clarify", tr("This checkpoint plan uses Basic brute force. Use Basic, or keep your current setup? "
                                    "To run it, say the full plan with Basic brute force."));
    }
    QString problem;
    auto prepared = search.prepareLocalSpeedSearch(plan, request.preview->timeMs, problem);
    if (!prepared) {
        restorePreview(request);
        return Blocked(problem);
    }
    request.composed = std::make_shared<LocalSpeedSearchSetup>(std::move(*prepared));
    if (!guided) return planConsentOrCommit(request);
    const auto ticket = request.ticket;
    const auto &setup = *request.composed;
    const auto &draft = request.prefix;
    const bool reuse = draft &&
        (!draft->modificationStartMs || (*draft->modificationStartMs == plan.modificationStartMs &&
                                        request.guidedRows == setup.passes)) &&
        (!draft->minimumWorldY || draft->minimumWorldY == plan.minimumWorldY);
    if (!reuse) request.visitedRows = 0;
    auto result = Result("prepared", QStringLiteral("Validated CPU plan, not yet applied."),
        {{QStringLiteral("checkpoint_ms"), setup.checkpointMs},
         {QStringLiteral("seek_needed"), !request.preview->moved},
         {QStringLiteral("stage_target"), true},
         {QStringLiteral("reset_preview"), !reuse},
         {QStringLiteral("min_ms"), setup.plan.modificationStartMs},
         {QStringLiteral("horizon_ms"), setup.horizonMs},
         {QStringLiteral("choose_algorithm"), search.searchAlgorithmId() != QString::fromLatin1(kBasicBruteForceSearchId)},
         {QStringLiteral("choose_cpu"), search.cpuReference() ||
                                        search.searchDeviceIds() != QStringLiteral("cpu")},
         {QStringLiteral("condition"), setup.plan.minimumWorldY
            ? QStringLiteral("car.position.y >= %1").arg(*setup.plan.minimumWorldY) : QString()},
         {QStringLiteral("passes"), setup.passes},
         {QStringLiteral("improvement_kph"), setup.plan.improvementKph},
         {QStringLiteral("attempts"), QString::number(static_cast<qulonglong>(setup.plan.attemptsLimit))}});
    result.insert(QStringLiteral("ticket"), ticket);
    result.insert(QStringLiteral("command"), QStringLiteral("search.compose"));
    request.guidedRows = setup.passes;
    request.guideAge.start();
    active_ = std::move(request);
    return result;
}

namespace {
// A change the edit history records: inside a program it belongs to the program's one step.
bool EditHistoryRecords(LocalAction action) {
    switch (action) {
    case A::PassDisable: case A::PassEnable: case A::PassWindow: case A::BuildOnBest:
    case A::Horizon: case A::AddInput:
    case A::RestartEvery: case A::RestartsOff: case A::RestartAfterAttempts: case A::RestartOnStall: case A::RestartGoal:
    case A::SetStrategy: case A::SetTarget: case A::UseCpu: case A::KeepBest: case A::UndoBase:
    case A::DeleteInputsAfter: case A::PassSetOne: case A::PassRemove: case A::PassMove: case A::PassAdd:
    case A::CpuWorkers: case A::DeleteInputsBetween: case A::SetOption: case A::SetupUse: case A::UseHistorySetup:
    case A::ShiftInputs: case A::ConditionClear: case A::RandomizeSeeds: case A::SetBackend: case A::HistoryKeep:
    case A::PassRange: case A::DeleteInputsAt: case A::ChangeInput: case A::PassDuplicate: case A::PassReset:
        return true;
    default:
        return false;  // searches, tabs, files, app preferences, undo itself
    }
}

// Views run after the change. One said before it that picks the tab, result or moment the change is about would
// come too late, and the change would act on the wrong one.
bool PicksWhatToChange(LocalAction view, LocalAction change) {
    switch (view) {
    case A::JumpTab: case A::NextTab: case A::PreviousTab: case A::TabByName: case A::TabNew: case A::TabDuplicate:
        return true;
    case A::HistorySelect:
        return change == A::HistoryKeep || change == A::UseHistorySetup || change == A::OpenHistoryCopy;
    case A::SelectRun: case A::Seek: case A::Step: case A::InputJump: case A::JumpBack: case A::Rewind:
        return change == A::PassWindow || change == A::TasBranchHere;
    default:
        return false;
    }
}
}  // namespace

// A spoken program: validate every step, then write the setup steps in one
// edit gesture (one Undo), then run the catalog commands it names.
QVariantMap LocalControl::programConsentOrRun(Request request,const LocalProgram &program) {
    for(const auto &step:program.steps)if(step.command && ClearCommandKeepsCard(step.command->action))
        return programCard(std::move(request),program,step.command->action);
    // "Review every transcript": a change waits for its card in a sequence too, once the sequence is known to be possible.
    return runProgram(std::move(request),program,AppPreferences::Instance().voiceRunClearCommands());
}
QVariantMap LocalControl::programCard(Request request,const LocalProgram &program,LocalAction action) {
    if(!scopedView(request))return Stale();
    auto response=Result("review",QStringLiteral("Apply this command sequence, including %1?")
                              .arg(QString::fromLatin1(LocalActionId(action))));
    response["ticket"]=request.ticket;response["command"]=QStringLiteral("voice.program");
    request.guidedProgram=std::make_shared<LocalProgram>(program);request.confirmProgram=true;
    active_=std::move(request);return response;
}
bool LocalControl::stageComparisonDraft(const QString &script, const QString &document) {
    auto *tab=tabs_.current();
    if (!tab || !tab->viewer() || !tab->controller() || script.isEmpty() || script.size()>262144 ||
        document.isEmpty() || document!=tab->viewer()->comparisonSourceContext() ||
        tab->viewer()->comparisonLoading() || !tab->controller()->localVoiceSearchSetupEditable()) return false;
    const auto parsed=ParseInputScript(script.toStdString());
    if (!parsed || parsed.commands.empty()) return false;
    comparisonDraft_=script; comparisonDraftDocument_=document; comparisonDraftTab_=tab;
    comparisonDraftNonce_=QUuid::createUuid().toString(QUuid::WithoutBraces);
    return true;
}

QList<LocalControl::ComparisonSource> LocalControl::comparisonSources(const QString &document, bool completing, const QString &wanted) const {
    QList<ComparisonSource> out;
    auto *tab=tabs_.current();
    if(!tab || !tab->tas() || !tab->viewer() || !tab->controller() || document.isEmpty()) return out;
    auto &view=*tab->viewer(); auto &search=*tab->controller(); auto &tas=*tab->tas();
    if((blocked_ && blocked_()) || !view.loaded() || view.loading() || view.manualDriving() || view.rewinding() ||
       view.comparisonLoading() || view.loadedMapKey()!=tas.mapKey() || !search.localVoiceSearchSetupEditable() ||
       (!completing && view.comparisonSourceContext()!=document)) return out;
    const auto append=[&](QString kind, QString label, QStringList identity, QString script, const Tas *saved=nullptr) {
        if ((!saved && script.isEmpty()) || script.size()>262144) return;
        // A digest is an opaque reference, not authority. Rebuild the eligible
        // list and compare actual native source bytes before and after the worker.
        QJsonArray fields=QJsonArray::fromStringList({tab->id(),tas.id(),tas.mapKey(),document,
                        QString::number(view.comparisonOffsetMs()),kind,label});
        for (const auto &part:identity) fields.append(part);
        const auto id=QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(fields).toJson(QJsonDocument::Compact),
                                        QCryptographicHash::Sha256).toHex());
        if (saved && id==wanted) {
            script=saved->boundedComparisonBase(identity.back());
            if(script.isEmpty()) return;
        }
        out.append({id,std::move(kind),label.simplified().left(120),std::move(script)});
    };
    const auto &base=search.baseInputScript();
    if (!base.isEmpty() && base.size()<=262144 && search.baseInputScriptError().isEmpty())
        append("base",tr("Current Base"),{QString::number(tas.baseRevision()),QString::fromLatin1(ScriptToken(base).toHex())},base);
    if(auto pin=SelectedHistoryCopy(tabs_,historyPanel_))
        append("history",tr("Selected History result"),{pin->key,QString::number(pin->restart),
               QString::number(pin->selectionVersion),QString::fromLatin1(pin->scriptHash.toHex())},search.selectedInputsText());
    for(const auto *known:tabs_.library().knownTasesForComparison(tas.mapKey())) {
        const auto stamp=known->comparisonBaseStamp();
        if(!stamp.isEmpty()) append("tas",known->name(),{known->id(),stamp},{},known);
    }
    if(comparisonDraftTab_==tab && comparisonDraftDocument_==document)
        append("pasted",tr("Staged pasted inputs"),{comparisonDraftNonce_},comparisonDraft_);
    return out;
}

std::optional<LocalControl::ComparisonSource> LocalControl::resolveComparisonSource(
        const Request &request, const QJsonObject &args, bool completing) const {
    if(args.size()!=1 || !args.value("source_id").isString() || !scopedView(request)) return {};
    const auto id=args.value("source_id").toString();
    if(id.size()!=64 || request.comparisonDocument.isEmpty()) return {};
    for(const auto &row:comparisonSources(request.comparisonDocument,completing,id))
        if(id==row.id) return row;
    return {};
}

QVariantMap LocalControl::runComparisonSource(Request request, const QJsonObject &args) {
    restorePreview(request);
    const auto opt=resolveComparisonSource(request,args);
    const QPointer<EditHistory> history=history_;
    const QPointer<LocalControl> self=this;
    if(!opt || !history || !scopedView(request) || history->controller()!=request.tab->controller() ||
       history->viewer()!=request.tab->viewer() || history->gestureDepth()!=0)
        return Blocked(tr("That comparison source is no longer available. Nothing changed."));
    const auto eligible=[self,history,request,args,source=*opt]() {
        if(!self || !history || history!=self->history_ || !request.tab ||
           history->controller()!=request.tab->controller() || history->viewer()!=request.tab->viewer()) return false;
        const auto now=self->resolveComparisonSource(request,args,true);
        return now && now->id==source.id && now->kind==source.kind && now->name==source.name && now->script==source.script;
    };
    auto &view=*request.tab->viewer();
    const auto ready=[self,history,request,eligible,label=opt->name](const std::shared_ptr<viewer::LocalComparisonHistoryEdge> &edge) {
        if(!eligible() || history->gestureDepth()!=0) return false;
        history->flush();
        if(!eligible() || history->gestureDepth()!=0) return false;
        const auto count=history->recordedSteps();
        history->beginGesture();
        LocalFeatureEdit edit{}; edit.scope=LocalFeatureEdit::Scope::ComparisonInputs;
        edit.speech=tr("Comparison car: %1.").arg(label); edit.comparisonEdge=edge;
        const bool ok=eligible() && history->gestureDepth()==1 && request.tab->viewer()->applyLocalComparisonEdge(edge,false);
        if(history) history->endLocalFeatureGesture(ok?std::optional<LocalFeatureEdit>(edit):std::nullopt);
        if(ok && self && history) self->recordVoiceEdit(request.tab,count,edit.speech);
        return ok;
    };
    if(!view.stageLocalComparisonInputs(opt->script,opt->name,request.comparisonDocument,view.loadedMapKey(),ready)) return Stale();
    // Accepted for simulation, not "applied": a failed candidate never changes the
    // old comparison, inputs, selected replay, or the user's undo stack.
    auto result=Result("accepted",tr("Preparing comparison from %1.").arg(opt->name));
    result["command"]="voice.program"; return result;
}

std::optional<LocalFeatureEdit> LocalControl::stageFeatureSetup(
        const Request &request, LocalFeatureSetup kind, const QJsonObject &args, QString &problem) const {
    problem.clear();
    if (!scopedView(request)) return {};
    auto &search = *request.tab->controller();
    auto &race = *request.tab->viewer();
    const auto fail = [&](QString why) -> std::optional<LocalFeatureEdit> { problem = std::move(why); return {}; };
    using F = LocalFeatureSetup;
    using S = LocalFeatureEdit::Scope;
    // This existing View operation has no dependency on the search job.
    const bool graphics = kind == F::InGameWireframe || kind == F::SimplifiedRealCar;
    if (!graphics && kind != F::SearchControlsPanel && !search.localVoiceSearchSetupEditable())
        return fail(tr("Finish the current operation first."));
    if (graphics) {
        const auto enabled = args.value(QStringLiteral("enabled"));
        if (args.size() != 1 || !enabled.isBool()) return fail(tr("Say whether to turn that setting on or off."));
        const bool wireframe = kind == F::InGameWireframe;
        const auto option = wireframe ? GraphicsViewOption::InGameWireframe : GraphicsViewOption::SimplifiedRealCar;
        if (graphicsView_->revision != request.graphicsViewRevision ||
            race.localScenarioLoadSerial() != request.graphicsScenario) return {};
        if (!race.loaded() || !graphicsView_->ready(option))
            return fail(wireframe ? tr("Rendered wireframe is unavailable in this In-game view.")
                                  : tr("The real car model is unavailable in this Simplified view."));
        const auto expected = request.graphicsPreferences[static_cast<size_t>(option)];
        if (AppPreferences::Instance().graphicsViewPreference(option).revision != expected.revision) return {};
        const bool on = enabled.toBool();
        LocalFeatureEdit edit{S::GraphicsView, {}, {}, {},
            wireframe ? (on ? tr("In-game wireframe overlay on.") : tr("In-game wireframe overlay off."))
                      : (on ? tr("Real car model on in Simplified.") : tr("Real car model off in Simplified.")),
            expected.enabled, on, {}, request.graphicsScenario};
        edit.graphicsView = std::make_shared<LocalFeatureGraphicsEdit>(LocalFeatureGraphicsEdit{
            graphicsView_, option, expected.externalRevision});
        return edit;
    }
    if (kind == F::TrajectoryTail) {
        const auto n = LocalFeatureInteger(args.value(QStringLiteral("tail_ms")), 0, AppPreferences::kMaxTrajectoryTailMs);
        if (args.size() != 1 || !n) return fail(tr("Choose a trail from 0 to 120 seconds."));
        if (AppPreferences::Instance().trajectoryTailMs() != request.trajectoryTail) return {};
        return LocalFeatureEdit{S::TrajectoryTail, {}, {}, {},
            *n ? tr("Trajectory trail: %1 s.").arg(*n / 1000., 0, 'g', 6) : tr("Showing the full trajectory."),
            request.trajectoryTail, *n, {}};
    }
    if (kind == F::ComparisonInputs) {
        const auto opt = resolveComparisonSource(request,args);
        if (!opt) return fail(tr("That comparison source is no longer available."));
        LocalFeatureEdit edit{}; edit.scope = S::ComparisonInputs;
        edit.speech = tr("Use %1 as the comparison car.").arg(opt->name);
        return edit;
    }
    if (kind == F::ComparisonOffset || kind == F::ComparisonShift) {
        if (!request.settledComparison) return fail(tr("Add a comparison replay first."));
        if (race.localSettledComparisonSerial() != request.settledComparison ||
            race.comparisonOffsetMs() != request.comparisonOffset) return {};
        const auto limit = static_cast<int>(race.comparisonOffsetLimitMs());
        const bool relative = kind == F::ComparisonShift;
        const auto n = LocalFeatureInteger(args.value(relative ? QStringLiteral("delta_ms") :
                                                                 QStringLiteral("offset_ms")), -limit, limit);
        if (args.size() != 1 || !n) return fail(tr("Use a signed offset within the comparison's range."));
        // The signed shift is relative to the replay and offset captured when
        // this request began, not whatever replay/offset happens to be live.
        const auto next = relative ? request.comparisonOffset + *n : *n;
        if (next < -limit || next > limit)
            return fail(tr("That shift would put the offset outside the comparison's range."));
        return LocalFeatureEdit{S::ComparisonOffset, {}, {}, {},
            tr("Comparison offset: %1 s.").arg(next / 1000., 0, 'g', 6),
            request.comparisonOffset, next, request.settledComparison};
    }
    if (kind == F::SearchControlsPanel) {
        const auto op = args.value(QStringLiteral("operation")).toString();
        if (args.size() != 1 || (op != u"show" && op != u"hide"))
            return fail(tr("Say whether to show or hide Search controls."));
        if (!request.voiceDockReady || !voiceDockReady_ || !request.voiceDock || request.voiceDock != voiceDock_)
            return fail(tr("Search controls cannot be changed in the current layout."));
        if (request.voiceDockRevision != voiceDock_->revision()) return {};
        const auto wanted = voiceDock_->stageVoiceSearchControls(op == u"show");
        if (!wanted) return fail(tr("Search controls cannot be changed in the current layout."));
        LocalFeatureEdit edit{S::SearchControlsPanel, {}, {}, {},
              op == u"show" ? tr("Showing Search controls.") : tr("Hiding Search controls."), 0, 0, {}};
        edit.panel = std::make_shared<LocalFeaturePanelEdit>(LocalFeaturePanelEdit{voiceDock_, voiceDock_->state(), *wanted});
        return edit;
    }
    if (kind == F::CheckpointCollisionDistance) {
        const auto cp = args.contains(QStringLiteral("checkpoint"))
                ? LocalFeatureInteger(args.value(QStringLiteral("checkpoint")), 0, 1023)
                : std::optional<qint64>{CarTriggerDistances::kAnyCheckpoint};
        if (!cp || !race.localHasCheckpointCollisionDistance(static_cast<int>(*cp)))
            return fail(tr("That checkpoint collision geometry is unavailable on this map."));
        auto edit = search.stageLocalFeatureEdit(kind, args, problem);
        if (edit) edit->scenarioLoadSerial = race.localScenarioLoadSerial();
        return edit;
    }
    return search.stageLocalFeatureEdit(kind, args, problem);
}

QVariantMap LocalControl::runFeatureSetup(Request request, LocalFeatureSetup kind, const QJsonObject &args) {
    if (kind == LocalFeatureSetup::ComparisonInputs) return runComparisonSource(std::move(request),args);
    restorePreview(request); // an unrelated staged seek is not part of this edit
    const auto history = history_;
    if (!scopedView(request) || !history || history->controller() != request.tab->controller() ||
        history->viewer() != request.tab->viewer()) return Stale();
    QString problem;
    const auto edit = stageFeatureSetup(request, kind, args, problem);
    if (!edit) return problem.isEmpty() ? Stale() : Blocked(problem + tr(" Nothing changed."));
    history->flush();
    if (!history || !scopedView(request) || history->controller() != request.tab->controller() ||
        history->viewer() != request.tab->viewer()) return Stale();
    const auto before = history->recordedSteps();
    history->beginGesture();
    auto applied = false;
    if (history && history == history_ && history->gestureDepth() == 1 && scopedView(request) &&
        history->controller() == request.tab->controller() && history->viewer() == request.tab->viewer() &&
        (edit->searchIndependent() || request.tab->controller()->localVoiceSearchSetupEditable())) {
        auto &view = *request.tab->viewer();
        if ((!edit->scenarioLoadSerial || view.localScenarioLoadSerial() == *edit->scenarioLoadSerial) &&
            (!edit->comparisonSerial || view.localSettledComparisonSerial() == edit->comparisonSerial) &&
            (!edit->panel || (voiceDockReady_ && voiceDock_ == request.voiceDock && voiceDock_ &&
                              voiceDock_->revision() == request.voiceDockRevision)) &&
            (!edit->graphicsView || (graphicsView_->revision == request.graphicsViewRevision &&
              AppPreferences::Instance().graphicsViewPreference(edit->graphicsView->option).revision ==
                  request.graphicsPreferences[static_cast<size_t>(edit->graphicsView->option)].revision)))
            applied = edit->isView() ? ApplyLocalFeatureViewEdit(view, *edit, false)
                                     : request.tab->controller()->applyLocalFeatureEdit(*edit, false);
    }
    if (history) history->endLocalFeatureGesture(applied ? edit : std::nullopt);
    if (!applied) return Stale();
    recordVoiceEdit(request.tab, before, edit->speech);
    auto result = Result("ok", edit->speech);
    result[QStringLiteral("command")] = QStringLiteral("voice.program");
    result[QStringLiteral("brief")] = edit->speech;
    return result;
}

QVariantMap LocalControl::runProgramCommand(const Request &spoken, const LocalIntent &command, bool apply) {
    auto *const tab = tabs_.current();
    if (!tab || !tab->tas()) return Stale();
    Request request = requestFor(*tab);
    if (spoken.tab == tab) request.setup = spoken.setup;  // the run, moment and rows meant when it was said
    if (const auto option = tab->controller()->localBasicBuildOnBest())
        request.setup.insert(kBuildOnBestBefore, RememberBuildOnBest(*option));
    // Prepared and applied like one command with its card: what is applied is exactly what was prepared.
    auto result = dispatch(std::move(request), command, false);
    if (result.value(QStringLiteral("status")).toString() != QLatin1String("review")) return result;
    if (!active_ || !active_->review) return Stale();
    Request prepared = std::move(*active_);
    active_.reset();
    if (!apply) return result;
    if (!valid(prepared) || prepared.setupRevision != prepared.tab->setup()->revision()) return Stale();
    return dispatch(std::move(prepared), command, true);
}

QVariantMap LocalControl::runProgram(Request request, const LocalProgram &program, bool approved) {
    if (!valid(request) || !request.tab) return Stale();
    auto &search = *request.tab->controller();
    auto &race = *request.tab->viewer();
    if (blocked_ && blocked_()) return Blocked(QStringLiteral("This tab is read-only now."));
    const QPointer<EditHistory> history = history_;
    if (!history || history->controller() != &search || history->gestureDepth() || history->restoring())
        return Blocked(QStringLiteral("Finish editing first, then say it again."));
    // Setup steps, then the changing command, then the views: a program whose own order means something else
    // ("go to the next tab, start the search") is refused, whichever module version sent it.
    if (const QString order = LocalProgramOrderProblem(program.steps); !order.isEmpty()) {
        restorePreview(request);
        return Blocked(order);
    }
    for (const auto &step : program.steps) {
        if (const auto feature = LocalFeatureSetupKind(step.kind, step.fields)) {
            if (program.steps.size() != 1) {
                restorePreview(request);
                return Blocked(tr("Give that setting on its own. Nothing changed."));
            }
            return runFeatureSetup(std::move(request), *feature, step.fields);
        }
    }
    using Kind = LocalVoiceSearchSetup::Kind;
    const auto newSetup = [](const QString &kind) -> std::optional<Kind> {
        if (kind == QLatin1String("gpu_basic_v1")) return Kind::GpuWithBasic;
        if (kind == QLatin1String("basic_start_v1")) return Kind::BasicStart;
        if (kind == QLatin1String("distance_to_finish_configure_v1")) return Kind::ConfigureFinishDistance;
        return std::nullopt;
    };
    const auto paired = std::find_if(program.steps.cbegin(), program.steps.cend(),
                                     [&](const auto &step) { return newSetup(step.kind).has_value(); });
    if (paired != program.steps.cend()) {
        // None of these capabilities can be smuggled into another command.
        // Keep setup-only and launch shapes disjoint, even through a bad module reply.
        const auto kind = *newSetup(paired->kind);
        if (paired != program.steps.cbegin() ||
            (kind == Kind::BasicStart
             ? (program.steps.size() != 2 || !program.steps.at(1).command ||
                program.steps.at(1).command->action != A::Start ||
                EncodeLocalIntent(*program.steps.at(1).command) != EncodeLocalIntent(LocalIntent{A::Start,{}}))
             : program.steps.size() != 1))
            return Blocked(tr("That search setup needs its own request. Nothing changed."));
        if (!scopedView(request)) return Stale();
        LocalVoiceSearchSetup edit{kind, {}};
        QString summary;
        const auto &args = paired->fields;
        switch (kind) {
        case Kind::GpuWithBasic:
            edit.gpu = args.value(QStringLiteral("backend")).toString();
            if (args.size() != 1 || !search.localVoiceGpuBackends().contains(edit.gpu))
                return Blocked(tr("That GPU isn't available for search. Nothing changed."));
            summary = tr("Basic bruteforce on %1").arg(DeviceWords(edit.gpu));
            break;
        case Kind::BasicStart:
            if (!args.isEmpty() || !race.loaded())
                return Blocked(tr("Open a run before starting a search. Nothing changed."));
            summary = tr("Basic bruteforce search started.");
            break;
        case Kind::ConfigureFinishDistance: {
            const auto time = args.value(QStringLiteral("at_ms"));
            const auto basic = args.value(QStringLiteral("basic"));
            const double n = time.toDouble(-1);
            if (args.size() != 2 || !time.isDouble() || !basic.isBool() || !race.loaded() ||
                !std::isfinite(n) || n < 10 || n > 36000000 || race.tickDurationMs() <= 0 ||
                std::fmod(n, double(race.tickDurationMs())) != 0)
                return Blocked(tr("Open a run and choose an exact 10 ms race time. Nothing changed."));
            edit.atMs = qint64(n);
            edit.useBasic = basic.toBool();
            for (const auto &item : race.checkpointChoices()) {
                const auto row = item.toMap();
                if (row.value(QStringLiteral("finish")).toBool()) {
                    edit.lap = row.value(QStringLiteral("lap")).toInt();
                    break;
                }
            }
            if (edit.lap < 1) return Blocked(tr("I couldn't identify this map's finish. Nothing changed."));
            summary = tr("Distance to the finish at %1 s. Search not started.").arg(n / 1000., 0, 'f', 2);
            break;
        }
        }
        history->flush();
        const auto before = history->recordedSteps();
        history->beginGesture();
        QString problem;
        const bool ok = scopedView(request) && search.applyLocalVoiceSearchSetup(edit, problem);
        if (history) history->endGesture();
        if (!ok) return problem.isEmpty() ? Stale() : Blocked(problem + tr(" Nothing changed."));
        recordVoiceEdit(request.tab, before, summary);
        auto result = Result(kind == Kind::BasicStart ? "accepted" : "ok", summary);
        result[QStringLiteral("command")] = QStringLiteral("voice.program");
        result[QStringLiteral("brief")] = summary;
        return result;
    }
    LocalTargetGeometry geometry(search, race);
    std::optional<share::ShareSettings> distanceSetup;
    double distanceTimeMs=0;

    bool box = false, place = false, size = false, window = false;
    double ahead = 0, up = 0, length = 0, width = 0, fromMs = 0, toMs = 0;
    std::optional<double> height;
    QStringList conditions;
    QList<LocalIntent> commands;
    for (const auto &step : program.steps) {
        const auto &f = step.fields;
        if (LocalTargetGeometry::supports(step.kind)) {
            if (search.running() || search.searchSerial() != request.searchSerial ||
                request.setupRevision != request.tab->setup()->revision()) return Stale();
            const QString error = geometry.stage(step);
            if (!error.isEmpty()) return Blocked(error + QStringLiteral(" Nothing changed."));
        } else if (step.kind == QLatin1String("distance_to_finish_v1")) {
            if (distanceSetup || search.running() || !race.loaded() || race.loading() ||
                search.searchSerial()!=request.searchSerial || request.setupRevision!=request.tab->setup()->revision())
                return Blocked(QStringLiteral("Open a run and stop searching before changing the target. Nothing changed."));
            bool horizonOk=false;
            const auto horizon=search.simulationHorizonMs().toLongLong(&horizonOk);
            const auto t=f.value(QStringLiteral("at_ms"));
            const double n=t.toDouble(-1);
            if(f.size()!=1 || !t.isDouble() || !std::isfinite(n) || n<10.0 || n>36000000.0 ||
                !horizonOk || n>horizon || std::fmod(n,double(race.tickDurationMs()))!=0)
                return Blocked(QStringLiteral("Pick a 10 ms race time within the search horizon. Nothing changed."));
            int lap=0;
            for(const auto &item:race.checkpointChoices()) {
                const auto row=item.toMap();
                if(row.value(QStringLiteral("finish")).toBool()) {
                    lap=row.value(QStringLiteral("lap")).toInt();
                    break;
                }
            }
            if(lap<1)return Blocked(QStringLiteral("I couldn't identify this map's finish. Nothing changed."));
            const auto value=QString::number(qint64(n)).toStdString();
            share::ShareSettings settings;
            settings.search=OptionConfiguration{kBasicBruteForceSearchId,{}};
            settings.target=OptionConfiguration{kDistanceTargetEvaluationId,
                {{"eventType","finish"},{"minTimeMs",value},{"maxTimeMs",value},{"lap",std::to_string(lap)},{"eventIndex","0"},{"checkpointSlot","-1"}}};
            distanceSetup=std::move(settings);distanceTimeMs=n;
        } else if (step.kind == QLatin1String("target")) box = true;
        else if (step.kind == QLatin1String("box_place")) {
            if (f.value(QStringLiteral("left_m")).toDouble() != 0)
                return Blocked(QStringLiteral("Say where the box goes in front of, behind, above or below the car. Nothing changed."));
            place = true; ahead = f.value(QStringLiteral("ahead_m")).toDouble(); up = f.value(QStringLiteral("up_m")).toDouble();
        } else if (step.kind == QLatin1String("box_size")) {
            size = true; length = f.value(QStringLiteral("length_m")).toDouble(); width = f.value(QStringLiteral("width_m")).toDouble();
            if (f.value(QStringLiteral("height_m")).isDouble()) height = f.value(QStringLiteral("height_m")).toDouble();
            if (!(length > 0) || !(width > 0) || (height && !(*height > 0)) || length > 2000 || width > 2000 || (height && *height > 2000))
                return Blocked(QStringLiteral("A box size is from 0 to 2000 m. Nothing changed."));
        } else if (step.kind == QLatin1String("window")) {
            window = true;
            fromMs = std::round(f.value(QStringLiteral("from_s")).toDouble() * 1000);
            toMs = std::round(f.value(QStringLiteral("to_s")).toDouble() * 1000);
            if (fromMs < 0 || !(toMs > fromMs) || std::fmod(fromMs, 10) != 0 || std::fmod(toMs, 10) != 0)
                return Blocked(QStringLiteral("A time window is two 10 ms times, the first earlier. Nothing changed."));
        } else if (step.kind == QLatin1String("condition")) {
            const auto expr = f.value(QStringLiteral("expr")).toString();
            if (const auto *notice = release_search::HeldScriptFeature(expr.toStdString()))
                return Blocked(QString::fromLatin1(notice));
            if (!expr.startsWith(QLatin1String("inside("))) {
                const auto compiled = CompileConditionScript(expr.toStdString());
                if (compiled.error) return Blocked(QStringLiteral("I could not use the condition “%1”. Nothing changed.").arg(expr));
            }
            conditions << expr;
        } else if (step.kind == QLatin1String("command") && step.command) {
            commands << *step.command;
        } else {
            return Blocked(tr("This ForeverTAS doesn't support that setup step. Nothing changed."));
        }
    }
    const bool boxEdit = box || place || size;
    if(distanceSetup && (boxEdit || geometry.pending() || window || !conditions.isEmpty() ||
                         commands.size()!=1 || commands.front().action!=A::Start))
        return Blocked(QStringLiteral("Give the finish-distance search as one request. Nothing changed."));
    if (boxEdit && geometry.pending()) return Blocked(QStringLiteral("Finish creating the box before editing the selected target. Nothing changed."));
    const LocalIntent *change = nullptr;
    for (const auto &command : commands) {
        const auto effect = LocalActionEffect(command.action);
        if (effect == LocalEffect::Read || effect == LocalEffect::View) continue;
        if (change) return Blocked(QStringLiteral("Say those changes one at a time. Nothing changed."));
        change = &command;
    }
    if (change) {
        // As for the same command on its own: not on another setup or search than the one it was said about.
        if (request.setupRevision != request.tab->setup()->revision() || request.searchSerial != search.searchSerial())
            return Stale();
        for (const auto &command : commands) {
            if (&command == change) break;
            if (PicksWhatToChange(command.action, change->action))
                return Blocked(QStringLiteral("Say those one at a time. Nothing changed."));
        }
    }
    // Nothing of the setup is written while a search runs (as in the Search and Conditions panels).
    if ((boxEdit || !conditions.isEmpty()) && !search.localVoiceSearchSetupEditable())
        return Blocked(QStringLiteral("This tab is busy. Wait for its current task to finish. Nothing changed."));
    QVector3D center;
    QVector3D heading;
    bool byHeading = false;
    if (boxEdit) {
        if (!race.loaded() || race.loading()) return Blocked(QStringLiteral("Open a run first: the box is placed from the car. Nothing changed."));
        // In front of / behind the car = along its direction of travel (Mikael): the horizontal velocity; a nearly
        // stopped car (under 1 m/s) is placed along its heading instead, and the notice says so.
        heading = race.carVelocity(); heading.setY(0);
        if (heading.length() < 1.0f) {
            heading = race.carHeading(); heading.setY(0);
            byHeading = true;
        }
        if (heading.lengthSquared() < 1e-6f) return Blocked(QStringLiteral("The car has no direction here. Nothing changed."));
        heading.normalize();
        center = race.carPosition() + heading * float(ahead) + QVector3D(0, float(up), 0);
        if (!box && search.evaluationTargetId() != QLatin1String(kVolumeEntryEvaluationId))
            return Blocked(QStringLiteral("Say \"set a box target\" first. Nothing changed."));
    }
    if (window) {
        QString problem;
        if (!search.previewLocalPassWindows(int(fromMs), qint64(toMs), problem))
            return Blocked((problem.isEmpty() ? QStringLiteral("That input window is not possible.") : problem) +
                           QStringLiteral(" Nothing changed."));
    }
    QString failed;
    auto *boxes = search.cuboidTargets();
    if (boxEdit && (!boxes || boxes->count() >= boxes->maximumCount()))
        return Blocked(QStringLiteral("No room for another box. Nothing changed."));
    static const QStringList refused{QStringLiteral("blocked"), QStringLiteral("busy"), QStringLiteral("cancelled"),
        QStringLiteral("clarify"), QStringLiteral("invalid"), QStringLiteral("stale"), QStringLiteral("unrelated")};
    const bool setup = boxEdit || geometry.pending() || distanceSetup || window || !conditions.isEmpty();
    if (!approved && change && LocalActionEffect(change->action) == LocalEffect::Review) {
        if (!setup) {
            // On its own such a command says at once that it is not possible, instead of asking first.
            const auto possible = runProgramCommand(request, *change, false);
            if (refused.contains(possible.value(QStringLiteral("status")).toString())) return possible;
        }
        return programCard(std::move(request), program, change->action);
    }
    QStringList done;
    // Settle an earlier human edit before measuring the step this program owns.
    history->flush();
    const auto stepsBefore = history->recordedSteps();
    history->beginGesture();
    if (geometry.pending()) failed = geometry.apply(done);
    if(distanceSetup) {
        const auto id=QString::fromLatin1(kDistanceTargetEvaluationId);
        const auto expected=QString::number(qint64(distanceTimeMs));
        if(!search.applyShareSettings(*distanceSetup) ||
            search.searchAlgorithmId()!=QLatin1String(kBasicBruteForceSearchId) ||
            search.evaluationTargetId()!=id) {
            failed=QStringLiteral("I couldn't set up Basic bruteforce for distance to the finish.");
        } else {
            const auto values=search.evaluationTargetSettings();
            if(values.value(QStringLiteral("eventType")).toString()!=QLatin1String("finish") ||
               values.value(QStringLiteral("minTimeMs")).toString()!=expected ||
               values.value(QStringLiteral("maxTimeMs")).toString()!=expected)
                failed=QStringLiteral("The finish-distance window didn't accept that exact time.");
            else done<<QStringLiteral("distance to the finish at %1 s").arg(distanceTimeMs/1000.);
        }
    }

    if (box && search.evaluationTargetId() != QLatin1String(kVolumeEntryEvaluationId)) {
        search.setEvaluationTargetId(QString::fromLatin1(kVolumeEntryEvaluationId));
        if (search.evaluationTargetId() != QLatin1String(kVolumeEntryEvaluationId))
            failed = QStringLiteral("The box target could not be chosen.");
        else done << QStringLiteral("box target");
    }
    if (failed.isEmpty() && boxEdit) {
        const int index = boxes->addTarget(center.x(), center.y(), center.z());
        if (index < 0) {
            failed = QStringLiteral("The box could not be placed.");
        } else {
            if (size) {
                const bool alongX = std::abs(heading.x()) >= std::abs(heading.z());
                const auto resize = [&](const QString &axis, double metres) {
                    // (false also means "it already had that size": what the box says now decides)
                    boxes->setSizeComponent(index, axis, QString::number(metres));
                    const auto now = boxes->targets().value(index).toMap().value(QStringLiteral("size") + axis.toUpper());
                    if (!now.isValid() || std::abs(now.toDouble() - metres) > 1e-4 * std::max(1., metres))
                        failed = QStringLiteral("The box did not take that size.");
                };
                resize(alongX ? QStringLiteral("x") : QStringLiteral("z"), length);
                resize(alongX ? QStringLiteral("z") : QStringLiteral("x"), width);
                if (height) resize(QStringLiteral("y"), *height);
            }
            boxes->selectTarget(index);
            done << (place ? QStringLiteral("box %1 m %2 the car").arg(std::abs(ahead)).arg(ahead >= 0 ? QStringLiteral("in front of") : QStringLiteral("behind"))
                           : QStringLiteral("box at the car"));
            if (place && ahead != 0 && byHeading) done << QStringLiteral("the car is nearly stopped: placed along its heading");
        }
    }
    if (failed.isEmpty() && window) {
        // The timeframe is the input modification window (Mikael): every
        // enabled pass may change inputs from..to.
        QString problem;
        if (!search.applyLocalPassWindows(search.modifierPasses(), int(fromMs), qint64(toMs), problem))
            failed = problem.isEmpty() ? QStringLiteral("The pass windows could not be set.") : problem;
        else done << QStringLiteral("inputs change from %1 s to %2 s").arg(fromMs / 1000).arg(toMs / 1000);
    }
    if (failed.isEmpty() && !conditions.isEmpty()) {
        auto script = search.conditionScript().trimmed();
        for (const auto &c : conditions) script += (script.isEmpty() ? QString() : QStringLiteral("\n")) + c;
        search.setConditionScript(script);
        done << QStringLiteral("conditions: %1").arg(conditions.join(QStringLiteral("; ")));
    }
    // The one command that changes something (the parser allows at most one). An edit joins this undo step; what the
    // edit history does not record (a search, a tab, a file) runs once the step is complete. If it is refused, the
    // whole request is taken back.
    QVariantList results;
    const QPointer<TabSession> tab = request.tab;
    bool unverified = false;
    const auto runChange = [&] {
        if (!valid(request)) { failed = QStringLiteral("The tab changed."); return; }
        const auto r = runProgramCommand(request, *change);
        const auto status = r.value(QStringLiteral("status")).toString();
        unverified = status == QLatin1String("changed");  // it may have happened, but not as asked
        if (unverified || refused.contains(status)) {
            failed = r.value(QStringLiteral("message")).toString();
            failed.remove(QStringLiteral(" Nothing changed."));
            return;
        }
        results << r;
        done << StepWords(r);
    };
    // (alone, the change keeps its own step, with what that step remembers for its exact Undo)
    const bool joined = change && setup && EditHistoryRecords(change->action);
    if (failed.isEmpty() && joined) {
        const QScopedValueRollback<int> own(ownedGesture_, 1);
        runChange();
    }
    if (history) history->endGesture();
    const auto stepsAfter = history ? history->recordedSteps() : stepsBefore;
    if (failed.isEmpty() && change && !joined) {
        // Marked now: once a search runs or another tab is shown, this step can no longer be.
        if (stepsAfter != stepsBefore) recordVoiceEdit(tab, stepsBefore, done.join(QStringLiteral(" · ")));
        runChange();
    }
    if (!failed.isEmpty()) {
        // All or nothing: take back what this program wrote (only its own step).
        bool restored = stepsAfter == stepsBefore;
        if (!restored && history && tab && history->controller() == tab->controller()) {
            history->flush();
            restored = history->recordedSteps() == stepsAfter && history->undo();
        }
        if (restored && (joined || !unverified)) return Blocked(failed + QStringLiteral(" Nothing changed."));
        return Result("changed", failed);
    }
    // Each view acts on the tab shown when its turn comes: the change or an earlier view may have picked another one.
    for (const auto &command : commands) {
        if (&command == change) continue;
        if (!tabs_.current() || !tabs_.current()->tas()) break;
        results << runProgramCommand(request, command);
        done << StepWords(results.back().toMap());
    }
    done.removeAll(QString());
    auto result = Result("ok", done.join(QStringLiteral(" · ")), {{QStringLiteral("commands"), results}});
    result.insert(QStringLiteral("command"), QStringLiteral("voice.program"));
    result.insert(QStringLiteral("brief"), done.join(QStringLiteral(" · ")));
    // Typed and spoken commands share this exact transaction. A refused,
    // rolled-back, or read-only program must never claim a human Undo step.
    recordVoiceEdit(tab, stepsBefore, result.value(QStringLiteral("brief")).toString());
    return result;
}

QVariantMap LocalControl::planConsentOrCommit(Request &request){
    if(!AppPreferences::Instance().voiceConfirmConsequences())return commitComposed(request);
    if(!scopedView(request))return Stale();
    auto result=Result("review",QStringLiteral("Apply this setup and start the optimized CPU search?"));
    result["ticket"]=request.ticket; result["command"]=QStringLiteral("search.compose");
    request.confirmPlan=true;active_=std::move(request);return result;
}
QVariantMap LocalControl::commitComposed(Request &request) {
    if (!request.composed || !scopedView(request)) return Stale();
    auto &search = *request.tab->controller();
    auto &race = *request.tab->viewer();
    const QPointer<EditHistory> history = history_;
    if (!history || history->controller() != &search || history->viewer() != &race ||
        history->gestureDepth() || history->restoring()) {
        restorePreview(request);
        return Blocked(QStringLiteral("Finish editing before applying a composed search."));
    }
    if (!movePreview(request)) {
        restorePreview(request);
        return Stale();
    }
    history->beginGesture();
    QString problem;
    const bool started = history && history->controller() == &search && scopedView(request) &&
                         search.startLocalSpeedSearch(*request.composed, problem);
    if (history) history->endGesture();
    if (!started) {
        restorePreview(request);
        return problem.isEmpty() ? Stale() : Blocked(problem);
    }
    auto result = Result("accepted", QStringLiteral("Optimized CPU search requested. The search will measure the original base, then ping once."),
                         {{QStringLiteral("search_id"), QString::number(static_cast<qulonglong>(search.searchSerial()))}});
    result.insert(QStringLiteral("brief"), QStringLiteral("Starting optimized CPU"));
    result.insert(QStringLiteral("command"), QStringLiteral("search.compose"));
    return result;
}

bool LocalControl::markGuidedArrival(const QString &ticket,const QString &command,int paintedFrame) {
    if(!guidedCurrent(ticket) || paintedFrame<=0) return false;
    auto &r=*active_;
    if(!r.genericGuide && !r.guidedProgram)return true; // specialized routes have their own bound visits
    const QString key=r.guidedProgram?QStringLiteral("voice.program"):
        r.guided?QString::fromLatin1(LocalActionId(r.guided->action)):QStringLiteral("search.compose");
    if(key!=command)return false;
    r.paintedArrival=true;
    return true;
}
bool LocalControl::guidedCurrent(const QString &ticket) const {
    return QThread::currentThread() == thread() && !dispatching_ && active_ &&
           active_->ticket == ticket && validGuided(*active_);
}

void LocalControl::watchGuidedInput(QObject *window) {
    if (QThread::currentThread() != thread() || watchedWindow_ == window || !qobject_cast<QWindow *>(window)) return;
    if (watchedWindow_) watchedWindow_->removeEventFilter(this);
    watchedWindow_ = window;
    watchedWindow_->installEventFilter(this);
}

// A key held down goes on sending presses. They are no new action: the talk key is held for the whole utterance.
bool LocalControl::heldKeyRepeat(const QEvent *event) {
    const auto type = event->type();
    if (type != QEvent::KeyPress && type != QEvent::KeyRelease) return false;
    const auto *const key = static_cast<const QKeyEvent *>(event);
    if (type == QEvent::KeyRelease) {
        releasedKey_ = key->key();
        releasedScan_ = key->nativeScanCode();
        releasedStamp_ = key->timestamp();
        return false;
    }
    // Core X11 repeats arrive as a release and a press with one timestamp, not always marked as repeats
    // (RaceControls::eventFilter).
    return key->isAutoRepeat() || (key->key() == releasedKey_ && releasedScan_ && releasedStamp_ &&
                                   key->nativeScanCode() == releasedScan_ && key->timestamp() == releasedStamp_);
}

bool LocalControl::eventFilter(QObject *watched, QEvent *event) {
    if (watched != watchedWindow_) return QObject::eventFilter(watched,event);
    if (heldKeyRepeat(event) || dispatching_) return QObject::eventFilter(watched,event);
    const auto kind = event->type();
    if ((firstRunPending() || openedReplayLoading()) && (kind==QEvent::WindowDeactivate || kind==QEvent::Hide ||
        kind==QEvent::MouseButtonPress || kind==QEvent::TouchBegin || kind==QEvent::KeyPress)) {
        const bool escape=kind==QEvent::KeyPress && static_cast<QKeyEvent *>(event)->key()==Qt::Key_Escape;
        // The voice bar's ordinary Escape route reports cancellation. A
        // new human interaction still wins over an unfinished async open.
        if (!escape) cancel();
    }
    if (!active_ || (!active_->guided && !active_->preview && !active_->composed))
        return QObject::eventFilter(watched,event);
    // The cursor has finished when a review card is offered. Its request
    // may still carry the guided/composed context for confirm() to recheck,
    // but the input that presses Apply belongs to the review, not the
    // cursor-interruption path. The ordinary review shortcuts and native
    // confirmation/context checks still decide whether anything is applied.
    if (active_->review || active_->confirmProgram || active_->confirmPlan)
        return QObject::eventFilter(watched,event);
    if (kind == QEvent::KeyPress || kind == QEvent::MouseButtonPress || kind == QEvent::Wheel ||
        kind == QEvent::TouchBegin || kind == QEvent::WindowDeactivate || kind == QEvent::Hide) {
        const auto interrupted = active_->ticket;
        const bool escape = kind == QEvent::KeyPress && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape;
        if (escape || kind == QEvent::WindowDeactivate || kind == QEvent::Hide) cancel();
        else {
            if (active_->openedReplay) abandonOpenedReplay(active_->openedReplay->receipt);
            active_.reset();  // let the human's next action take over the view
        }
        emit guidedInterrupted(interrupted);
        return escape;
    }
    return QObject::eventFilter(watched, event);
}

QVariantMap LocalControl::prepare(Request request, const LocalIntent &intent, QVariantMap data, QVariantList rows) {
    if (rows.size() > 12)
        return Blocked(QStringLiteral("Use Still highlights or Cues off to apply more than twelve pass changes at once."));
    const auto ticket = request.ticket;
    request.guided = intent;
    request.guidedRows = std::move(rows);
    request.guideAge.start();
    active_ = std::move(request);
    auto result = Result("prepared", QStringLiteral("Prepared, not yet applied."), data);
    result.insert(QStringLiteral("ticket"), ticket);
    return result;
}

QVariantMap LocalControl::visitGuidedPass(const QString &ticket, int number, const QString &id) {
    const bool interim = active_ && active_->prefix && active_->previewWindowsOk &&
                         !active_->composed && !active_->guided && previewCurrent(ticket);
    if (!interim && !guidedCurrent(ticket)) return Stale();
    auto &request = *active_;
    if (request.visitedRows >= request.guidedRows.size()) return Stale();
    const auto row = request.guidedRows.at(request.visitedRows).toMap();
    if (row.value(QStringLiteral("number")).toInt() != number || row.value(QStringLiteral("id")).toString() != id)
        return Stale();
    ++request.visitedRows;
    return Result("staged", QStringLiteral("Pass change pending."), row);
}

bool LocalControl::visitGuidedWindowNavigation(const QString &ticket) {
    if (!guidedCurrent(ticket) || !active_->guided || !active_->guided->passWindow ||
        active_->guided->passWindow->navigation == LocalWindowNavigation::None ||
        active_->visitedRows != active_->guidedRows.size() || active_->setup.contains(kWindowNavigationSeen))
        return false;
    active_->setup.insert(kWindowNavigationSeen, true);
    return true;  // guides the real timeline only; the transaction has not written yet
}

bool LocalControl::visitGuidedReplaySequence(const QString &ticket, bool playControl) {
    if (!guidedCurrent(ticket) || !active_->replaySequence) return false;
    if (playControl) {
        if (active_->playControlReached || active_->replaySequence->outcome().stage!=LocalPlanStage::Play)
            return false;
        active_->playControlReached=true;
        return true;
    }
    if (active_->replaySequence->outcome().stage!=LocalPlanStage::Seek) return false;
    QScopedValueRollback<bool> guard(dispatching_,true);
    Request request=std::move(*active_);
    active_.reset();
    const auto owner=replayOwnership_;
    if (!seekReplaySequence(request) || owner!=replayOwnership_ || !validGuided(request)) {
        if (owner==replayOwnership_) cancelReplaySequence(request);
        return false;
    }
    active_=std::move(request);
    return true;
}

bool LocalControl::visitGuidedBuildOnBest(const QString &ticket, const QString &strategyId, bool before) {
    if (!guidedCurrent(ticket) || !active_->guided || active_->guided->action != A::BuildOnBest ||
        active_->setup.contains(kBuildOnBestVisited) || strategyId != QLatin1String(kBasicBruteForceSearchId))
        return false;
    const auto value = BoundBuildOnBest(active_->setup);
    const auto *const search = active_->tab->controller();
    if (!value || value->enabled != before || search->localBasicBuildOnBest() != value ||
        search->running() || search->stopping() || search->evaluatingBase() || search->extractingReplayInputs())
        return false;
    active_->setup.insert(kBuildOnBestVisited, true);
    return true; // visual arrival recorded; the native store is untouched
}

QVariantMap LocalControl::finishGuided(const QString &ticket) {
    const bool autoApply=active_ && active_->ticket==ticket && active_->runClearAfterGuide && active_->guided &&
                         !active_->guidedProgram && !active_->composed &&
                         !ClearCommandKeepsCard(active_->guided->action);
    auto result=finishGuidedChecked(ticket);
    if(autoApply && result.value("status").toString()=="review"){
        const auto key=result.value("command");result=confirm(result.value("ticket").toString());
        if(!key.toString().isEmpty()) result["command"]=key;
    }
    return result;
}
QVariantMap LocalControl::finishGuidedChecked(const QString &ticket) {
    if (QThread::currentThread() != thread() || dispatching_) return Busy();
    if (!active_ || active_->ticket != ticket || (!active_->guided && !active_->composed)) return Stale();
    QScopedValueRollback<bool> guard(dispatching_, true);
    Request request = std::move(*active_);
    active_.reset();
    const auto window = request.guided ? request.guided->passWindow : nullptr;
    if (request.replaySequence) {
        if (!validGuided(request) || !request.playControlReached) {
            cancelReplaySequence(request);
            return Stale();
        }
        auto result=playReplaySequence(request);
        result.insert(QStringLiteral("command"),QString::fromLatin1(LocalActionId(A::Seek)));
        result.insert(QStringLiteral("request"),ticket);
        return result;
    }
    if (!validGuided(request) || ((request.genericGuide || request.guidedProgram) && !request.paintedArrival) ||
        request.visitedRows != request.guidedRows.size() ||
        (request.guided && request.guided->action == A::BuildOnBest &&
         !request.setup.value(kBuildOnBestVisited).toBool()) ||
        (window && window->navigation != LocalWindowNavigation::None &&
         !request.setup.value(kWindowNavigationSeen).toBool())) {
        restorePreview(request);
        if (request.openedReplay)
            return CopyNotMoved(request.openedReplay->receipt,QStringLiteral("The result tab changed before the move."));
        return Stale();
    }
    if(request.guidedProgram){
        const auto program=request.guidedProgram;
        auto out=programConsentOrRun(std::move(request),*program);out["command"]=QStringLiteral("voice.program");return out;
    }
    if (request.composed && !request.openedReplay) return planConsentOrCommit(request);  // a search run, as when applied at once
    // A change applied after the guided visit is a voice edit like one applied at once or through its card:
    // plain "undo" takes it back.
    const LocalIntent intent = *request.guided;
    const QPointer<TabSession> tab = request.tab;
    const bool mayOwnStep = MayOwnVoiceStep(intent.action);
    if (mayOwnStep && history_ && tab && history_->controller() == tab->controller()) history_->flush();
    const auto steps = history_ ? history_->recordedSteps() : 0;
    const auto record = [&](const QVariantMap &result) {
        if (!mayOwnStep || result.value(QStringLiteral("status")).toString() != QLatin1String("ok")) return;
        QString caption = result.value(QStringLiteral("brief")).toString();
        if (caption.isEmpty()) caption = result.value(QStringLiteral("message")).toString().section(u'\n', 0, 0);
        recordVoiceEdit(tab, steps, caption.simplified().left(80));
    };
    if (request.openedReplay) {
        const auto reference=request.guided->replayEvent;
        const auto choice=request.replaySelection;
        if (!reference || !choice)
            return CopyNotMoved(request.openedReplay->receipt,QStringLiteral("No checkpoint was committed."));
        auto result = continueOpenedReplay(std::move(request),*reference,false,*choice);
        record(result);
        return result;
    }
    auto result = dispatch(std::move(request), intent, false);
    AddRegistryBrief(result, intent.action);
    record(result);
    result.insert(QStringLiteral("command"), QString::fromLatin1(LocalActionId(intent.action)));
    result.insert(QStringLiteral("request"), ticket);
    return result;
}

QVariantMap LocalControl::confirm(const QString &ticket) {
    if (QThread::currentThread() != thread() || dispatching_) return Busy();
    if(active_ && active_->ticket==ticket && active_->confirmProgram){
        QScopedValueRollback<bool> guard(dispatching_,true);
        Request r=std::move(*active_);active_.reset();
        const auto program=r.guidedProgram;
        if(!program || !scopedView(r))return Stale();
        auto value=runProgram(std::move(r),*program,true);value["command"]=QStringLiteral("voice.program");return value;
    }
    if(active_ && active_->ticket==ticket && active_->confirmPlan){
        QScopedValueRollback<bool> guard(dispatching_,true);
        Request r=std::move(*active_);active_.reset();
        return commitComposed(r);
    }
    if (!active_ || active_->ticket != ticket || !active_->review) return Stale();
    QScopedValueRollback<bool> guard(dispatching_, true);
    Request request = std::move(*active_);
    active_.reset();
    if (!valid(request) || request.setupRevision != request.tab->setup()->revision() ||
        request.setup != request.tab->setup()->values() ||
        request.devices != request.tab->controller()->searchDeviceIds()) return Stale();
    const LocalIntent intent = *request.review;
    // A change applied through its card is a voice edit like one applied at once: "undo" takes it back.
    const QPointer<TabSession> tab = request.tab;
    const bool mayOwnStep = MayOwnVoiceStep(intent.action);
    if (mayOwnStep && history_ && tab && history_->controller() == tab->controller()) history_->flush();
    const auto steps = history_ ? history_->recordedSteps() : 0;
    auto result = dispatch(std::move(request), intent, true);
    AddRegistryBrief(result, intent.action);
    if (mayOwnStep && result.value(QStringLiteral("status")).toString() == QLatin1String("ok")) {
        QString caption = result.value(QStringLiteral("brief")).toString();
        if (caption.isEmpty()) caption = result.value(QStringLiteral("message")).toString().section(u'\n', 0, 0);
        recordVoiceEdit(tab, steps, caption.simplified().left(80));
    }
    result.insert(QStringLiteral("command"), QString::fromLatin1(LocalActionId(intent.action)));
    result.insert(QStringLiteral("request"), ticket);
    return result;
}

bool LocalControl::openedReplayCurrent(const Request &request) const {
    if (!request.openedReplay || !scopedView(request) || request.tab->viewer()->playing() ||
        request.tab->controller()->running() || request.tab->controller()->stopping()) return false;
    const auto &pinned=*request.openedReplay;
    const auto *const view=request.tab->viewer();
    const auto &script=request.tas->baseScript();
    const auto serial=view->localSettledInputPreviewSerial(script);
    return request.tab->id()==pinned.receipt.value(QStringLiteral("tab_id")).toString() &&
           request.tas->id()==pinned.receipt.value(QStringLiteral("tas_id")).toString() &&
           serial && *serial==pinned.previewSerial && ScriptToken(script)==pinned.scriptHash &&
           view->localReplayEventSnapshot().identity==pinned.replay;
}

QVariantMap LocalControl::continueOpenedReplay(Request request,const ReplayEventReference &reference,bool guide,
                                              std::optional<ReplayEventResolution> chosen) {
    auto receipt=request.openedReplay->receipt;
    if (!openedReplayCurrent(request))
        return CopyNotMoved(receipt,QStringLiteral("The copied replay changed before the move."));
    auto &view=*request.tab->viewer();
    const auto snapshot=view.localReplayEventSnapshot();
    const auto resolved=chosen ? RevalidateReplayEvent(*chosen,snapshot) : ResolveReplayEvent(reference,snapshot);
    if (resolved.status==ReplayEventStatus::Ambiguous) {
        QVariantList choices;
        for (const auto &candidate:resolved.candidates)
            choices.append(QVariantMap{{QStringLiteral("checkpoint"),candidate.index},
                                       {QStringLiteral("pickup"),QString::number(candidate.ordinal)},
                                       {QStringLiteral("time_ms"),candidate.timeMs}});
        receipt.insert(QStringLiteral("choices"),choices);
        receipt.insert(QStringLiteral("matches"),QString::number(resolved.matchCount));
        request.replaySelection=resolved;
        request.age.restart();
        replayChoice_=std::move(request);
        return HistoryCopyReply("clarify",QStringLiteral("Copy opened · Which pickup?"),
            QStringLiteral("Which pickup in the new tab? Say ‘first one’ or another offered position."),receipt);
    }
    if (resolved.status!=ReplayEventStatus::Unique || !resolved.timeMs || resolved.tickMs<=0)
        return CopyNotMoved(receipt,resolved.status==ReplayEventStatus::Missing
            ? QStringLiteral("The copy is open, but this run has no matching checkpoint pickup.")
            : QStringLiteral("The copy is open, but its checkpoint could not be verified."));
    receipt.insert(QStringLiteral("time_ms"),*resolved.timeMs);
    if (guide) {
        LocalIntent seek{A::Seek,QStringLiteral("checkpoint")};
        seek.replayEvent=reference;
        request.replaySelection=resolved;
        auto outcome=prepare(std::move(request),seek,receipt);
        outcome.insert(QStringLiteral("command"),QStringLiteral("viewer.seek"));
        return outcome;
    }
    // Same native timeline setter as standalone contextual navigation,
    // with an additional opened-tab provenance guard and a readback.
    view.setCurrentTick(*resolved.timeMs/resolved.tickMs);
    if (view.timeMs()!=*resolved.timeMs || !openedReplayCurrent(request))
        return HistoryCopyReply("changed",QStringLiteral("Copy opened · Seek unverified"),
            QStringLiteral("The separate tab exists, but the final playhead position could not be verified."),receipt);
    receipt.insert(QStringLiteral("navigation_done"),true);
    return HistoryCopyReply("ok",QStringLiteral("Copy opened · Checkpoint"),
        QStringLiteral("The separate result tab is open at its checkpoint pickup."),receipt);
}

QVariantMap LocalControl::editBuildOnBest(Request request, const LocalIntent &intent, bool guide) {
    if (!scopedView(request) || (intent.integer != 0 && intent.integer != 1)) return Stale();
    const auto before = BoundBuildOnBest(request.setup);
    const auto option = ReadActiveLocalOptionSnapshot(tabs_);
    if (!before || !option)
        return Blocked(QStringLiteral("Select Basic bruteforce with a readable Build on best setting."));
    const auto strategy = QString::fromLatin1(kBasicBruteForceSearchId);
    LocalOptionQuery query;
    query.owner = LocalOptionOwner::Strategy;
    query.ownerIdOrLabel = strategy;
    query.field = LocalOptionField::Named;
    query.fieldName = QStringLiteral("autoPromoteBest");
    query.expected = LocalOptionScope{request.tab->id(), request.tas->id(), request.tas->mapKey(), request.run,
                                      request.setupRevision, request.revision};
    const auto found = DiscoverLocalOptions(*option, query);
    if (found.status != LocalOptionStatus::Ok || !found.owner || found.owner->id != strategy ||
        found.fields.size() != 1 || found.fields.front().kind != LocalOptionValueKind::Boolean ||
        found.fields.front().configuredBool != before->enabled)
        return Blocked(QStringLiteral("This active strategy does not have a supported Build on best setting."));

    const QPointer<SearchController> search = request.tab->controller();
    const QPointer<forevertas::viewer::RaceViewerController> view = request.tab->viewer();
    const QPointer<EditHistory> history = history_;
    const auto exact = [&] {
        return search && view && scopedView(request) && request.tab->controller() == search &&
               request.tab->viewer() == view && search->localBasicBuildOnBest() == before &&
               !search->running() && !search->stopping() && !search->evaluatingBase() && !search->extractingReplayInputs();
    };
    if (!exact()) return Stale();
    const bool enabled = intent.integer != 0;
    const auto brief = enabled ? QStringLiteral("Build on best on") : QStringLiteral("Build on best off");
    auto data = QVariantMap{{QStringLiteral("strategy"), strategy}, {QStringLiteral("before"), before->enabled},
                            {QStringLiteral("after"), enabled}};
    if (enabled == before->enabled) {
        auto result = Answer(QStringLiteral("%1 already set. Nothing changed.").arg(brief), data);
        result.insert(QStringLiteral("brief"), brief + QStringLiteral(" · already set"));
        return result;
    }
    const auto historyOwns = [&] { return history && history->controller() == search && history->viewer() == view; };
    if (!historyOwns() || history->gestureDepth() != ownedGesture_ || history->restoring())
        return Blocked(QStringLiteral("Finish editing before changing the strategy."));
    if (guide) return prepare(std::move(request), intent, data);
    const BasicBuildOnBestState after{enabled, enabled ? QStringLiteral("true") : QStringLiteral("false")};
    history->beginGesture();
    // Listeners of beginGesture can switch the tab or change a native control.
    // Revalidate the exact originally requested setup after that signal.
    const bool admitted = historyOwns() && history->gestureDepth() == ownedGesture_ + 1 && !history->restoring() && exact();
    const bool applied = admitted && search->setLocalBasicBuildOnBest(request.setupRevision, *before, after);
    const auto ownsWrite = [&] {
        return valid(request) && search && view && request.tab->controller() == search &&
               request.tab->viewer() == view && view->selectedRunId() == request.run &&
               !search->running() && !search->stopping() && !search->evaluatingBase() && !search->extractingReplayInputs() &&
               search->searchSerial() == request.searchSerial &&
               search->setup()->revision() == request.setupRevision + 1 && search->localBasicBuildOnBest() == after;
    };
    if (historyOwns()) {
        if (applied && ownsWrite()) history->endBasicBuildOnBestGesture(*before, after);
        else history->endGesture();
    }
    if (!admitted) return Stale();
    if (!applied || !ownsWrite())
        return Result("changed", QStringLiteral("Could not verify the edit. Check Build on best in Search."));
    auto result = Answer(QStringLiteral("%1 for the active Basic bruteforce setup.").arg(brief), data);
    result.insert(QStringLiteral("brief"), brief);
    return result;
}

QVariantMap LocalControl::openHistoryCopy(Request request, const LocalIntent &intent, bool guide) {
    if (!scopedView(request) || request.tab->controller()->running() || request.tab->controller()->stopping())
        return Blocked(QStringLiteral("Select a saved result after the current tab is idle."));
    if (intent.openedReplaySeek && request.tab->viewer()->playing())
        return Blocked(QStringLiteral("Pause the source run before opening and moving in a separate tab."));
    const auto bound=request.setup.value(kHistoryCopyPin).value<LocalHistoryCopyPin>();
    if (bound.key.isEmpty())
        return Blocked(QStringLiteral("Select a completed local result in History first."));
    const auto selected=SelectedHistoryCopy(tabs_,historyPanel_);
    if (!selected || !(*selected==bound)) return Stale();
    if (guide) {
        return prepare(std::move(request),intent,{{QStringLiteral("history_copy"),true}});
    }
    QString problem;
    const auto copy=tabs_.library().prepareHistoryCopy(bound.directory,bound.restart,{},&problem,&bound.record);
    if (!copy) return Blocked(problem);
    const auto *const viewer = request.tab->viewer();
    const auto packs=AppPreferences::Instance().packsDirectory();
    const auto scenario=QFileInfo(copy->scenarioPath).canonicalFilePath();
    if (scenario.isEmpty() || packs.isEmpty() || !viewer->isMapLoaded(packs,viewer->loadedReplayPath()) ||
        viewer->loadedMapKey()!=copy->mapKey || copy->mapKey!=request.tas->mapKey() ||
        scenario!=QFileInfo(viewer->loadedReplayPath()).canonicalFilePath() ||
        ScriptToken(copy->baseScript)!=bound.scriptHash)
        return Blocked(QStringLiteral("The saved inputs or map differ from the selected loaded result."));

    const auto epoch=++historyCopyGeneration_;
    const auto followUp=intent.openedReplaySeek;
    const bool guideFollowUp=request.guided.has_value();
    const QPointer<LocalControl> self(this);
    setHistoryCopyPending(true);
    tabs_.planRun({copy->scenarioPath,copy->baseScript,copy->validationSeed,copy->name},
        [self,epoch,request=std::move(request),bound,packs,copy=*copy,followUp,guideFollowUp]
        (const QVariantMap &verified,const QString &error) {
        if (!self || !self->historyCopyPending_ || self->historyCopyGeneration_!=epoch) return;
        QScopedValueRollback<bool> guard(self->dispatching_,true);
        self->setHistoryCopyPending(false);
        auto notify = [&](const QVariantMap &result) { emit self->historyCopyFinished(result); };
        const auto loadedMap=verified.value(QStringLiteral("mapKey")).toString();
        if (!error.isEmpty() || verified.isEmpty() || loadedMap!=copy.mapKey ||
            verified.value(QStringLiteral("path")).toString()!=copy.scenarioPath) {
            notify(HistoryCopyReply("blocked",QStringLiteral("Result map unavailable"),
                   QStringLiteral("The verified map could not be loaded. No copy was made.")));
            return;
        }
        const auto fresh=SelectedHistoryCopy(self->tabs_,self->historyPanel_);
        if (!self->scopedView(request) || !fresh || !(*fresh==bound) ||
            (followUp && request.tab->viewer()->playing()) ||
            AppPreferences::Instance().packsDirectory()!=packs) {
            notify(HistoryCopyReply("stale",QStringLiteral("Result selection changed"),
                   QStringLiteral("The History selection or app context changed. No copy was made.")));
            return;
        }
        QString problem;
        const auto unchanged=self->tabs_.library().prepareHistoryCopy(bound.directory,bound.restart,{},&problem,&bound.record);
        if (!unchanged || unchanged->scenarioPath!=copy.scenarioPath ||
            unchanged->mapKey!=copy.mapKey || unchanged->validationSeed!=copy.validationSeed ||
            ScriptToken(unchanged->baseScript)!=bound.scriptHash) {
            notify(HistoryCopyReply("stale",QStringLiteral("Saved result changed"),
                   QStringLiteral("The saved result changed while its map was checked. No copy was made.")));
            return;
        }
        QPointer<TabSession> opened(self->tabs_.openHistoryCopy(copy));
        if (!opened || !opened->tas()) {
            notify(HistoryCopyReply("changed",QStringLiteral("Check the new tab"),
                   QStringLiteral("The new result tab could not be verified.")));
            return;
        }
        const auto tabId=opened->id();
        const auto tasId=opened->tas()->id();
        const auto mapKey=copy.mapKey;
        const auto initialBase=opened->tas()->baseRevision();
        const auto initialJob=opened->controller()->searchSerial();
        const auto commandSerial=self->serial_;
        QVariantMap data{{QStringLiteral("tab_id"),tabId},{QStringLiteral("tas_id"),tasId}};
        if (followUp) data.insert(QStringLiteral("opened_before_seek"),true);
        notify(HistoryCopyReply("accepted",QStringLiteral("Result tab · Loading preview"),
               QStringLiteral("A separate TAS was opened. Its input preview is loading."),data));
        if (followUp) {
            // The synchronous foreground change and the typed palette's
            // normal dismissal have already happened, so neither cancels
            // this new lease. Any later human interaction still can.
            if (!opened || self->tabs_.current()!=opened || self->serial_!=commandSerial) {
                self->abandonOpenedReplay(data);
                return;
            }
            self->setOpenedReplayWaiting(data);
        }
        // Verify the exact copied base's actual timeline before giving
        // the next action any authority over the newly created tab.
        auto *const timer = new QTimer(self);
        timer->setInterval(followUp ? 60 : 100);
        QElapsedTimer age;
        age.start();
        connect(timer,&QTimer::timeout,self,
                [self,timer,opened,tabId,tasId,mapKey,hash=bound.scriptHash,data,age,epoch,commandSerial,
                 followUp,guideFollowUp,initialBase,initialJob] {
            const bool sameLease=self->historyCopyGeneration_==epoch && self->serial_==commandSerial;
            const bool waits=sameLease && self->openedReplayWaiting_ && *self->openedReplayWaiting_==data;
            if (!sameLease || (followUp && !waits) || !opened || !opened->tas() || opened->id()!=tabId ||
                opened->tas()->id()!=tasId || self->tabs_.current()!=opened || self->active_ ||
                (followUp && (opened->tas()->baseRevision()!=initialBase ||
                              opened->controller()->searchSerial()!=initialJob || opened->viewer()->playing()))) {
                timer->deleteLater();
                if (followUp && waits) {
                    self->setOpenedReplayWaiting(std::nullopt);
                    self->abandonOpenedReplay(data);
                }
                return;
            }
            const auto *const view=opened->viewer();
            const auto &script=opened->tas()->baseScript();
            const bool exact = view->loaded() && !view->loading() && view->loadedMapKey()==mapKey &&
                view->selectedRunId()==QLatin1String("preview") && view->tickCount()>1 &&
                ScriptToken(view->previewInputScript())==hash && ScriptToken(script)==hash;
            const auto settled=exact && followUp ? view->localSettledInputPreviewSerial(script) : std::nullopt;
            if ((!exact || (followUp && !settled)) && !age.hasExpired(30000)) return;
            timer->deleteLater();
            auto report=data;
            report.insert(QStringLiteral("preview_ready"),exact && (!followUp || settled.has_value()));
            if (!followUp) {
                emit self->historyCopyFinished(exact
                    ? HistoryCopyReply("ok",QStringLiteral("Result opened in new tab"),
                                       QStringLiteral("The saved result’s input preview is ready in its own tab."),report)
                    : HistoryCopyReply("changed",QStringLiteral("Copy opened · Preview unverified"),
                                       QStringLiteral("The separate TAS exists, but its preview was not confirmed."),report));
                return;
            }
            self->setOpenedReplayWaiting(std::nullopt);
            if (!settled) {
                emit self->historyCopyFinished(CopyNotMoved(report,
                    QStringLiteral("The separate copy is open, but its input preview did not settle.")));
                return;
            }
            auto next=self->requestFor(*opened);
            next.openedReplay=OpenedReplayContext{report,hash,view->localReplayEventSnapshot().identity,*settled};
            emit self->historyCopyFinished(self->continueOpenedReplay(std::move(next),*followUp,guideFollowUp));
        });
        timer->start();
    });
    return HistoryCopyReply("accepted",QStringLiteral("Checking selected result"),
        QStringLiteral("Checking the selected local result before opening a separate TAS."));
}

bool LocalControl::guideSourceSafe(const Request &request) const {
    if (!scopedView(request) || request.tab->viewer()->playing() ||
        request.tab->controller()->running() || request.tab->controller()->stopping()) return false;
    return !history_ || (!history_->gestureDepth() && !history_->restoring());
}

QVariantMap LocalControl::openFirstRun(Request request,const LocalIntent &intent,bool guide) {
    if (!guideSourceSafe(request))
        return Blocked(QStringLiteral("Pause the current run or finish the active edit or search first."));
    auto &first=GuidedRun::Instance();
    if (first.active() || first.opening())
        return Blocked(QStringLiteral("Guided first run is already open or loading."));
    if (guide) return prepare(std::move(request),intent,{});
    const auto epoch=++firstRunGeneration_;
    const QPointer<LocalControl> self(this);
    const auto result=first.startLocal(tabs_,
        [self,epoch,request=std::move(request)] {
            if (!self || !self->firstRunPending() || self->firstRunGeneration_!=epoch) return false;
            const bool valid=self->guideSourceSafe(request);
            // addTab emits count/current changes. This request is done
            // preflighting before they can invalidate it or cancel a loader.
            self->setFirstRunTicket(0);
            return valid;
        },
        [self,epoch](TabSession *tab,const QString &error) {
            if (!self || self->firstRunGeneration_!=epoch) return;
            self->setFirstRunTicket(0);
            if (!tab || !tab->tas()) {
                emit self->firstRunFinished(FirstRunReply("blocked",error,error));
                return;
            }
            const QVariantMap receipt{{QStringLiteral("tab_id"),tab->id()},{QStringLiteral("tas_id"),tab->tas()->id()}};
            emit self->firstRunFinished(FirstRunReply("accepted",QStringLiteral("A12 guide · Loading run"),
                QStringLiteral("The separate guide tab is open; its native run is loading."),receipt));
            const QPointer<TabSession> opened(tab);
            auto *const timer=new QTimer(self);
            timer->setInterval(100);
            QElapsedTimer age;
            age.start();
            connect(timer,&QTimer::timeout,self,
                    [self,timer,opened,receipt,age,epoch,serial=self->serial_,map=tab->tas()->mapKey(),
                     script=ScriptToken(tab->tas()->baseScript())] {
                if (!opened || !opened->tas() || self->firstRunGeneration_!=epoch || self->serial_!=serial ||
                    self->tabs_.current()!=opened || !GuidedRun::Instance().showingSample(opened) ||
                    opened->tas()->id()!=receipt.value(QStringLiteral("tas_id")).toString()) {
                    timer->deleteLater();
                    return;
                }
                const auto *const view=opened->viewer();
                const bool ready=view->loaded() && !view->loading() && view->loadedMapKey()==map &&
                    view->selectedRunId()==QLatin1String("preview") && view->tickCount()>1 &&
                    ScriptToken(opened->tas()->baseScript())==script && ScriptToken(view->previewInputScript())==script;
                if (!ready && !age.hasExpired(30000)) return;
                timer->deleteLater();
                auto data=receipt;
                data.insert(QStringLiteral("preview_ready"),ready);
                emit self->firstRunFinished(ready
                    ? FirstRunReply("ok",QStringLiteral("Guided first run · A12-Speed"),
                                    QStringLiteral("The game’s installed A12-Speed demo is ready in its own tab."),data)
                    : FirstRunReply("changed",QStringLiteral("Guide opened · Run unverified"),
                                    QStringLiteral("The guide tab exists, but its run could not be verified."),data));
            });
            timer->start();
        });
    if (!result.ticket) return Blocked(result.problem);
    setFirstRunTicket(result.ticket);
    return FirstRunReply("accepted",QStringLiteral("Opening the A12 guide"),
                         QStringLiteral("Checking the installed A12-Speed first run before opening a separate tab."));
}

QVariantMap LocalControl::compareFirstPickup(Request request,const LocalIntent &intent,std::optional<Request> offered) {
    auto reply=[](const char *state,const QString &brief,const QString &detail,const QVariantMap &data=QVariantMap{}) {
        auto result=Result(state,detail,data);
        result.insert(QStringLiteral("brief"),brief);
        return result;
    };
    const auto stale=[&] {
        return reply("stale",QStringLiteral("Runs changed"),QStringLiteral("The History result or Comparison car changed. Ask again."));
    };
    using Reference=LocalPickupReference;
    if (intent.pickupReference==Reference::ClarificationReply) {
        if (!offered || offered->age.hasExpired(16000) || offered->tab!=request.tab || offered->run!=request.run)
            return reply("blocked",QStringLiteral("No comparison pending"),
                         QStringLiteral("Ask to compare a selected History result at its first checkpoint."));
        request=std::move(*offered);
    }
    const auto initial=request.setup.value(kHistoryCopyPin).value<LocalHistoryCopyPin>();
    if (initial.key.isEmpty())
        return reply("clarify",QStringLiteral("Select a History row"),
                     QStringLiteral("Choose and preview a completed local result in History, then ask again."));
    if (!scopedView(request)) return stale();
    const auto current=SelectedHistoryCopy(tabs_,historyPanel_);
    if (!current || !(*current==initial)) return stale();

    const auto epochs=request.setup.value(kComparisonClocks).toMap();
    const auto atStartHistory=epochs.value(QStringLiteral("history")).toULongLong();
    const auto atStartComparison=epochs.value(QStringLiteral("comparison")).toULongLong();
    const auto *const viewer=request.tab->viewer();
    const auto compared=viewer->localSettledComparisonSerial();
    const auto preview=viewer->localSettledInputPreviewSerial(request.tab->controller()->selectedInputsText(),true);
    if (atStartComparison && (!compared || *compared!=atStartComparison)) return stale();
    if (atStartHistory && (!preview || *preview!=atStartHistory ||
        viewer->localReplayEventSnapshot().identity!=initial.replay)) return stale();
    if (!compared)
        return reply("blocked",QStringLiteral("Load a Comparison car"),
                     QStringLiteral("Load a same-map Comparison car in the app first. I won't load or substitute one."));
    if (!preview)
        return reply("blocked",QStringLiteral("Preview the History run"),
                     QStringLiteral("Wait for the selected History preview to settle before comparing its checkpoint."));
    if (!atStartHistory || !atStartComparison) return stale();

    if (intent.pickupReference==Reference::Unspecified) {
        request.age.restart();
        comparisonChoice_=std::move(request);
        return reply("clarify",QStringLiteral("Use the Comparison car?"),
                     QStringLiteral("Say ‘the Comparison car’ to compare these two loaded runs."));
    }
    const auto measured=InspectLocalCheckpointComparison(tabs_,{initial.key,initial.selectionVersion,
        LocalCheckpointComparisonReference::LoadedComparisonCar});
    using State=LocalCheckpointComparisonStatus;
    if (measured.status!=State::Ready || !measured.deltaMs || !measured.bound) {
        const auto brief=measured.status==State::AmbiguousCourse ? QStringLiteral("Checkpoint not comparable")
                        : measured.status==State::ClarifyReference ? QStringLiteral("Load a Comparison car")
                        : QStringLiteral("No verified comparison");
        return reply("blocked",brief,measured.message);
    }
    const auto &pair=measured.bound->played;
    if (!(measured.bound->result==initial.result) || pair.historyRun!=initial.replay ||
        pair.historyPreviewSerial!=atStartHistory || pair.comparisonSerial!=atStartComparison ||
        !pair.historyPickupMs || !pair.comparisonPickupMs) return stale();
    const auto delta=*measured.deltaMs;
    const auto brief=delta==0 ? QStringLiteral("Same first pickup time")
          : QStringLiteral("History · %1 ms %2").arg(delta>0 ? delta : -delta)
                                             .arg(delta>0 ? QStringLiteral("ahead") : QStringLiteral("behind"));
    return reply("ok",brief,measured.message+QStringLiteral(" Sampled viewer times, not archived splits."),
        {{QStringLiteral("history_ms"),*pair.historyPickupMs},{QStringLiteral("comparison_ms"),*pair.comparisonPickupMs},
         {QStringLiteral("delta_ms"),delta},{QStringLiteral("clock"),QStringLiteral("sampled_viewer_pickup")},
         {QStringLiteral("reference"),QStringLiteral("loaded_comparison_car")}});
}

QVariantMap LocalControl::dispatch(Request request, const LocalIntent &intent, bool confirmed, bool guidePasses) {
    auto &tab = *request.tab;
    auto &search = *tab.controller();
    auto &race = *tab.viewer();
    const A action = intent.action;
    if (LocalActionEffect(action) != LocalEffect::Read && blocked_ && blocked_())
        return Blocked(QStringLiteral("Local control is read-only while closing or in a shared session."));
    if(guidePasses && request.wholeGuide){
        switch(action){
        // These already bind and expose a detailed navigation/row/menu path.
        case A::PassEnable:case A::PassDisable:case A::PassUndo:case A::PassWindow:case A::BuildOnBest:
        case A::HistorySelect:case A::OpenHistoryCopy:case A::OpenFirstRun:case A::SelectRun:
        case A::Camera:case A::TabByName:case A::JumpTab:case A::NextTab:case A::PreviousTab:case A::Seek:
            break;
        default:{
            request.genericGuide=true;
            QVariantMap data;const auto problem=GuidedCommandDetails(tabs_,search,intent,data);
            if(!problem.isEmpty())return Blocked(problem);
            return prepare(std::move(request),intent,std::move(data));
        }}
    }
    auto offered = std::exchange(replayChoice_, std::nullopt);
    auto compare = std::exchange(comparisonChoice_,std::nullopt);

    switch (action) {
    case A::Help:
        return Answer(LocalExamples({}, 200).join(QStringLiteral("  ·  ")));
    case A::ExamplesAbout: {
        // The registry's own examples whose wording or ID mentions the topic
        // (singular and plural both match: "pass"/"passes").
        auto topic = intent.argument;
        if (topic.endsWith(QLatin1String("es")) && topic.size() > 4) topic.chop(2);
        else if (topic.endsWith(u's') && topic.size() > 3) topic.chop(1);
        const auto examples = LocalExamples(topic, 12);
        if (examples.isEmpty()) return Blocked(QStringLiteral("No commands about “%1”. Say ‘help’ for all of them.").arg(intent.argument));
        auto answer = Answer(examples.join(QStringLiteral("  ·  ")), {{QStringLiteral("examples"), examples}});
        answer.insert(QStringLiteral("brief"), examples.mid(0, 3).join(QStringLiteral(" · ")).left(72));
        return answer;
    }
    case A::Explain: {
        const auto control = HelpCatalog::Instance().lookup(intent.argument);
        if (!control.isEmpty()) {
            auto text = control.value(QStringLiteral("text")).toString();
            text.remove(QStringLiteral("**"));
            return Answer(control.value(QStringLiteral("title")).toString() + QStringLiteral(" · ") + text.left(470),
                          {{QStringLiteral("place"), control.value(QStringLiteral("manual"))},
                           {QStringLiteral("topic"), control.value(QStringLiteral("id"))},
                           {QStringLiteral("summary"), text.simplified().section(QChar('.'), 0, 0).left(160)}});
        }
        const auto sections = ManualCatalog::Instance().search(intent.argument);
        if (sections.isEmpty()) return Blocked(QStringLiteral("No matching topic. Try a short term from the manual."));
        const auto first = sections.first().toMap();
        return Answer(QStringLiteral("%1 · %2\n%3")
                              .arg(first.value(QStringLiteral("chapter")).toString(),
                                   first.value(QStringLiteral("title")).toString(),
                                   first.value(QStringLiteral("snippet")).toString()), first);
    }
    case A::Status: {
        const QString map = tab.tas()->mapName().isEmpty() ? QStringLiteral("no map") : tab.tas()->mapName();
        return Answer(QStringLiteral("Tab %1: %2 · %3 · %4 · base r%5")
                              .arg(tabs_.currentIndex() + 1).arg(tab.name(), map, SearchState(search))
                              .arg(request.revision),
                      {{QStringLiteral("tab"), tab.id()}, {QStringLiteral("revision"), request.revision},
                       {QStringLiteral("search"), SearchState(search)}, {QStringLiteral("map"), map}});
    }
    case A::Clock:
        return CurrentClock(race);
    case A::Telemetry:
        return CarState(race);
    case A::ResultsFolder: {
        const auto folder = AppPreferences::Instance().resultsFolder();
        if (!AppPreferences::Instance().resultsFolderChosen() || folder.isEmpty())
            return Answer(QStringLiteral("No results folder is chosen. Set one in Preferences > Save results to."),
                          {{QStringLiteral("chosen"), false}});
        auto answer = Answer(QStringLiteral("Results are saved to %1 (Preferences > Save results to).").arg(folder),
                             {{QStringLiteral("chosen"), true}, {QStringLiteral("folder"), folder}});
        answer.insert(QStringLiteral("brief"), folder.right(72));
        return answer;
    }
    case A::PassesAll: {
        const auto passes = search.modifierPasses();
        if (passes.isEmpty()) return Answer(QStringLiteral("No passes."), {{QStringLiteral("count"), 0}});
        QStringList rows;
        for (int i = 0; i < passes.size(); ++i) {
            const auto pass = passes.at(i).toMap();
            rows << QStringLiteral("%1: %2%3").arg(i + 1).arg(OptionLabel(search.modifierOptions(), pass.value(QStringLiteral("id")).toString()),
                        pass.value(QStringLiteral("enabled"), true).toBool() ? QString() : QStringLiteral(" (off)"));
        }
        auto answer = Answer(QStringLiteral("%1 passes · %2").arg(passes.size()).arg(rows.mid(0, 12).join(QStringLiteral("  ·  "))),
                             {{QStringLiteral("count"), passes.size()}, {QStringLiteral("rows"), rows}});
        answer.insert(QStringLiteral("brief"), rows.mid(0, 3).join(QStringLiteral(" · ")).left(72));
        return answer;
    }
    case A::OptionsList: {
        const auto options = intent.argument == QLatin1String("target") ? VoiceTargetChoices(search.evaluationTargetOptions(), search.evaluationTargetId())
                           : intent.argument == QLatin1String("pass") ? search.modifierOptions() : search.searchAlgorithmOptions();
        QStringList labels;
        for (const auto &o : options) labels << o.toMap().value(QStringLiteral("label")).toString();
        const auto now = intent.argument == QLatin1String("target") ? search.evaluationTargetId()
                       : intent.argument == QLatin1String("strategy") ? search.searchAlgorithmId() : QString();
        auto answer = Answer(QStringLiteral("%1 · now %2").arg(labels.join(QStringLiteral("  ·  ")),
                                 now.isEmpty() ? QStringLiteral("—") : OptionLabel(options, now)),
                             {{QStringLiteral("labels"), labels}});
        answer.insert(QStringLiteral("brief"), labels.join(QStringLiteral(" · ")).left(72));
        return answer;
    }
    case A::SetupSummary: {
        const auto passes = search.modifierPasses();
        int on = 0;
        for (const auto &p : passes) on += p.toMap().value(QStringLiteral("enabled"), true).toBool();
        QStringList restarts;
        if (search.autoRestartTimeEnabled()) restarts << QStringLiteral("every %1").arg(search.autoRestartDuration());
        if (search.autoRestartAttemptsEnabled()) restarts << QStringLiteral("after %1 attempts").arg(search.autoRestartAttempts());
        if (search.autoRestartStallEnabled()) restarts << QStringLiteral("after %1 without improvement").arg(search.autoRestartStall());
        if (search.autoRestartGoalEnabled()) restarts << QStringLiteral("at a goal");
        const auto condition = search.conditionScript().trimmed();
        const auto text = QStringLiteral("%1 · target %2 · %3 of %4 passes on · search end %5 ms · %6 · %7 · %8 · %9")
                .arg(OptionLabel(search.searchAlgorithmOptions(), search.searchAlgorithmId()),
                     OptionLabel(search.evaluationTargetOptions(), search.evaluationTargetId()))
                .arg(on).arg(passes.size())
                .arg(search.simulationHorizonMs(),
                     search.resolvedSearchDevices().isEmpty() ? QStringLiteral("no devices") : search.resolvedSearchDevices().join(u','),
                     restarts.isEmpty() ? QStringLiteral("no restarts") : QStringLiteral("restarts ") + restarts.join(QStringLiteral(", ")),
                     condition.isEmpty() ? QStringLiteral("no condition") : QStringLiteral("a condition"),
                     search.canStart() ? QStringLiteral("ready to start") : search.validationMessage().left(80));
        auto answer = Answer(text, {{QStringLiteral("strategy"), search.searchAlgorithmId()},
                                    {QStringLiteral("target"), search.evaluationTargetId()},
                                    {QStringLiteral("passes"), passes.size()}, {QStringLiteral("passes_on"), on}});
        answer.insert(QStringLiteral("brief"), QStringLiteral("%1 · %2 · %3/%4 passes on")
                              .arg(OptionLabel(search.searchAlgorithmOptions(), search.searchAlgorithmId()),
                                   OptionLabel(search.evaluationTargetOptions(), search.evaluationTargetId()))
                              .arg(on).arg(passes.size()).left(72));
        return answer;
    }
    case A::PassDescribe: {
        const auto options = ReadActiveLocalOptionSnapshot(tabs_);
        if (!options) return Blocked(QStringLiteral("No active setup."));
        if (intent.integer < 1 || intent.integer > options->passes.size())
            return Blocked(QStringLiteral("There is no pass %1. Passes has %2.").arg(intent.integer).arg(options->passes.size()));
        const auto pass = options->passes.at(intent.integer - 1).toMap();
        LocalOptionQuery query;
        query.owner = LocalOptionOwner::ModifierPass;
        query.oneBasedPass = intent.integer;
        query.ownerIdOrLabel = pass.value(QStringLiteral("id")).toString();
        const auto found = DiscoverLocalOptions(*options, query);
        QStringList fields;
        for (const auto &field : found.fields) {
            if (field.label.isEmpty() || field.configuredWithheld) continue;
            fields << QStringLiteral("%1 %2").arg(field.label, field.configured.value_or(field.nativeDefault.value_or(QStringLiteral("?"))));
        }
        const auto label = found.owner ? found.owner->label : pass.value(QStringLiteral("id")).toString();
        const bool enabled = pass.value(QStringLiteral("enabled"), true).toBool();
        auto answer = Answer(QStringLiteral("Pass %1: %2, %3 · %4").arg(intent.integer).arg(label, enabled ? QStringLiteral("on") : QStringLiteral("off"),
                                 fields.mid(0, 8).join(QStringLiteral(" · "))),
                             {{QStringLiteral("id"), pass.value(QStringLiteral("id"))}, {QStringLiteral("enabled"), enabled},
                              {QStringLiteral("fields"), fields.size()}});
        answer.insert(QStringLiteral("brief"), QStringLiteral("Pass %1: %2, %3").arg(intent.integer).arg(label, enabled ? QStringLiteral("on") : QStringLiteral("off")));
        return answer;
    }
    case A::InspectLayout:
    case A::CompareLines: {
        const auto origin = request.setup.value(kWindowOrigin).value<LocalPassWindowOrigin>();
        if (origin.replay.runId.isEmpty())
            return Blocked(QStringLiteral("Load and select a run first."));
        if (!scopedView(request) || origin.replay != race.localReplayEventSnapshot().identity) return Stale();
        const auto shown = ObserveLocalRoute(race.selectedRunFrames());
        if (!shown) return Blocked(QStringLiteral("Select a settled single-lap run with continuous pickup times."));
        std::optional<LocalRouteReading> reading;
        if (action == A::InspectLayout) {
            int checkpoints = 0, finishes = 0;
            for (const auto &value : race.checkpointTriggers()) {
                if (value.toMap().value(QStringLiteral("finish")).toBool()) ++finishes;
                else ++checkpoints;
            }
            reading = DescribeLocalRoute(*shown, checkpoints, finishes);
        } else {
            const auto serial = request.setup.value(kLineComparison).toULongLong();
            if (!serial) return Blocked(QStringLiteral("Load a Comparison car on this map first."));
            if (request.run == QStringLiteral("comparison"))
                return Blocked(QStringLiteral("Select the run you want to compare, not the Comparison car."));
            const auto *frames = race.localComparisonFrames(serial);
            if (!frames) return Stale();
            const auto reference = ObserveLocalRoute(*frames);
            if (reference) reading = CompareLocalRoutes(*shown, *reference);
            if (!reading) return Blocked(QStringLiteral("No matching pickup or finish clocks for these two runs."));
        }
        auto result = Answer(reading->text, reading->data);
        result.insert(QStringLiteral("brief"), reading->brief);
        return result;
    }
    case A::NearestCheckpoint: {
        // Straight-line distances from the car at the shown tick to each
        // checkpoint trigger's centre (not along the road).
        if (!race.loaded() || race.tickCount() == 0) return Blocked(QStringLiteral("Open a map and select a run first."));
        const auto car = race.carPosition();
        std::optional<std::pair<double, int>> nearest;
        std::optional<double> finish;
        int count = 0;
        for (const auto &value : race.checkpointTriggers()) {
            const auto trigger = value.toMap();
            const double d = (trigger.value(QStringLiteral("center")).value<QVector3D>() - car).length();
            if (trigger.value(QStringLiteral("finish")).toBool()) {
                if (!finish || d < *finish) finish = d;
                continue;
            }
            ++count;
            if (!nearest || d < nearest->first) nearest = std::make_pair(d, trigger.value(QStringLiteral("slot")).toInt());
        }
        if (!nearest && !finish) return Blocked(QStringLiteral("This map shows no checkpoint triggers."));
        QStringList parts;
        if (nearest) parts << QStringLiteral("nearest checkpoint %1 m away (slot %2)").arg(nearest->first, 0, 'f', 0).arg(nearest->second);
        if (finish) parts << QStringLiteral("finish %1 m").arg(*finish, 0, 'f', 0);
        auto answer = Answer(QStringLiteral("At %1, straight-line: %2 · %3 checkpoint triggers.").arg(race.timeText(),
                                 parts.join(QStringLiteral(" · "))).arg(count),
                             {{QStringLiteral("nearest_m"), nearest ? QVariant(nearest->first) : QVariant()},
                              {QStringLiteral("nearest_slot"), nearest ? QVariant(nearest->second) : QVariant()},
                              {QStringLiteral("finish_m"), finish ? QVariant(*finish) : QVariant()}, {QStringLiteral("triggers"), count}});
        answer.insert(QStringLiteral("brief"), parts.join(QStringLiteral(" · ")).left(72));
        return answer;
    }
    case A::InputsBetween: {
        const auto base = search.baseInputScript();
        if (!search.baseInputScriptError().isEmpty())
            return Blocked(QStringLiteral("The base has errors: %1").arg(search.baseInputScriptError().left(160)));
        const qint64 from = intent.integer, to = intent.argument.toLongLong();
        // In time order (a script may list lines in any order).
        std::vector<std::pair<qint64, QString>> found;
        for (const QString &line : base.split(u'\n')) {
            const auto parsed = ParseInputScript(line.toStdString());
            if (!parsed || parsed.commands.empty()) continue;
            bool inside = false;
            qint64 first = parsed.commands.front().userTimeMs;
            for (const auto &command : parsed.commands) {
                inside |= command.userTimeMs >= from && command.userTimeMs <= to;
                first = std::min<qint64>(first, command.userTimeMs);
            }
            if (inside) found.emplace_back(first, line.trimmed());
        }
        std::stable_sort(found.begin(), found.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
        const int total = static_cast<int>(found.size());
        QStringList lines;
        for (const auto &item : found)
            if (lines.size() < 12) lines.append(item.second);
        const auto span = QStringLiteral("%1–%2 s").arg(from / 1000.0, 0, 'f', 2).arg(to / 1000.0, 0, 'f', 2);
        if (total == 0) return Answer(QStringLiteral("No inputs in %1.").arg(span), {{QStringLiteral("count"), 0}});
        auto answer = Answer(QStringLiteral("%1 input line(s) in %2 · %3%4").arg(total).arg(span, lines.join(QStringLiteral("  ·  ")),
                                 total > lines.size() ? QStringLiteral("  ·  …") : QString()),
                             {{QStringLiteral("count"), total}, {QStringLiteral("lines"), lines}});
        answer.insert(QStringLiteral("brief"), QStringLiteral("%1 in %2: %3").arg(total).arg(span, lines.mid(0, 3).join(QStringLiteral(" · "))).left(72));
        return answer;
    }
    case A::TasList: {
        if (!tab.tas() || tab.tas()->mapKey().isEmpty()) return Blocked(QStringLiteral("Open a map in this tab first."));
        const auto list = tabs_.library().tasesForMap(tab.tas()->mapKey());
        QStringList names;
        for (int i = 0; i < list.size() && i < 12; ++i)
            names.append(QStringLiteral("%1: %2%3").arg(i + 1).arg(list.at(i)->name().left(40),
                             list.at(i) == tab.tas() ? QStringLiteral(" (this tab)") : QString()));
        if (names.isEmpty()) return Answer(QStringLiteral("No TAS on this map yet."));
        return Answer(QStringLiteral("%1 TAS on this map · %2").arg(list.size()).arg(names.join(QStringLiteral("  ·  "))),
                      {{QStringLiteral("count"), list.size()}});
    }
    case A::ConditionRead: {
        const auto script = search.conditionScript().trimmed();
        if (script.isEmpty()) return Answer(QStringLiteral("No condition: every result counts."), {{QStringLiteral("empty"), true}});
        const auto parts = SplitConditionScript(script.toStdString());
        auto lines = QString::fromStdString(parts.rules).split(u'\n', Qt::SkipEmptyParts);
        for (const auto &rule : parts.antiTriggers)
            lines << QStringLiteral("anti-trigger ") + QString::fromStdString(rule.trigger) +
                             QStringLiteral(", %1 to %2 s").arg(rule.fromMs / 1000.0, 0, 'f', 2)
                                     .arg(rule.toMs / 1000.0, 0, 'f', 2) +
                             (rule.enabled ? QString() : QStringLiteral(" (off)"));
        auto answer = Answer(QStringLiteral("Condition (%1 line%2): %3").arg(lines.size()).arg(lines.size() == 1 ? QString() : QStringLiteral("s"))
                                     .arg(lines.mid(0, 3).join(QStringLiteral(" · ")).left(220)),
                             {{QStringLiteral("lines"), lines.size()}});
        answer.insert(QStringLiteral("brief"), lines.first().simplified().left(72));
        return answer;
    }
    case A::SetupsList: {
        auto *const library = qobject_cast<SetupLibrary *>(tabs_.setups());
        if (!library) return Blocked(QStringLiteral("No setups here."));
        QStringList names;
        for (const auto &row : library->menuSetups())
            names.append(row.toMap().value(QStringLiteral("name")).toString());
        if (names.isEmpty()) return Answer(QStringLiteral("No setups yet."), {{QStringLiteral("count"), 0}});
        return Answer(QStringLiteral("%1 setups · %2").arg(names.size()).arg(names.mid(0, 12).join(QStringLiteral("  ·  "))),
                      {{QStringLiteral("count"), names.size()}, {QStringLiteral("names"), names}});
    }
    case A::AttemptPreviewRead: {
        auto *const preview = tabs_.attemptPreview();
        if (!preview || !preview->property("enabled").toBool())
            return Blocked(QStringLiteral("Attempt preview is off. Say ‘turn on attempt preview’."));
        if (preview->property("working").toBool()) return Answer(QStringLiteral("Trying a few attempts…"));
        const auto problem = preview->property("problem").toString();
        if (!problem.isEmpty()) return Blocked(problem.left(200));
        const int attempts = preview->property("attempts").toInt(), scored = preview->property("scoredAttempts").toInt();
        if (attempts == 0) return Answer(QStringLiteral("No attempts previewed yet."));
        return Answer(QStringLiteral("Base: %1 · best of %2 attempts (%3 scored): %4")
                              .arg(preview->property("baseText").toString(), QString::number(attempts), QString::number(scored),
                                   preview->property("bestText").toString()),
                      {{QStringLiteral("attempts"), attempts}, {QStringLiteral("scored"), scored},
                       {QStringLiteral("base"), preview->property("baseText")}, {QStringLiteral("best"), preview->property("bestText")}});
    }
    case A::HistoryList: {
        auto *const model = tabs_.history();
        if (!model || model->mapKey() != tab.tas()->mapKey())
            return Blocked(QStringLiteral("History is not showing this map yet."));
        if (model->mapKey().isEmpty()) return Blocked(QStringLiteral("Open a saved map first."));
        if (!model->prepareLocalListing()) {
            const auto ticket = request.ticket;
            listing_ = PendingListing{std::move(request), model->mapKey(), model->search()};
            QTimer::singleShot(10000, this, [this, ticket] {
                if (listing_ && listing_->request.ticket == ticket) finishHistoryListing(true);
            });
            return Result("accepted", QStringLiteral("Reading History…"));
        }
        const bool groups = model->search().isEmpty();
        const int count = groups ? model->searches()->count() : model->count();
        const auto level = groups ? QStringLiteral("searches") : QStringLiteral("results");
        QStringList rows;
        // The spoken position is always the visible, filtered order, not
        // the search number, restart counter or session's position on disk.
        for (int i = 0; i < std::min(count, 5); ++i) {
            const auto row = groups ? model->searches()->get(i) : model->get(i);
            const auto label = groups
                ? QStringLiteral("search #%1").arg(row.value(QStringLiteral("searchNumber")).toString())
                : QStringLiteral("restart %1").arg(row.value(QStringLiteral("restart")).toString());
            rows.append(QStringLiteral("%1: %2 · %3 %4%5").arg(i + 1).arg(label,
                row.value(QStringLiteral("target")).toString().left(28),
                row.value(groups ? QStringLiteral("bestCellUnit") : QStringLiteral("resultCellUnit")).toString().left(34),
                row.value(QStringLiteral("running")).toBool() ? QStringLiteral(" · running")
                : row.value(QStringLiteral("aborted")).toBool() ? QStringLiteral(" · stopped") : QString()));
        }
        const auto noun = groups ? (count == 1 ? QStringLiteral("search") : QStringLiteral("searches"))
                                 : (count == 1 ? QStringLiteral("saved result") : QStringLiteral("saved results"));
        auto message = QStringLiteral("History · %1 %2").arg(count).arg(noun);
        if (!rows.isEmpty()) message += QStringLiteral(" · ") + rows.join(QStringLiteral("  ·  ")) +
                (groups ? QStringLiteral(". Say ‘open history search 1’.")
                        : QStringLiteral(". Say ‘select history result 1’."));
        return Answer(message, {{QStringLiteral("count"), count}, {QStringLiteral("level"), level}});
    }
    case A::Checkpoints:
        return CheckpointList(race);
    case A::BaseScore: {
        if (search.evaluatingBase()) return Answer(QStringLiteral("Evaluating the base…"), {{QStringLiteral("running"), true}});
        const auto text = search.baseEvaluationText();
        if (text.isEmpty()) return Blocked(QStringLiteral("No base evaluation yet. Say ‘evaluate the base’."));
        auto answer = Answer(QStringLiteral("Base · %1").arg(text.simplified().left(240)),
                             {{QStringLiteral("result"), search.baseEvaluationResult()}});
        auto brief = text.simplified();
        brief.remove(QRegularExpression(QStringLiteral(R"(^Base evaluation )")));
        if (const auto score = brief.indexOf(QStringLiteral(" Score:")); score > 0) brief.truncate(score);
        answer.insert(QStringLiteral("brief"), brief.left(72));
        return answer;
    }
    case A::Available: {
        // Context reachability only: each command still checks its own guards.
        const bool view = race.loaded() && race.tickCount() > 0;
        const bool idle = !search.running() && !search.stopping() && !search.evaluatingBase();
        QStringList can{QStringLiteral("status"), QStringLiteral("explain search end")};
        if (view) can << QStringLiteral("play") << QStringLiteral("go to checkpoint 1") << QStringLiteral("show car state")
                      << QStringLiteral("list checkpoints");
        if (tabs_.count() > 1) can << QStringLiteral("next tab");
        can << QStringLiteral("show inputs");
        if (search.running() && !search.stopping() && !search.autoRestarts() &&
            !search.runningDeviceIds().contains(QStringLiteral("remote")))
            can << (search.localAttemptAlert() ? QStringLiteral("remove my attempt alert")
                                             : QStringLiteral("ping me at … attempts"));
        if (search.running()) can << QStringLiteral("search status") << QStringLiteral("show current best result")
                                  << QStringLiteral("stop search");
        if (idle) {
            if (search.canStart()) can << QStringLiteral("start search");
            can << QStringLiteral("set strategy to …") << QStringLiteral("set target to …");
            if (search.canEvaluateBase()) can << QStringLiteral("evaluate the base");
            const auto best = search.bestInputsText();
            if (!best.trimmed().isEmpty() && best != search.baseInputScript()) can << QStringLiteral("keep the current best");
            if (!best.trimmed().isEmpty() && AppPreferences::Instance().resultsFolderChosen())
                can << QStringLiteral("export the best inputs as …");
            if (lastExport_ && lastExport_->tab == &tab && lastExport_->tas == tab.tas())
                can << QStringLiteral("undo the last export");
            if (search.canUndoBaseInputScript()) can << QStringLiteral("undo the last base change");
            if (!search.baseInputScript().trimmed().isEmpty()) can << QStringLiteral("delete all inputs after 5 seconds");
            if (view) can << QStringLiteral("list passes that modify steering inputs");
            can << QStringLiteral("disable pass 1") << QStringLiteral("set strategy option … to …")
                << QStringLiteral("list setups");
            if (view) can << QStringLiteral("branch a new tas here") << QStringLiteral("far camera");
        }
        if (search.evaluatingBase()) can << QStringLiteral("cancel the base evaluation");
        if (auto *const model = tabs_.history(); model && tab.tas() && !model->mapKey().isEmpty() &&
            model->mapKey() == tab.tas()->mapKey()) {
            can << QStringLiteral("list saved results");
            if (model->search().isEmpty() && model->searches()->count() > 0) can << QStringLiteral("open history search 1");
            if (!model->search().isEmpty() && model->count() > 0) can << QStringLiteral("select history result 1");
        }
        if (SelectedHistoryCopy(tabs_, historyPanel_))
            can << QStringLiteral("make the selected history result the base");
        if (history_ && history_->controller() == tab.controller()) {
            if (!history_->voiceStep(tab.id(), true).isEmpty()) can << QStringLiteral("undo that");
            if (!history_->voiceStep(tab.id(), false).isEmpty()) can << QStringLiteral("redo that");
        }
        if (tab.tas() && !tab.tas()->mapKey().isEmpty()) can << QStringLiteral("list every tas");
        can << QStringLiteral("show the history panel");
        return Answer(can.join(QStringLiteral("  ·  ")), {{QStringLiteral("examples"), can}});
    }
    case A::PassList: {
        const auto plan = PlanPasses(search, intent);
        if (!plan.error.isEmpty()) return Blocked(plan.error);
        return DescribePasses(plan, intent, tabs_.currentIndex() + 1);
    }
    case A::Tabs: {
        QStringList names;
        for (int i = 0; i < std::min(tabs_.count(), 16); ++i)
            names.append(QStringLiteral("%1: %2").arg(i + 1).arg(tabs_.tabAt(i)->name().left(64)));
        if (tabs_.count() > 16) names.append(QStringLiteral("…"));
        return Answer(QStringLiteral("%1 tabs · %2").arg(tabs_.count()).arg(names.join(QStringLiteral("  ·  "))),
                      {{QStringLiteral("count"), tabs_.count()}, {QStringLiteral("active"), tabs_.currentIndex() + 1}});
    }
    case A::Inputs: {
        const QString error = search.baseInputScriptError();
        const QString base = search.baseInputScript();
        const QString detail = !error.isEmpty() ? error.left(220)
                : base.isEmpty() ? QStringLiteral("No inputs yet.") : base.left(200);
        return Answer(QStringLiteral("Base r%1 · %2").arg(request.revision).arg(detail),
                      {{QStringLiteral("revision"), request.revision}, {QStringLiteral("valid"), error.isEmpty()}});
    }
    case A::StrategySettings:
        return InspectLocalStrategySettings(tabs_,
                {tab.id(), request.tas->id(), request.tas->mapKey(), request.run, request.setupRevision, request.revision},
                request.searchSerial);
    case A::CompareFirstPickup:
        return compareFirstPickup(std::move(request),intent,std::move(compare));
    case A::CurrentBest:
        return InspectLocalCurrentResult(tabs_,
                {tab.id(), request.tas->id(), request.tas->mapKey(), request.run, request.setupRevision,
                 request.searchSerial, request.revision});
    case A::Search: {
        const QString reason = search.canStart() || search.running() ? QString() : search.validationMessage().left(200);
        return Answer(QStringLiteral("%1 · %2 attempts · %3 · search end %4 ms · %5 %6")
                              .arg(SearchState(search), search.iterationCountExactText(), search.throughputText(),
                                   search.simulationHorizonMs(), search.evaluationTargetId(), reason).trimmed(),
                      {{QStringLiteral("state"), SearchState(search)}, {QStringLiteral("can_start"), search.canStart()},
                       {QStringLiteral("attempts"), search.iterationCountRawText()},
                       {QStringLiteral("horizon_ms"), search.simulationHorizonMs()}});
    }
    default:
        break;
    }

    if (action == A::Rewind || action == A::JumpBack) {
        // Like the hold-rewind button: allowed while driving, never guided
        // (its controls are the ones the drive is using). A drive goes on
        // from the earlier tick as a new attempt (resolveLiveSeek).
        if (!race.loaded() || race.tickCount() == 0) return Blocked(QStringLiteral("Open a map and select a run first."));
        if (race.rewinding()) return Blocked(QStringLiteral("Already rewinding."));
        const qint64 from = race.timeMs();
        const qint64 to = action==A::JumpBack ? race.previousJumpOrRewind() : std::max<qint64>(0, from - intent.integer);
        if (to == from) return Answer(QStringLiteral("Already at the start."));
        const bool wasPlaying = race.playing();
        race.pause();
        if(action==A::JumpBack) race.setTimeMs(to);
        else race.seekAndRemember(to);
        const bool moved = race.timeMs() == to;
        if (wasPlaying) race.play();
        if (!moved) return Result("changed", QStringLiteral("The race did not move back."));
        auto answer = Answer(QStringLiteral("Back %1 s to %2%3").arg((from - to) / 1000.0, 0, 'f', 2)
                                     .arg(race.timeText(), race.manualDriving() ? QStringLiteral(" · the drive goes on from here")
                                                                               : QString()),
                             {{QStringLiteral("time_ms"), static_cast<qlonglong>(to)}, {QStringLiteral("driving"), race.manualDriving()}});
        if(action==A::JumpBack)answer.insert(QStringLiteral("message"),QStringLiteral("Returned to %1").arg(race.timeText()));
        answer.insert(QStringLiteral("brief"), QStringLiteral("Back to %1 s").arg(to / 1000.0, 0, 'f', 2));
        return answer;
    }
    if (action == A::DriveStop) {
        if (!race.manualDriving()) return Answer(QStringLiteral("Not driving."));
        // Ending a drive is never guided: the controls it would point at are
        // the ones the drive is using.
        race.stopManualDrive();
        if (race.manualDriving()) return Result("changed", QStringLiteral("The drive did not stop."));
        return Answer(QStringLiteral("Drive stopped; it is kept as an attempt."));
    }
    if (action == A::DebugStop) {
        if (!race.simulationDebugger()->active()) return Answer(QStringLiteral("The simulation debugger is not open."));
        race.stopSimulationDebugger();
        if (race.simulationDebugger()->active()) return Result("changed", QStringLiteral("The debugger stayed open."));
        return Answer(QStringLiteral("Simulation debugger closed."));
    }
    if (race.manualDriving() || race.rewinding() || race.simulationDebugger()->active())
        return Blocked(QStringLiteral("Finish driving, rewinding or debugging before changing the view or search."));
    if (race.loading()) return Blocked(QStringLiteral("Wait for the map to finish loading."));
    if (action == A::HistorySelect) {
        auto *const model = tabs_.history();
        if (!model || !tab.tas() || model->mapKey() != tab.tas()->mapKey())
            return Blocked(QStringLiteral("History is not showing this map yet."));
        if (!model->prepareLocalListing())
            return Blocked(QStringLiteral("Wait for History to finish loading."));
        const bool group = intent.argument == QLatin1String("search");
        if (group != model->search().isEmpty())
            return Blocked(group ? QStringLiteral("Go back to the search list in History first.")
                                 : QStringLiteral("Open a History search first, e.g. ‘open history search 1’."));
        const int index = intent.integer - 1;
        const auto rowData = group ? model->searches()->get(index) : model->get(index);
        const auto key = rowData.value(QStringLiteral("key")).toString();
        if (key.isEmpty())
            return Blocked(QStringLiteral("There is no History row %1; ‘list saved results’ numbers them.").arg(intent.integer));
        if (!group && (!rowData.value(QStringLiteral("local")).toBool() || rowData.value(QStringLiteral("running")).toBool()))
            return Blocked(QStringLiteral("Choose a saved local result in History."));
        // The pointer flight can span a resort. Do not select whatever
        // replaced the row that we aimed at.
        if (guidePasses) {
            request.reviewed = key;
            return prepare(std::move(request), intent, {{QStringLiteral("row"), index}, {QStringLiteral("group"), group}});
        }
        if (request.guided && request.reviewed != key) return Stale();
        uiResult_.reset();
        emit uiAction(QStringLiteral("history.select"), {{QStringLiteral("row"), index}, {QStringLiteral("key"), key},
                                                         {QStringLiteral("group"), group}});
        const auto done = std::exchange(uiResult_, std::nullopt);
        if (done && !*done) return Blocked(QStringLiteral("That row could not be selected in History."));
        if (group) {
            const auto message = QStringLiteral("Opened History search #%1.")
                                     .arg(rowData.value(QStringLiteral("searchNumber")).toString());
            return done ? Answer(message) : Result("accepted", message);
        }
        const auto row = rowData;
        const auto text = QStringLiteral("Selected History #%1 · %2").arg(row.value(QStringLiteral("searchNumber")).toString(),
                                                                       row.value(QStringLiteral("resultCellUnit")).toString().left(40));
        return done ? Answer(text, {{QStringLiteral("key"), key}}) : Result("accepted", text);
    }
    if (action == A::InputJump) {
        if (!race.loaded() || race.tickCount() == 0) return Blocked(QStringLiteral("Open a map and select a run first."));
        const auto parsed = ParseInputScript(search.baseInputScript().toStdString());
        if (!parsed || parsed.commands.empty()) return Blocked(QStringLiteral("The base has no readable inputs."));
        std::vector<qint64> times;
        for (const auto &command : parsed.commands) times.push_back(command.userTimeMs);
        std::sort(times.begin(), times.end());
        times.erase(std::unique(times.begin(), times.end()), times.end());
        const qint64 now = race.timeMs();
        std::optional<qint64> to;
        if (intent.integer == 0) to = times.front();
        else if (intent.integer == 2) to = times.back();
        else if (intent.integer == 1) { const auto it = std::upper_bound(times.begin(), times.end(), now); if (it != times.end()) to = *it; }
        else { const auto it = std::lower_bound(times.begin(), times.end(), now); if (it != times.begin()) to = *std::prev(it); }
        if (!to) return Blocked(intent.integer == 1 ? QStringLiteral("No input after this tick.") : QStringLiteral("No input before this tick."));
        race.pause();
        race.seekAndRemember(*to);
        if (race.timeMs() != *to) return Result("changed", QStringLiteral("The shown run doesn't reach that input (%1 s).").arg(*to / 1000.0, 0, 'f', 2));
        QStringList here;
        for (const QString &line : search.baseInputScript().split(u'\n')) {
            const auto one = ParseInputScript(line.toStdString());
            if (!one || one.commands.empty()) continue;
            for (const auto &command : one.commands)
                if (command.userTimeMs == *to) { here << line.trimmed(); break; }
        }
        auto answer = Answer(QStringLiteral("%1 · %2").arg(race.timeText(), here.mid(0, 4).join(QStringLiteral(" · "))),
                             {{QStringLiteral("time_ms"), static_cast<qlonglong>(*to)}, {QStringLiteral("lines"), here}});
        answer.insert(QStringLiteral("brief"), QStringLiteral("%1 s · %2").arg(*to / 1000.0, 0, 'f', 2).arg(here.mid(0, 2).join(QStringLiteral(" · "))).left(72));
        return answer;
    }
    if (action == A::Trajectory) {
        const auto run = race.selectedRunId();
        if (run.isEmpty() || !race.hasTrajectoryForRun(run)) return Blocked(QStringLiteral("The shown run has no trajectory to draw."));
        const bool on = intent.integer != 0;
        if (race.trajectoryVisibleForRun(run) == on)
            return Answer(on ? QStringLiteral("The trajectory is already shown.") : QStringLiteral("The trajectory is already hidden."));
        race.setTrajectoryVisibleForRun(run, on);
        if (race.trajectoryVisibleForRun(run) != on) return Result("changed", QStringLiteral("The trajectory did not change."));
        return Answer(on ? QStringLiteral("Trajectory shown.") : QStringLiteral("Trajectory hidden."));
    }
    if (action == A::Whiteboard || action == A::DrawingsVisible) {
        auto *const board = race.whiteboard();
        if (!board) return Blocked(QStringLiteral("No whiteboard here."));
        const bool on = intent.integer != 0;
        if (action == A::Whiteboard) {
            if (board->active() == on) return Answer(on ? QStringLiteral("Already drawing.") : QStringLiteral("Not drawing."));
            board->setActive(on);
            if (board->active() != on) return Result("changed", QStringLiteral("The whiteboard did not change."));
            return Answer(on ? QStringLiteral("Drawing: use the mouse on the race view. Say ‘stop drawing’ when done.")
                             : QStringLiteral("Drawing stopped."));
        }
        const int boards = board->boardCount();
        if (boards == 0) return Answer(QStringLiteral("There are no placed drawings."));
        int changed = 0;
        for (int i = 0; i < boards; ++i) changed += board->setBoardVisible(i, on) ? 1 : 0;
        return Answer(QStringLiteral("%1 drawing(s) %2.").arg(boards).arg(on ? QStringLiteral("shown") : QStringLiteral("hidden")),
                      {{QStringLiteral("boards"), boards}, {QStringLiteral("changed"), changed}});
    }
    if (action == A::TimeUnit) {
        auto &display = DurationDisplay::Instance();
        if (display.unit() == intent.argument) return Answer(QStringLiteral("Times already show in %1.").arg(intent.argument));
        display.setUnit(intent.argument);
        if (display.unit() != intent.argument) return Result("changed", QStringLiteral("The time unit did not change."));
        return Answer(QStringLiteral("Times now show in %1.").arg(intent.argument), {{QStringLiteral("unit"), intent.argument}});
    }
    if (action == A::TogglePreference) {
        auto &preferences = AppPreferences::Instance();
        const QByteArray key = intent.argument.toLatin1();
        const QVariant now = preferences.property(key.constData());
        if (!now.isValid()) return Blocked(QStringLiteral("No such setting."));
        const bool on = intent.integer != 0;
        static const QHash<QString, QString> names{{QStringLiteral("ecoMode"), QStringLiteral("Eco mode")},
            {QStringLiteral("checkpointNumbers"), QStringLiteral("Checkpoint numbers")},
            {QStringLiteral("tabGhosts"), QStringLiteral("Other tabs' cars")},
            {QStringLiteral("drawTargetsThroughBlocks"), QStringLiteral("Targets through blocks")},
            {QStringLiteral("viewerVisible"), QStringLiteral("Race view")}};
        const auto name = names.value(intent.argument, intent.argument);
        if (now.toBool() == on) return Answer(QStringLiteral("%1 already %2.").arg(name, on ? QStringLiteral("on") : QStringLiteral("off")));
        preferences.setProperty(key.constData(), on);
        if (preferences.property(key.constData()).toBool() != on)
            return Result("changed", QStringLiteral("%1 did not change.").arg(name));
        return Answer(QStringLiteral("%1 %2.").arg(name, on ? QStringLiteral("on") : QStringLiteral("off")));
    }
    if (action == A::CueMode) {
        // Not guided: it changes how guidance itself is shown.
        const char *const names[]{"Guided cursor", "Still highlights", "Cues off"};
        if (intent.integer < 0 || intent.integer >= int(std::size(names)))
            return Blocked(QStringLiteral("There is no such cue setting. Nothing changed."));
        uiResult_.reset();
        emit uiAction(QStringLiteral("settings.cue_mode"), {{QStringLiteral("mode"), intent.integer}});
        const auto done = std::exchange(uiResult_, std::nullopt);
        if (done && !*done) return Blocked(QStringLiteral("The cue setting did not change."));
        return done ? Answer(QStringLiteral("%1.").arg(QLatin1String(names[intent.integer])))
                    : Result("accepted", QStringLiteral("%1 requested.").arg(QLatin1String(names[intent.integer])));
    }
    if (action == A::VideoExport) {
        if (!race.loaded() || race.tickCount() == 0) return Blocked(QStringLiteral("Load a run first."));
        if (guidePasses) return prepare(std::move(request), intent, {});
        uiResult_.reset();
        emit uiAction(QStringLiteral("results.video_export"), {});
        const auto done = std::exchange(uiResult_, std::nullopt);
        if (done && !*done) return Blocked(QStringLiteral("Video export isn't available in this build."));
        return Result("accepted", QStringLiteral("Video export opened: choose the file and settings there."));
    }
    if (action == A::ShowPanel || action == A::HidePanel || action == A::HideAllPanels) {
        if (guidePasses) return prepare(std::move(request), intent, {});
        uiResult_.reset();
        emit uiAction(QString::fromLatin1(LocalActionId(action)),
                      {{QStringLiteral("panel"), intent.argument}, {QStringLiteral("hide"), intent.integer != 0}});
        const auto done = std::exchange(uiResult_, std::nullopt);
        if (done && !*done) return Blocked(QStringLiteral("That panel isn't available here."));
        const auto text = action == A::HideAllPanels ? (intent.integer ? QStringLiteral("Panels hidden.") : QStringLiteral("Panels shown."))
                        : QStringLiteral("%1 panel %2.").arg(PanelWords(intent.argument), action == A::ShowPanel ? QStringLiteral("shown")
                                                                                                    : QStringLiteral("closed"));
        return done ? Answer(text) : Result("accepted", text);
    }
    if (action == A::TabByName) {
        int found = -1, matches = 0;
        const auto wanted = OptionKey(intent.argument).remove(u' ');
        for (int i = 0; i < tabs_.count(); ++i)
            if (OptionKey(tabs_.tabAt(i)->name()).remove(u' ') == wanted) { found = i; ++matches; }
        if (matches != 1)
            return Blocked(matches ? QStringLiteral("Several tabs are named that; say its number.")
                                   : QStringLiteral("No tab named “%1”. Say ‘list tabs’.").arg(intent.argument.left(40)));
        if (found == tabs_.currentIndex()) return Answer(QStringLiteral("That tab is already shown."));
        if (guidePasses) return prepare(std::move(request), intent, {{QStringLiteral("target"), found}});
        tabs_.setCurrentIndex(found);
        return Answer(QStringLiteral("Tab %1: %2").arg(tabs_.currentIndex() + 1).arg(tabs_.current()->name()),
                      {{QStringLiteral("active"), tabs_.currentIndex() + 1}});
    }
    if (action == A::TabNew || action == A::TabDuplicate) {
        if (tabs_.count() >= 64) return Blocked(QStringLiteral("Too many tabs open."));
        if (guidePasses) return prepare(std::move(request), intent, {});
        const int before = tabs_.count();
        const int index = action == A::TabNew ? tabs_.newTab() : tabs_.duplicateTab(tabs_.currentIndex());
        if (tabs_.count() != before + 1 || index < 0) return Result("changed", QStringLiteral("No tab was opened."));
        return Answer(QStringLiteral("Tab %1: %2").arg(tabs_.currentIndex() + 1).arg(tabs_.current()->name()),
                      {{QStringLiteral("active"), tabs_.currentIndex() + 1}, {QStringLiteral("count"), tabs_.count()}});
    }
    if (action == A::JumpTab || action == A::NextTab || action == A::PreviousTab) {
        const int to = action == A::JumpTab ? intent.integer - 1
                     : (tabs_.currentIndex() + tabs_.count() + (action == A::NextTab ? 1 : -1)) % tabs_.count();
        if (!tabs_.tabAt(to)) return Blocked(QStringLiteral("There is no such tab."));
        if (guidePasses) return prepare(std::move(request), intent, {{QStringLiteral("target"), to}});
        if (action == A::JumpTab) {
            if (!tabs_.tabAt(intent.integer - 1)) return Blocked(QStringLiteral("There is no such tab."));
            tabs_.setCurrentIndex(intent.integer - 1);
        } else if (action == A::NextTab) {
            tabs_.nextTab();
        } else {
            tabs_.previousTab();
        }
        return Answer(QStringLiteral("Tab %1: %2").arg(tabs_.currentIndex() + 1).arg(tabs_.current()->name()),
                      {{QStringLiteral("active"), tabs_.currentIndex() + 1}});
    }

    if (LocalActionEffect(action) == LocalEffect::View) {
        if (request.run != race.selectedRunId()) return Stale();
        if (action == A::Seek && intent.replayChoice) {
            if (!offered || !offered->replaySelection || offered->age.hasExpired(16000) ||
                !scopedView(*offered) || offered->tab != request.tab || offered->run != request.run)
                return Blocked(QStringLiteral("No pending checkpoint choice."));
            const auto &bound = *offered->replaySelection;
            const auto &choices = bound.candidates;
            const int position = *intent.replayChoice;
            if (position < 0 || (position == 0 && bound.matchCount != choices.size()) ||
                choices.empty() || (position > 0 && static_cast<std::size_t>(position) > choices.size()))
                return Blocked(QStringLiteral("That pickup was not offered. Name the checkpoint position."));
            const auto &pick = choices.at(position == 0 ? choices.size()-1 : static_cast<std::size_t>(position-1));
            const auto selection = RevalidateReplayEvent(bound, race.localReplayEventSnapshot(), pick.ordinal);
            if (selection.status != ReplayEventStatus::Unique)
                return offered->openedReplay
                    ? CopyNotMoved(offered->openedReplay->receipt,QStringLiteral("The copied replay changed before choosing a pickup."))
                    : Stale();
            if (offered->openedReplay) {
                request.openedReplay=offered->openedReplay;
                return continueOpenedReplay(std::move(request),bound.reference,guidePasses,selection);
            }
            auto navigation = intent;
            navigation.replayChoice.reset();
            navigation.replayEvent = bound.reference;
            navigation.replayFollowup = offered->replayFollowup;
            request.replaySelection = selection;
            return dispatch(std::move(request), navigation, confirmed, guidePasses);
        }
        if (action == A::Seek && intent.replayEvent) {
            if (!scopedView(request)) return Stale();
            if (!race.loaded() || !race.tickCount()) return Blocked(QStringLiteral("Open a replay first."));
            auto snapshot = race.localReplayEventSnapshot();
            const bool orderedPlayback=intent.replayFollowup==LocalReplayFollowup::PlayFromResolvedEvent;
            if (orderedPlayback && !request.replaySelection) {
                const auto original=request.setup.value(kWindowOrigin).value<LocalPassWindowOrigin>();
                if (original.replay!=snapshot.identity) return Stale();
                snapshot.currentMs=original.playheadMs;  // "next" at utterance start
            }
            const auto resolved = request.replaySelection
                    ? RevalidateReplayEvent(*request.replaySelection, snapshot)
                    : ResolveReplayEvent(*intent.replayEvent, snapshot);
            switch (resolved.status) {
            case ReplayEventStatus::Stale:
                return Stale();
            case ReplayEventStatus::Ambiguous: {
                const auto brief = resolved.matchCount == 2
                        ? QStringLiteral("Which pickup? Say ‘first one’ or ‘second one’.")
                        : QStringLiteral("Which pickup? Say ‘first one’ or name it.");
                QVariantList choices;
                for (const auto &value : resolved.candidates)
                    choices.append(QVariantMap{{QStringLiteral("checkpoint"), value.index},
                                               {QStringLiteral("pickup"), QString::number(value.ordinal)},
                                               {QStringLiteral("time_ms"), value.timeMs}});
                request.replaySelection = resolved;
                request.replayFollowup = intent.replayFollowup;
                request.age.restart();
                replayChoice_ = std::move(request);
                return Result("clarify", brief, {{QStringLiteral("matches"), QString::number(resolved.matchCount)},
                                                 {QStringLiteral("choices"), choices}});
            }
            case ReplayEventStatus::Missing:
                return Blocked(intent.replayEvent->kind == ReplayEventKind::Finish
                    ? QStringLiteral("This run has no recorded finish.")
                    : QStringLiteral("No matching checkpoint pickup on this run."));
            case ReplayEventStatus::Invalid:
                if (resolved.issue == ReplayEventIssue::OutsideRun ||
                    resolved.issue == ReplayEventIssue::UnalignedOffset)
                    return Blocked(QStringLiteral("That offset is outside the replay or not on a 10 ms tick."));
                return Blocked(QStringLiteral("This run is not ready to locate that event."));
            case ReplayEventStatus::Unique:
                if (!resolved.timeMs || resolved.tickMs <= 0) return Stale();
                break;
            }
            if (orderedPlayback) {
                // Bare Play would wrap to tick zero at the last frame. That
                // would contradict "from there", so refuse or clarify first.
                if (*resolved.timeMs>=snapshot.durationMs)
                    return Blocked(QStringLiteral("There is no playback after that point. Try just before it."));
                const auto live=observeReplaySequence(request);
                request.replaySequence=LocalPlanLedger::SeekThenPlay(live,resolved);
                if (!request.replaySequence) return Stale();
                if (guidePasses)
                    return prepare(std::move(request),intent,
                        {{QStringLiteral("time_ms"),*resolved.timeMs}, {QStringLiteral("followup_play"),true}});
                if (!seekReplaySequence(request)) return Stale();
                return playReplaySequence(request);
            }
            if (guidePasses) {
                request.replaySelection = resolved;
                return prepare(std::move(request), intent,
                    {{QStringLiteral("time_ms"), *resolved.timeMs},
                     {QStringLiteral("event_ms"), resolved.sourceTimeMs.value_or(*resolved.timeMs)}});
            }
            // Revalidated against the live replay and original relative
            // anchor, on the same thread, just before moving the playhead.
            race.pause();
            race.seekAndRemember(*resolved.timeMs);
            auto answer = CurrentClock(race);
            auto data = answer.value(QStringLiteral("data")).toMap();
            if (resolved.sourceTimeMs)
                data.insert(QStringLiteral("event_ms"), *resolved.sourceTimeMs);
            if (resolved.exactFinishTimeMs)
                data.insert(QStringLiteral("recorded_finish_ms"), *resolved.exactFinishTimeMs);
            answer.insert(QStringLiteral("data"), data);
            return answer;
        }
        if (action == A::HistoryShareRun || action == A::HistoryCopyInputs) {
            const auto row = SelectedHistoryRow(tabs_, historyPanel_);
            if (!row) return Blocked(QStringLiteral("Select a completed History result of this TAS first."));
            if (guidePasses) return prepare(std::move(request), intent, {});
            if (action == A::HistoryCopyInputs) {
                auto *const clipboard = QGuiApplication::clipboard();
                if (!clipboard) return Blocked(QStringLiteral("No clipboard here."));
                const auto inputs = row->value(QStringLiteral("inputs")).toString();
                clipboard->setText(inputs);
                if (clipboard->text() != inputs) return Result("changed", QStringLiteral("The clipboard did not take the inputs."));
                return Answer(QStringLiteral("Copied History #%1's inputs (%2 lines).")
                                      .arg(row->value(QStringLiteral("searchNumber")).toString()).arg(inputs.count(u'\n') + 1));
            }
            auto *const codes = qobject_cast<ShareCodes *>(tabs_.shareCodes());
            if (!codes || codes->copyRunCodeOfHistory(row->value(QStringLiteral("session")).toString(),
                                                      row->value(QStringLiteral("restart")).toLongLong()) < 0)
                return Blocked(QStringLiteral("There is nothing to make a run code from."));
            return Result("accepted", QStringLiteral("Making History #%1's run code; it goes to the clipboard when ready.")
                                              .arg(row->value(QStringLiteral("searchNumber")).toString()));
        }
        if (action == A::CopyRunCode || action == A::CopySettingsCode) {
            auto *const codes = qobject_cast<ShareCodes *>(tabs_.shareCodes());
            if (!codes) return Blocked(QStringLiteral("Share codes are not available here."));
            if (action == A::CopyRunCode && search.bestInputsText().trimmed().isEmpty())
                return Blocked(QStringLiteral("There is no current best to share."));
            if (guidePasses) return prepare(std::move(request), intent, {});
            if (action == A::CopySettingsCode) {
                if (!codes->copySettingsCodeOfTab(tabs_.currentIndex()))
                    return Result("changed", QStringLiteral("The settings code was not copied."));
                return Answer(QStringLiteral("Settings code copied."));
            }
            if (codes->copyRunCodeOfBest(tabs_.currentIndex()) < 0)
                return Blocked(QStringLiteral("There is nothing to make a run code from."));
            return Result("accepted", QStringLiteral("Making the run code; it goes to the clipboard when ready."));
        }
        if (action == A::DebugStart) {
            if (!race.loaded() || race.loading()) return Blocked(QStringLiteral("Load a map first."));
            if (search.running()) return Blocked(QStringLiteral("Stop the search before debugging."));
            if (guidePasses) return prepare(std::move(request), intent, {});
            if (!race.startSimulationDebugger() || !race.simulationDebugger()->active())
                return Result("changed", race.statusText().isEmpty() ? QStringLiteral("The debugger did not start.")
                                                                      : race.statusText().left(200));
            return Answer(QStringLiteral("Simulation debugger open at %1.").arg(race.timeText()));
        }
        if (action == A::DriveStart) {
            if (!race.loaded() || race.loading()) return Blocked(QStringLiteral("Load a map first."));
            if (search.running()) return Blocked(QStringLiteral("Stop the search before driving."));
            if (guidePasses) return prepare(std::move(request), intent, {});
            race.startManualDrive();
            if (!race.manualDriving()) return Result("changed", race.statusText().left(200));
            return Answer(QStringLiteral("Driving from %1. Say ‘stop driving’ to end.").arg(race.timeText()));
        }
        if (action == A::ComparisonPicker || action == A::PacksPicker || action == A::ResultsPicker) {
            if (search.running() || search.extractingReplayInputs())
                return Blocked(QStringLiteral("Stop the search first."));
            // As the Preferences button: no other tab may be searching either.
            if (action == A::ResultsPicker && tabs_.searchingCount() > 0)
                return Blocked(QStringLiteral("Stop every search before changing where results are saved."));
            if (action == A::ComparisonPicker && (!race.loaded() || race.comparisonLoading()))
                return Blocked(QStringLiteral("Load a map first, and wait for any comparison car to finish loading."));
            if (guidePasses) return prepare(std::move(request), intent, {});
            // A blocking system dialog: opened after this command has returned.
            QMetaObject::invokeMethod(this, [this, id = QString::fromLatin1(LocalActionId(action))] { emit uiAction(id, {}); },
                                      Qt::QueuedConnection);
            return Result("accepted", action == A::PacksPicker ? QStringLiteral("Choose the packs folder in the dialog.")
                                    : action == A::ResultsPicker ? QStringLiteral("Choose the results folder in the dialog.")
                                                                 : QStringLiteral("Choose the replay to compare in the dialog."));
        }
        if (action == A::RemoveComparison) {
            if (race.comparisonName().isEmpty()) return Answer(QStringLiteral("There is no comparison car."));
            if (guidePasses) return prepare(std::move(request), intent, {});
            const auto name = race.comparisonName();
            race.removeComparison();
            if (!race.comparisonName().isEmpty()) return Result("changed", QStringLiteral("The comparison car stayed."));
            return Answer(QStringLiteral("Removed the comparison car (%1).").arg(name.left(60)));
        }
        if (action == A::Camera) {
            if (!race.carCameras().contains(intent.integer))
                return Blocked(QStringLiteral("This car has no such camera. Load a run first."));
            if (guidePasses) return prepare(std::move(request), intent, {{QStringLiteral("preset"), intent.integer}});
            race.setCameraPreset(intent.integer);
            if (race.cameraPreset() != intent.integer) return Result("changed", QStringLiteral("The camera did not change."));
            emit uiAction(QStringLiteral("viewer.camera"), {{QStringLiteral("preset"), intent.integer}});
            const char *const names[]{"", "Far", "Near", "Internal"};
            return Answer(QStringLiteral("%1 camera.").arg(QLatin1String(names[intent.integer])),
                          {{QStringLiteral("preset"), intent.integer}});
        }
        if (action == A::OpenPicker) {
            if (search.running() || search.extractingReplayInputs())
                return Blocked(QStringLiteral("Stop the search before opening another map or replay."));
            if (guidePasses) return prepare(std::move(request), intent, {});
            // The system file dialog blocks in a nested event loop: open it
            // after this command has returned, as a menu click would.
            QMetaObject::invokeMethod(this, [this] { emit uiAction(QStringLiteral("replay.open_picker"), {}); },
                                      Qt::QueuedConnection);
            return Result("accepted", QStringLiteral("Choose the map or replay in the file dialog."));
        }
        if (action == A::PreviewAttempts) {
            auto *const preview = tabs_.attemptPreview();
            if (!preview) return Blocked(QStringLiteral("No attempt preview here."));
            const bool on = intent.integer != 0;
            if (preview->property("enabled").toBool() == on)
                return Answer(QStringLiteral("Attempt preview is already %1.").arg(on ? QStringLiteral("on") : QStringLiteral("off")));
            if (guidePasses) return prepare(std::move(request), intent, {{QStringLiteral("on"), on}});
            preview->setProperty("enabled", on);
            if (preview->property("enabled").toBool() != on) return Result("changed", QStringLiteral("The preview did not change."));
            return Answer(on ? QStringLiteral("Attempt preview on. Say ‘show attempt preview’.") : QStringLiteral("Attempt preview off."));
        }
        if (action == A::CopyBest) {
            const auto best = search.bestInputsText();
            if (best.trimmed().isEmpty()) return Blocked(QStringLiteral("There is no current best to copy."));
            if (guidePasses) return prepare(std::move(request), intent, {{QStringLiteral("lines"), best.count(u'\n') + 1}});
            auto *const clipboard = QGuiApplication::clipboard();
            if (!clipboard) return Blocked(QStringLiteral("No clipboard here."));
            clipboard->setText(best);
            if (clipboard->text() != best) return Result("changed", QStringLiteral("The clipboard did not take the inputs."));
            return Answer(QStringLiteral("Copied the current best (%1 lines).").arg(best.count(u'\n') + 1),
                          {{QStringLiteral("lines"), best.count(u'\n') + 1}});
        }
        if (action == A::SelectRun) {
            const auto runs = race.runOptions();
            QStringList names;
            std::optional<QVariantMap> found;
            const auto wanted = OptionKey(intent.argument);
            bool several = false;
            for (const auto &value : runs) {
                const auto row = value.toMap();
                names.append(row.value(QStringLiteral("name")).toString());
                if (OptionKey(row.value(QStringLiteral("name")).toString()) == wanted ||
                    OptionKey(row.value(QStringLiteral("id")).toString()) == wanted) {
                    several = several || found.has_value();
                    found = row;
                }
            }
            if (!found || several)
                return Blocked(QStringLiteral("No single run named “%1”. Runs: %2.")
                                       .arg(intent.argument.left(40), names.join(QStringLiteral(", "))));
            const auto id = found->value(QStringLiteral("id")).toString();
            if (id == race.selectedRunId())
                return Answer(QStringLiteral("%1 is already shown.").arg(found->value(QStringLiteral("name")).toString()));
            if (guidePasses) return prepare(std::move(request), intent, {{QStringLiteral("run"), id}});
            race.setSelectedRunId(id);
            if (race.selectedRunId() != id) return Result("changed", QStringLiteral("The run did not change. Check the run list."));
            return Answer(QStringLiteral("Showing %1.").arg(found->value(QStringLiteral("name")).toString()),
                          {{QStringLiteral("run"), id}});
        }
        if (guidePasses) {
            if (!(action == A::Speed || action == A::Faster || action == A::Slower) &&
                (!race.loaded() || !race.tickCount()))
                return Blocked(QStringLiteral("Open a replay first."));
            return prepare(std::move(request), intent, {{QStringLiteral("step"), intent.integer}});
        }
        if (action == A::Speed || action == A::Slower || action == A::Faster) {
            if (action == A::Speed) race.setPlaybackSpeed(intent.rate);
            if (action == A::Slower) race.slower();
            if (action == A::Faster) race.faster();
            return Answer(QStringLiteral("Playback speed: %1x").arg(race.playbackSpeed()),
                          {{QStringLiteral("speed"), race.playbackSpeed()}});
        }
        if (!race.loaded() || race.tickCount() == 0) return CurrentClock(race);
        switch (action) {
        case A::Play:
            race.play();
            if (!race.playing()) return Blocked(QStringLiteral("This run cannot play yet."));
            break;
        case A::Pause: race.pause(); break;
        case A::Seek: {
            const QString error = race.goTo(intent.argument);
            if (!error.isEmpty()) return Result("invalid", error);
            race.pause();  // do not jump back to the old playback clock on the next timer tick
            break;
        }
        case A::Step: race.stepTick(intent.integer); break;
        default: return Result("invalid", QStringLiteral("Unrecognized viewer command."));
        }
        return CurrentClock(race);
    }

    if (action == A::UndoVoiceEdit || action == A::RedoVoiceEdit) {
        const bool undo = action == A::UndoVoiceEdit;
        if (!history_ || history_->controller() != &search || history_->restoring() ||
            history_->gestureDepth() || search.running())
            return Blocked(QStringLiteral("Finish the current action before changing history."));
        // A pending human change is a real boundary, even before its settle timer.
        history_->flush();
        if (undo ? !history_->canUndo() : !history_->canRedo())
            return Blocked(undo ? QStringLiteral("No voice edit to undo.") : QStringLiteral("No voice edit to redo."));
        const auto command = history_->voiceStep(tab.id(), undo);
        if (command.isEmpty())
            return Blocked(undo ? QStringLiteral("That is not a voice edit for this tab. Use Edit > Undo.")
                                : QStringLiteral("That is not a voice edit for this tab. Use Edit > Redo."));
        if (!(undo ? history_->undo() : history_->redo()))
            return Result("changed", QStringLiteral("The edit history did not change. Check the app."));
        return Answer(undo ? QStringLiteral("Undone: %1. Say ‘redo that’ to put it back.").arg(command)
                           : QStringLiteral("Redone: %1.").arg(command),
                      {{QStringLiteral("command"), command}});
    }
    if (action == A::OpenHistoryCopy) return openHistoryCopy(std::move(request),intent,guidePasses);
    if (action == A::OpenFirstRun) return openFirstRun(std::move(request),intent,guidePasses);

    // Persistent edits and compute jobs always require a separate manual
    // confirmation. Re-evaluate the exact same preconditions on confirmation.
    const bool currentAlert = action == A::AttemptAlert || action == A::RemoveAttemptAlert;
    if (action != A::Stop && action != A::CancelEvaluation && !currentAlert && (search.running() || search.stopping() ||
                             search.extractingReplayInputs() || search.evaluatingBase()))
        return Blocked(QStringLiteral("This tab is busy. Wait for its current task to finish."));
    if (request.setupRevision != tab.setup()->revision()) return Stale();
    if (action == A::BuildOnBest) return editBuildOnBest(std::move(request), intent, guidePasses);
    if (action == A::PassUndo) {
        // Never translate this into a generic Ctrl+Z. An intervening human
        // change invalidates this exact operation, even if the rows look equal.
        if (!undo_ || undo_->tab != &tab || undo_->revision != tab.setup()->revision() ||
            undo_->searchSerial != search.searchSerial() || !history_ || history_->controller() != &search ||
            !history_->canUndo() || history_->restoring() || history_->gestureDepth())
            return Blocked(QStringLiteral("No current pass edit to undo. Other edits were left alone."));
        const auto edit = *undo_;
        if (guidePasses)
            return prepare(std::move(request), intent, {{QStringLiteral("passes"), edit.affected},
                {QStringLiteral("restore_windows"), !edit.affected.isEmpty() &&
                    edit.affected.first().toMap().contains(QStringLiteral("window"))},
                {QStringLiteral("planned"), edit.affected.size()}}, edit.affected);
        if (!history_->undo() || search.modifierPasses() != edit.before)
            return Result("changed", QStringLiteral("Check Passes: the previous setup could not be verified."));
        return Answer(QStringLiteral("Restored %1 pass(es) in tab %2.").arg(edit.affected.size())
                              .arg(tabs_.currentIndex() + 1),
                      {{QStringLiteral("passes"), edit.affected}, {QStringLiteral("changed"), edit.affected.size()}});
    }
    if (action == A::PassWindow) {
        using Clock = LocalPassWindowStatus;
        if (!scopedView(request) || !intent.passWindow) return Stale();
        auto snapshot = race.localReplayEventSnapshot();
        // An open end ("passes from 8 s") means the finish. On a run that does not reach it, the window ends at
        // the search end instead (the run's end if that comes first), and the reply says so. Bound once here:
        // the guided finish and a card's confirm dispatch this same plan again.
        LocalIntent windowIntent = intent;
        if (const auto &asked = *intent.passWindow;
            asked.endEvent && asked.endEvent->kind == ReplayEventKind::Finish && asked.endEvent->offsetMs == 0 &&
            snapshot.tickMs > 0) {
            auto atOrigin = snapshot;
            atOrigin.currentMs = request.setup.value(kWindowOrigin).value<LocalPassWindowOrigin>().playheadMs;
            if (ResolveReplayEvent(*asked.endEvent, atOrigin).issue == ReplayEventIssue::NoFinish) {
                // The search end: a run in progress often stops before it (its inputs end early); the run's end
                // only when the search end is unknown.
                bool known = false;
                const qint64 searchEnd = search.simulationHorizonMs().toLongLong(&known);
                qint64 end = known && searchEnd > 0 ? searchEnd : snapshot.durationMs;
                end -= end % snapshot.tickMs;
                auto open = asked;
                open.endEvent.reset();
                open.endMs = end;
                windowIntent.passWindow = std::make_shared<const LocalPassWindowPlan>(std::move(open));
            }
        }
        const auto &plan = *windowIntent.passWindow;
        const auto origin = request.setup.value(kWindowOrigin).value<LocalPassWindowOrigin>();
        if (origin.replay.runId.isEmpty())
            return Blocked(QStringLiteral("Load and select a replay before setting a checkpoint window."));
        if (origin.replay != snapshot.identity) return Stale();
        const auto before = search.modifierPasses();
        const auto stored = request.setup.value(kWindowReceipt);
        const auto previous = stored.value<LocalPassWindowReceipt>();
        if (stored.isValid() && previous.originalRows != before) return Stale();
        snapshot.currentMs = origin.playheadMs;
        const auto clocks = BindLocalPassWindowRange(plan, snapshot, stored.isValid() ? &previous.clocks : nullptr);
        if (clocks.status == Clock::Stale) return Stale();
        if (clocks.status == Clock::Ambiguous)
            return Result("clarify", QStringLiteral("Which checkpoint? Specify first, next, last, or its number."));
        if (clocks.status == Clock::Missing)
            return Blocked(QStringLiteral("That event is not available in the selected replay."));
        if (clocks.status == Clock::Invalid && plan.endMs && !plan.startEvent && plan.startMs >= *plan.endMs) {
            // The open end fell back to the search (or run) end, and the start is not before it.
            bool known = false;
            const qint64 searchEnd = search.simulationHorizonMs().toLongLong(&known);
            const bool atSearchEnd = known && searchEnd == *plan.endMs;
            return Blocked(QStringLiteral("%1 s is the end of %2, so there is no time left after it. %3")
                                   .arg(QString::number(static_cast<double>(*plan.endMs) / 1000., 'g', 6),
                                        atSearchEnd ? QStringLiteral("the search") : QStringLiteral("this run"),
                                        atSearchEnd ? QStringLiteral("Extend the search or pick an earlier start.")
                                                    : QStringLiteral("Pick an earlier start.")));
        }
        if (clocks.status != Clock::Ready || clocks.to > std::numeric_limits<int>::max())
            return Blocked(QStringLiteral("The requested window does not fit on the replay’s 10 ms clock."));
        const auto destination = LocalWindowDestination(plan, clocks);
        const auto from = static_cast<int>(clocks.from);
        const auto query = plan.subset();
        std::optional<PreparedLocalPassSubset> subset;
        std::optional<QList<int>> ordinals;
        if (plan.capability) {
            const auto passes = ReadActiveLocalPassSnapshot(tabs_);
            if (!passes || (stored.isValid() && !previous.subset)) return Stale();
            const auto targets = previous.subset ? RevalidateLocalPassSubset(*passes, query, *previous.subset)
                                                 : PlanLocalPassSubset(*passes, query);
            if (targets.status == LocalPassSubsetStatus::Stale) return Stale();
            // Our only exclusion is first in capability order. A Missing
            // first match here means an empty collection, not a wider edit.
            if (targets.status == LocalPassSubsetStatus::Empty ||
                (plan.preserveFirstMatch && targets.status == LocalPassSubsetStatus::Missing)) {
                auto reply = Answer(QStringLiteral("No matching pass windows to change."));
                reply.insert(QStringLiteral("brief"), reply.value(QStringLiteral("message")));
                return reply;
            }
            if (!targets.prepared) return Blocked(targets.detail);
            subset = targets.prepared;
            ordinals.emplace();
            for (const auto &row : subset->targets) ordinals->append(row.setupOrdinal);
        }
        QString problem;
        const auto rows = search.previewLocalPassWindows(from, clocks.to, problem, ordinals);
        if (!rows) return Blocked(problem);
        QVariantMap data{{QStringLiteral("passes"), *rows},
                         {QStringLiteral("min_ms"), clocks.from},
                         {QStringLiteral("checkpoint_ms"), clocks.to}};
        if (subset) data.insert(QStringLiteral("excluded"), subset->excluded);
        if (destination) data.insert(QStringLiteral("navigate_ms"), *destination);
        if (rows->isEmpty()) {
            bool any = false;
            for (int i = 0; i < before.size(); ++i) {
                if (ordinals && !ordinals->contains(i + 1)) continue;
                if (before.at(i).toMap().value(QStringLiteral("enabled"), true).toBool()) { any = true; break; }
            }
            // An already-satisfied first action can permit its dependent
            // seek. An absent selection cannot silently become seek-only.
            if (!any || !destination) {
                auto reply = Answer(any ? QStringLiteral("Pass windows already set.") :
                                    QStringLiteral("No matching enabled passes."), data);
                reply.insert(QStringLiteral("brief"), reply.value(QStringLiteral("message")));
                return reply;
            }
        }
        const QPointer<EditHistory> history = history_;
        if (!history || history->controller() != &search || history->viewer() != &race ||
            history->gestureDepth() != ownedGesture_ || history->restoring())
            return Blocked(QStringLiteral("Finish the current edit before setting pass windows."));
        if (guidePasses) {
            request.setup.insert(kWindowReceipt, QVariant::fromValue(LocalPassWindowReceipt{clocks, subset, before}));
            data.insert(QStringLiteral("planned"), rows->size());
            return prepare(std::move(request), windowIntent, data, *rows);
        }
        const QPointer<SearchController> controller(&search);
        const QPointer<forevertas::viewer::RaceViewerController> viewer(&race);
        QVariantList expectedAfter = before;
        for (const auto &item : *rows) {
            const int index = item.toMap().value(QStringLiteral("number")).toInt() - 1;
            if (index < 0 || index >= expectedAfter.size()) return Stale();
            auto row = expectedAfter.at(index).toMap();
            auto options = row.value(QStringLiteral("settings")).toMap();
            options.insert(QStringLiteral("minTimeMs"), QString::number(from));
            options.insert(QStringLiteral("maxTimeMs"), QString::number(clocks.to));
            options.insert(QStringLiteral("maxTimeMode"), QStringLiteral("fixed"));
            row.insert(QStringLiteral("settings"), options);
            expectedAfter[index] = row;
        }
        if (!rows->isEmpty()) history->beginGesture();
        std::optional<QVariantList> changed;
        if (history && controller && viewer && scopedView(request) && history->controller() == controller &&
            history->viewer() == viewer &&
            BindLocalPassWindowRange(plan, viewer->localReplayEventSnapshot(), &clocks).status == Clock::Ready) {
            const auto exactSubset = [&] {
                if (!subset) return true;
                const auto passes = ReadActiveLocalPassSnapshot(tabs_);
                return passes && RevalidateLocalPassSubset(*passes, query, *subset).prepared.has_value();
            };
            if (exactSubset()) changed = rows->isEmpty() ? std::optional<QVariantList>(QVariantList{})
                                : controller->applyLocalPassWindows(before, from, clocks.to, problem, ordinals);
        }
        const auto intendedRevision = request.setupRevision + (rows->isEmpty() ? 0 : 1);
        const auto ownsWrite = [&] {
            return request.tab && request.tas && controller && request.tab->controller() == controller &&
                   request.tab->tas() == request.tas && request.tas->baseRevision() == request.revision &&
                   request.tas->scenarioPath() == request.map && controller->searchSerial() == request.searchSerial &&
                   request.tab->setup()->revision() == intendedRevision &&
                   controller->modifierPasses() == expectedAfter && !controller->running() && !controller->stopping() &&
                   !controller->evaluatingBase() && !controller->extractingReplayInputs();
        };
        bool moved = false;
        if (changed && destination) {
            const auto sameRun = [&] {
                if (!viewer || !request.tab || request.tab->viewer() != viewer || viewer->loading() ||
                    viewer->manualDriving() || viewer->rewinding() || viewer->simulationDebugger()->active())
                    return false;
                const auto live = viewer->localReplayEventSnapshot();
                return live.identity == origin.replay &&
                       BindLocalPassWindowRange(plan, live, &clocks).status == Clock::Ready;
            };
            const auto canMove = [&] {
                return valid(request) && ownsWrite() && (!blocked_ || !blocked_()) && sameRun();
            };
            if (canMove() && *changed == *rows) {
                const auto priorMs = viewer->timeMs();
                const bool wasPlaying = viewer->playing();
                viewer->pause();
                const bool requestedSeek = canMove() && !viewer->playing();
                if (requestedSeek) viewer->setCurrentTick(*destination / snapshot.tickMs);
                moved = requestedSeek && canMove() && !viewer->playing() && viewer->timeMs() == *destination;
                // Do not rewind a different run, a newer cursor or resumed playback.
                if (!moved && sameRun() && !viewer->playing() &&
                    viewer->timeMs() == (requestedSeek ? *destination : priorMs)) {
                    viewer->setTimeMs(priorMs);
                    if (wasPlaying && sameRun() && !viewer->playing() && viewer->timeMs() == priorMs)
                        viewer->play();
                }
            }
            if (!moved) {
                const bool noEdit = changed->isEmpty();
                const bool reverted = !noEdit && ownsWrite() && controller->restoreModifierPassWindows(before) &&
                                      controller && controller->modifierPasses() == before;
                if (history && !rows->isEmpty()) history->endGesture();
                if (noEdit || reverted) {
                    auto reply = Result("stale", noEdit ? QStringLiteral("Jump cancelled. No settings changed.") :
                        QStringLiteral("Jump couldn’t finish. Pass windows were restored."));
                    reply.insert(QStringLiteral("brief"), noEdit ? QStringLiteral("Jump cancelled") :
                                 QStringLiteral("Jump cancelled · Edit restored"));
                    return reply;
                }
                auto reply = Result("partial", QStringLiteral("Jump couldn’t finish. A newer change blocked rollback. Check Passes."),
                                    {{QStringLiteral("jump_completed"), false}, {QStringLiteral("settings_restored"), false}});
                reply.insert(QStringLiteral("brief"), QStringLiteral("Jump not done · Check Passes"));
                return reply;
            }
        }
        if (history && !rows->isEmpty()) {
            if (changed && !changed->isEmpty() && ownsWrite()) history->endPassWindowGesture();
            else history->endGesture();
        }
        if (!changed || (!destination && changed->isEmpty())) return problem.isEmpty() ? Stale() : Blocked(problem);
        QVariantList affected;
        for (const auto &row : *changed) {
            auto restore = row.toMap();
            const auto idx = restore.value(QStringLiteral("number")).toInt() - 1;
            const auto original = before.at(idx).toMap().value(QStringLiteral("settings")).toMap();
            restore.insert(QStringLiteral("window"), QVariantMap{
                {QStringLiteral("minTimeMs"), original.value(QStringLiteral("minTimeMs"))},
                {QStringLiteral("maxTimeMs"), original.value(QStringLiteral("maxTimeMs"))},
                {QStringLiteral("maxTimeMode"), original.value(QStringLiteral("maxTimeMode"), QStringLiteral("fixed"))}});
            affected.append(restore);
        }
        if (!changed->isEmpty() && history && history->canUndo() && valid(request) && ownsWrite()) {
            undo_ = PassUndo{request.tab, request.tab->setup()->revision(), controller->searchSerial(), before, affected};
            emit passUndoChanged();
        }
        data.insert(QStringLiteral("changed"), changed->size());
        const auto brief = changed->size() == 1 ? QStringLiteral("Set pass window") :
                           changed->isEmpty() ? QStringLiteral("Already set") :
                           QStringLiteral("Set %1 pass windows").arg(changed->size());
        auto message = QStringLiteral("Set %1 pass window(s): %2–%3 ms.")
                            .arg(changed->size()).arg(clocks.from).arg(clocks.to);
        // Said in the reply and in its brief (the toast), guided or at once.
        QStringList notes;
        if (plan.endMs) {
            bool known = false;
            const qint64 searchEnd = search.simulationHorizonMs().toLongLong(&known);
            notes << QStringLiteral("to the end of the %1 (%2 s): this run does not reach the finish")
                             .arg(known && searchEnd == clocks.to ? QStringLiteral("search") : QStringLiteral("run"))
                             .arg(static_cast<double>(clocks.to) / 1000., 0, 'g', 6);
            data.insert(QStringLiteral("no_finish"), true);
        }
        {
            // A fixed target window that ends where the new pass window starts (or earlier) leaves nothing to
            // score: the window is kept, and the reply says why Start is off.
            const auto target = search.evaluationTargetSettings();
            bool fixedEnd = false;
            const qint64 targetEnd = target.value(QStringLiteral("maxTimeMs")).toString().toLongLong(&fixedEnd);
            if (!changed->isEmpty() && fixedEnd &&
                target.value(QStringLiteral("maxTimeMode")).toString() != QLatin1String("horizon") &&
                targetEnd <= from && !search.canStart()) {
                notes << QStringLiteral("the target window ends at %1 s, before the new pass window, so Start is "
                                        "disabled until the target is extended")
                                 .arg(static_cast<double>(targetEnd) / 1000., 0, 'g', 6);
                data.insert(QStringLiteral("target_ends_before"), targetEnd);
            }
        }
        if (!notes.isEmpty()) {
            message.chop(1);
            message += QStringLiteral(", ") + notes.join(QStringLiteral("; ")) + QLatin1Char('.');
        }
        if (destination && moved) {
            data.insert(QStringLiteral("time_ms"), *destination);
            data.insert(QStringLiteral("jump_completed"), true);
            message += QStringLiteral(" Moved playhead to %1 ms.").arg(*destination);
        }
        auto reply = Answer(message, data);
        QString toast = destination && moved ?
            brief + QStringLiteral(" · %1 s").arg(static_cast<double>(*destination) / 1000., 0, 'g', 6) : brief;
        if (!notes.isEmpty()) toast += QStringLiteral(" · ") + notes.join(QStringLiteral(" · "));
        reply.insert(QStringLiteral("brief"), toast);
        return reply;
    }
    if (LocalActionEffect(action) == LocalEffect::Undoable) {
        if (action != A::PassEnable && action != A::PassDisable) return Blocked(QStringLiteral("Unknown operation."));
        if (request.searchSerial != search.searchSerial()) return Stale();
        const bool subset=IsPassSubset(intent);
        if (subset && !scopedView(request)) return Stale();
        const auto plan = subset ? PlanPassSubset(tabs_, search, intent, request.setup.value(kPassReceipt))
                                 : PlanPasses(search, intent);
        if (!plan.error.isEmpty()) {
            switch (plan.subsetStatus) {
            case LocalPassSubsetStatus::Ambiguous:
                return Result("clarify", QStringLiteral("First Brake writer, or first row in Passes? Nothing changed."));
            case LocalPassSubsetStatus::Stale: return Stale();
            case LocalPassSubsetStatus::Empty:
                return Answer(QStringLiteral("No other Brake-writing passes. Nothing changed."));
            default: return Blocked(plan.error);
            }
        }
        const int number = tabs_.currentIndex() + 1;
        if (!plan.changed.isEmpty()) {
            const QPointer<EditHistory> history = history_;
            if (!history || history->controller() != &search || history->viewer() != &race ||
                history->gestureDepth() != ownedGesture_ || history->restoring())
                return Blocked(QStringLiteral("Finish the current edit before changing passes."));
            if (guidePasses) {
                QVariantList rows;
                for (const auto &match : plan.matches) {
                    const auto row = match.toMap();
                    if (row.value(QStringLiteral("enabled_before")) != row.value(QStringLiteral("enabled_after")))
                        rows.append(row);
                }
                auto data = DescribePasses(plan, intent, number).value(QStringLiteral("data")).toMap();
                data.insert(QStringLiteral("planned"), data.take(QStringLiteral("changed")));
                if (plan.receipt) request.setup.insert(kPassReceipt, QVariant::fromValue(*plan.receipt));
                return prepare(std::move(request), intent, std::move(data), std::move(rows));
            }
            // Flush prior typing separately. beginGesture emits synchronously:
            // recheck the target after listeners have had a chance to act.
            history->beginGesture();
            const auto stillExact = [&] {
                if (!plan.receipt) return true;
                if (!scopedView(request)) return false;
                const auto fresh=ReadActiveLocalPassSnapshot(tabs_);
                return fresh && RevalidateLocalPassSubset(*fresh,*plan.query,*plan.receipt).prepared.has_value();
            };
            const bool applied = history && valid(request) && history->controller() == &search &&
                    request.setupRevision == tab.setup()->revision() && (!blocked_ || !blocked_()) && stillExact() &&
                    search.setModifierPassFlags(plan.before, plan.enabled);
            if (history) history->endGesture();
            if (!applied) return Stale();
            QVariantList affected;
            for (const auto &match : plan.matches) {
                auto row = match.toMap();
                const auto before = row.value(QStringLiteral("enabled_before"));
                const auto after = row.value(QStringLiteral("enabled_after"));
                if (before == after) continue;
                row.insert(QStringLiteral("enabled_before"), after);
                row.insert(QStringLiteral("enabled_after"), before);
                affected.append(row);
            }
            if (history && history->canUndo() && request.tab && request.tab == tabs_.current()) {
                undo_ = PassUndo{request.tab, tab.setup()->revision(), search.searchSerial(), plan.before, affected};
                emit passUndoChanged();
            }
        }
        return DescribePasses(plan, intent, number);
    }
    QString preview;
    QString candidate;
    std::optional<LocalResultExport> file;
    if ((action == A::Stop || action == A::Start || currentAlert || action == A::ExportBest || action == A::UndoExport) &&
        request.searchSerial != search.searchSerial())
        return Stale();
    switch (action) {
    case A::ExportBest:
    case A::UndoExport: {
        const auto &preferences = AppPreferences::Instance();
        if (!preferences.resultsFolderChosen() || !qEnvironmentVariableIsEmpty("FOREVERTAS_AUTORESTARTS_ROOT"))
            return Blocked(QStringLiteral("Choose a local folder in Preferences → Save results to first."));
        const auto folder = preferences.resultsFolder();
        if (action == A::ExportBest) {
            const auto bytes = search.bestInputsText().toUtf8();
            if (bytes.trimmed().isEmpty()) return Blocked(QStringLiteral("There are no best inputs to export."));
            file = PrepareLocalResultExport(folder, intent.argument, bytes);
            if (!file) return Blocked(QStringLiteral("Choose an unused label and a writable local results folder."));
            preview = QStringLiteral("Export %1 · %2 bytes to %3. Never overwrite.").arg(file->name())
                    .arg(file->size).arg(folder);
        } else {
            if (!lastExport_ || lastExport_->tab != &tab || lastExport_->tas != tab.tas() ||
                !lastExport_->file.existsUnchanged(folder))
                return Blocked(QStringLiteral("No unchanged voice export for this TAS in the selected folder."));
            file = lastExport_->file;
            preview = QStringLiteral("Move %1 to Trash · %2.").arg(file->name(), folder);
        }
        candidate = file->reviewKey();
        break;
    }
    case A::AttemptAlert:
    case A::RemoveAttemptAlert: {
        if (!search.running() || search.stopping() || search.runningDeviceIds().contains(QStringLiteral("remote")))
            return Blocked(QStringLiteral("Use a running local search in this tab."));
        candidate = QString::number(search.localAttemptAlertRevision());
        const auto armed = search.localAttemptAlert();
        if (action == A::AttemptAlert) {
            if (armed) return Blocked(QStringLiteral("Already set for %1 attempts. Remove that alert first.").arg(armed));
            if (search.autoRestarts()) return Blocked(QStringLiteral("Attempt alerts need a search without restarts."));
            if (intent.integer <= search.attemptCount())
                return Blocked(QStringLiteral("That threshold has passed. Choose a higher attempt count."));
            preview = QStringLiteral("Ping once at %1 attempts on this search. Keep searching.").arg(intent.integer);
        } else {
            if (!armed) return Blocked(QStringLiteral("No pending attempt alert on this search."));
            preview = QStringLiteral("Remove this search’s %1-attempt alert. Keep searching.").arg(armed);
        }
        break;
    }
    case A::Horizon:
        preview = QStringLiteral("Change search end from %1 to %2 ms. Linked time windows may follow.")
                          .arg(search.simulationHorizonMs()).arg(intent.integer);
        break;
    case A::AddInput: {
        int count = 0;
        for (int i = 0; i < tabs_.count(); ++i) {
            auto *const other = tabs_.tabAt(i);
            if (other->tas() != tab.tas()) continue;
            ++count;
            if (other->controller()->running() || other->controller()->extractingReplayInputs() ||
                other->controller()->evaluatingBase() || other->viewer()->manualDriving())
                return Blocked(QStringLiteral("A tab using this TAS is busy. Wait before editing its base."));
        }
        const QString error = AppendInput(search.baseInputScript(), intent.argument, candidate);
        if (!error.isEmpty()) return Blocked(error);
        preview = QStringLiteral("Append “%1” to base r%2 (input clock; shared by %3 tab(s)).")
                          .arg(intent.argument).arg(request.revision).arg(count);
        break;
    }
    case A::Start: {
        if (!search.canStart()) {
            const auto reason = search.validationMessage();
            return Blocked(reason.isEmpty() ? QStringLiteral("This search is not ready.") : reason.left(240));
        }
        const QStringList devices = search.resolvedSearchDevices();
        if (devices.isEmpty() || devices.contains(QStringLiteral("remote")))
            return Blocked(QStringLiteral("Choose local devices only before starting from this palette."));
        if (confirmed && devices != request.resolved) return Stale();
        request.resolved = devices;
        preview = QStringLiteral("Start %1 on %2, search end %3 ms. Results are saved. %4")
                          .arg(OptionWords(search.searchAlgorithmOptions(), search.searchAlgorithmId()), DevicesWords(devices),
                               search.simulationHorizonMs(),
                               search.randomizeSeedsOnStart() ? QStringLiteral("Seeds will be randomized.") : QString());
        break;
    }
    case A::SetStrategy: case A::SetTarget: {
        const bool strategy = action == A::SetStrategy;
        const auto options = strategy ? search.searchAlgorithmOptions()
                                      : VoiceTargetChoices(search.evaluationTargetOptions(), search.evaluationTargetId(), intent.argument);
        QStringList labels;
        const auto option = ResolveOption(options, intent.argument, labels, true);
        if (!option)
            return Blocked(QStringLiteral("No single %1 named “%2”. Choose one of: %3.")
                                   .arg(strategy ? QStringLiteral("strategy") : QStringLiteral("target"),
                                        intent.argument.left(60), labels.join(QStringLiteral(", "))));
        candidate = option->value(QStringLiteral("id")).toString();
        const auto now = strategy ? search.searchAlgorithmId() : search.evaluationTargetId();
        if (candidate == now)
            return Answer(QStringLiteral("%1 is already the %2. Nothing changed.")
                                  .arg(option->value(QStringLiteral("label")).toString(),
                                       strategy ? QStringLiteral("strategy") : QStringLiteral("target")),
                          {{QStringLiteral("id"), candidate}});
        preview = QStringLiteral("Change the %1 from %2 to %3. Its own settings apply.")
                          .arg(strategy ? QStringLiteral("strategy") : QStringLiteral("target"),
                               OptionLabel(options, now), option->value(QStringLiteral("label")).toString());
        break;
    }
    case A::PassDuplicate: case A::PassReset: {
        const auto passes = search.modifierPasses();
        if (intent.integer < 1 || intent.integer > passes.size())
            return Blocked(QStringLiteral("There is no pass %1. Passes has %2.").arg(intent.integer).arg(passes.size()));
        const auto pass = passes.at(intent.integer - 1).toMap();
        const auto label = OptionLabel(search.modifierOptions(), pass.value(QStringLiteral("id")).toString());
        if (action == A::PassDuplicate) {
            preview = QStringLiteral("Add pass %1 as a copy of pass %2 (%3), same settings, new seed.")
                              .arg(passes.size() + 1).arg(intent.integer).arg(label);
        } else {
            const auto options = ReadActiveLocalOptionSnapshot(tabs_);
            if (!options) return Blocked(QStringLiteral("No active setup."));
            LocalOptionQuery query;
            query.owner = LocalOptionOwner::ModifierPass;
            query.oneBasedPass = intent.integer;
            query.ownerIdOrLabel = pass.value(QStringLiteral("id")).toString();
            const auto found = DiscoverLocalOptions(*options, query);
            QVariantMap defaults;
            for (const auto &field : found.fields)
                if (field.key != QLatin1String("seed") && field.nativeDefault &&
                    field.configured.value_or(*field.nativeDefault) != *field.nativeDefault)
                    defaults.insert(field.key, *field.nativeDefault);
            if (defaults.isEmpty()) return Answer(QStringLiteral("Pass %1 already has its defaults.").arg(intent.integer));
            request.setup.insert(QStringLiteral("local/pass-defaults"), defaults);
            QStringList keys = defaults.keys();
            preview = QStringLiteral("Reset %1 setting(s) of pass %2 (%3) to defaults: %4. Its seed stays.")
                              .arg(defaults.size()).arg(intent.integer).arg(label, keys.join(QStringLiteral(", ")).left(120));
        }
        break;
    }
    case A::PassRange: {
        const auto passes = search.modifierPasses();
        const bool on = intent.argument.startsWith(QLatin1String("on"));
        const int last = intent.argument.section(u':', 1).toInt();
        if (intent.integer < 1 || last > passes.size())
            return Blocked(QStringLiteral("Passes has %1; that range does not fit.").arg(passes.size()));
        int changes = 0;
        for (int i = intent.integer; i <= last; ++i)
            changes += passes.at(i - 1).toMap().value(QStringLiteral("enabled"), true).toBool() != on;
        if (changes == 0) return Answer(QStringLiteral("Passes %1–%2 are already %3.").arg(intent.integer).arg(last)
                                                .arg(on ? QStringLiteral("on") : QStringLiteral("off")));
        preview = QStringLiteral("Turn %1 passes %2–%3 (%4 change(s)).").arg(on ? QStringLiteral("on") : QStringLiteral("off"))
                          .arg(intent.integer).arg(last).arg(changes);
        break;
    }
    case A::PassSetOne: case A::PassRemove: case A::PassMove: case A::PassAdd: {
        const auto passes = search.modifierPasses();
        const auto label = [&](int number) {
            const auto id = passes.value(number - 1).toMap().value(QStringLiteral("id")).toString();
            return QStringLiteral("pass %1 (%2)").arg(number).arg(OptionLabel(search.modifierOptions(), id));
        };
        if (action != A::PassAdd && (intent.integer < 1 || intent.integer > passes.size()))
            return Blocked(QStringLiteral("There is no pass %1. Passes has %2.").arg(intent.integer).arg(passes.size()));
        if (action == A::PassSetOne) {
            const bool on = intent.argument == QLatin1String("on");
            if (passes.at(intent.integer - 1).toMap().value(QStringLiteral("enabled"), true).toBool() == on)
                return Answer(QStringLiteral("%1 is already %2. Nothing changed.").arg(label(intent.integer),
                                  on ? QStringLiteral("on") : QStringLiteral("off")));
            preview = QStringLiteral("Turn %1 %2.").arg(on ? QStringLiteral("on") : QStringLiteral("off"), label(intent.integer));
        } else if (action == A::PassRemove) {
            preview = QStringLiteral("Remove %1 and its settings.").arg(label(intent.integer));
        } else if (action == A::PassMove) {
            const int to = intent.argument.toInt();
            if (to < 1 || to > passes.size())
                return Blocked(QStringLiteral("There is no position %1. Passes has %2.").arg(to).arg(passes.size()));
            if (to == intent.integer) return Answer(QStringLiteral("Pass %1 is already there. Nothing changed.").arg(to));
            preview = QStringLiteral("Move %1 to position %2.").arg(label(intent.integer)).arg(to);
        } else {
            QStringList labels;
            const auto option = ResolveOption(search.modifierOptions(), intent.argument, labels);
            if (!option)
                return Blocked(QStringLiteral("No single pass type named “%1”. Choose one of: %2.")
                                       .arg(intent.argument.left(60), labels.join(QStringLiteral(", "))));
            candidate = option->value(QStringLiteral("id")).toString();
            preview = QStringLiteral("Add a %1 pass at position %2 with its default settings.")
                              .arg(option->value(QStringLiteral("label")).toString()).arg(passes.size() + 1);
        }
        break;
    }
    case A::RestartEvery: {
        candidate = QStringLiteral("%1:%2:%3").arg(intent.integer / 3600, 2, 10, QChar(u'0'))
                            .arg(intent.integer / 60 % 60, 2, 10, QChar(u'0')).arg(intent.integer % 60, 2, 10, QChar(u'0'));
        if (search.autoRestartTimeEnabled() && search.autoRestartDuration() == candidate)
            return Answer(QStringLiteral("Already restarting every %1. Nothing changed.").arg(candidate));
        preview = QStringLiteral("Restart the search every %1 (now: %2). Other restart limits stay as they are.")
                          .arg(candidate, search.autoRestartTimeEnabled() ? search.autoRestartDuration() : QStringLiteral("off"));
        break;
    }
    case A::RestartAfterAttempts:
        candidate = QString::number(intent.integer);
        if (search.autoRestartAttemptsEnabled() && search.autoRestartAttempts() == candidate)
            return Answer(QStringLiteral("Already restarting after %1 attempts. Nothing changed.").arg(candidate));
        preview = QStringLiteral("Restart the search after %1 attempts without stopping (other limits stay).").arg(candidate);
        break;
    case A::RestartOnStall:
        candidate = QStringLiteral("%1:%2:%3").arg(intent.integer / 3600, 2, 10, QChar(u'0'))
                            .arg(intent.integer / 60 % 60, 2, 10, QChar(u'0')).arg(intent.integer % 60, 2, 10, QChar(u'0'));
        if (search.autoRestartStallEnabled() && search.autoRestartStall() == candidate)
            return Answer(QStringLiteral("Already restarting after %1 without improvement.").arg(candidate));
        preview = QStringLiteral("Restart the search after %1 without improvement (other limits stay).").arg(candidate);
        break;
    case A::RestartGoal: {
        const auto value = intent.argument.section(QChar(0x1f), 0, 0);
        const auto words = intent.argument.section(QChar(0x1f), 1);
        bool number = false;
        value.toDouble(&number);
        if (!number) return Blocked(QStringLiteral("Say the goal as a number."));
        const auto columns = search.restartGoalColumns();
        if (columns.isEmpty())
            return Blocked(QStringLiteral("This target has no result to restart on. Pick another target first."));
        QVariantMap column;
        if (!words.isEmpty()) {
            int matches = 0;
            for (const auto &entry : columns) {
                const auto row = entry.toMap();
                if (OptionKey(row.value(QStringLiteral("label")).toString()).remove(u' ') == OptionKey(words).remove(u' ')) {
                    column = row;
                    ++matches;
                }
            }
            if (matches != 1) {
                QStringList labels;
                for (const auto &entry : columns) labels << entry.toMap().value(QStringLiteral("label")).toString();
                return Blocked(QStringLiteral("No single result column “%1”. Columns: %2.").arg(words.left(40), labels.join(QStringLiteral(", "))));
            }
        } else {
            // The column the Search window shows: the chosen one, else its first.
            column = columns.first().toMap();
            for (const auto &entry : columns)
                if (entry.toMap().value(QStringLiteral("index")).toInt() == search.autoRestartGoalColumn()) column = entry.toMap();
        }
        const int index = column.value(QStringLiteral("index")).toInt();
        if (search.autoRestartGoalEnabled() && search.autoRestartGoal() == value && search.autoRestartGoalColumn() == index)
            return Answer(QStringLiteral("Already restarting at that goal. Nothing changed."));
        request.setup.insert(QStringLiteral("local/goal-column"), index);
        candidate = value;
        const auto unit = column.value(QStringLiteral("unit")).toString();
        preview = QStringLiteral("Restart the search when the best reaches %1 %2%3 %4 (other limits stay).")
                          .arg(column.value(QStringLiteral("label")).toString(),
                               column.value(QStringLiteral("better")).toString() == QLatin1String("higher") ? QStringLiteral("≥") : QStringLiteral("≤"),
                               QString(), value + (unit.isEmpty() ? QString() : QStringLiteral(" ") + unit))
                          .simplified();
        break;
    }
    case A::RestartsOff:
        if (!search.autoRestarts()) return Answer(QStringLiteral("Automatic restarts are already off."));
        preview = QStringLiteral("Turn off every automatic restart limit (time, attempts, stall and goal).");
        break;
    case A::DeleteInputsBetween: {
        int count = 0;
        for (int i = 0; i < tabs_.count(); ++i) {
            auto *const other = tabs_.tabAt(i);
            if (other->tas() != tab.tas()) continue;
            ++count;
            if (other->controller()->running() || other->controller()->extractingReplayInputs() ||
                other->controller()->evaluatingBase() || other->viewer()->manualDriving())
                return Blocked(QStringLiteral("A tab using this TAS is busy. Wait before editing its base."));
        }
        const qint64 from = intent.integer, to = intent.argument.toLongLong();
        int removed = 0;
        const auto error = InputsOutside(search.baseInputScript(), from, to, candidate, removed);
        if (!error.isEmpty()) return Blocked(error);
        if (removed == 0)
            return Answer(QStringLiteral("No inputs between %1 and %2 s. Nothing changed.")
                                  .arg(from / 1000.0, 0, 'f', 2).arg(to / 1000.0, 0, 'f', 2));
        preview = QStringLiteral("Delete %1 input line(s) from %2 to %3 s in base r%4 (shared by %5 tab(s)).")
                          .arg(removed).arg(from / 1000.0, 0, 'f', 2).arg(to / 1000.0, 0, 'f', 2).arg(request.revision).arg(count);
        break;
    }
    case A::CpuWorkers: {
        const int cores = std::max(1, QThread::idealThreadCount());
        if (intent.integer < 1 || intent.integer > cores)
            return Blocked(QStringLiteral("Use 1 to %1 CPU workers on this computer.").arg(cores));
        if (AppPreferences::Instance().cpuWorkerCount() == QString::number(intent.integer))
            return Answer(QStringLiteral("Already %1 CPU worker(s). Nothing changed.").arg(intent.integer));
        preview = QStringLiteral("Use %1 CPU worker(s) for searches (now: %2). This is an app preference.")
                          .arg(intent.integer).arg(AppPreferences::Instance().cpuWorkerCount());
        break;
    }
    case A::UseCpu:
        // (a saved "cpu,remote" with no remote helper resolves to the CPU alone: nothing would change)
        if (search.searchDeviceIds() == QLatin1String("cpu") ||
            search.resolvedSearchDevices() == QStringList{QStringLiteral("cpu")})
            return Answer(QStringLiteral("Searches already run on the CPU only. Nothing changed."));
        preview = QStringLiteral("Search on the CPU only (now: %1).")
                          .arg(search.resolvedSearchDevices().isEmpty() ? QStringLiteral("none chosen")
                                                                         : DevicesWords(search.resolvedSearchDevices()));
        break;
    case A::KeepBest: case A::UndoBase: case A::DeleteInputsAfter: {
        int count = 0;
        for (int i = 0; i < tabs_.count(); ++i) {
            auto *const other = tabs_.tabAt(i);
            if (other->tas() != tab.tas()) continue;
            ++count;
            if (other->controller()->running() || other->controller()->extractingReplayInputs() ||
                other->controller()->evaluatingBase() || other->viewer()->manualDriving())
                return Blocked(QStringLiteral("A tab using this TAS is busy. Wait before editing its base."));
        }
        if (action == A::KeepBest) {
            candidate = search.bestInputsText();
            if (candidate.trimmed().isEmpty()) return Blocked(QStringLiteral("There is no current best result to keep."));
            if (candidate == search.baseInputScript()) return Answer(QStringLiteral("The base already is the current best."));
            preview = QStringLiteral("Replace base r%1 with the current best (%2 lines; shared by %3 tab(s)).")
                              .arg(request.revision).arg(candidate.count(u'\n') + 1).arg(count);
        } else if (action == A::UndoBase) {
            if (!search.canUndoBaseInputScript()) return Blocked(QStringLiteral("No earlier base to restore."));
            preview = QStringLiteral("Restore the base before its last change (now r%1; shared by %2 tab(s)).")
                              .arg(request.revision).arg(count);
        } else {
            int removed = 0;
            const auto error = InputsUpTo(search.baseInputScript(), intent.integer, candidate, removed);
            if (!error.isEmpty()) return Blocked(error);
            if (removed == 0)
                return Answer(QStringLiteral("No inputs after %1 s. Nothing changed.").arg(intent.integer / 1000.0, 0, 'f', 2));
            preview = QStringLiteral("Delete %1 input line(s) after %2 s from base r%3 (shared by %4 tab(s)).")
                              .arg(removed).arg(intent.integer / 1000.0, 0, 'f', 2).arg(request.revision).arg(count);
        }
        break;
    }
    case A::SetOption: {
        const auto resolved=ExactVoiceOption(tabs_,intent);
        if(!resolved)return Blocked(QStringLiteral("No active setup to change."));
        const auto &found=*resolved;
        if (found.status != LocalOptionStatus::Ok || found.fields.size() != 1 || !found.owner)
            return Blocked(found.message.isEmpty() ? QStringLiteral("No such option here.") : found.message);
        const auto &field = found.fields.front();
        QString problem;
        const auto typed = TypedOptionValue(field, intent.optionValue, problem);
        if (!typed) return Blocked(problem);
        candidate = *typed;
        const auto now = field.configured.value_or(field.nativeDefault.value_or(QString()));
        if (now == candidate)
            return Answer(QStringLiteral("%1 is already %2. Nothing changed.").arg(field.label, candidate));
        preview = QStringLiteral("Set %1 · %2 from %3 to %4.")
                          .arg(intent.integer > 0 ? QStringLiteral("pass %1 (%2)").arg(intent.integer).arg(found.owner->label)
                                                  : found.owner->label,
                               field.label.isEmpty() ? field.key : field.label, now.isEmpty() ? QStringLiteral("default") : now, candidate);
        request.setup.insert(QStringLiteral("local/option-key"), field.key);
        break;
    }
    case A::DeleteInputsAt: case A::ChangeInput: {
        for (int i = 0; i < tabs_.count(); ++i) {
            auto *const other = tabs_.tabAt(i);
            if (other->tas() != tab.tas()) continue;
            if (other->controller()->running() || other->controller()->extractingReplayInputs() ||
                other->controller()->evaluatingBase() || other->viewer()->manualDriving())
                return Blocked(QStringLiteral("A tab using this TAS is busy. Wait before editing its base."));
        }
        const auto at = QStringLiteral("%1 s").arg(intent.integer / 1000.0, 0, 'f', 2);
        if (action == A::DeleteInputsAt) {
            int removed = 0;
            const auto error = InputsOutside(search.baseInputScript(), intent.integer - 1, intent.integer, candidate, removed);
            if (!error.isEmpty()) return Blocked(error);
            if (removed == 0) return Answer(QStringLiteral("No inputs at %1. Nothing changed.").arg(at));
            preview = QStringLiteral("Delete %1 input line(s) at %2 in base r%3.").arg(removed).arg(at).arg(request.revision);
        } else {
            QString before;
            const auto verb = intent.argument.section(u':', 0, 0);
            const int value = intent.argument.section(u':', 1).toInt();
            const auto error = ChangeAnalogAt(search.baseInputScript(), intent.integer, verb, value, candidate, before);
            if (!error.isEmpty()) return Blocked(error);
            if (candidate == search.baseInputScript()) return Answer(QStringLiteral("Already %1 at %2.").arg(value).arg(at));
            preview = QStringLiteral("Change “%1” to %2 %3 in base r%4.").arg(before, verb).arg(value).arg(request.revision);
        }
        break;
    }
    case A::ShiftInputs: {
        int count = 0;
        for (int i = 0; i < tabs_.count(); ++i) {
            auto *const other = tabs_.tabAt(i);
            if (other->tas() != tab.tas()) continue;
            ++count;
            if (other->controller()->running() || other->controller()->extractingReplayInputs() ||
                other->controller()->evaluatingBase() || other->viewer()->manualDriving())
                return Blocked(QStringLiteral("A tab using this TAS is busy. Wait before editing its base."));
        }
        int moved = 0;
        const qint64 delta = intent.argument.toLongLong();
        const auto error = ShiftInputsAfter(search.baseInputScript(), intent.integer, delta, candidate, moved);
        if (!error.isEmpty()) return Blocked(error);
        if (moved == 0)
            return Answer(QStringLiteral("No inputs after %1 s. Nothing changed.").arg(intent.integer / 1000.0, 0, 'f', 2));
        preview = QStringLiteral("Move %1 input line(s) after %2 s %3 by %4 ms in base r%5 (shared by %6 tab(s)).")
                          .arg(moved).arg(intent.integer / 1000.0, 0, 'f', 2)
                          .arg(delta > 0 ? QStringLiteral("later") : QStringLiteral("earlier")).arg(std::abs(delta))
                          .arg(request.revision).arg(count);
        break;
    }
    case A::ConditionClear:
        if (search.conditionScript().trimmed().isEmpty()) return Answer(QStringLiteral("There is no condition. Nothing changed."));
        preview = [&search] {
            const auto parts = SplitConditionScript(search.conditionScript().toStdString());
            const auto lines = QString::fromStdString(parts.rules).split(u'\n', Qt::SkipEmptyParts).size();
            if (parts.antiTriggers.empty())
                return QStringLiteral("Clear the condition (%1 line(s)); every result will count.").arg(lines);
            return QStringLiteral("Clear the condition (%1 line(s) and %2 anti-trigger(s)); every result will count.")
                    .arg(lines).arg(parts.antiTriggers.size());
        }();
        break;
    case A::RandomizeSeeds:
        if (search.randomizeSeedsOnStart() == (intent.integer != 0))
            return Answer(intent.integer ? QStringLiteral("Seeds are already randomized on start.")
                                         : QStringLiteral("Seeds are already kept."));
        preview = intent.integer ? QStringLiteral("Randomize seeds when a search starts.")
                                 : QStringLiteral("Keep the same seeds when a search starts (repeatable).");
        break;
    case A::SetBackend:
        if ((intent.argument==QLatin1String("cuda") && !AppPreferences::Instance().cudaAvailable()) ||
            (intent.argument==QLatin1String("hip") && !AppPreferences::Instance().hipAvailable()))
            return Blocked(QStringLiteral("That GPU isn't available for search."));
        if (intent.argument == QLatin1String("physics-exact"))
            return Answer(QStringLiteral("Searches always run on exact physics. Nothing changed."));
        if (intent.argument == QLatin1String("physics-approximate"))
            return Blocked(SearchController::ApproximateGoneText());
        if (search.simulationBackendId() == intent.argument)
            return Answer(QStringLiteral("Already using %1. Nothing changed.").arg(BackendWords(intent.argument)));
        candidate = intent.argument;
        preview = QStringLiteral("Simulate with %1 (now: %2).").arg(BackendWords(intent.argument), BackendWords(search.simulationBackendId()));
        break;
    case A::HistoryKeep: {
        int count = 0;
        for (int i = 0; i < tabs_.count(); ++i) {
            auto *const other = tabs_.tabAt(i);
            if (other->tas() != tab.tas()) continue;
            ++count;
            if (other->controller()->running() || other->controller()->extractingReplayInputs() ||
                other->controller()->evaluatingBase() || other->viewer()->manualDriving())
                return Blocked(QStringLiteral("A tab using this TAS is busy. Wait before editing its base."));
        }
        const auto row = SelectedHistoryRow(tabs_, historyPanel_);
        if (!row) return Blocked(QStringLiteral("Select a completed History result of this TAS first."));
        candidate = row->value(QStringLiteral("inputs")).toString();
        if (candidate == search.baseInputScript()) return Answer(QStringLiteral("The base already is that result."));
        request.setup.insert(QStringLiteral("local/history-row"), *row);
        preview = QStringLiteral("Replace base r%1 with History #%2 (%3; %4 lines; shared by %5 tab(s)).")
                          .arg(request.revision).arg(row->value(QStringLiteral("searchNumber")).toString(),
                               row->value(QStringLiteral("resultCellUnit")).toString().left(30))
                          .arg(candidate.count(u'\n') + 1).arg(count);
        break;
    }
    case A::ResetLayout:
        preview = QStringLiteral("Put every panel back where it starts. Your current layout is not kept.");
        break;
    case A::TasOpen: {
        if (!tab.tas() || tab.tas()->mapKey().isEmpty()) return Blocked(QStringLiteral("Open a map in this tab first."));
        const auto list = tabs_.library().tasesForMap(tab.tas()->mapKey());
        if (intent.integer < 1 || intent.integer > list.size())
            return Blocked(QStringLiteral("There is no TAS %1 here; ‘list every tas’ numbers them.").arg(intent.integer));
        auto *const chosen = list.at(intent.integer - 1);
        if (chosen == tab.tas()) return Answer(QStringLiteral("%1 is already this tab's TAS.").arg(chosen->name()));
        candidate = chosen->id();
        preview = QStringLiteral("Open %1 %2.").arg(chosen->name().left(40),
                      intent.argument == QLatin1String("here") ? QStringLiteral("in this tab") : QStringLiteral("in a new tab"));
        break;
    }
    case A::TasBranchHere: case A::TasFromStart: case A::SetupToTas:
        if (!tab.tas() || !tab.tas()->stored() || tab.tas()->mapKey().isEmpty())
            return Blocked(QStringLiteral("Open a map in this tab first."));
        if (action == A::TasBranchHere) {
            if (!race.loaded() || race.tickCount() == 0) return Blocked(QStringLiteral("Load the run first."));
            request.setup.insert(QStringLiteral("local/branch-ms"), race.timeMs());
            preview = QStringLiteral("New TAS with %1's inputs up to %2, in a new tab.").arg(tab.tas()->name().left(40), race.timeText());
        } else if (action == A::TasFromStart) {
            preview = QStringLiteral("New TAS from the start of %1 (no inputs), in a new tab.").arg(tab.tas()->mapName().left(40));
        } else {
            preview = QStringLiteral("Make this tab's setup the default of %1.").arg(tab.tas()->name().left(40));
        }
        break;
    case A::TasRename:
        if (!tab.tas() || !tab.tas()->stored()) return Blocked(QStringLiteral("Open a map in this tab first."));
        if (tab.tas()->name() == intent.argument) return Answer(QStringLiteral("The TAS is already named that."));
        preview = QStringLiteral("Rename the TAS %1 to %2 (every tab on it).").arg(tab.tas()->name().left(40), intent.argument);
        break;
    case A::TabRename:
        if (tab.name() == intent.argument) return Answer(QStringLiteral("The tab is already named that."));
        preview = QStringLiteral("Rename tab %1 from %2 to %3.").arg(tabs_.currentIndex() + 1).arg(tab.name().left(40), intent.argument);
        break;
    case A::TabClose:
        if (tabs_.count() < 2) return Blocked(QStringLiteral("This is the only tab."));
        preview = QStringLiteral("Close tab %1 (%2). Its TAS stays in the library.").arg(tabs_.currentIndex() + 1)
                          .arg(tab.name().left(60));
        break;
    case A::ImprovementSound: {
        const auto now = AppPreferences::Instance().improvementSound();
        if (now == intent.argument) return Answer(QStringLiteral("The improvement sound is already %1.").arg(SoundWords(now)));
        preview = intent.argument == QLatin1String("off") ? QStringLiteral("Turn off the improvement sound (now: %1).").arg(SoundWords(now))
                : QStringLiteral("Play a sound on %1 improvement (now: %2). An app preference.")
                          .arg(intent.argument == QLatin1String("first") ? QStringLiteral("each restart's first") : QStringLiteral("every"),
                               SoundWords(now));
        break;
    }
    case A::UseHistorySetup: {
        auto *const library = qobject_cast<SetupLibrary *>(tabs_.setups());
        const auto pin = SelectedHistoryCopy(tabs_, historyPanel_);
        auto *const model = tabs_.history();
        if (!library || !model || !pin)
            return Blocked(QStringLiteral("Select a completed History result of this TAS first."));
        const auto row = model->indexOfKey(pin->key);
        const auto saved = model->setupOf(row);
        if (row < 0 || saved.isEmpty()) return Blocked(QStringLiteral("That search did not keep its setup."));
        request.setup.insert(QStringLiteral("local/history-setup-key"), pin->key);
        preview = QStringLiteral("Use the setup of History #%1 in this tab.")
                          .arg(model->get(row).value(QStringLiteral("searchNumber")).toString());
        candidate = pin->key;
        break;
    }
    case A::SetupUse: case A::SetupSave: {
        auto *const library = qobject_cast<SetupLibrary *>(tabs_.setups());
        if (!library) return Blocked(QStringLiteral("No setups here."));
        if (action == A::SetupSave) {
            for (const auto &row : library->setups())
                if (OptionKey(row.toMap().value(QStringLiteral("name")).toString()) == OptionKey(intent.argument))
                    return Blocked(QStringLiteral("A setup named “%1” exists. Pick another name.").arg(intent.argument));
            preview = QStringLiteral("Save this tab's setup as “%1” in Edit > Setups.").arg(intent.argument);
            break;
        }
        QVariantList rows;
        for (const auto &value : library->menuSetups()) {
            const auto row = value.toMap();
            rows.append(QVariantMap{{QStringLiteral("id"), row.value(QStringLiteral("id"))},
                                    {QStringLiteral("label"), row.value(QStringLiteral("name"))},
                                    {QStringLiteral("parts"), row.value(QStringLiteral("partsText"))}});
        }
        QStringList labels;
        const auto setup = ResolveOption(rows, intent.argument, labels);
        if (!setup)
            return Blocked(QStringLiteral("No single setup named “%1”. Setups: %2.")
                                   .arg(intent.argument.left(40), labels.mid(0, 12).join(QStringLiteral(", "))));
        candidate = setup->value(QStringLiteral("id")).toString();
        preview = QStringLiteral("Use the setup “%1” in this tab (%2).")
                          .arg(setup->value(QStringLiteral("label")).toString(), setup->value(QStringLiteral("parts")).toString());
        break;
    }
    case A::CancelEvaluation:
        if (!search.evaluatingBase()) return Blocked(QStringLiteral("No base evaluation is running."));
        preview = QStringLiteral("Cancel the running base evaluation.");
        break;
    case A::EvaluateBase:
        if (!search.canEvaluateBase()) {
            const auto reason = search.validationMessage();
            return Blocked(reason.isEmpty() ? QStringLiteral("The base cannot be evaluated now.") : reason.left(240));
        }
        preview = QStringLiteral("Evaluate base r%1 with %2 on this computer.").arg(request.revision)
                          .arg(OptionLabel(search.evaluationTargetOptions(), search.evaluationTargetId()));
        break;
    case A::Stop:
        if (!search.running() || search.stopping()) return Blocked(QStringLiteral("No running search to stop."));
        if (search.runningDeviceIds().contains(QStringLiteral("remote")))
            return Blocked(QStringLiteral("Use the Search panel to stop a distributed search."));
        preview = QStringLiteral("Stop the current search. The in-flight batch may be discarded.");
        break;
    default: return Result("invalid", QStringLiteral("Unrecognized edit."));
    }
    // What is applied must be exactly what was reviewed (registry commands):
    // a moved playhead or another selected row since the review is stale.
    const bool registry = static_cast<int>(action) >= static_cast<int>(A::Telemetry);
    const QString reviewedNow = preview + QChar(0x1f) + candidate;
    if (confirmed && registry && request.reviewed != reviewedNow) return Stale();
    if (!confirmed) {
        request.reviewed = reviewedNow;
        request.review = intent;
        request.setup = tab.setup()->values();
        request.devices = search.searchDeviceIds();
        request.ticket = QString::number(++serial_);
        request.age.restart();
        QVariantMap data;
        if (action == A::Horizon) data.insert(QStringLiteral("horizon_ms"), intent.integer);
        if (action == A::AddInput) data.insert(QStringLiteral("input"), intent.argument);
        if (action == A::SetStrategy || action == A::SetTarget) data.insert(QStringLiteral("id"), candidate);
        if (action == A::DeleteInputsAfter) data.insert(QStringLiteral("after_ms"), intent.integer);
        if (action == A::Start) data.insert(QStringLiteral("devices"), request.resolved);
        auto response = Result("review", QStringLiteral("Tab %1 · %2").arg(tabs_.currentIndex() + 1).arg(preview), data);
        response.insert(QStringLiteral("ticket"), request.ticket);
        active_ = std::move(request);
        return response;
    }

    switch (action) {
    case A::ExportBest: {
        if (!file || !file->publish(search.bestInputsText().toUtf8()))
            return Blocked(QStringLiteral("Could not create that file. No existing file was replaced."));
        lastExport_ = ExportReceipt{request.tab, request.tas, *file};
        return Answer(QStringLiteral("Exported %1. Say ‘undo the last export’ to move it to Trash.").arg(file->name()),
                      {{QStringLiteral("path"), file->path}, {QStringLiteral("bytes"), file->size}});
    }
    case A::UndoExport: {
        if (!file || !file->moveToTrash(AppPreferences::Instance().resultsFolder()))
            return Blocked(QStringLiteral("Could not safely move the export to Trash. No deletion attempted."));
        lastExport_.reset();
        return Answer(QStringLiteral("Moved %1 to Trash.").arg(file->name()));
    }
    case A::AttemptAlert:
    case A::RemoveAttemptAlert: {
        const auto at = action == A::AttemptAlert ? quint64(intent.integer) : 0;
        if (!search.changeLocalAttemptAlert(request.searchSerial, candidate.toULongLong(), at)) return Stale();
        return Answer(at ? QStringLiteral("Ping at %1 attempts. Say ‘remove my attempt alert’ to cancel.").arg(at)
                         : QStringLiteral("Attempt alert removed. Search continues."),
                      {{QStringLiteral("threshold"), QString::number(at)}});
    }
    case A::Horizon:
        search.setSimulationHorizonMs(QString::number(intent.integer));
        return Answer(QStringLiteral("Search end is now %1 ms.").arg(search.simulationHorizonMs()));
    case A::AddInput:
        search.setBaseInputScript(candidate);
        if (search.baseInputScript() != candidate)
            return Result("changed", QStringLiteral("The base changed during the operation. Check Inputs."));
        return Answer(QStringLiteral("Added %1 · base r%2.").arg(intent.argument).arg(tab.tas()->baseRevision()),
                      {{QStringLiteral("revision"), tab.tas()->baseRevision()}});
    case A::RestartAfterAttempts:
        search.setAutoRestartAttempts(candidate);
        search.setAutoRestartAttemptsEnabled(true);
        if (!search.autoRestartAttemptsEnabled() || search.autoRestartAttempts() != candidate)
            return Result("changed", QStringLiteral("Could not verify the attempts limit. Check Search."));
        return Answer(QStringLiteral("The search now restarts after %1 attempts.").arg(candidate));
    case A::RestartGoal: {
        const int column = request.setup.value(QStringLiteral("local/goal-column")).toInt();
        search.setAutoRestartGoalColumn(column);
        search.setAutoRestartGoal(candidate);
        search.setAutoRestartGoalEnabled(true);
        if (!search.autoRestartGoalEnabled() || search.autoRestartGoal() != candidate || search.autoRestartGoalColumn() != column)
            return Result("changed", QStringLiteral("Could not verify the goal limit. Check Search."));
        return Answer(QStringLiteral("The search now restarts when the best reaches %1.").arg(candidate),
                      {{QStringLiteral("goal"), candidate}, {QStringLiteral("column"), column}});
    }
    case A::RestartOnStall:
        search.setAutoRestartStall(candidate);
        search.setAutoRestartStallEnabled(true);
        if (!search.autoRestartStallEnabled() || search.autoRestartStall() != candidate)
            return Result("changed", QStringLiteral("Could not verify the stall limit. Check Search."));
        return Answer(QStringLiteral("The search now restarts after %1 without improvement.").arg(candidate));
    case A::RestartEvery:
        search.setAutoRestartDuration(candidate);
        search.setAutoRestartTimeEnabled(true);
        if (!search.autoRestartTimeEnabled() || search.autoRestartDuration() != candidate)
            return Result("changed", QStringLiteral("Could not verify the restart time. Check Search."));
        return Answer(QStringLiteral("The search now restarts every %1.").arg(candidate), {{QStringLiteral("duration"), candidate}});
    case A::RestartsOff:
        search.setAutoRestartTimeEnabled(false);
        search.setAutoRestartAttemptsEnabled(false);
        search.setAutoRestartStallEnabled(false);
        search.setAutoRestartGoalEnabled(false);
        if (search.autoRestarts()) return Result("changed", QStringLiteral("A restart limit stayed on. Check Search."));
        return Answer(QStringLiteral("Automatic restarts are off."));
    case A::TasBranchHere: case A::TasFromStart: {
        const int before = tabs_.count();
        const auto tasId = tab.tas()->id();
        const auto id = action == A::TasBranchHere
                ? tabs_.branchTas(tasId, request.setup.value(QStringLiteral("local/branch-ms")).toLongLong(), QString(), true)
                : tabs_.newTasFromStart(tasId, QString(), true);
        if (id.isEmpty() || tabs_.count() != before + 1) return Result("changed", QStringLiteral("No new TAS was opened."));
        return Answer(QStringLiteral("New TAS %1 in tab %2").arg(tabs_.current()->tas() ? tabs_.current()->tas()->name() : id)
                              .arg(tabs_.currentIndex() + 1), {{QStringLiteral("tas"), id}});
    }
    case A::TasOpen: {
        const int index = tabs_.openTas(candidate, intent.argument != QLatin1String("here"));
        if (index < 0 || !tabs_.current() || !tabs_.current()->tas() || tabs_.current()->tas()->id() != candidate)
            return Result("changed", QStringLiteral("The TAS did not open."));
        return Answer(QStringLiteral("Tab %1: %2").arg(tabs_.currentIndex() + 1).arg(tabs_.current()->name()));
    }
    case A::ResetLayout: {
        uiResult_.reset();
        emit uiAction(QStringLiteral("app.reset_layout"), {});
        const auto done = std::exchange(uiResult_, std::nullopt);
        if (done && !*done) return Blocked(QStringLiteral("The layout could not be reset."));
        return done ? Answer(QStringLiteral("Layout reset.")) : Result("accepted", QStringLiteral("Layout reset requested."));
    }
    case A::SetupToTas:
        if (!tabs_.saveSetupToTas(tabs_.currentIndex())) return Result("changed", QStringLiteral("The setup was not saved to the TAS."));
        return Answer(QStringLiteral("This setup is now the TAS's default."));
    case A::TasRename: {
        const auto id = tab.tas()->id();
        if (!tabs_.renameTas(id, intent.argument)) return Result("changed", QStringLiteral("The TAS kept its name (the name may be taken)."));
        return Answer(QStringLiteral("TAS renamed to %1.").arg(tab.tas()->name()));
    }
    case A::TabRename:
        tabs_.renameTab(tabs_.currentIndex(), intent.argument);
        if (tab.name() != intent.argument) return Result("changed", QStringLiteral("The tab kept its name."));
        return Answer(QStringLiteral("Tab renamed to %1.").arg(intent.argument));
    case A::TabClose: {
        const int before = tabs_.count();
        const auto name = tab.name();
        tabs_.closeTab(tabs_.currentIndex());
        if (tabs_.count() != before - 1) return Result("changed", QStringLiteral("The tab stayed open."));
        return Answer(QStringLiteral("Closed %1 · now tab %2").arg(name.left(40)).arg(tabs_.currentIndex() + 1),
                      {{QStringLiteral("count"), tabs_.count()}});
    }
    case A::ImprovementSound:
        AppPreferences::Instance().setImprovementSound(intent.argument);
        if (AppPreferences::Instance().improvementSound() != intent.argument)
            return Result("changed", QStringLiteral("The sound setting did not change."));
        return Answer(intent.argument == QLatin1String("off") ? QStringLiteral("Improvement sound off.")
                                                               : QStringLiteral("A sound plays on %1 improvement.").arg(intent.argument));
    case A::SetupSave: {
        auto *const library = qobject_cast<SetupLibrary *>(tabs_.setups());
        const auto id = library ? library->createFromTab(tabs_.currentIndex(), intent.argument) : QString();
        if (id.isEmpty()) return Result("changed", QStringLiteral("The setup was not saved. Check Edit > Setups."));
        return Answer(QStringLiteral("Saved as “%1” (Edit > Setups).").arg(intent.argument), {{QStringLiteral("id"), id}});
    }
    case A::CancelEvaluation:
        search.cancelBaseEvaluation();
        return Result("accepted", QStringLiteral("Cancel requested. Say ‘show base score’ to check."));
    case A::SetStrategy: case A::SetTarget: case A::UseCpu: case A::KeepBest: case A::UndoBase:
    case A::DeleteInputsAfter: case A::PassSetOne: case A::PassRemove: case A::PassMove: case A::PassAdd:
    case A::CpuWorkers: case A::DeleteInputsBetween: case A::SetOption: case A::SetupUse: case A::UseHistorySetup:
    case A::ShiftInputs: case A::ConditionClear: case A::RandomizeSeeds: case A::SetBackend: case A::HistoryKeep:
    case A::PassRange: case A::DeleteInputsAt: case A::ChangeInput: case A::PassDuplicate: case A::PassReset: {
        // One history step, so the app's Undo restores exactly this edit.
        const QPointer<EditHistory> history = history_;
        const bool owned = history && history->controller() == &search && !history->restoring() &&
                           history->gestureDepth() == ownedGesture_;
        if (history && !owned) return Blocked(QStringLiteral("Finish editing before this change."));
        if (owned) history->flush();
        const auto stepsBefore = owned ? history->recordedSteps() : 0;
        if (owned) history->beginGesture();
        const auto before = search.baseInputScript();
        const auto passesBefore = search.modifierPasses();
        const bool couldStart = search.canStart();
        bool ok = false;
        switch (action) {
        case A::SetOption: {
            const auto key = request.setup.value(QStringLiteral("local/option-key")).toString();
            if (intent.integer == 0) {
                search.setSearchAlgorithmSetting(key, candidate);
                ok = search.searchAlgorithmSettings().value(key).toString() == candidate;
            } else if (intent.integer < 0) {
                search.setEvaluationTargetSetting(key, candidate);
                ok = search.evaluationTargetSettings().value(key).toString() == candidate;
            } else {
                search.setModifierPassSetting(intent.integer - 1, key, candidate);
                ok = search.modifierPasses().value(intent.integer - 1).toMap().value(QStringLiteral("settings"))
                             .toMap().value(key).toString() == candidate;
            }
            break;
        }
        case A::PassSetOne:
            search.setModifierPassEnabled(intent.integer - 1, intent.argument == QLatin1String("on"));
            ok = search.modifierPasses().value(intent.integer - 1).toMap().value(QStringLiteral("enabled"), true).toBool() ==
                 (intent.argument == QLatin1String("on"));
            break;
        case A::PassDuplicate: {
            const auto source = passesBefore.value(intent.integer - 1).toMap();
            search.addModifierPass(source.value(QStringLiteral("id")).toString());
            const int index = static_cast<int>(search.modifierPasses().size()) - 1;
            ok = index == passesBefore.size();
            const auto settings = source.value(QStringLiteral("settings")).toMap();
            for (auto it = settings.cbegin(); ok && it != settings.cend(); ++it)
                if (it.key() != QLatin1String("seed")) search.setModifierPassSetting(index, it.key(), it.value().toString());
            search.setModifierPassEnabled(index, source.value(QStringLiteral("enabled"), true).toBool());
            if (ok) {
                const auto copy = search.modifierPasses().value(index).toMap().value(QStringLiteral("settings")).toMap();
                for (auto it = settings.cbegin(); it != settings.cend(); ++it)
                    if (it.key() != QLatin1String("seed")) ok = ok && copy.value(it.key()).toString() == it.value().toString();
            }
            break;
        }
        case A::PassReset: {
            const auto defaults = request.setup.value(QStringLiteral("local/pass-defaults")).toMap();
            for (auto it = defaults.cbegin(); it != defaults.cend(); ++it)
                search.setModifierPassSetting(intent.integer - 1, it.key(), it.value().toString());
            const auto now = search.modifierPasses().value(intent.integer - 1).toMap().value(QStringLiteral("settings")).toMap();
            ok = !defaults.isEmpty();
            for (auto it = defaults.cbegin(); it != defaults.cend(); ++it) ok = ok && now.value(it.key()).toString() == it.value().toString();
            break;
        }
        case A::PassRange: {
            const bool on = intent.argument.startsWith(QLatin1String("on"));
            const int last = intent.argument.section(u':', 1).toInt();
            for (int i = intent.integer; i <= last; ++i) search.setModifierPassEnabled(i - 1, on);
            ok = true;
            for (int i = intent.integer; i <= last; ++i)
                ok = ok && search.modifierPasses().value(i - 1).toMap().value(QStringLiteral("enabled"), true).toBool() == on;
            break;
        }
        case A::PassRemove:
            search.removeModifierPass(intent.integer - 1);
            ok = search.modifierPasses().size() == passesBefore.size() - 1;
            break;
        case A::PassMove:
            search.moveModifierPass(intent.integer - 1, intent.argument.toInt() - 1);
            ok = search.modifierPasses().value(intent.argument.toInt() - 1) == passesBefore.value(intent.integer - 1);
            break;
        case A::PassAdd:
            search.addModifierPass(candidate);
            ok = search.modifierPasses().size() == passesBefore.size() + 1 &&
                 search.modifierPasses().last().toMap().value(QStringLiteral("id")).toString() == candidate;
            break;
        case A::SetupUse: {
            auto *const library = qobject_cast<SetupLibrary *>(tabs_.setups());
            ok = library && library->use(candidate, tabs_.currentIndex());
            break;
        }
        case A::ConditionClear:
            search.setConditionScript(QString());
            ok = search.conditionScript().trimmed().isEmpty();
            break;
        case A::RandomizeSeeds:
            search.setRandomizeSeedsOnStart(intent.integer != 0);
            ok = search.randomizeSeedsOnStart() == (intent.integer != 0);
            break;
        case A::SetBackend:
            search.setSimulationBackendId(candidate);
            ok = search.simulationBackendId() == candidate;
            break;
        case A::UseHistorySetup: {
            auto *const library = qobject_cast<SetupLibrary *>(tabs_.setups());
            auto *const model = tabs_.history();
            const int row = model ? model->indexOfKey(candidate) : -1;
            ok = library && row >= 0 && library->useSearchSetup(model->setupOf(row), tabs_.currentIndex());
            break;
        }
        case A::CpuWorkers:
            AppPreferences::Instance().setCpuWorkerCount(QString::number(intent.integer));
            ok = AppPreferences::Instance().cpuWorkerCount() == QString::number(intent.integer);
            break;
        case A::SetStrategy: search.setSearchAlgorithmId(candidate); ok = search.searchAlgorithmId() == candidate; break;
        case A::SetTarget: search.setEvaluationTargetId(candidate); ok = search.evaluationTargetId() == candidate; break;
        case A::UseCpu: search.setSearchDeviceIds(QStringLiteral("cpu")); ok = search.searchDeviceIds() == QLatin1String("cpu"); break;
        case A::KeepBest:
            search.keepInputs(candidate, {{QStringLiteral("search"), QStringLiteral("best")}});
            ok = search.baseInputScript() == candidate;
            break;
        case A::HistoryKeep: {
            // The same source record as History's own "Make it the base".
            const auto row = request.setup.value(QStringLiteral("local/history-row")).toMap();
            search.keepInputs(candidate, {{QStringLiteral("session"), row.value(QStringLiteral("session"))},
                                          {QStringLiteral("restart"), row.value(QStringLiteral("restart"))}});
            ok = search.baseInputScript() == candidate;
            break;
        }
        case A::UndoBase: ok = search.undoBaseInputScript() && search.baseInputScript() != before; break;
        case A::DeleteInputsAfter: case A::DeleteInputsBetween: case A::ShiftInputs: case A::DeleteInputsAt: case A::ChangeInput:
            search.setBaseInputScript(candidate);
            ok = search.baseInputScript() == candidate;
            break;
        default: break;  // not an edit of this block: refuse below
        }
        if (history && history->controller() == &search && history->gestureDepth()) history->endGesture();
        if (!ok) return Result("changed", QStringLiteral("Could not verify the change. Check the app."));
        if (action == A::SetOption && couldStart && !search.canStart()) {
            // The value is not one this setup accepts: take back exactly this step.
            const auto reason = search.validationMessage();
            // (inside a program's step the program takes the whole step back)
            if (history && !ownedGesture_ && history->canUndo()) history->undo();
            return Blocked(QStringLiteral("Not applied: %1").arg(reason.left(200)));
        }
        if (owned)
            recordVoiceEdit(request.tab, stepsBefore, QString(preview).remove(QRegularExpression(QStringLiteral(R"(\.$)"))));
        if (action == A::SetOption)
            return Answer(QStringLiteral("Set to %1.").arg(candidate), {{QStringLiteral("value"), candidate}});
        if (action == A::ConditionClear) return Answer(QStringLiteral("Condition cleared."));
        if (action == A::RandomizeSeeds)
            return Answer(intent.integer ? QStringLiteral("Seeds are randomized on start.") : QStringLiteral("Seeds are kept on start."));
        if (action == A::SetBackend) return Answer(QStringLiteral("Simulating with %1.").arg(BackendWords(candidate)));
        if (action == A::UseHistorySetup)
            return Answer(QStringLiteral("History setup applied. Say ‘start search’ to run it again."));
        if (action == A::SetupUse)
            return Answer(QStringLiteral("Setup applied. Undo restores the previous one."), {{QStringLiteral("id"), candidate}});
        const bool base = action == A::KeepBest || action == A::UndoBase || action == A::DeleteInputsAfter ||
                          action == A::DeleteInputsBetween || action == A::ShiftInputs || action == A::HistoryKeep ||
                          action == A::DeleteInputsAt || action == A::ChangeInput;
        if (action == A::PassDuplicate)
            return Answer(QStringLiteral("Pass %1 added as a copy of pass %2.").arg(search.modifierPasses().size()).arg(intent.integer));
        if (action == A::PassReset) return Answer(QStringLiteral("Pass %1 reset to its defaults.").arg(intent.integer));
        if (action == A::PassRange)
            return Answer(QStringLiteral("Passes %1–%2 %3").arg(intent.integer).arg(intent.argument.section(u':', 1))
                                  .arg(intent.argument.startsWith(QLatin1String("on")) ? QStringLiteral("on") : QStringLiteral("off")));
        if (action == A::PassSetOne || action == A::PassRemove || action == A::PassMove || action == A::PassAdd) {
            const auto count = search.modifierPasses().size();
            const auto what = action == A::PassSetOne ? QStringLiteral("Pass %1 %2").arg(intent.integer)
                                      .arg(intent.argument == QLatin1String("on") ? QStringLiteral("on") : QStringLiteral("off"))
                    : action == A::PassRemove ? QStringLiteral("Pass %1 removed").arg(intent.integer)
                    : action == A::PassMove ? QStringLiteral("Pass %1 moved to %2").arg(intent.integer).arg(intent.argument)
                    : QStringLiteral("Pass %1 added").arg(count);
            return Answer(QStringLiteral("%1 · %2 passes").arg(what).arg(count), {{QStringLiteral("passes"), count}});
        }
        if (action == A::CpuWorkers)
            return Answer(QStringLiteral("Searches now use %1 CPU worker(s).").arg(AppPreferences::Instance().cpuWorkerCount()));
        return Answer(base ? QStringLiteral("Base is now r%1.").arg(tab.tas()->baseRevision())
                           : action == A::UseCpu ? QStringLiteral("Searches now run on the CPU only.")
                           : QStringLiteral("%1 is now %2.").arg(action == A::SetStrategy ? QStringLiteral("Strategy") : QStringLiteral("Target"),
                                 OptionLabel(action == A::SetStrategy ? search.searchAlgorithmOptions() : search.evaluationTargetOptions(), candidate)),
                      {{QStringLiteral("revision"), tab.tas()->baseRevision()}, {QStringLiteral("id"), candidate}});
    }
    case A::EvaluateBase:
        search.evaluateBase();
        if (!search.evaluatingBase() && search.baseEvaluationText().isEmpty())
            return Blocked(QStringLiteral("The evaluation did not start. Check the Search panel."));
        return Result("accepted", QStringLiteral("Evaluating the base. Say ‘show base score’ for the result."));
    case A::Start:
        search.startLocalSearch(request.resolved);
        if (!search.running()) return Blocked(QStringLiteral("The search did not start. Check the Search panel."));
        return Result("accepted", QStringLiteral("Search started. Use search status for progress."));
    case A::Stop:
        search.stopSearch();
        if (search.running() && !search.stopping())
            return Blocked(QStringLiteral("The search did not accept the stop request."));
        return Result("accepted", QStringLiteral("Stop requested. Use search status to check completion."));
    default: return Result("invalid", QStringLiteral("Unknown action."));
    }
}

}  // namespace forevertas::app
